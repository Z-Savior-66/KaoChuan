#pragma once
#include <QPainter>
#include <QPixmap>

namespace GamepadArtwork {
// Fixed front product render. All interactive coordinates derive from this crop.
inline QRectF sourceRect(){return {96,32,1344,960};}
inline const QPixmap& image(){static const QPixmap value(QStringLiteral(":/assets/gamepad/xbox-front.png"));return value;}
inline QPointF sourcePoint(int id){
    switch(id){
    case 0:return {607,560};case 1:return {607,680};case 2:return {548,623};case 3:return {666,623};
    case 4:return {858,423};case 5:return {678,423};case 6:case 100:return {455,438};case 7:case 101:return {928,623};
    case 8:return {462,211};case 9:return {1086,211};case 10:return {768,300};
    case 12:return {1090,510};case 13:return {1176,427};case 14:return {1001,427};case 15:return {1094,347};
    case 16:return {444,126};case 17:return {1093,126};default:return {607,623};
    }
}
inline QPointF point(int id,QRectF target){auto p=sourcePoint(id);const auto source=sourceRect();return {target.x()+(p.x()-source.x())*target.width()/source.width(),target.y()+(p.y()-source.y())*target.height()/source.height()};}
inline void draw(QPainter& painter,QRectF target){painter.save();painter.setRenderHint(QPainter::SmoothPixmapTransform);painter.drawPixmap(target,image(),sourceRect());painter.restore();}
}
