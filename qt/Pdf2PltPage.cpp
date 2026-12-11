#include "Pdf2PltPage.h"
#include "p2p_qtpdf.h"

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QSlider>
#include <map>
#include <QContextMenuEvent>
#include <QDrag>
#include <QMenu>
#include <QMouseEvent>
#include <functional>
#include <QCheckBox>
#include <QDir>
#include <QRegularExpression>
#include <QStyle>
#include <set>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <algorithm>
#include <cmath>
#include <cstdio>
#ifdef PLT_WITH_WM
#include "pdfz/layouttable.h"
#endif

// ---------------------------------------------------------------------------- result preview (lines, y down)
class PlotView : public QWidget {
public:
    void setResult(std::shared_ptr<p2p::Result> r) { r_ = std::move(r); update(); }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this); p.fillRect(rect(), QColor("#FBFCFC")); p.setRenderHint(QPainter::Antialiasing);
        if (!r_ || r_->widthMm <= 0) return;
        const double m = 16, s = std::min((width() - 2 * m) / r_->widthMm, (height() - 2 * m) / r_->heightMm);
        const double ox = (width() - r_->widthMm * s) / 2, oy = (height() - r_->heightMm * s) / 2;
        p.setPen(QPen(QColor("#C3CECD"), 1)); p.drawRect(QRectF(ox, oy, r_->widthMm * s, r_->heightMm * s));
        p.setPen(QPen(QColor("#0B5E56"), 1.0));
        for (const auto& l : r_->lines) {
            QPolygonF poly; poly.reserve((int)l.pts.size());
            for (const auto& q : l.pts) poly << QPointF(ox + q.first * s, oy + q.second * s);
            p.drawPolyline(poly);
        }
    }
private:
    std::shared_ptr<p2p::Result> r_;
};

// One thumbnail cell of the splice grid: drag onto another cell to swap, right-click for 插入空白页 / 设为空白页.
class CellFrame : public QFrame {
public:
    int r = 0, c = 0; bool editable = false;
    std::function<void(int, int, int, int)> onSwap;       // fromR, fromC, toR, toC
    std::function<void(int, int, bool)> onBlank;          // r, c, insert(true) / replace-by-blank(false)
protected:
    void mousePressEvent(QMouseEvent* e) override { if (e->button() == Qt::LeftButton) press_ = e->pos(); QFrame::mousePressEvent(e); }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (!editable || !(e->buttons() & Qt::LeftButton) || (e->pos() - press_).manhattanLength() < QApplication::startDragDistance()) return;
        auto* d = new QDrag(this); auto* m = new QMimeData; m->setData("application/x-hy-cell", QByteArray::number(r) + "," + QByteArray::number(c));
        d->setMimeData(m); d->setPixmap(grab().scaledToWidth(90)); d->exec(Qt::MoveAction);
    }
    void dragEnterEvent(QDragEnterEvent* e) override { if (editable && e->mimeData()->hasFormat("application/x-hy-cell")) e->acceptProposedAction(); }
    void dropEvent(QDropEvent* e) override {
        const auto p = e->mimeData()->data("application/x-hy-cell").split(',');
        if (p.size() == 2 && onSwap) { e->acceptProposedAction(); onSwap(p[0].toInt(), p[1].toInt(), r, c); }
    }
    void contextMenuEvent(QContextMenuEvent* e) override {
        if (!editable) return;
        QMenu m; auto* ins = m.addAction(tr("在此处插入空白页（后面的页顺延）")); auto* rep = m.addAction(tr("把这一格设为空白页"));
        auto* a = m.exec(e->globalPos());
        if (a == ins && onBlank) onBlank(r, c, true); else if (a == rep && onBlank) onBlank(r, c, false);
    }
private:
    QPoint press_;
};

namespace {
QLabel* lb(const QString& t) { auto* l = new QLabel(t); l->setProperty("lb", true); return l; }
QLabel* note(const QString& t = {}) { auto* l = new QLabel(t); l->setProperty("note", true); l->setWordWrap(true); return l; }
QPushButton* pri(const QString& t) { auto* b = new QPushButton(t); b->setProperty("pri", true); b->setCursor(Qt::PointingHandCursor); return b; }
QPushButton* btn(const QString& t) { auto* b = new QPushButton(t); b->setCursor(Qt::PointingHandCursor); return b; }
QString localStamp() { return QDateTime::currentDateTime().toString("yyyy-MM-dd_HHmm"); }
std::set<int> parseSkip(const QString& text, int n) {
    std::set<int> out;
    for (const QString& part : text.split(QRegularExpression("[,，、\\s]+"), Qt::SkipEmptyParts)) {
        static const QRegularExpression re("^(\\d+)(?:[-~](\\d+))?$"); const auto m = re.match(part); if (!m.hasMatch()) continue;
        const int a = m.captured(1).toInt(), b = m.captured(2).isEmpty() ? a : m.captured(2).toInt();
        for (int k = a; k <= b; k++) if (k >= 1 && k <= n) out.insert(k);
    }
    return out;
}
}  // namespace

