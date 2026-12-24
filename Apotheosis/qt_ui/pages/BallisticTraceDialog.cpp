#include "pages/BallisticTraceDialog.h"
#include "widgets/FormKit.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSplitter>
#include <QStringList>
#include <QTransform>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>

namespace ballistic_marks {

std::optional<QPointF> snapImpact(const QImage& source, QPointF click) {
    if (!QRectF(QPointF{},QSizeF(source.size())).contains(click)) return std::nullopt;
    const QPoint start(qRound(click.x()),qRound(click.y()));
    const int search = std::clamp(qRound(std::min(source.width(),source.height())/100.),9,18);
    constexpr int margin = 12;
    const QRect sampling = QRect(start-QPoint(search+margin,search+margin),
                                 QSize(2*(search+margin)+1,2*(search+margin)+1)).intersected(source.rect());
    const auto patch = source.copy(sampling).convertToFormat(QImage::Format_Grayscale8);
    auto gray = [&](QPoint point) -> int {
        const auto local = point-sampling.topLeft();
        return patch.constScanLine(local.y())[local.x()];
    };
    auto squareDistance = [](QPointF a, QPointF b) {
        const auto delta = a-b;
        return QPointF::dotProduct(delta,delta);
    };
    struct Candidate {
        QPoint center;
        int radius;
        int background;
        int contrast;
        double score;
    };
    std::vector<Candidate> candidates;
    for (int y=start.y()-search; y<=start.y()+search; ++y) {
        for (int x=start.x()-search; x<=start.x()+search; ++x) {
            const QPoint pos(x,y);
            const double distance = squareDistance(click,pos);
            if (distance>search*search) continue;
            for (int radius : {2,3,5,7}) {
                const int gap = radius+2;
                if (!sampling.adjusted(gap,gap,-gap,-gap).contains(pos)) continue;
                const int diagonal = qRound(gap*.7071);
                const std::array<QPoint,8> offsets{{
                    {gap,0},{-gap,0},{0,gap},{0,-gap},
                    {diagonal,diagonal},{-diagonal,diagonal},
                    {diagonal,-diagonal},{-diagonal,-diagonal}
                }};
                std::array<int,8> ring;
                std::transform(offsets.begin(),offsets.end(),ring.begin(),
                               [&](QPoint offset){ return gray(pos+offset); });
                std::sort(ring.begin(),ring.end());
                const int background = (ring[3]+ring[4])/2;
                const int inner = radius/2;
                const int center = (gray(pos)*2 + gray(pos+QPoint(inner,0)) + gray(pos-QPoint(inner,0)) +
                                    gray(pos+QPoint(0,inner)) + gray(pos-QPoint(0,inner)))/6;
                const int contrast = center-background;
                if (std::abs(contrast)<22) continue;
                // A compact spot is surrounded on both axes. Reject gradients and most edges.
                const int directionalContrast = contrast>0 ? center-ring[6] : ring[1]-center;
                if (directionalContrast<18) continue;
                const double score = directionalContrast*.74 + std::abs(contrast)*.26 - std::sqrt(distance)*2.3;
                candidates.push_back({pos,radius,background,contrast,score});
            }
        }
    }
    if (candidates.empty()) return std::nullopt;
    const auto best = std::max_element(candidates.begin(),candidates.end(),
        [](const Candidate& a,const Candidate& b){ return a.score<b.score; });
    if (best->score<15) return std::nullopt;
    for (const auto& other : candidates) {
        const int separation = std::max(5,(best->radius+other.radius)/2+2);
        if (squareDistance(other.center,best->center)>separation*separation && other.score>best->score*.91)
            return std::nullopt;
    }

    // Use the contrast-weighted center to avoid selecting the nearest edge of a flat spot.
    const int radius = best->radius+2;
    const int threshold = std::abs(best->contrast)/2;
    const int sign = best->contrast>0 ? 1 : -1;
    double weight = 0;
    QPointF centroid;
    for (int y=-radius; y<=radius; ++y) {
        for (int x=-radius; x<=radius; ++x) {
            if (x*x+y*y>radius*radius) continue;
            const QPoint pos = best->center+QPoint(x,y);
            const int excess = (gray(pos)-best->background)*sign-threshold;
            if (excess<=0) continue;
            centroid += QPointF(pos)*excess;
            weight += excess;
        }
    }
    if (weight<=0) return std::nullopt;
    const QPointF result = centroid/weight;
    return squareDistance(result,click)<=search*search ? std::optional<QPointF>(result) : std::nullopt;
}

std::vector<BallisticStep> makeSteps(std::span<const QPointF> positions, double intervalMs,
                                    double xPixelsPerCount, double yPixelsPerCount, QString& error) {
    using namespace runtime::ballistics;
    error.clear();
    if (positions.size() < 2 || positions.size()-1 > maxSteps) {
        error = QStringLiteral("请按开火顺序标记至少两个弹痕。");
        return {};
    }
    if (!std::isfinite(intervalMs) || intervalMs < 1 || intervalMs > 60000 ||
        !std::isfinite(xPixelsPerCount) || !std::isfinite(yPixelsPerCount) ||
        xPixelsPerCount <= 0 || yPixelsPerCount <= 0) {
        error = QStringLiteral("请填写每发间隔和两个方向的像素换算。");
        return {};
    }
    if (intervalMs*(positions.size()-1) > maxDurationMs+.499) {
        error = QStringLiteral("按当前间隔计算，弹道总时长超过 180 秒。");
        return {};
    }
    std::vector<BallisticStep> steps;
    steps.reserve(positions.size()-1);
    QPoint previous;
    int previousTime = 0;
    for (size_t i = 1; i < positions.size(); ++i) {
        const QPointF shift = positions[0]-positions[i];
        const double x = shift.x()/xPixelsPerCount;
        const double y = shift.y()/yPixelsPerCount;
        if (!std::isfinite(x) || !std::isfinite(y) ||
            std::max(std::abs(x), std::abs(y)) > maxSteps*2048.) {
            error = QStringLiteral("累计位移超出范围，请检查图片对齐和像素换算。");
            return {};
        }
        const QPoint target(qRound(x),qRound(y));
        const int time = qRound(i*intervalMs);
        const BallisticStep step{time-previousTime,target.x()-previous.x(),target.y()-previous.y()};
        if (!validStep(step)) {
            error = QStringLiteral("第 %1 → %2 点的位移超出范围，请检查两点的位置和换算。").arg(i).arg(i+1);
            return {};
        }
        steps.push_back(step);
        previous = target;
        previousTime = time;
    }
    if (!valid(steps)) {
        error = QStringLiteral("这些弹痕在当前换算下没有产生可保存的位移。");
        return {};
    }
    return steps;
}

}

