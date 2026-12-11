#include "ZipPanel.h"
#include <QBuffer>
#include <QButtonGroup>
#include <QDir>
#include <QDirIterator>
#include <QDragEnterEvent>
#include <QFrame>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QMimeData>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QSet>
#include <QSettings>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrent>
#include <atomic>
#include <filesystem>
#include <memory>

namespace zipui {

std::filesystem::path fsPath(const QString& s) {
    const std::string u = s.toUtf8().toStdString();
#if (defined(__cplusplus) && __cplusplus >= 202002L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 202002L)
    return std::filesystem::path(std::u8string(u.begin(), u.end()));
#else
    return std::filesystem::u8path(u);
#endif
}

QString outputPathFor(const QString& src, const QString& suffix) {
    const QFileInfo fi(src);
    const QString base = fi.absolutePath() + "/压缩/" + fi.completeBaseName() + suffix;
    QString p = base + ".pdf";
    for (int n = 2; QFileInfo::exists(p); ++n) p = base + QString::number(n) + ".pdf";
    return p;
}

QString humanSize(qint64 b) {
    if (b < 0) return QStringLiteral("—");
    if (b < 1024) return QString::number(b) + " B";
    if (b < 1024 * 1024) return QString::number(b / 1024.0, 'f', 0) + " KB";
    return QString::number(b / 1048576.0, 'f', b < 10 * 1048576 ? 2 : 1) + " MB";
}

}  // namespace zipui

namespace {
bool isPdfPath(const QString& p) { return p.endsWith(".pdf", Qt::CaseInsensitive); }
const char* kLevelName[3] = {"高质量", "中等", "小文件"};
const char* kLevelDesc[3] = {"只做无损处理，打印结果与原文件完全一致；图片原样保留",
                             "推荐。线条完全无损；图片转 JPEG（最高 300dpi）",
                             "文件最小。图片最高 200dpi、质量略降；线条坐标精确到 0.03mm 以内"};

pdfz::Options optionsFor(pdfz::Level l) {
    pdfz::Options o;
    o.level = l;
    o.recoder = zipui::qtRecoder;
    return o;
}
}  // namespace

