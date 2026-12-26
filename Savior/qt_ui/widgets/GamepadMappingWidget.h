#pragma once
#include <QWidget>
#include <memory>
#include "janus/janus_proto.h"

class GamepadMappingWidget final : public QWidget {
    Q_OBJECT
public:
    explicit GamepadMappingWidget(QWidget* parent=nullptr);
    ~GamepadMappingWidget() override;
    void setConfiguration(const janus::GamepadConfig& config);
    janus::GamepadConfig configuration() const;
    void setPauseAimWhenSwapped(bool enabled);
signals:
    void configurationChanged();
    void pauseAimWhenSwappedChanged(bool enabled);
protected:
    bool eventFilter(QObject*,QEvent*) override;
private:
    friend struct GamepadMappingHarness;
    struct Impl;
    std::unique_ptr<Impl> m;
};
