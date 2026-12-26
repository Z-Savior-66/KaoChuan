#pragma once
#include "control/aim_regions.h"
#include <QWidget>
#include <functional>
class QCheckBox;class QTableWidget;class QLabel;
class AimRegionCanvas;
class AimRegionEditor : public QWidget {
public:
    explicit AimRegionEditor(QWidget* parent=nullptr);
    void load(bool enabled,const std::vector<control::AimRegion>& regions);
    void setHeadOnly(bool headOnly);
    std::function<void(bool,const std::vector<control::AimRegion>&)> onChanged;
private:
    void rebuild();void updateValues();void changed();
    QCheckBox* enabled_;QTableWidget* table_;QLabel *summary_,*hint_;AimRegionCanvas* canvas_;
    std::vector<control::AimRegion> regions_;
    bool loading_=false;
    bool headOnly_=false;
};
