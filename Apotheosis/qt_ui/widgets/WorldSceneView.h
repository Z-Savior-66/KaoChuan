#pragma once
#include "control/world_types.h"
#include "world_scene_motion.h"
#include <QPointF>
#include <QWidget>
class QTimer;class QShowEvent;class QHideEvent;

// A small software-rendered 3D scene. No OpenGL context or additional render thread.
class WorldSceneView : public QWidget {
public:
    explicit WorldSceneView(QWidget* parent = nullptr);
    void setScene(control::WorldView view, const control::WorldSettings& settings,
                  bool depthFresh, int sourceWidth, int sourceHeight);
    void setCameraView(bool camera);
    bool isCameraView() const { return cameraView_; }
protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
private:
    control::WorldView view_;
    control::WorldSettings settings_;
    int sourceWidth_ = 320, sourceHeight_ = 320;
    bool depthFresh_ = false, cameraView_ = false;
    double yaw_ = 0, pitch_ = .65, radius_ = 5.2;
    QPointF mouse_;
    WorldSceneMotion motion_;
    QTimer* renderTimer_;
};