namespace {

struct Dot {
    QPointF position;
    QString label;
    bool current = false;
};

struct PhotoLayer {
    QImage picture;
    QSizeF size;
    QTransform imageToWorld;
    double opacity = 1.;
    bool active = false;
};

class TraceCanvas final : public QWidget {
public:
    explicit TraceCanvas(QWidget* parent=nullptr) : QWidget(parent) {
        setObjectName("ballisticTraceCanvas");
        setMinimumSize(240,220);
        setCursor(Qt::CrossCursor);
    }

    void setScene(std::vector<PhotoLayer> layers, std::vector<Dot> points, bool reset = false) {
        photos_ = std::move(layers);
        points_ = std::move(points);
        if (reset || autoFit_) refit();
        else update();
    }

    void setSelected(int selected) { selected_ = selected; update(); }

    void setMoveMode(bool move) {
        moveMode_ = move;
        setCursor(move ? Qt::OpenHandCursor : Qt::CrossCursor);
        update();
    }

    void keepView() { autoFit_ = false; }

    void refit() {
        QRectF bounds;
        for (const auto& layer : photos_)
            bounds = bounds.united(layer.imageToWorld.mapRect(QRectF(QPointF{},layer.size)));
        for (const auto& point : points_)
            bounds = bounds.united(QRectF(point.position-QPointF(5,5),QSizeF(10,10)));
        if (bounds.isEmpty()) bounds = QRectF(-200,-120,400,240);
        center_ = bounds.center();
        const auto area = viewport();
        scale_ = std::clamp(std::min(area.width()/std::max(12.,bounds.width()),
                                     area.height()/std::max(12.,bounds.height())), .00001, 28.);
        autoFit_ = true;
        update();
    }

