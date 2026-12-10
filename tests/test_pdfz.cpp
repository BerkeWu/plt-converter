// Core tests for the PDF compression module (no Qt).  Builds small PDFs with QPDF, compresses them, inspects the result.
#include "pdfz/pdfz.h"
#include <qpdf/Buffer.hh>
#include <qpdf/Pl_Buffer.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <random>
#include <sstream>

namespace fs = std::filesystem;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++fails; } } while (0)

static std::string pageContent(QPDF& q, int idx) {
    auto pages = QPDFPageDocumentHelper(q).getAllPages();
    Pl_Buffer pl("c");
    pages[idx].getObjectHandle().pipePageContents(&pl);
    pl.finish();
    std::unique_ptr<Buffer> b(pl.getBuffer());
    return std::string((const char*)b->getBuffer(), b->getSize());
}
static size_t count(const std::string& s, const std::string& what) {
    size_t n = 0, p = 0;
    while ((p = s.find(what, p)) != std::string::npos) { ++n; p += what.size(); }
    return n;
}

// A "merged pattern" page: the whole pattern (a big grid of small shapes) is drawn on every page and only clipped to the page.
static std::string patternStream(double, int cols, int rows) {
    std::ostringstream o;
    o << "q\n0 0 m\n595 0 l\n595 842 l\n0 842 l\nh\nW* n\n";
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c)
            o << "q\n0.75 0 0 -0.75 " << (20.0 + c * 12) << " " << (822.0 - r * 12) << " cm\n0 0 0 RG\n0.4 w\n0 0 m\n6 0 l\n6 6 l\n0 6 l\nh\nS\nQ\n";
    o << "Q\n";
    return o.str();
}