ZipPanel::ZipPanel(QWidget* parent) : QWidget(parent) {
    setAcceptDrops(true);
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    {   // top bar: same look and mode buttons as the main window, so the user can always get back
        auto* top = new QWidget;
        top->setObjectName("top");
        top->setFixedHeight(52);
        auto* tl = new QHBoxLayout(top);
        tl->setContentsMargins(20, 0, 20, 0);
        auto* logo = new QLabel(tr("好样格式转换"));
        logo->setObjectName("logo");
        tl->addWidget(logo);
        tl->addStretch(1);
        auto* mode = new QFrame;
        mode->setObjectName("mode");
        auto* ml = new QHBoxLayout(mode);
        ml->setContentsMargins(3, 3, 3, 3);
        ml->setSpacing(0);
        const QString names[6] = {tr("转 PDF"), tr("批量转换"), tr("水印处理"), tr("加水印"), tr("PDF 压缩"), tr("PDF 转 PLT")};
        for (int i = 0; i < 6; ++i) {
            auto* b = new QPushButton(names[i]);
            if (i == 4) b->setProperty("on", true);
            else connect(b, &QPushButton::clicked, this, [this, i] { emit leaveRequested(i); });
            if (i == 1) b->hide();   // 入口合并：单文件/批量由添加的文件数自动判断
            ml->addWidget(b);
        }
        tl->addWidget(mode);
        outer->addWidget(top);
    }
    auto* body = new QWidget;
    outer->addWidget(body, 1);
    auto* h = new QHBoxLayout(body);
    h->setContentsMargins(20, 16, 20, 16);
    h->setSpacing(20);
    auto* left = new QVBoxLayout;
    auto* hint = new QLabel(tr("把纸样 PDF 拖进来（可以一次拖多个文件或整个文件夹），选好压缩程度后点「开始压缩」。"
                               "线条是矢量，压缩不会降低清晰度，也不会改变尺寸和比例。"));
    hint->setWordWrap(true);
    left->addWidget(hint);
    tree_ = new QTreeWidget;
    tree_->setColumnCount(4);
    tree_->setHeaderLabels({tr("文件"), tr("压缩前"), tr("压缩后"), tr("结果")});
    tree_->setRootIsDecorated(false);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int c = 1; c < 4; ++c) tree_->header()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    left->addWidget(tree_, 1);
    auto* fb = new QHBoxLayout;
    addBtn_ = new QPushButton(tr("添加文件…"));
    addDirBtn_ = new QPushButton(tr("添加文件夹…"));
    removeBtn_ = new QPushButton(tr("删除选中"));
    clearBtn_ = new QPushButton(tr("清空队列"));
    for (auto* b : {addBtn_, addDirBtn_, removeBtn_, clearBtn_}) fb->addWidget(b);
    fb->addStretch(1);
    left->addLayout(fb);
    progress_ = new QProgressBar; progress_->setVisible(false);
    left->addWidget(progress_);
    status_ = new QLabel; status_->setWordWrap(true);
    left->addWidget(status_);
    h->addLayout(left, 1);

    auto* right = new QVBoxLayout;
    auto* rw = new QWidget; rw->setFixedWidth(330); rw->setLayout(right);
    auto* t1 = new QLabel(tr("压缩程度")); t1->setProperty("lb", true);
    right->addWidget(t1);
    levels_ = new QButtonGroup(this);
    for (int i = 0; i < 3; ++i) {
        radio_[i] = new QRadioButton(tr(kLevelName[i]));
        levels_->addButton(radio_[i], i);
        right->addWidget(radio_[i]);
        auto* d = new QLabel(tr(kLevelDesc[i]));
        d->setWordWrap(true); d->setProperty("note", true);
        d->setContentsMargins(22, 0, 0, 4);
        right->addWidget(d);
    }
    auto* t2 = new QLabel(tr("大小对比")); t2->setProperty("lb", true);
    right->addWidget(t2);
    cmpTitle_ = new QLabel(tr("添加文件后，自动用列表里最大的文件试压一次"));
    cmpTitle_->setWordWrap(true);
    right->addWidget(cmpTitle_);
    for (int i = 0; i < 3; ++i) { cmpRow_[i] = new QLabel; cmpRow_[i]->setTextFormat(Qt::RichText); right->addWidget(cmpRow_[i]); }
    cmpNote_ = new QLabel;
    cmpNote_->setWordWrap(true); cmpNote_->setProperty("note", true);
    right->addWidget(cmpNote_);
    right->addStretch(1);
    auto* outNote = new QLabel(tr("压缩后的文件保存在原文件所在文件夹里的「压缩」文件夹中，文件名加「_new」，不会覆盖原文件。如果压缩后反而更大，就不输出。"));
    outNote->setWordWrap(true); outNote->setProperty("note", true);
    right->addWidget(outNote);
    runBtn_ = new QPushButton(tr("开始压缩"));
    runBtn_->setProperty("pri", true);
    runBtn_->setEnabled(false);
    right->addWidget(runBtn_);
    h->addWidget(rw);

    QSettings q("HaoyangPattern", "PltConverter");
    (void)q;
    radio_[1]->setChecked(true);   // 每次打开新任务压缩程度恢复为「中等」

    connect(levels_, &QButtonGroup::idClicked, this, [this](int id) {
        QSettings("HaoyangPattern", "PltConverter").setValue("zip/level", id);
        updateCompareLabels();
    });
    connect(addBtn_, &QPushButton::clicked, this, [this] {
        const QStringList p = QFileDialog::getOpenFileNames(this, tr("添加 PDF"), QString(), tr("PDF 文件 (*.pdf)"));
        if (!p.isEmpty()) addFiles(p);
    });
    connect(addDirBtn_, &QPushButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, tr("添加文件夹"));
        if (!d.isEmpty()) addFiles({d});
    });
    connect(removeBtn_, &QPushButton::clicked, this, [this] {
        if (running_) return;
        QSet<QString> drop;
        for (auto* it : tree_->selectedItems()) drop.insert(it->data(0, Qt::UserRole).toString());
        files_.removeIf([&](const QString& p) { return drop.contains(p); });
        refreshList();
    });
    connect(clearBtn_, &QPushButton::clicked, this, [this] { clearQueue(); });
    connect(runBtn_, &QPushButton::clicked, this, [this] { startRun(); });
    refreshList();
    updateCompareLabels();
}

