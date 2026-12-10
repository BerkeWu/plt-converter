// pdfzip: command line front end of the PDF compression module.  pdfzip 输入.pdf -o 输出.pdf [--level high|medium|low]
#include "pdfz/pdfz.h"
#ifdef PDFZIP_WITH_QT
#include "ZipRecoder.h"
#include <QCoreApplication>
#endif
#include <cstdio>
#include <cstring>
#include <string>
int main(int argc, char** argv) {
    if (argc < 4) { std::fprintf(stderr, "用法: pdfzip 输入.pdf -o 输出.pdf [--level high|medium|low] [--no-dedupe]\n"); return 2; }
#ifdef PDFZIP_WITH_QT
    QCoreApplication app(argc, argv);
#endif
    std::filesystem::path in = std::filesystem::u8path(argv[1]), out;
    pdfz::Options o; o.level = pdfz::Level::Medium;
#ifdef PDFZIP_WITH_QT
    o.recoder = zipui::qtRecoder;
#endif
    for (int i = 2; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-o") && i + 1 < argc) out = std::filesystem::u8path(argv[++i]);
        else if (!std::strcmp(argv[i], "--level") && i + 1 < argc) { std::string l = argv[++i]; o.level = l == "high" ? pdfz::Level::High : l == "low" ? pdfz::Level::Low : pdfz::Level::Medium; }
        else if (!std::strcmp(argv[i], "--no-dedupe")) o.dedupe = false;
        else if (!std::strcmp(argv[i], "--round") && i + 1 < argc) o.roundDecimals = std::atoi(argv[++i]);
    }
    auto r = pdfz::compress(in, out, o);
    if (!r.ok) { std::fprintf(stderr, "失败: %s\n", r.error.c_str()); return 1; }
    std::printf("%lld -> %lld (%.1f%%)  页 %d  线段 %lld/%lld 已剔除  共用符号 %d（引用 %lld 处）  图片 %d  相对位移块 %lld  合并字体流 %d  字体精简 %d  未处理页 %d\n", r.inBytes, r.outBytes,
                100.0 * r.outBytes / std::max<long long>(r.inBytes, 1), r.pages, r.culledOps, r.totalOps, r.sharedShapes, r.shapeUses, r.imagesRecoded, r.relBlocks, r.streamsMerged, r.fontsSubset, r.pagesNotCulled);
    return 0;
}
