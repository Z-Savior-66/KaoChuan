#include "pages/AimpointRecoilPage.h"
#include "pages/BallisticFile.h"
#include "pages/BallisticTraceDialog.h"
#include "pages/BloodyLibrary.h"
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "runtime/aimpoint_recoil.h"
#include "runtime/ballistic_segments.h"
#include "runtime/ballistic_live_tracker.h"
#include "capture/capture.h"
#include "keyboard/keyboard_listener.h"
#include "widgets/BallisticPlot.h"
#include "widgets/FormKit.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QElapsedTimer>
#include <QTimer>
#include <QFontMetrics>
#include <QListWidget>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QImage>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStringList>
#include <QSplitter>
#include <QTabBar>
#include <QTableWidget>
#include <QVBoxLayout>
#include <array>
#include <mutex>
#include <numeric>
#include <optional>

extern Config config;
extern std::recursive_mutex configMutex;

namespace {
const QStringList mouseLabels{QStringLiteral("鼠标左键"), QStringLiteral("鼠标右键"),
    QStringLiteral("鼠标中键"), QStringLiteral("侧键 4"), QStringLiteral("侧键 5")};

QString keyLabel(const std::string& id) {
    const auto mouse = std::find(runtime::recoilTriggerKeys.begin(), runtime::recoilTriggerKeys.end(), id);
    if (mouse != runtime::recoilTriggerKeys.end()) return mouseLabels[mouse - runtime::recoilTriggerKeys.begin()];
    const auto& keys = macros::keys();
    const auto key = std::find_if(keys.begin(), keys.end(), [&](const auto& entry) { return entry.id == id; });
    return QString::fromStdString(key == keys.end() ? id : key->label);
}

QString displayKeys(const std::vector<std::string>& ids) {
    QStringList names;
    for (const auto& key : ids) names << keyLabel(key);
    return names.isEmpty() ? QStringLiteral("无") : names.join(QStringLiteral("、"));
}

std::string encodeKeys(const std::vector<std::string>& ids) {
    QStringList values;
    for (const auto& key : ids) values << QString::fromStdString(key);
    return values.join('+').toStdString();
}

class KeyPicker : public QPushButton {
public:
    KeyPicker(const QString& title, std::vector<std::string> keys, int limit = 16)
        : title_(title), values_(std::move(keys)), limit_(limit) {
        updateLabel();
        connect(this, &QPushButton::clicked, this, [this] { choose(); });
    }

    const std::vector<std::string>& values() const { return values_; }

private:
    void updateLabel() {
        const auto description = displayKeys(values_);
        setText(QFontMetrics(font()).elidedText(description, Qt::ElideRight, 240));
        setToolTip(description);
    }

    void choose() {
        QDialog dialog(this);
        dialog.setWindowTitle(title_);
        auto* layout = new QVBoxLayout(&dialog);
        auto* filter = new QLineEdit;
        filter->setPlaceholderText(QStringLiteral("搜索鼠标、键盘或手柄按键"));
        layout->addWidget(filter);
        auto* list = new QListWidget;
        list->setObjectName("ballisticKeyChoices");
        auto add = [&](const std::string& id) {
            auto* item = new QListWidgetItem(keyLabel(id), list);
            item->setData(Qt::UserRole, QString::fromStdString(id));
            item->setCheckState(std::find(values_.begin(), values_.end(), id) != values_.end()
                ? Qt::Checked : Qt::Unchecked);
        };
        for (const auto& id : runtime::recoilTriggerKeys) add(id);
        for (const auto& entry : macros::keys()) add(entry.id);
        layout->addWidget(list, 1);
        auto* note = new QLabel(QStringLiteral("最多选择 %1 个按键").arg(limit_));
        layout->addWidget(note);
        auto* actions = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        actions->addButton(QStringLiteral("清空"), QDialogButtonBox::ResetRole);
        layout->addWidget(actions);
        connect(filter, &QLineEdit::textChanged, &dialog, [list](const QString& query) {
            for (int row = 0; row < list->count(); ++row) {
                auto* item = list->item(row);
                item->setHidden(!item->text().contains(query, Qt::CaseInsensitive) &&
                    !item->data(Qt::UserRole).toString().contains(query, Qt::CaseInsensitive));
            }
        });
        connect(actions, &QDialogButtonBox::clicked, &dialog, [list, actions](QAbstractButton* clicked) {
            if (actions->buttonRole(clicked) == QDialogButtonBox::ResetRole)
                for (int row = 0; row < list->count(); ++row) list->item(row)->setCheckState(Qt::Unchecked);
        });
        connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(actions, &QDialogButtonBox::accepted, &dialog, [&] {
            std::vector<std::string> selected;
            for (int row = 0; row < list->count(); ++row) {
                const auto* item = list->item(row);
                if (item->checkState() == Qt::Checked) selected.push_back(item->data(Qt::UserRole).toString().toStdString());
            }
            if (int(selected.size()) > limit_) return;
            values_ = std::move(selected);
            updateLabel();
            dialog.accept();
        });
        dialog.resize(380, 460);
        dialog.exec();
    }

    QString title_;
    std::vector<std::string> values_;
    int limit_;
};

QComboBox* triggerMode(bool allKeys) {
    auto* picker = new QComboBox;
    picker->addItems({QStringLiteral("任一按住"), QStringLiteral("全部按住")});
    picker->setCurrentIndex(allKeys ? 1 : 0);
    return picker;
}

std::optional<std::vector<BallisticStep>> adjustBallisticSteps(QWidget* parent, const std::vector<BallisticStep>& steps) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("整体调整弹道"));
    auto* layout = new QVBoxLayout(&dialog);
    auto addFactor = [&](const QString& label, const char* object, double minimum) {
        auto* percent = new QDoubleSpinBox;
        percent->setObjectName(object);
        percent->setRange(minimum, 500);
        percent->setDecimals(1);
        percent->setSingleStep(5);
        percent->setSuffix(QStringLiteral(" %"));
        percent->setValue(100);
        layout->addWidget(FormKit::fieldRow(label, percent));
        return percent;
    };
    auto* xFactor = addFactor(QStringLiteral("水平位移"), "ballisticScaleX", -500);
    auto* yFactor = addFactor(QStringLiteral("垂直位移"), "ballisticScaleY", -500);
    auto* timeFactor = addFactor(QStringLiteral("总时长"), "ballisticScaleTime", 1);
    auto* hint = new QLabel(QStringLiteral("位移填负值可翻转对应轴。"));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    actions->button(QDialogButtonBox::Ok)->setText(QStringLiteral("应用"));
    actions->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    layout->addWidget(actions);
    std::vector<BallisticStep> scaled;
    QObject::connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(actions, &QDialogButtonBox::accepted, &dialog, [&] {
        const double sx = xFactor->value() / 100;
        const double sy = yFactor->value() / 100;
        const double st = timeFactor->value() / 100;
        scaled.clear();
        scaled.reserve(steps.size());
        int elapsed = 0, x = 0, y = 0;
        int previousTime = 0, previousX = 0, previousY = 0;
        for (const auto& step : steps) {
            elapsed += step.waitMs;
            x += step.dx;
            y += step.dy;
            const int time = qRound(st * elapsed);
            const int scaledX = qRound(sx * x);
            const int scaledY = qRound(sy * y);
            const BallisticStep result{time - previousTime, scaledX - previousX, scaledY - previousY};
            if (!runtime::ballistics::validStep(result) || time > runtime::ballistics::maxDurationMs) {
                hint->setText(QStringLiteral("调整后超出分段或总时长范围，请减小比例。"));
                return;
            }
            scaled.push_back(result);
            previousTime = time;
            previousX = scaledX;
            previousY = scaledY;
        }
        dialog.accept();
    });
    dialog.resize(385, 200);
    if (dialog.exec() != QDialog::Accepted) return std::nullopt;
    return scaled;
}

