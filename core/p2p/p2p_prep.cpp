// Port of core/p2p_prep.js (page preparation, frame removal, boilerplate removal) and core/p2p_labels.js.
#include "p2p.h"
#include <algorithm>
#include <cmath>
#include <regex>
#include <set>

namespace p2p {

static inline int rnd(double v) { return (int)std::floor(v + 0.5); }   // JS Math.round

// ---------------------------------------------------------------------------------------------- masks
static void toMasks(const PageImage& pg, std::vector<uint8_t>& ink, std::vector<uint8_t>& col, int inkThr = 180) {
    const int w = pg.w, h = pg.h;
    ink.assign((size_t)w * h, 0); col.assign((size_t)w * h, 0);
    for (size_t i = 0, j = 0; i < (size_t)w * h; i++, j += 3) {
        const int r = pg.rgb[j], g = pg.rgb[j + 1], b = pg.rgb[j + 2];
        const int mn = std::min({r, g, b}), mx = std::max({r, g, b});
        if (mn < inkThr || (mx - mn > 60 && mx < 235)) { ink[i] = 1; if (mx - mn > 60) col[i] = 1; }
    }
}

struct Cand { double pos; double thick; double cov; };
struct SideCands { std::vector<Cand> top, bottom, left, right; };

static std::vector<Cand> groupRuns(const std::vector<std::pair<int, double>>& arr) {
    struct G { int first, last; double sum, w, max; };
    std::vector<G> g; bool have = false; G cur{};
    for (const auto& pc : arr) {
        const int p = pc.first; const double c = pc.second;
        if (have && p - cur.last <= 2) { cur.last = p; cur.sum += p * c; cur.w += c; cur.max = std::max(cur.max, c); }
        else { if (have) g.push_back(cur); cur = {p, p, p * c, c, c}; have = true; }
    }
    if (have) g.push_back(cur);
    std::vector<Cand> out;
    for (const auto& x : g) out.push_back({x.sum / x.w, (double)(x.last - x.first + 1), x.max});
    return out;
}

static SideCands frameCandidates(const std::vector<uint8_t>& ink, int w, int h, double dpi) {
    const double mm = dpi / 25.4; const int lim = rnd(30 * mm);
    auto rowCov = [&](int y) { int c = 0; const size_t o = (size_t)y * w; for (int x = 0; x < w; x++) c += ink[o + x]; return (double)c / w; };
    auto colCov = [&](int x) { int c = 0; for (int y = 0; y < h; y++) c += ink[(size_t)y * w + x]; return (double)c / h; };
    const double T = 0.38;
    std::vector<std::pair<int, double>> top, bot, lef, rig;
    for (int y = 0; y < lim; y++) {
        if (y < h) { const double c = rowCov(y); if (c >= T) top.push_back({y, c}); }
        if (h - 1 - y >= 0) { const double c2 = rowCov(h - 1 - y); if (c2 >= T) bot.push_back({y, c2}); }
    }
    for (int x = 0; x < lim; x++) {
        if (x < w) { const double c = colCov(x); if (c >= T) lef.push_back({x, c}); }
        if (w - 1 - x >= 0) { const double c2 = colCov(w - 1 - x); if (c2 >= T) rig.push_back({x, c2}); }
    }
    return {groupRuns(top), groupRuns(bot), groupRuns(lef), groupRuns(rig)};
}

static const std::vector<Cand>& sideOf(const SideCands& c, int s) { return s == 0 ? c.top : s == 1 ? c.bottom : s == 2 ? c.left : c.right; }

static FrameConsensus consensusFrame(const std::vector<SideCands>& all) {
    FrameConsensus res; const int n = (int)all.size();
    int* sides[4] = {&res.top, &res.bottom, &res.left, &res.right};
    for (int s = 0; s < 4; s++) {
        std::set<int> keys;
        for (const auto& c : all) for (const auto& g : sideOf(c, s)) keys.insert(rnd(g.pos));
        bool have = false; int bestK = 0, bestCnt = 0;
        for (int k : keys) {
            int cnt = 0;
            for (const auto& c : all) { bool any = false; for (const auto& g : sideOf(c, s)) if (std::fabs(g.pos - k) <= 2.5) { any = true; break; } if (any) cnt++; }
            if (cnt >= std::max(1.0, n * 0.5) && (!have || cnt > bestCnt || (cnt == bestCnt && k < bestK))) { have = true; bestK = k; bestCnt = cnt; }
        }
        *sides[s] = have ? bestK : NONE;
    }
    std::vector<double> tk;
    for (const auto& c : all) for (int s = 0; s < 4; s++) for (const auto& g : sideOf(c, s)) if (*sides[s] != NONE && std::fabs(g.pos - *sides[s]) <= 2.5) tk.push_back(g.thick);
    std::sort(tk.begin(), tk.end());
    res.thick = tk.empty() ? 2 : tk[tk.size() >> 1];
    return res;
}

// ---------------------------------------------------------------------------------------------- frame removal
using Band = std::vector<float>;
struct Templates { bool top = false, bottom = false, left = false, right = false; Band T_top, T_bottom, T_left, T_right; };

static Frame removeFrame(const PageImage& pg, std::vector<uint8_t>& ink, std::vector<uint8_t>& col, const FrameConsensus& fr, double frameThick, const Templates* tmpl) {
    const int w = pg.w, h = pg.h; const double mm = pg.dpi / 25.4;
    const int th = std::max(1, (int)std::ceil((fr.thick ? fr.thick : 2) / 2));
    (void)frameThick;
    const int x0 = fr.left, x1 = fr.right != NONE ? w - 1 - fr.right : NONE, y0 = fr.top, y1 = fr.bottom != NONE ? h - 1 - fr.bottom : NONE;
    auto keepRuns = [&](int side, int len, auto get) -> std::optional<std::vector<uint8_t>> {
        if (!tmpl) return std::nullopt;
        const Band* T = nullptr;
        if (side == 0 && tmpl->top) T = &tmpl->T_top; else if (side == 1 && tmpl->bottom) T = &tmpl->T_bottom;
        else if (side == 2 && tmpl->left) T = &tmpl->T_left; else if (side == 3 && tmpl->right) T = &tmpl->T_right;
        if (!T || (int)T->size() != len) return std::nullopt;
        std::vector<uint8_t> patt(len, 0); int any = 0;
        for (int t = 0; t < len; t++) if (get(t) && (*T)[t] < 0.5) { patt[t] = 1; any++; }
        if (any < 6) return std::nullopt;
        const int G = rnd(4 * mm), minRun = rnd(5 * mm);
        std::vector<uint8_t> closed(len, 0);
        long last = -1000000000L;
        for (int t = 0; t < len; t++) if (patt[t]) { if (t - last <= G) for (long u = last + 1; u < t; u++) if (u >= 0) closed[u] = 1; closed[t] = 1; last = t; }
        std::vector<uint8_t> keep(len, 0); int a = -1;
        for (int t = 0; t <= len; t++) {
            if (t < len && closed[t]) { if (a < 0) a = t; }
            else if (a >= 0) { int n = 0; for (int u = a; u < t; u++) n += patt[u]; if (t - a >= minRun && n >= 0.3 * (t - a)) std::fill(keep.begin() + a, keep.begin() + t, 1); a = -1; }
        }
        return keep;
    };
    auto eraseRow = [&](int y, int side) {
        auto keep = keepRuns(side, w, [&](int x) { for (int d = -th; d <= th; d++) { const int yy = y + d; if (yy >= 0 && yy < h && ink[(size_t)yy * w + x]) return 1; } return 0; });
        for (int d = -th; d <= th; d++) { const int yy = y + d; if (yy < 0 || yy >= h) continue; for (int x = 0; x < w; x++) if (!keep || !(*keep)[x]) { ink[(size_t)yy * w + x] = 0; col[(size_t)yy * w + x] = 0; } }
    };
    auto eraseCol = [&](int x, int side) {
        auto keep = keepRuns(side, h, [&](int y) { for (int d = -th; d <= th; d++) { const int xx = x + d; if (xx >= 0 && xx < w && ink[(size_t)y * w + xx]) return 1; } return 0; });
        for (int d = -th; d <= th; d++) { const int xx = x + d; if (xx < 0 || xx >= w) continue; for (int y = 0; y < h; y++) if (!keep || !(*keep)[y]) { ink[(size_t)y * w + xx] = 0; col[(size_t)y * w + xx] = 0; } }
    };
    auto rowCov = [&](int y) { int c = 0; for (int x = 0; x < w; x++) c += ink[(size_t)y * w + x]; return (double)c / w; };
    auto colCov = [&](int x) { int c = 0; for (int y = 0; y < h; y++) c += ink[(size_t)y * w + x]; return (double)c / h; };
    Frame f; f.x0 = x0; f.x1 = x1; f.y0 = y0; f.y1 = y1;
    if (y0 != NONE) { double m = 0; for (int d = -2; d <= 2; d++) m = std::max(m, (y0 + d >= 0 && y0 + d < h) ? rowCov(y0 + d) : 0.0); f.top = m > 0.3; }
    if (y1 != NONE) { double m = 0; for (int d = -2; d <= 2; d++) m = std::max(m, (y1 + d < h && y1 + d >= 0) ? rowCov(y1 + d) : 0.0); f.bottom = m > 0.3; }
    if (x0 != NONE) { double m = 0; for (int d = -2; d <= 2; d++) m = std::max(m, (x0 + d >= 0 && x0 + d < w) ? colCov(x0 + d) : 0.0); f.left = m > 0.3; }
    if (x1 != NONE) { double m = 0; for (int d = -2; d <= 2; d++) m = std::max(m, (x1 + d < w && x1 + d >= 0) ? colCov(x1 + d) : 0.0); f.right = m > 0.3; }
    const int R = rnd(4.5 * mm);
    for (int cx : {x0, x1}) for (int cy : {y0, y1}) if (cx != NONE && cy != NONE)
        for (int y = std::max(0, cy - R); y <= std::min(h - 1, cy + R); y++) for (int x = std::max(0, cx - R); x <= std::min(w - 1, cx + R); x++)
            if (col[(size_t)y * w + x]) { ink[(size_t)y * w + x] = 0; col[(size_t)y * w + x] = 0; }
    if (f.top) eraseRow(y0, 0);
    if (f.bottom) eraseRow(y1, 1);
    if (f.left) eraseCol(x0, 2);
    if (f.right) eraseCol(x1, 3);
    return f;
}

static Rect validRect(const PageImage& pg, const std::vector<uint8_t>& ink, const Frame& f, double frameThick) {
    const int w = pg.w, h = pg.h; const double mm = pg.dpi / 25.4;
    const int th = std::max(1, (int)std::ceil(frameThick / 2)) + 1;
    Rect full; full.x0 = rnd(0.6 * mm); full.y0 = rnd(0.6 * mm); full.x1 = w - rnd(0.6 * mm); full.y1 = h - rnd(0.6 * mm);
    const bool hasAll = f.top && f.bottom && f.left && f.right;
    if (!hasAll) { full.framed = false; return full; }
    int outside = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (ink[(size_t)y * w + x] && (x < f.x0 - th || x > f.x1 + th || y < f.y0 - th || y > f.y1 + th)) outside++;
    if (outside < 40) { Rect r; r.x0 = f.x0 + th; r.y0 = f.y0 + th; r.x1 = f.x1 - th + 1; r.y1 = f.y1 - th + 1; r.framed = true; return r; }
    full.framed = false; return full;
}

static std::vector<uint8_t> dilate(const std::vector<uint8_t>& ink, int w, int h) {
    std::vector<uint8_t> o((size_t)w * h, 0);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        if (!ink[(size_t)y * w + x]) continue;
        for (int dy = -1; dy <= 1; dy++) { const int yy = y + dy; if (yy < 0 || yy >= h) continue; for (int dx = -1; dx <= 1; dx++) { const int xx = x + dx; if (xx >= 0 && xx < w) o[(size_t)yy * w + xx] = 1; } }
    }
    return o;
}

