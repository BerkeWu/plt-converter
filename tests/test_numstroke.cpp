// Stroke page numbers + shuffled page order + hidden layout table (docs/layout-table.md).
#include <QGuiApplication>
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <iostream>
#include <set>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include "../qt/PdfExporterQt.h"
#include "../core/plt.h"
#include "../core/numglyph.h"
#include "pdfz/layouttable.h"

static int fails = 0;
#define CHECK(c, m) do { if (!(c)) { ++fails; std::cerr << "FAIL: " << m << "\n"; } } while (0)

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    if (argc < 3) { std::cerr << "usage: test_numstroke in.plt outdir\n"; return 2; }
    const QString dir = QString::fromUtf8(argv[2]);
    plt::Document doc = plt::parseFile(argv[1]);
    auto mk = [&](bool stroke, bool shuf) {
        layout::Params p; p.overview = true; p.orient = layout::Orient::Landscape; p.pageNumbers = true;
        p.strokeNumbers = stroke; p.shuffle = shuf;
        return layout::buildPlan(doc, p);
    };
    // table round trip
    {
        std::vector<layouttable::Entry> e = {{layouttable::kOverview, layouttable::kOverview}, {3, 7}, {1, 1}};
        std::vector<layouttable::Entry> d;
        const std::string t = layouttable::encode(e, 0x1234567890abcdefull);
        CHECK(layouttable::decode(t, d) && d.size() == 3 && d[1].row == 3 && d[1].col == 7 && d[0].row == layouttable::kOverview, "table round trip");
        std::string bad = t; bad[12] = bad[12] == 'A' ? 'B' : 'A';
        CHECK(!layouttable::decode(bad, d), "corrupted table rejected");
        {
            double ins = 0; std::vector<layouttable::Entry> d2;
            const std::string t2 = layouttable::encode(e, 0xfedcba0987654321ull, 7.5);
            CHECK(layouttable::decode(t2, d2, &ins) && d2.size() == e.size() && std::abs(ins - 7.5) < 0.05, "HYL2 round trip carries the inset");
            CHECK(layouttable::decode(t, d2, &ins) && ins < 0, "HYL1 still readable (no inset)");
        }
    }
    CHECK(numglyph::canDraw("12-34") && !numglyph::canDraw("1a"), "glyph coverage");
    auto plText = mk(false, false), plStroke = mk(true, false), plShuf = mk(true, true);
    CHECK(!plText.shuffle && !plText.strokeNumbers && plStroke.strokeNumbers && !plStroke.shuffle && plShuf.shuffle, "plan flags");
    const QString fT = dir + "/text.pdf", fS = dir + "/stroke.pdf", fH = dir + "/shuffle.pdf";
    for (auto [pl, f] : {std::pair{&plText, fT}, std::pair{&plStroke, fS}, std::pair{&plShuf, fH}}) {
        const QString err = PdfExporterQt::write(*pl, f);
        CHECK(err.isEmpty(), "export " << f.toStdString() << " " << err.toStdString());
    }
    const qint64 sT = QFileInfo(fT).size(), sS = QFileInfo(fS).size(), sH = QFileInfo(fH).size();
    const int n = static_cast<int>(plShuf.pages.size());
    std::cout << "pages " << n << "  text " << sT << "  stroke " << sS << "  shuffle " << sH << "  (stroke-text = " << (sS - sT) << ")\n";
    CHECK(sS - sT <= 100 * 1024, "added bytes <= 100 KB");
    CHECK(sH - sT <= 100 * 1024, "added bytes (shuffle, incl. table) <= 100 KB");
    // shuffled file: page count, table, order
    QPDF q; q.processFile(fH.toStdString().c_str());
    CHECK(static_cast<int>(QPDFPageDocumentHelper(q).getAllPages().size()) == n, "page count");
    CHECK(q.getRoot().hasKey("/ViewerPreferences"), "ViewerPreferences kept");
    std::string txt; std::vector<layouttable::Entry> tab;
    CHECK(layouttable::read(fH.toStdString(), txt) && layouttable::decode(txt, tab) && static_cast<int>(tab.size()) == n, "table present");
    if (static_cast<int>(tab.size()) == n) {
        CHECK(tab[0].row == layouttable::kOverview, "overview first");
        std::set<std::pair<int, int>> a, b;
        for (const auto& pg : plShuf.pages) a.insert(pg.overview ? std::pair{-1, -1} : std::pair{pg.row, pg.col});
        for (const auto& e : tab) b.insert(e.row == layouttable::kOverview ? std::pair{-1, -1} : std::pair{int(e.row) - 1, int(e.col) - 1});
        CHECK(a == b, "table is a permutation of the plan's pages");
        bool same = true;
        for (int i = 1; i < n; ++i) if (tab[i].row != plShuf.pages[i].row + 1 || tab[i].col != plShuf.pages[i].col + 1) same = false;
        CHECK(n < 4 || !same, "order was actually shuffled");
    }
    std::string t2;
    CHECK(!layouttable::read(fT.toStdString(), t2), "unshuffled file carries no table");
    std::cout << (fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