    std::function<void(QPointF)> click;
    std::function<void(QPointF)> dragImage;

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setBrush(QColor("#16181d"));
        painter.setPen(QColor("#33363f"));
        painter.drawRoundedRect(QRectF(rect()).adjusted(.5,.5,-.5,-.5),7,7);
        if (photos_.empty()) {
            painter.setPen(QColor("#b0aaa0"));
            painter.drawText(rect(),Qt::AlignCenter,QStringLiteral("添加第一张分段图片开始描点"));
            return;
        }
        const auto drawingArea = rect().adjusted(5,5,-5,-5);
        painter.setClipRect(drawingArea);
        const auto offset = screenPoint({});
        const QTransform worldToScreen(scale_,0,0,scale_,offset.x(),offset.y());
        for (const auto& photo : photos_) {
            const QRectF source(QPointF{},photo.size);
            painter.save();
            painter.setOpacity(photo.opacity);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.setTransform(photo.imageToWorld * worldToScreen);
            painter.drawImage(source,photo.picture);
            painter.restore();
            if (moveMode_ && photo.active) {
                painter.setBrush(Qt::NoBrush);
                painter.setPen(QPen(QColor("#edc171"),1,Qt::DashLine));
                painter.drawPolygon((photo.imageToWorld * worldToScreen).map(QPolygonF(source)));
            }
        }
        if (points_.size() >= 2) {
            QPolygonF path;
            path.reserve(int(points_.size()));
            for (const auto& point : points_) path << screenPoint(point.position);
            painter.setPen(QPen(QColor(234,195,114,155),1.2));
            painter.setBrush(Qt::NoBrush);
            painter.drawPolyline(path);
        }
        for (int i=0; i<int(points_.size()); ++i) {
            const auto center = screenPoint(points_[i].position);
            const bool selected = selected_ == i;
            const QColor fill = selected ? QColor("#f6d07f")
                : points_[i].current ? QColor("#efbf67") : QColor("#8bd0cb");
            painter.setPen(QPen(QColor("#202028"),1.3));
            painter.setBrush(fill);
            painter.drawEllipse(center,selected?5.5:3.8,selected?5.5:3.8);
            if (selected || points_.size()<75) {
                const auto metrics = painter.fontMetrics();
                const int width = metrics.horizontalAdvance(points_[i].label);
                const double x = center.x()+6+width<=drawingArea.right()
                    ? center.x()+6 : center.x()-6-width;
                const double y = center.y()-6-metrics.ascent()>=drawingArea.top()
                    ? center.y()-6 : center.y()+6+metrics.ascent();
                painter.setPen(QColor("#202028"));
                painter.drawText(QPointF(x+1,y+1),points_[i].label);
                painter.setPen(fill);
                painter.drawText(QPointF(x,y),points_[i].label);
            }
        }
    }

    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        if (autoFit_) refit();
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button()==Qt::MiddleButton || (event->button()==Qt::LeftButton && moveMode_)) {
            last_ = event->position();
            dragging_ = event->button();
            keepView();
            setCursor(Qt::ClosedHandCursor);
        } else if (event->button()==Qt::LeftButton && click) {
            click(center_+(event->position()-viewport().center())/scale_);
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (dragging_==Qt::NoButton) return;
        const auto delta = (event->position()-last_)/scale_;
        last_ = event->position();
        if (dragging_==Qt::MiddleButton) {
            center_ -= delta;
            update();
        } else if (dragImage) {
            dragImage(delta);
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button()!=dragging_) return;
        dragging_ = Qt::NoButton;
        setCursor(moveMode_ ? Qt::OpenHandCursor : Qt::CrossCursor);
    }

    void wheelEvent(QWheelEvent* event) override {
        const auto offset = event->position()-viewport().center();
        const auto pinned = center_+offset/scale_;
        scale_ = std::clamp(scale_ * std::pow(1.22,event->angleDelta().y()/120.),.00001,28.);
        center_ = pinned-offset/scale_;
        keepView();
        update();
        event->accept();
    }