static std::optional<Templates> bandTemplates(const std::vector<std::shared_ptr<Prepped>>& P, const FrameConsensus& cons) {
    const int n = (int)P.size(); if (n < 3) return std::nullopt;
    const int w = P[0]->pg->w, h = P[0]->pg->h;
    for (const auto& p : P) if (p->pg->w != w || p->pg->h != h) return std::nullopt;
    const int th = std::max(1, (int)std::ceil((cons.thick ? cons.thick : 2) / 2));
    Templates T;
    const float inc = (float)0;  (void)inc;
    auto mk = [&](bool present, int len, Band& out, auto at) {
        if (!present) return;
        out.assign(len, 0.f);
        for (const auto& p : P) for (int t = 0; t < len; t++) {
            int v = 0; for (int d = -th; d <= th && !v; d++) v = at(p->ink, t, d);
            if (v) out[t] = (float)((double)out[t] + 1.0 / n);
        }
    };
    if (cons.left != NONE) { T.left = true; mk(true, h, T.T_left, [&](const std::vector<uint8_t>& ink, int t, int d) { const int x = cons.left + d; return x >= 0 && x < w ? (int)ink[(size_t)t * w + x] : 0; }); }
    if (cons.right != NONE) { T.right = true; mk(true, h, T.T_right, [&](const std::vector<uint8_t>& ink, int t, int d) { const int x = w - 1 - cons.right + d; return x >= 0 && x < w ? (int)ink[(size_t)t * w + x] : 0; }); }
    if (cons.top != NONE) { T.top = true; mk(true, w, T.T_top, [&](const std::vector<uint8_t>& ink, int t, int d) { const int y = cons.top + d; return y >= 0 && y < h ? (int)ink[(size_t)y * w + t] : 0; }); }
    if (cons.bottom != NONE) { T.bottom = true; mk(true, w, T.T_bottom, [&](const std::vector<uint8_t>& ink, int t, int d) { const int y = h - 1 - cons.bottom + d; return y >= 0 && y < h ? (int)ink[(size_t)y * w + t] : 0; }); }
    return T;
}

