// PDF compression for pattern PDFs (vector files).  Depends on QPDF, not on Qt.
// What it does (all of it keeps the printed result identical; only the image step is lossy, and only at Medium/Low):
//  1. drops drawing commands whose geometry lies completely outside the page (merged / tiled pattern PDFs repeat the
//     whole pattern on every page and only clip it),
//  2. merges identical small shapes (dots, ticks, glyph outlines drawn again and again) into one shared form,
//  3. removes data a reader never needs (Illustrator private data, thumbnails, XMP, page piece-info),
//  4. cuts embedded TrueType fonts down to the glyphs the pages really use (lossless; same glyph ids, so text is untouched),
//  5. recompresses big raster images as JPEG (Medium/Low), through a callback supplied by the GUI layer,
//  6. rewrites the file with object streams and maximum deflate.
#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace pdfz {

enum class Level { High, Medium, Low };   // High = lossless only

struct RawImage {
    int w = 0, h = 0, comps = 0;
    bool jpeg = false;                 // data holds an existing JPEG file (comps = 1 or 3) instead of raw 8-bit samples
    std::vector<unsigned char> data;   // raw samples: comps 1 (gray), 3 (RGB), 4 (CMYK)
};
struct Jpeg { int w = 0, h = 0, comps = 0; std::vector<unsigned char> bytes; };      // comps 1 or 3
// Scale to at most maxW x maxH pixels (0 = keep the size) and encode as JPEG. Return false to keep the original image.
using ImageRecoder = std::function<bool(const RawImage&, int maxW, int maxH, int quality, Jpeg& out)>;

struct Options {
    Level level = Level::Medium;
    ImageRecoder recoder;       // empty = images are left alone
    bool dedupe = true;
    bool subsetFonts = true;    // keep only the glyphs the document uses in embedded TrueType fonts (lossless; needs HarfBuzz at build time)
    bool cmykJpeg = true;       // shrink CMYK JPEG photos (needs libjpeg at build time; keeps them CMYK)
    bool dropOutputIntent = true;   // the embedded CMYK printing profile (~0.5 MB) is not used for drawing
    bool dedupeStreams = true;      // identical embedded font programs referenced many times are stored once
    bool relativeOffsets = true;    // runs of 'q 1 0 0 1 x y cm ... Q' blocks become relative moves (same result, compresses far better)
    bool bestDeflate = true;    // Zopfli for the streams we write (when built with it); a few seconds slower per file
    int roundDecimals = -1;     // decimals kept in path coordinates / matrices; -1 = by level (3 for High/Medium, 1 for Low)
};

struct Result {
    bool ok = false;
    std::string error;
    long long inBytes = 0, outBytes = 0;
    int pages = 0;
    long long culledOps = 0, totalOps = 0;   // path segments removed / seen
    int sharedShapes = 0;                    // distinct shapes turned into shared forms
    long long shapeUses = 0;                 // places that now refer to them
    int imagesRecoded = 0;
    long long relBlocks = 0;                 // shape blocks written as relative moves
    int streamsMerged = 0;                   // duplicate font programs removed
    int fontsSubset = 0;                     // embedded font programs reduced to the glyphs in use
    int pagesNotCulled = 0;                  // pages whose content could not be parsed safely (left unchanged)
    std::vector<std::string> notes;
};

Result compress(const std::filesystem::path& in, const std::filesystem::path& out, const Options& opt = {});

// Parameters used for a level (exposed for the UI / tests)
struct ImageParams { int dpi; int quality; };
ImageParams imageParams(Level l);

}  // namespace pdfz
