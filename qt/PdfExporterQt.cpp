#include "PdfExporterQt.h"

#include <QFile>
#include <QFont>
#include <QImage>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <numeric>
#include <random>
#ifdef PLT_WITH_WM
#include "pdfz/layouttable.h"
#endif

#include <QPainterPath>

#include "RenderLock.h"
#include "numglyph.h"

namespace {

// Printing pipelines (Acrobat/GDI/browser) may rasterise a whole page at low resolution when it contains transparency, which
// makes every vector line look blurry on paper.  So the PDF never uses transparency: "80% opacity" is pre-blended with the
// white paper instead, which looks identical on a white sheet.
QColor onWhite(const QColor& c, double alpha) {
    alpha = std::clamp(alpha, 0.0, 1.0);
    return QColor::fromRgbF(1 - alpha * (1 - c.redF()), 1 - alpha * (1 - c.greenF()), 1 - alpha * (1 - c.blueF()));
}

// Appends an incremental update that adds /ViewerPreferences << /PrintScaling /None >> to the catalog.  Acrobat, Foxit and
// Chromium-based viewers then default to printing at 100% instead of "fit to page" (which shrinks every sheet and makes
// neighbouring sheets impossible to join).  Anything unexpected in the file -> leave it untouched (returns false).
bool addNoScalingHint(const QString& file) {
    QFile f(file);
    if (!f.open(QIODevice::ReadWrite)) return false;
    const QByteArray d = f.readAll();
    static const QRegularExpression tailRe(QStringLiteral("trailer\\s*<<(.*?)>>\\s*startxref\\s*(\\d+)\\s*%%EOF\\s*$"), QRegularExpression::DotMatchesEverythingOption);
    const QString tail = QString::fromLatin1(d.right(2048));
    const auto tm = tailRe.match(tail);
    if (!tm.hasMatch()) return false;
    const QString trailer = tm.captured(1);
    const QString prev = tm.captured(2);
    static const QRegularExpression rootRe(QStringLiteral("/Root\\s+(\\d+)\\s+(\\d+)\\s+R")), sizeRe(QStringLiteral("/Size\\s+(\\d+)")),
        infoRe(QStringLiteral("/Info\\s+\\d+\\s+\\d+\\s+R")), idRe(QStringLiteral("/ID\\s*\\[[^\\]]*\\]"));
    const auto rm = rootRe.match(trailer);
    const auto sm = sizeRe.match(trailer);
    if (!rm.hasMatch() || !sm.hasMatch()) return false;
    const QString rootNum = rm.captured(1);
    const QString body = QString::fromLatin1(d);
    const QRegularExpression catRe(QStringLiteral("(?:^|\\n)") + rootNum + QStringLiteral("\\s+0\\s+obj\\s*<<([^<>]*)>>\\s*endobj"));
    const auto cm = catRe.match(body);
    if (!cm.hasMatch() || cm.captured(1).contains(QStringLiteral("/ViewerPreferences")) || !cm.captured(1).contains(QStringLiteral("/Type /Catalog"))) return false;
    QByteArray add;
    if (!d.endsWith('\n')) add += '\n';
    const qint64 objOff = d.size() + add.size();
    add += rootNum.toLatin1() + " 0 obj\n<<" + cm.captured(1).trimmed().toLatin1() + " /ViewerPreferences << /PrintScaling /None >> >>\nendobj\n";
    const qint64 xrefOff = d.size() + add.size();
    add += "xref\n" + rootNum.toLatin1() + " 1\n" + QByteArray::number(static_cast<long long>(objOff)).rightJustified(10, '0') + " 00000 n \n";
    add += "trailer\n<< /Size " + sm.captured(1).toLatin1() + " /Root " + rootNum.toLatin1() + " 0 R";
    const auto im = infoRe.match(trailer);
    if (im.hasMatch()) add += " " + im.captured(0).toLatin1();
    const auto dm = idRe.match(trailer);
    if (dm.hasMatch()) add += " " + dm.captured(0).toLatin1();
    add += " /Prev " + prev.toLatin1() + " >>\nstartxref\n" + QByteArray::number(static_cast<long long>(xrefOff)) + "\n%%EOF\n";
    f.seek(d.size());
    return f.write(add) == add.size();
}

// Draws one page's pattern lines + text with the painter already positioned/scaled in millimetre units (k = that
// painter's own px-per-mm, used only to compensate font metrics - see the comment at its one text-sizing use below).
// Shared between the real PDF painter (vector pages) and an offscreen QImage painter (rasterised pages), so the two
// modes render pixel-for-pixel/point-for-point the same content and only differ in what ends up in the PDF file.
void drawPageContent(QPainter& p, const layout::Page& pg, double k, bool strokeNums) {
    for (const auto& path2 : pg.paths) {
        QPen pen(QColor::fromRgbF(path2.style.r, path2.style.g, path2.style.b));
        pen.setWidthF(path2.style.widthMm);
        pen.setCapStyle(Qt::RoundCap); pen.setJoinStyle(Qt::RoundJoin);
        if (path2.style.dashed && path2.style.dashMm > 0 && path2.style.widthMm > 0) {
            pen.setCapStyle(Qt::FlatCap);  // round caps would fill the gaps
            pen.setDashPattern({path2.style.dashMm / path2.style.widthMm, path2.style.gapMm / path2.style.widthMm});  // units = pen widths
        } else if (path2.style.dashed) pen.setStyle(Qt::DashLine);
        p.setPen(pen);
        QPolygonF poly;
        for (const auto& pt : path2.pts) poly << QPointF(pt.x, pt.y);
        p.drawPolyline(poly);
    }
    for (const auto& t : pg.texts) {
        if (strokeNums && t.num && numglyph::canDraw(t.utf8.c_str())) {
            // Number drawn as one stroked path (no text in the PDF).  Same box / alignment rules as the text version.
            const double em = t.sizePt * layout::kPtMm, cap = layout::kCapRatio * em;
            const double wMm = numglyph::textWidth(static_cast<int>(t.utf8.size())) * cap;
            const double x0 = t.center ? t.x - wMm / 2 : t.x;
            const QColor col = onWhite(QColor::fromRgbF(t.r, t.g, t.b), t.alpha);
            QPainterPath path;
            double ox = x0;
            for (char c : t.utf8) {
                numglyph::Glyph g;
                numglyph::glyph(c, g);
                auto pt = [&](double gx, double gy) { return QPointF(ox + gx * cap, t.y - gy * cap); };
                for (int i = 0; i < g.n; ++i) {
                    const auto& sg = g.s[i];
                    if (sg.op == 'M') path.moveTo(pt(sg.v[0], sg.v[1]));
                    else if (sg.op == 'L') path.lineTo(pt(sg.v[0], sg.v[1]));
                    else path.cubicTo(pt(sg.v[0], sg.v[1]), pt(sg.v[2], sg.v[3]), pt(sg.v[4], sg.v[5]));
                }
                ox += numglyph::kAdvance * cap;
            }
            QPen np(col);
            np.setWidthF(cap * (t.bold ? 0.17 : 0.09));
            np.setCapStyle(Qt::RoundCap); np.setJoinStyle(Qt::RoundJoin);
            p.setPen(np);
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
            if (t.boxed) {
                const double pad = layout::kBoxPadMm;
                QPen bp(col);
                bp.setWidthF(0.35);
                bp.setJoinStyle(Qt::MiterJoin);
                p.setPen(bp);
                p.drawRect(QRectF(x0 - pad, t.y - cap - pad, wMm + 2 * pad, cap + 2 * pad));
            }
            continue;
        }
        QFont f(QStringLiteral("Microsoft YaHei"));
        f.setPointSizeF(t.sizePt / k);       // font sizes are device-relative; compensate for the painter scale
        f.setBold(t.bold);
        p.setFont(f);
        const QColor col = onWhite(QColor::fromRgbF(t.r, t.g, t.b), t.alpha);
        const QString s = QString::fromUtf8(t.utf8.c_str());
        // Measure at a large pixel size and scale down: metrics of a 0.6 pt font (the painter is scaled by k) are unreliable.
        QFont mf = f;
        mf.setPixelSize(1000);
        const double wMm = QFontMetricsF(mf).horizontalAdvance(s) / 1000.0 * (t.sizePt * layout::kPtMm);
        const double x0 = t.center ? t.x - wMm / 2 : t.x;
        p.setPen(col);
        p.drawText(QPointF(x0, t.y), s);
        if (t.boxed) {
            const double capMm = layout::kCapRatio * t.sizePt * layout::kPtMm, pad = layout::kBoxPadMm;
            QPen bp(col);
            bp.setWidthF(0.35);
            bp.setJoinStyle(Qt::MiterJoin);
            p.setPen(bp);
            p.setBrush(Qt::NoBrush);
            p.drawRect(QRectF(x0 - pad, t.y - capMm - pad, wMm + 2 * pad, capMm + 2 * pad));
        }
    }
}

}  // namespace