std::vector<BallisticStep> editSteps(QWidget* parent, QString& name, const std::vector<BallisticStep>& existing) {
    using CellRow = std::array<QString, 3>;
    using Draft = std::vector<CellRow>;

    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("编辑弹道"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* title = new QLineEdit(name);
    title->setObjectName("ballisticPlanName");
    title->setMaxLength(64);
    layout->addWidget(FormKit::fieldRow(QStringLiteral("名称"), title));

    auto* splitter = new QSplitter(Qt::Horizontal);
    splitter->setChildrenCollapsible(false);
    layout->addWidget(splitter, 1);
    auto* left = new QWidget;
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    auto* plotTools = new QHBoxLayout;
    auto* mode = new QTabBar;
    mode->setObjectName("ballisticPlotMode");
    mode->setExpanding(false);
    mode->addTab(QStringLiteral("位移轨迹"));
    mode->addTab(QStringLiteral("X/Y 时序"));
    plotTools->addWidget(mode);
    plotTools->addStretch();
    auto* refit = new QPushButton(QStringLiteral("适应视图"));
    refit->setObjectName("fitBallisticPlot");
    plotTools->addWidget(refit);
    leftLayout->addLayout(plotTools);
    auto* graph = new BallisticPlot;
    leftLayout->addWidget(graph, 1);
    auto* graphHelp = new QLabel(QStringLiteral("拖线改局部轨迹 · 选中节点精调 · 滚轮缩放 · 中键平移"));
    graphHelp->setWordWrap(true);
    leftLayout->addWidget(graphHelp);
    splitter->addWidget(left);

    auto* right = new QWidget;
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    auto* segmentTools = new QHBoxLayout;
    auto* plus = new QPushButton(QStringLiteral("插入分段"));
    plus->setObjectName("insertBallisticStep");
    auto* minus = new QPushButton(QStringLiteral("删除"));
    auto* up = new QPushButton(QStringLiteral("上移"));
    auto* down = new QPushButton(QStringLiteral("下移"));
    for (auto* button : {plus, minus, up, down}) segmentTools->addWidget(button);
    rightLayout->addLayout(segmentTools);
    auto* table = new QTableWidget(0, 3);
    table->setObjectName("ballisticStepTable");
    table->setMinimumWidth(286);
    table->setHorizontalHeaderLabels({QStringLiteral("等待（毫秒）"), QStringLiteral("相对 X"), QStringLiteral("相对 Y")});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::ContiguousSelection);
    table->setAlternatingRowColors(true);
    rightLayout->addWidget(table, 1);
    auto* summary = new QLabel;
    summary->setObjectName("ballisticEditSummary");
    summary->setWordWrap(true);
    rightLayout->addWidget(summary);
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    splitter->setSizes({550, 345});

    auto* hint = new QLabel;
    hint->setWordWrap(true);
    hint->setMinimumHeight(hint->fontMetrics().height());
    layout->addWidget(hint);
    auto* footer = new QHBoxLayout;
    auto* undo = new QPushButton(QStringLiteral("撤销"));
    undo->setObjectName("undoBallisticEdit");
    undo->setShortcut(QKeySequence::Undo);
    auto* redo = new QPushButton(QStringLiteral("重做"));
    redo->setObjectName("redoBallisticEdit");
    redo->setShortcut(QKeySequence::Redo);
    auto* scale = new QPushButton(QStringLiteral("整体调整…"));
    scale->setObjectName("scaleBallisticSteps");
    auto* find = new QPushButton(QStringLiteral("找弹道…"));
    find->setObjectName("fitBallisticDraft");
    for (auto* button : {undo, redo, scale, find}) footer->addWidget(button);
    footer->addStretch();
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    actions->button(QDialogButtonBox::Save)->setText(QStringLiteral("保存"));
    actions->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    footer->addWidget(actions);
    layout->addLayout(footer);

    auto cells = [](const BallisticStep& step) -> CellRow {
        return {QString::number(step.waitMs), QString::number(step.dx), QString::number(step.dy)};
    };
    auto take = [table] {
        Draft draft(table->rowCount());
        for (int row = 0; row < table->rowCount(); ++row)
            for (int column = 0; column < 3; ++column)
                if (const auto* item = table->item(row, column)) draft[row][column] = item->text();
        return draft;
    };
    auto writeRow = [table](int row, const CellRow& values) {
        for (int column = 0; column < 3; ++column) {
            if (auto* item = table->item(row, column)) item->setText(values[column]);
            else table->setItem(row, column, new QTableWidgetItem(values[column]));
        }
    };
    auto replace = [table, writeRow](const Draft& state) {
        const QSignalBlocker blocked(table);
        const int current = table->currentRow();
        table->setRowCount(int(state.size()));
        for (int row = 0; row < int(state.size()); ++row) writeRow(row, state[row]);
        if (!state.empty()) table->setCurrentCell(std::clamp(current, 0, int(state.size()) - 1), 0);
    };
    Draft initial;
    for (const auto& step : existing) initial.push_back(cells(step));
    if (initial.empty()) initial.push_back(cells({}));
    replace(initial);

    std::vector<Draft> history{std::move(initial)};
    size_t position = 0;
    auto updateUndo = [&] {
        undo->setEnabled(position > 0);
        redo->setEnabled(position + 1 < history.size());
    };
    auto record = [&] {
        auto state = take();
        if (state == history[position]) return;
        history.resize(position + 1);
        history.push_back(std::move(state));
        if (history.size() > 48) history.erase(history.begin());
        position = history.size() - 1;
        updateUndo();
    };
    auto read = [&take](QString& error) -> std::optional<std::vector<BallisticStep>> {
        const auto draft = take();
        std::vector<BallisticStep> steps;
        steps.reserve(draft.size());
        int total = 0;
        for (size_t row = 0; row < draft.size(); ++row) {
            bool waitOk, xOk, yOk;
            const auto& field = draft[row];
            const BallisticStep step{field[0].toInt(&waitOk), field[1].toInt(&xOk), field[2].toInt(&yOk)};
            if (!waitOk || !xOk || !yOk || !runtime::ballistics::validStep(step)) {
                error = QStringLiteral("第 %1 段超出范围。等待 0–60000 ms，X/Y 为 −2048 到 2048 的整数。").arg(row + 1);
                return std::nullopt;
            }
            total += step.waitMs;
            steps.push_back(step);
        }
        if (total > runtime::ballistics::maxDurationMs || steps.size() > runtime::ballistics::maxSteps) {
            error = QStringLiteral("弹道最多 4096 段、180 秒。");
            return std::nullopt;
        }
        return steps;
    };

    std::vector<BallisticStep> visibleSteps;
    auto showSelection = [&] {
        const int row = table->currentRow();
        graph->setSelectedRow(row);
        const auto end = std::clamp(row + 1, 0, int(visibleSteps.size()));
        const auto sumTime = [](int time, const BallisticStep& step) { return time + step.waitMs; };
        const int elapsed = std::accumulate(visibleSteps.begin(), visibleSteps.begin() + end, 0, sumTime);
        const int duration = std::accumulate(visibleSteps.begin(), visibleSteps.end(), 0, sumTime);
        summary->setText(end > 0
            ? QStringLiteral("第 %1 段 · %2 / %3 ms").arg(end).arg(elapsed).arg(duration)
            : QStringLiteral("%1 段 · %2 ms").arg(visibleSteps.size()).arg(duration));
    };
    auto refresh = [&] {
        QString error;
        auto steps = read(error);
        visibleSteps = steps ? std::move(*steps) : std::vector<BallisticStep>{};
        graph->setSteps(visibleSteps);
        hint->setText(error);
        showSelection();
    };
    auto finishEdit = [&] {
        record();
        refresh();
    };

    QObject::connect(mode, &QTabBar::currentChanged, &dialog, [&, refit](int selected) {
        graph->setTimeView(selected == 1);
        refit->setEnabled(selected == 0);
        graphHelp->setText(selected == 1 ? QStringLiteral("点击时序选择分段 · 曲线显示累计位移")
                                        : QStringLiteral("拖线改局部轨迹 · 选中节点精调 · 滚轮缩放 · 中键平移"));
    });
    QObject::connect(refit, &QPushButton::clicked, graph, &BallisticPlot::resetView);
    QObject::connect(table, &QTableWidget::currentCellChanged, &dialog, showSelection);
    QObject::connect(table, &QTableWidget::itemChanged, &dialog, finishEdit);
    graph->selectRow = [table](int row) {
        table->setCurrentCell(row, 0);
        if (auto* item = table->item(row, 0)) table->scrollToItem(item);
    };
    graph->movePoint = [&](int row, QPoint nextPoint) {
        if (row < 0 || row >= int(visibleSteps.size())) return;
        const auto& current = visibleSteps[row];
        const auto previousPoint = std::accumulate(visibleSteps.begin(), visibleSteps.begin() + row, QPoint{},
            [](const QPoint& sum, const BallisticStep& step) { return sum + QPoint(step.dx, step.dy); });
        const auto currentDelta = QPoint(current.dx, current.dy);
        const auto currentPoint = previousPoint + currentDelta;
        auto movement = nextPoint - currentPoint;
        const bool hasNext = row + 1 < int(visibleSteps.size());
        const auto following = hasNext ? visibleSteps[row + 1] : BallisticStep{};
        const auto limited = [hasNext](int value, int current, int next) {
            int lo = -2048 - current, hi = 2048 - current;
            if (hasNext) {
                lo = std::max(lo, next - 2048);
                hi = std::min(hi, next + 2048);
            }
            return std::clamp(value, lo, hi);
        };
        movement.setX(limited(movement.x(), current.dx, following.dx));
        movement.setY(limited(movement.y(), current.dy, following.dy));
        if (movement.isNull()) return;
        {
            const QSignalBlocker blocked(table);
            writeRow(row, cells({current.waitMs, current.dx + movement.x(), current.dy + movement.y()}));
            if (hasNext)
                writeRow(row + 1, cells({following.waitMs, following.dx - movement.x(), following.dy - movement.y()}));
        }
        refresh();
    };
    graph->finishMove = record;
    graph->moveCurve = [&](int row, const std::vector<QPoint>& targets) {
        if (row < 0 || row+targets.size() > visibleSteps.size() || targets.empty()) return;
        const auto sum = [](const QPoint& point, const BallisticStep& step) {
            return point + QPoint(step.dx, step.dy);
        };
        QPoint previous = std::accumulate(visibleSteps.begin(), visibleSteps.begin()+row, QPoint{}, sum);
        const auto first = visibleSteps.begin()+row;
        const auto last = first+targets.size();
        std::vector<BallisticStep> updated;
        updated.reserve(targets.size()+1);
        for (size_t i = 0; i < targets.size(); ++i) {
            const auto delta = targets[i]-previous;
            updated.push_back({first[i].waitMs, delta.x(), delta.y()});
            previous = targets[i];
        }
        if (last != visibleSteps.end()) {
            const auto fixed = std::accumulate(visibleSteps.begin(), last+1, QPoint{}, sum);
            const auto delta = fixed-previous;
            updated.push_back({last->waitMs, delta.x(), delta.y()});
        }
        if (!std::all_of(updated.begin(), updated.end(), runtime::ballistics::validStep)) {
            hint->setText(QStringLiteral("已到分段位移上限，可缩小拖动范围。"));
            return;
        }
        {
            const QSignalBlocker blocked(table);
            for (size_t i = 0; i < updated.size(); ++i) writeRow(row+int(i), cells(updated[i]));
        }
        refresh();
    };

    QObject::connect(plus, &QPushButton::clicked, &dialog, [&] {
        if (size_t(table->rowCount()) >= runtime::ballistics::maxSteps) return;
        const int row = table->currentRow() < 0 ? table->rowCount() : table->currentRow() + 1;
        {
            const QSignalBlocker blocked(table);
            table->insertRow(row);
            writeRow(row, cells({}));
            table->setCurrentCell(row, 0);
        }
        finishEdit();
    });
    QObject::connect(minus, &QPushButton::clicked, &dialog, [&] {
        {
            const QSignalBlocker blocked(table);
            const auto ranges = table->selectedRanges();
            for (auto it = ranges.rbegin(); it != ranges.rend(); ++it)
                for (int row = it->bottomRow(); row >= it->topRow(); --row) table->removeRow(row);
        }
        finishEdit();
    });
    auto move = [&](int direction) {
        const int from = table->currentRow(), to = from + direction;
        if (from < 0 || to < 0 || to >= table->rowCount()) return;
        auto state = take();
        std::swap(state[from], state[to]);
        replace(state);
        table->setCurrentCell(to, 0);
        finishEdit();
    };
    QObject::connect(up, &QPushButton::clicked, &dialog, [move] { move(-1); });
    QObject::connect(down, &QPushButton::clicked, &dialog, [move] { move(1); });
    QObject::connect(undo, &QPushButton::clicked, &dialog, [&] {
        if (position == 0) return;
        replace(history[--position]);
        updateUndo();
        refresh();
    });
    QObject::connect(redo, &QPushButton::clicked, &dialog, [&] {
        if (position + 1 >= history.size()) return;
        replace(history[++position]);
        updateUndo();
        refresh();
    });

    QObject::connect(scale, &QPushButton::clicked, &dialog, [&] {
        QString error;
        const auto steps = read(error);
        if (!steps || steps->empty()) {
            hint->setText(error.isEmpty() ? QStringLiteral("请先添加弹道分段。") : error);
            return;
        }
        auto adjusted = adjustBallisticSteps(&dialog, *steps);
        if (!adjusted) return;
        Draft state;
        for (const auto& step : *adjusted) state.push_back(cells(step));
        replace(state);
        finishEdit();
        graph->resetView();
    });
    QObject::connect(find, &QPushButton::clicked, &dialog, [&] {
        const auto calculated = traceBallisticImages(&dialog);
        if (!calculated) return;
        Draft state;
        for (const auto& step : *calculated) state.push_back(cells(step));
        replace(state);
        finishEdit();
        graph->resetView();
        hint->setText(QStringLiteral("已载入手动描点结果，请预览后保存。"));
    });

    QObject::connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    std::vector<BallisticStep> steps;
    QObject::connect(actions, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto newName = title->text().simplified();
        if (newName.isEmpty()) {
            hint->setText(QStringLiteral("请填写弹道名称。"));
            return;
        }
        QString error;
        auto draft = read(error);
        if (!draft || !runtime::ballistics::valid(*draft)) {
            hint->setText(error.isEmpty() ? QStringLiteral("请至少保留一段有位移的动作。") : error);
            return;
        }
        steps = std::move(*draft);
        name = newName;
        dialog.accept();
    });
    updateUndo();
    refresh();
    dialog.resize(950, 590);
    const bool accepted = dialog.exec() == QDialog::Accepted;
    table->blockSignals(true);
    return accepted ? std::move(steps) : std::vector<BallisticStep>{};
}
}