pdfz::Level ZipPanel::level() const { return (pdfz::Level)std::max(0, levels_->checkedId()); }
void ZipPanel::setLevel(pdfz::Level l) { radio_[(int)l]->setChecked(true); updateCompareLabels(); }

void ZipPanel::dragEnterEvent(QDragEnterEvent* e) { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
void ZipPanel::dropEvent(QDropEvent* e) {
    QStringList p;
    for (const QUrl& u : e->mimeData()->urls()) if (u.isLocalFile()) p << u.toLocalFile();
    if (!p.isEmpty()) addFiles(p);
}

int ZipPanel::addFiles(const QStringList& in) {
    if (running_) return 0;
    QStringList found;
    for (const QString& p : in) {
        QFileInfo fi(p);
        if (fi.isDir()) {
            QDirIterator it(p, {"*.pdf", "*.PDF"}, QDir::Files, QDirIterator::Subdirectories);
            QStringList sub;
            while (it.hasNext()) sub << it.next();
            sub.sort(Qt::CaseInsensitive);
            found << sub;
        } else if (isPdfPath(p) && fi.exists()) found << fi.absoluteFilePath();
    }
    QSet<QString> have;
    for (auto& f : files_) have.insert(QFileInfo(f).canonicalFilePath());
    int added = 0;
    for (const QString& p : found) {
        const QString canon = QFileInfo(p).canonicalFilePath();
        if (have.contains(canon)) continue;
        have.insert(canon);
        files_ << QFileInfo(p).absoluteFilePath();
        ++added;
    }
    refreshList();
    if (added) QTimer::singleShot(0, this, [this] { startCompare(); });
    return added;
}

bool ZipPanel::clearQueue() {
    if (running_) return false;
    files_.clear();
    radio_[1]->setChecked(true);   // 新任务：压缩程度恢复为「中等」
    status_->setText(QString());
    refreshList();
    cmpKey_.clear(); cmpName_.clear(); cmpOrig_ = 0;
    for (auto& s : cmpSize_) s = -1;
    updateCompareLabels();
    return true;
}

void ZipPanel::refreshList() {
    tree_->clear();
    for (auto& p : files_) {
        auto* it = new QTreeWidgetItem({QFileInfo(p).fileName(), zipui::humanSize(QFileInfo(p).size()), QString(), QString()});
        it->setData(0, Qt::UserRole, p);
        it->setToolTip(0, p);
        it->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        it->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
        tree_->addTopLevelItem(it);
    }
    const bool has = !files_.isEmpty() && !running_;
    runBtn_->setEnabled(has);
    removeBtn_->setEnabled(has); clearBtn_->setEnabled(has);
    addBtn_->setEnabled(!running_); addDirBtn_->setEnabled(!running_);
}

void ZipPanel::updateCompareLabels() {
    const int cur = levels_ ? std::max(0, levels_->checkedId()) : 1;
    if (files_.isEmpty() || cmpName_.isEmpty()) {
        cmpTitle_->setText(comparing_ ? tr("正在试压…") : tr("添加文件后，自动用列表里最大的文件试压一次"));
        for (auto* l : cmpRow_) l->clear();
        cmpNote_->clear();
        return;
    }
    cmpTitle_->setText(comparing_ ? tr("正在试压最大的文件：%1 …").arg(cmpName_) : tr("最大的文件：%1（原 %2）").arg(cmpName_, zipui::humanSize(cmpOrig_)));
    for (int i = 0; i < 3; ++i) {
        QString s;
        if (cmpSize_[i] < 0) s = comparing_ ? tr("…") : tr("无法压缩");
        else {
            const double pct = cmpOrig_ > 0 ? 100.0 * (1.0 - double(cmpSize_[i]) / cmpOrig_) : 0;
            s = tr("%1 → %2（缩小 %3%）").arg(zipui::humanSize(cmpOrig_), zipui::humanSize(cmpSize_[i]), QString::number(pct, 'f', 0));
        }
        const QString name = tr(kLevelName[i]);
        cmpRow_[i]->setText(i == cur ? QString("<b>▶ %1：%2</b>").arg(name, s) : QString("&nbsp;&nbsp;&nbsp;%1：%2").arg(name, s.toHtmlEscaped()));
        if (i == cur) cmpRow_[i]->setText(QString("<b>▶ %1：%2</b>").arg(name, s.toHtmlEscaped()));
    }
    cmpNote_->setText(tr("这是用最大的文件试压的结果，其他文件的压缩比例会不同。"));
}

void ZipPanel::startCompare() {
    if (running_ || files_.isEmpty()) return;
    if (comparing_) { comparePending_ = true; return; }
    QString best; qint64 bs = -1;
    for (auto& f : files_) { const qint64 s = QFileInfo(f).size(); if (s > bs) { bs = s; best = f; } }
    const QFileInfo bi(best);
    const QString key = best + "|" + QString::number(bi.size()) + "|" + QString::number(bi.lastModified().toMSecsSinceEpoch());
    cmpName_ = bi.fileName(); cmpOrig_ = bi.size();
    if (key == cmpKey_ && cmpSize_[0] >= 0) { updateCompareLabels(); emit compareReady(); return; }
    cmpKey_ = key;
    for (auto& s : cmpSize_) s = -1;
    comparing_ = true;
    updateCompareLabels();
    struct Out { qint64 sz[3]; };
    auto* w = new QFutureWatcher<Out>(this);
    connect(w, &QFutureWatcher<Out>::finished, this, [this, w, key] {
        const Out o = w->result();
        w->deleteLater();
        comparing_ = false;
        if (key == cmpKey_) for (int i = 0; i < 3; ++i) cmpSize_[i] = o.sz[i];
        updateCompareLabels();
        if (comparePending_) { comparePending_ = false; QTimer::singleShot(0, this, [this] { startCompare(); }); }
        else emit compareReady();
    });
    w->setFuture(QtConcurrent::run([best] {
        Out o{{-1, -1, -1}};
        QTemporaryDir dir;
        if (!dir.isValid()) return o;
        QFutureSynchronizer<void> sync;
        for (int i = 0; i < 3; ++i) {
            const QString outp = dir.path() + QString("/cmp%1.pdf").arg(i);
            const auto r = pdfz::compress(zipui::fsPath(best), zipui::fsPath(outp), optionsFor((pdfz::Level)i));
            o.sz[i] = r.ok ? r.outBytes : -1;
        }
        return o;
    }));
}

void ZipPanel::startRun() {
    if (running_ || files_.isEmpty()) return;
    running_ = true;
    refreshList();
    const pdfz::Level lv = level();
    const QStringList files = files_;
    progress_->setRange(0, files.size()); progress_->setValue(0); progress_->setVisible(true);
    status_->setText(tr("正在压缩…"));
    struct One { QString src, dst, err; qint64 in = 0, out = 0; bool wrote = false; };
    auto doneCount = std::make_shared<std::atomic_int>(0);
    // output names are decided up front so parallel workers cannot pick the same one
    QStringList targets; QSet<QString> taken;
    for (const QString& f : files) {
        QString p = zipui::outputPathFor(f);
        const QFileInfo fi(p);
        const QString base = fi.absolutePath() + "/" + fi.completeBaseName();
        for (int n = 2; taken.contains(p.toLower()); ++n) p = base + QString::number(n) + ".pdf";
        taken.insert(p.toLower()); targets << p;
    }
    QVector<QPair<QString, QString>> jobs;
    for (int i = 0; i < files.size(); ++i) jobs.append({files[i], targets[i]});
    auto* pool = new QThreadPool(this);
    pool->setMaxThreadCount(std::max(1, QThread::idealThreadCount() - 1));
    auto* w = new QFutureWatcher<One>(this);
    auto* t = new QTimer(this); t->setInterval(100);
    connect(t, &QTimer::timeout, this, [this, doneCount] { progress_->setValue(std::min<int>(*doneCount, progress_->maximum())); });
    t->start();
    connect(w, &QFutureWatcher<One>::finished, this, [this, w, t, pool, files] {
        t->stop(); t->deleteLater();
        QStringList written, failed;
        qint64 totIn = 0, totOut = 0;
        for (int i = 0; i < files.size(); ++i) {
            const One o = w->resultAt(i);
            auto* it = tree_->topLevelItem(i);
            if (!it) continue;
            if (!o.err.isEmpty()) { it->setText(3, tr("失败：") + o.err); failed << QFileInfo(o.src).fileName() + "：" + o.err; continue; }
            it->setText(1, zipui::humanSize(o.in));
            if (o.wrote) {
                it->setText(2, zipui::humanSize(o.out));
                it->setText(3, tr("缩小 %1%").arg(QString::number(100.0 * (1.0 - double(o.out) / std::max<qint64>(o.in, 1)), 'f', 0)));
                written << o.dst; totIn += o.in; totOut += o.out;
            } else it->setText(3, tr("已是最小，未输出"));
        }
        w->deleteLater(); pool->deleteLater();
        running_ = false;
        progress_->setVisible(false);
        QString msg = tr("完成：%1 / %2 个文件已压缩").arg(written.size()).arg(files.size());
        if (totIn > 0) msg += tr("，共 %1 → %2（缩小 %3%）").arg(zipui::humanSize(totIn), zipui::humanSize(totOut), QString::number(100.0 * (1.0 - double(totOut) / totIn), 'f', 0));
        if (!failed.isEmpty()) msg += tr("\n失败：\n") + failed.join('\n');
        status_->setText(msg);
        const bool has = !files_.isEmpty();
        runBtn_->setEnabled(has); removeBtn_->setEnabled(has); clearBtn_->setEnabled(has);
        addBtn_->setEnabled(true); addDirBtn_->setEnabled(true);
        emit done(written);
    });
    w->setFuture(QtConcurrent::mapped(pool, jobs, [lv, doneCount](const QPair<QString, QString>& j) {
        One o; o.src = j.first; o.dst = j.second;
        QDir().mkpath(QFileInfo(j.second).absolutePath());
        const QString tmp = j.second + ".zip-tmp";
        const auto r = pdfz::compress(zipui::fsPath(j.first), zipui::fsPath(tmp), optionsFor(lv));
        std::error_code ec;
        o.in = QFileInfo(j.first).size();
        if (!r.ok) { o.err = QString::fromUtf8(r.error.c_str()); std::filesystem::remove(zipui::fsPath(tmp), ec); }
        else if (r.outBytes >= o.in) { std::filesystem::remove(zipui::fsPath(tmp), ec); }
        else {
            std::filesystem::rename(zipui::fsPath(tmp), zipui::fsPath(j.second), ec);
            if (ec) { o.err = QStringLiteral("无法写入输出文件"); std::filesystem::remove(zipui::fsPath(tmp), ec); }
            else { o.wrote = true; o.out = r.outBytes; }
        }
        ++*doneCount;
        return o;
    }));
}
