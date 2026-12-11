// PDF → PLT 还原: 导入识别 → 拼接核对 → 导出. Uses the C++ port of the PDF->PLT core (modules/pdf2plt-core).
#pragma once
#include <QFutureWatcher>
#include <QWidget>
#include <memory>
#include <optional>
#include "p2p.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class PlotView;

class Pdf2PltPage : public QWidget {
    Q_OBJECT
public:
    explicit Pdf2PltPage(QWidget* parent = nullptr);
    ~Pdf2PltPage() override;
    void loadPdf(const QString& path);          // starts rendering + recognition in the background
    void reset();                               // a new task: forget the file, back to step 1 (defaults restored)
    int step() const;
    bool recognised() const { return ready_; }
    bool busy() const { return busy_; }
    int pageCount() const { return int(pages_.size()); }
    int rows() const;
    int cols() const;
    bool labelled() const { return plan_.has_value(); }
    bool fromTable() const { return fromTable_; }
    QString generate(const QString& outPath);   // synchronous: layout -> PLT file (tests / demos); returns "" on failure
    double resultWidthMm() const { return res_ ? res_->widthMm : 0; }
    double resultHeightMm() const { return res_ ? res_->heightMm : 0; }
    QString suggestedName() const;
    void swapCellsForTest(int r0, int c0, int r1, int c1) { swapCells(r0, c0, r1, c1); }
    void blankCellForTest(int r, int c, bool insert) { blankCell(r, c, insert); }
    bool hasManualCells() const { return !manualCells_.empty(); }
    Q_INVOKABLE void previewForTest() { makePreview(); }
    bool hasResult() const { return bool(res_); }
signals:
    void leaveRequested(int mode);   // 0 转 PDF, 2 水印处理, 3 加水印, 4 PDF 压缩
    void convertRequested(const QString& pltPath);   // 转为 PDF (PLT→PDF)
    void recognitionFinished(bool ok);
    void previewReady();
protected:
    void dragEnterEvent(QDragEnterEvent*) override;
    void dropEvent(QDropEvent*) override;
private:
    struct Load {
        std::vector<p2p::PageImage> pages;
        std::optional<p2p::LabelPlan> plan;
        std::shared_ptr<p2p::PreppedSet> set;
        std::shared_ptr<p2p::Layout> layout;
        QString err;
        bool fromTable = false; double tableInset = -1;
    };
    struct Cfg { int rows = 1, cols = 1; QString skip; bool colMajor = true; int ovMode = 0; double ovH = 0, ovV = 0; bool keepOuter = true, keepAll = false; };
    void goStep(int s);
    void restoreAuto();
    void materialize();
    void swapCells(int r0, int c0, int r1, int c1);
    void blankCell(int r, int c, bool insert);
    void openOverlapDialog();
    void buildCells();
    void cfgFromUi();
    void onLoaded();
    void makePreview();
    std::shared_ptr<p2p::Result> compute(const Cfg& c) const;   // heavy part, runs off the UI thread
    std::vector<int> keepList(const Cfg& c) const;
    QPixmap thumb(int page) const;
    void setBusy(bool on, const QString& text = {}, int pct = -1);
    QWidget* buildImport();
    QWidget* buildGrid();
    QWidget* buildExport();

    QStackedWidget* stack_;
    QPushButton* stepBtn_[3];
    QLabel *fileLabel_, *infoLabel_, *busyLabel_, *autoLabel_, *noteLabel_, *sizeLabel_, *outLabel_;
    QProgressBar* bar_;
    QPushButton *byColBtn_ = nullptr, *byRowBtn_ = nullptr, *ovChip_[5] = {}, *restoreBtn_ = nullptr, *manualOvBtn_ = nullptr;
    QLabel* usedOvLabel_ = nullptr;
    QPushButton *pickBtn_, *nextBtn_, *saveBtn_, *openBtn_, *toPdfBtn_;
    QSpinBox *rowsSp_, *colsSp_;
    QLineEdit* skipEd_;
    QComboBox *orderCb_, *ovCb_;
    QDoubleSpinBox *ovHSp_, *ovVSp_;
    QCheckBox *keepOuterCb_, *keepAllCb_;
    QWidget* gridHost_;
    QGridLayout* grid_;
    PlotView* plot_;

    QString path_, lastOut_;
    std::vector<p2p::PageImage> pages_;
    std::optional<p2p::LabelPlan> plan_;
    std::shared_ptr<p2p::PreppedSet> set_;
    std::shared_ptr<p2p::Layout> layout_;
    std::shared_ptr<p2p::Result> res_;
    std::vector<std::vector<int>> cellPages_;   // grid shown in step 2: page index or -1
    std::vector<int> autoCells_;
    std::vector<std::vector<int>> manualCells_;   // hand-arranged grid (empty = derived from rows/cols/skip/order)
    p2p::Hyp autoHyp_;
    QString autoSkip_;
    bool ready_ = false, busy_ = false, building_ = false, fromTable_ = false;
    double tableInsetMm_ = -1;
    QFutureWatcher<Load*> loadWatch_;
    QFutureWatcher<p2p::Result*> prevWatch_;
};