AimpointRecoilPage::AimpointRecoilPage(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* controls = new QHBoxLayout;
    enabled_ = new QCheckBox(QStringLiteral("启用弹道压枪"));
    enabled_->setObjectName("ballisticEnabled");
    controls->addWidget(enabled_);
    requireAim_ = new QCheckBox(QStringLiteral("触发瞄准开始压枪"));
    requireAim_->setObjectName("ballisticRequireAim");
    requireAim_->setToolTip(QStringLiteral("勾选后，在满足弹道热键与触发键的基础上，还需瞄准控制器已锁定并触发瞄准目标后才开始播放弹道压枪；未触发瞄准时不压枪，目标丢失或松键后自动复位停止。"));
    controls->addWidget(requireAim_);
    controls->addStretch();
    auto* liveFit = new QPushButton(QStringLiteral("闭环找弹道…"));
    liveFit->setObjectName("liveClosedLoopBallistic");
    liveFit->setProperty("class", "primary");
    controls->addWidget(liveFit);
    auto* quickSeg = new QPushButton(QStringLiteral("分段调弹道…"));
    quickSeg->setObjectName("quickSegmentBallistic");
    controls->addWidget(quickSeg);
    auto* find = new QPushButton(QStringLiteral("图片描点…"));
    find->setObjectName("fitBallisticPlan");
    controls->addWidget(find);
    auto* global = new QPushButton(QStringLiteral("默认触发键与智能联动…"));
    global->setObjectName("ballisticGlobalSettings");
    controls->addWidget(global);
    layout->addLayout(controls);
    hotkeys_ = new QComboBox;
    hotkeys_->setObjectName("ballisticHotkey");
    hotkeys_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    hotkeys_->setMinimumContentsLength(16);
    layout->addWidget(FormKit::fieldRow(QStringLiteral("瞄准热键"), hotkeys_));

    search_ = new QLineEdit;
    search_->setObjectName("ballisticSearch");
    search_->setClearButtonEnabled(true);
    search_->setPlaceholderText(QStringLiteral("搜索弹道名称、枪名或倍率"));
    layout->addWidget(search_);
    plans_ = new QTableWidget(0, 4);
    plans_->setObjectName("ballisticPlans");
    plans_->setMinimumHeight(240);
    plans_->setHorizontalHeaderLabels({QStringLiteral("激活"), QStringLiteral("弹道方案"),
        QStringLiteral("触发键"), QStringLiteral("智能联动")});
    plans_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    plans_->setSelectionBehavior(QAbstractItemView::SelectRows);
    plans_->setSelectionMode(QAbstractItemView::SingleSelection);
    plans_->setAlternatingRowColors(true);
    plans_->verticalHeader()->hide();
    auto* header = plans_->horizontalHeader();
    header->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(1, QHeaderView::Stretch);
    header->setSectionResizeMode(2, QHeaderView::Fixed);
    header->resizeSection(2, 128);
    header->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    layout->addWidget(plans_, 1);

    summary_ = new QLabel;
    summary_->setWordWrap(true);
    layout->addWidget(summary_);
    auto* actions = new QHBoxLayout;
    auto* create = new QPushButton(QStringLiteral("新建"));
    create->setObjectName("newBallisticPlan");
    auto* import = new QPushButton(QStringLiteral("导入"));
    import->setObjectName("importBallisticPlans");
    binding_ = new QPushButton(QStringLiteral("触发与联动…"));
    binding_->setObjectName("ballisticBindingSettings");
    edit_ = new QPushButton;
    edit_->setObjectName("editBallisticPlan");
    copy_ = new QPushButton(QStringLiteral("复制分段"));
    copy_->setObjectName("copyBallisticSteps");
    auto* paste = new QPushButton(QStringLiteral("粘贴分段"));
    paste->setObjectName("pasteBallisticSteps");
    remove_ = new QPushButton(QStringLiteral("删除"));
    for (auto* button : {create, import, binding_, edit_, copy_, paste, remove_})
        actions->addWidget(button);
    layout->addLayout(actions);

    connect(enabled_, &QCheckBox::toggled, this, [this](bool checked) {
        {
            std::lock_guard lock(configMutex);
            config.recoil_global_enabled = checked;
        }
        ConfigBridge::instance().markDirty();
    });
    connect(requireAim_, &QCheckBox::toggled, this, [this](bool checked) {
        {
            std::lock_guard lock(configMutex);
            config.recoil_require_aim_trigger = checked;
        }
        ConfigBridge::instance().markDirty();
    });
    connect(hotkeys_, &QComboBox::currentIndexChanged, this, [this] { refreshPlans(true); });
    connect(search_, &QLineEdit::textChanged, this, &AimpointRecoilPage::filterPlans);
    connect(plans_, &QTableWidget::currentCellChanged, this, &AimpointRecoilPage::updateSelection);
    connect(plans_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (item->column() != 0) return;
        const auto id = item->data(Qt::UserRole).toString().toStdString();
        {
            std::lock_guard lock(configMutex);
            auto* hotkey = currentHotkey();
            if (!hotkey || !bloody_library::find(config, id)) return;
            if (item->checkState() == Qt::Checked) {
                hotkey->ballistic_plan = id;
                const QSignalBlocker blocker(plans_);
                for (int row = 0; row < plans_->rowCount(); ++row)
                    if (row != item->row()) plans_->item(row, 0)->setCheckState(Qt::Unchecked);
            } else if (hotkey->ballistic_plan == id) {
                hotkey->ballistic_plan.clear();
            }
        }
        updateSelection();
        ConfigBridge::instance().markDirty();
    });
    connect(plans_, &QTableWidget::cellDoubleClicked, this, [this](int row, int column) {
        if (column == 0) return;
        plans_->setCurrentCell(row, column);
        if (column == 1) editPlan(currentId());
        else editBinding();
    });
    connect(global, &QPushButton::clicked, this, &AimpointRecoilPage::editGlobal);
    connect(liveFit, &QPushButton::clicked, this, [this] {
        std::array<double, 3> ffX{0.91, 0.91, 0.91}, ffY{0.91, 0.91, 0.91};
        std::vector<BallisticStep> baseSteps;
        std::string activePlanId;
        QString initName = QStringLiteral("闭环弹道");
        {
            std::lock_guard lock(configMutex);
            if (auto* hk = currentHotkey()) {
                ffX = {hk->recovered_pid.motionPixelsPerCountX,
                       hk->recovered_secondary_pid.motionPixelsPerCountX,
                       hk->recovered_scope_pid.motionPixelsPerCountX};
                ffY = {hk->recovered_pid.motionPixelsPerCountY,
                       hk->recovered_secondary_pid.motionPixelsPerCountY,
                       hk->recovered_scope_pid.motionPixelsPerCountY};
                activePlanId = hk->ballistic_plan;
            }
            const auto id = activePlanId.empty() ? currentId() : activePlanId;
            if (const auto* prof = bloody_library::find(config, id)) {
                baseSteps = prof->steps;
                if (!prof->name.empty()) initName = QString::fromStdString(prof->name);
            }
        }

        QDialog dialog(this);
        CpuFrameDemandGuard liveFrameGuard(true);
        dialog.setWindowTitle(QStringLiteral("闭环自动找弹道（多区块边缘光流 + FF 换算）"));
        auto* root = new QVBoxLayout(&dialog);

        auto* row1 = new QHBoxLayout;
        auto* nameEdit = new QLineEdit(initName);
        nameEdit->setPlaceholderText(QStringLiteral("弹道方案名称"));
        auto* modeCombo = new QComboBox;
        modeCombo->addItems({
            QStringLiteral("第 1 步：录初版（取样期间暂停压枪）"),
            QStringLiteral("第 2 步：闭环精修（开压枪再打一梭子补残余漂移）"),
            QStringLiteral("快速适配：1 梭子适配新倍镜 / 新改枪码（自动缩放 + 局部补差）")
        });
        if (!baseSteps.empty()) modeCombo->setCurrentIndex(1);
        row1->addWidget(new QLabel(QStringLiteral("名称")));
        row1->addWidget(nameEdit, 1);
        row1->addWidget(new QLabel(QStringLiteral("模式")));
        row1->addWidget(modeCombo, 1);
        root->addLayout(row1);

        auto* row2 = new QHBoxLayout;
        auto* bankCombo = new QComboBox;
        bankCombo->addItems({
            QStringLiteral("默认档 FF (%1 / %2 px/c)").arg(ffX[0], 0, 'f', 2).arg(ffY[0], 0, 'f', 2),
            QStringLiteral("第二套 FF (%1 / %2 px/c)").arg(ffX[1], 0, 'f', 2).arg(ffY[1], 0, 'f', 2),
            QStringLiteral("开镜档 FF (%1 / %2 px/c)").arg(ffX[2], 0, 'f', 2).arg(ffY[2], 0, 'f', 2)
        });
        auto* fireCombo = new QComboBox;
        for (const auto& k : runtime::recoilTriggerKeys) fireCombo->addItem(keyLabel(k), QString::fromStdString(k));
        auto* dampSpin = new QSpinBox;
        dampSpin->setRange(15, 85); dampSpin->setValue(50); dampSpin->setSingleStep(5); dampSpin->setSuffix(QStringLiteral(" %"));
        dampSpin->setToolTip(QStringLiteral("每轮闭环精修叠加的残差比例。每次应用精修后会自动温和衰减（50%→35%→25%→20%），防止多轮精校震荡发散。"));
        auto* stepSpin = new QSpinBox;
        stepSpin->setRange(1, 100); stepSpin->setValue(10); stepSpin->setSingleStep(1); stepSpin->setSuffix(QStringLiteral(" ms"));
        auto* invertCheck = new QCheckBox(QStringLiteral("方向取反 (-X/-Y)"));
        invertCheck->setToolTip(QStringLiteral("若初版录出的总偏移 Y 为负（曲线往上走），勾选此项即可将所有模式的光流位移取反，生成正常下压弹道。"));
        row2->addWidget(new QLabel(QStringLiteral("换算")));
        row2->addWidget(bankCombo);
        row2->addWidget(new QLabel(QStringLiteral("开火键")));
        row2->addWidget(fireCombo);
        row2->addWidget(new QLabel(QStringLiteral("补差阻尼")));
        row2->addWidget(dampSpin);
        row2->addWidget(new QLabel(QStringLiteral("步长")));
        row2->addWidget(stepSpin);
        row2->addWidget(invertCheck);
        root->addLayout(row2);

        auto* ffWarnLbl = new QLabel;
        ffWarnLbl->setWordWrap(true);
        ffWarnLbl->setStyleSheet(QStringLiteral("color:#E6B450; font-size:12px;"));
        auto updateFfWarn = [=] {
            const int b = bankCombo->currentIndex();
            const bool isDefaultFf = (b >= 0 && b < 3) &&
                std::abs(ffX[b] - 0.91) < 1e-3 && std::abs(ffY[b] - 0.91) < 1e-3;
            ffWarnLbl->setText(isDefaultFf
                ? QStringLiteral("提示：当前档位仍为默认换算 0.91 px/c（未校准），若与游戏灵敏度/分辨率不匹配会导致压枪幅度系统性偏差，建议先完成前馈换算标定。")
                : QStringLiteral("当前换算来源：热键「%1」已保存值（X=%2 / Y=%3 px/c）。").arg(bankCombo->currentText().section(' ', 0, 0)).arg(ffX[b], 0, 'f', 2).arg(ffY[b], 0, 'f', 2));
            ffWarnLbl->setStyleSheet(isDefaultFf
                ? QStringLiteral("color:#E6B450; font-size:12px;")
                : QStringLiteral("color:#ABA697; font-size:12px;"));
        };
        updateFfWarn();
        connect(bankCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, [updateFfWarn](int) { updateFfWarn(); });
        root->addWidget(ffWarnLbl);

        auto* statusLbl = new QLabel(QStringLiteral("说明：本工具通过开火期间的背景位移估计压枪补偿并闭环补差（请保持人物静止、对准有清晰纹理的墙面，不要手动压枪）。短于 140ms 的点按会自动忽略，持续超过 15 秒会自动结束。"));
        statusLbl->setWordWrap(true);
        statusLbl->setProperty("class", "secondary");
        root->addWidget(statusLbl);

        auto* vizRow = new QHBoxLayout;
        auto* previewLbl = new QLabel(QStringLiteral("等待采集画面…\n(4 个绿框为背景位移采样区)"));
        previewLbl->setAlignment(Qt::AlignCenter);
        previewLbl->setFixedSize(290, 290);
        previewLbl->setStyleSheet(QStringLiteral("background:#111318; border:1px solid #353740; border-radius:7px; color:#8A867A; font-size:12px;"));
        auto* plot = new BallisticPlot;
        plot->setMinimumSize(520, 290);
        if (!baseSteps.empty()) plot->setSteps(baseSteps);
        vizRow->addWidget(previewLbl);
        vizRow->addWidget(plot, 1);
        root->addLayout(vizRow, 1);

        auto* foot = new QHBoxLayout;
        auto* startBtn = new QPushButton(QStringLiteral("开始等待开火"));
        startBtn->setProperty("class", "primary");
        auto* stopBtn = new QPushButton(QStringLiteral("停止"));
        stopBtn->setEnabled(false);
        auto* undoBtn = new QPushButton(QStringLiteral("撤销上一步"));
        undoBtn->setEnabled(false);
        auto* flipNowBtn = new QPushButton(QStringLiteral("翻转当前曲线"));
        flipNowBtn->setEnabled(false);
        flipNowBtn->setToolTip(QStringLiteral("将当前预览曲线的 X/Y 全部取反（把往上抬的负 Y 曲线直接翻成正常下压曲线）。"));
        auto* applyRefineBtn = new QPushButton(QStringLiteral("应用并切到闭环精修"));
        applyRefineBtn->setEnabled(false);
        auto* saveAsBtn = new QPushButton(QStringLiteral("另存为新方案"));
        saveAsBtn->setEnabled(false);
        auto* saveBtn = new QPushButton(QStringLiteral("保存并关闭"));
        saveBtn->setEnabled(false);
        auto* cancelBtn = new QPushButton(QStringLiteral("取消"));
        foot->addWidget(startBtn);
        foot->addWidget(stopBtn);
        foot->addWidget(undoBtn);
        foot->addWidget(flipNowBtn);
        foot->addStretch();
        foot->addWidget(applyRefineBtn);
        foot->addWidget(saveAsBtn);
        foot->addWidget(saveBtn);
        foot->addWidget(cancelBtn);
        root->addLayout(foot);

        runtime::ballistics::MultiRegionShiftTracker tracker;
        std::vector<runtime::ballistics::FrameShiftSample> samples;
        std::vector<BallisticStep> resultSteps;
        struct HistoryEntry { std::vector<BallisticStep> steps; double bestRms = 0.0; };
        std::vector<HistoryEntry> history;
        int refinePass = 0;
        int lastFrameW = 0, lastFrameH = 0;
        double bestResidualRms = 0.0;
        double pendingResidualRms = 0.0;
        bool armed = false, recording = false;
        uint64_t lastVer = 0;
        QElapsedTimer clock;
        auto* poll = new QTimer(&dialog);
        poll->setTimerType(Qt::PreciseTimer);
        poll->setInterval(2);

        uint64_t lastPreviewVer = 0;
        auto* previewTimer = new QTimer(&dialog);
        previewTimer->setInterval(55);
        connect(previewTimer, &QTimer::timeout, &dialog, [&] {
            const uint64_t ver = latestFrameVersion.load(std::memory_order_acquire);
            if (ver == 0 || ver == lastPreviewVer) return;
            cv::Mat snap;
            {
                std::lock_guard flock(frameMutex);
                if (!latestFrame.empty()) snap = latestFrame.clone();
            }
            if (snap.empty()) return;
            lastPreviewVer = ver;
            lastFrameW = snap.cols;
            lastFrameH = snap.rows;
            cv::Mat rgb;
            if (snap.channels() == 3) cv::cvtColor(snap, rgb, cv::COLOR_BGR2RGB);
            else if (snap.channels() == 4) cv::cvtColor(snap, rgb, cv::COLOR_BGRA2RGB);
            else if (snap.channels() == 1) cv::cvtColor(snap, rgb, cv::COLOR_GRAY2RGB);
            else return;
            QImage img(rgb.data, rgb.cols, rgb.rows, int(rgb.step), QImage::Format_RGB888);
            QPixmap pix = QPixmap::fromImage(img.scaled(286, 286, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            QPainter p(&pix);
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(QPen(QColor(74, 222, 128, 215), 1.4));
            const auto rois = runtime::ballistics::MultiRegionShiftTracker::makeRois(pix.width(), pix.height());
            for (const auto& r : rois) p.drawRect(r.x, r.y, r.width, r.height);
            p.setPen(QColor(226, 232, 240));
            p.setFont(QFont(dialog.font().family(), 8));
            p.drawText(QRect(6, 4, pix.width() - 12, 18), Qt::AlignLeft | Qt::AlignVCenter,
                       QStringLiteral("%1×%2 · 4 绿框采样区").arg(snap.cols).arg(snap.rows));
            p.end();
            previewLbl->setPixmap(pix);
        });
        previewTimer->start();

        auto stopSampling = [&](bool resetSuspend = true) {
            poll->stop();
            armed = false;
            recording = false;
            if (resetSuspend) runtime::ballistics::g_suspendBallisticForLiveFit.store(false, std::memory_order_release);
            startBtn->setEnabled(true);
            stopBtn->setEnabled(false);
            modeCombo->setEnabled(true);
        };

        auto finishRecording = [&] {
            stopSampling(true);
            statusLbl->setStyleSheet(QString());
            if (samples.size() < 4) {
                statusLbl->setText(QStringLiteral("有效采集帧数不足（请确认采集画面正在运行，且按住开火键持续至少 0.2 秒）。"));
                return;
            }
            std::vector<runtime::ballistics::FrameShiftSample> evalSamples = samples;
            if (invertCheck->isChecked()) {
                for (auto& s : evalSamples) {
                    s.dxPx = -s.dxPx;
                    s.dyPx = -s.dyPx;
                }
            }
            const int b = bankCombo->currentIndex();
            const int modeIdx = modeCombo->currentIndex();
            const bool isRefine = modeIdx == 1 && !baseSteps.empty();
            const bool isQuickAdapt = modeIdx == 2 && !baseSteps.empty();
            const auto summary = isQuickAdapt
                ? runtime::ballistics::quickAdaptSteps(baseSteps, evalSamples, ffX[b], ffY[b], dampSpin->value() / 100.0, stepSpin->value())
                : isRefine
                    ? runtime::ballistics::refineClosedLoopSteps(baseSteps, evalSamples, ffX[b], ffY[b], dampSpin->value() / 100.0, stepSpin->value())
                    : runtime::ballistics::buildOpenLoopSteps(evalSamples, ffX[b], ffY[b], stepSpin->value());
            const QString qualityInfo = QStringLiteral("有效率 %1%（%2/%3 帧，最长连续缺帧 %4，中位响应 %5，画面 %6×%7）")
                .arg(summary.validRatio * 100.0, 0, 'f', 0)
                .arg(summary.validFrames).arg(std::max(0, summary.totalFrames - 1))
                .arg(summary.maxConsecutiveInvalid).arg(summary.medianResponse, 0, 'f', 2)
                .arg(lastFrameW).arg(lastFrameH);
            if (!summary.qualityOk || summary.steps.empty()) {
                applyRefineBtn->setEnabled(false);
                flipNowBtn->setEnabled(false);
                const QString reason = summary.rejectReason.empty()
                    ? QStringLiteral("未检测到有效位移，请对准有纹理/边框的静止背景再试。")
                    : QString::fromUtf8(summary.rejectReason.c_str());
                statusLbl->setText(QStringLiteral("本次采样已拒收：%1（%2）。原曲线未改动。").arg(reason, qualityInfo));
                return;
            }
            if (isRefine && runtime::ballistics::isRefinementRegressed(summary.residualRmsCounts, bestResidualRms)) {
                applyRefineBtn->setEnabled(false);
                statusLbl->setText(QStringLiteral("本轮闭环精修已自动拦截：残余漂移 RMS=%1 counts 劣于上一轮最优（%2 counts），可能是站姿/移动/视角不一致导致。已保留上一轮最优曲线，请重新稳定测一轮。（%3）")
                    .arg(summary.residualRmsCounts, 0, 'f', 1).arg(bestResidualRms, 0, 'f', 1).arg(qualityInfo));
                return;
            }
            resultSteps = summary.steps;
            pendingResidualRms = isRefine ? summary.residualRmsCounts : 0.0;
            plot->setSteps(resultSteps);
            applyRefineBtn->setEnabled(true);
            flipNowBtn->setEnabled(true);
            saveAsBtn->setEnabled(true);
            saveBtn->setEnabled(true);
            QString extra;
            const bool invertedOpenLoop = (!isRefine && !isQuickAdapt && summary.totalShiftY < -10.0);
            if (invertedOpenLoop) {
                statusLbl->setStyleSheet(QStringLiteral("color:#ff8a65; font-weight:600;"));
                extra = QStringLiteral(" · ⚠ 检测到初版总偏移 Y 为负（曲线向上走，直接保存会反向抬枪！请点下方「翻转当前曲线」并勾选「方向取反 (-X/-Y)」后再继续精修）");
            } else if (isQuickAdapt) {
                extra = QStringLiteral(" · 自动缩放 X=%1x / Y=%2x + 局部补差（可改名点「另存为新方案」保留原 1 倍镜母版，或点「应用并切到闭环精修」再微调 1 轮）")
                    .arg(summary.fittedScaleX, 0, 'f', 2).arg(summary.fittedScaleY, 0, 'f', 2);
            } else if (isRefine) {
                if (bestResidualRms > 0.0) {
                    const double pct = (bestResidualRms - summary.residualRmsCounts) / bestResidualRms * 100.0;
                    extra = summary.residualRmsCounts <= 6.0
                        ? QStringLiteral(" · 残余漂移 RMS=%1 counts（对比最优 %2，改善 %3%，已收敛建议保存）")
                            .arg(summary.residualRmsCounts, 0, 'f', 1).arg(bestResidualRms, 0, 'f', 1).arg(pct, 0, 'f', 0)
                        : QStringLiteral(" · 残余漂移 RMS=%1 counts（对比最优 %2，变化 %3%）")
                            .arg(summary.residualRmsCounts, 0, 'f', 1).arg(bestResidualRms, 0, 'f', 1).arg(pct, 0, 'f', 0);
                } else {
                    extra = summary.residualRmsCounts <= 6.0
                        ? QStringLiteral(" · 残余漂移 RMS=%1 counts（已基本收敛，建议直接保存）").arg(summary.residualRmsCounts, 0, 'f', 1)
                        : QStringLiteral(" · 残余漂移 RMS=%1 counts（可继续精修）").arg(summary.residualRmsCounts, 0, 'f', 1);
                }
            }
            const QString modeTitle = isQuickAdapt ? QStringLiteral("1 梭子快速适配")
                : isRefine ? QStringLiteral("闭环精修") : QStringLiteral("初版录制");
            statusLbl->setText(QStringLiteral("%1完成：%2，时长 %3 ms，总偏移 X=%4 / Y=%5 counts%6。")
                .arg(modeTitle)
                .arg(qualityInfo)
                .arg(summary.durationMs).arg(summary.totalShiftX, 0, 'f', 1).arg(summary.totalShiftY, 0, 'f', 1).arg(extra));
        };

        connect(poll, &QTimer::timeout, &dialog, [&] {
            if (!armed) return;
            const std::string fKey = fireCombo->currentData().toString().toStdString();
            const bool down = isAllKeysPressed({fKey});
            if (!recording) {
                if (down) {
                    recording = true;
                    tracker.reset();
                    samples.clear();
                    clock.start();
                    lastVer = 0;
                    statusLbl->setText(QStringLiteral("正在录制弹道… 持续按住开火键打完一梭子后松手。"));
                }
                return;
            }
            const uint64_t ver = latestFrameVersion.load(std::memory_order_acquire);
            if (ver != lastVer) {
                cv::Mat frameCopy;
                {
                    std::lock_guard flock(frameMutex);
                    if (!latestFrame.empty()) frameCopy = latestFrame.clone();
                }
                if (!frameCopy.empty()) {
                    lastVer = ver;
                    lastFrameW = frameCopy.cols;
                    lastFrameH = frameCopy.rows;
                    runtime::ballistics::FrameShiftSample sample;
                    if (tracker.tryPushFrame(frameCopy, clock.elapsed(), sample)) {
                        samples.push_back(sample);
                    }
                }
            }
            if (!down) {
                if (clock.elapsed() < 140) {
                    // Ignore accidental tap; stay armed.
                    recording = false;
                    samples.clear();
                    statusLbl->setText(QStringLiteral("已准备就绪：回到游戏按住开火键打完一梭子…"));
                } else {
                    finishRecording();
                }
            } else if (clock.elapsed() > 15000) {
                finishRecording();
            }
        });

        connect(startBtn, &QPushButton::clicked, &dialog, [&] {
            if (modeCombo->currentIndex() != 0 && baseSteps.empty()) {
                statusLbl->setText(QStringLiteral("当前没有基础弹道，请先选「第 1 步：录初版」。"));
                return;
            }
            armed = true;
            recording = false;
            samples.clear();
            // Suspend active recoil ONLY during Step 1 (open-loop); keep it ON during Step 2 & Quick Adapt!
            runtime::ballistics::g_suspendBallisticForLiveFit.store(modeCombo->currentIndex() == 0, std::memory_order_release);
            startBtn->setEnabled(false);
            stopBtn->setEnabled(true);
            modeCombo->setEnabled(false);
            statusLbl->setText(modeCombo->currentIndex() == 0
                ? QStringLiteral("已准备（压枪已临时暂停）：回到游戏按住开火键打完一梭子，松手自动生成初版…")
                : modeCombo->currentIndex() == 2
                    ? QStringLiteral("已准备（当前基准压枪保持开启）：换好新倍镜/新改枪码后，对墙打完 1 梭子，松手自动缩放并补差…")
                    : QStringLiteral("已准备（当前压枪保持开启）：回到游戏按住开火键打完一梭子，松手自动补残余漂移…"));
            poll->start();
        });
        connect(stopBtn, &QPushButton::clicked, &dialog, [&] {
            if (recording && clock.elapsed() >= 140) finishRecording();
            else {
                stopSampling(true);
                statusLbl->setText(QStringLiteral("已停止等待。"));
            }
        });

        auto commitSteps = [&](bool closeAfter, bool saveAsNew = false) {
            if (resultSteps.empty()) return;
            if (!closeAfter && !baseSteps.empty()) {
                history.push_back({baseSteps, bestResidualRms});
                undoBtn->setEnabled(true);
            }
            const std::string profName = nameEdit->text().trimmed().isEmpty()
                ? std::string("闭环弹道") : nameEdit->text().trimmed().toStdString();
            {
                std::lock_guard lock(configMutex);
                auto* hk = currentHotkey();
                size_t customIdx = saveAsNew ? 0 : bloody_library::customId(activePlanId);
                if (customIdx > 0 && customIdx <= config.aimpoint_recoil_profiles.size()) {
                    config.aimpoint_recoil_profiles[customIdx - 1].name = profName;
                    config.aimpoint_recoil_profiles[customIdx - 1].steps = resultSteps;
                } else {
                    AimpointRecoilProfile p;
                    p.name = profName;
                    p.steps = resultSteps;
                    config.aimpoint_recoil_profiles.push_back(std::move(p));
                    activePlanId = "c:" + std::to_string(config.aimpoint_recoil_profiles.size());
                }
                if (hk) {
                    hk->ballistic_plan = activePlanId;
                    setAimSource(*hk, HotkeyAimSource::Ballistic);
                }
                config.recoil_global_enabled = true;
            }
            baseSteps = resultSteps;
            if (pendingResidualRms > 0.0 && (bestResidualRms <= 0.0 || pendingResidualRms < bestResidualRms)) {
                bestResidualRms = pendingResidualRms;
            }
            ConfigBridge::instance().markDirty();
            refresh();
            if (closeAfter) {
                dialog.accept();
            } else {
                const bool wasRefine = modeCombo->currentIndex() == 1;
                if (wasRefine) {
                    ++refinePass;
                    static constexpr int kDecaySchedule[] = {50, 35, 25, 20};
                    const int nextDamp = kDecaySchedule[std::min(refinePass, 3)];
                    if (dampSpin->value() > nextDamp) dampSpin->setValue(nextDamp);
                } else {
                    refinePass = 0;
                    bestResidualRms = 0.0;
                }
                modeCombo->setCurrentIndex(1);
                statusLbl->setText(QStringLiteral("已应用并激活（第 %1 轮精修准备，阻尼已设为 %2%）。点「开始等待开火」再打一梭子即可继续补差，或点「撤销上一步」回退。")
                    .arg(refinePass + 1).arg(dampSpin->value()));
            }
        };

        connect(undoBtn, &QPushButton::clicked, &dialog, [&] {
            if (history.empty()) return;
            const auto prev = history.back();
            history.pop_back();
            resultSteps = prev.steps;
            baseSteps = prev.steps;
            bestResidualRms = prev.bestRms;
            if (refinePass > 0) --refinePass;
            undoBtn->setEnabled(!history.empty());
            {
                std::lock_guard lock(configMutex);
                size_t customIdx = bloody_library::customId(activePlanId);
                if (customIdx > 0 && customIdx <= config.aimpoint_recoil_profiles.size()) {
                    config.aimpoint_recoil_profiles[customIdx - 1].steps = baseSteps;
                }
            }
            ConfigBridge::instance().markDirty();
            refresh();
            plot->setSteps(baseSteps);
            applyRefineBtn->setEnabled(true);
            saveBtn->setEnabled(true);
            statusLbl->setText(QStringLiteral("已撤销到上一轮弹道并重新激活。"));
        });

        connect(flipNowBtn, &QPushButton::clicked, &dialog, [&] {
            if (resultSteps.empty()) return;
            int sumX = 0, sumY = 0;
            for (auto& st : resultSteps) {
                st.dx = -st.dx;
                st.dy = -st.dy;
                sumX += st.dx;
                sumY += st.dy;
            }
            plot->setSteps(resultSteps);
            statusLbl->setStyleSheet(QString());
            statusLbl->setText(QStringLiteral("已翻转当前曲线方向：累计 X=%1 / Y=%2 counts。若后续精修/快速适配也需要反向，请同时勾选上方「方向取反 (-X/-Y)」。")
                .arg(sumX).arg(sumY));
        });

        connect(applyRefineBtn, &QPushButton::clicked, &dialog, [&] { commitSteps(false, false); });
        connect(saveAsBtn, &QPushButton::clicked, &dialog, [&] { commitSteps(true, true); });
        connect(saveBtn, &QPushButton::clicked, &dialog, [&] { commitSteps(true, false); });
        connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
        connect(&dialog, &QDialog::finished, &dialog, [&] {
            previewTimer->stop();
            stopSampling(true);
        });

        dialog.resize(960, 540);
        dialog.exec();
    });
    connect(quickSeg, &QPushButton::clicked, this, [this] {
        std::array<double, 3> ffX{0.91, 0.91, 0.91}, ffY{0.91, 0.91, 0.91};
        std::vector<BallisticStep> existingSteps;
        QString initName = QStringLiteral("分段弹道");
        {
            std::lock_guard lock(configMutex);
            if (auto* hk = currentHotkey()) {
                ffX = {hk->recovered_pid.motionPixelsPerCountX,
                       hk->recovered_secondary_pid.motionPixelsPerCountX,
                       hk->recovered_scope_pid.motionPixelsPerCountX};
                ffY = {hk->recovered_pid.motionPixelsPerCountY,
                       hk->recovered_secondary_pid.motionPixelsPerCountY,
                       hk->recovered_scope_pid.motionPixelsPerCountY};
            }
            const auto id = currentId();
            if (const auto* prof = bloody_library::find(config, id)) {
                existingSteps = prof->steps;
                if (!prof->name.empty()) initName = QString::fromStdString(prof->name) + QStringLiteral(" · 分段");
            }
        }
        auto segs = runtime::ballistics::summarizeToSegments(existingSteps, 20);

        QDialog dialog(this);
        dialog.setWindowTitle(QStringLiteral("分段弹道调参（4 段滑块 + FF 换算）"));
        auto* root = new QVBoxLayout(&dialog);
        auto* topRow = new QHBoxLayout;
        auto* nameEdit = new QLineEdit(initName);
        nameEdit->setPlaceholderText(QStringLiteral("方案名称"));
        auto* bankCombo = new QComboBox;
        bankCombo->addItems({
            QStringLiteral("默认档 FF (%1 / %2 px/c)").arg(ffX[0], 0, 'f', 2).arg(ffY[0], 0, 'f', 2),
            QStringLiteral("第二套 FF (%1 / %2 px/c)").arg(ffX[1], 0, 'f', 2).arg(ffY[1], 0, 'f', 2),
            QStringLiteral("开镜档 FF (%1 / %2 px/c)").arg(ffX[2], 0, 'f', 2).arg(ffY[2], 0, 'f', 2)
        });
        auto* applyFfScale = new QPushButton(QStringLiteral("按所选 FF 换算"));
        applyFfScale->setToolTip(QStringLiteral("切换倍镜/档位时，按两个档位 FF px/count 比值自动缩放当前四段力度"));
        topRow->addWidget(new QLabel(QStringLiteral("名称")));
        topRow->addWidget(nameEdit, 1);
        topRow->addWidget(bankCombo);
        topRow->addWidget(applyFfScale);
        root->addLayout(topRow);

        auto* masterRow = new QHBoxLayout;
        auto* scaleSpin = new QDoubleSpinBox;
        scaleSpin->setRange(20, 300); scaleSpin->setValue(100); scaleSpin->setSingleStep(5); scaleSpin->setSuffix(QStringLiteral(" %"));
        auto* stepSpin = new QSpinBox;
        stepSpin->setRange(1, 100); stepSpin->setValue(8); stepSpin->setSingleStep(1); stepSpin->setSuffix(QStringLiteral(" ms"));
        auto* presetLight = new QPushButton(QStringLiteral("轻后坐"));
        auto* presetMed = new QPushButton(QStringLiteral("中度步枪"));
        auto* presetHeavy = new QPushButton(QStringLiteral("高后坐"));
        masterRow->addWidget(new QLabel(QStringLiteral("整体倍率")));
        masterRow->addWidget(scaleSpin);
        masterRow->addWidget(new QLabel(QStringLiteral("步长")));
        masterRow->addWidget(stepSpin);
        masterRow->addStretch();
        masterRow->addWidget(presetLight);
        masterRow->addWidget(presetMed);
        masterRow->addWidget(presetHeavy);
        root->addLayout(masterRow);

        auto* split = new QSplitter(Qt::Horizontal);
        auto* leftW = new QWidget;
        auto* leftL = new QVBoxLayout(leftW);
        leftL->setContentsMargins(0, 0, 0, 0);
        const std::array<QString, 4> segNames{
            QStringLiteral("第 1 段 · 起步急跳"),
            QStringLiteral("第 2 段 · 前中段"),
            QStringLiteral("第 3 段 · 中后段"),
            QStringLiteral("第 4 段 · 尾段")
        };
        struct SegWidgets { QSpinBox* dur; QDoubleSpinBox* dy; QDoubleSpinBox* dx; };
        std::array<SegWidgets, 4> sw{};
        for (int i = 0; i < 4; ++i) {
            auto* rowBox = new QWidget;
            auto* rl = new QHBoxLayout(rowBox);
            rl->setContentsMargins(6, 4, 6, 4);
            auto* lbl = new QLabel(segNames[i]);
            lbl->setMinimumWidth(115);
            sw[i].dur = new QSpinBox;
            sw[i].dur->setRange(0, 10000); sw[i].dur->setSingleStep(50); sw[i].dur->setSuffix(QStringLiteral(" ms"));
            sw[i].dur->setValue(segs[i].durationMs);
            sw[i].dy = new QDoubleSpinBox;
            sw[i].dy->setRange(-30, 60); sw[i].dy->setDecimals(2); sw[i].dy->setSingleStep(0.2);
            sw[i].dy->setPrefix(QStringLiteral("下压 Y "));
            sw[i].dy->setValue(segs[i].dyPerStep);
            sw[i].dx = new QDoubleSpinBox;
            sw[i].dx->setRange(-30, 30); sw[i].dx->setDecimals(2); sw[i].dx->setSingleStep(0.2);
            sw[i].dx->setPrefix(QStringLiteral("左右 X "));
            sw[i].dx->setValue(segs[i].dxPerStep);
            rl->addWidget(lbl);
            rl->addWidget(sw[i].dur);
            rl->addWidget(sw[i].dy);
            rl->addWidget(sw[i].dx);
            leftL->addWidget(rowBox);
        }
        leftL->addStretch();
        auto* infoLbl = new QLabel(QStringLiteral("提示：向上飘 → 调大对应段 Y；向右偏 → 调小对应段 X（负数向左）；换倍镜只需拖「整体倍率」或点「按所选 FF 换算」。"));
        infoLbl->setWordWrap(true);
        infoLbl->setProperty("class", "secondary");
        leftL->addWidget(infoLbl);
        split->addWidget(leftW);

        auto* plot = new BallisticPlot;
        plot->setMinimumSize(320, 260);
        split->addWidget(plot);
        split->setSizes({480, 340});
        root->addWidget(split, 1);

        auto* btns = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
        btns->button(QDialogButtonBox::Save)->setText(QStringLiteral("保存并激活"));
        btns->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        root->addWidget(btns);

        int lastBank = 0;
        auto buildCurrent = [&] {
            std::vector<runtime::ballistics::QuickSegment> list;
            for (int i = 0; i < 4; ++i)
                list.push_back({sw[i].dur->value(), sw[i].dx->value(), sw[i].dy->value()});
            return runtime::ballistics::buildSegmentedSteps(list, stepSpin->value(), scaleSpin->value() / 100.0);
        };
        auto refreshPlot = [&] { plot->setSteps(buildCurrent()); };
        auto setPreset = [&](std::array<double, 4> yVals, std::array<int, 4> durs) {
            for (int i = 0; i < 4; ++i) {
                sw[i].dur->setValue(durs[i]);
                sw[i].dy->setValue(yVals[i]);
                sw[i].dx->setValue(0.0);
            }
            scaleSpin->setValue(100.0);
            refreshPlot();
        };
        connect(presetLight, &QPushButton::clicked, &dialog, [&] { setPreset({1.6, 1.2, 1.0, 0.8}, {300, 500, 700, 1000}); });
        connect(presetMed, &QPushButton::clicked, &dialog, [&] { setPreset({3.0, 2.2, 1.8, 1.5}, {300, 500, 700, 1000}); });
        connect(presetHeavy, &QPushButton::clicked, &dialog, [&] { setPreset({5.0, 3.6, 3.0, 2.4}, {300, 500, 700, 1000}); });
        connect(applyFfScale, &QPushButton::clicked, &dialog, [&] {
            const int b = bankCombo->currentIndex();
            const double rx = (ffX[b] > 0.01 && ffX[lastBank] > 0.01) ? (ffX[lastBank] / ffX[b]) : 1.0;
            const double ry = (ffY[b] > 0.01 && ffY[lastBank] > 0.01) ? (ffY[lastBank] / ffY[b]) : 1.0;
            for (int i = 0; i < 4; ++i) {
                sw[i].dx->setValue(sw[i].dx->value() * rx);
                sw[i].dy->setValue(sw[i].dy->value() * ry);
            }
            lastBank = b;
            refreshPlot();
        });
        connect(scaleSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, refreshPlot);
        connect(stepSpin, qOverload<int>(&QSpinBox::valueChanged), &dialog, refreshPlot);
        for (int i = 0; i < 4; ++i) {
            connect(sw[i].dur, qOverload<int>(&QSpinBox::valueChanged), &dialog, refreshPlot);
            connect(sw[i].dy, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, refreshPlot);
            connect(sw[i].dx, qOverload<double>(&QDoubleSpinBox::valueChanged), &dialog, refreshPlot);
        }
        connect(btns, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(btns, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        refreshPlot();
        dialog.resize(860, 440);
        if (dialog.exec() != QDialog::Accepted) return;
        auto steps = buildCurrent();
        if (steps.empty()) return;
        AimpointRecoilProfile profile;
        profile.name = nameEdit->text().trimmed().isEmpty() ? std::string("分段弹道") : nameEdit->text().trimmed().toStdString();
        profile.steps = std::move(steps);
        addProfiles({std::move(profile)}, {});
    });
    connect(find, &QPushButton::clicked, this, [this] {
        const auto calculated = traceBallisticImages(this);
        if (!calculated) return;
        QString name = QStringLiteral("图片弹道");
        auto steps = editSteps(this, name, *calculated);
        if (steps.empty()) return;
        AimpointRecoilProfile profile;
        profile.name = name.toStdString();
        profile.steps = std::move(steps);
        addProfiles({std::move(profile)}, {});
    });
    connect(binding_, &QPushButton::clicked, this, &AimpointRecoilPage::editBinding);
    connect(create, &QPushButton::clicked, this, [this] { editPlan({}); });
    connect(edit_, &QPushButton::clicked, this, [this] {
        const auto id = currentId();
        if (!id.empty()) editPlan(id, bloody_library::customId(id) == 0);
    });
    connect(remove_, &QPushButton::clicked, this, &AimpointRecoilPage::deletePlan);
    connect(import, &QPushButton::clicked, this, &AimpointRecoilPage::importFiles);
    connect(copy_, &QPushButton::clicked, this, &AimpointRecoilPage::copySteps);
    connect(paste, &QPushButton::clicked, this, &AimpointRecoilPage::pasteSteps);
    connect(&ConfigManager::instance(), &ConfigManager::configLoaded, this, &AimpointRecoilPage::refresh);
    refresh();
}

void AimpointRecoilPage::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    refresh();
}

std::string AimpointRecoilPage::currentId() const {
    const auto* item = plans_->item(plans_->currentRow(), 0);
    return item ? item->data(Qt::UserRole).toString().toStdString() : std::string{};
}

bool AimpointRecoilPage::selectId(const std::string& id) {
    for (int row = 0; row < plans_->rowCount(); ++row) {
        if (plans_->isRowHidden(row)) continue;
        const auto value = plans_->item(row, 0)->data(Qt::UserRole).toString().toStdString();
        if (value == id) {
            plans_->setCurrentCell(row, 1);
            return true;
        }
    }
    return false;
}

void AimpointRecoilPage::refresh() {
    {
        std::lock_guard lock(configMutex);
        const auto previousLabel = hotkeys_->currentText();
        const int previousIndex = hotkeys_->currentIndex();
        const QSignalBlocker blocker(hotkeys_);
        hotkeys_->clear();
        int fallback = -1;
        for (size_t i = 0; i < config.hotkeys.size(); ++i) {
            const auto& profile = config.hotkeys[i];
            if (aimSourceOf(profile) != HotkeyAimSource::Ballistic) continue;
            const auto label = QStringLiteral("%1 / %2 · %3")
                .arg(QString::fromStdString(profile.group), QString::fromStdString(profile.name), displayKeys(profile.keys));
            hotkeys_->addItem(label, int(i));
            if (fallback < 0 && profile.group == config.active_hotkey_group) fallback = hotkeys_->count() - 1;
        }
        const int match = hotkeys_->itemText(previousIndex) == previousLabel && previousIndex >= 0
            ? previousIndex : hotkeys_->findText(previousLabel);
        const int first = hotkeys_->count() > 0 ? 0 : -1;
        hotkeys_->setCurrentIndex(match >= 0 ? match : (fallback >= 0 ? fallback : first));
        hotkeys_->setEnabled(hotkeys_->count() > 0);
    }
    refreshPlans();
}

HotkeyProfile* AimpointRecoilPage::currentHotkey() const {
    if (hotkeys_->currentIndex() < 0) return nullptr;
    const int index = hotkeys_->currentData().toInt();
    if (index < 0 || static_cast<size_t>(index) >= config.hotkeys.size()) return nullptr;
    if (aimSourceOf(config.hotkeys[index]) != HotkeyAimSource::Ballistic) return nullptr;
    return &config.hotkeys[index];
}

void AimpointRecoilPage::refreshPlans(bool preferActive) {
    const auto previous = currentId();
    std::string selected;
    {
        std::lock_guard lock(configMutex);
        const QSignalBlocker planSignal(plans_), enabledSignal(enabled_), requireAimSignal(requireAim_);
        plans_->setRowCount(0);
        enabled_->setChecked(config.recoil_global_enabled);
        requireAim_->setChecked(config.recoil_require_aim_trigger);
        const auto* hotkey = currentHotkey();
        if (hotkey) selected = hotkey->ballistic_plan;
        auto add = [&](const std::string& id, const AimpointRecoilProfile& plan, const QString& prefix, const QString& details) {
            const int row = plans_->rowCount();
            plans_->insertRow(row);
            BallisticBinding settings;
            if (hotkey) {
                const auto existing = hotkey->ballistic_bindings.find(id);
                if (existing != hotkey->ballistic_bindings.end()) settings = existing->second;
            }
            auto* activated = new QTableWidgetItem;
            activated->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled |
                (hotkey ? Qt::ItemIsUserCheckable : Qt::NoItemFlags));
            activated->setData(Qt::UserRole, QString::fromStdString(id));
            activated->setCheckState(selected == id ? Qt::Checked : Qt::Unchecked);
            plans_->setItem(row, 0, activated);
            auto* name = new QTableWidgetItem(prefix + QString::fromStdString(plan.name));
            name->setData(Qt::UserRole, details);
            name->setToolTip((details.isEmpty() ? name->text() : details) + QStringLiteral("\n双击编辑分段"));
            plans_->setItem(row, 1, name);
            const auto keys = settings.trigger.empty() ? QStringLiteral("使用默认") : settings.trigger == "None"
                ? QStringLiteral("仅瞄准热键") : displayKeys(runtime::recoilInputKeys(settings.trigger));
            const auto mode = settings.allKeys ? QStringLiteral("追加键全部按住") : QStringLiteral("追加键任一按住");
            auto* trigger = new QTableWidgetItem(keys);
            trigger->setToolTip(settings.trigger.empty() || settings.trigger == "None" ? keys : mode + QStringLiteral(" · ") + keys);
            plans_->setItem(row, 2, trigger);
            const auto linkage = !settings.link.enabled ? QStringLiteral("—") : config.recoil_link_enabled
                ? QStringLiteral("已配置") : QStringLiteral("总开关关闭");
            plans_->setItem(row, 3, new QTableWidgetItem(linkage));
        };
        for (size_t i = 0; i < config.aimpoint_recoil_profiles.size(); ++i) {
            const auto& plan = config.aimpoint_recoil_profiles[i];
            if (!plan.steps.empty()) add("c:" + std::to_string(i + 1), plan, QStringLiteral("自建 · "), {});
        }
        for (const auto& entry : bloody_library::builtins()) {
            const auto id = "b:" + entry.path;
            add(id, bloody_library::builtinProfile(config, id, entry), {}, QString::fromStdString(entry.path));
        }
    }
    filterPlans();
    selectId((preferActive || previous.empty()) && !selected.empty() ? selected : previous);
    if (auto* selectedItem = plans_->currentItem()) plans_->scrollToItem(selectedItem);
    updateSelection();
}

void AimpointRecoilPage::filterPlans() {
    const auto query = search_->text().trimmed();
    int first = -1;
    for (int row = 0; row < plans_->rowCount(); ++row) {
        const auto* name = plans_->item(row, 1);
        const bool visible = name->text().contains(query, Qt::CaseInsensitive) ||
            name->data(Qt::UserRole).toString().contains(query, Qt::CaseInsensitive);
        plans_->setRowHidden(row, !visible);
        if (visible && first < 0) first = row;
    }
    if (plans_->currentRow() < 0 || plans_->isRowHidden(plans_->currentRow())) {
        if (first >= 0) plans_->setCurrentCell(first, 1);
        else plans_->setCurrentItem(nullptr);
    }
    updateSelection();
}

void AimpointRecoilPage::updateSelection() {
    const auto id = currentId();
    std::lock_guard lock(configMutex);
    const auto* plan = bloody_library::find(config, id);
    const bool custom = plan && bloody_library::customId(id) > 0;
    edit_->setText(custom ? QStringLiteral("编辑分段") : QStringLiteral("复制为自建"));
    edit_->setToolTip(plan && !custom ? QStringLiteral("双击弹道名称可直接编辑原条目") : QString{});
    edit_->setEnabled(plan != nullptr);
    const auto* hotkey = currentHotkey();
    binding_->setEnabled(plan && hotkey);
    remove_->setEnabled(custom);
    copy_->setEnabled(plan != nullptr);
    const auto* active = hotkey ? bloody_library::find(config, hotkey->ballistic_plan) : nullptr;
    auto summary = !hotkey ? QStringLiteral("请在「瞄准设置 → 瞄点偏移」为热键选择弹道压枪")
        : active ? QStringLiteral("此热键的弹道：%1").arg(QString::fromStdString(active->name))
                 : QStringLiteral("为此热键勾选一条弹道");
    if (plan) {
        const int duration = std::accumulate(plan->steps.begin(), plan->steps.end(), 0,
            [](int total, const BallisticStep& step) { return total + step.waitMs; });
        summary += QStringLiteral(" · 当前选中 %1 段，%2 毫秒").arg(plan->steps.size()).arg(duration);
    }
    summary_->setText(summary);
}

void AimpointRecoilPage::editGlobal() {
    std::vector<std::string> triggers, pause, on, off;
    bool all = false, linked = false, onlyHotkey = false;
    {
        std::lock_guard lock(configMutex);
        triggers = runtime::recoilInputKeys(config.recoil_global_input);
        pause = config.recoil_pause_keys;
        if (!config.recoil_master_on.empty()) on.push_back(config.recoil_master_on);
        if (!config.recoil_master_off.empty()) off.push_back(config.recoil_master_off);
        all = config.recoil_global_all_keys;
        linked = config.recoil_link_enabled;
        onlyHotkey = config.recoil_global_input == "None";
    }
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("默认触发键与智能联动"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* keys = new KeyPicker(QStringLiteral("选择默认触发键"), std::move(triggers));
    keys->setObjectName("ballisticDefaultKeys");
    auto* mode = triggerMode(all);
    auto* only = new QCheckBox(QStringLiteral("仅按住瞄准热键"));
    only->setChecked(onlyHotkey);
    keys->setDisabled(onlyHotkey);
    mode->setDisabled(onlyHotkey);
    connect(only, &QCheckBox::toggled, keys, &QWidget::setDisabled);
    connect(only, &QCheckBox::toggled, mode, &QWidget::setDisabled);
    layout->addWidget(only);
    auto* linkage = new QCheckBox(QStringLiteral("启用智能联动"));
    linkage->setObjectName("ballisticLinkEnabled");
    linkage->setChecked(linked);
    auto* masterOn = new KeyPicker(QStringLiteral("选择总开启键"), std::move(on), 1);
    auto* masterOff = new KeyPicker(QStringLiteral("选择总关闭键"), std::move(off), 1);
    auto* pauseKeys = new KeyPicker(QStringLiteral("选择暂停键"), std::move(pause));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("默认追加键"), keys));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("匹配方式"), mode));
    layout->addWidget(linkage);
    layout->addWidget(FormKit::fieldRow(QStringLiteral("总开启键"), masterOn));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("总关闭键"), masterOff));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("按住暂停"), pauseKeys));
    auto* note = new QLabel;
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(actions, &QDialogButtonBox::accepted, &dialog, [&] {
        if (!only->isChecked() && keys->values().empty()) {
            note->setText(QStringLiteral("请至少选择一个默认触发键。"));
            return;
        }
        if (!masterOn->values().empty() && masterOn->values() == masterOff->values()) {
            note->setText(QStringLiteral("请选择不同的总开启键和总关闭键。"));
            return;
        }
        {
            std::lock_guard lock(configMutex);
            config.recoil_global_input = only->isChecked() ? "None" : encodeKeys(keys->values());
            config.recoil_global_all_keys = mode->currentIndex() == 1;
            config.recoil_link_enabled = linkage->isChecked();
            config.recoil_master_on = encodeKeys(masterOn->values());
            config.recoil_master_off = encodeKeys(masterOff->values());
            config.recoil_pause_keys = pauseKeys->values();
        }
        dialog.accept();
    });
    dialog.resize(485, 280);
    if (dialog.exec() == QDialog::Accepted) {
        refresh();
        ConfigBridge::instance().markDirty();
    }
}

