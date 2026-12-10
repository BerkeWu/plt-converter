#include "pdfz.h"
#include "cmykjpeg.h"
#include <qpdf/Buffer.hh>
#include <qpdf/Pl_Buffer.hh>
#include <qpdf/Pl_Flate.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <unordered_map>
#include <atomic>
#include <thread>
#ifdef PDFZ_HARFBUZZ
#  include <hb.h>
#  include <hb-ot.h>
#  include <hb-subset.h>
#endif
#ifdef PDFZ_ZOPFLI
#  if __has_include(<zopfli/zopfli.h>)
extern "C" {
#    include <zopfli/zopfli.h>
}
#  else
extern "C" {
#    include <zopfli.h>
}
#  endif
#endif

namespace pdfz {
namespace {

namespace fs = std::filesystem;
using Mat = std::array<double, 6>;

std::string toU8(const fs::path& p) { auto s = p.u8string(); return std::string(s.begin(), s.end()); }

Mat mul(const Mat& a, const Mat& b) {   // apply a, then b
    return {a[0] * b[0] + a[1] * b[2], a[0] * b[1] + a[1] * b[3], a[2] * b[0] + a[3] * b[2], a[2] * b[1] + a[3] * b[3],
            a[4] * b[0] + a[5] * b[2] + b[4], a[4] * b[1] + a[5] * b[3] + b[5]};
}
void ap(const Mat& m, double x, double y, double& ox, double& oy) { ox = m[0] * x + m[2] * y + m[4]; oy = m[1] * x + m[3] * y + m[5]; }

// ---------------------------------------------------------------- content stream tokenizer
struct Tok { size_t b = 0, e = 0; double v = 0; bool num = false; };
struct Ins {
    size_t t0 = 0, t1 = 0;      // argument tokens [t0,t1)
    size_t ob = 0, oe = 0;      // operator bytes
    size_t b = 0, e = 0;        // whole instruction bytes
    bool inl = false;           // inline image (opaque)
};
struct Parsed {
    std::string_view d;
    std::vector<Tok> toks;
    std::vector<Ins> ins;
    bool ok = true;
    std::string_view op(const Ins& i) const { return d.substr(i.ob, i.oe - i.ob); }
    std::string_view arg(const Ins& i, size_t k) const { const Tok& t = toks[i.t0 + k]; return d.substr(t.b, t.e - t.b); }
    size_t nargs(const Ins& i) const { return i.t1 - i.t0; }
};

inline bool isWs(unsigned char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0; }
inline bool isDelim(unsigned char c) { return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%'; }

void parse(std::string_view d, Parsed& P) {
    P.d = d; P.toks.clear(); P.ins.clear(); P.ok = true;
    const size_t n = d.size();
    size_t i = 0, argStart = 0, instBegin = (size_t)-1;
    auto skipString = [&](size_t& k) {   // at '('
        int depth = 0;
        for (; k < n; ++k) {
            char c = d[k];
            if (c == '\\') { ++k; continue; }
            if (c == '(') ++depth;
            else if (c == ')') { if (--depth == 0) { ++k; return true; } }
        }
        return false;
    };
    while (true) {
        while (i < n) {
            if (isWs((unsigned char)d[i])) ++i;
            else if (d[i] == '%') { while (i < n && d[i] != '\n' && d[i] != '\r') ++i; }
            else break;
        }
        if (i >= n) break;
        const size_t b = i;
        if (instBegin == (size_t)-1) instBegin = b;
        const char c = d[i];
        auto push = [&](size_t e, bool num, double v) { P.toks.push_back({b, e, v, num}); };
        if (c == '/') { ++i; while (i < n && !isWs((unsigned char)d[i]) && !isDelim((unsigned char)d[i])) ++i; push(i, false, 0); }
        else if (c == '(') { if (!skipString(i)) { P.ok = false; return; } push(i, false, 0); }
        else if (c == '<' && i + 1 < n && d[i + 1] == '<') {
            int depth = 0;
            while (i < n) {
                if (d[i] == '(') { if (!skipString(i)) { P.ok = false; return; } continue; }
                if (d[i] == '<' && i + 1 < n && d[i + 1] == '<') { ++depth; i += 2; continue; }
                if (d[i] == '<') { while (i < n && d[i] != '>') ++i; if (i < n) ++i; continue; }   // hex string inside the dictionary
                if (d[i] == '>' && i + 1 < n && d[i + 1] == '>') { --depth; i += 2; if (depth == 0) break; continue; }
                ++i;
            }
            if (depth != 0) { P.ok = false; return; }
            push(i, false, 0);
        } else if (c == '<') { while (i < n && d[i] != '>') ++i; if (i >= n) { P.ok = false; return; } ++i; push(i, false, 0); }
        else if (c == '[') {
            int depth = 0;
            while (i < n) {
                if (d[i] == '(') { if (!skipString(i)) { P.ok = false; return; } continue; }
                if (d[i] == '[') ++depth;
                else if (d[i] == ']') { if (--depth == 0) { ++i; break; } }
                ++i;
            }
            if (depth != 0) { P.ok = false; return; }
            push(i, false, 0);
        } else if (c == ']' || c == '>' || c == ')' || c == '{' || c == '}') { P.ok = false; return; }
        else {
            while (i < n && !isWs((unsigned char)d[i]) && !isDelim((unsigned char)d[i])) ++i;
            std::string_view w = d.substr(b, i - b);
            bool numeric = !w.empty();
            for (char ch : w) if (!((ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.')) { numeric = false; break; }
            if (numeric) {
                char tmp[64]; size_t L = std::min<size_t>(w.size(), 63); std::memcpy(tmp, w.data(), L); tmp[L] = 0;
                push(i, true, std::strtod(tmp, nullptr));
                continue;
            }
            Ins in; in.ob = b; in.oe = i; in.b = instBegin; in.e = i; in.t0 = argStart; in.t1 = P.toks.size();
            if (w == "BI") {   // inline image: copy everything up to the closing EI verbatim
                size_t k = i, idpos = std::string_view::npos;
                while (k + 1 < n) { if (d[k] == 'I' && d[k + 1] == 'D' && (k + 2 >= n || isWs((unsigned char)d[k + 2])) && k > 0 && isWs((unsigned char)d[k - 1])) { idpos = k; break; } ++k; }
                if (idpos == std::string_view::npos) { P.ok = false; return; }
                size_t q = idpos + 3, endp = std::string_view::npos;
                while (q + 1 < n) { if (d[q] == 'E' && d[q + 1] == 'I' && isWs((unsigned char)d[q - 1]) && (q + 2 >= n || isWs((unsigned char)d[q + 2]))) { endp = q + 2; break; } ++q; }
                if (endp == std::string_view::npos) { P.ok = false; return; }
                in.inl = true; in.e = endp; in.t1 = in.t0 = P.toks.size(); i = endp;
            }
            P.ins.push_back(in);
            argStart = P.toks.size(); instBegin = (size_t)-1;
        }
    }
    if (argStart != P.toks.size()) P.ok = false;   // dangling operands
}

// ---------------------------------------------------------------- stage 1: cull geometry outside the page
bool isPathOp(std::string_view o) { return o == "m" || o == "l" || o == "c" || o == "v" || o == "y" || o == "h" || o == "re"; }
bool isPaintOp(std::string_view o) {
    return o == "S" || o == "s" || o == "f" || o == "F" || o == "f*" || o == "B" || o == "B*" || o == "b" || o == "b*" || o == "n";
}
bool isStrokeOp(std::string_view o) { return o == "S" || o == "s" || o == "B" || o == "B*" || o == "b" || o == "b*"; }

std::string fmtNum(double v, int dec) {
    char b[48]; std::snprintf(b, sizeof b, "%.*f", dec, v);
    std::string s = b;
    if (s.find('.') != std::string::npos) { while (!s.empty() && s.back() == '0') s.pop_back(); if (!s.empty() && s.back() == '.') s.pop_back(); }
    if (s == "-0" || s.empty()) s = "0";
    return s;
}


// m l l l [l back to start] [h] with an axis-aligned rectangle -> "x y w h re" (same outline, same direction up to the start corner,
// so a fill looks identical).  Only called for fill-only painting.
bool asRect(const Parsed& P, const std::vector<size_t>& pathIns, size_t first, size_t last, std::string& out) {
    std::vector<std::pair<double, double>> pts;
    bool closed = false;
    for (size_t k = first; k <= last; ++k) {
        const Ins& in = P.ins[pathIns[k]];
        const std::string_view op = P.op(in);
        if (op == "h") { if (k != last) return false; closed = true; continue; }
        if ((k == first) != (op == "m")) return false;
        if (op != "m" && op != "l") return false;
        if (P.nargs(in) != 2 || !P.toks[in.t0].num || !P.toks[in.t0 + 1].num) return false;
        pts.push_back({P.toks[in.t0].v, P.toks[in.t0 + 1].v});
    }
    if (!closed) return false;
    if (pts.size() == 5 && pts[4] == pts[0]) pts.pop_back();
    if (pts.size() != 4) return false;
    double x, y, w, h;
    if (pts[0].second == pts[1].second && pts[1].first == pts[2].first && pts[2].second == pts[3].second && pts[3].first == pts[0].first) {
        x = pts[0].first; y = pts[0].second; w = pts[1].first - x; h = pts[2].second - y;                // horizontal first
    } else if (pts[0].first == pts[1].first && pts[1].second == pts[2].second && pts[2].first == pts[3].first && pts[3].second == pts[0].second) {
        x = pts[3].first; y = pts[3].second; w = pts[0].first - x; h = pts[1].second - y;                // vertical first: start at the previous corner
    } else return false;
    if (w == 0 || h == 0) return false;
    out = fmtNum(x, 6) + " " + fmtNum(y, 6) + " " + fmtNum(w, 6) + " " + fmtNum(h, 6) + " re\n";
    return true;
}

struct PageUse { double w = 0, h = 0; };   // displayed size (pt) of an image resource name on this page

struct CullStats { long long total = 0, culled = 0; };

// returns false when the stream could not be handled with confidence (caller keeps the original)
bool cullPage(const Parsed& P, const std::array<double, 4>& pageBox, int roundDec, std::string& out, CullStats& st, std::map<std::string, PageUse>& uses) {
    struct GS { Mat ctm; double lw; std::array<double, 4> clip; };
    GS g{{1, 0, 0, 1, 0, 0}, 1.0, pageBox};
    std::vector<GS> stack;
    struct Sub { size_t first, last; double x0, y0, x1, y1; };
    std::vector<size_t> pathIns, clipIns;
    std::vector<Sub> subs;
    bool pendingClip = false;
    out.clear(); out.reserve(P.d.size() / 2);

    auto emit = [&](const Ins& in, bool round, bool translationOnly = false) {
        if (in.inl) { out.append(P.d.substr(in.b, in.e - in.b)); out += '\n'; return; }
        for (size_t k = in.t0; k < in.t1; ++k) {
            const Tok& t = P.toks[k];
            const bool r = round && t.num && (!translationOnly || k >= in.t1 - 2);
            if (r) out += fmtNum(t.v, translationOnly ? (roundDec <= 1 ? 2 : 3) : roundDec); else out.append(P.d.substr(t.b, t.e - t.b));
            out += ' ';
        }
        out.append(P.d.substr(in.ob, in.oe - in.ob)); out += '\n';
    };
    auto numArg = [&](const Ins& in, size_t k) { return P.toks[in.t0 + k].v; };
    auto allNum = [&](const Ins& in, size_t cnt) {
        if (P.nargs(in) != cnt) return false;
        for (size_t k = 0; k < cnt; ++k) if (!P.toks[in.t0 + k].num) return false;
        return true;
    };

    for (size_t ii = 0; ii < P.ins.size(); ++ii) {
        const Ins& in = P.ins[ii];
        if (in.inl) { if (!pathIns.empty()) return false; emit(in, false); continue; }
        const std::string_view op = P.op(in);
        if (isPathOp(op)) {
            pathIns.push_back(ii);
            auto addPt = [&](double x, double y) {
                double X, Y; ap(g.ctm, x, y, X, Y);
                Sub& s = subs.back(); s.x0 = std::min(s.x0, X); s.x1 = std::max(s.x1, X); s.y0 = std::min(s.y0, Y); s.y1 = std::max(s.y1, Y);
            };
            const double inf = 1e300;
            if (op == "m") { if (!allNum(in, 2)) return false; subs.push_back({pathIns.size() - 1, pathIns.size() - 1, inf, inf, -inf, -inf}); addPt(numArg(in, 0), numArg(in, 1)); }
            else if (op == "re") {
                if (!allNum(in, 4)) return false;
                subs.push_back({pathIns.size() - 1, pathIns.size() - 1, inf, inf, -inf, -inf});
                double x = numArg(in, 0), y = numArg(in, 1), w = numArg(in, 2), h = numArg(in, 3);
                addPt(x, y); addPt(x + w, y); addPt(x + w, y + h); addPt(x, y + h);
            } else {
                if (subs.empty()) return false;   // segment without a current point
                subs.back().last = pathIns.size() - 1;
                if (op == "l") { if (!allNum(in, 2)) return false; addPt(numArg(in, 0), numArg(in, 1)); }
                else if (op == "c") { if (!allNum(in, 6)) return false; for (int k = 0; k < 6; k += 2) addPt(numArg(in, k), numArg(in, k + 1)); }
                else if (op == "v" || op == "y") { if (!allNum(in, 4)) return false; for (int k = 0; k < 4; k += 2) addPt(numArg(in, k), numArg(in, k + 1)); }
                else if (op == "h") { if (P.nargs(in) != 0) return false; }
            }
            continue;
        }
        if (op == "W" || op == "W*") { if (pathIns.empty()) return false; pendingClip = true; clipIns.push_back(ii); continue; }
        if (isPaintOp(op)) {
            if (P.nargs(in) != 0) return false;
            if (pendingClip) {
                // the path is a clipping path: keep everything, tighten the clip box
                double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
                for (auto& s : subs) { x0 = std::min(x0, s.x0); y0 = std::min(y0, s.y0); x1 = std::max(x1, s.x1); y1 = std::max(y1, s.y1); }
                if (!subs.empty()) { g.clip = {std::max(g.clip[0], x0), std::max(g.clip[1], y0), std::min(g.clip[2], x1), std::min(g.clip[3], y1)}; }
                for (size_t pi : pathIns) emit(P.ins[pi], false);
                for (size_t ci : clipIns) emit(P.ins[ci], false);
                emit(in, false);
            } else if (op == "n") {
                // path ended without painting: nothing to draw
                st.total += (long long)pathIns.size(); st.culled += (long long)pathIns.size();
            } else {
                const bool stroke = isStrokeOp(op);
                const double det = std::fabs(g.ctm[0] * g.ctm[3] - g.ctm[1] * g.ctm[2]);
                const double lwDev = g.lw * std::sqrt(det);
                const double m = stroke ? std::max(lwDev * 5.0, 1.0) + 0.5 : 0.5;
                std::vector<char> drop(pathIns.size(), 0);
                for (auto& s : subs) {
                    if (s.x1 < g.clip[0] - m || s.x0 > g.clip[2] + m || s.y1 < g.clip[1] - m || s.y0 > g.clip[3] + m)
                        for (size_t k = s.first; k <= s.last; ++k) drop[k] = 1;
                }
                // a trailing "h" belongs to the sub-path before it; subs record it through `last`
                const bool fillOnly = op == "f" || op == "F" || op == "f*";
                std::vector<int> rectAt(pathIns.size(), -1);   // fill-only: closed axis-aligned 4-point paths become "x y w h re"
                std::vector<std::string> rectText;
                if (fillOnly) {
                    for (auto& s : subs) {
                        if (drop[s.first]) continue;
                        std::string txt;
                        if (asRect(P, pathIns, s.first, s.last, txt)) { rectAt[s.first] = (int)rectText.size(); rectText.push_back(std::move(txt)); }
                    }
                }
                bool any = false;
                for (size_t k = 0; k < pathIns.size(); ++k) {
                    ++st.total;
                    if (drop[k]) { ++st.culled; continue; }
                    any = true;
                    if (rectAt[k] >= 0) {
                        out += rectText[rectAt[k]];
                        size_t last = k;
                        for (auto& s : subs) if (s.first == k) last = s.last;
                        st.total += (long long)(last - k);
                        k = last;
                        continue;
                    }
                    std::string_view o2 = P.op(P.ins[pathIns[k]]);
                    emit(P.ins[pathIns[k]], roundDec >= 0 && (o2 == "m" || o2 == "l" || o2 == "c" || o2 == "v" || o2 == "y" || o2 == "re"));
                }
                if (any) emit(in, false);
            }
            pathIns.clear(); clipIns.clear(); subs.clear(); pendingClip = false;
            continue;
        }
        // any other operator while a path is under construction is not valid PDF: give up on this page
        if (!pathIns.empty()) return false;
        if (op == "q") { stack.push_back(g); emit(in, false); }
        else if (op == "Q") { if (stack.empty()) return false; g = stack.back(); stack.pop_back(); emit(in, false); }
        else if (op == "cm") {
            if (!allNum(in, 6)) return false;
            Mat m{numArg(in, 0), numArg(in, 1), numArg(in, 2), numArg(in, 3), numArg(in, 4), numArg(in, 5)};
            g.ctm = mul(m, g.ctm); emit(in, roundDec >= 0, true);
        } else if (op == "w") { if (!allNum(in, 1)) return false; g.lw = numArg(in, 0); emit(in, false); }
        else if (op == "Do" && P.nargs(in) == 1) {
            std::string nm(P.arg(in, 0));
            PageUse& u = uses[nm];
            u.w = std::max(u.w, std::hypot(g.ctm[0], g.ctm[1]));
            u.h = std::max(u.h, std::hypot(g.ctm[2], g.ctm[3]));
            emit(in, false);
        } else emit(in, false);
    }
    if (!pathIns.empty()) return false;
    return true;
}

// ---------------------------------------------------------------- stage 2: merge identical q..Q shapes
bool bodyOpAllowed(std::string_view o) {
    static const std::set<std::string_view> ok = {"m", "l", "c", "v", "y", "h", "re", "S", "s", "f", "F", "f*", "B", "B*", "b", "b*", "n", "W", "W*",
                                                  "w", "J", "j", "M", "d", "i", "g", "G", "rg", "RG", "k", "K", "q", "Q", "cm"};
    return ok.count(o) > 0;
}
struct Block { size_t qi, Qi; bool ok; std::string_view body; };

std::vector<Block> scanBlocks(const Parsed& P) {
    std::vector<Block> out;
    std::vector<size_t> stack;
    std::vector<size_t> bad(P.ins.size() + 1, 0);
    for (size_t i = 0; i < P.ins.size(); ++i) bad[i + 1] = bad[i] + ((P.ins[i].inl || !bodyOpAllowed(P.op(P.ins[i]))) ? 1 : 0);
    for (size_t i = 0; i < P.ins.size(); ++i) {
        if (P.ins[i].inl) continue;
        auto o = P.op(P.ins[i]);
        if (o == "q") stack.push_back(i);
        else if (o == "Q") {
            if (stack.empty()) continue;
            size_t qi = stack.back(); stack.pop_back();
            if (qi + 2 >= i) continue;
            const Ins& c = P.ins[qi + 1];
            if (c.inl || P.op(c) != "cm" || P.nargs(c) != 6) continue;
            size_t bs = P.ins[qi + 2].b, be = P.ins[i - 1].e;
            std::string_view body = P.d.substr(bs, be - bs);
            out.push_back({qi, i, bad[i] - bad[qi + 2] == 0 && body.size() >= 40, body});
        }
    }
    return out;
}

// ---------------------------------------------------------------- helpers on QPDF objects
bool readBox(QPDFObjectHandle a, std::array<double, 4>& b) {
    if (!a.isArray() || a.getArrayNItems() != 4) return false;
    double v[4];
    for (int k = 0; k < 4; ++k) { auto e = a.getArrayItem(k); if (!e.isNumber()) return false; v[k] = e.getNumericValue(); }
    b = {std::min(v[0], v[2]), std::min(v[1], v[3]), std::max(v[0], v[2]), std::max(v[1], v[3])};
    return true;
}

bool imageFilterIs(QPDFObjectHandle dict, const char* name) {
    auto f = dict.getKey("/Filter");
    if (f.isName()) return f.getName() == name;
    if (f.isArray()) return f.getArrayNItems() == 1 && f.getArrayItem(0).isName() && f.getArrayItem(0).getName() == name;
    return false;
}

#ifdef PDFZ_ZOPFLI
// Zopfli deflate (zlib container): ~7-12% smaller than zlib -9 on content streams; slow, so it is used for the streams we write
// ourselves (page contents, shared shapes) and run on several threads.
std::string zopfliZlib(const std::string& in) {
    ZopfliOptions o; ZopfliInitOptions(&o);
    o.numiterations = 2; o.blocksplitting = 0;
    unsigned char* out = nullptr; size_t outsize = 0;
    ZopfliCompress(&o, ZOPFLI_FORMAT_ZLIB, (const unsigned char*)in.data(), in.size(), &out, &outsize);
    std::string r((const char*)out, outsize);
    std::free(out);
    return r;
}
#endif

// ---------------------------------------------------------------- resource usage scanner
// Walks every page (through forms and tiling patterns) and records, per indirect object,
//  - the largest size (pt) an image is painted at,
//  - the character codes each font is asked to show.
using OG = std::pair<int, int>;
OG ogOf(const QPDFObjectHandle& h) { return {h.getObjectID(), h.getGeneration()}; }

struct Scan {
    std::map<OG, std::pair<double, double>> img;
    std::map<OG, std::set<unsigned>> codes;
    std::set<OG> badFont;      // fonts whose text could not be decoded with confidence
    bool ok = true;            // every content stream was parsed
    bool noResize = false;     // some image users are invisible to us (annotations, Type3 glyphs)
    bool noFont = false;
    long budget = 300000;
};

struct FontInfo { int bytes = 1; bool bad = false; };

FontInfo fontInfoOf(QPDFObjectHandle f) {
    FontInfo fi;
    try {
        const std::string st = f.getKey("/Subtype").isName() ? f.getKey("/Subtype").getName() : "";
        if (st == "/Type0") {
            auto e = f.getKey("/Encoding");
            if (e.isName() && (e.getName() == "/Identity-H" || e.getName() == "/Identity-V")) fi.bytes = 2; else fi.bad = true;
        } else if (st == "/TrueType" || st == "/Type1" || st == "/MMType1") fi.bytes = 1;
        else fi.bad = true;
    } catch (...) { fi.bad = true; }
    return fi;
}

// string operands of one token ("(abc)", "<4142>" or an array of them)
void tokenStrings(std::string_view t, std::vector<std::string>& out) {
    size_t i = 0; const size_t n = t.size();
    while (i < n) {
        if (t[i] == '(') {
            std::string s; int depth = 0;
            for (; i < n; ++i) {
                char c = t[i];
                if (c == '\\') {
                    if (++i >= n) break;
                    c = t[i];
                    if (c >= '0' && c <= '7') { int v = 0, k = 0; while (k < 3 && i < n && t[i] >= '0' && t[i] <= '7') { v = v * 8 + (t[i] - '0'); ++i; ++k; } --i; s += (char)v; }
                    else if (c == 'n') s += '\n'; else if (c == 'r') s += '\r'; else if (c == 't') s += '\t';
                    else if (c == 'b') s += '\b'; else if (c == 'f') s += '\f';
                    else if (c == '\n') {} else if (c == '\r') { if (i + 1 < n && t[i + 1] == '\n') ++i; }
                    else s += c;
                    continue;
                }
                if (c == '(') { if (depth++ > 0) s += c; continue; }
                if (c == ')') { if (--depth == 0) { ++i; break; } s += c; continue; }
                s += c;
            }
            out.push_back(std::move(s));
        } else if (t[i] == '<' && !(i + 1 < n && t[i + 1] == '<')) {
            std::string s; int hi = -1;
            for (++i; i < n && t[i] != '>'; ++i) {
                char c = t[i]; int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
                if (v < 0) continue;
                if (hi < 0) hi = v; else { s += (char)(hi * 16 + v); hi = -1; }
            }
            if (hi >= 0) s += (char)(hi * 16);
            if (i < n) ++i;
            out.push_back(std::move(s));
        } else ++i;
    }
}

void scanStream(Scan& S, std::string_view data, QPDFObjectHandle res, const Mat& ctm0, int depth);

void scanForm(Scan& S, QPDFObjectHandle form, QPDFObjectHandle parentRes, const Mat& ctm, int depth, bool isPattern, const Mat* patBase) {
    try {
        auto d = form.getDict();
        Mat m{1, 0, 0, 1, 0, 0};
        auto mo = d.getKey("/Matrix");
        if (mo.isArray() && mo.getArrayNItems() == 6) {
            for (int k = 0; k < 6; ++k) { auto e = mo.getArrayItem(k); if (!e.isNumber()) { S.ok = false; return; } m[k] = e.getNumericValue(); }
        }
        Mat c = isPattern ? mul(m, *patBase) : mul(m, ctm);
        auto r = d.getKey("/Resources");
        if (!r.isDictionary()) r = parentRes;
        auto buf = form.getStreamData(qpdf_dl_all);
        scanStream(S, std::string_view((const char*)buf->getBuffer(), buf->getSize()), r, c, depth + 1);
    } catch (...) { S.ok = false; }
}

void scanStream(Scan& S, std::string_view data, QPDFObjectHandle res, const Mat& ctm0, int depth) {
    if (depth > 12 || --S.budget < 0) { S.ok = false; return; }
    Parsed P; parse(data, P);
    if (!P.ok) { S.ok = false; return; }
    struct G { Mat ctm; OG font{0, 0}; FontInfo fi; bool hasFont = false; };
    std::vector<G> stack; G g; g.ctm = ctm0;
    auto sub = [&](const char* k) { return res.isDictionary() ? res.getKey(k) : QPDFObjectHandle::newNull(); };
    QPDFObjectHandle fonts = sub("/Font"), xos = sub("/XObject"), pats = sub("/Pattern"), egs = sub("/ExtGState");
    auto nameOf = [&](const Ins& in, size_t k) { return std::string(P.arg(in, k)); };
    auto showStrings = [&](const Ins& in) {
        if (!g.hasFont || g.font.first == 0 || g.fi.bad) return;
        std::vector<std::string> strs;
        for (size_t k = 0; k < P.nargs(in); ++k) { const Tok& t = P.toks[in.t0 + k]; tokenStrings(P.d.substr(t.b, t.e - t.b), strs); }
        auto& cs = S.codes[g.font];
        for (auto& s : strs) {
            if (g.fi.bytes == 2) { for (size_t i = 0; i + 1 < s.size(); i += 2) cs.insert(((unsigned char)s[i] << 8) | (unsigned char)s[i + 1]); if (s.size() & 1) S.badFont.insert(g.font); }
            else for (unsigned char ch : s) cs.insert(ch);
        }
    };
    for (const Ins& in : P.ins) {
        if (in.inl) continue;
        const std::string_view op = P.op(in);
        try {
            if (op == "q") stack.push_back(g);
            else if (op == "Q") { if (!stack.empty()) { g = stack.back(); stack.pop_back(); } }
            else if (op == "cm") {
                if (P.nargs(in) != 6) { S.ok = false; return; }
                Mat m; for (int k = 0; k < 6; ++k) { if (!P.toks[in.t0 + k].num) { S.ok = false; return; } m[k] = P.toks[in.t0 + k].v; }
                g.ctm = mul(m, g.ctm);
            } else if (op == "Do" && P.nargs(in) == 1 && xos.isDictionary()) {
                auto x = xos.getKey(nameOf(in, 0));
                if (!x.isStream()) continue;
                auto st = x.getDict().getKey("/Subtype");
                if (!st.isName()) continue;
                if (st.getName() == "/Image") {
                    if (x.getObjectID() == 0) continue;
                    auto& u = S.img[ogOf(x)];
                    u.first = std::max(u.first, std::hypot(g.ctm[0], g.ctm[1]));
                    u.second = std::max(u.second, std::hypot(g.ctm[2], g.ctm[3]));
                } else if (st.getName() == "/Form") scanForm(S, x, res, g.ctm, depth, false, nullptr);
            } else if (op == "Tf" && P.nargs(in) == 2) {
                g.hasFont = false;
                auto f = fonts.isDictionary() ? fonts.getKey(nameOf(in, 0)) : QPDFObjectHandle::newNull();
                if (f.isDictionary() && f.getObjectID() != 0) {
                    g.font = ogOf(f); g.fi = fontInfoOf(f); g.hasFont = true;
                    auto st = f.getKey("/Subtype");
                    if (st.isName() && st.getName() == "/Type3") S.noResize = true;
                    if (g.fi.bad) S.badFont.insert(g.font);
                }
            } else if (op == "Tj" || op == "'" || op == "TJ" || op == "\"") showStrings(in);
            else if (op == "scn" || op == "SCN" || op == "sc" || op == "SC") {
                if (P.nargs(in) >= 1 && pats.isDictionary()) {
                    std::string_view last = P.arg(in, P.nargs(in) - 1);
                    if (!last.empty() && last[0] == '/') {
                        auto p = pats.getKey(std::string(last));
                        if (p.isStream() && p.getDict().getKey("/PatternType").isInteger() && p.getDict().getKey("/PatternType").getIntValue() == 1)
                            scanForm(S, p, res, g.ctm, depth, true, &ctm0);
                    }
                }
            } else if (op == "gs" && P.nargs(in) == 1 && egs.isDictionary()) {
                auto e = egs.getKey(nameOf(in, 0));
                if (e.isDictionary() && e.hasKey("/Font")) S.ok = false;
            }
        } catch (...) { S.ok = false; return; }
    }
}

Scan scanDocument(QPDF& pdf, std::vector<QPDFPageObjectHelper>& pages) {
    Scan S;
    try {
        auto af = pdf.getRoot().getKey("/AcroForm");
        if (af.isDictionary()) {   // form fields draw with their own (default resource) fonts; an empty form is harmless
            auto fl = af.getKey("/Fields");
            if (!fl.isArray() || fl.getArrayNItems() > 0) S.noFont = true;
        }
        for (auto& pg : pages) {
            auto po = pg.getObjectHandle();
            auto an = po.getKey("/Annots");
            if (an.isArray())
                for (int i = 0; i < an.getArrayNItems(); ++i) {
                    auto a = an.getArrayItem(i);
                    if (a.isDictionary() && a.hasKey("/AP")) { S.noFont = true; S.noResize = true; }
                }
            Pl_Buffer pl("scan");
            po.pipePageContents(&pl);
            pl.finish();
            auto buf = std::unique_ptr<Buffer>(pl.getBuffer());
            scanStream(S, std::string_view((const char*)buf->getBuffer(), buf->getSize()), pg.getAttribute("/Resources", false), {1, 0, 0, 1, 0, 0}, 0);
        }
    } catch (...) { S.ok = false; }
    if (!S.ok) { S.noResize = true; S.noFont = true; }
    return S;
}

// ---------------------------------------------------------------- relative offsets
// Flattened artwork is a long list of "q 1 0 0 1 x y cm <shape> Q" blocks.  Inside one q ... Q the blocks are rewritten as
// "1 0 0 1 dx dy cm <shape>" with the change of the origin, so equal steps repeat and deflate collapses them.  Only blocks whose
// body cannot change the graphics state are joined; positions stay exact (integer arithmetic on the decimal text).
bool scaledNum(std::string_view t, long long& out) {
    size_t i = 0; bool neg = false;
    if (i < t.size() && (t[i] == '-' || t[i] == '+')) { neg = t[i] == '-'; ++i; }
    long long ip = 0, fp = 0; int fd = 0; bool dot = false, any = false;
    for (; i < t.size(); ++i) {
        char c = t[i];
        if (c == '.') { if (dot) return false; dot = true; continue; }
        if (c < '0' || c > '9') return false;
        any = true;
        if (!dot) { ip = ip * 10 + (c - '0'); if (ip > 100000000LL) return false; }
        else { if (fd >= 6) return false; fp = fp * 10 + (c - '0'); ++fd; }
    }
    if (!any) return false;
    for (; fd < 6; ++fd) fp *= 10;
    out = (neg ? -1 : 1) * (ip * 1000000LL + fp);
    return true;
}
std::string scaledStr(long long v) {
    if (v == 0) return "0";
    std::string s; bool neg = v < 0; if (neg) v = -v;
    long long ip = v / 1000000, fp = v % 1000000;
    s = std::to_string(ip);
    if (fp) { char b[8]; std::snprintf(b, sizeof b, "%06lld", fp); std::string f = b; while (f.back() == '0') f.pop_back(); s += "." + f; }
    return (neg ? "-" : "") + s;
}
bool bodyOp(std::string_view o) {
    return o == "m" || o == "l" || o == "c" || o == "v" || o == "y" || o == "h" || o == "re" || o == "f" || o == "F" || o == "f*" || o == "S" ||
           o == "s" || o == "B" || o == "B*" || o == "b" || o == "b*" || o == "n" || o == "Do";
}
std::string relativize(const std::string& text, long long& blocks) {
    Parsed P; parse(text, P);
    if (!P.ok) return text;
    std::string out; out.reserve(text.size() / 2);
    const size_t n = P.ins.size();
    size_t cursor = 0;
    bool run = false; long long cx = 0, cy = 0; int inRun = 0;
    auto closeRun = [&] { if (run) { out += "Q\n"; run = false; inRun = 0; } };
    for (size_t k = 0; k < n;) {
        const Ins& in = P.ins[k];
        bool matched = false; size_t j = k;
        long long x = 0, y = 0;
        if (!in.inl && P.op(in) == "q" && P.nargs(in) == 0 && k + 2 < n) {
            const Ins& c = P.ins[k + 1];
            long long a[6]; bool ok = !c.inl && P.op(c) == "cm" && P.nargs(c) == 6;
            for (int t = 0; ok && t < 6; ++t) ok = P.toks[c.t0 + t].num && scaledNum(P.arg(c, t), a[t]);
            if (ok && a[0] == 1000000 && a[1] == 0 && a[2] == 0 && a[3] == 1000000) {
                j = k + 2;
                while (j < n && !P.ins[j].inl && bodyOp(P.op(P.ins[j]))) ++j;
                if (j < n && !P.ins[j].inl && P.op(P.ins[j]) == "Q" && P.nargs(P.ins[j]) == 0) { matched = true; x = a[4]; y = a[5]; }
            }
        }
        std::string_view gap = P.d.substr(cursor, in.b - cursor);
        bool gapBlank = true;
        for (char ch : gap) if (!isWs((unsigned char)ch)) { gapBlank = false; break; }
        if (matched && run && !gapBlank) closeRun();
        if (matched) {
            ++blocks;
            if (j > k + 2) {   // empty bodies (everything culled) simply disappear
                if (run && inRun >= 200) closeRun();   // keep the accumulated float error of the viewer tiny
                if (!run) { out.append(gap); if (gapBlank && (out.empty() || !isWs((unsigned char)out.back()))) out += "\n"; out += "q\n"; run = true; cx = cy = 0; inRun = 0; }
                out += "1 0 0 1 " + scaledStr(x - cx) + " " + scaledStr(y - cy) + " cm\n";
                out.append(P.d.substr(P.ins[k + 2].b, P.ins[j - 1].e - P.ins[k + 2].b));
                out += "\n";
                cx = x; cy = y; ++inRun;
            }
            cursor = P.ins[j].e; k = j + 1;
        } else {
            closeRun();
            out.append(P.d.substr(cursor, in.e - cursor));
            cursor = in.e; ++k;
        }
    }
    closeRun();
    out.append(P.d.substr(cursor));
    return out;
}

// Every page of a merged file carried its own copy of the same fonts.  Identical font programs / ToUnicode maps, font descriptors,
// CID fonts and font dictionaries are stored once and referenced from everywhere (bottom-up, so equal children give equal keys).
namespace {
void visitDicts(QPDFObjectHandle h, const std::function<void(QPDFObjectHandle&, const std::string&)>& f, int depth = 0) {
    if (depth > 12) return;
    if (h.isStream()) h = h.getDict();
    if (h.isDictionary()) {
        for (auto& k : h.getKeys()) {
            auto v = h.getKey(k);
            f(h, k);
            if (!v.isIndirect() && (v.isDictionary() || v.isArray())) visitDicts(v, f, depth + 1);
        }
    } else if (h.isArray()) {
        for (int i = 0; i < h.getArrayNItems(); ++i) {
            auto v = h.getArrayItem(i);
            if (!v.isIndirect() && (v.isDictionary() || v.isArray())) visitDicts(v, f, depth + 1);
        }
    }
}
std::string dictKey(QPDFObjectHandle d) { return d.shallowCopy().unparse(); }
}  // namespace

int mergeFontObjects(QPDF& pdf) {
    int merged = 0;
    auto all = pdf.getAllObjects();
    // A: streams (font programs, ToUnicode, CIDToGIDMap)
    {
        std::unordered_map<std::string, QPDFObjectHandle> seen;
        for (auto& o : all) {
            try {
                visitDicts(o, [&](QPDFObjectHandle& d, const std::string& k) {
                    if (k != "/FontFile" && k != "/FontFile2" && k != "/FontFile3" && k != "/ToUnicode" && k != "/CIDToGIDMap") return;
                    auto s = d.getKey(k);
                    if (!s.isStream() || s.getObjectID() == 0) return;
                    auto raw = s.getRawStreamData();
                    std::string key = k + "|";
                    auto sd = s.getDict();
                    for (const char* l : {"/Subtype", "/Filter", "/Length1", "/Length2", "/Length3"}) { auto v = sd.getKey(l); key += v.isNull() ? "-" : v.unparse(); key += ","; }
                    key += "|"; key.append((const char*)raw->getBuffer(), raw->getSize());
                    auto it = seen.find(key);
                    if (it == seen.end()) seen.emplace(std::move(key), s);
                    else if (it->second.getObjectID() != s.getObjectID()) { d.replaceKey(k, it->second); ++merged; }
                });
            } catch (...) {}
        }
    }
    auto pass = [&](const char* holderKey, bool inArray, bool fontResources) {
        std::unordered_map<std::string, QPDFObjectHandle> seen;
        auto consider = [&](QPDFObjectHandle& owner, const std::string& key, int idx, QPDFObjectHandle v) {
            if (!v.isDictionary() || v.getObjectID() == 0) return;
            const std::string kk = dictKey(v);
            auto it = seen.find(kk);
            if (it == seen.end()) { seen.emplace(kk, v); return; }
            if (it->second.getObjectID() == v.getObjectID()) return;
            if (idx >= 0) owner.setArrayItem(idx, it->second); else owner.replaceKey(key, it->second);
            ++merged;
        };
        for (auto& o : all) {
            try {
                visitDicts(o, [&](QPDFObjectHandle& d, const std::string& k) {
                    if (fontResources) {
                        if (k != "/Font") return;
                        auto fd = d.getKey(k);
                        if (!fd.isDictionary()) return;
                        for (auto& fk : fd.getKeys()) {
                            auto fv = fd.getKey(fk);
                            if (fv.isDictionary() && fv.getKey("/Type").isName() && fv.getKey("/Type").getName() == "/Font") consider(fd, fk, -1, fv);
                        }
                    } else if (k == holderKey) {
                        auto v = d.getKey(k);
                        if (inArray) { if (v.isArray()) for (int i = 0; i < v.getArrayNItems(); ++i) consider(v, "", i, v.getArrayItem(i)); }
                        else consider(d, k, -1, v);
                    }
                });
            } catch (...) {}
        }
    };
    // E: forms carry their own direct /Resources and /Group dictionaries (uncompressed in the file): share equal ones as indirect objects
    {
        std::unordered_map<std::string, QPDFObjectHandle> shared;
        for (auto& o : all) {
            try {
                if (!o.isStream()) continue;
                auto d = o.getDict();
                if (!d.getKey("/Subtype").isName() || d.getKey("/Subtype").getName() != "/Form") continue;
                for (const char* k : {"/Resources", "/Group"}) {
                    auto v = d.getKey(k);
                    if (!v.isDictionary() || v.isIndirect()) continue;
                    const std::string key = std::string(k) + v.unparse();
                    auto it = shared.find(key);
                    if (it == shared.end()) it = shared.emplace(key, pdf.makeIndirectObject(v.shallowCopy())).first;
                    d.replaceKey(k, it->second);
                    ++merged;
                }
            } catch (...) {}
        }
    }
    pass("/FontDescriptor", false, false);
    pass("/DescendantFonts", true, false);
    pass("", false, true);
    return merged;
}

#ifdef PDFZ_HARFBUZZ
// Keep only the glyphs in use.  Glyph ids are retained (the subsetter empties the unused outlines instead of renumbering), so
// content streams, CIDToGIDMap, widths and encodings stay valid without any change.
struct FontFile {
    QPDFObjectHandle stream;
    std::set<unsigned> gids, unis;
    bool bad = false;
    std::vector<QPDFObjectHandle> descriptors;
    std::set<unsigned> simpleCodes;
    std::map<unsigned, unsigned> expect;   // code -> glyph id in the original font
};

int subsetFonts(QPDF& pdf, const Scan& S) {
    std::map<OG, FontFile> files;
    for (auto& kv : S.codes) {
        if (S.badFont.count(kv.first)) continue;
        try {
            QPDFObjectHandle f = pdf.getObject(kv.first.first, kv.first.second);
            if (!f.isDictionary()) continue;
            const std::string st = f.getKey("/Subtype").isName() ? f.getKey("/Subtype").getName() : "";
            QPDFObjectHandle desc, cidmap;
            bool cid = false;
            if (st == "/Type0") {
                auto df = f.getKey("/DescendantFonts");
                if (!df.isArray() || df.getArrayNItems() != 1) continue;
                auto d0 = df.getArrayItem(0);
                if (!d0.isDictionary() || !d0.getKey("/Subtype").isName() || d0.getKey("/Subtype").getName() != "/CIDFontType2") continue;
                desc = d0.getKey("/FontDescriptor");
                cidmap = d0.getKey("/CIDToGIDMap");
                cid = true;
            } else if (st == "/TrueType") {
                desc = f.getKey("/FontDescriptor");
                auto e = f.getKey("/Encoding");
                if (!e.isNull() && !e.isName()) continue;   // /Differences etc.: leave alone
            } else continue;
            if (!desc.isDictionary() || !desc.getKey("/FontFile2").isStream()) continue;
            QPDFObjectHandle ff = desc.getKey("/FontFile2");
            if (ff.getObjectID() == 0) continue;
            FontFile& F = files[ogOf(ff)];
            F.stream = ff; F.descriptors.push_back(desc);
            if (cid) {
                std::string map;
                const bool identity = cidmap.isNull() || (cidmap.isName() && cidmap.getName() == "/Identity");
                if (!identity) {
                    if (!cidmap.isStream()) { F.bad = true; continue; }
                    auto b = cidmap.getStreamData(qpdf_dl_all);
                    map.assign((const char*)b->getBuffer(), b->getSize());
                }
                for (unsigned c : kv.second) {
                    unsigned gid = c;
                    if (!identity) { if (2 * (size_t)c + 1 >= map.size()) continue; gid = ((unsigned char)map[2 * c] << 8) | (unsigned char)map[2 * c + 1]; }
                    F.gids.insert(gid);
                }
            } else {
                for (unsigned c : kv.second) { if (c >= 128) { F.bad = true; break; } F.simpleCodes.insert(c); F.unis.insert(c); F.unis.insert(0xF000 + c); }
            }
        } catch (...) { continue; }
    }
    int done = 0;
    for (auto& kv : files) {
        FontFile& F = kv.second;
        if (F.bad) continue;
        try {
            auto buf = F.stream.getStreamData(qpdf_dl_all);
            if (buf->getSize() < 20000) continue;
            hb_blob_t* blob = hb_blob_create((const char*)buf->getBuffer(), (unsigned)buf->getSize(), HB_MEMORY_MODE_READONLY, nullptr, nullptr);
            hb_face_t* face = hb_face_create(blob, 0);
            hb_blob_destroy(blob);
            bool ok = hb_face_get_glyph_count(face) > 0;
            if (ok && !F.simpleCodes.empty()) {   // every code must map to a glyph through the font's own cmap, or the viewer would show something else
                hb_font_t* font = hb_font_create(face);
                hb_ot_font_set_funcs(font);
                for (unsigned c : F.simpleCodes) {
                    hb_codepoint_t g = 0;
                    if (hb_font_get_nominal_glyph(font, c, &g) || hb_font_get_nominal_glyph(font, 0xF000 + c, &g)) { F.gids.insert(g); F.expect[c] = g; }
                    else { ok = false; break; }
                }
                hb_font_destroy(font);
            }
            std::string packed;
            if (ok) {
                hb_subset_input_t* in = hb_subset_input_create_or_fail();
                if (in) {
                    hb_set_add(hb_subset_input_glyph_set(in), 0);
                    for (unsigned g : F.gids) hb_set_add(hb_subset_input_glyph_set(in), g);
                    for (unsigned u : F.unis) hb_set_add(hb_subset_input_unicode_set(in), u);
                    hb_subset_input_set_flags(in, HB_SUBSET_FLAGS_RETAIN_GIDS | HB_SUBSET_FLAGS_NOTDEF_OUTLINE | HB_SUBSET_FLAGS_PASSTHROUGH_UNRECOGNIZED | HB_SUBSET_FLAGS_GLYPH_NAMES);
                    hb_face_t* r = hb_subset_or_fail(face, in);
                    if (r && !F.simpleCodes.empty()) {   // the subset must still map every code to the same glyph (some cmap flavours are dropped by the subsetter)
                        hb_font_t* f2 = hb_font_create(r);
                        hb_ot_font_set_funcs(f2);
                        for (unsigned c : F.simpleCodes) {
                            hb_codepoint_t g = 0;
                            if (!(hb_font_get_nominal_glyph(f2, c, &g) || hb_font_get_nominal_glyph(f2, 0xF000 + c, &g)) || g != F.expect[c]) { hb_face_destroy(r); r = nullptr; break; }
                        }
                        hb_font_destroy(f2);
                    }
                    if (r) {
                        hb_blob_t* rb = hb_face_reference_blob(r);
                        unsigned len = 0; const char* p = hb_blob_get_data(rb, &len);
                        if (len > 0) packed.assign(p, len);
                        hb_blob_destroy(rb); hb_face_destroy(r);
                    }
                    hb_subset_input_destroy(in);
                }
            }
            hb_face_destroy(face);
            if (packed.empty() || packed.size() * 10 > buf->getSize() * 9) continue;
            F.stream.replaceStreamData(packed, QPDFObjectHandle::newNull(), QPDFObjectHandle::newNull());
            F.stream.getDict().replaceKey("/Length1", QPDFObjectHandle::newInteger((long long)packed.size()));
            for (auto& d : F.descriptors) { d.removeKey("/CIDSet"); d.removeKey("/CharSet"); }
            ++done;
        } catch (...) { continue; }
    }
    return done;
}
#endif

}  // namespace

ImageParams imageParams(Level l) {
    switch (l) {
        case Level::High: return {0, 0};
        case Level::Medium: return {300, 85};
        case Level::Low: return {200, 70};
    }
    return {0, 0};
}

Result compress(const fs::path& in, const fs::path& out, const Options& opt) {
    Result R;
    try {
        std::error_code ec;
        if (in == out || (fs::exists(out, ec) && fs::equivalent(in, out, ec))) { R.error = "输出不能覆盖原文件"; return R; }
        R.inBytes = (long long)fs::file_size(in, ec);
        QPDF pdf;
        pdf.processFile(toU8(in).c_str());
        QPDFPageDocumentHelper doc(pdf);
        auto pages = doc.getAllPages();
        R.pages = (int)pages.size();
        if (pages.empty()) { R.error = "PDF 没有页面"; return R; }
        const int roundDec = opt.roundDecimals >= 0 ? opt.roundDecimals : (opt.level == Level::Low ? 1 : 3);   // 0.001 pt is far below anything a printer or a screen can show

        const Scan scan = scanDocument(pdf, pages);   // on the original content: image display sizes, glyphs in use

        // ---- stage 1: per page cull
        std::vector<std::string> texts(pages.size());
        std::vector<char> handled(pages.size(), 0);
        std::vector<std::map<std::string, PageUse>> uses(pages.size());
        CullStats st;
        for (size_t pi = 0; pi < pages.size(); ++pi) {
            auto po = pages[pi].getObjectHandle();
            Pl_Buffer pl("page");
            try { po.pipePageContents(&pl); } catch (...) { ++R.pagesNotCulled; continue; }
            pl.finish();
            auto buf = std::unique_ptr<Buffer>(pl.getBuffer());
            std::string_view data((const char*)buf->getBuffer(), buf->getSize());
            std::array<double, 4> box{-1e9, -1e9, 1e9, 1e9}, mb, cb;
            if (readBox(pages[pi].getAttribute("/MediaBox", false), mb)) box = mb;
            if (readBox(pages[pi].getAttribute("/CropBox", false), cb))
                box = {std::max(box[0], cb[0]), std::max(box[1], cb[1]), std::min(box[2], cb[2]), std::min(box[3], cb[3])};
            box[0] -= 1; box[1] -= 1; box[2] += 1; box[3] += 1;
            Parsed P; parse(data, P);
            CullStats ps;
            std::string res;
            if (!P.ok || !cullPage(P, box, roundDec, res, ps, uses[pi])) { ++R.pagesNotCulled; uses[pi].clear(); continue; }
            st.total += ps.total; st.culled += ps.culled;
            texts[pi] = std::move(res); handled[pi] = 1;
        }
        R.totalOps = st.total; R.culledOps = st.culled;

        // ---- stage 2: merge identical shapes
        struct Shape { int count = 0; bool ok = true; };
        std::unordered_map<std::string, Shape> shapes;
        std::vector<Parsed> parsed(pages.size());
        if (opt.dedupe) {
            for (size_t pi = 0; pi < pages.size(); ++pi) {
                if (!handled[pi]) continue;
                parse(texts[pi], parsed[pi]);
                if (!parsed[pi].ok) { handled[pi] = 0; continue; }
                for (auto& b : scanBlocks(parsed[pi])) if (b.ok) ++shapes[std::string(b.body)].count;
            }
        }
        std::vector<std::pair<QPDFObjectHandle, std::string>> toDeflate;   // streams we wrote ourselves: re-deflated at the end
        std::unordered_map<std::string, QPDFObjectHandle> forms;
        for (size_t pi = 0; pi < pages.size(); ++pi) {
            if (!handled[pi]) continue;
            std::string result;
            if (opt.dedupe) {
                const Parsed& P = parsed[pi];
                auto blocks = scanBlocks(P);
                std::sort(blocks.begin(), blocks.end(), [](const Block& a, const Block& b) { return a.qi < b.qi; });
                std::map<std::string, std::string> usedHere;   // resource name -> key (to build the page's XObject entries)
                std::vector<std::pair<std::string, QPDFObjectHandle>> add;
                size_t pos = 0, nextQi = 0;
                for (size_t bi = 0; bi < blocks.size();) {
                    const Block& b = blocks[bi];
                    if (b.qi < nextQi) { ++bi; continue; }
                    auto it = b.ok ? shapes.find(std::string(b.body)) : shapes.end();
                    if (it == shapes.end() || it->second.count < 2) { ++bi; continue; }
                    std::string key(b.body);
                    auto fit = forms.find(key);
                    if (fit == forms.end()) {
                        QPDFObjectHandle f = QPDFObjectHandle::newStream(&pdf, key + "\n");
                        toDeflate.emplace_back(f, key + "\n");
                        auto d = f.getDict();
                        d.replaceKey("/Type", QPDFObjectHandle::newName("/XObject"));
                        d.replaceKey("/Subtype", QPDFObjectHandle::newName("/Form"));
                        d.replaceKey("/BBox", QPDFObjectHandle::parse("[-1000000 -1000000 1000000 1000000]"));
                        d.replaceKey("/Resources", QPDFObjectHandle::newDictionary());
                        fit = forms.emplace(key, f).first;
                        ++R.sharedShapes;
                    }
                    std::string name = "/PzS" + std::to_string(std::distance(forms.begin(), forms.begin()) + (int)forms.size());
                    // stable per-key name: derive from the object id
                    name = "/PzS" + std::to_string(fit->second.getObjectID());
                    usedHere[name] = key; add.emplace_back(name, fit->second);
                    const Ins& cm = P.ins[b.qi + 1];
                    result.append(P.d.substr(pos, P.ins[b.qi].b - pos));
                    result.append(P.d.substr(P.ins[b.qi].b, cm.e - P.ins[b.qi].b));
                    result += "\n" + name + " Do\nQ";
                    pos = P.ins[b.Qi].e;
                    nextQi = b.Qi + 1;
                    ++R.shapeUses;
                    ++bi;
                }
                result.append(P.d.substr(pos));
                if (!add.empty()) {
                    auto page = pages[pi];
                    auto res = page.getAttribute("/Resources", true);
                    if (!res.isDictionary()) { res = QPDFObjectHandle::newDictionary(); page.getObjectHandle().replaceKey("/Resources", res); }
                    auto xo = res.getKey("/XObject");
                    xo = xo.isDictionary() ? xo.shallowCopy() : QPDFObjectHandle::newDictionary();
                    for (auto& a : add) xo.replaceKey(a.first, a.second);
                    res.replaceKey("/XObject", xo);
                }
            } else result = texts[pi];
            if (opt.relativeOffsets) result = relativize(result, R.relBlocks);
            {
                QPDFObjectHandle cs = QPDFObjectHandle::newStream(&pdf, result);
                pages[pi].getObjectHandle().replaceKey("/Contents", cs);
                toDeflate.emplace_back(cs, std::move(result));
            }
        }

        // ---- stage 3: strip data no reader needs
        for (auto& p : pages) {
            auto po = p.getObjectHandle();
            po.removeKey("/PieceInfo"); po.removeKey("/Thumb");
        }
        auto root = pdf.getRoot();
        root.removeKey("/PieceInfo"); root.removeKey("/Metadata");
#ifdef PDFZ_HARFBUZZ
        if (opt.subsetFonts && !scan.noFont) R.fontsSubset = subsetFonts(pdf, scan);
#endif
        for (auto& o : pdf.getAllObjects()) {   // XMP packets on pages / forms / fonts (tens of KB per page in merged files)
            try {
                QPDFObjectHandle d = o.isStream() ? o.getDict() : o;
                if (!d.isDictionary()) continue;
                auto m = d.getKey("/Metadata");
                if (m.isStream() && m.getDict().getKey("/Subtype").isName() && m.getDict().getKey("/Subtype").getName() == "/XML") d.removeKey("/Metadata");
            } catch (...) {}
        }
        if (opt.dropOutputIntent) root.removeKey("/OutputIntents");
        if (opt.dedupeStreams) R.streamsMerged = mergeFontObjects(pdf);

        // ---- stage 4: big raster images
        {
            const ImageParams ip = imageParams(opt.level);
            for (auto& im : pdf.getAllObjects()) {
                try {
                    if (!im.isStream()) continue;
                    auto d = im.getDict();
                    if (!d.getKey("/Subtype").isName() || d.getKey("/Subtype").getName() != "/Image") continue;
                    d.removeKey("/Metadata");   // per-image XMP packets (Photoshop/Acrobat), several KB each
                    if (d.hasKey("/Mask") || (d.hasKey("/Decode") && !(imageFilterIs(d, "/DCTDecode") && d.getKey("/ColorSpace").isName() && d.getKey("/ColorSpace").getName() == "/DeviceCMYK")) || (d.getKey("/ImageMask").isBool() && d.getKey("/ImageMask").getBoolValue())) continue;
                    if (!d.getKey("/BitsPerComponent").isInteger() || d.getKey("/BitsPerComponent").getIntValue() != 8) continue;
                    if (!d.getKey("/ColorSpace").isName()) continue;
                    const std::string cs = d.getKey("/ColorSpace").getName();
                    const int comps = cs == "/DeviceGray" ? 1 : cs == "/DeviceRGB" ? 3 : cs == "/DeviceCMYK" ? 4 : 0;
                    if (!comps) continue;
                    const bool isJpeg = imageFilterIs(d, "/DCTDecode");
                    if (!isJpeg && !imageFilterIs(d, "/FlateDecode") && !d.getKey("/Filter").isNull()) continue;
                    if (isJpeg && comps == 4) {   // CMYK JPEG (cover photos): keep CMYK, shrink to the displayed size
                        if (opt.level == Level::High || !opt.cmykJpeg) continue;
                        auto raw4 = im.getRawStreamData();
                        if (!raw4 || raw4->getSize() < 60000) continue;
                        int mw4 = 0, mh4 = 0;
                        auto u4 = scan.img.find(ogOf(im));
                        if (!scan.noResize && u4 != scan.img.end() && u4->second.first > 0 && u4->second.second > 0) {
                            mw4 = std::max(1, (int)std::ceil(u4->second.first / 72.0 * ip.dpi));
                            mh4 = std::max(1, (int)std::ceil(u4->second.second / 72.0 * ip.dpi));
                        }
                        Jpeg j4;
                        if (!recodeCmykJpeg(raw4->getBuffer(), raw4->getSize(), mw4, mh4, ip.quality, j4) || j4.bytes.empty()) continue;
                        if (j4.bytes.size() * 10 > raw4->getSize() * 9) continue;
                        im.replaceStreamData(std::string(j4.bytes.begin(), j4.bytes.end()), QPDFObjectHandle::newName("/DCTDecode"), QPDFObjectHandle::newNull());
                        auto n4 = im.getDict();
                        n4.replaceKey("/Width", QPDFObjectHandle::newInteger(j4.w));
                        n4.replaceKey("/Height", QPDFObjectHandle::newInteger(j4.h));
                        n4.removeKey("/DecodeParms");   // /Decode and /ColorSpace stay as they were
                        ++R.imagesRecoded;
                        continue;
                    }
                    const int w = (int)d.getKey("/Width").getIntValue(), h = (int)d.getKey("/Height").getIntValue();
                    auto raw = im.getRawStreamData();
                    if (!raw || raw->getSize() < 60000 || w <= 0 || h <= 0) continue;
                    const bool canRecode = opt.level != Level::High && opt.recoder;
                    RawImage ri; ri.w = w; ri.h = h; ri.comps = comps; ri.jpeg = isJpeg;
                    if (isJpeg) {
                        if (!canRecode) continue;
                        ri.data.assign(raw->getBuffer(), raw->getBuffer() + raw->getSize());
                    } else {
                        auto dec = im.getStreamData(qpdf_dl_all);
                        if (!dec || dec->getSize() != (size_t)w * h * comps) continue;
                        if (!canRecode) {   // lossless: same pixels, deflated again at the maximum level by the writer
                            const std::string pix((const char*)dec->getBuffer(), dec->getSize());
                            im.replaceStreamData(pix, QPDFObjectHandle::newNull(), QPDFObjectHandle::newNull());
                            im.getDict().removeKey("/DecodeParms");
                            continue;
                        }
                        ri.data.assign(dec->getBuffer(), dec->getBuffer() + dec->getSize());
                    }
                    int mw = 0, mh = 0;
                    auto ut = scan.img.find(ogOf(im));
                    if (!scan.noResize && ut != scan.img.end() && ut->second.first > 0 && ut->second.second > 0) {
                        mw = std::max(1, (int)std::ceil(ut->second.first / 72.0 * ip.dpi));
                        mh = std::max(1, (int)std::ceil(ut->second.second / 72.0 * ip.dpi));
                    }
                    Jpeg jp;
                    if (!opt.recoder(ri, mw, mh, ip.quality, jp) || jp.bytes.empty()) continue;
                    if (jp.bytes.size() * 10 > raw->getSize() * 9) continue;   // not worth it
                    im.replaceStreamData(std::string(jp.bytes.begin(), jp.bytes.end()), QPDFObjectHandle::newName("/DCTDecode"), QPDFObjectHandle::newNull());
                    auto nd = im.getDict();
                    nd.replaceKey("/Width", QPDFObjectHandle::newInteger(jp.w));
                    nd.replaceKey("/Height", QPDFObjectHandle::newInteger(jp.h));
                    nd.replaceKey("/ColorSpace", QPDFObjectHandle::newName(jp.comps == 1 ? "/DeviceGray" : "/DeviceRGB"));
                    nd.replaceKey("/BitsPerComponent", QPDFObjectHandle::newInteger(8));
                    nd.removeKey("/DecodeParms");
                    ++R.imagesRecoded;
                } catch (std::exception&) { continue; }
            }
        }

        // ---- best-effort deflate of the streams written above
#ifdef PDFZ_ZOPFLI
        if (opt.bestDeflate) {
            std::vector<std::string> packed(toDeflate.size());
            std::atomic<size_t> next{0};
            auto worker = [&] {
                for (size_t i; (i = next++) < toDeflate.size();) if (toDeflate[i].second.size() > 256) packed[i] = zopfliZlib(toDeflate[i].second);
            };
            std::vector<std::thread> th;
            const unsigned nt = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
            for (unsigned t = 1; t < nt; ++t) th.emplace_back(worker);
            worker();
            for (auto& t : th) t.join();
            for (size_t i = 0; i < toDeflate.size(); ++i)
                if (!packed[i].empty()) toDeflate[i].first.replaceStreamData(packed[i], QPDFObjectHandle::newName("/FlateDecode"), QPDFObjectHandle::newNull());
        }
#endif
        toDeflate.clear();

        // ---- write
        Pl_Flate::setCompressionLevel(9);
        {
            QPDFWriter w(pdf, toU8(out).c_str());
            w.setCompressStreams(true);
            w.setRecompressFlate(false);   // keep our Zopfli streams as they are
            w.setObjectStreamMode(qpdf_o_generate);
            w.write();
        }
        R.outBytes = (long long)fs::file_size(out, ec);
        // sanity: the output must open and have the same page count and page sizes
        QPDF chk; chk.processFile(toU8(out).c_str());
        QPDFPageDocumentHelper cd(chk);
        auto cp = cd.getAllPages();
        if (cp.size() != pages.size()) { R.error = "校验失败：页数不一致"; fs::remove(out, ec); return R; }
        for (size_t i = 0; i < cp.size(); ++i) {
            std::array<double, 4> a{}, b{};
            if (readBox(pages[i].getAttribute("/MediaBox", false), a) && readBox(cp[i].getAttribute("/MediaBox", false), b))
                for (int k = 0; k < 4; ++k) if (std::fabs(a[k] - b[k]) > 1e-6) { R.error = "校验失败：页面尺寸不一致"; fs::remove(out, ec); return R; }
        }
        R.ok = true;
    } catch (std::exception& e) {
        R.error = e.what();
        std::error_code ec; fs::remove(out, ec);
    }
    return R;
}

}  // namespace pdfz
