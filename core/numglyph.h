#pragma once
// Stroke ("single-line") digit glyphs for page numbers: the PDF then contains only vector lines, no number text.
// Coordinates are in cap-height units: x in [0, kGlyphW], y in [0, 1] with y UP from the baseline.
#include <cstring>

namespace numglyph {

constexpr double kGlyphW = 0.6;    // ink width of one glyph (cap units)
constexpr double kAdvance = 0.84;  // pen advance per glyph (cap units)

struct Seg { char op; double v[6]; };  // 'M' x y | 'L' x y | 'C' x1 y1 x2 y2 x y
struct Glyph { const Seg* s; int n; };

#define NG_ARR(name, ...) static const Seg name[] = {__VA_ARGS__}
NG_ARR(g0, {'M',{.3,0}}, {'C',{.08,0,0,.22,0,.5}}, {'C',{0,.78,.08,1,.3,1}}, {'C',{.52,1,.6,.78,.6,.5}}, {'C',{.6,.22,.52,0,.3,0}});
NG_ARR(g1, {'M',{.12,.8}}, {'L',{.32,1}}, {'L',{.32,0}});
NG_ARR(g2, {'M',{.02,.78}}, {'C',{.05,.95,.15,1,.3,1}}, {'C',{.48,1,.58,.9,.58,.74}}, {'C',{.58,.5,.2,.3,.02,0}}, {'L',{.6,0}});
NG_ARR(g3, {'M',{.04,.85}}, {'C',{.1,.97,.2,1,.3,1}}, {'C',{.48,1,.56,.9,.56,.76}}, {'C',{.56,.6,.44,.53,.26,.53}},
       {'C',{.46,.53,.6,.44,.6,.26}}, {'C',{.6,.08,.48,0,.3,0}}, {'C',{.15,0,.05,.06,0,.2}});
NG_ARR(g4, {'M',{.48,0}}, {'L',{.48,1}}, {'L',{0,.3}}, {'L',{.62,.3}});
NG_ARR(g5, {'M',{.56,1}}, {'L',{.1,1}}, {'L',{.04,.55}}, {'C',{.12,.62,.2,.64,.3,.64}}, {'C',{.48,.64,.6,.52,.6,.32}},
       {'C',{.6,.12,.48,0,.3,0}}, {'C',{.15,0,.05,.06,0,.2}});
NG_ARR(g6, {'M',{.54,.88}}, {'C',{.46,.97,.38,1,.3,1}}, {'C',{.1,1,0,.78,0,.45}}, {'C',{0,.15,.1,0,.3,0}}, {'C',{.5,0,.6,.14,.6,.32}},
       {'C',{.6,.5,.5,.62,.3,.62}}, {'C',{.15,.62,.05,.54,0,.42}});
NG_ARR(g7, {'M',{0,1}}, {'L',{.6,1}}, {'C',{.45,.7,.3,.35,.22,0}});
NG_ARR(g8, {'M',{.3,.54}}, {'C',{.14,.54,.04,.64,.04,.77}}, {'C',{.04,.9,.14,1,.3,1}}, {'C',{.46,1,.56,.9,.56,.77}}, {'C',{.56,.64,.46,.54,.3,.54}},
       {'C',{.1,.54,0,.42,0,.27}}, {'C',{0,.1,.12,0,.3,0}}, {'C',{.48,0,.6,.1,.6,.27}}, {'C',{.6,.42,.5,.54,.3,.54}});
// 9 = 6 rotated by 180 degrees about (0.3, 0.5)
NG_ARR(g9, {'M',{.06,.12}}, {'C',{.14,.03,.22,0,.3,0}}, {'C',{.5,0,.6,.22,.6,.55}}, {'C',{.6,.85,.5,1,.3,1}}, {'C',{.1,1,0,.86,0,.68}},
       {'C',{0,.5,.1,.38,.3,.38}}, {'C',{.45,.38,.55,.46,.6,.58}});
NG_ARR(gd, {'M',{.05,.35}}, {'L',{.55,.35}});
#undef NG_ARR

inline bool glyph(char c, Glyph& g) {
    switch (c) {
#define NG_CASE(ch, a) case ch: g = {a, static_cast<int>(sizeof(a) / sizeof(Seg))}; return true;
        NG_CASE('0', g0) NG_CASE('1', g1) NG_CASE('2', g2) NG_CASE('3', g3) NG_CASE('4', g4)
        NG_CASE('5', g5) NG_CASE('6', g6) NG_CASE('7', g7) NG_CASE('8', g8) NG_CASE('9', g9) NG_CASE('-', gd)
#undef NG_CASE
        default: return false;
    }
}
inline bool canDraw(const char* s) { Glyph g; for (; *s; ++s) if (!glyph(*s, g)) return false; return true; }
inline double textWidth(int nChars) { return nChars <= 0 ? 0 : (nChars - 1) * kAdvance + kGlyphW; }  // cap units

}  // namespace numglyph
