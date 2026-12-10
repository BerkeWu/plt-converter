// Re-encode a CMYK / YCCK JPEG (cover photos from Illustrator / InDesign) at a smaller size while keeping it CMYK:
// the raw sample values are decoded, averaged down and encoded again as they are, so the colour meaning
// (including Adobe's inverted convention and the PDF /Decode array) is untouched.
#pragma once
#include "pdfz.h"

namespace pdfz {
// maxW/maxH = target pixels (0 = keep the size). Returns false when libjpeg rejects the data.
bool recodeCmykJpeg(const unsigned char* data, size_t size, int maxW, int maxH, int quality, Jpeg& out);
}