static PreppedSet preparePages(const std::vector<const PageImage*>& pages) {
    PreppedSet set; const double dpi = pages[0]->dpi;
    for (const PageImage* pg : pages) { auto p = std::make_shared<Prepped>(); p->pg = pg; toMasks(*pg, p->ink, p->col); set.pages.push_back(p); }
    std::vector<SideCands> cands;
    for (const auto& p : set.pages) cands.push_back(frameCandidates(p->ink, p->pg->w, p->pg->h, dpi));
    const FrameConsensus cons = consensusFrame(cands);
    auto tmpl = bandTemplates(set.pages, cons);
    for (auto& p : set.pages) {
        p->frameThick = cons.thick;
        p->cl = p->ink; p->clcol = p->col;
        p->frame = removeFrame(*p->pg, p->cl, p->clcol, cons, p->frameThick, tmpl ? &*tmpl : nullptr);
        p->validClean = validRect(*p->pg, p->cl, p->frame, p->frameThick);
        p->valid = Rect{0, 0, p->pg->w, p->pg->h, p->validClean.framed};
        p->dil = dilate(p->ink, p->pg->w, p->pg->h);
        p->dil2 = dilate(p->dil, p->pg->w, p->pg->h);
    }
    set.frameConsensus = cons;
    return set;
}