// ---------------------------------------------------------------------------- construction
Pdf2PltPage::Pdf2PltPage(QWidget* parent) : QWidget(parent) {
    setAcceptDrops(true);
    auto* root = new QVBoxLayout(this); root->setContentsMargins(0, 0, 0, 0); root->setSpacing(0);
    auto* top = new QWidget; top->setObjectName("top"); top->setFixedHeight(52);
    auto* tl = new QHBoxLayout(top); tl->setContentsMargins(20, 0, 20, 0);
    auto* logo = new QLabel(tr("好样格式转换")); logo->setObjectName("logo"); tl->addWidget(logo); tl->addStretch(1);
    const QStringList names = {tr("① 导入识别"), tr("② 拼接核对"), tr("③ 导出")};
    for (int i = 0; i < 3; i++) { stepBtn_[i] = new QPushButton(names[i]); stepBtn_[i]->setObjectName("stepBtn"); stepBtn_[i]->setCursor(Qt::PointingHandCursor); connect(stepBtn_[i], &QPushButton::clicked, this, [this, i] { if (i == 0 || (ready_ && !busy_ && (i == 1 || res_))) goStep(i); }); tl->addWidget(stepBtn_[i]); }
    tl->addStretch(1);
    {
        auto* mode = new QFrame; mode->setObjectName("mode");
        auto* ml = new QHBoxLayout(mode); ml->setContentsMargins(3, 3, 3, 3); ml->setSpacing(0);
        const QString mn[5] = {tr("转 PDF"), tr("水印处理"), tr("加水印"), tr("PDF 压缩"), tr("PDF 转 PLT")};
        const int code[5] = {0, 2, 3, 4, 5};
        for (int i = 0; i < 5; ++i) {
            auto* b = new QPushButton(mn[i]);
            if (i == 4) b->setProperty("on", true);
            else connect(b, &QPushButton::clicked, this, [this, c = code[i]] { emit leaveRequested(c); });
            ml->addWidget(b);
        }
        tl->addWidget(mode);
    }
    root->addWidget(top);
    stack_ = new QStackedWidget; root->addWidget(stack_, 1);
    stack_->addWidget(buildImport()); stack_->addWidget(buildGrid()); stack_->addWidget(buildExport());
    connect(&loadWatch_, &QFutureWatcher<Load*>::finished, this, &Pdf2PltPage::onLoaded);
    connect(&prevWatch_, &QFutureWatcher<p2p::Result*>::finished, this, [this] {
        std::unique_ptr<p2p::Result> r(prevWatch_.result()); setBusy(false);
        if (!r) { QMessageBox::warning(this, tr("拼合失败"), tr("拼合失败，请检查行列设置。")); return; }
        res_.reset(r.release()); plot_->setResult(res_);
        sizeLabel_->setText(tr("还原尺寸 %1 × %2 mm　·　%3 条线").arg(res_->widthMm, 0, 'f', 0).arg(res_->heightMm, 0, 'f', 0).arg(res_->lines.size()));
        { const double mm = pages_[0].dpi / 25.4; usedOvLabel_->setText(tr("实际使用的重叠：横 %1 mm，纵 %2 mm").arg(res_->ow2.H / mm, 0, 'f', 1).arg(res_->ow2.V / mm, 0, 'f', 1)); }
        outLabel_->setText(suggestedName()); goStep(2); emit previewReady();
    });
    goStep(0);
}
Pdf2PltPage::~Pdf2PltPage() { loadWatch_.waitForFinished(); prevWatch_.waitForFinished(); }

QWidget* Pdf2PltPage::buildImport() {
    auto* w = new QWidget; auto* l = new QVBoxLayout(w); l->setAlignment(Qt::AlignCenter); l->setSpacing(12);
    auto* t = new QLabel(tr("导入拼接打印用的 PDF")); t->setStyleSheet("font-size:20px;font-weight:700;"); t->setAlignment(Qt::AlignCenter); l->addWidget(t);
    auto* d = note(tr("按页面上的“行-列”编号自动拼回完整纸样；没有编号时按线条走向自动识别。清掉页码、边框与测试框后输出 1:1 PLT。\n也可以把 .pdf 文件拖到这个窗口。")); d->setAlignment(Qt::AlignCenter); d->setMaximumWidth(520); l->addWidget(d, 0, Qt::AlignCenter);
    pickBtn_ = pri(tr("选择 PDF 文件…")); pickBtn_->setMinimumWidth(180);
    connect(pickBtn_, &QPushButton::clicked, this, [this] { const QString f = QFileDialog::getOpenFileName(this, tr("选择 PDF"), {}, tr("PDF 文件 (*.pdf *.PDF)")); if (!f.isEmpty()) loadPdf(f); });
    l->addWidget(pickBtn_, 0, Qt::AlignCenter);
    fileLabel_ = new QLabel; fileLabel_->setAlignment(Qt::AlignCenter); fileLabel_->setStyleSheet("font-weight:700;"); l->addWidget(fileLabel_);
    bar_ = new QProgressBar; bar_->setTextVisible(false); bar_->setFixedSize(360, 6); bar_->hide(); l->addWidget(bar_, 0, Qt::AlignCenter);
    busyLabel_ = note(); busyLabel_->setAlignment(Qt::AlignCenter); l->addWidget(busyLabel_);
    infoLabel_ = note(); infoLabel_->setAlignment(Qt::AlignCenter); l->addWidget(infoLabel_);
    return w;
}

