// "PDF 压缩" top-level mode: add pattern PDFs (drag & drop / files / folders), pick a level, compare sizes on the largest
// file, compress the whole list.  Core: core/pdfz (QPDF only); this file adds the Qt image recoder and the UI.
#pragma once
#include <QWidget>
#include <QString>
#include <QStringList>
#include <QVector>
#include <filesystem>
#include "pdfz/pdfz.h"
#include "ZipRecoder.h"

class QButtonGroup;
class QFutureWatcherBase;
class QLabel;
class QPushButton;
class QProgressBar;
class QRadioButton;
class QTreeWidget;

namespace zipui {
// "<source folder>/压缩/原名_new.pdf", never overwriting (adds 2, 3 ... when taken); the folder is created when writing
QString outputPathFor(const QString& src, const QString& suffix = QStringLiteral("_new"));
QString humanSize(qint64 bytes);
std::filesystem::path fsPath(const QString& s);
}  // namespace zipui

class ZipPanel : public QWidget {
    Q_OBJECT
public:
    explicit ZipPanel(QWidget* parent = nullptr);
    int addFiles(const QStringList& paths);   // files and/or folders; returns how many new PDFs were added
    QStringList files() const { return files_; }
    bool clearQueue();                        // false while a run is in progress
    bool running() const { return running_; }
    pdfz::Level level() const;
    void setLevel(pdfz::Level l);
    // size of the largest file at each level (valid after compareReady): [High, Medium, Low]; -1 = failed
    qint64 compareOriginal() const { return cmpOrig_; }
    qint64 compareSize(pdfz::Level l) const { return cmpSize_[(int)l]; }
    QString compareFile() const { return cmpName_; }
    void startRun();
protected:
    void dragEnterEvent(QDragEnterEvent*) override;
    void dropEvent(QDropEvent*) override;
signals:
    void done(const QStringList& written);    // after a run (even if some files failed)
    void compareReady();
    void leaveRequested(int mode);            // 0 转 PDF, 1 批量转换(已并入 0), 2 水印处理, 3 加水印, 5 PDF 转 PLT
private:
    void refreshList();
    void startCompare();
    void updateCompareLabels();
    QTreeWidget* tree_ = nullptr;
    QPushButton *addBtn_ = nullptr, *addDirBtn_ = nullptr, *removeBtn_ = nullptr, *clearBtn_ = nullptr, *runBtn_ = nullptr;
    QButtonGroup* levels_ = nullptr;
    QRadioButton* radio_[3] = {nullptr, nullptr, nullptr};
    QLabel* cmpTitle_ = nullptr;
    QLabel* cmpRow_[3] = {nullptr, nullptr, nullptr};
    QLabel* cmpNote_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QLabel* status_ = nullptr;
    QStringList files_;
    bool running_ = false, comparing_ = false, comparePending_ = false;
    qint64 cmpOrig_ = 0, cmpSize_[3] = {-1, -1, -1};
    QString cmpName_, cmpKey_;
};
