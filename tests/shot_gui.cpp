// Dev tool (not a test): renders the main window in each flow step to PNGs, headless.  usage: shot_gui in.plt outdir [more.plt...]
#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QSettings>
#include <QTimer>
#include <QWidget>
#include "../qt/MainWindow.h"

static void pump(int ms) { QEventLoop l; QTimer::singleShot(ms, &l, &QEventLoop::quit); l.exec(); }
int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QSettings("HaoyangPattern", "PltConverterShot").clear();
    if (argc < 3) return 2;
    const QString out = QString::fromUtf8(argv[2]);
    QDir().mkpath(out);
    MainWindow w; w.setSilent(true); w.resize(1360, 820); w.show(); pump(300);
    auto shot = [&](const QString& n) { pump(400); w.grab().save(out + "/" + n + ".png"); };
    shot("s0_empty");
    w.loadFile(QString::fromUtf8(argv[1])); pump(2500);
    w.goStep(0); shot("s1_import");
    w.goStep(1); pump(1500); shot("s2_layout");
    w.goStep(2); pump(1500); shot("s3_export");
    QStringList files; for (int i = 1; i < argc - 2 + 1 && i + 2 <= argc - 1; ++i) {}
    QStringList all; all << QString::fromUtf8(argv[1]); for (int i = 3; i < argc; ++i) all << QString::fromUtf8(argv[i]);
    w.setBatchMode(true); w.addBatchFiles(all); pump(2500);
    w.goBatchStep(0); shot("b1_add");
    w.goBatchStep(1); pump(800); shot("b2_params");
    w.goBatchStep(2); pump(1500); shot("b3_auto");
    w.goBatchStep(3); pump(1500); shot("b4_preview");
    w.goBatchStep(4); pump(800); shot("b5_export");
    return 0;
}
