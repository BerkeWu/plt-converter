#pragma once
#include <mutex>

// Qt's font/text-shaping backend (FreeType via fontconfig on Linux, including the offscreen QPA
// platform the headless test suite runs under) is not safe to drive concurrently from two threads
// at once. Page content - lines AND text - gets painted with QPainter/QFont in two places that can
// run on different threads at the same time: plan computation's page thumbnails (qt/PageRender.cpp,
// runs on a QtConcurrent worker thread from MainWindow::runPlan) and PDF export (qt/PdfExporterQt.cpp,
// runs on its own QtConcurrent worker thread from MainWindow::exportWithProgress, or synchronously on
// the caller's thread via MainWindow::exportBlocking). Before PDF export started rasterising pages
// (flattening each page's lines + text to an offscreen QImage first - see core/layout.h::Params::
// rasterDpi), export's own text drawing was light enough that this almost never overlapped with a
// thumbnail render in practice; rasterising makes export noticeably heavier, so the two now collide
// often enough to actually corrupt unrelated memory (confirmed: a Qt QPainter/QFont session on one
// thread racing with another on a second thread, both through the offscreen platform's freetype
// backend, leaves heap corruption whose symptoms show up much later, in code that never touches
// painting at all). Every QPainter session that draws page content takes this lock for its full
// duration (construction to destruction/end()) so only one such session is ever in flight process-wide.
inline std::mutex& pageRenderMutex() {
    static std::mutex m;
    return m;
}
