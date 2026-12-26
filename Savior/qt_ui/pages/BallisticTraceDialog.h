#pragma once

#include "runtime/ballistic_playback.h"
#include <QPointF>
#include <QString>
#include <QImage>
#include <optional>
#include <span>

class QWidget;

namespace ballistic_marks {

std::optional<QPointF> snapImpact(const QImage& source, QPointF click);
std::vector<BallisticStep> makeSteps(std::span<const QPointF> positions, double intervalMs,
                                    double xPixelsPerCount, double yPixelsPerCount, QString& error);

}

std::optional<std::vector<BallisticStep>> traceBallisticImages(QWidget* parent);