private:
    QRectF viewport() const { return QRectF(rect()).adjusted(20,20,-20,-20); }
    QPointF screenPoint(QPointF position) const { return viewport().center()+(position-center_)*scale_; }

    std::vector<PhotoLayer> photos_;
    std::vector<Dot> points_;
    QPointF center_, last_;
    double scale_ = 1.;
    int selected_ = -1;
    Qt::MouseButton dragging_ = Qt::NoButton;
    bool moveMode_ = false, autoFit_ = true;
};

QImage readPicture(const QString& path) {
    QImageReader reader(path);
    reader.setAutoTransform(true);
    QImage image = reader.read();
    if (!image.isNull()) image.setDevicePixelRatio(1);
    return image;
}

enum class TimeUnit { interval, rate };

std::optional<std::vector<BallisticStep>> convertPoints(QWidget* parent, const std::vector<QPointF>& points) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("生成弹道草稿"));
    dialog.setObjectName("ballisticImageConvert");
    auto* layout = new QVBoxLayout(&dialog);
    auto* timing = new QComboBox;
    timing->addItem(QStringLiteral("每发间隔（毫秒）"));
    timing->addItem(QStringLiteral("射速（发/分钟）"));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("时序方式"),timing));
    auto number = [&](QString name, const char* id, int decimals, double maximum) {
        auto* field = new QDoubleSpinBox;
        field->setObjectName(id);
        field->setDecimals(decimals);
        field->setRange(0,maximum);
        field->setSpecialValueText(QStringLiteral("未填写"));
        layout->addWidget(FormKit::fieldRow(name,field));
        return field;
    };
    auto* time = number(QStringLiteral("间隔或射速"),"ballisticImageInterval",3,60000);
    auto* x = number(QStringLiteral("X 像素 / 计数"),"ballisticImageGainX",4,1000);
    auto* y = number(QStringLiteral("Y 像素 / 计数"),"ballisticImageGainY",4,1000);
    auto* note = new QLabel(QStringLiteral("按点选顺序生成位移。换算以第一张参考图的像素为单位，首个弹痕作为起点。"));
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("生成并查看"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    layout->addWidget(buttons);
    std::vector<BallisticStep> steps;
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&] {
        if (time->value()<=0) { note->setText(QStringLiteral("请填入每发间隔或射速。")); return; }
        const double interval = timing->currentIndex()==int(TimeUnit::interval) ? time->value() : 60000./time->value();
        QString error;
        steps = ballistic_marks::makeSteps(points,interval,x->value(),y->value(),error);
        if (steps.empty()) { note->setText(error); return; }
        dialog.accept();
    });
    dialog.resize(440,320);
    if (dialog.exec()!=QDialog::Accepted) return std::nullopt;
    return steps;
}


struct Segment {
    struct Mark {
        QPointF click;
        std::optional<QPointF> corrected;
        size_t sequence;
    };
    QString path;
    QImage preview;
    QSize size;
    QPointF offset;
    double scale = 100.;
    double angle = 0.;
    bool awaitingAlignment = false;
    bool positioned = false;
    std::vector<Mark> marks;

    QTransform imageToWorld() const {
        const auto origin = QPointF(size.width()*.5,size.height()*.5);
        QTransform transform;
        transform.translate(offset.x()+origin.x(),offset.y()+origin.y());
        transform.rotate(angle);
        transform.scale(scale*.01,scale*.01);
        transform.translate(-origin.x(),-origin.y());
        return transform;
    }
};