void AimpointRecoilPage::editBinding() {
    const auto id = currentId();
    std::string name, hotkeyName, hotkeyGroup;
    std::vector<std::string> hotkeyKeys;
    BallisticBinding settings;
    {
        std::lock_guard lock(configMutex);
        const auto* plan = bloody_library::find(config, id);
        const auto* hotkey = currentHotkey();
        if (!plan || !hotkey) return;
        name = plan->name;
        hotkeyName = hotkey->name;
        hotkeyGroup = hotkey->group;
        hotkeyKeys = hotkey->keys;
        const auto existing = hotkey->ballistic_bindings.find(id);
        if (existing != hotkey->ballistic_bindings.end()) settings = existing->second;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("触发与联动 · %1").arg(QString::fromStdString(name)));
    auto* layout = new QVBoxLayout(&dialog);
    auto* source = new QComboBox;
    source->setObjectName("ballisticTriggerSource");
    source->addItems({QStringLiteral("使用默认追加键"), QStringLiteral("仅按住瞄准热键"), QStringLiteral("自定义追加键")});
    source->setCurrentIndex(settings.trigger.empty() ? 0 : settings.trigger == "None" ? 1 : 2);
    auto* keys = new KeyPicker(QStringLiteral("选择此弹道的追加触发键"), runtime::recoilInputKeys(settings.trigger));
    keys->setObjectName("ballisticOverrideKeys");
    auto* mode = triggerMode(settings.allKeys);
    mode->setObjectName("ballisticTriggerMode");
    const auto updateTrigger = [keys, mode](int index) {
        keys->setEnabled(index == 2);
        mode->setEnabled(index == 2);
    };
    updateTrigger(source->currentIndex());
    connect(source, &QComboBox::currentIndexChanged, &dialog, updateTrigger);
    layout->addWidget(FormKit::fieldRow(QStringLiteral("触发方式"), source));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("追加触发键"), keys));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("追加键匹配"), mode));

    auto* linked = new QCheckBox(QStringLiteral("为此弹道配置智能联动"));
    linked->setObjectName("ballisticPlanLink");
    linked->setChecked(settings.link.enabled);
    auto* on = new KeyPicker(QStringLiteral("选择切入键"), settings.link.on);
    auto* off = new KeyPicker(QStringLiteral("选择退出键"), settings.link.off);
    auto* toggle = new KeyPicker(QStringLiteral("选择切换键"), settings.link.toggle);
    for (auto* picker : {on, off, toggle}) {
        picker->setEnabled(linked->isChecked());
        connect(linked, &QCheckBox::toggled, picker, &QWidget::setEnabled);
    }
    layout->addWidget(linked);
    layout->addWidget(FormKit::fieldRow(QStringLiteral("切入此弹道"), on));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("退出此弹道"), off));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("切换此弹道"), toggle));
    auto* note = new QLabel(QStringLiteral("按住对应瞄准热键才会播放。联动在此热键的弹道中切换。"));
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(actions, &QDialogButtonBox::accepted, &dialog, [&] {
        if (source->currentIndex() == 2 && keys->values().empty()) {
            note->setText(QStringLiteral("自定义触发至少要选一个追加键。"));
            return;
        }
        {
            std::lock_guard lock(configMutex);
            const auto* plan = bloody_library::find(config, id);
            auto* hotkey = currentHotkey();
            if (!plan || plan->name != name || !hotkey || hotkey->name != hotkeyName ||
                hotkey->group != hotkeyGroup || hotkey->keys != hotkeyKeys) {
                dialog.reject();
                return;
            }
            auto& saved = hotkey->ballistic_bindings[id];
            saved.trigger = source->currentIndex() == 0 ? std::string{}
                : source->currentIndex() == 1 ? "None" : encodeKeys(keys->values());
            saved.allKeys = source->currentIndex() == 2 && mode->currentIndex() == 1;
            saved.link = {linked->isChecked(), on->values(), off->values(), toggle->values()};
            if (saved == BallisticBinding{}) hotkey->ballistic_bindings.erase(id);
        }
        dialog.accept();
    });
    dialog.resize(485, 345);
    if (dialog.exec() == QDialog::Accepted) {
        refresh();
        ConfigBridge::instance().markDirty();
    }
}

