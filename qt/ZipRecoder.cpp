// JPEG recoder for core/pdfz built on QImage (Qt Gui only, no widgets).
#include "ZipRecoder.h"
#include <QBuffer>
#include <QImage>
#include <cstring>

namespace zipui {
bool qtRecoder(const pdfz::RawImage& in, int maxW, int maxH, int quality, pdfz::Jpeg& out) {
    if (in.w <= 0 || in.h <= 0 || (in.comps != 1 && in.comps != 3 && in.comps != 4)) return false;
    QImage img;
    int outComps = in.comps == 1 ? 1 : 3;
    if (in.jpeg) {   // an existing JPEG: decode, (maybe) shrink, encode again
        if (in.comps == 4 || !img.loadFromData(in.data.data(), (uint)in.data.size(), "JPEG")) return false;
        if (img.width() != in.w || img.height() != in.h) return false;
        if (in.comps == 1) { if (img.format() != QImage::Format_Grayscale8) img = img.convertToFormat(QImage::Format_Grayscale8); }
        else if (img.format() != QImage::Format_RGB888) img = img.convertToFormat(QImage::Format_RGB888);
    } else if ((size_t)in.w * in.h * in.comps != in.data.size()) return false;
    else if (in.comps == 1) {
        img = QImage(in.w, in.h, QImage::Format_Grayscale8);
        for (int y = 0; y < in.h; ++y) std::memcpy(img.scanLine(y), in.data.data() + (size_t)y * in.w, (size_t)in.w);
    } else {
        img = QImage(in.w, in.h, QImage::Format_RGB888);
        for (int y = 0; y < in.h; ++y) {
            uchar* d = img.scanLine(y);
            const unsigned char* s = in.data.data() + (size_t)y * in.w * in.comps;
            if (in.comps == 3) std::memcpy(d, s, (size_t)in.w * 3);
            else
                for (int x = 0; x < in.w; ++x, s += 4, d += 3) {   // DeviceCMYK (not inverted) -> RGB
                    const int k = 255 - s[3];
                    d[0] = (uchar)((255 - s[0]) * k / 255);
                    d[1] = (uchar)((255 - s[1]) * k / 255);
                    d[2] = (uchar)((255 - s[2]) * k / 255);
                }
        }
    }
    if (maxW > 0 && maxH > 0 && (img.width() > maxW * 11 / 10 || img.height() > maxH * 11 / 10)) {
        const double f = std::min(double(maxW) / img.width(), double(maxH) / img.height());
        img = img.scaled(std::max(1, int(img.width() * f)), std::max(1, int(img.height() * f)), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    QByteArray ba;
    QBuffer buf(&ba);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "JPEG", quality)) return false;
    out.w = img.width(); out.h = img.height(); out.comps = outComps;
    out.bytes.assign(ba.begin(), ba.end());
    return true;
}

}  // namespace zipui