class TraceDialog final : public QDialog {
public:
    explicit TraceDialog(QWidget* parent) : QDialog(parent) {
        setWindowTitle(QStringLiteral("找弹道 · 分段图片描点"));
        setObjectName("ballisticImageTrace");
        auto* layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel(QStringLiteral("按开火顺序点选弹痕。滚轮缩放画布，中键平移画布。")));
        auto* split = new QSplitter(Qt::Horizontal);
        auto* preview = new QWidget;
        auto* previewLayout = new QVBoxLayout(preview);
        previewLayout->setContentsMargins(0,0,0,0);
        canvas_ = new TraceCanvas;
        previewLayout->addWidget(canvas_,1);
        auto* display = new QHBoxLayout;
        auto* fit = new QPushButton(QStringLiteral("适应视图"));
        fit->setObjectName("ballisticTraceFit");
        display->addWidget(fit);
        move_ = new QPushButton(QStringLiteral("移动图片"));
        move_->setObjectName("ballisticTraceMoveImage");
        move_->setCheckable(true);
        display->addWidget(move_);
        display->addStretch();
        auto* opacityLabel = new QLabel(QStringLiteral("当前图片透明度"));
        opacity_ = new QSlider(Qt::Horizontal);
        opacity_->setObjectName("ballisticTraceOpacity");
        opacity_->setAccessibleName(opacityLabel->text());
        opacity_->setRange(0,100);
        opacity_->setValue(58);
        opacity_->setMaximumWidth(130);
        display->addWidget(opacityLabel);
        display->addWidget(opacity_);
        previewLayout->addLayout(display);
        split->addWidget(preview);

        auto* sidebar = new QWidget;
        sidebar->setMinimumWidth(266);
        auto* side = new QVBoxLayout(sidebar);
        side->setContentsMargins(6,0,0,0);
        auto* add = new QPushButton(QStringLiteral("添加图片…"));
        add->setObjectName("ballisticTraceAddImages");
        side->addWidget(add);
        segmentsView_ = new QListWidget;
        segmentsView_->setObjectName("ballisticTraceSegments");
        segmentsView_->setAccessibleName(QStringLiteral("图片分段"));
        side->addWidget(new QLabel(QStringLiteral("图片分段")));
        side->addWidget(segmentsView_,1);
        auto* transform = new QHBoxLayout;
        scale_ = new QDoubleSpinBox;
        scale_->setAccessibleName(QStringLiteral("图片缩放"));
        scale_->setDecimals(1);
        scale_->setRange(20.,500.);
        scale_->setValue(100.);
        scale_->setSuffix("%");
        scale_->setKeyboardTracking(false);
        angle_ = new QDoubleSpinBox;
        angle_->setAccessibleName(QStringLiteral("图片旋转"));
        angle_->setDecimals(1);
        angle_->setRange(-180.,180.);
        angle_->setSuffix(QStringLiteral("°"));
        angle_->setKeyboardTracking(false);
        transform->addWidget(new QLabel(QStringLiteral("缩放")));
        transform->addWidget(scale_,1);
        transform->addWidget(new QLabel(QStringLiteral("旋转")));
        transform->addWidget(angle_,1);
        side->addLayout(transform);
        auto* correction = new QHBoxLayout;
        snap_ = new QCheckBox(QStringLiteral("弹痕吸附"));
        snap_->setObjectName("ballisticTraceSnap");
        snap_->setToolTip(QStringLiteral("仅在手动点选的位置附近查找有反差的弹痕。关闭后显示原始点位。"));
        correction->addWidget(snap_,1);
        correct_ = new QPushButton(QStringLiteral("校正本段"));
        correct_->setObjectName("ballisticTraceCorrect");
        correction->addWidget(correct_);
        side->addLayout(correction);
        marksView_ = new QListWidget;
        marksView_->setObjectName("ballisticTraceMarks");
        marksView_->setAccessibleName(QStringLiteral("已标记弹痕"));
        side->addWidget(new QLabel(QStringLiteral("已标记弹痕")));
        side->addWidget(marksView_,2);
        split->addWidget(sidebar);
        split->setStretchFactor(0,1);
        split->setSizes({690,300});
        layout->addWidget(split,1);
        status_ = new QLabel;
        status_->setObjectName("ballisticTraceStatus");
        status_->setWordWrap(true);
        status_->setMinimumHeight(36);
        layout->addWidget(status_);
        auto* actions = new QHBoxLayout;
        undo_ = new QPushButton(QStringLiteral("撤销上个点"));
        undo_->setObjectName("ballisticTraceUndo");
        removeMark_ = new QPushButton(QStringLiteral("删除选中点"));
        removeMark_->setObjectName("ballisticTraceRemoveMark");
        generate_ = new QPushButton(QStringLiteral("生成弹道…"));
        generate_->setObjectName("ballisticTraceGenerate");
        auto* cancel = new QPushButton(QStringLiteral("取消"));
        actions->addWidget(undo_);
        actions->addWidget(removeMark_);
        actions->addStretch();
        actions->addWidget(generate_);
        actions->addWidget(cancel);
        layout->addLayout(actions);
        for (auto* button : findChildren<QPushButton*>()) button->setAutoDefault(false);