void AimpointRecoilPage::editPlan(const std::string& id, bool copy) {
    QString name;
    std::string originalName;
    std::vector<BallisticStep> existing;
    if (!id.empty()) {
        std::lock_guard lock(configMutex);
        const auto* current = bloody_library::find(config, id);
        if (!current) return;
        originalName = current->name;
        name = QString::fromStdString(originalName);
        existing = current->steps;
    }
    auto steps = editSteps(this, name, existing);
    if (steps.empty()) return;
    auto newName = name.toStdString();
    if (id.empty() || copy) {
        AimpointRecoilProfile profile;
        profile.name = std::move(newName);
        profile.steps = std::move(steps);
        addProfiles({std::move(profile)}, {});
        return;
    }
    if (originalName == newName && existing == steps) return;
    {
        std::lock_guard lock(configMutex);
        const auto* current = bloody_library::find(config, id);
        if (!current || current->name != originalName || current->steps != existing) return;
        const int custom = bloody_library::customId(id);
        auto& saved = custom > 0 ? config.aimpoint_recoil_profiles[custom - 1] : config.ballistic_builtin_edits[id];
        saved.name = std::move(newName);
        saved.steps = std::move(steps);
    }
    refreshPlans();
    if (!selectId(id) && !search_->text().isEmpty()) {
        search_->clear();
        selectId(id);
    }
    ConfigBridge::instance().markDirty();
}

