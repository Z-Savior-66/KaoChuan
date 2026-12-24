#pragma once
#include <QWidget>
#include <QStringList>
#include <string>
class QCheckBox;class QComboBox;class QLabel;class QPlainTextEdit;
class LuaPage:public QWidget {
    Q_OBJECT
public:
    explicit LuaPage(QWidget* parent=nullptr);
private slots:
    void importFiles(const QStringList& paths);
private:
    void load();
    void apply(bool run);
    void poll();
    bool saveCurrent();
    QPlainTextEdit *editor_{},*log_{};
    QCheckBox* enabled_{};QComboBox* stopKey_{},*scripts_{};QLabel* status_{};
    bool loading_=false;
    QString lastLog_;
    std::string loadedProfile_,loadedSource_,loadedId_;
};