QWidget* Pdf2PltPage::buildGrid() {
    auto* w = new QWidget; auto* h = new QHBoxLayout(w); h->setContentsMargins(0, 0, 0, 0); h->setSpacing(0);
    auto* side = new QWidget; side->setObjectName("side"); side->setFixedWidth(300);
    auto* l = new QVBoxLayout(side); l->setContentsMargins(16, 16, 16, 16); l->setSpacing(8);
    autoLabel_ = note(); autoLabel_->setMinimumHeight(52); autoLabel_->setAlignment(Qt::AlignTop | Qt::AlignLeft); l->addWidget(autoLabel_);
    l->addWidget(lb(tr("行数 × 列数")));
    auto* rc = new QWidget; auto* rcl = new QHBoxLayout(rc); rcl->setContentsMargins(0, 0, 0, 0);
    rowsSp_ = new QSpinBox; rowsSp_->setRange(1, 60); colsSp_ = new QSpinBox; colsSp_->setRange(1, 60); rowsSp_->setSuffix(tr(" 行")); colsSp_->setSuffix(tr(" 列"));
    rcl->addWidget(rowsSp_); rcl->addWidget(colsSp_); l->addWidget(rc);
    l->addWidget(lb(tr("跳过的页（封面 / 总览等）")));
    skipEd_ = new QLineEdit; skipEd_->setToolTip(tr("例如 1,12 或 1-2，页码从 1 开始；不参与拼接")); l->addWidget(skipEd_);
    l->addWidget(lb(tr("排列顺序")));
    orderCb_ = new QComboBox; orderCb_->addItems({tr("先排列（自上而下，再向右）"), tr("先排行（自左向右，再向下）")}); orderCb_->hide();
    {
        auto* row = new QWidget; auto* rl = new QHBoxLayout(row); rl->setContentsMargins(0, 0, 0, 0); rl->setSpacing(6);
        byColBtn_ = btn(tr("按列排")); byRowBtn_ = btn(tr("按行排"));
        byColBtn_->setToolTip(tr("先排列：自上而下排完一列，再向右排下一列")); byRowBtn_->setToolTip(tr("先排行：自左向右排完一行，再向下排下一行"));
        for (auto* b : {byColBtn_, byRowBtn_}) { b->setCheckable(true); rl->addWidget(b, 1); }
        connect(byColBtn_, &QPushButton::clicked, this, [this] { orderCb_->setCurrentIndex(0); });
        connect(byRowBtn_, &QPushButton::clicked, this, [this] { orderCb_->setCurrentIndex(1); });
        connect(orderCb_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int i) { byColBtn_->setChecked(i == 0); byRowBtn_->setChecked(i == 1); });
        byColBtn_->setChecked(true);
        l->addWidget(orderCb_); l->addWidget(row);
    }
    l->addWidget(lb(tr("页面重叠")));
    ovCb_ = new QComboBox; ovCb_->addItems({tr("自动识别"), tr("0 mm（不重叠）"), tr("5 mm"), tr("10 mm"), tr("自定义…")}); ovCb_->hide(); l->addWidget(ovCb_);
    {
        auto* row = new QWidget; auto* rl = new QHBoxLayout(row); rl->setContentsMargins(0, 0, 0, 0); rl->setSpacing(4);
        const QString cn[5] = {tr("自动"), tr("0"), tr("5"), tr("10"), tr("自定义")};
        for (int i = 0; i < 5; ++i) {
            auto* b = btn(cn[i]); b->setCheckable(true); b->setProperty("chip", true); ovChip_[i] = b; rl->addWidget(b, 1);
            connect(b, &QPushButton::clicked, this, [this, i] { ovCb_->setCurrentIndex(i); });
        }
        ovChip_[0]->setChecked(true);
        connect(ovCb_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int i) { for (int k = 0; k < 5; ++k) ovChip_[k]->setChecked(k == i); });
        l->addWidget(row);
    }
    auto* ov = new QWidget; auto* ovl = new QHBoxLayout(ov); ovl->setContentsMargins(0, 0, 0, 0);
    manualOvBtn_ = btn(tr("手动定义重叠区…")); manualOvBtn_->setToolTip(tr("把相邻两张纸叠在一起，拖动橙线让线条重合；右键放大镜")); connect(manualOvBtn_, &QPushButton::clicked, this, &Pdf2PltPage::openOverlapDialog);
    ovHSp_ = new QDoubleSpinBox; ovVSp_ = new QDoubleSpinBox; for (auto* s : {ovHSp_, ovVSp_}) { s->setRange(0, 80); s->setDecimals(1); s->setSuffix(" mm"); }
    ovHSp_->setPrefix(tr("横 ")); ovVSp_->setPrefix(tr("纵 ")); ovl->addWidget(ovHSp_); ovl->addWidget(ovVSp_); l->addWidget(ov); l->addWidget(manualOvBtn_);
    keepOuterCb_ = new QCheckBox(tr("保留最外圈边距")); keepOuterCb_->setChecked(true);
    keepAllCb_ = new QCheckBox(tr("保留页面全部内容")); keepAllCb_->setToolTip(tr("不清除页码、边框、测试框等页面附加内容"));
    noteLabel_ = note(); l->addWidget(noteLabel_); l->addStretch(1);
    restoreBtn_ = btn(tr("恢复自动排版")); restoreBtn_->setToolTip(tr("放弃手动修改，回到自动识别的行列、跳过页和重叠")); connect(restoreBtn_, &QPushButton::clicked, this, &Pdf2PltPage::restoreAuto); l->addWidget(restoreBtn_);
    auto* again = btn(tr("重新选择 PDF")); connect(again, &QPushButton::clicked, this, [this] { reset(); }); l->addWidget(again);
    nextBtn_ = pri(tr("下一步：拼合并预览")); connect(nextBtn_, &QPushButton::clicked, this, &Pdf2PltPage::makePreview); l->addWidget(nextBtn_);
    auto* sc = new QScrollArea; sc->setWidgetResizable(true); sc->setFrameShape(QFrame::NoFrame);
    gridHost_ = new QWidget; grid_ = new QGridLayout(gridHost_); grid_->setSpacing(6); grid_->setAlignment(Qt::AlignTop | Qt::AlignLeft); sc->setWidget(gridHost_); h->addWidget(sc, 1); h->addWidget(side);
    auto changed = [this] { if (!building_) { ovHSp_->setEnabled(ovCb_->currentIndex() == 4); ovVSp_->setEnabled(ovCb_->currentIndex() == 4); buildCells(); } };
    auto structural = [this, changed] { if (!building_) manualCells_.clear(); changed(); };
    connect(rowsSp_, qOverload<int>(&QSpinBox::valueChanged), this, structural); connect(colsSp_, qOverload<int>(&QSpinBox::valueChanged), this, structural);
    connect(skipEd_, &QLineEdit::editingFinished, this, structural); connect(orderCb_, qOverload<int>(&QComboBox::currentIndexChanged), this, structural);
    connect(ovCb_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, changed] {
        const int m = ovCb_->currentIndex(); if (m >= 1 && m <= 3) { const double v = m == 1 ? 0 : m == 2 ? 5 : 10; building_ = true; ovHSp_->setValue(v); ovVSp_->setValue(v); building_ = false; } changed(); });
    return w;
}