// ---------------------------------------------------------------------------------------------- components / boilerplate
struct Comp { int seed, x0, y0, x1, y1, n; };

static std::vector<Comp> components(const std::vector<uint8_t>& ink, int w, int h) {
    std::vector<uint8_t> seen((size_t)w * h, 0); std::vector<Comp> out; std::vector<int> st;
    for (size_t s = 0; s < ink.size(); s++) {
        if (!ink[s] || seen[s]) continue;
        int x0 = w, y0 = h, x1 = 0, y1 = 0, n = 0; seen[s] = 1; st.clear(); st.push_back((int)s);
        while (!st.empty()) {
            const int p = st.back(); st.pop_back(); const int x = p % w, y = p / w; n++;
            x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y);
            for (int dy = -1; dy <= 1; dy++) { const int yy = y + dy; if (yy < 0 || yy >= h) continue;
                for (int dx = -1; dx <= 1; dx++) { const int xx = x + dx; if (xx < 0 || xx >= w) continue; const int q = yy * w + xx; if (ink[q] && !seen[q]) { seen[q] = 1; st.push_back(q); } } }
        }
        out.push_back({(int)s, x0, y0, x1, y1, n});
    }
    return out;
}
static void eraseComp(std::vector<uint8_t>& ink, int w, int h, int seed) {
    std::vector<int> st{seed}; ink[seed] = 0;
    while (!st.empty()) {
        const int p = st.back(); st.pop_back(); const int x = p % w, y = p / w;
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) { const int xx = x + dx, yy = y + dy; if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue; const int q = yy * w + xx; if (ink[q]) { ink[q] = 0; st.push_back(q); } }
    }
}

