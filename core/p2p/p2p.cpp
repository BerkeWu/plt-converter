// Port of core/p2p_match.js, core/p2p.js (compose/finish), core/p2p_trace.js and core/pltwrite.js.
#include "p2p.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>

namespace p2p {

static inline int rnd(double v) { return (int)std::floor(v + 0.5); }

// ---------------------------------------------------------------------------------------------- matching
namespace {
struct Axis {
    int lo, hi, c0, c1; const Prepped* p; int axis;
    // OOB reads count as "no ink" (like the JS reference, where out-of-range typed-array reads give undefined): pages of
    // differing size / tiny odd pages used to read past the buffer here and crash.
    bool at(const std::vector<uint8_t>& v, int c, int k) const {
        const int w = p->pg->w, h = p->pg->h;
        const int x = axis == 1 ? c : k, y = axis == 1 ? k : c;
        if (x < 0 || y < 0 || x >= w || y >= h) return false;
        const size_t i = (size_t)y * w + x;
        return i < v.size() && v[i];
    }
    bool ink(int c, int k) const { return at(p->ink, c, k); }
    bool dil(int c, int k) const { return at(p->dil2, c, k); }
};
Axis axisInfo(const Prepped& p, int axis) {
    const Rect& v = p.valid;
    return axis == 1 ? Axis{v.x0, v.x1, v.y0, v.y1, &p, 1} : Axis{v.y0, v.y1, v.x0, v.x1, &p, 0};
}
}  // namespace

static std::vector<double> edgeRuns(const Prepped& p, int axis, int side) {   // side 1 = 'hi'
    const Axis a = axisInfo(p, axis); const int cA = side == 1 ? a.hi - 1 : a.lo, cB = side == 1 ? a.hi - 2 : a.lo + 1; std::vector<double> out; int s = -1;
    for (int k = a.c0; k <= a.c1; k++) {
        const bool on = k < a.c1 && (a.ink(cA, k) || a.ink(cB, k));
        if (on) { if (s < 0) s = k; } else if (s >= 0) { if (k - s <= 28) out.push_back((s + k - 1) / 2.0); s = -1; }
    }
    return out;
}
struct Ev { int nA = 0, nB = 0, hA = 0, hB = 0; };
static Ev seamEval(const Prepped& A, const Prepped& B, int axis, int ow, int dy, const std::vector<double>& RA, const std::vector<double>& RB) {
    const Axis a = axisInfo(A, axis), b = axisInfo(B, axis);
    const int colB = std::min(b.hi - 1, b.lo + ow), colA = std::max(a.lo, a.hi - 1 - ow); Ev e;
    for (double k : RA) { const int kb = rnd(k - dy); if (kb < b.c0 || kb >= b.c1) continue; e.nA++; if (b.dil(colB, kb)) e.hA++; }
    for (double k : RB) { const int ka = rnd(k + dy); if (ka < a.c0 || ka >= a.c1) continue; e.nB++; if (a.dil(colA, ka)) e.hB++; }
    return e;
}
static SeamRes contrib(const Ev& e) {
    SeamRes r; const int n = e.nA + e.nB; r.n = n; if (n == 0) return r;
    const double f = (double)(e.hA + e.hB) / n; r.hasF = true; r.f = f;
    if (e.nA == 0 || e.nB == 0) { const int m = std::max(e.nA, e.nB); r.c = -0.25 * std::min(m, 4) * (1 - f); return r; }
    r.c = (f - 0.5) * 2 * std::min(std::sqrt((double)n), 4.0); return r;
}
static bool stripScore(const Prepped& A, const Prepped& B, int axis, int ow, int dy, double& out) {
    const Axis a = axisInfo(A, axis), b = axisInfo(B, axis); int nA = 0, hA = 0, nB = 0, hB = 0;
    for (int t = 0; t < ow; t++) {
        const int ca = a.hi - ow + t, cb = b.lo + t;
        for (int k = a.c0; k < a.c1; k++) { const int kb = k - dy; if (kb < b.c0 || kb >= b.c1) continue; if (a.ink(ca, k)) { nA++; if (b.dil(cb, kb)) hA++; } }
        for (int k = b.c0; k < b.c1; k++) { const int ka = k + dy; if (ka < a.c0 || ka >= a.c1) continue; if (b.ink(cb, k)) { nB++; if (a.dil(ca, ka)) hB++; } }
    }
    if (nA < 25 || nB < 25) return false;
    out = ((double)hA / nA + (double)hB / nB) / 2; return true;
}

const std::vector<double>& SeamCache::runs(int i, int axis, int side) {
    const auto k = std::make_tuple(i, axis, side); auto it = runs_.find(k);
    if (it == runs_.end()) it = runs_.emplace(k, edgeRuns(*set_->pages[i], axis, side)).first;
    return it->second;
}
SeamRes SeamCache::at(int i, int j, int axis, int ow) {
    const auto key = std::make_tuple(i, j, axis, ow); auto it = res_.find(key); if (it != res_.end()) return it->second;
    const auto& RA = runs(i, axis, 1); const auto& RB = runs(j, axis, 0); SeamRes best; bool have = false;
    if (RA.size() + RB.size() == 0) { best = SeamRes(); have = true; }
    else for (int dy = -dyMax_; dy <= dyMax_; dy++) { SeamRes c = contrib(seamEval(*set_->pages[i], *set_->pages[j], axis, ow, dy, RA, RB)); c.dy = dy; if (!have || c.c > best.c) { best = c; have = true; } }
    res_[key] = best; return best;
}

static std::vector<Hyp> hypotheses(int n) {
    std::vector<Hyp> out;
    for (int lead = 0; lead <= std::min(3, n - 2); lead++) for (int trail = 0; trail <= std::min(2, n - lead - 2); trail++) {
        const int m = n - lead - trail;
        for (int r = 1; r <= m; r++) if (m % r == 0) { const int c = m / r; for (bool colMajor : {true, false}) { if ((r == 1 || c == 1) && !colMajor) continue; out.push_back({lead, trail, r, c, colMajor}); } }
    }
    return out;
}
std::vector<std::vector<int>> cellsOf(const Hyp& h) {
    std::vector<std::vector<int>> cells(h.rows, std::vector<int>(h.cols, -1));
    for (int k = 0; k < h.rows * h.cols; k++) { const int r = h.colMajor ? k % h.rows : k / h.cols, c = h.colMajor ? k / h.rows : k % h.cols; cells[r][c] = h.lead + k; }
    return cells;
}

namespace {
struct HypEval { Hyp h; std::vector<std::vector<int>> cells; double total = 0; int owH = 0, owV = 0, strong = 0, evid = 0, wrong = 0, adj = 0; };
struct Best { int ow = 0; double total = 0, raw = 0; bool have = false; };
Best bestOw(SeamCache& cache, const std::vector<std::pair<int, int>>& pairs, int axis, int maxOw) {
    Best b; if (pairs.empty()) { b.ow = 0; b.total = 0; b.raw = 0; return b; }
    for (int ow = 0; ow <= maxOw; ow++) { double t = 0; for (auto& pr : pairs) t += cache.at(pr.first, pr.second, axis, ow).c; const double tt = t - 0.01 * ow; if (!b.have || tt > b.total + 1e-9) { b.ow = ow; b.total = tt; b.raw = t; b.have = true; } }
    return b;
}
HypEval evalHypothesis(SeamCache& cache, const Hyp& h, int maxOw) {
    HypEval ev; ev.h = h; ev.cells = cellsOf(h); const auto& cells = ev.cells; std::vector<std::pair<int, int>> pH, pV;
    for (int r = 0; r < h.rows; r++) for (int c = 0; c < h.cols; c++) { if (c + 1 < h.cols) pH.push_back({cells[r][c], cells[r][c + 1]}); if (r + 1 < h.rows) pV.push_back({cells[r][c], cells[r + 1][c]}); }
    const Best H = bestOw(cache, pH, 1, maxOw), V = bestOw(cache, pV, 0, maxOw);
    auto count = [&](const std::vector<std::pair<int, int>>& pairs, int axis, int ow) {
        for (auto& pr : pairs) { const SeamRes s = cache.at(pr.first, pr.second, axis, ow); ev.adj++; if (s.hasF && s.f >= 0.75) ev.strong++; if (s.n > 0) ev.evid++; if (s.n > 0 && s.f < 0.5) ev.wrong++; }
    };
    count(pH, 1, H.ow); count(pV, 0, V.ow);
    ev.owH = H.ow; ev.owV = V.ow; ev.total = (pH.empty() ? 0 : H.raw) + (pV.empty() ? 0 : V.raw) - 0.4 * (h.lead + h.trail);
    return ev;
}
}  // namespace

Layout inferLayout(const PreppedSet& prepped, double maxOverlapMm) {
    const int n = (int)prepped.pages.size(); Layout L; if (n < 2) return L;
    const double mm = prepped.pages[0]->pg->dpi / 25.4; const int maxOw = rnd(maxOverlapMm * mm), dyMax = rnd(1.0 * mm);
    L.cache = std::make_shared<SeamCache>(&prepped, maxOw, dyMax);
    std::vector<HypEval> evals; for (const Hyp& h : hypotheses(n)) evals.push_back(evalHypothesis(*L.cache, h, maxOw));
    std::stable_sort(evals.begin(), evals.end(), [](const HypEval& a, const HypEval& b) { return a.total > b.total; });
    const HypEval& best = evals[0];
    const bool hasSecond = evals.size() > 1;
    L.margin = hasSecond ? (best.total - evals[1].total) / std::max(1e-6, std::fabs(best.total)) : 1;
    L.ok = best.strong >= std::max(2.0, 0.4 * best.adj) && best.wrong <= std::max(0, (int)std::floor(0.1 * best.evid)) && L.margin > 0.1;
    L.confidence = std::max(0.0, std::min(1.0, ((double)best.strong / std::max(1, best.adj)) * (1 - (double)best.wrong / std::max(1, best.evid)) * std::min(1.0, L.margin * 4)));
    L.best = best.h; L.grid = {best.h.rows, best.h.cols, best.cells}; L.overlapPx = {best.owH, best.owV};
    for (int i = 0; i < best.h.lead; i++) L.excluded.push_back(i);
    for (int k = 0; k < best.h.trail; k++) L.excluded.push_back(n - 1 - k);
    return L;
}

Layout labelLayout(const PreppedSet& prepped, const std::vector<std::vector<int>>& cells, double maxOverlapMm) {
    const double mm = prepped.pages[0]->pg->dpi / 25.4; const int maxOw = rnd(maxOverlapMm * mm); const int rows = (int)cells.size(), cols = (int)cells[0].size();
    Layout L; L.cache = std::make_shared<SeamCache>(&prepped, maxOw, rnd(1.0 * mm));
    std::vector<std::pair<int, int>> pH, pV;
    for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) { const int a = cells[r][c]; if (a < 0) continue; if (c + 1 < cols && cells[r][c + 1] >= 0) pH.push_back({a, cells[r][c + 1]}); if (r + 1 < rows && cells[r + 1][c] >= 0) pV.push_back({a, cells[r + 1][c]}); }
    auto best = [&](const std::vector<std::pair<int, int>>& pairs, int axis) {
        bool have = false; int bo = 0; double bt = 0;
        for (int ow = 0; ow <= maxOw; ow++) { double t = 0; for (auto& pr : pairs) t += L.cache->at(pr.first, pr.second, axis, ow).c; t -= 0.01 * ow; if (!have || t > bt + 1e-9) { bt = t; bo = ow; have = true; } }
        return have ? bo : 0;
    };
    L.ok = true; L.labelled = true; L.confidence = 1; L.grid = {rows, cols, cells}; L.overlapPx = {best(pH, 1), best(pV, 0)};
    return L;
}

