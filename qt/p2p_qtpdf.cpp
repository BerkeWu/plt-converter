#include "p2p_qtpdf.h"
#include <QImage>
#include <QPainter>
#include <QtGlobal>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace p2p {

int chooseDpi(const std::vector<std::pair<double, double>>& sizes, int maxDpi, double budgetPx) {
    double area = 0; for (const auto& s : sizes) area += (s.first / 72) * (s.second / 72);
    const double dpi = std::sqrt(budgetPx / std::max(area, 1e-6));
    return (int)std::max(60.0, std::min((double)maxDpi, std::floor(dpi)));
}

// words of the page text with their position (px, y down, bottom of the glyph box) and height as font-size proxy
static void pageTexts(QPdfDocument& doc, int page, double dpi, std::vector<TextItem>& out) {
    const QString all = doc.getAllText(page).text();
    if (all.isEmpty() || all.size() > 20000) return;
    const double k = dpi / 72.0; int i = 0; const int n = all.size(); int count = 0;
    while (i < n && count < 600) {
        while (i < n && all[i].isSpace()) i++;
        int j = i; while (j < n && !all[j].isSpace()) j++;
        if (j > i) {
            const QPdfSelection sel = doc.getSelectionAtIndex(page, i, j - i);
            const QRectF b = sel.boundingRectangle();
            if (sel.isValid() && !b.isEmpty()) {
                TextItem t; t.str = all.mid(i, j - i).toStdString(); t.x = b.left() * k; t.y = b.bottom() * k; t.fs = b.height() * k;
                out.push_back(std::move(t)); count++;
            }
        }
        i = j;
    }
}

bool renderPdf(const QString& path, std::vector<PageImage>& out, QString* err, const std::function<bool(int, int)>& progress) {
    QPdfDocument doc;
    if (doc.load(path) != QPdfDocument::Error::None) { if (err) *err = QStringLiteral("无法打开 PDF"); return false; }
    const int n = doc.pageCount(); std::vector<std::pair<double, double>> sizes;
    for (int i = 0; i < n; i++) { const QSizeF s = doc.pagePointSize(i); sizes.push_back({s.width(), s.height()}); }
    static const int maxDpi = qEnvironmentVariableIsSet("P2P_MAXDPI") ? qgetenv("P2P_MAXDPI").toInt() : 200; static const double budget = qEnvironmentVariableIsSet("P2P_BUDGET") ? qgetenv("P2P_BUDGET").toDouble() : 160e6;
    const int dpi = chooseDpi(sizes, maxDpi, budget);
    out.clear(); out.reserve(n);
    for (int i = 0; i < n; i++) {
        const double sc = dpi / 72.0; const int w = (int)std::ceil(sizes[i].first * sc), h = (int)std::ceil(sizes[i].second * sc);
        QImage img = doc.render(i, QSize(w, h));
        if (img.isNull()) { if (err) *err = QStringLiteral("第 %1 页渲染失败").arg(i + 1); return false; }
        {   // pages may render with a transparent background: composite onto white (pdf.js draws on a white canvas)
            QImage base(img.size(), QImage::Format_RGB32); base.fill(Qt::white);
            QPainter pt(&base); pt.drawImage(0, 0, img); pt.end(); img = base.convertToFormat(QImage::Format_RGB888);
        }
        static const double gam = qEnvironmentVariableIsSet("P2P_GAMMA") ? qgetenv("P2P_GAMMA").toDouble() : 1.2;   // calibrated: pdfium draws hairlines lighter than pdf.js
        PageImage p; p.w = w; p.h = h; p.dpi = dpi; p.rgb.resize((size_t)w * h * 3);
        for (int y = 0; y < h; y++) std::copy_n(img.constScanLine(y), (size_t)w * 3, p.rgb.data() + (size_t)y * w * 3);
        if (gam != 1.0) { uint8_t lut[256]; for (int v = 0; v < 256; v++) lut[v] = (uint8_t)std::lround(255.0 * std::pow(v / 255.0, gam)); for (auto& b : p.rgb) b = lut[b]; }
        pageTexts(doc, i, dpi, p.texts);
        out.push_back(std::move(p));
        if (progress && !progress(i + 1, n)) return false;
    }
    return true;
}

}  // namespace p2p