void AimpointRecoilPage::deletePlan() {
    const auto key = currentId();
    const int id = bloody_library::customId(key);
    if (id == 0) return;
    std::string name;
    std::vector<BallisticStep> steps;
    {
        std::lock_guard lock(configMutex);
        const auto* current = bloody_library::find(config, key);
        if (!current) return;
        name = current->name;
        steps = current->steps;
    }
    if (QMessageBox::question(this, QStringLiteral("删除自建弹道"),
        QStringLiteral("删除「%1」？").arg(QString::fromStdString(name))) != QMessageBox::Yes) return;
    {
        std::lock_guard lock(configMutex);
        auto& profiles = config.aimpoint_recoil_profiles;
        if (id > int(profiles.size()) || profiles[id - 1].name != name || profiles[id - 1].steps != steps) return;
        profiles.erase(profiles.begin() + id - 1);
        if (config.aimpoint_recoil_active_profile == id) config.aimpoint_recoil_active_profile = 0;
        else if (config.aimpoint_recoil_active_profile > id) --config.aimpoint_recoil_active_profile;
        for (auto& hotkey : config.hotkeys) {
            const int selected = bloody_library::customId(hotkey.ballistic_plan);
            if (selected == id) hotkey.ballistic_plan.clear();
            else if (selected > id) hotkey.ballistic_plan = "c:" + std::to_string(selected - 1);
            decltype(hotkey.ballistic_bindings) bindings;
            for (auto& [key, binding] : hotkey.ballistic_bindings) {
                const int index = bloody_library::customId(key);
                if (index != id)
                    bindings.emplace(index > id ? "c:" + std::to_string(index - 1) : key, std::move(binding));
            }
            hotkey.ballistic_bindings = std::move(bindings);
            if (hotkey.recoil_profile == id) hotkey.recoil_profile = 0;
            else if (hotkey.recoil_profile > id) --hotkey.recoil_profile;
            decltype(hotkey.recoilOverrides) archived;
            for (auto& [key, profile] : hotkey.recoilOverrides)
                if (key.first != id)
                    archived.emplace(std::pair{key.first > id ? key.first - 1 : key.first, key.second}, std::move(profile));
            hotkey.recoilOverrides = std::move(archived);
        }
    }
    refresh();
    ConfigBridge::instance().markDirty();
}

