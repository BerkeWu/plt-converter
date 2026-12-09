// JPEG recoder for pdfz (QImage based: scale, CMYK -> RGB, encode). Qt Gui only; thread safe.
#pragma once
#include "pdfz/pdfz.h"
namespace zipui {
bool qtRecoder(const pdfz::RawImage& in, int maxW, int maxH, int quality, pdfz::Jpeg& out);
}