static int removeBoilerplate(PreppedSet& set) {
    auto& P = set.pages; const int n = (int)P.size(); const double mm = P[0]->pg->dpi / 25.4, zone = 32 * mm; int removed = 0;
    std::vector<const std::vector<uint8_t>*> snap; if (n >= 3) for (auto& p : P) snap.push_back(&p->ink);
    std::vector<std::vector<Comp>> comps; for (auto& p : P) comps.push_back(components(p->cl, p->pg->w, p->pg->h));
    auto periph = [&](const Comp& c, int w, int h) { return c.x0 < zone || c.y0 < zone || c.x1 > w - zone || c.y1 > h - zone; };
    const double q = 1.5 * mm;
    using Key = std::tuple<int, int, int, int>;
    auto key = [&](const Comp& c) { return Key{rnd(c.x0 / q), rnd(c.y0 / q), rnd((c.x1 - c.x0) / q), rnd((c.y1 - c.y0) / q)}; };
    std::map<Key, std::set<int>> buckets;
    for (int pi = 0; pi < n; pi++) for (const Comp& c : comps[pi]) {
        if (c.n < 4 || !periph(c, P[pi]->pg->w, P[pi]->pg->h) || std::max(c.x1 - c.x0, c.y1 - c.y0) > 120 * mm) continue;
        buckets[key(c)].insert(pi);
    }
    const int minPages = std::max(3, (int)std::ceil(0.5 * n));
    std::vector<std::pair<int, Comp>> boxes;
    for (int pi = 0; pi < n; pi++) for (const Comp& c : comps[pi]) {
        if (c.n < 4 || !periph(c, P[pi]->pg->w, P[pi]->pg->h) || std::max(c.x1 - c.x0, c.y1 - c.y0) > 120 * mm) continue;
        const Key k = key(c); const int a = std::get<0>(k), b = std::get<1>(k), d = std::get<2>(k), e = std::get<3>(k);
        std::set<int> s;
        for (int da = -1; da <= 1; da++) for (int db = -1; db <= 1; db++) { auto it = buckets.find(Key{a + da, b + db, d, e}); if (it != buckets.end()) for (int x : it->second) s.insert(x); }
        if ((int)s.size() >= minPages) { eraseComp(P[pi]->cl, P[pi]->pg->w, P[pi]->pg->h, c.seed); boxes.push_back({pi, c}); removed++; }
    }
    for (auto& [pi, bx] : boxes) {
        if (bx.x1 - bx.x0 < 6 * mm) continue;
        auto& p = *P[pi]; const int w = p.pg->w, h = p.pg->h;
        for (const Comp& c : comps[pi]) if (c.seed != bx.seed && c.x0 >= bx.x0 && c.x1 <= bx.x1 && c.y0 >= bx.y0 && c.y1 <= bx.y1 && p.cl[c.seed]) { eraseComp(p.cl, w, h, c.seed); removed++; }
    }
    for (int pi = 0; pi < n; pi++) for (const Comp& c : comps[pi]) {
        const double w = (c.x1 - c.x0 + 1) / mm, h = (c.y1 - c.y0 + 1) / mm;
        if (std::fabs(w - 50) < 1.6 && std::fabs(h - 50) < 1.6 && c.n < 3 * 4 * 50 * mm * 0.5 + 400 * mm && P[pi]->cl[c.seed]) {
            auto& p = *P[pi]; const int cx = rnd((c.x0 + c.x1) / 2.0), cy = rnd((c.y0 + c.y1) / 2.0); int inner = 0;
            for (int dy = -3; dy <= 3; dy++) inner += p.cl[(size_t)(cy + dy) * p.pg->w + cx] ? 1 : 0;
            if (inner < 7) {
                for (const Comp& c2 : comps[pi]) if (c2.x0 >= c.x0 && c2.x1 <= c.x1 && c2.y0 >= c.y0 && c2.y1 <= c.y1 && p.cl[c2.seed]) eraseComp(p.cl, p.pg->w, p.pg->h, c2.seed);
                removed++;
            }
        }
    }
    if (n >= 3) {
        const int w = P[0]->pg->w, h = P[0]->pg->h; bool same = true; for (auto& p : P) if (p->pg->w != w || p->pg->h != h) same = false;
        if (same) {
            std::vector<uint8_t> cnt((size_t)w * h, 0); const int need = std::max(3, (int)std::ceil(0.5 * n)), z = rnd(32 * mm);
            for (int pi = 0; pi < n; pi++) { const auto& sk = *snap[pi]; for (int y = 0; y < h; y++) { const bool edgeY = y < z || y >= h - z; for (int x = 0; x < w; x++) if (sk[(size_t)y * w + x] && (edgeY || x < z || x >= w - z)) cnt[(size_t)y * w + x]++; } }
            std::vector<uint8_t> tm((size_t)w * h, 0); int any = 0; for (size_t i = 0; i < tm.size(); i++) if (cnt[i] >= need) { tm[i] = 1; any++; }
            if (any) {
                for (const Comp& c : components(tm, w, h)) {
                    const int cw = c.x1 - c.x0 + 1, ch = c.y1 - c.y0 + 1; if (c.n < 12) continue;
                    const bool box = cw >= 6 * mm && ch >= 3 * mm && cw <= 80 * mm && ch <= 40 * mm && c.n < 0.3 * cw * ch;
                    if (box) for (auto& p : P) for (int y = std::max(0, c.y0 - 2); y <= std::min(h - 1, c.y1 + 2); y++) for (int x = std::max(0, c.x0 - 2); x <= std::min(w - 1, c.x1 + 2); x++) if (p->cl[(size_t)y * w + x]) { p->cl[(size_t)y * w + x] = 0; removed++; }
                }
                for (auto& p : P) for (int y = 1; y < h - 1; y++) for (int x = 1; x < w - 1; x++) { const size_t i = (size_t)y * w + x; if (p->cl[i] && (tm[i] || tm[i - 1] || tm[i + 1] || tm[i - w] || tm[i + w])) { p->cl[i] = 0; removed++; } }
                const int R = std::max(2, rnd(2.5 * mm));
                std::vector<uint8_t> dm((size_t)w * h, 0), rowRun((size_t)w * h, 0);
                for (int y = 0; y < h; y++) {
                    long last = -1000000000L; for (int x = 0; x < w; x++) { if (tm[(size_t)y * w + x]) last = x; if (x - last <= R) rowRun[(size_t)y * w + x] = 1; }
                    last = 1000000000L; for (int x = w - 1; x >= 0; x--) { if (tm[(size_t)y * w + x]) last = x; if (last - x <= R) rowRun[(size_t)y * w + x] = 1; }
                }
                for (int x = 0; x < w; x++) {
                    long last = -1000000000L; for (int y = 0; y < h; y++) { if (rowRun[(size_t)y * w + x]) last = y; if (y - last <= R) dm[(size_t)y * w + x] = 1; }
                    last = 1000000000L; for (int y = h - 1; y >= 0; y--) { if (rowRun[(size_t)y * w + x]) last = y; if (last - y <= R) dm[(size_t)y * w + x] = 1; }
                }
                for (const Comp& c : components(dm, w, h)) {
                    const int cw = c.x1 - c.x0 + 1, ch = c.y1 - c.y0 + 1; if (cw > 70 * mm || ch > 25 * mm || cw < 4 * mm) continue;
                    int tn = 0; for (int y = c.y0; y <= c.y1; y++) for (int x = c.x0; x <= c.x1; x++) tn += tm[(size_t)y * w + x];
                    if (tn < 40) continue;
                    const int pad = rnd(1.2 * mm);
                    for (auto& p : P) for (int y = std::max(0, c.y0 + R - pad); y <= std::min(h - 1, c.y1 - R + pad); y++) for (int x = std::max(0, c.x0 + R - pad); x <= std::min(w - 1, c.x1 - R + pad); x++) if (p->cl[(size_t)y * w + x]) { p->cl[(size_t)y * w + x] = 0; removed++; }
                }
            }
        }
    }
    return removed;
}

