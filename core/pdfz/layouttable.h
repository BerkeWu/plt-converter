// Page row/column table hidden in an exported pattern PDF (see docs/layout-table.md).
// Written by the PLT->PDF exporter when "打乱页序" is on, so a later PDF->PLT step can put shuffled pages back in order.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace layouttable {

constexpr uint16_t kOverview = 0xFFFF;   // row = col = kOverview marks the overview (拼接示意图) page

struct Entry { uint16_t row = 0, col = 0; };   // 1-based grid position of the page at this PDF position

// Obfuscated, printable (base64) text.  nonce = 8 random bytes chosen by the caller.
std::string encode(const std::vector<Entry>& pdfOrder, uint64_t nonce);
// Returns false on bad base64 / magic / checksum.
bool decode(const std::string& text, std::vector<Entry>& pdfOrder);

// QPDF side (no Qt).  Stores `text` under /Info /HYLayout and (if setNoScaling) /ViewerPreferences /PrintScaling /None,
// rewriting the file in place via a temp file.  Returns false (file untouched) on any failure.
bool embed(const std::string& pdfPath, const std::string& text, bool setNoScaling);
bool read(const std::string& pdfPath, std::string& text);

}  // namespace layouttable
