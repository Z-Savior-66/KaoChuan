#pragma once

#include <QObject>
#include <QString>
#include <functional>
#include <future>
#include <optional>
#include "janus/janus_proto.h"

class QTimer;

// One shared lane for user initiated device work. No device waits on the UI thread.
class HardwareActions : public QObject {
    Q_OBJECT
public:
    struct Result {
        bool ok = false;
        QString message;
        QString boardState;
        std::optional<janus::NetworkConfig> network;
        bool reconnectRequired=false;
        std::optional<unsigned> boardMode;
    };
    explicit HardwareActions(QObject* parent = nullptr);
    ~HardwareActions() override;
    static HardwareActions& instance();
    bool busy() const { return m_work.valid(); }
    bool run(const QString& label, std::function<Result()> task);
    const Result& lastResult() const { return m_lastResult; }

signals:
    void started(const QString& label);
    void busyChanged(bool busy);
    void finished(const QString& label, bool ok, const QString& message);

private:
    void poll();
    QTimer* m_timer{};
    QString m_label;
    std::future<Result> m_work;
    Result m_lastResult;
};
