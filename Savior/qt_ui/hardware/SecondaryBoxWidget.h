#pragma once
#include <QWidget>
class SecondaryBoxWidget : public QWidget {
public:
    explicit SecondaryBoxWidget(QWidget* parent=nullptr);
    void useNetworkTarget(const QString& ip,int port);
private:
    void load();
    struct Fields;
    Fields* m;
};
