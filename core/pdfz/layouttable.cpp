#include <algorithm>
#include "pdfz/layouttable.h"

#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFWriter.hh>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace layouttable {
namespace {

uint32_t crc32(const uint8_t* d, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= d[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}
void keystream(uint64_t nonce, uint8_t* d, size_t n) {
    uint64_t s = nonce ^ 0x9E3779B97F4A7C15ull;
    if (!s) s = 1;
    for (size_t i = 0; i < n; ++i) {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;      // xorshift64
        d[i] ^= static_cast<uint8_t>((s >> 24) & 0xFF);
    }
}
const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::string b64(const std::vector<uint8_t>& v) {
    std::string o;
    for (size_t i = 0; i < v.size(); i += 3) {
        uint32_t x = v[i] << 16 | (i + 1 < v.size() ? v[i + 1] << 8 : 0) | (i + 2 < v.size() ? v[i + 2] : 0);
        o += kB64[x >> 18 & 63]; o += kB64[x >> 12 & 63];
        o += i + 1 < v.size() ? kB64[x >> 6 & 63] : '='; o += i + 2 < v.size() ? kB64[x & 63] : '=';
    }
    return o;
}
bool unb64(const std::string& s, std::vector<uint8_t>& v) {
    v.clear();
    uint32_t acc = 0; int bits = 0;
    for (char c : s) {
        if (c == '=') break;
        const char* p = std::strchr(kB64, c);
        if (!p || !c) return false;
        acc = acc << 6 | static_cast<uint32_t>(p - kB64); bits += 6;
        if (bits >= 8) { bits -= 8; v.push_back(static_cast<uint8_t>(acc >> bits & 0xFF)); }
    }
    return true;
}
}  // namespace

std::string encode(const std::vector<Entry>& e, uint64_t nonce, double insetMm) {
    const bool v2 = insetMm >= 0;
    std::vector<uint8_t> p = {'H', 'Y', 'L', static_cast<uint8_t>(v2 ? '2' : '1'), static_cast<uint8_t>(e.size() & 0xFF), static_cast<uint8_t>(e.size() >> 8 & 0xFF)};
    for (const auto& x : e) { p.push_back(x.row & 0xFF); p.push_back(x.row >> 8); p.push_back(x.col & 0xFF); p.push_back(x.col >> 8); }
    if (v2) {   // HYL2: sheet edge -> registration frame, in 0.1 mm (neighbouring sheets overlap by twice this)
        const uint16_t v = static_cast<uint16_t>(std::min(65535.0, std::max(0.0, insetMm * 10 + 0.5)));
        p.push_back(v & 0xFF); p.push_back(v >> 8);
    }
    const uint32_t c = crc32(p.data(), p.size());
    for (int i = 0; i < 4; ++i) p.push_back(static_cast<uint8_t>(c >> (8 * i) & 0xFF));
    keystream(nonce, p.data(), p.size());
    std::vector<uint8_t> out;
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(nonce >> (8 * i) & 0xFF));
    out.insert(out.end(), p.begin(), p.end());
    return b64(out);
}

bool decode(const std::string& text, std::vector<Entry>& e, double* insetMm) {
    if (insetMm) *insetMm = -1;
    std::vector<uint8_t> v;
    if (!unb64(text, v) || v.size() < 8 + 6 + 4) return false;
    uint64_t nonce = 0;
    for (int i = 0; i < 8; ++i) nonce |= static_cast<uint64_t>(v[i]) << (8 * i);
    std::vector<uint8_t> p(v.begin() + 8, v.end());
    keystream(nonce, p.data(), p.size());
    if (p[0] != 'H' || p[1] != 'Y' || p[2] != 'L' || (p[3] != '1' && p[3] != '2')) return false;
    const bool v2 = p[3] == '2';
    const size_t n = p[4] | p[5] << 8;
    if (p.size() != 6 + n * 4 + (v2 ? 2 : 0) + 4) return false;
    uint32_t want = 0;
    for (int i = 0; i < 4; ++i) want |= static_cast<uint32_t>(p[p.size() - 4 + i]) << (8 * i);
    if (crc32(p.data(), p.size() - 4) != want) return false;
    e.assign(n, Entry{});
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* q = &p[6 + i * 4];
        e[i].row = static_cast<uint16_t>(q[0] | q[1] << 8);
        e[i].col = static_cast<uint16_t>(q[2] | q[3] << 8);
    }
    if (v2 && insetMm) { const uint8_t* q = &p[6 + n * 4]; *insetMm = (q[0] | q[1] << 8) / 10.0; }
    return true;
}

bool embed(const std::string& path, const std::string& text, bool setNoScaling) {
    namespace fs = std::filesystem;
    const std::string tmp = path + ".hyl";
    try {
        {
            QPDF pdf;
            pdf.processFile(path.c_str());
            QPDFObjectHandle trailer = pdf.getTrailer();
            QPDFObjectHandle info = trailer.getKey("/Info");
            if (!info.isDictionary()) {
                info = pdf.makeIndirectObject(QPDFObjectHandle::newDictionary());
                trailer.replaceKey("/Info", info);
            }
            info.replaceKey("/HYLayout", QPDFObjectHandle::newString(text));
            if (setNoScaling) {
                QPDFObjectHandle root = pdf.getRoot();
                if (!root.hasKey("/ViewerPreferences")) {
                    QPDFObjectHandle vp = QPDFObjectHandle::newDictionary();
                    vp.replaceKey("/PrintScaling", QPDFObjectHandle::newName("/None"));
                    root.replaceKey("/ViewerPreferences", vp);
                }
            }
            QPDFWriter w(pdf, tmp.c_str());          // tmp outlives the writer: named string, not a temporary
            w.setStreamDataMode(qpdf_s_preserve);
            w.setObjectStreamMode(qpdf_o_generate);
            w.setCompressStreams(false);
            w.write();
        }
        std::error_code ec;
        fs::rename(tmp, path, ec);
        if (ec) { fs::remove(tmp, ec); return false; }
        return true;
    } catch (...) {
        std::error_code ec;
        fs::remove(tmp, ec);
        return false;
    }
}

bool read(const std::string& path, std::string& text) {
    try {
        QPDF pdf;
        pdf.processFile(path.c_str());
        QPDFObjectHandle info = pdf.getTrailer().getKey("/Info");
        if (!info.isDictionary() || !info.getKey("/HYLayout").isString()) return false;
        text = info.getKey("/HYLayout").getUTF8Value();
        return true;
    } catch (...) { return false; }
}

}  // namespace layouttable