void AimpointRecoilPage::importFiles() {
    const auto files = QFileDialog::getOpenFileNames(this, QStringLiteral("导入弹道"), {},
        QStringLiteral("弹道文件 (*.zip *.mgn2 *.amc2 *.csv *.txt *.amc *.mgn *.xml);;所有文件 (*)"));
    if (files.isEmpty()) return;
    std::vector<AimpointRecoilProfile> profiles;
    QStringList errors;
    for (const auto& path : files) {
        QFile file(path);
        const QFileInfo info(file);
        if (!file.open(QIODevice::ReadOnly) || file.size() > 1024 * 1024) {
            errors << info.fileName() + QStringLiteral(" · 无法读取或超过 1 MB。");
            continue;
        }
        const auto bytes = file.readAll();
        if (bloody_library::importOriginal(bytes, info, profiles, errors)) continue;
        QString error;
        auto steps = ballistic_file::readFile(bytes, error);
        if (steps.empty()) { errors << info.fileName() + QStringLiteral(" · ") + error; continue; }
        AimpointRecoilProfile profile;
        profile.name = info.completeBaseName().simplified().left(64).toStdString();
        profile.steps = std::move(steps);
        profiles.push_back(std::move(profile));
    }
    addProfiles(std::move(profiles), std::move(errors));
}