        connect(add,&QPushButton::clicked,this,[this]{ addImages(); });
        connect(fit,&QPushButton::clicked,canvas_,&TraceCanvas::refit);
        connect(opacity_,&QSlider::valueChanged,this,[this]{ drawScene(); });
        connect(segmentsView_,&QListWidget::currentRowChanged,this,[this]{ selectImage(); });
        connect(marksView_,&QListWidget::currentRowChanged,this,[this](int row){
            canvas_->setSelected(row);
            removeMark_->setEnabled(row>=0);
        });
        connect(move_,&QPushButton::toggled,this,[this](bool moving){
            if (current()<0) return;
            if (!moving) segments_[current()].awaitingAlignment = false;
            else canvas_->keepView();
            refresh();
        });
        connect(scale_,&QDoubleSpinBox::valueChanged,this,[this](double value){
            segments_[current()].scale = value;
            refresh();
        });
        connect(angle_,&QDoubleSpinBox::valueChanged,this,[this](double value){
            segments_[current()].angle = value;
            refresh();
        });
        connect(snap_,&QCheckBox::toggled,this,[this](bool enabled){
            if (enabled) correctCurrent();
            refresh();
        });
        connect(correct_,&QPushButton::clicked,this,[this]{
            const auto corrected = correctCurrent();
            refresh(marksView_->currentRow());
            status_->setText(QStringLiteral("本段 %1 个点靠近清晰弹痕，已校正。").arg(corrected));
        });
        connect(undo_,&QPushButton::clicked,this,[this]{ undoMark(); });
        connect(removeMark_,&QPushButton::clicked,this,[this]{ eraseMark(marksView_->currentRow()); });
        connect(generate_,&QPushButton::clicked,this,[this]{
            std::vector<QPointF> positions;
            for (const auto& dot : dots()) positions.push_back(dot.position);
            result = convertPoints(this,positions);
            if (result) accept();
        });
        connect(cancel,&QPushButton::clicked,this,&QDialog::reject);
        canvas_->click = [this](QPointF position){ addMark(position); };
        canvas_->dragImage = [this](QPointF delta){
            if (!move_->isChecked() || current()<0) return;
            segments_[current()].offset += delta;
            drawScene();
        };
        refresh();
        resize(1040,650);
    }

    std::optional<std::vector<BallisticStep>> result;

