// PDF -> PLT page: recognition + export on sample PDFs, and regression for the odd-size-page crash.
#include <QApplication>
#include <QEventLoop>
#include <QFile>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include "Pdf2PltPage.h"
#include "PdfExporterQt.h"
#include "plt.h"
#include "layout.h"
#include <QDir>

static int fails = 0;
#define CHECK(c, m) do { if (c) std::printf("  ok: %s\n", m); else { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)

static bool load(Pdf2PltPage& p, const QString& f) {
    QEventLoop loop; bool ok = false;
    QObject::connect(&p, &Pdf2PltPage::recognitionFinished, &loop, [&](bool o) { ok = o; loop.quit(); });
    QTimer::singleShot(240000, &loop, &QEventLoop::quit);
    p.loadPdf(f);
    loop.exec();
    return ok;
}

// A few normal-looking sheets plus a tiny 43x16 pt page in the middle - used to crash the old build.
static QString makeOdd(const QString& dir) {
    const QString path = dir + "/odd.pdf";
    QPdfWriter w(path);
    w.setResolution(72);
    for (int i = 0; i < 4; ++i) {
        const bool tiny = i == 2;
        w.setPageSize(QPageSize(tiny ? QSizeF(43, 16) : QSizeF(595, 842), QPageSize::Point));
        if (i) w.newPage();
        QPainter p(&w);
        p.setPen(QPen(Qt::black, 2));
        p.drawLine(10, 10, tiny ? 30 : 500, tiny ? 12 : 700);
        p.drawRect(5, 5, tiny ? 30 : 580, tiny ? 8 : 820);
    }
    return path;
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    const QString data = QStringLiteral(PLT_TEST_DATA);
    QTemporaryDir tmp;
    {
        Pdf2PltPage p;
        CHECK(load(p, data + "/auto_7pages.pdf"), "auto_7pages: recognised");
        CHECK(p.recognised() && p.pageCount() == 7, "7 pages");
        const QString out = tmp.path() + "/a.plt";
        CHECK(!p.generate(out).isEmpty() && QFile(out).size() > 100, "PLT written");
        // hand arrangement: swap two sheets, then insert a blank sheet; export must still work and not crash
        const int r0 = p.rows(), c0 = p.cols();
        p.swapCellsForTest(0, 0, r0 - 1, c0 - 1);
        CHECK(p.hasManualCells(), "swapping cells creates a manual arrangement");
        CHECK(!p.generate(tmp.path() + "/sw.plt").isEmpty(), "export after swap");
        p.blankCellForTest(0, 0, true);
        CHECK(p.rows() * p.cols() >= 8, "insert blank sheet grows the grid");
        CHECK(!p.generate(tmp.path() + "/bl.plt").isEmpty(), "export after inserting a blank sheet");
        if (const QByteArray d = qgetenv("PLT_SHOT_DIR"); !d.isEmpty()) {
            p.resize(1280, 760); p.show(); p.grab().save(QString::fromUtf8(d) + "/p2p_s2.png");
            p.previewForTest(); QEventLoop l; QObject::connect(&p, &Pdf2PltPage::previewReady, &l, &QEventLoop::quit); QTimer::singleShot(60000, &l, &QEventLoop::quit); l.exec();
            p.grab().save(QString::fromUtf8(d) + "/p2p_s3.png");
        }
    }
    {
        Pdf2PltPage p;
        CHECK(load(p, makeOdd(tmp.path())), "odd-size pages: recognition finished without crashing");
        p.generate(tmp.path() + "/b.plt");
        CHECK(true, "odd-size pages: export did not crash");
    }
    {   // PLT -> PDF (shuffled, with the hidden HYL2 table) -> PDF -> PLT: the table must be used and give the exact grid
        const QString src = data + "/DZ231101儿童中式背心__100码_纸宽门幅110cm_.plt";
        plt::Document doc = plt::parseFile(src.toStdString());
        layout::Params lp; lp.overview = true; lp.orient = layout::Orient::Landscape; lp.pageNumbers = true; lp.strokeNumbers = true; lp.shuffle = true;
        const layout::Plan plan = layout::buildPlan(doc, lp);
        const QString pdf = tmp.path() + "/shuf.pdf";
        CHECK(PdfExporterQt::write(plan, pdf).isEmpty(), "exported a shuffled PDF");
        Pdf2PltPage p;
        CHECK(load(p, pdf), "shuffled PDF recognised");
        CHECK(p.fromTable() && p.labelled(), "recognised from the hidden table");
        CHECK(p.rows() == plan.ny && p.cols() == plan.nx, "grid size from the table matches the layout");
        CHECK(!p.generate(tmp.path() + "/c.plt").isEmpty() && p.resultWidthMm() > 100, "PLT restored");
    }
    std::printf(fails ? "P2PGUI FAILED\n" : "P2PGUI ALL PASSED\n");
    return fails ? 1 : 0;
}