void AimpointRecoilPage::addProfiles(std::vector<AimpointRecoilProfile> profiles, QStringList errors) {
    int first = 0;
    {
        std::lock_guard lock(configMutex);
        auto& saved = config.aimpoint_recoil_profiles;
        for (auto& profile : profiles) {
            const auto duplicate = std::find_if(saved.begin(), saved.end(), [&](const auto& old) {
                return old.name == profile.name && old.steps == profile.steps;
            });
            if (duplicate != saved.end()) {
                if (!first) first = int(duplicate - saved.begin()) + 1;
                continue;
            }
            if (saved.size() >= AimpointRecoilProfile::MaxProfiles) {
                errors << QString::fromStdString(profile.name) + QStringLiteral(" · 自建弹道库已满。");
                continue;
            }
            saved.push_back(std::move(profile));
            if (!first) first = int(saved.size());
        }
    }
    if (first) {
        search_->clear();
        refresh();
        selectId("c:" + std::to_string(first));
        ConfigBridge::instance().markDirty();
    }
    if (!errors.isEmpty())
        QMessageBox::information(this, QStringLiteral("弹道导入"), errors.join('\n'));
}

void AimpointRecoilPage::copySteps() {
    std::lock_guard lock(configMutex);
    if (const auto* plan = bloody_library::find(config, currentId()))
        QApplication::clipboard()->setText(ballistic_file::toText(plan->steps));
}

void AimpointRecoilPage::pasteSteps() {
    QString error;
    auto steps = ballistic_file::parseRows(QApplication::clipboard()->text(), error);
    if (steps.empty()) {
        QMessageBox::information(this, QStringLiteral("粘贴分段"), error);
        return;
    }
    bool accepted = false;
    const auto name = QInputDialog::getText(this, QStringLiteral("粘贴为新弹道"), QStringLiteral("名称"),
        QLineEdit::Normal, {}, &accepted).simplified().left(64);
    if (!accepted || name.isEmpty()) return;
    AimpointRecoilProfile profile;
    profile.name = name.toStdString();
    profile.steps = std::move(steps);
    addProfiles({std::move(profile)}, {});
}
