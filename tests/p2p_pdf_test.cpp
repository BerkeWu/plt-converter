// End-to-end: PDF -> Qt PDF render -> C++ core -> PLT.  usage: p2p_pdf_test in.pdf out.plt [all]
#include "p2p_qtpdf.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <cstdio>
#include <fstream>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv); if (argc < 3) return 2;
    const bool keepAll = argc > 3 && QString(argv[3]) == "all";
    QElapsedTimer tm; tm.start(); std::vector<p2p::PageImage> pages; QString err;
    if (!p2p::renderPdf(QString::fromUtf8(argv[1]), pages, &err)) { std::fprintf(stderr, "%s\n", qPrintable(err)); return 1; }
    std::printf("rendered %zu pages @%.0f dpi (%lld ms)\n", pages.size(), pages[0].dpi, tm.elapsed());
    auto plan = p2p::planFromLabels(pages);
    std::vector<const p2p::PageImage*> ptrs; if (plan) for (int i : plan->keep) ptrs.push_back(&pages[i]); else for (auto& p : pages) ptrs.push_back(&p);
    p2p::PreppedSet set = p2p::prepare(ptrs);
    p2p::Layout L = plan ? p2p::labelLayout(set, plan->cells) : p2p::inferLayout(set);
    if (plan) std::printf("labels %dx%d padded %d excluded %zu\n", plan->rows, plan->cols, plan->padded, plan->excluded.size());
    else std::printf("auto layout %dx%d lead %d trail %d ok %d conf %.3f\n", L.grid.rows, L.grid.cols, L.best.lead, L.best.trail, L.ok, L.confidence);
    p2p::FinishOpts fo; fo.keepOuter = true; fo.keepAll = keepAll;
    p2p::Result r = p2p::finish(set, L, fo);
    std::ofstream(argv[2], std::ios::binary) << r.plt;
    std::printf("ow2 H %d V %d lines %zu %.0fx%.0f mm (%lld ms)\n", r.ow2.H, r.ow2.V, r.lines.size(), r.widthMm, r.heightMm, tm.elapsed());
}
