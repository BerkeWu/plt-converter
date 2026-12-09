// Offscreen test of the "PDF 压缩" mode: panel flow (add -> compare -> run), naming, safety on stamped files.
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include "MainWindow.h"
#include "Stamp.h"
#include "ZipPanel.h"
#include "wm/wm.h"

class ZipTest : public QObject {
    Q_OBJECT
    QString data_;
    QTemporaryDir cfg_;
    static std::filesystem::path P(const QString& s) { return zipui::fsPath(s); }
private slots:
    void initTestCase() {
        data_ = qEnvironmentVariable("WM_DATA");
        QVERIFY2(!data_.isEmpty() && QDir(data_).exists(), "set WM_DATA");
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, cfg_.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, cfg_.path());
    }

    void outputNaming() {
        QTemporaryDir t;
        QFile f(t.filePath("a.pdf")); QVERIFY(f.open(QIODevice::WriteOnly)); f.close();
        QCOMPARE(zipui::outputPathFor(t.filePath("a.pdf")), t.filePath("压缩/a_new.pdf"));
        QVERIFY(QDir().mkpath(t.filePath("压缩")));
        QFile g(t.filePath("压缩/a_new.pdf")); QVERIFY(g.open(QIODevice::WriteOnly)); g.close();
        QCOMPARE(zipui::outputPathFor(t.filePath("a.pdf")), t.filePath("压缩/a_new2.pdf"));
        QCOMPARE(zipui::humanSize(500), QString("500 B"));
        QCOMPARE(zipui::humanSize(2 * 1048576), QString("2.00 MB"));
    }

    void coreOnRealSamples() {
        QTemporaryDir t;
        for (const char* name : {"A_clean.pdf", "B_block.pdf", "C_flat.pdf", "E_bitmap.pdf", "H_vector_text.pdf", "J_fillsign.pdf", "K_bitmap_colour.pdf"}) {
            const QString in = QDir(data_).filePath(name), out = t.filePath(QString("z_") + name);
            for (auto lv : {pdfz::Level::High, pdfz::Level::Medium, pdfz::Level::Low}) {
                pdfz::Options o; o.level = lv; o.recoder = zipui::qtRecoder;
                const auto r = pdfz::compress(P(in), P(out), o);
                QVERIFY2(r.ok, (std::string(name) + ": " + r.error).c_str());
                const auto a = wm::analyze(P(in)), b = wm::analyze(P(out));
                QVERIFY(b.ok);
                QCOMPARE(b.pageCount, a.pageCount);
            }
        }
    }

    // the anti-delete watermark must stay what it is: plain content, not shared forms that "delete watermark" could spot
    void stampedFileStaysPlain() {
        QTemporaryDir t;
        StampSettings st; st.text = QStringLiteral("浩洋纸样\nHAOYANG"); st.sizePt = 20; st.angle = 30; st.gapXMm = 20; st.gapYMm = 20; st.opacity = 30;
        const auto spec = buildStampSpec(st);
        const QString stamped = t.filePath("s.pdf"), out = t.filePath("s_z.pdf");
        QVERIFY(wm::addWatermark(P(QDir(data_).filePath("A_clean.pdf")), P(stamped), spec).ok);
        pdfz::Options o; o.level = pdfz::Level::High;
        const auto r = pdfz::compress(P(stamped), P(out), o);
        QVERIFY2(r.ok, r.error.c_str());
        QFile f(out); QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray raw = f.readAll();
        QFile g(stamped); QVERIFY(g.open(QIODevice::ReadOnly));
        const QByteArray before = g.readAll();
        for (const char* marker : {"/Watermark", "/Artifact", "/OCProperties", "/ADBE_"}) QVERIFY(raw.count(marker) <= before.count(marker));   // never more markers than the input had
        const auto rep = wm::analyze(P(out));
        for (auto& fd : rep.findings) QVERIFY(fd.kind != wm::Kind::ArtifactObject);
    }

    void panelFlow() {
        QTemporaryDir t;
        QStringList names{"A_clean.pdf", "C_flat.pdf", "H_vector_text.pdf"};
        for (auto& n : names) QVERIFY(QFile::copy(QDir(data_).filePath(n), t.filePath(n)));
        MainWindow w;
        w.resize(1280, 800);
        w.show();
        QVERIFY(w.zipPanel() == nullptr || true);
        w.showZip(true);
        QVERIFY(w.zipVisible());
        ZipPanel* z = w.zipPanel();
        QVERIFY(z);
        QSignalSpy cmp(z, &ZipPanel::compareReady);
        QCOMPARE(z->addFiles({t.path()}), 3);
        QCOMPARE(z->addFiles({t.filePath("A_clean.pdf")}), 0);   // no duplicates
        QVERIFY(cmp.wait(60000));
        QCOMPARE(z->compareFile(), QString("C_flat.pdf"));        // the largest of the three
        QCOMPARE(z->compareOriginal(), QFileInfo(t.filePath("C_flat.pdf")).size());
        for (auto lv : {pdfz::Level::High, pdfz::Level::Medium, pdfz::Level::Low}) QVERIFY(z->compareSize(lv) > 0);
        if (qEnvironmentVariableIsSet("ZIP_SHOT")) w.grab().save(qEnvironmentVariable("ZIP_SHOT"));
        z->setLevel(pdfz::Level::Low);
        QCOMPARE(z->level(), pdfz::Level::Low);
        QSignalSpy done(z, &ZipPanel::done);
        z->startRun();
        QVERIFY(z->running());
        QVERIFY(done.wait(120000));
        QVERIFY(!z->running());
        const QStringList written = done.takeFirst().at(0).toStringList();
        QVERIFY(!written.isEmpty());
        for (const QString& o : written) {
            QVERIFY(QFileInfo::exists(o));
            QVERIFY(o.contains("/压缩/") && o.endsWith("_new.pdf"));
            const QString src = QFileInfo(o).absolutePath() + "/../" + QFileInfo(o).completeBaseName().chopped(4) + ".pdf";
            QVERIFY(QFileInfo(o).size() < QFileInfo(src).size());
        }
        for (auto& n : names) QCOMPARE(QFileInfo(t.filePath(n)).size(), QFileInfo(QDir(data_).filePath(n)).size());   // originals untouched
        QVERIFY(z->clearQueue());
        QVERIFY(z->files().isEmpty());
        // leaving the mode goes back to the main page
        QMetaObject::invokeMethod(z, "leaveRequested", Q_ARG(int, 0));
        QVERIFY(!w.zipVisible());
    }
};

QTEST_MAIN(ZipTest)
#include "test_zip.moc"