int main() {
    const fs::path dir = fs::temp_directory_path() / "pdfz_test";
    fs::create_directories(dir);
    const fs::path in = dir / "in.pdf", out = dir / "out.pdf";
    // ---- 1. cull + dedupe + strip
    {
        QPDF q; q.emptyPDF();
        QPDFPageDocumentHelper doc(q);
        for (int pg = 0; pg < 2; ++pg) {
            QPDFObjectHandle page = QPDFObjectHandle::parse("<< /Type /Page /MediaBox [0 0 595 842] /Resources << >> >>");
            page = q.makeIndirectObject(page);
            page.replaceKey("/Contents", QPDFObjectHandle::newStream(&q, patternStream(0, 60, 60)));
            page.replaceKey("/PieceInfo", QPDFObjectHandle::parse("<< /Illustrator << /Private << >> >> >>"));
            doc.addPage(QPDFPageObjectHelper(page), false);
        }
        QPDFWriter w(q, in.string().c_str()); w.setStaticID(true); w.write();
    }
    pdfz::Options opt; opt.level = pdfz::Level::High;
    auto r = pdfz::compress(in, out, opt);
    CHECK(r.ok);
    CHECK(r.pages == 2);
    std::printf("synthetic: %lld -> %lld\n", r.inBytes, r.outBytes);
    CHECK(r.outBytes > 0);   // this synthetic file is already tiny (identical shapes); the GUI skips outputs that are not smaller
    CHECK(r.culledOps > 0 && r.culledOps < r.totalOps);
    CHECK(r.sharedShapes >= 1 && r.shapeUses > 100);
    CHECK(r.pagesNotCulled == 0);
    {
        QPDF q; q.processFile(out.string().c_str());
        CHECK(QPDFPageDocumentHelper(q).getAllPages().size() == 2);
        std::string c = pageContent(q, 0);
        size_t uses = count(c, " Do");
        CHECK(uses >= 48 * 60 && uses <= 50 * 60);   // columns 0..47 are on the page (x = 20 + 12c <= 595); nothing visible may be dropped
        CHECK(c.find("PzS") != std::string::npos);
        CHECK(!QPDFPageObjectHelper(QPDFPageDocumentHelper(q).getAllPages()[0]).getObjectHandle().hasKey("/PieceInfo"));
    }
    // ---- 2. shapes far outside the page are removed, shapes inside stay (page 2 is shifted so most shapes are off the page)
    {
        QPDF q; q.emptyPDF();
        QPDFPageDocumentHelper doc(q);
        QPDFObjectHandle page = QPDFObjectHandle::parse("<< /Type /Page /MediaBox [0 0 200 200] /Resources << >> >>");
        page = q.makeIndirectObject(page);
        std::ostringstream o;
        o << "q\n1 0 0 1 0 0 cm\n";
        for (int i = 0; i < 100; ++i) o << (i * 30) << " " << (i * 30) << " m\n" << (i * 30 + 5) << " " << (i * 30 + 5) << " l\nS\n";
        o << "Q\n";
        page.replaceKey("/Contents", QPDFObjectHandle::newStream(&q, o.str()));
        doc.addPage(QPDFPageObjectHelper(page), false);
        QPDFWriter w(q, in.string().c_str()); w.write();
    }
    r = pdfz::compress(in, out, opt);
    CHECK(r.ok);
    {
        QPDF q; q.processFile(out.string().c_str());
        std::string c = pageContent(q, 0);
        // diagonal points (0,0) (30,30) ... (180,180) are inside [0,200]; the rest (210+) are outside, margin is a few points
        const size_t n = count(c, " m\n");
        CHECK(n >= 7 && n <= 8);
    }
    // ---- 3. a path used as a clip is never touched; unparsable page content is left as it is
    {
        QPDF q; q.emptyPDF();
        QPDFPageDocumentHelper doc(q);
        QPDFObjectHandle page = QPDFObjectHandle::parse("<< /Type /Page /MediaBox [0 0 100 100] /Resources << >> >>");
        page = q.makeIndirectObject(page);
        page.replaceKey("/Contents", QPDFObjectHandle::newStream(&q, "q\n500 500 10 10 re\nW n\n1 0 0 rg\n0 0 50 50 re\nf\nQ\n(unterminated string\n"));
        doc.addPage(QPDFPageObjectHelper(page), false);
        QPDFWriter w(q, in.string().c_str()); w.write();
    }
    r = pdfz::compress(in, out, opt);
    CHECK(r.ok);
    CHECK(r.pagesNotCulled == 1);
    {
        QPDF q; q.processFile(out.string().c_str());
        CHECK(pageContent(q, 0).find("unterminated") != std::string::npos);
    }
    // ---- 4. images: recoded at Medium, untouched at High
    {
        QPDF q; q.emptyPDF();
        QPDFPageDocumentHelper doc(q);
        QPDFObjectHandle page = QPDFObjectHandle::parse("<< /Type /Page /MediaBox [0 0 300 300] /Resources << >> >>");
        page = q.makeIndirectObject(page);
        std::string pix(600 * 600 * 3, 0);
        std::mt19937 rng(1);
        for (auto& ch : pix) ch = (char)(rng() & 0xff);   // noise: does not compress, so the "not worth it" check passes
        QPDFObjectHandle img = QPDFObjectHandle::newStream(&q, pix);
        img.getDict().replaceKey("/Type", QPDFObjectHandle::newName("/XObject"));
        img.getDict().replaceKey("/Subtype", QPDFObjectHandle::newName("/Image"));
        img.getDict().replaceKey("/Width", QPDFObjectHandle::newInteger(600));
        img.getDict().replaceKey("/Height", QPDFObjectHandle::newInteger(600));
        img.getDict().replaceKey("/ColorSpace", QPDFObjectHandle::newName("/DeviceRGB"));
        img.getDict().replaceKey("/BitsPerComponent", QPDFObjectHandle::newInteger(8));
        auto res = QPDFObjectHandle::newDictionary();
        auto xo = QPDFObjectHandle::newDictionary();
        xo.replaceKey("/Im0", img);
        res.replaceKey("/XObject", xo);
        page.replaceKey("/Resources", res);
        page.replaceKey("/Contents", QPDFObjectHandle::newStream(&q, "q\n150 0 0 150 10 10 cm\n/Im0 Do\nQ\n"));
        doc.addPage(QPDFPageObjectHelper(page), false);
        QPDFWriter w(q, in.string().c_str()); w.write();
    }
    int seenMaxW = -1;
    opt.recoder = [&](const pdfz::RawImage& im, int maxW, int maxH, int quality, pdfz::Jpeg& o) {
        seenMaxW = maxW; (void)maxH; (void)quality;
        CHECK(im.w == 600 && im.comps == 3 && im.data.size() == 600u * 600 * 3);
        o.w = 300; o.h = 300; o.comps = 3; o.bytes.assign(5000, 'x');
        return true;
    };
    opt.level = pdfz::Level::High;
    r = pdfz::compress(in, out, opt);
    CHECK(r.ok && r.imagesRecoded == 0);
    opt.level = pdfz::Level::Medium;
    r = pdfz::compress(in, out, opt);
    CHECK(r.ok && r.imagesRecoded == 1);
    CHECK(seenMaxW == (int)std::ceil(150.0 / 72 * 300));   // displayed 150 pt wide at 300 dpi
    CHECK(r.outBytes < 20000);
    // ---- 4b. an image painted through a tiling pattern: display size = image matrix x pattern matrix (400 x 0.5 = 200 pt)
    {
        QPDF q; q.emptyPDF();
        QPDFPageDocumentHelper doc(q);
        QPDFObjectHandle page = QPDFObjectHandle::parse("<< /Type /Page /MediaBox [0 0 300 300] /Resources << >> >>");
        page = q.makeIndirectObject(page);
        std::string pix(600 * 600 * 3, 0);
        std::mt19937 rng(2);
        for (auto& ch : pix) ch = (char)(rng() & 0xff);
        QPDFObjectHandle img = QPDFObjectHandle::newStream(&q, pix);
        auto id = img.getDict();
        id.replaceKey("/Type", QPDFObjectHandle::newName("/XObject"));
        id.replaceKey("/Subtype", QPDFObjectHandle::newName("/Image"));
        id.replaceKey("/Width", QPDFObjectHandle::newInteger(600));
        id.replaceKey("/Height", QPDFObjectHandle::newInteger(600));
        id.replaceKey("/ColorSpace", QPDFObjectHandle::newName("/DeviceRGB"));
        id.replaceKey("/BitsPerComponent", QPDFObjectHandle::newInteger(8));
        QPDFObjectHandle pat = QPDFObjectHandle::newStream(&q, "q\n400 0 0 400 0 0 cm\n/Im0 Do\nQ\n");
        auto pd = pat.getDict();
        pd.replaceKey("/Type", QPDFObjectHandle::newName("/Pattern"));
        pd.replaceKey("/PatternType", QPDFObjectHandle::newInteger(1));
        pd.replaceKey("/PaintType", QPDFObjectHandle::newInteger(1));
        pd.replaceKey("/TilingType", QPDFObjectHandle::newInteger(1));
        pd.replaceKey("/BBox", QPDFObjectHandle::parse("[0 0 400 400]"));
        pd.replaceKey("/XStep", QPDFObjectHandle::newInteger(400));
        pd.replaceKey("/YStep", QPDFObjectHandle::newInteger(400));
        pd.replaceKey("/Matrix", QPDFObjectHandle::parse("[0.5 0 0 0.5 0 0]"));
        auto pxo = QPDFObjectHandle::newDictionary(); pxo.replaceKey("/Im0", img);
        auto pres = QPDFObjectHandle::newDictionary(); pres.replaceKey("/XObject", pxo);
        pd.replaceKey("/Resources", pres);
        auto pats = QPDFObjectHandle::newDictionary(); pats.replaceKey("/P0", pat);
        auto res = QPDFObjectHandle::newDictionary(); res.replaceKey("/Pattern", pats);
        page.replaceKey("/Resources", res);
        page.replaceKey("/Contents", QPDFObjectHandle::newStream(&q, "/Pattern cs\n/P0 scn\n0 0 300 300 re\nf\n"));
        doc.addPage(QPDFPageObjectHelper(page), false);
        QPDFWriter w(q, in.string().c_str()); w.write();
    }
    seenMaxW = -1;
    r = pdfz::compress(in, out, opt);
    CHECK(r.ok && r.imagesRecoded == 1);
    CHECK(seenMaxW == (int)std::ceil(200.0 / 72 * 300));
    // ---- 4c. runs of "q 1 0 0 1 x y cm <path> Q" blocks become relative moves; empty blocks vanish; a block that sets colour stays apart
    {
        QPDF q; q.emptyPDF();
        QPDFPageDocumentHelper doc(q);
        QPDFObjectHandle page = QPDFObjectHandle::parse("<< /Type /Page /MediaBox [0 0 300 300] /Resources << >> >>");
        page = q.makeIndirectObject(page);
        std::string c = "0 0 0 rg\n";
        const char* xs[] = {"10", "20", "30.5"};
        for (const char* x : xs) c += std::string("q\n1 0 0 1 ") + x + " 50 cm\n0 0 m\n5 0 l\n5 5 l\nh\nf\nQ\n";
        c += "q\n1 0 0 1 40 50 cm\nQ\n";
        c += "q\n1 0 0 1 50 50 cm\n1 0 0 rg\n0 0 5 5 re\nf\nQ\n";
        page.replaceKey("/Contents", QPDFObjectHandle::newStream(&q, c));
        doc.addPage(QPDFPageObjectHelper(page), false);
        QPDFWriter w(q, in.string().c_str()); w.write();
    }
    opt.level = pdfz::Level::High; opt.recoder = nullptr; opt.dedupe = false;
    r = pdfz::compress(in, out, opt);
    CHECK(r.ok && r.relBlocks == 4);
    {
        QPDF q; q.processFile(out.string().c_str());
        const std::string c = pageContent(q, 0);
        CHECK(c.find("1 0 0 1 10 50 cm") != std::string::npos);
        CHECK(c.find("1 0 0 1 10 0 cm") != std::string::npos);      // 20 - 10
        CHECK(c.find("1 0 0 1 10.5 0 cm") != std::string::npos);    // 30.5 - 20
        CHECK(c.find("1 0 0 1 50 50 cm") != std::string::npos);     // the colour-setting block is not joined
    }
    // ---- 5. output must not overwrite the input
    r = pdfz::compress(in, in, opt);
    CHECK(!r.ok);
    fs::remove_all(dir);
    std::printf(fails ? "pdfz: %d FAILED\n" : "pdfz: all passed\n", fails);
    return fails ? 1 : 0;
}