static int removeOneOffs(PreppedSet& set) {
    auto& P = set.pages; const double mm = P[0]->pg->dpi / 25.4; int removed = 0;
    static const std::regex re1("^页码\\s*(?::|：)"), re2("^页码$");
    for (auto& pp : P) {
        Prepped& p = *pp; const int w = p.pg->w, h = p.pg->h;
        auto clearBox = [&](int x0, int y0, int x1, int y1) { for (int y = std::max(0, y0); y <= std::min(h - 1, y1); y++) for (int x = std::max(0, x0); x <= std::min(w - 1, x1); x++) if (p.cl[(size_t)y * w + x]) { p.cl[(size_t)y * w + x] = 0; removed++; } };
        const int r = std::max(2, rnd(1.5 * mm));
        // square dilation by radius r, separable (identical result to the naive double loop)
        std::vector<uint8_t> tmp((size_t)w * h, 0), d((size_t)w * h, 0); const auto& src = p.cl;
        for (int y = 0; y < h; y++) { std::vector<int> pre(w + 1, 0); for (int x = 0; x < w; x++) pre[x + 1] = pre[x] + src[(size_t)y * w + x];
            for (int x = 0; x < w; x++) { const int a = std::max(0, x - r), b = std::min(w - 1, x + r); if (pre[b + 1] - pre[a] > 0) tmp[(size_t)y * w + x] = 1; } }
        for (int x = 0; x < w; x++) { std::vector<int> pre(h + 1, 0); for (int y = 0; y < h; y++) pre[y + 1] = pre[y] + tmp[(size_t)y * w + x];
            for (int y = 0; y < h; y++) { const int a = std::max(0, y - r), b = std::min(h - 1, y + r); if (pre[b + 1] - pre[a] > 0) d[(size_t)y * w + x] = 1; } }
        for (const Comp& c : components(d, w, h)) {
            const double cw = (c.x1 - c.x0 + 1 - 2 * r) / mm, ch = (c.y1 - c.y0 + 1 - 2 * r) / mm;
            if (std::fabs(cw - 50) > 3 || std::fabs(ch - 50) > 3) continue;
            int n = 0, area = 0; for (int y = c.y0 + r; y <= c.y1 - r; y++) for (int x = c.x0 + r; x <= c.x1 - r; x++) { area++; n += src[(size_t)y * w + x]; }
            if (n < 0.25 * area && n > 20) clearBox(c.x0 + r - 2, c.y0 + r - 2, c.x1 - r + 2, c.y1 - r + 2);
        }
        for (const TextItem& t : p.pg->texts) if (std::regex_search(t.str, re1) || std::regex_search(t.str, re2))
            clearBox(rnd(t.x - 56 * mm), rnd(t.y - 11 * mm), rnd(t.x + 30 * mm), rnd(t.y + 26 * mm));
    }
    return removed;
}