Layout manualLayout(const PreppedSet& prepped, const ManualOpts& o) {
    const double mm = prepped.pages[0]->pg->dpi / 25.4; const Prepped& p0 = *prepped.pages[0]; const Rect& v = p0.valid;
    Hyp h{o.lead, o.trail, o.rows, o.cols, o.colMajor};
    Layout L; L.grid = {h.rows, h.cols, cellsOf(h)};
    auto toValid = [&](double sheetMm, int axis) { return std::max(0, rnd(sheetMm * mm - (axis == 1 ? p0.pg->w - (v.x1 - v.x0) : p0.pg->h - (v.y1 - v.y0)))); };
    L.cache = std::make_shared<SeamCache>(&prepped, rnd(25 * mm), rnd(1.0 * mm));
    L.ok = true; L.manual = true; L.lock = o.lock; L.confidence = 1; L.overlapPx = {toValid(o.overlapHMm, 1), toValid(o.overlapVMm, 0)};
    return L;
}

std::pair<double, double> insetMm(const PreppedSet& s) {
    const Prepped& e = *s.pages[0]; const double mm = e.pg->dpi / 25.4; const Rect& v = e.valid;
    return {(e.pg->w - (v.x1 - v.x0)) / mm, (e.pg->h - (v.y1 - v.y0)) / mm};
}

