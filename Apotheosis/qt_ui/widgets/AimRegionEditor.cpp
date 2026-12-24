#include "AimRegionEditor.h"
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

class AimRegionCanvas : public QWidget {
public:
    std::vector<control::AimRegion>* regions=nullptr;
    bool headOnly=false;
    std::function<void()> changed;
    explicit AimRegionCanvas(QWidget* parent=nullptr):QWidget(parent){setObjectName("aimRegionCanvas");setMinimumSize(240,440);}
    QRectF box()const{
        if(headOnly){const double side=std::min(width()*.78,double(height()-100));return {(width()-side)*.5,(height()-side)*.5,side,side};}
        return {width()*.2,32.,width()*.6,double(height()-56)};
    }
protected:
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.fillRect(rect(),QColor("#171b21"));const auto b=box();
        p.setPen(QPen(QColor("#64717e"),1,Qt::DashLine));p.drawRect(b);
        const double cx=b.center().x(),w=b.width(),h=b.height();
        p.setPen(QColor("#bac3ca"));p.drawText(QRectF(0,4,width(),22),Qt::AlignCenter,headOnly?QStringLiteral("头部检测框"):QStringLiteral("全身检测框（包含头部）"));
        p.setPen(QPen(QColor("#3d4955"),2));p.setBrush(Qt::NoBrush);
        if(headOnly){
            p.drawEllipse(b.adjusted(w*.08,h*.04,-w*.08,-h*.04));
            p.drawLine(QPointF(cx-w*.22,b.top()+h*.42),QPointF(cx-w*.1,b.top()+h*.42));
            p.drawLine(QPointF(cx+w*.1,b.top()+h*.42),QPointF(cx+w*.22,b.top()+h*.42));
            p.drawLine(QPointF(cx-w*.12,b.top()+h*.72),QPointF(cx+w*.12,b.top()+h*.72));
        }else{
            p.drawEllipse(QPointF(cx,b.top()+h*.12),w*.14,w*.14);
            p.drawLine(QPointF(cx,b.top()+h*.2),QPointF(cx,b.top()+h*.58));
            for(double sign:{-1.,1.}){p.drawLine(QPointF(cx,b.top()+h*.26),QPointF(cx+sign*w*.3,b.top()+h*.5));p.drawLine(QPointF(cx,b.top()+h*.58),QPointF(cx+sign*w*.2,b.bottom()-h*.08));}
        }
        p.save();p.setClipRect(b);
        if(!regions){p.restore();return;}double total=0;for(const auto& r:*regions)total+=r.weight;
        for(size_t i=0;i<regions->size();++i){const auto& r=(*regions)[i];const QPointF c{b.left()+r.x*w,b.bottom()-r.y*h};
            const double radius=r.radius*w;const QColor color=i==size_t(selected_)?QColor("#dfbd77"):QColor("#72bdcf");
            p.setPen(QPen(color,1.5));QColor fill=color;fill.setAlpha(45);p.setBrush(fill);p.drawEllipse(c,radius,radius);if(radius==0){p.setBrush(color);p.drawEllipse(c,2.,2.);}
            p.setPen(QColor("#e5edf3"));p.drawText(QRectF(c.x()-40,c.y()-11,80,22),Qt::AlignCenter,QString::number(total>0?r.weight/total*100:0,'f',0)+"%");
        }
        p.restore();
    }
    void mousePressEvent(QMouseEvent* e)override{
        if(e->button()!=Qt::LeftButton||!regions)return;const auto b=box();selected_=-1;double best=1e20;
        for(size_t i=0;i<regions->size();++i){const auto& r=(*regions)[i];const QPointF c{b.left()+r.x*b.width(),b.bottom()-r.y*b.height()};
            const double d=QLineF(c,e->position()).length();if(d<=std::max(12.,r.radius*b.width())&&d<best){selected_=int(i);best=d;}}
        update();
    }
    void mouseMoveEvent(QMouseEvent* e)override{
        if(!(e->buttons()&Qt::LeftButton)||!regions||selected_<0||selected_>=int(regions->size()))return;
        const auto b=box();auto& r=(*regions)[selected_];r.x=std::clamp((e->position().x()-b.left())/b.width(),0.,1.);
        r.y=std::clamp((b.bottom()-e->position().y())/b.height(),0.,1.);update();if(changed)changed();
    }
private:int selected_=-1;
};