PreppedSet prepare(const std::vector<const PageImage*>& pages, bool keepBoilerplate) {
    PreppedSet set = preparePages(pages);
    set.removedBoilerplate = keepBoilerplate ? 0 : removeBoilerplate(set) + removeOneOffs(set);
    return set;
}

// ---------------------------------------------------------------------------------------------- labels
std::optional<LabelPlan> planFromLabels(const std::vector<PageImage>& pages) {
    const int n = (int)pages.size(); if (n < 2) return std::nullopt;
    static const std::regex RE("^\\s*(\\d{1,2})\\s*(?:-|–|－)\\s*(\\d{1,2})\\s*$");
    struct Lab { int r, c; double x, y, fs; };
    std::vector<std::optional<Lab>> own(n);
    for (int i = 0; i < n; i++) {
        std::vector<Lab> t;
        for (const TextItem& it : pages[i].texts) { std::smatch m; if (std::regex_match(it.str, m, RE)) t.push_back({std::stoi(m[1]), std::stoi(m[2]), it.x, it.y, it.fs}); }
        if (t.size() == 1) own[i] = t[0];
    }
    std::vector<double> fs; int labelled = 0;
    for (auto& o : own) if (o) { labelled++; fs.push_back(o->fs); }
    if (labelled < std::max(2.0, 0.6 * n)) return std::nullopt;
    std::sort(fs.begin(), fs.end()); const double med = fs[fs.size() >> 1];
    std::map<std::pair<int, int>, int> seen; std::vector<int> keep, excluded; std::vector<Lab> pos;
    for (int i = 0; i < n; i++) {
        const auto& l = own[i];
        if (!l || l->fs < 0.6 * med) { excluded.push_back(i); continue; }
        const auto k = std::make_pair(l->r, l->c);
        if (seen.count(k)) return std::nullopt;
        seen[k] = (int)keep.size(); keep.push_back(i); pos.push_back(*l);
    }
    if (keep.size() < 2) return std::nullopt;
    int rows = 0, cols = 0; for (auto& p : pos) { rows = std::max(rows, p.r); cols = std::max(cols, p.c); }
    if (rows * cols > 4 * (int)keep.size() + 8) return std::nullopt;
    LabelPlan pl; pl.cells.assign(rows, std::vector<int>(cols, -1));
    for (size_t k = 0; k < pos.size(); k++) { if (pos[k].r < 1 || pos[k].c < 1) return std::nullopt; pl.cells[pos[k].r - 1][pos[k].c - 1] = (int)k; }
    pl.keep = keep; pl.excluded = excluded; pl.rows = rows; pl.cols = cols; pl.padded = rows * cols - (int)keep.size();
    return pl;
}

}  // namespace p2p