QWidget* Pdf2PltPage::buildExport() {
    auto* w = new QWidget; auto* h = new QHBoxLayout(w); h->setContentsMargins(0, 0, 0, 0); h->setSpacing(0);
    auto* side = new QWidget; side->setObjectName("side"); side->setFixedWidth(300);
    auto* l = new QVBoxLayout(side); l->setContentsMargins(16, 16, 16, 16); l->setSpacing(8);
    sizeLabel_ = note(); l->addWidget(sizeLabel_);
    usedOvLabel_ = note(); l->addWidget(usedOvLabel_);
    l->addWidget(keepOuterCb_); l->addWidget(keepAllCb_);
    connect(keepOuterCb_, &QCheckBox::toggled, this, [this] { if (ready_ && !busy_ && res_) makePreview(); });
    connect(keepAllCb_, &QCheckBox::toggled, this, [this] { if (ready_ && !busy_ && res_) makePreview(); });
    l->addWidget(lb(tr("文件名"))); outLabel_ = new QLabel; outLabel_->setWordWrap(true); outLabel_->setStyleSheet("font-weight:600;"); l->addWidget(outLabel_);
    saveBtn_ = pri(tr("保存 PLT…")); connect(saveBtn_, &QPushButton::clicked, this, [this] {
        const QString def = QFileInfo(path_).dir().filePath(suggestedName());
        const QString f = QFileDialog::getSaveFileName(this, tr("保存 PLT"), def, tr("PLT 文件 (*.plt)")); if (f.isEmpty()) return;
        QFile o(f); if (!o.open(QIODevice::WriteOnly)) { QMessageBox::warning(this, tr("保存失败"), tr("无法写入：%1").arg(f)); return; }
        o.write(res_->plt.data(), qint64(res_->plt.size())); o.close(); lastOut_ = f; openBtn_->setEnabled(true); toPdfBtn_->setEnabled(true); outLabel_->setText(QFileInfo(f).fileName());
        noteLabel_->setText(tr("已保存：%1").arg(QDir::toNativeSeparators(f))); });
    l->addWidget(saveBtn_);
    openBtn_ = btn(tr("打开所在文件夹")); openBtn_->setEnabled(false); connect(openBtn_, &QPushButton::clicked, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(lastOut_).absolutePath())); }); l->addWidget(openBtn_);
    toPdfBtn_ = btn(tr("转为 PDF（PLT→PDF 排版）")); toPdfBtn_->setEnabled(false); connect(toPdfBtn_, &QPushButton::clicked, this, [this] { emit convertRequested(lastOut_); }); l->addWidget(toPdfBtn_);
    l->addStretch(1);
    auto* bk = btn(tr("← 返回拼接核对")); connect(bk, &QPushButton::clicked, this, [this] { goStep(1); }); l->addWidget(bk);
    auto* nw = btn(tr("再转换一个 PDF")); connect(nw, &QPushButton::clicked, this, [this] { reset(); }); l->addWidget(nw);
    plot_ = new PlotView; h->addWidget(plot_, 1); h->addWidget(side);
    return w;
}

// ---------------------------------------------------------------------------- state
void Pdf2PltPage::goStep(int s) {
    stack_->setCurrentIndex(s);
    for (int i = 0; i < 3; i++) { stepBtn_[i]->setProperty("state", i == s ? "on" : i < s ? "ok" : ""); stepBtn_[i]->style()->unpolish(stepBtn_[i]); stepBtn_[i]->style()->polish(stepBtn_[i]); }
}
int Pdf2PltPage::step() const { return stack_->currentIndex(); }
int Pdf2PltPage::rows() const { return rowsSp_->value(); }
int Pdf2PltPage::cols() const { return colsSp_->value(); }

void Pdf2PltPage::reset() {
    loadWatch_.waitForFinished(); prevWatch_.waitForFinished();
    fromTable_ = false; tableInsetMm_ = -1; manualCells_.clear();
    pages_.clear(); plan_.reset(); set_.reset(); layout_.reset(); res_.reset(); path_.clear(); lastOut_.clear(); ready_ = false;
    building_ = true; rowsSp_->setValue(1); colsSp_->setValue(1); skipEd_->clear(); orderCb_->setCurrentIndex(0); ovCb_->setCurrentIndex(0); ovHSp_->setValue(0); ovVSp_->setValue(0); keepOuterCb_->setChecked(true); keepAllCb_->setChecked(false); building_ = false;
    fileLabel_->clear(); infoLabel_->clear(); busyLabel_->clear(); bar_->hide(); pickBtn_->setEnabled(true); openBtn_->setEnabled(false); toPdfBtn_->setEnabled(false);
    plot_->setResult(nullptr); goStep(0);
}
void Pdf2PltPage::setBusy(bool on, const QString& text, int pct) {
    busy_ = on; pickBtn_->setEnabled(!on); nextBtn_->setEnabled(!on); busyLabel_->setText(on ? text : QString());
    bar_->setVisible(on); bar_->setRange(0, pct < 0 ? 0 : 100); if (pct >= 0) bar_->setValue(pct);
}
QString Pdf2PltPage::suggestedName() const { return QFileInfo(path_).completeBaseName() + QStringLiteral("_转换_") + localStamp() + ".plt"; }

void Pdf2PltPage::dragEnterEvent(QDragEnterEvent* e) { if (e->mimeData()->hasUrls()) e->acceptProposedAction(); }
void Pdf2PltPage::dropEvent(QDropEvent* e) { for (const QUrl& u : e->mimeData()->urls()) if (u.toLocalFile().endsWith(".pdf", Qt::CaseInsensitive)) { loadPdf(u.toLocalFile()); break; } }