// ---------------------------------------------------------------------------------------------- refine / compose
namespace {
using DyMap = std::map<std::pair<int, int>, int>;
struct Refined { int ow = 0; DyMap dys; bool hasScore = false; double score = 0; };

Refined refineOverlap(const PreppedSet& set, const Grid& grid, int ow0, SeamCache& cache, int axis) {
    (void)cache;
    const auto& pages = set.pages; const double mm = pages[0]->pg->dpi / 25.4; const FrameConsensus& fr = set.frameConsensus;
    std::vector<std::pair<int, int>> P;
    for (int r = 0; r < grid.rows; r++) for (int c = 0; c < grid.cols; c++) {
        if (axis == 1 && c + 1 < grid.cols) P.push_back({grid.cells[r][c], grid.cells[r][c + 1]});
        if (axis == 0 && r + 1 < grid.rows) P.push_back({grid.cells[r][c], grid.cells[r + 1][c]});
    }
    P.erase(std::remove_if(P.begin(), P.end(), [](auto& p) { return p.first < 0 || p.second < 0; }), P.end());
    Refined out; out.ow = ow0; if (P.empty()) return out;
    const Prepped& p0 = *pages[P[0].first]; const Rect& v = p0.valid; const PageImage& pg = *p0.pg;
    bool hasCo = false; double co = 0;
    if (axis == 1 && fr.left != NONE && fr.right != NONE) { hasCo = true; co = (v.x1 - v.x0) - (pg.w - 1) + fr.right + fr.left; }
    if (axis == 0 && fr.top != NONE && fr.bottom != NONE) { hasCo = true; co = (v.y1 - v.y0) - (pg.h - 1) + fr.bottom + fr.top; }
    std::set<int> cands; const int lo = std::max(0, rnd(ow0 - 6 * mm)), hi = rnd(ow0 + 6 * mm);
    for (int o = lo; o <= hi; o++) cands.insert(o);
    if (hasCo && co >= 0) cands.insert(rnd(co));
    struct E { int ow; bool has; double mean; DyMap dys; };
    auto evalOw = [&](int ow) {
        E e{ow, false, 0, {}}; double sum = 0; int cnt = 0;
        for (auto& pr : P) {
            bool have = false; double bs = 0; int bdy = 0;
            for (int dy = -2; dy <= 2; dy++) { double s; if (ow >= 3 && stripScore(*pages[pr.first], *pages[pr.second], axis, ow, dy, s) && (!have || s > bs)) { bs = s; bdy = dy; have = true; } }
            if (have) { sum += bs; cnt++; e.dys[pr] = bdy; }
        }
        if (cnt) { e.has = true; e.mean = sum / cnt; } return e;
    };
    bool haveBest = false, haveCoin = false; E best{0, false, 0, {}}, atCoin{0, false, 0, {}};
    for (int o : cands) {
        E e = evalOw(o); if (!e.has) continue;
        if (!haveBest || e.mean > best.mean + 1e-9) { best = e; haveBest = true; }
        if (hasCo && o == rnd(co)) { atCoin = e; haveCoin = true; }
    }
    if (!haveBest) { out.ow = hasCo && co >= 0 ? rnd(co) : ow0; return out; }
    if (haveCoin && atCoin.mean >= best.mean - 0.04) best = atCoin;
    out.ow = best.ow; out.dys = best.dys; out.hasScore = true; out.score = best.mean; return out;
}

struct Org { int x = 0, y = 0; bool set = false; };
std::vector<Org> originsFor(const std::vector<std::shared_ptr<Prepped>>& pages, const Grid& grid, const Overlap& ow, SeamCache& cache, const DyMap* dysH, const DyMap* dysV) {
    auto dyOf = [&](int a, int i, int axis) {
        const DyMap* m = axis ? dysH : dysV; if (m) { auto it = m->find({a, i}); if (it != m->end()) return it->second; }
        const SeamRes s = cache.at(a, i, axis, axis ? ow.H : ow.V); return s.n ? s.dy : 0;
    };
    const int rows = grid.rows, cols = grid.cols; const auto& cells = grid.cells; std::vector<Org> origin(pages.size());
    for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) {
        const int i = cells[r][c]; if (i < 0) continue;
        const int L = c > 0 ? cells[r][c - 1] : -1, T = r > 0 ? cells[r - 1][c] : -1; int x = 0, y = 0;
        const bool sh = L >= 0 && origin[L].set, sv = T >= 0 && origin[T].set;
        if (sh) { x = origin[L].x + pages[L]->valid.x1 - ow.H - pages[i]->valid.x0; y = origin[L].y + dyOf(L, i, 1); }
        if (sv) { y = origin[T].y + pages[T]->valid.y1 - ow.V - pages[i]->valid.y0; if (!sh) x = origin[T].x + dyOf(T, i, 0); }
        if (!sh && !sv) {
            int prevRow = -1, prevCol = -1;
            if (r > 0) for (int k : cells[r - 1]) if (k >= 0 && origin[k].set) { prevRow = k; break; }
            if (c > 0) for (int rr = 0; rr < rows; rr++) { const int k = cells[rr][c - 1]; if (k >= 0 && origin[k].set) { prevCol = k; break; } }
            if (prevCol >= 0) { x = origin[prevCol].x + pages[prevCol]->valid.x1 - ow.H - pages[i]->valid.x0; y = origin[prevCol].y; }
            if (prevRow >= 0) { y = origin[prevRow].y + pages[prevRow]->valid.y1 - ow.V - pages[i]->valid.y0; if (prevCol < 0) x = origin[prevRow].x; }
        }
        origin[i] = {x, y, true};
    }
    return origin;
}

