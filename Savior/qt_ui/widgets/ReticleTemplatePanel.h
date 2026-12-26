#pragma once
#include <QWidget>
class QCheckBox;class QDoubleSpinBox;class QListWidget;class QLabel;class QPushButton;
class ReticleTemplatePanel : public QWidget {
public:
    explicit ReticleTemplatePanel(QWidget* parent=nullptr);
    void load();
private:
    void rebuild();void detail();void saveAnchor();void importTemplate();void removeTemplate();
    void autoFitCurrentTemplate();void captureLiveTemplate();
    QCheckBox* enabled_{};QDoubleSpinBox *scale_{},*x_{},*y_{};
    QListWidget* list_{};QLabel *preview_{},*status_{};
    QPushButton* remove_{};
    bool loading_=false;
};