// ---------------------------------------------------------------------------- import + recognition
void Pdf2PltPage::loadPdf(const QString& path) {
    if (busy_) return;
    reset(); path_ = path; fileLabel_->setText(QFileInfo(path).fileName()); setBusy(true, tr("读取并渲染 PDF…"));
    loadWatch_.setFuture(QtConcurrent::run([path]() -> Load* {
        auto* L = new Load;
        if (!p2p::renderPdf(path, L->pages, &L->err)) return L;
#ifdef PLT_WITH_WM
        // 1) the layout table the exporter hides in the PDF (/HYLayout, HYL1/HYL2): exact grid, overview page, sheet inset
        {
            std::string txt; std::vector<layouttable::Entry> tab; double inset = -1;
            if (layouttable::read(path.toStdString(), txt) && layouttable::decode(txt, tab, &inset) && tab.size() == L->pages.size()) {
                int R = 0, C = 0;
                for (const auto& e : tab) if (e.row != layouttable::kOverview && e.row > 0 && e.col > 0) { R = std::max<int>(R, e.row); C = std::max<int>(C, e.col); }
                if (R > 0 && C > 0 && R * C <= 3600) {
                    p2p::LabelPlan lp; lp.rows = R; lp.cols = C;
                    lp.cells.assign(R, std::vector<int>(C, -1));
                    bool bad = false;
                    for (int i = 0; i < int(tab.size()); i++) {
                        const auto& e = tab[i];
                        if (e.row == layouttable::kOverview) { lp.excluded.push_back(i); continue; }
                        if (e.row < 1 || e.col < 1 || e.row > R || e.col > C || lp.cells[e.row - 1][e.col - 1] >= 0) { bad = true; break; }
                        lp.keep.push_back(i); lp.cells[e.row - 1][e.col - 1] = int(lp.keep.size()) - 1;
                    }
                    if (!bad) { for (auto& row : lp.cells) for (int k : row) if (k < 0) lp.padded++; L->plan = lp; L->tableInset = inset; L->fromTable = true; }
                }
            }
        }
#endif
        if (!L->plan) L->plan = p2p::planFromLabels(L->pages);
        std::vector<const p2p::PageImage*> ptrs;
        if (L->plan) for (int i : L->plan->keep) ptrs.push_back(&L->pages[i]); else for (auto& p : L->pages) ptrs.push_back(&p);
        L->set = std::make_shared<p2p::PreppedSet>(p2p::prepare(ptrs));
        L->layout = std::make_shared<p2p::Layout>(L->plan ? p2p::labelLayout(*L->set, L->plan->cells) : p2p::inferLayout(*L->set));
        return L;
    }));
    busyLabel_->setText(tr("正在渲染、清理边框与页码并识别行列与重叠，页数多时需要几十秒…")); bar_->setRange(0, 0);
}

void Pdf2PltPage::onLoaded() {
    std::unique_ptr<Load> L(loadWatch_.result()); setBusy(false);
    if (!L || !L->err.isEmpty() || L->pages.empty() || !L->set) { infoLabel_->setText(L && !L->err.isEmpty() ? L->err : tr("无法读取这个 PDF")); emit recognitionFinished(false); return; }
    pages_ = std::move(L->pages); plan_ = L->plan; set_ = L->set; layout_ = L->layout; fromTable_ = L->fromTable; tableInsetMm_ = L->tableInset;
    // the prepared set points into pages_ (std::vector move keeps the buffer, so the PageImage addresses stay valid)
    const int n = int(pages_.size()); const double mm = pages_[0].dpi / 25.4; building_ = true;
    if (plan_) {
        rowsSp_->setValue(plan_->rows); colsSp_->setValue(plan_->cols);
        QStringList sk; for (int i : plan_->excluded) sk << QString::number(i + 1); skipEd_->setText(sk.join(","));
        autoLabel_->setText(tr("%4：%1 行 × %2 列，系统补齐 %3 张空白页。").arg(plan_->rows).arg(plan_->cols).arg(plan_->padded).arg(fromTable_ ? tr("已按 PDF 内置的页序对照表还原") : tr("已按页面上的“行-列”编号识别")));
        if (fromTable_ && tableInsetMm_ >= 0) { ovHSp_->setValue(std::round(tableInsetMm_ * 20) / 10); ovVSp_->setValue(std::round(tableInsetMm_ * 20) / 10); }
        else { ovHSp_->setValue(std::round(layout_->overlapPx.H / mm * 10) / 10); ovVSp_->setValue(std::round(layout_->overlapPx.V / mm * 10) / 10); }
        for (QWidget* w : QList<QWidget*>{rowsSp_, colsSp_, skipEd_, orderCb_, byColBtn_, byRowBtn_}) w->setEnabled(false);
        restoreBtn_->setEnabled(false);
    } else {
        autoHyp_ = layout_->best; rowsSp_->setValue(autoHyp_.rows); colsSp_->setValue(autoHyp_.cols); orderCb_->setCurrentIndex(autoHyp_.colMajor ? 0 : 1);
        QStringList sk; for (int i = 1; i <= autoHyp_.lead; i++) sk << QString::number(i); for (int i = 0; i < autoHyp_.trail; i++) sk << QString::number(n - i);
        std::sort(sk.begin(), sk.end(), [](const QString& a, const QString& b) { return a.toInt() < b.toInt(); }); autoSkip_ = sk.join(","); skipEd_->setText(autoSkip_);
        ovHSp_->setValue(std::round(layout_->overlapPx.H / mm * 10) / 10); ovVSp_->setValue(std::round(layout_->overlapPx.V / mm * 10) / 10);
        autoLabel_->setText(layout_->ok ? tr("已自动识别：%1 行 × %2 列，把握 %3%。").arg(autoHyp_.rows).arg(autoHyp_.cols).arg(int(layout_->confidence * 100))
                                        : tr("没有找到可靠的拼接关系（把握 %1%）。请核对下面的行列、跳过页和排列顺序，必要时手动修改。").arg(int(layout_->confidence * 100)));
        for (QWidget* w : QList<QWidget*>{rowsSp_, colsSp_, skipEd_, orderCb_, byColBtn_, byRowBtn_}) w->setEnabled(true);
    }
    ovCb_->setCurrentIndex(0); ovHSp_->setEnabled(false); ovVSp_->setEnabled(false);
    noteLabel_->setText(tr("共 %1 页，渲染精度 %2 dpi。").arg(n).arg(int(pages_[0].dpi)));
    building_ = false; ready_ = true; buildCells(); goStep(1); emit recognitionFinished(true);
}