struct Bitmap { std::vector<uint8_t> bm; int W = 0, H = 0; };

Bitmap compose(const PreppedSet& set, const Grid& grid, const Overlap& ow, SeamCache& cache, const DyMap* dysH, const DyMap* dysV, bool keepOuter, bool keepAll) {
    const auto& pages = set.pages; const int rows = grid.rows, cols = grid.cols; const auto& cells = grid.cells; const double dpi = pages[0]->pg->dpi;
    const std::vector<Org> origin = originsFor(pages, grid, ow, cache, dysH, dysV);
    struct R { double x0, y0, x1, y1; };
    std::vector<R> rect(pages.size()), rectOut(pages.size());
    double minX = 1e9, minY = 1e9, maxX = -1e9, maxY = -1e9;
    for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) { const int i = cells[r][c]; if (i < 0) continue; const Rect& v = pages[i]->valid; rect[i] = {(double)origin[i].x + v.x0, (double)origin[i].y + v.y0, (double)origin[i].x + v.x1, (double)origin[i].y + v.y1}; }
    auto has = [&](int r, int c) { return r >= 0 && c >= 0 && r < rows && c < cols && cells[r][c] >= 0; };
    const int edge = rnd(0.6 * dpi / 25.4);
    for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) {
        const int i = cells[r][c]; if (i < 0) continue; R g = rect[i]; const Org& o = origin[i]; const Prepped& p = *pages[i];
        if ((keepOuter || keepAll) && p.valid.framed) { if (!has(r, c - 1)) g.x0 = o.x + edge; if (!has(r, c + 1)) g.x1 = o.x + p.pg->w - edge; if (!has(r - 1, c)) g.y0 = o.y + edge; if (!has(r + 1, c)) g.y1 = o.y + p.pg->h - edge; }
        rectOut[i] = g; minX = std::min(minX, g.x0); minY = std::min(minY, g.y0); maxX = std::max(maxX, g.x1); maxY = std::max(maxY, g.y1);
    }
    Bitmap B; B.W = (int)std::ceil(maxX - minX) + 4; B.H = (int)std::ceil(maxY - minY) + 4; B.bm.assign((size_t)B.W * B.H, 0); const double offX = 2 - minX, offY = 2 - minY; const int W = B.W;
    for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) {
        const int i = cells[r][c]; if (i < 0) continue; const R g = rect[i]; R go = rectOut[i]; double ox0 = go.x0, ox1 = go.x1, oy0 = go.y0, oy1 = go.y1;
        if (c > 0 && cells[r][c - 1] >= 0) ox0 = (rect[cells[r][c - 1]].x1 + g.x0) / 2;
        if (c + 1 < cols && cells[r][c + 1] >= 0) ox1 = (g.x1 + rect[cells[r][c + 1]].x0) / 2;
        if (r > 0 && cells[r - 1][c] >= 0) oy0 = (rect[cells[r - 1][c]].y1 + g.y0) / 2;
        if (r + 1 < rows && cells[r + 1][c] >= 0) oy1 = (g.y1 + rect[cells[r + 1][c]].y0) / 2;
        const Prepped& p = *pages[i]; const auto& src = keepAll ? p.ink : p.cl; const int w = p.pg->w;
        const int X0 = rnd(ox0), X1 = rnd(ox1), Y0 = rnd(oy0), Y1 = rnd(oy1);
        for (int gy = Y0; gy < Y1; gy++) { const int py = gy - origin[i].y; if (py < 0 || py >= p.pg->h) continue; const int by = rnd(gy + offY);
            for (int gx = X0; gx < X1; gx++) { const int px = gx - origin[i].x; if (px < 0 || px >= w) continue; if (src[(size_t)py * w + px]) B.bm[(size_t)by * W + rnd(gx + offX)] = 1; } }
    }
    auto connect = [&](int a, int b, bool horiz) {
        const R A = rect[a], Bq = rect[b]; const double gap = horiz ? Bq.x0 - A.x1 : Bq.y0 - A.y1; if (gap <= 0 || gap > 12) return;
        const int x0 = horiz ? rnd(A.x1 - 1 + offX) : 0, x1 = horiz ? rnd(Bq.x0 + offX) : 0, y0 = horiz ? 0 : rnd(A.y1 - 1 + offY), y1 = horiz ? 0 : rnd(Bq.y0 + offY);
        const int lo = horiz ? rnd(std::max(A.y0, Bq.y0) + offY) : rnd(std::max(A.x0, Bq.x0) + offX), hi = horiz ? rnd(std::min(A.y1, Bq.y1) + offY) : rnd(std::min(A.x1, Bq.x1) + offX);
        for (int t = lo; t < hi; t++) {
            const uint8_t ia = horiz ? B.bm[(size_t)t * W + x0] : B.bm[(size_t)y0 * W + t]; if (!ia) continue;
            bool done = false;
            for (int d = 0; d <= 3 && !done; d++) for (int s : (d ? std::vector<int>{-d, d} : std::vector<int>{0})) {
                const int tt = t + s; if (tt < lo || tt >= hi) continue; const uint8_t v = horiz ? B.bm[(size_t)tt * W + x1] : B.bm[(size_t)y1 * W + tt];
                if (v) { const int n = std::max(horiz ? x1 - x0 : y1 - y0, 1);
                    for (int k = 0; k <= n; k++) { const double u = (double)k / n; if (horiz) B.bm[(size_t)rnd(t + (tt - t) * u) * W + rnd(x0 + (x1 - x0) * u)] = 1; else B.bm[(size_t)rnd(y0 + (y1 - y0) * u) * W + rnd(t + (tt - t) * u)] = 1; }
                    done = true; break; }
            }
        }
    };
    for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) { const int i = cells[r][c]; if (i < 0) continue; if (c + 1 < cols && cells[r][c + 1] >= 0) connect(i, cells[r][c + 1], true); if (r + 1 < rows && cells[r + 1][c] >= 0) connect(i, cells[r + 1][c], false); }
    return B;
}

