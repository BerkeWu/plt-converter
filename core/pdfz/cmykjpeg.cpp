#include "cmykjpeg.h"
#ifdef PDFZ_JPEG
#include <algorithm>
#include <cmath>
#include <csetjmp>
#include <cstdio>
extern "C" {
#include <jpeglib.h>
}

namespace pdfz {
namespace {
struct Err { jpeg_error_mgr pub; jmp_buf jb; };
void onError(j_common_ptr c) { longjmp(((Err*)c->err)->jb, 1); }
void onMessage(j_common_ptr, int) {}
}  // namespace

bool recodeCmykJpeg(const unsigned char* data, size_t size, int maxW, int maxH, int quality, Jpeg& out) {
    std::vector<unsigned char> px, sc;
    int w = 0, h = 0;
    unsigned char* mem = nullptr; unsigned long memSize = 0;
    {
        jpeg_decompress_struct d; Err e;
        d.err = jpeg_std_error(&e.pub); e.pub.error_exit = onError; e.pub.emit_message = onMessage;
        if (setjmp(e.jb)) { jpeg_destroy_decompress(&d); return false; }
        jpeg_create_decompress(&d);
        jpeg_mem_src(&d, data, (unsigned long)size);
        jpeg_read_header(&d, TRUE);
        if (d.num_components != 4) { jpeg_destroy_decompress(&d); return false; }
        d.out_color_space = JCS_CMYK;
        jpeg_start_decompress(&d);
        w = (int)d.output_width; h = (int)d.output_height;
        if (d.output_components != 4 || w <= 0 || h <= 0) { jpeg_destroy_decompress(&d); return false; }
        px.resize((size_t)w * h * 4);
        while (d.output_scanline < d.output_height) {
            JSAMPROW row = &px[(size_t)d.output_scanline * w * 4];
            jpeg_read_scanlines(&d, &row, 1);
        }
        jpeg_finish_decompress(&d);
        jpeg_destroy_decompress(&d);
    }
    if (maxW > 0 && maxH > 0 && (w > maxW * 11 / 10 || h > maxH * 11 / 10)) {   // area average (same as the other recoders)
        const double f = std::min(double(maxW) / w, double(maxH) / h);
        const int nw = std::max(1, int(w * f)), nh = std::max(1, int(h * f));
        sc.resize((size_t)nw * nh * 4);
        const double sx = double(w) / nw, sy = double(h) / nh;
        for (int y = 0; y < nh; ++y) {
            const double y0 = y * sy, y1 = (y + 1) * sy;
            for (int x = 0; x < nw; ++x) {
                const double x0 = x * sx, x1 = (x + 1) * sx;
                double acc[4] = {0, 0, 0, 0}, ws = 0;
                for (int yy = (int)y0; yy < std::min(h, (int)std::ceil(y1)); ++yy) {
                    const double wy = std::min(y1, yy + 1.0) - std::max(y0, (double)yy);
                    for (int xx = (int)x0; xx < std::min(w, (int)std::ceil(x1)); ++xx) {
                        const double ww = (std::min(x1, xx + 1.0) - std::max(x0, (double)xx)) * wy;
                        const unsigned char* p = &px[((size_t)yy * w + xx) * 4];
                        for (int k = 0; k < 4; ++k) acc[k] += p[k] * ww;
                        ws += ww;
                    }
                }
                unsigned char* q = &sc[((size_t)y * nw + x) * 4];
                for (int k = 0; k < 4; ++k) q[k] = (unsigned char)std::clamp((int)std::lround(acc[k] / ws), 0, 255);
            }
        }
        px.swap(sc); w = nw; h = nh;
    }
    {
        jpeg_compress_struct c; Err e;
        c.err = jpeg_std_error(&e.pub); e.pub.error_exit = onError; e.pub.emit_message = onMessage;
        if (setjmp(e.jb)) { jpeg_destroy_compress(&c); if (mem) free(mem); return false; }
        jpeg_create_compress(&c);
        jpeg_mem_dest(&c, &mem, &memSize);
        c.image_width = (JDIMENSION)w; c.image_height = (JDIMENSION)h;
        c.input_components = 4; c.in_color_space = JCS_CMYK;
        jpeg_set_defaults(&c);
        jpeg_set_colorspace(&c, JCS_YCCK);   // what Adobe tools write; the decoder undoes it exactly
        jpeg_set_quality(&c, quality, TRUE);
        for (int k = 0; k < 4; ++k) { c.comp_info[k].h_samp_factor = 1; c.comp_info[k].v_samp_factor = 1; }
        c.dct_method = JDCT_ISLOW;
        jpeg_start_compress(&c, TRUE);
        while (c.next_scanline < c.image_height) {
            JSAMPROW row = &px[(size_t)c.next_scanline * w * 4];
            jpeg_write_scanlines(&c, &row, 1);
        }
        jpeg_finish_compress(&c);
        jpeg_destroy_compress(&c);
    }
    out.w = w; out.h = h; out.comps = 4;
    out.bytes.assign(mem, mem + memSize);
    free(mem);
    return true;
}
}  // namespace pdfz
#else
namespace pdfz {
bool recodeCmykJpeg(const unsigned char*, size_t, int, int, int, Jpeg&) { return false; }
}
#endif