QString PdfExporterQt::write(const layout::Plan& plan, const QString& path, const std::function<bool(int, int)>& progress) {
    const QString tmp = path + ".part";
    std::vector<int> order;
    {
        // Runs on its own thread (export button) or the caller's (exportBlocking) - see RenderLock.h for why this
        // needs the same lock as plan computation's page thumbnails.
        std::lock_guard<std::mutex> renderLock(pageRenderMutex());
        QPdfWriter w(tmp);
        const int res = 1200;                       // dpi: 0.02 mm resolution, coordinates stay vector
        w.setResolution(res);
        w.setPdfVersion(QPagedPaintDevice::PdfVersion_1_6);
        w.setPageMargins(QMarginsF(0, 0, 0, 0));
        const double k = res / 25.4;                // painter units = millimetres
        QPainter p;
        // PDF page order: plan order, or (shuffle) overview first + the rest in random order.
        order.resize(plan.pages.size());
        std::iota(order.begin(), order.end(), 0);
        if (plan.shuffle) {
            std::random_device rd;
            std::mt19937_64 rng((static_cast<uint64_t>(rd()) << 32) ^ rd());
            auto mid = std::stable_partition(order.begin(), order.end(), [&](int i) { return plan.pages[i].overview; });
            std::shuffle(mid, order.end(), rng);
        }
        const int n = static_cast<int>(plan.pages.size());
        for (int i = 0; i < n; ++i) {
            const auto& pg = plan.pages[order[i]];
            w.setPageSize(QPageSize(QSizeF(pg.w, pg.h), QPageSize::Millimeter));
            if (i == 0) { if (!p.begin(&w)) return QStringLiteral("无法写入文件"); } else w.newPage();
            p.resetTransform();
            p.scale(k, k);
            if (plan.rasterDpi > 0) {
                // Flatten this page's pattern + text to a raster image first, then embed just that image - see
                // core/layout.h::Params::rasterDpi. The page itself (size, position on the sheet) stays exact mm
                // placement; only the pattern CONTENT inside it becomes pixels, so a reader can get back a picture
                // of the lines but not the clean 1:1 vector geometry a PLT needs to be re-cut from, while printing
                // identically to a vector page at this resolution.
                const double k2 = plan.rasterDpi / 25.4;
                const int pxW = std::max(1, static_cast<int>(std::ceil(pg.w * k2)));
                const int pxH = std::max(1, static_cast<int>(std::ceil(pg.h * k2)));
                QImage img(pxW, pxH, QImage::Format_RGB32);
                img.fill(Qt::white);
                img.setDotsPerMeterX(static_cast<int>(std::lround(plan.rasterDpi / 0.0254)));
                img.setDotsPerMeterY(static_cast<int>(std::lround(plan.rasterDpi / 0.0254)));
                QPainter ip(&img);
                ip.setRenderHint(QPainter::Antialiasing, true);
                ip.scale(k2, k2);
                drawPageContent(ip, pg, k2, plan.strokeNumbers);
                ip.end();
                p.drawImage(QRectF(0, 0, pg.w, pg.h), img);
            } else {
                drawPageContent(p, pg, k, plan.strokeNumbers);
            }
            if (progress && !progress(i + 1, n)) { p.end(); QFile::remove(tmp); return QStringLiteral("已取消"); }
        }
        p.end();
    }
    bool hinted = false;
#ifdef PLT_WITH_WM
    if (plan.shuffle) {
        std::vector<layouttable::Entry> tab;
        for (int idx : order) {
            const auto& pg = plan.pages[idx];
            tab.push_back(pg.overview ? layouttable::Entry{layouttable::kOverview, layouttable::kOverview}
                                      : layouttable::Entry{static_cast<uint16_t>(pg.row + 1), static_cast<uint16_t>(pg.col + 1)});   // 1-based, as documented
        }
        std::random_device rd;
        const uint64_t nonce = (static_cast<uint64_t>(rd()) << 32) ^ rd();
        hinted = layouttable::embed(tmp.toStdString(), layouttable::encode(tab, nonce, plan.inset), true);
    }
#endif
    if (!hinted) addNoScalingHint(tmp);
    QFile::remove(path);
    return QFile::rename(tmp, path) ? QString() : QStringLiteral("无法保存到目标位置");
}