void removeSpecks(std::vector<uint8_t>& bm, int W, int H, size_t minPx) {
    std::vector<uint8_t> seen(bm.size(), 0); std::vector<int> st, comp;
    for (size_t s = 0; s < bm.size(); s++) {
        if (!bm[s] || seen[s]) continue; comp.assign(1, (int)s); seen[s] = 1; st.assign(1, (int)s);
        while (!st.empty()) { const int p = st.back(); st.pop_back(); const int x = p % W, y = p / W;
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) { const int xx = x + dx, yy = y + dy; if (xx < 0 || yy < 0 || xx >= W || yy >= H) continue; const int q = yy * W + xx; if (bm[q] && !seen[q]) { seen[q] = 1; comp.push_back(q); st.push_back(q); } } }
        if (comp.size() < minPx) for (int q : comp) bm[q] = 0;
    }
}
void widenBm(std::vector<uint8_t>& bm, int W, int H) {
    const std::vector<uint8_t> src = bm;
    for (int y = 1; y < H - 1; y++) for (int x = 1; x < W - 1; x++) { const int i = y * W + x; if (!bm[i] && (src[i - 1] || src[i + 1] || src[i - W] || src[i + W])) bm[i] = 1; }
}

// ---------------------------------------------------------------------------------------------- trace
struct Pt { double x, y; };
std::vector<int> thin(std::vector<uint8_t>& bm, int W, int H) {
    std::vector<int> list; for (size_t i = 0; i < bm.size(); i++) if (bm[i]) list.push_back((int)i);
    const int nb[8] = {-W, -W + 1, 1, W + 1, W, W - 1, -1, -W - 1};
    bool changed = true;
    while (changed) {
        changed = false;
        for (int pass = 0; pass < 2; pass++) {
            std::vector<int> del;
            for (int p : list) {
                if (!bm[p]) continue; const int x = p % W, y = p / W; if (x < 1 || y < 1 || x >= W - 1 || y >= H - 1) continue;
                int P[8]; int B = 0; for (int k = 0; k < 8; k++) { P[k] = bm[p + nb[k]]; B += P[k]; }
                if (B < 2 || B > 6) continue;
                int A = 0; for (int i = 0; i < 8; i++) if (!P[i] && P[(i + 1) & 7]) A++; if (A != 1) continue;
                if (pass == 0) { if (P[0] * P[2] * P[4] != 0 || P[2] * P[4] * P[6] != 0) continue; }
                else { if (P[0] * P[2] * P[6] != 0 || P[0] * P[4] * P[6] != 0) continue; }
                del.push_back(p);
            }
            if (!del.empty()) { changed = true; for (int p : del) bm[p] = 0; }
            list.erase(std::remove_if(list.begin(), list.end(), [&](int p) { return !bm[p]; }), list.end());
        }
    }
    return list;
}
std::vector<int> cleanCorners(std::vector<uint8_t>& bm, int W, std::vector<int> list) {
    const int n8[8] = {-W, -W + 1, 1, W + 1, W, W - 1, -1, -W - 1}; const int XI[8] = {0, 1, 1, 1, 0, -1, -1, -1}, YI[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
    const int N = (int)bm.size(); bool changed = true;
    while (changed) {
        changed = false;
        for (int p : list) {
            if (!bm[p]) continue; std::vector<int> nb;
            for (int k = 0; k < 8; k++) { const int q = p + n8[k]; if (q >= 0 && q < N && bm[q]) nb.push_back(k); }
            if (nb.size() < 3) continue;
            std::vector<int> comp(nb.size()); for (size_t i = 0; i < nb.size(); i++) comp[i] = (int)i;
            auto find = [&](int i) { while (comp[i] != i) i = comp[i]; return i; };
            for (size_t i = 0; i < nb.size(); i++) for (size_t j = i + 1; j < nb.size(); j++) if (std::abs(XI[nb[i]] - XI[nb[j]]) <= 1 && std::abs(YI[nb[i]] - YI[nb[j]]) <= 1) comp[find((int)i)] = find((int)j);
            std::set<int> roots; for (size_t i = 0; i < nb.size(); i++) roots.insert(find((int)i));
            if (roots.size() == 1) { bm[p] = 0; changed = true; }
        }
        if (changed) list.erase(std::remove_if(list.begin(), list.end(), [&](int p) { return !bm[p]; }), list.end());
    }
    return list;
}
std::vector<std::vector<int>> walk(const std::vector<uint8_t>& bm, int W, const std::vector<int>& list) {
    const int n8[8] = {-W, -W + 1, 1, W + 1, W, W - 1, -1, -W - 1}; const int N = (int)bm.size();
    std::vector<int8_t> deg(N, -1); for (int p : list) { int c = 0; for (int d : n8) { const int q = p + d; if (q >= 0 && q < N && bm[q]) c++; } deg[p] = (int8_t)c; }
    std::vector<uint8_t> visited(N, 0); std::vector<std::vector<int>> lines;
    auto nbrs = [&](int p) { std::vector<int> o; for (int d : n8) { const int q = p + d; if (q >= 0 && q < N && bm[q]) o.push_back(q); } return o; };
    auto follow = [&](int start, int first) {
        std::vector<int> pts{start}; int prev = start, cur = first;
        while (true) {
            pts.push_back(cur); visited[cur] = 1; if (deg[cur] != 2) break;
            std::vector<int> nx; for (int q : nbrs(cur)) if (q != prev && !(visited[q] && deg[q] == 2)) nx.push_back(q);
            if (nx.empty()) break;
            int pick = nx[0]; for (int q : nx) if (std::abs(q - cur) == 1 || std::abs(q - cur) == W) { pick = q; break; }
            prev = cur; cur = pick;
        }
        return pts;
    };
    std::vector<int> nodes; for (int p : list) if (deg[p] != 2) nodes.push_back(p);
    for (int s : nodes) for (int q : nbrs(s)) {
        if (visited[q] && deg[q] == 2) continue;
        if (deg[q] != 2 && deg[s] != 2 && q < s) continue;
        auto pts = follow(s, q); if (pts.size() >= 2) lines.push_back(std::move(pts));
    }
    for (int p : list) if (!visited[p] && deg[p] == 2) { auto nx = nbrs(p); auto pts = follow(p, nx[0]); pts.push_back(p); lines.push_back(std::move(pts)); }
    return lines;
}
std::vector<Pt> smoothPts(const std::vector<Pt>& pts, int r) {
    if (pts.size() < 4 || r < 1) return pts;
    const int n = (int)pts.size(); const bool closed = pts[0].x == pts[n - 1].x && pts[0].y == pts[n - 1].y; std::vector<Pt> out(n);
    for (int i = 0; i < n; i++) {
        if (!closed && (i == 0 || i == n - 1)) { out[i] = pts[i]; continue; }
        double sx = 0, sy = 0; int c = 0;
        for (int d = -r; d <= r; d++) { int j = i + d; if (j < 0 || j >= n) { if (closed) j = ((j + n - 1) % (n - 1) + (n - 1)) % (n - 1); else continue; } sx += pts[j].x; sy += pts[j].y; c++; }
        out[i] = {sx / c, sy / c};
    }
    return out;
}
std::vector<Pt> dpSimplify(const std::vector<Pt>& pts, double tol) {
    const int n = (int)pts.size(); if (n < 3) return pts; std::vector<uint8_t> keep(n, 0); keep[0] = keep[n - 1] = 1; std::vector<std::pair<int, int>> st{{0, n - 1}};
    while (!st.empty()) {
        auto [a, b] = st.back(); st.pop_back(); double md = 0; int mi = -1; const double ax = pts[a].x, ay = pts[a].y, dx = pts[b].x - ax, dy = pts[b].y - ay, L = std::hypot(dx, dy) ? std::hypot(dx, dy) : 1e-9;
        for (int i = a + 1; i < b; i++) { const double d = std::fabs((pts[i].x - ax) * dy - (pts[i].y - ay) * dx) / L; if (d > md) { md = d; mi = i; } }
        if (md > tol && mi >= 0) { keep[mi] = 1; st.push_back({a, mi}); st.push_back({mi, b}); }
    }
    std::vector<Pt> out; for (int i = 0; i < n; i++) if (keep[i]) out.push_back(pts[i]); return out;
}
std::vector<std::vector<Pt>> traceBitmap(std::vector<uint8_t>& bm, int W, int H, int smoothR, double tolPx, double minLenPx) {
    auto list = thin(bm, W, H); list = cleanCorners(bm, W, list);
    std::vector<std::vector<Pt>> out;
    for (auto& ln : walk(bm, W, list)) {
        std::vector<Pt> l; l.reserve(ln.size()); for (int p : ln) l.push_back({(double)(p % W), (double)(p / W)});
        l = dpSimplify(smoothPts(l, smoothR), tolPx);
        double len = 0; for (size_t i = 1; i < l.size(); i++) len += std::hypot(l[i].x - l[i - 1].x, l[i].y - l[i - 1].y);
        if (len >= minLenPx && l.size() >= 2) out.push_back(std::move(l));
    }
    return out;
}
}  // namespace

