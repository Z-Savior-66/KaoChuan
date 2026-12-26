#pragma once
#include <QObject>
#include <QString>
#include <thread>
class JanusNetBridge : public QObject {
    Q_OBJECT
public:
    explicit JanusNetBridge(QObject* parent=nullptr):QObject(parent){}
    ~JanusNetBridge() override;
    bool start(const QString& bindAddress,unsigned port,const QString& uuid);
    void stop();
signals:
    void statusChanged(const QString& text);
private:
    void run(std::stop_token stop,QString address,unsigned port,uint32_t uuid);
    void post(const QString& text);
    std::jthread worker_;
};