AimRegionEditor::AimRegionEditor(QWidget* parent):QWidget(parent){
    setAutoFillBackground(true);auto palette=this->palette();palette.setColor(QPalette::Window,QColor("#191b20"));palette.setColor(QPalette::WindowText,QColor("#DCD7CA"));setPalette(palette);
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    enabled_=new QCheckBox(QStringLiteral("启用多区域概率瞄点"));enabled_->setObjectName("aimRegionsEnabled");layout->addWidget(enabled_);
    auto* body=new QHBoxLayout;canvas_=new AimRegionCanvas;canvas_->regions=&regions_;body->addWidget(canvas_,2);
    auto* right=new QVBoxLayout;table_=new QTableWidget(0,6);table_->setObjectName("aimRegionsTable");
    table_->setHorizontalHeaderLabels({"X","Y",QStringLiteral("半径"),QStringLiteral("权重"),QStringLiteral("概率"),QStringLiteral("操作")});
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);table_->verticalHeader()->hide();table_->setMinimumWidth(490);right->addWidget(table_);
    auto* buttons=new QHBoxLayout;auto* add=new QPushButton(QStringLiteral("添加区域"));add->setObjectName("aimRegionAdd");
    auto* normalize=new QPushButton(QStringLiteral("归一到 100%"));auto* reset=new QPushButton(QStringLiteral("恢复示例"));
    buttons->addWidget(add);buttons->addWidget(normalize);buttons->addWidget(reset);right->addLayout(buttons);
    summary_=new QLabel;summary_->setWordWrap(true);summary_->setStyleSheet("color:#c8c2b5;");right->addWidget(summary_);
    hint_=new QLabel(QStringLiteral("拖动圆圈可调整位置。X：0 左 → 1 右；Y：0 底 → 1 顶。半径按框短边计算。权重自动换算概率，每次新锁定抽取区域和点；切换延迟为 0 时保持，非 0 时按延迟重新抽样并平滑移动。半径设为 0 可固定在区域中心。开启后替代类别的随机 X/Y 区间；Y 就近按钮会在抽中的区域内选择离准星高度最近的位置。"));
    hint_->setWordWrap(true);right->addWidget(hint_);body->addLayout(right,3);layout->addLayout(body);
    connect(enabled_,&QCheckBox::toggled,this,[this]{changed();});
    connect(add,&QPushButton::clicked,this,[this]{if(regions_.size()>=16)return;regions_.push_back({.5,.5,.12,10});rebuild();changed();});
    connect(normalize,&QPushButton::clicked,this,[this]{double sum=0;for(const auto& r:regions_)sum+=r.weight;if(sum>0)for(auto& r:regions_)r.weight=r.weight/sum*100;updateValues();changed();});
    connect(reset,&QPushButton::clicked,this,[this]{regions_=headOnly_?std::vector<control::AimRegion>{{.5,.5,0,100}}:control::defaultAimRegions();rebuild();changed();});
    canvas_->changed=[this]{updateValues();changed();};load(false,control::defaultAimRegions());
}
void AimRegionEditor::load(bool enabled,const std::vector<control::AimRegion>& regions){
    loading_=true;regions_=regions;if(regions_.size()>16)regions_.resize(16);for(auto& r:regions_)r=control::cleanAimRegion(r);
    enabled_->setChecked(enabled);rebuild();loading_=false;
}
void AimRegionEditor::rebuild(){
    table_->setRowCount(0);table_->setRowCount(int(regions_.size()));
    for(int row=0;row<int(regions_.size());++row){
        for(int col=0;col<4;++col){auto* spin=new QDoubleSpinBox;spin->setDecimals(col==3?2:3);spin->setRange(0,col==3?10000:col==2?.5:1);spin->setSingleStep(col==3?1:.01);spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
            spin->setMinimumHeight(30);spin->setStyleSheet("QDoubleSpinBox { padding:0px 5px; margin:2px; min-height:26px; }");
            table_->setCellWidget(row,col,spin);connect(spin,&QDoubleSpinBox::valueChanged,this,[this,row,col](double value){if(loading_||row>=int(regions_.size()))return;
                auto& r=regions_[row];if(col==0)r.x=value;else if(col==1)r.y=value;else if(col==2)r.radius=value;else r.weight=value;updateValues();changed();});}
        table_->setCellWidget(row,4,new QLabel);
        auto* remove=new QPushButton(QStringLiteral("删除"));table_->setCellWidget(row,5,remove);connect(remove,&QPushButton::clicked,this,[this,row]{regions_.erase(regions_.begin()+row);rebuild();changed();});table_->setRowHeight(row,40);
    }updateValues();
}
void AimRegionEditor::updateValues(){
    double sum=0;for(const auto& r:regions_)sum+=r.weight;
    for(int row=0;row<int(regions_.size());++row){const auto& r=regions_[row];const double values[]{r.x,r.y,r.radius,r.weight};
        for(int col=0;col<4;++col){auto* spin=static_cast<QDoubleSpinBox*>(table_->cellWidget(row,col));QSignalBlocker block(spin);spin->setValue(values[col]);}
        static_cast<QLabel*>(table_->cellWidget(row,4))->setText(QString::number(sum>0?r.weight/sum*100:0,'f',1)+"%");}
    summary_->setText(sum>0?QStringLiteral("%1 个区域 · 权重合计 %2，实际概率合计 100%。").arg(regions_.size()).arg(sum,0,'f',2):QStringLiteral("没有有效权重：控制器使用原随机瞄点区间。"));canvas_->update();
}
void AimRegionEditor::changed(){if(!loading_&&onChanged)onChanged(enabled_->isChecked(),regions_);}

void AimRegionEditor::setHeadOnly(bool headOnly){
    headOnly_=headOnly;canvas_->headOnly=headOnly;canvas_->setProperty("headOnly",headOnly);canvas_->update();
    enabled_->setText(headOnly?QStringLiteral("启用头部区域与概率"):QStringLiteral("启用身体区域与概率"));
    hint_->setText((headOnly?QStringLiteral("头部类别：坐标只对应头部检测框，画布仅有头部。中心点为 X=0.5、Y=0.5；半径 0 即固定中心。"):
        QStringLiteral("身体类别：坐标对应全身检测框，可在头部、胸腹和腿部等位置设置区域。"))+
        QStringLiteral("拖动圆圈调整位置。X：0 左→1 右；Y：0 底→1 顶。半径按框短边计算，权重自动换算概率。切换延迟为 0 时保持初始抽样，非 0 时按概率平滑换点。"));
}