std::string writePlt(const std::vector<Polyline>& lines, double heightMm) {
    const double u = 40; std::string out = "IN;\nSP1;\n"; char buf[64];
    auto P = [&](const std::pair<double, double>& p) { std::snprintf(buf, sizeof buf, "%d,%d", rnd(p.first * u), rnd((heightMm - p.second) * u)); return std::string(buf); };
    for (const auto& l : lines) {
        if (l.pts.size() < 2) continue;
        out += "PU" + P(l.pts[0]) + ";\nPD";
        for (size_t i = 1; i < l.pts.size(); i++) { if (i > 1) out += ","; out += P(l.pts[i]); }
        out += ";\n";
    }
    out += "PU;SP0;\n"; return out;
}

Result finish(const PreppedSet& set, Layout& layout, const FinishOpts& opts) {
    const double mm = set.pages[0]->pg->dpi / 25.4;
    if (!layout.cache) layout.cache = std::make_shared<SeamCache>(&set, rnd(25 * mm), rnd(mm));
    SeamCache& cache = *layout.cache; const Overlap ow = layout.overlapPx;
    Refined rh, rv;
    if (layout.lock) { rh.ow = ow.H; rv.ow = ow.V; } else { rh = refineOverlap(set, layout.grid, ow.H, cache, 1); rv = refineOverlap(set, layout.grid, ow.V, cache, 0); }
    Result R; R.ow2 = {rh.ow, rv.ow};
    Bitmap B = compose(set, layout.grid, R.ow2, cache, layout.lock ? nullptr : &rh.dys, layout.lock ? nullptr : &rv.dys, opts.keepOuter, opts.keepAll);
    if (!opts.keepAll) removeSpecks(B.bm, B.W, B.H, 2);
    if (opts.widen) widenBm(B.bm, B.W, B.H);
    const auto lines = traceBitmap(B.bm, B.W, B.H, 2, 0.9 * mm / 3.94, 0.8 * mm);
    R.heightMm = B.H / mm; R.widthMm = B.W / mm;
    for (const auto& l : lines) { Polyline pl; for (const Pt& p : l) pl.pts.push_back({p.x / mm, p.y / mm}); R.lines.push_back(std::move(pl)); }
    R.plt = writePlt(R.lines, R.heightMm);
    return R;
}

}  // namespace p2p