// ---------------------------------------------------------------------------- grid
std::vector<int> Pdf2PltPage::keepList(const Cfg& c) const {
    const auto skip = parseSkip(c.skip, int(pages_.size())); std::vector<int> k;
    for (int i = 0; i < int(pages_.size()); i++) if (!skip.count(i + 1)) k.push_back(i); return k;
}
void Pdf2PltPage::cfgFromUi() {}
QPixmap Pdf2PltPage::thumb(int page) const {
    const auto& p = pages_[page]; QImage im(p.rgb.data(), p.w, p.h, p.w * 3, QImage::Format_RGB888);
    return QPixmap::fromImage(im.scaledToWidth(150, Qt::SmoothTransformation));
}
void Pdf2PltPage::buildCells() {
    if (!ready_) return;
    while (QLayoutItem* it = grid_->takeAt(0)) { delete it->widget(); delete it; }
    cellPages_.clear();
    const int rows = rowsSp_->value(), cols = colsSp_->value();
    Cfg c; c.skip = skipEd_->text(); const auto keep = keepList(c); const bool colMajor = orderCb_->currentIndex() == 0;
    const bool haveManual = !plan_ && int(manualCells_.size()) == rows && !manualCells_.empty() && int(manualCells_[0].size()) == cols;
    if (!haveManual) manualCells_.clear();
    for (int r = 0; r < rows; r++) {
        cellPages_.emplace_back();
        for (int cc = 0; cc < cols; cc++) {
            int pg = -1;
            if (plan_) { const int k = plan_->cells[r][cc]; pg = k >= 0 ? plan_->keep[k] : -1; }
            else if (haveManual) pg = manualCells_[r][cc];
            else { const int j = colMajor ? cc * rows + r : r * cols + cc; pg = j < int(keep.size()) ? keep[j] : -1; }
            cellPages_[r].push_back(pg);
            auto* cell = new CellFrame; cell->setObjectName("card"); cell->r = r; cell->c = cc; cell->editable = !plan_; cell->setAcceptDrops(!plan_);
            cell->onSwap = [this](int r0, int c0, int r1, int c1) { swapCells(r0, c0, r1, c1); };
            cell->onBlank = [this](int r0, int c0, bool ins) { blankCell(r0, c0, ins); }; auto* v = new QVBoxLayout(cell); v->setContentsMargins(4, 4, 4, 4); v->setSpacing(2);
            auto* t = new QLabel(QStringLiteral("%1-%2").arg(r + 1).arg(cc + 1) + (pg >= 0 ? tr("　第 %1 页").arg(pg + 1) : tr("　空白页"))); t->setProperty("note", true); v->addWidget(t);
            auto* img = new QLabel; img->setAlignment(Qt::AlignCenter); img->setFixedSize(150, pg >= 0 ? int(150.0 * pages_[pg].h / pages_[pg].w) : 100);
            if (pg >= 0) img->setPixmap(thumb(pg)); else img->setText(tr("空白")); v->addWidget(img);
            grid_->addWidget(cell, r, cc);
        }
    }
    const int used = int(keep.size()), cells = rows * cols;
    if (!plan_) noteLabel_->setText(tr("共 %1 页，参与拼接 %2 页，格子 %3 个%4。精度 %5 dpi。").arg(pages_.size()).arg(used).arg(cells).arg(used < cells ? tr("（不足的位置按空白处理）") : used > cells ? tr("（多出的页不会参与拼接，请检查行列）") : QString()).arg(int(pages_[0].dpi)));
}

// ---------------------------------------------------------------------------- layout + finish
std::shared_ptr<p2p::Result> Pdf2PltPage::compute(const Cfg& c) const {
    const double mm = pages_[0].dpi / 25.4; const p2p::FinishOpts fo{c.keepOuter, c.keepAll, false};
    if (plan_) {
        p2p::Layout L = *layout_;
        if (c.ovMode == 0 && fromTable_ && tableInsetMm_ >= 0) { const int px = std::max(0, int(std::floor(tableInsetMm_ * 2 * mm + 0.5))); L.overlapPx = {px, px}; L.lock = true; }
        else if (c.ovMode != 0) { L.overlapPx = {std::max(0, int(std::floor(c.ovH * mm + 0.5))), std::max(0, int(std::floor(c.ovV * mm + 0.5)))}; L.lock = true; }
        return std::make_shared<p2p::Result>(p2p::finish(*set_, L, fo));
    }
    if (!manualCells_.empty()) {
        // hand-arranged grid (swapped / blank pages): build a set of just the used pages and lay it out by cell
        p2p::PreppedSet sub; sub.frameConsensus = set_->frameConsensus; std::map<int, int> idx;
        std::vector<std::vector<int>> cells = manualCells_;
        for (auto& row : cells) for (int& pg : row) if (pg >= 0) { auto it = idx.find(pg); if (it == idx.end()) { it = idx.emplace(pg, int(sub.pages.size())).first; sub.pages.push_back(set_->pages[pg]); } pg = it->second; }
        if (sub.pages.empty()) return nullptr;
        p2p::Layout L = p2p::labelLayout(sub, cells);
        if (c.ovMode != 0) { L.overlapPx = {std::max(0, int(std::floor(c.ovH * mm + 0.5))), std::max(0, int(std::floor(c.ovV * mm + 0.5)))}; L.lock = true; }
        return std::make_shared<p2p::Result>(p2p::finish(sub, L, fo));
    }
    const auto keep = keepList(c); const auto& h = layout_->best;
    const bool same = c.ovMode == 0 && layout_->ok && c.rows == h.rows && c.cols == h.cols && c.colMajor == h.colMajor && c.skip == autoSkip_;
    if (same) { p2p::Layout L = *layout_; return std::make_shared<p2p::Result>(p2p::finish(*set_, L, fo)); }
    p2p::PreppedSet sub; sub.frameConsensus = set_->frameConsensus; for (int i : keep) sub.pages.push_back(set_->pages[i]);
    if (sub.pages.empty()) return nullptr;
    p2p::ManualOpts mo; mo.rows = c.rows; mo.cols = c.cols; mo.colMajor = c.colMajor; mo.lock = c.ovMode == 4; mo.overlapHMm = c.ovH; mo.overlapVMm = c.ovV;
    p2p::Layout L = p2p::manualLayout(sub, mo);
    return std::make_shared<p2p::Result>(p2p::finish(sub, L, fo));
}

