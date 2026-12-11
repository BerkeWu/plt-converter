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
    }
    {
        Pdf2PltPage p;
        CHECK(load(p, makeOdd(tmp.path())), "odd-size pages: recognition finished without crashing");
        p.generate(tmp.path() + "/b.plt");
        CHECK(true, "odd-size pages: export did not crash");
    }
    std::printf(fails ? "P2PGUI FAILED\n" : "P2PGUI ALL PASSED\n");
    return fails ? 1 : 0;
}
