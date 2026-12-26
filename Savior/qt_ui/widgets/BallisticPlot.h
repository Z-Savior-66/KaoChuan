#pragma once

#include "config/config.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

class BallisticPlot final : public QWidget {
public:
    explicit BallisticPlot(QWidget* parent = nullptr) : QWidget(parent) {
        setObjectName("ballisticTrajectoryPlot");
        setMinimumSize(300, 200);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMouseTracking(true);
    }

    void setSteps(const std::vector<BallisticStep>& steps) {
        points_ = {QPoint{}};
        time_ = {0};
        for (const auto& step : steps) {
            points_.push_back(points_.back() + QPoint(step.dx, step.dy));
            time_.push_back(time_.back() + step.waitMs);
        }
        if (autoFit_ && drag_ == Drag::None) fitTrajectory();
        update();
    }

    void setSelectedRow(int row) {
        selected_ = row + 1;
        update();
    }

    void setTimeView(bool enabled) {
        timeView_ = enabled;
        update();
    }

    void resetView() {
        autoFit_ = true;
        fitTrajectory();
        update();
    }

    QPointF markerPosition(int row) const {
        return toScreen(points_.at(row + 1));
    }

    std::function<void(int)> selectRow;
    std::function<void(int, QPoint)> movePoint;
    std::function<void(int, const std::vector<QPoint>&)> moveCurve;
    std::function<void()> finishMove;

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        if (autoFit_ && drag_ == Drag::None) fitTrajectory();
    }

    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setBrush(QColor("#17191d"));
        painter.setPen(QColor("#353740"));
        painter.drawRoundedRect(QRectF(rect()).adjusted(.5, .5, -.5, -.5), 7, 7);
        painter.setBrush(Qt::NoBrush);

        const auto plot = plotRect();
        if (plot.isEmpty()) return;
        painter.setFont(QFont(painter.font().family(), 8));
        if (timeView_) paintTime(painter, plot);
        else paintTrajectory(painter, plot);
    }

    void mousePressEvent(QMouseEvent* event) override {
        const auto at = event->position();
        if (!plotRect().contains(at)) return;
        if (timeView_) {
            if (event->button() == Qt::LeftButton && time_.size() > 1 && selectRow) {
                const auto plot = plotRect();
                const double time = (at.x() - plot.left()) / plot.width() * endTime();
                int best = 1;
                for (int i = 2; i < int(time_.size()); ++i)
                    if (std::abs(time_[i] - time) < std::abs(time_[best] - time)) best = i;
                selectRow(best - 1);
            }
            return;
        }
        if (event->button() == Qt::MiddleButton) {
            drag_ = Drag::Pan;
            autoFit_ = false;
            last_ = at;
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (event->button() != Qt::LeftButton) return;
        const int point = nearestPoint(at);
        if (point > 0 && point == selected_) {
            beginPoint(point,at);
        } else if (const auto hit = nearestSegment(at); hit.end > 0 && moveCurve) {
            beginCurve(hit,at);
        } else if (point > 0) {
            beginPoint(point,at);
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        const auto at = event->position();
        if (drag_ == Drag::Pan) {
            center_ -= (at - last_) / scale_;
            last_ = at;
            update();
        } else if (drag_ == Drag::Point) {
            sendPoint(at);
        } else if (drag_ == Drag::Curve) {
            sendCurve(at);
        } else if (!timeView_ && plotRect().contains(at) &&
            (nearestPoint(at) > 0 || nearestSegment(at).end > 0)) {
            setCursor(Qt::OpenHandCursor);
        } else {
            unsetCursor();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (drag_ == Drag::Pan && event->button() == Qt::MiddleButton) {
            drag_ = Drag::None;
        } else if (drag_ == Drag::Point && event->button() == Qt::LeftButton) {
            sendPoint(event->position());
            drag_ = Drag::None;
            if (finishMove) finishMove();
        } else if (drag_ == Drag::Curve && event->button() == Qt::LeftButton) {
            sendCurve(event->position());
            drag_ = Drag::None;
            curve_.clear();
            if (finishMove) finishMove();
        }
        if (drag_ == Drag::None) unsetCursor();
    }

    void leaveEvent(QEvent* event) override {
        QWidget::leaveEvent(event);
        if (drag_ == Drag::None) unsetCursor();
    }

    void wheelEvent(QWheelEvent* event) override {
        if (timeView_ || drag_ != Drag::None || !plotRect().contains(event->position())) {
            event->ignore();
            return;
        }
        const auto at = event->position();
        const auto pinned = fromScreen(at);
        const double steps = event->angleDelta().y() / 120.0;
        scale_ = std::clamp(scale_ * std::pow(1.22, steps), 0.000001, 36.0);
        center_ = pinned - (at - plotRect().center()) / scale_;
        autoFit_ = false;
        update();
        event->accept();
    }

private:
    enum class Drag { None, Point, Curve, Pan };

    struct SegmentHit {
        int end = -1;
        double progress = 0;
    };

    struct CurvePoint {
        QPoint position;
        double weight;
    };

    QRectF plotRect() const { return QRectF(rect()).adjusted(46, 23, -18, -31); }

    QPointF toScreen(const QPointF& source) const {
        return plotRect().center() + (source - center_) * scale_;
    }

    QPointF fromScreen(const QPointF& source) const {
        return center_ + (source - plotRect().center()) / scale_;
    }

    int endTime() const { return std::max(1, time_.back()); }

    void fitTrajectory() {
        int minX = 0, maxX = 0, minY = 0, maxY = 0;
        for (const auto& point : points_) {
            minX = std::min(minX, point.x());
            maxX = std::max(maxX, point.x());
            minY = std::min(minY, point.y());
            maxY = std::max(maxY, point.y());
        }
        center_ = {(minX + maxX) / 2.0, (minY + maxY) / 2.0};
        const auto plot = plotRect();
        const auto scaledX = std::max(1., plot.width() - 30) / std::max(18, maxX - minX);
        const auto scaledY = std::max(1., plot.height() - 30) / std::max(18, maxY - minY);
        scale_ = std::clamp(std::min(scaledX, scaledY), 0.000001, 36.0);
    }

    int nearestPoint(const QPointF& at) const {
        int nearest = -1;
        double distance = 9.0;
        for (int i = 1; i < int(points_.size()); ++i) {
            const auto delta = toScreen(points_[i]) - at;
            const double candidate = std::hypot(delta.x(), delta.y());
            if (candidate < distance || (candidate <= distance && i == selected_)) {
                nearest = i;
                distance = candidate;
            }
        }
        return nearest;
    }

    SegmentHit nearestSegment(QPointF at) const {
        SegmentHit hit;
        double closest = 9*9;
        for (int i = 1; i < int(points_.size()); ++i) {
            const auto start = toScreen(points_[i-1]);
            const auto direction = toScreen(points_[i])-start;
            const double square = QPointF::dotProduct(direction,direction);
            if (square < .01) continue;
            const double k = std::clamp(QPointF::dotProduct(at-start,direction)/square, 0., 1.);
            const auto offset = at-start-k*direction;
            const double distance = QPointF::dotProduct(offset,offset);
            if (distance < closest) {
                closest = distance;
                hit = {i,k};
            }
        }
        return hit;
    }

    void beginPoint(int point, QPointF at) {
        drag_ = Drag::Point;
        grabbed_ = point;
        last_ = at-toScreen(points_[point]);
        if (selectRow) selectRow(point-1);
        setCursor(Qt::ClosedHandCursor);
    }

    void beginCurve(const SegmentHit& hit, QPointF at) {
        constexpr double radiusPixels = 38.;
        const auto pixels = [&](int first, int second) {
            const auto delta = points_[first]-points_[second];
            return scale_*std::hypot(delta.x(),delta.y());
        };
        const auto weight = [](double traveled) {
            const double f = traveled/radiusPixels;
            return 1-f*f*(3-2*f);
        };
        const int left = std::max(1,hit.end-1);
        curve_.clear();
        double traveled = 0;
        int first = left;
        for (int i = left-1; i > 0; --i) {
            traveled += pixels(i,i+1);
            if (traveled >= radiusPixels) break;
            curve_.push_back({points_[i],weight(traveled)});
            first = i;
        }
        std::reverse(curve_.begin(),curve_.end());
        for (int i = left; i <= hit.end; ++i) curve_.push_back({points_[i],1.});
        traveled = 0;
        for (int i = hit.end+1; i < int(points_.size()); ++i) {
            traveled += pixels(i-1,i);
            if (traveled >= radiusPixels) break;
            curve_.push_back({points_[i],weight(traveled)});
        }
        firstCurveRow_ = first-1;
        last_ = at;
        drag_ = Drag::Curve;
        if (selectRow) selectRow((hit.progress >= .5 ? hit.end : left)-1);
        setCursor(Qt::ClosedHandCursor);
    }

    void sendCurve(QPointF at) {
        const auto delta = (at-last_)/scale_;
        const QPointF movement{std::clamp(delta.x(),-4096.,4096.), std::clamp(delta.y(),-4096.,4096.)};
        std::vector<QPoint> targets;
        targets.reserve(curve_.size());
        for (const auto& point : curve_)
            targets.push_back((QPointF(point.position)+movement*point.weight).toPoint());
        if (moveCurve) moveCurve(firstCurveRow_,targets);
    }

    void sendPoint(const QPointF& at) {
        if (grabbed_ <= 0 || grabbed_ >= int(points_.size()) || !movePoint) return;
        const auto target = fromScreen(at - last_);
        const auto current = points_[grabbed_];
        movePoint(grabbed_ - 1, {
            qRound(std::clamp(target.x(), current.x() - 4096., current.x() + 4096.)),
            qRound(std::clamp(target.y(), current.y() - 4096., current.y() + 4096.))
        });
    }

    static double tickStep(double units) {
        const double base = std::pow(10., std::floor(std::log10(std::max(1., units))));
        for (const double scale : {1., 2., 5., 10.})
            if (scale * base >= units) return scale * base;
        return 10. * base;
    }

    void paintTrajectory(QPainter& painter, const QRectF& plot) const {
        const auto min = fromScreen(plot.topLeft());
        const auto max = fromScreen(plot.bottomRight());
        const double step = tickStep(58. / scale_);
        for (double x = std::ceil(min.x() / step) * step; x <= max.x(); x += step) {
            const double sx = toScreen({x, 0}).x();
            painter.setPen(x == 0 ? QColor("#71624a") : QColor("#2b2c32"));
            painter.drawLine(QPointF(sx, plot.top()), QPointF(sx, plot.bottom()));
            painter.setPen(QColor("#a8a196"));
            painter.drawText(QRectF(sx - 34, plot.bottom() + 4, 68, 13), Qt::AlignHCenter, QString::number(x, 'f', 0));
        }
        for (double y = std::ceil(min.y() / step) * step; y <= max.y(); y += step) {
            const double sy = toScreen({0, y}).y();
            painter.setPen(y == 0 ? QColor("#71624a") : QColor("#2b2c32"));
            painter.drawLine(QPointF(plot.left(), sy), QPointF(plot.right(), sy));
            painter.setPen(QColor("#a8a196"));
            painter.drawText(QRectF(4, sy - 7, plot.left() - 12, 15), Qt::AlignRight, QString::number(y, 'f', 0));
        }
        painter.setPen(QColor("#a8a196"));
        painter.drawText(QPointF(plot.left(), 16), QStringLiteral("Y ↓"));
        painter.drawText(QPointF(plot.right() - 15, height() - 5), QStringLiteral("X →"));

        painter.save();
        painter.setClipRect(plot.adjusted(-1, -1, 1, 1));
        QPainterPath path(toScreen({}));
        for (size_t i = 1; i < points_.size(); ++i) path.lineTo(toScreen(points_[i]));
        painter.setPen(QPen(QColor("#d5b56b"), 1.7));
        painter.drawPath(path);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#d5b56b"));
        if (points_.size() <= 500)
            for (size_t i = 1; i < points_.size(); ++i) painter.drawEllipse(toScreen(points_[i]), 2., 2.);
        painter.setBrush(QColor("#92bcb6"));
        painter.drawEllipse(toScreen({}), 3.5, 3.5);
        if (selected_ > 0 && selected_ < int(points_.size())) {
            const QPointF point = toScreen(points_[selected_]);
            painter.setPen(QPen(QColor("#f6d784"), 2.4));
            painter.drawLine(toScreen(points_[selected_ - 1]), point);
            painter.setPen(QPen(QColor("#191a20"), 1.5));
            painter.setBrush(QColor("#f8dc90"));
            painter.drawEllipse(point, 5., 5.);
        }
        painter.restore();
    }

    void paintTime(QPainter& painter, const QRectF& plot) const {
        const double finish = endTime();
        int minValue = 0, maxValue = 0;
        for (const auto& point : points_) {
            minValue = std::min({minValue, point.x(), point.y()});
            maxValue = std::max({maxValue, point.x(), point.y()});
        }
        const double padding = std::max(3., (maxValue - minValue) * .08);
        const double bottom = minValue - padding;
        const double top = maxValue + padding;
        auto xAt = [&](double t) { return plot.left() + plot.width() * t / finish; };
        auto yAt = [&](double v) { return plot.bottom() - plot.height() * (v - bottom) / (top - bottom); };
        const double step = tickStep(57. * finish / plot.width());
        for (double t = 0; t <= finish; t += step) {
            const double x = xAt(t);
            painter.setPen(QColor("#2b2c32"));
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
            painter.setPen(QColor("#a8a196"));
            painter.drawText(QRectF(x - 29, plot.bottom() + 4, 58, 14), Qt::AlignHCenter, QString::number(t, 'f', 0));
        }
        const double valueStep = tickStep(38. * (top - bottom) / plot.height());
        for (double v = std::ceil(bottom / valueStep) * valueStep; v <= top; v += valueStep) {
            const double y = yAt(v);
            painter.setPen(v == 0 ? QColor("#71624a") : QColor("#2b2c32"));
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            painter.setPen(QColor("#a8a196"));
            painter.drawText(QRectF(4, y - 7, plot.left() - 12, 15), Qt::AlignRight, QString::number(v, 'f', 0));
        }
        painter.setPen(QColor("#a8a196"));
        painter.drawText(QPointF(plot.right() - 16, height() - 5), QStringLiteral("ms"));
        const bool selected = selected_ > 0 && selected_ < int(time_.size());
        if (selected) {
            const auto x = xAt(time_[selected_]);
            painter.setPen(QPen(QColor("#88827a"), 1, Qt::DashLine));
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        }
        for (const bool horizontal : {true, false}) {
            const QColor color(horizontal ? "#e2bd70" : "#8bbdb8");
            QPainterPath path(QPointF(plot.left(), yAt(0)));
            const auto value = [horizontal](const QPoint& point) { return horizontal ? point.x() : point.y(); };
            for (size_t i = 1; i < points_.size(); ++i) {
                path.lineTo(xAt(time_[i]), yAt(value(points_[i - 1])));
                path.lineTo(xAt(time_[i]), yAt(value(points_[i])));
            }
            painter.setPen(QPen(color, 1.7));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(path);
            painter.drawText(QPointF(plot.left() + (horizontal ? 0 : 24), 16),
                             horizontal ? QStringLiteral("X") : QStringLiteral("Y"));
            if (selected) {
                painter.setBrush(color);
                painter.setPen(Qt::NoPen);
                painter.drawEllipse(QPointF(xAt(time_[selected_]), yAt(value(points_[selected_]))), 3.4, 3.4);
            }
        }
    }

    std::vector<QPoint> points_{QPoint{}};
    std::vector<int> time_{0};
    std::vector<CurvePoint> curve_;
    QPointF center_;
    QPointF last_;
    double scale_ = 1.;
    int selected_ = 0;
    int grabbed_ = 0;
    int firstCurveRow_ = 0;
    Drag drag_ = Drag::None;
    bool autoFit_ = true;
    bool timeView_ = false;
};