void Pdf2PltPage::makePreview() {
    if (!ready_ || busy_) return;
    Cfg c; c.rows = rowsSp_->value(); c.cols = colsSp_->value(); c.skip = skipEd_->text(); c.colMajor = orderCb_->currentIndex() == 0; c.ovMode = ovCb_->currentIndex();
    c.ovH = ovHSp_->value(); c.ovV = ovVSp_->value(); c.keepOuter = keepOuterCb_->isChecked(); c.keepAll = keepAllCb_->isChecked();
    setBusy(true, tr("拼合并提取线条…"));
    prevWatch_.setFuture(QtConcurrent::run([this, c]() -> p2p::Result* { try { auto r = compute(c); return r ? new p2p::Result(*r) : nullptr; } catch (...) { return nullptr; } }));
}

QString Pdf2PltPage::generate(const QString& outPath) {
    if (!ready_) return {};
    Cfg c; c.rows = rowsSp_->value(); c.cols = colsSp_->value(); c.skip = skipEd_->text(); c.colMajor = orderCb_->currentIndex() == 0; c.ovMode = ovCb_->currentIndex();
    c.ovH = ovHSp_->value(); c.ovV = ovVSp_->value(); c.keepOuter = keepOuterCb_->isChecked(); c.keepAll = keepAllCb_->isChecked();
    res_ = compute(c); if (!res_) return {};
    QFile o(outPath); if (!o.open(QIODevice::WriteOnly)) return {};
    o.write(res_->plt.data(), qint64(res_->plt.size())); lastOut_ = outPath; return outPath;
}

void Pdf2PltPage::restoreAuto() {
    if (!ready_ || plan_ || busy_) return;
    const double mm = pages_[0].dpi / 25.4;
    manualCells_.clear();
    building_ = true;
    rowsSp_->setValue(autoHyp_.rows); colsSp_->setValue(autoHyp_.cols);
    orderCb_->setCurrentIndex(autoHyp_.colMajor ? 0 : 1);
    skipEd_->setText(autoSkip_);
    ovCb_->setCurrentIndex(0);
    ovHSp_->setValue(std::round(layout_->overlapPx.H / mm * 10) / 10); ovVSp_->setValue(std::round(layout_->overlapPx.V / mm * 10) / 10);
    ovHSp_->setEnabled(false); ovVSp_->setEnabled(false);
    building_ = false;
    buildCells();
}

void Pdf2PltPage::materialize() {
    if (!manualCells_.empty()) return;
    manualCells_ = cellPages_;
}
void Pdf2PltPage::swapCells(int r0, int c0, int r1, int c1) {
    if (plan_ || (r0 == r1 && c0 == c1) || cellPages_.empty()) return;
    materialize();
    std::swap(manualCells_[r0][c0], manualCells_[r1][c1]);
    buildCells();
}
void Pdf2PltPage::blankCell(int r, int c, bool insert) {
    if (plan_ || cellPages_.empty()) return;
    materialize();
    const int rows = int(manualCells_.size()), cols = int(manualCells_[0].size());
    if (!insert) { manualCells_[r][c] = -1; buildCells(); return; }
    // insert a blank sheet at this cell: pages after it move one place on, in the current reading order
    const bool colMajor = orderCb_->currentIndex() == 0;
    std::vector<int> seq;
    for (int a = 0; a < (colMajor ? cols : rows); a++) for (int b = 0; b < (colMajor ? rows : cols); b++) seq.push_back(colMajor ? manualCells_[b][a] : manualCells_[a][b]);
    const int at = colMajor ? c * rows + r : r * cols + c;
    seq.insert(seq.begin() + at, -1);
    int nr = rows, nc = cols;
    while (nr * nc < int(seq.size())) { if (colMajor) nc++; else nr++; }
    seq.resize(size_t(nr) * nc, -1);
    manualCells_.assign(nr, std::vector<int>(nc, -1));
    for (int i = 0; i < int(seq.size()); i++) { const int a = colMajor ? i % nr : i / nc, b = colMajor ? i / nr : i % nc; manualCells_[a][b] = seq[i]; }
    building_ = true; rowsSp_->setValue(nr); colsSp_->setValue(nc); building_ = false;
    buildCells();
}