private:
    int current() const { return segmentsView_->currentRow(); }

    std::vector<Dot> dots() const {
        std::vector<Dot> result;
        for (size_t i=0; i<segments_.size(); ++i) {
            const auto& segment = segments_[i];
            const auto world = segment.imageToWorld();
            for (const auto& mark : segment.marks) {
                const auto position = snap_->isChecked() && mark.corrected ? *mark.corrected : mark.click;
                result.push_back({world.map(position),QString::number(result.size()+1),int(i)==current()});
            }
        }
        return result;
    }

    void addImages() {
        QFileDialog chooser(this,QStringLiteral("添加弹道分段图片"));
        chooser.setFileMode(QFileDialog::ExistingFiles);
        chooser.setOption(QFileDialog::DontUseNativeDialog);
        QStringList formats;
        for (const auto& extension : QImageReader::supportedImageFormats())
            formats.push_back(QStringLiteral("*.%1").arg(QString::fromLatin1(extension)));
        chooser.setNameFilter(QStringLiteral("图片 (%1)").arg(formats.join(' ')));
        if (chooser.exec()!=QDialog::Accepted) return;
        const int first = int(segments_.size());
        int unreadable = 0;
        for (const auto& path : chooser.selectedFiles()) {
            const auto image = readPicture(path);
            if (image.isNull()) {
                ++unreadable;
                continue;
            }
            Segment segment;
            segment.path = path;
            segment.size = image.size();
            segment.preview = image.width()>1600 || image.height()>1600
                ? image.scaled(1600,1600,Qt::KeepAspectRatio,Qt::SmoothTransformation) : image;
            segment.awaitingAlignment = !segments_.empty();
            segments_.push_back(std::move(segment));
            segmentsView_->addItem(QFileInfo(path).fileName());
        }
        if (first<int(segments_.size())) segmentsView_->setCurrentRow(first);
        if (unreadable>0)
            status_->setText(QStringLiteral("有 %1 张图片无法读取。%2").arg(unreadable).arg(status_->text()));
    }

    void selectImage() {
        if (current()<0) {
            picture_ = {};
            const QSignalBlocker block(move_);
            move_->setChecked(false);
            refresh(-1,true);
            return;
        }
        auto& segment = segments_[current()];
        // On its first visit, a new segment starts over the preceding image.
        if (!segment.positioned && current()>0) {
            const auto& preceding = segments_[current()-1];
            segment.offset = preceding.offset;
            segment.scale = preceding.scale;
            segment.angle = preceding.angle;
        }
        segment.positioned = true;
        picture_ = segment.preview.size()==segment.size ? segment.preview : readPicture(segment.path);
        if (picture_.size()!=segment.size) picture_ = {};
        {
            const QSignalBlocker scaleBlock(scale_), angleBlock(angle_), moveBlock(move_);
            scale_->setValue(segment.scale);
            angle_->setValue(segment.angle);
            move_->setChecked(segment.awaitingAlignment);
        }
        refresh(-1,true);
    }

    size_t correctCurrent() {
        if (current()<0 || picture_.isNull()) return 0;
        size_t corrected = 0;
        for (auto& mark : segments_[current()].marks) {
            mark.corrected = ballistic_marks::snapImpact(picture_,mark.click);
            if (mark.corrected) ++corrected;
        }
        return corrected;
    }

    void addMark(QPointF position) {
        if (current()<0 || move_->isChecked() || marksView_->count()>=runtime::ballistics::maxSteps+1) return;
        auto& segment = segments_[current()];
        const auto imagePosition = segment.imageToWorld().inverted().map(position);
        if (!QRectF(QPointF{},QSizeF(segment.size)).contains(imagePosition)) return;
        const auto corrected = snap_->isChecked() ? ballistic_marks::snapImpact(picture_,imagePosition) : std::nullopt;
        segment.marks.push_back({imagePosition,corrected,++nextSequence_});
        int row = -1;
        for (int i=0; i<=current(); ++i) row += int(segments_[i].marks.size());
        refresh(row);
        marksView_->scrollToItem(marksView_->currentItem());
    }

    void eraseMark(int row) {
        if (row<0) return;
        for (auto& segment : segments_) {
            if (row<int(segment.marks.size())) {
                segment.marks.erase(segment.marks.begin()+row);
                refresh();
                return;
            }
            row -= int(segment.marks.size());
        }
    }

    void undoMark() {
        size_t latest = 0;
        int lastRow = -1, row = 0;
        for (const auto& segment : segments_) {
            for (const auto& mark : segment.marks) {
                if (mark.sequence>latest) {
                    latest = mark.sequence;
                    lastRow = row;
                }
                ++row;
            }
        }
        eraseMark(lastRow);
    }

    void drawScene(bool reset = false) {
        std::vector<PhotoLayer> layers;
        layers.reserve(segments_.size());
        for (int i=0; i<int(segments_.size()); ++i) {
            const auto& segment = segments_[i];
            if (i==current() || !segment.positioned) continue;
            layers.push_back({segment.preview,QSizeF(segment.size),segment.imageToWorld(),1.,false});
        }
        if (current()>=0) {
            const auto& segment = segments_[current()];
            const double opacity = layers.empty() ? 1. : opacity_->value()/100.;
            layers.push_back({picture_.isNull()?segment.preview:picture_,QSizeF(segment.size),segment.imageToWorld(),opacity,true});
        }
        canvas_->setScene(std::move(layers),dots(),reset);
    }

    void refresh(int selected = -1, bool reset = false) {
        const auto points = dots();
        const Segment* active = current()<0 ? nullptr : &segments_[current()];
        for (int i=0; i<int(segments_.size()); ++i) {
            const auto& segment = segments_[i];
            const auto name = QFileInfo(segment.path).fileName();
            segmentsView_->item(i)->setText(QStringLiteral("%1. %2 · %3 点").arg(i+1).arg(name).arg(segment.marks.size()));
            segmentsView_->item(i)->setToolTip(segment.path);
        }
        {
            const QSignalBlocker block(marksView_);
            marksView_->clear();
            const auto origin = points.empty() ? QPointF{} : points.front().position;
            for (const auto& point : points) {
                const auto offset = point.position-origin;
                marksView_->addItem(QStringLiteral("%1.  X %2   Y %3")
                    .arg(point.label).arg(offset.x(),0,'f',1).arg(offset.y(),0,'f',1));
            }
            marksView_->setCurrentRow(selected);
        }
        const bool moving = move_->isChecked();
        move_->setEnabled(active!=nullptr);
        move_->setText(moving ? QStringLiteral("完成对齐") : QStringLiteral("移动图片"));
        scale_->setEnabled(active && moving);
        angle_->setEnabled(active && moving);
        opacity_->setEnabled(segments_.size()>1);
        correct_->setEnabled(active && snap_->isChecked() && !picture_.isNull() && !active->marks.empty());
        undo_->setEnabled(!points.empty());
        removeMark_->setEnabled(selected>=0);
        generate_->setEnabled(points.size()>=2 && !moving);
        canvas_->setMoveMode(moving);
        drawScene(reset);
        canvas_->setSelected(selected);

        QString message;
        if (!active) message = QStringLiteral("可一次添加多张图片，也可以逐段添加。");
        else if (moving) message = QStringLiteral("拖动当前图片，让重合弹痕接上。对齐后点击「完成对齐」。");
        else if (points.size()>=runtime::ballistics::maxSteps+1)
            message = QStringLiteral("已达到可保存的弹痕数量上限。");
        else message = QStringLiteral("左键标记当前图片的新增弹痕。添加下一段后，前面的图片和点位都会保留。");
        status_->setText(message);
    }

    QListWidget *segmentsView_, *marksView_;
    QLabel* status_;
    QPushButton *move_, *correct_, *undo_, *removeMark_, *generate_;
    QDoubleSpinBox *scale_, *angle_;
    QSlider* opacity_;
    QCheckBox* snap_;
    TraceCanvas* canvas_;
    QImage picture_;
    std::vector<Segment> segments_;
    size_t nextSequence_ = 0;
};

}

std::optional<std::vector<BallisticStep>> traceBallisticImages(QWidget* parent) {
    TraceDialog dialog(parent);
    if (dialog.exec()!=QDialog::Accepted) return std::nullopt;
    return std::move(dialog.result);
}
