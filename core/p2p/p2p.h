// PDF -> PLT restoration core, C++17, Qt-free.
// Faithful port of core/p2p_prep.js, p2p_match.js, p2p_labels.js, p2p.js, p2p_trace.js and pltwrite.js (JS stays the reference; see tests/).
// Input is a set of rendered page bitmaps (+ optional text items); output is polylines in mm and the PLT text.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace p2p {

struct TextItem { std::string str; double x = 0, y = 0, fs = 0; };   // x,y: baseline start in page px (y down); fs: font size in px
struct PageImage {
    int w = 0, h = 0;
    double dpi = 150;
    std::vector<uint8_t> rgb;          // w*h*3
    std::vector<TextItem> texts;
};

struct Rect { int x0 = 0, y0 = 0, x1 = 0, y1 = 0; bool framed = false; };
constexpr int NONE = INT32_MIN;        // JS null for a frame side
struct Frame { int x0 = NONE, x1 = NONE, y0 = NONE, y1 = NONE; bool top = false, bottom = false, left = false, right = false; };
struct FrameConsensus { int top = NONE, bottom = NONE, left = NONE, right = NONE; double thick = 2; };

struct Prepped {
    const PageImage* pg = nullptr;
    double frameThick = 2;
    std::vector<uint8_t> ink, col, cl, clcol, dil, dil2;
    Frame frame;
    Rect valid, validClean;
};
struct PreppedSet {
    std::vector<std::shared_ptr<Prepped>> pages;   // shared so that subsets (skipped sheets) are cheap
    FrameConsensus frameConsensus;
    int removedBoilerplate = 0;
};

// ---- labels
struct LabelPlan { std::vector<int> keep; std::vector<std::vector<int>> cells; std::vector<int> excluded; int rows = 0, cols = 0, padded = 0; };
std::optional<LabelPlan> planFromLabels(const std::vector<PageImage>& pages);

// ---- prep
PreppedSet prepare(const std::vector<const PageImage*>& pages, bool keepBoilerplate = false);

// ---- matching
struct SeamRes { double c = 0; bool hasF = false; double f = 0; int n = 0; int dy = 0; };
class SeamCache {
public:
    SeamCache(const PreppedSet* set, int maxOw, int dyMax) : set_(set), maxOw_(maxOw), dyMax_(dyMax) {}
    SeamRes at(int i, int j, int axis, int ow);
    const PreppedSet* set_;
    int maxOw_, dyMax_;
private:
    std::map<std::tuple<int, int, int>, std::vector<double>> runs_;
    std::map<std::tuple<int, int, int, int>, SeamRes> res_;
    const std::vector<double>& runs(int i, int axis, int side);
};
struct Hyp { int lead = 0, trail = 0, rows = 1, cols = 1; bool colMajor = true; };
struct Grid { int rows = 0, cols = 0; std::vector<std::vector<int>> cells; };
struct Overlap { int H = 0, V = 0; };
struct Layout {
    bool ok = false, manual = false, lock = false, labelled = false;
    double confidence = 0, margin = 0;
    Hyp best;
    Grid grid;
    Overlap overlapPx;
    std::vector<int> excluded;
    std::shared_ptr<SeamCache> cache;
};
Layout inferLayout(const PreppedSet& prepped, double maxOverlapMm = 25);
Layout labelLayout(const PreppedSet& prepped, const std::vector<std::vector<int>>& cells, double maxOverlapMm = 25);
struct ManualOpts { int rows = 1, cols = 1, lead = 0, trail = 0; bool colMajor = false, lock = false; double overlapHMm = 0, overlapVMm = 0; };
Layout manualLayout(const PreppedSet& prepped, const ManualOpts& o);
std::vector<std::vector<int>> cellsOf(const Hyp& h);

// ---- finish
struct FinishOpts { bool keepOuter = false, keepAll = false, widen = false; };
struct Polyline { std::vector<std::pair<double, double>> pts; };   // mm, y down
struct Result {
    Overlap ow2;
    std::vector<Polyline> lines;
    std::string plt;
    double widthMm = 0, heightMm = 0;
};
Result finish(const PreppedSet& prepped, Layout& layout, const FinishOpts& opts);
std::string writePlt(const std::vector<Polyline>& lines, double heightMm);

// margin of the valid rectangle inside a sheet, mm (engine.js p2pInset)
std::pair<double, double> insetMm(const PreppedSet& prepped);

}  // namespace p2p