// ---------------------------------------------------------------------------- 手动定义重叠区
// Two neighbouring sheets are laid over each other; drag the orange line (the neighbour's edge) until the patterns coincide.
class OverlapView : public QWidget {
public:
    OverlapView(const p2p::PageImage* a, const p2p::PageImage* b, bool horizontal, double dpi, double startMm) : a_(a), b_(b), hor_(horizontal), mm_(dpi / 25.4), ow_(startMm) { setMinimumSize(560, 420); setMouseTracking(false); }
    double overlapMm() const { return ow_; }
    void setZoom(double z) { zoom_ = z; update(); }
    std::function<void(double)> onChange;
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this); p.fillRect(rect(), Qt::white);
        const double s = zoom_ * 2.0 / mm_ * 1.0;                       // screen px per source px (zoom 1 ~ 2 px / mm * zoom)
        const double owPx = ow_ * mm_;
        auto img = [](const p2p::PageImage* q) { return QImage(q->rgb.data(), q->w, q->h, q->w * 3, QImage::Format_RGB888); };
        const QImage A = img(a_), B = img(b_);
        // view window around the seam: A's far edge at the centre
        const double seam = hor_ ? A.width() - owPx / 2 : A.height() - owPx / 2;            // centre of the overlap band in A coordinates
        p.save(); p.translate(width() / 2.0, height() / 2.0); p.scale(s, s);
        if (hor_) { p.translate(-seam, -A.height() / 2.0); } else { p.translate(-A.width() / 2.0, -seam); }
        p.setOpacity(0.55); p.drawImage(0, 0, A);
        p.setCompositionMode(QPainter::CompositionMode_Multiply); p.setOpacity(0.85);
        if (hor_) p.drawImage(QPointF(A.width() - owPx, 0), B); else p.drawImage(QPointF(0, A.height() - owPx), B);
        p.restore();
        p.setPen(QPen(QColor("#F28C28"), 2));
        const double x = width() / 2.0 + (hor_ ? (-owPx / 2) * s : 0), y = height() / 2.0 + (hor_ ? 0 : (-owPx / 2) * s);
        if (hor_) p.drawLine(QPointF(x, 0), QPointF(x, height())); else p.drawLine(QPointF(0, y), QPointF(width(), y));
        p.setPen(Qt::black);
        p.drawText(10, 20, QObject::tr("重叠 %1 mm — 左右（上下）拖动橙线，让两张纸的线条重合").arg(ow_, 0, 'f', 1));
        // magnifier under the cursor
        if (mag_) {
            const int R = 70; const QRect r(cur_.x() - R, cur_.y() - R - 90, 2 * R, 2 * R);
            const QPixmap snap = grab(QRect(cur_.x() - R / 3, cur_.y() - R / 3, 2 * R / 3, 2 * R / 3));
            p.drawPixmap(r, snap); p.setPen(QPen(Qt::black, 2)); p.drawRect(r);
        }
    }
    void mousePressEvent(QMouseEvent* e) override { drag_ = true; mag_ = e->button() == Qt::RightButton; cur_ = e->pos(); if (!mag_) move(e->pos()); else update(); }
    void mouseMoveEvent(QMouseEvent* e) override { cur_ = e->pos(); if (drag_ && !mag_) move(e->pos()); else if (mag_) update(); }
    void mouseReleaseEvent(QMouseEvent*) override { drag_ = false; mag_ = false; update(); }
private:
    void move(const QPoint& pt) {
        const double s = zoom_ * 2.0 / mm_;
        const double off = hor_ ? (pt.x() - width() / 2.0) : (pt.y() - height() / 2.0);
        // the orange line sits at -owPx/2 from the centre: moving it left makes the overlap larger
        const double owPx = -2 * off / s;
        ow_ = std::clamp(owPx / mm_, 0.0, 80.0); if (onChange) onChange(ow_); update();
    }
    const p2p::PageImage *a_, *b_; bool hor_; double mm_, ow_, zoom_ = 1.5; bool drag_ = false, mag_ = false; QPoint cur_;
};

void Pdf2PltPage::openOverlapDialog() {
    if (!ready_ || busy_ || cellPages_.empty()) return;
    int ah = -1, bh = -1, av = -1, bv = -1;
    const int R = int(cellPages_.size()), C = int(cellPages_[0].size());
    for (int r = 0; r < R && ah < 0; r++) for (int c = 0; c + 1 < C; c++) if (cellPages_[r][c] >= 0 && cellPages_[r][c + 1] >= 0) { ah = cellPages_[r][c]; bh = cellPages_[r][c + 1]; break; }
    for (int c = 0; c < C && av < 0; c++) for (int r = 0; r + 1 < R; r++) if (cellPages_[r][c] >= 0 && cellPages_[r + 1][c] >= 0) { av = cellPages_[r][c]; bv = cellPages_[r + 1][c]; break; }
    if (ah < 0 && av < 0) { QMessageBox::information(this, tr("手动定义重叠区"), tr("没有相邻的两张纸可以对位。")); return; }
    QDialog dlg(this); dlg.setWindowTitle(tr("手动定义重叠区"));
    auto* v = new QVBoxLayout(&dlg);
    v->addWidget(note(tr("把相邻两张纸叠在一起，拖动橙线使线条重合；按住右键出现放大镜。横向、纵向可分别定义。")));
    auto* tabs = new QStackedWidget; OverlapView *hv = nullptr, *vv = nullptr;
    auto* sel = new QWidget; auto* sl = new QHBoxLayout(sel); sl->setContentsMargins(0, 0, 0, 0);
    auto* zoom = new QSlider(Qt::Horizontal); zoom->setRange(10, 60); zoom->setValue(15);
    QPushButton *hb = btn(tr("横向（左右相邻）")), *vb = btn(tr("纵向（上下相邻）")); hb->setCheckable(true); vb->setCheckable(true);
    const double dpi = pages_[0].dpi;
    if (ah >= 0) { hv = new OverlapView(&pages_[ah], &pages_[bh], true, dpi, ovHSp_->value()); tabs->addWidget(hv); sl->addWidget(hb); }
    if (av >= 0) { vv = new OverlapView(&pages_[av], &pages_[bv], false, dpi, ovVSp_->value()); tabs->addWidget(vv); sl->addWidget(vb); }
    sl->addStretch(1); sl->addWidget(new QLabel(tr("放大"))); sl->addWidget(zoom);
    v->addWidget(sel); v->addWidget(tabs, 1);
    auto show = [&](bool h) { if (h && hv) tabs->setCurrentWidget(hv); else if (vv) tabs->setCurrentWidget(vv); hb->setChecked(h && hv); vb->setChecked(!(h && hv)); };
    connect(hb, &QPushButton::clicked, &dlg, [&] { show(true); }); connect(vb, &QPushButton::clicked, &dlg, [&] { show(false); });
    connect(zoom, &QSlider::valueChanged, &dlg, [&](int z) { if (hv) hv->setZoom(z / 10.0); if (vv) vv->setZoom(z / 10.0); });
    show(hv != nullptr);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel); bb->button(QDialogButtonBox::Ok)->setText(tr("使用这个重叠")); bb->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept); connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject); v->addWidget(bb);
    dlg.resize(760, 620);
    if (dlg.exec() != QDialog::Accepted) return;
    ovCb_->setCurrentIndex(4);
    if (hv) ovHSp_->setValue(std::round(hv->overlapMm() * 10) / 10);
    if (vv) ovVSp_->setValue(std::round(vv->overlapMm() * 10) / 10);
}
