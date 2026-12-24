#include "hardware/HardwareActions.h"
#include <QTimer>
#include <chrono>
#include <exception>

HardwareActions::HardwareActions(QObject* parent) : QObject(parent) {
    m_timer = new QTimer(this);
    m_timer->setInterval(40);
    connect(m_timer, &QTimer::timeout, this, &HardwareActions::poll);
}

HardwareActions::~HardwareActions() {
    // Workers never capture widgets. Join before application globals are torn down.
    if (m_work.valid()) m_work.wait();
}

HardwareActions& HardwareActions::instance() {
    static HardwareActions actions;
    return actions;
}

bool HardwareActions::run(const QString& label, std::function<Result()> task) {
    if (busy()) return false;
    m_label = label;
    m_lastResult = {};
    try {
        m_work = std::async(std::launch::async, [task = std::move(task)] {
            try { return task(); }
            catch (const std::exception& e) { return Result{false, QString::fromUtf8(e.what())}; }
            catch (...) { return Result{false, QString::fromUtf8(u8"设备操作发生异常，请检查连接。")}; }
        });
    } catch (const std::exception& e) {
        emit finished(label, false, QString::fromUtf8(e.what()));
        return false;
    }
    emit busyChanged(true);
    emit started(label);
    m_timer->start();
    return true;
}

void HardwareActions::poll() {
    if (!busy() || m_work.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
    m_timer->stop();
    const Result result = m_work.get();
    m_lastResult = result;
    const QString label = m_label;
    emit busyChanged(false);
    emit finished(label, result.ok, result.message);
}
