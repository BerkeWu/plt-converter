// Qt PDF (pdfium) page renderer feeding the p2p core. Same dpi policy as the JS tool (pdfrender.js chooseDpi).
#pragma once
#include "../core/p2p/p2p.h"
#include <QString>
#include <functional>

namespace p2p {
// dpi that keeps the total pixels of all pages inside a budget (desktop: maxDpi 200, budget 160e6 px; the JS tool uses 150 / 90e6)
int chooseDpi(const std::vector<std::pair<double, double>>& pageSizesPt, int maxDpi = 200, double budgetPx = 160e6);
// renders every page; progress(i, n) is called after each page (return false to cancel). Returns false on load/cancel.
bool renderPdf(const QString& path, std::vector<PageImage>& out, QString* err = nullptr, const std::function<bool(int, int)>& progress = {});
// small RGB thumbnail (QImage-compatible raw) helper is done in the UI layer.
}
