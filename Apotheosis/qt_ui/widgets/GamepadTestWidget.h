#pragma once
#include <QWidget>
#include <memory>

// Reads the controller Windows actually exposes, never simulated keyboard input.
class GamepadTestWidget final : public QWidget {
public:
    explicit GamepadTestWidget(QWidget* parent = nullptr);
    ~GamepadTestWidget() override;
protected:
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
    void changeEvent(QEvent*) override;
private:
    friend struct GamepadTestHarness;
    struct Impl;
    std::unique_ptr<Impl> m;
};
