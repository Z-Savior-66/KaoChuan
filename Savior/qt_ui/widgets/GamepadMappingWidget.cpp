#include "widgets/GamepadMappingWidget.h"
#include "widgets/GamepadArtwork.h"
#include <QGridLayout>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFormLayout>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <array>
#include <functional>
#include <vector>

namespace {
QString zh(const char* value){return QString::fromUtf8(value);}
constexpr int LeftStick=100,RightStick=101,Dpad=102;
const QStringList actionLabels={zh(u8"十字键 ↑"),zh(u8"十字键 ↓"),zh(u8"十字键 ←"),zh(u8"十字键 →"),QStringLiteral("Start"),QStringLiteral("Back"),zh(u8"LS · 摇杆按下"),zh(u8"RS · 摇杆按下"),QStringLiteral("LB"),QStringLiteral("RB"),QStringLiteral("Guide"),QString(),QStringLiteral("A"),QStringLiteral("B"),QStringLiteral("X"),QStringLiteral("Y"),QStringLiteral("LT"),QStringLiteral("RT")};
const QStringList mouseNames={zh(u8"鼠标左键"),zh(u8"鼠标右键"),zh(u8"鼠标中键"),zh(u8"鼠标侧键 1"),zh(u8"鼠标侧键 2"),zh(u8"滚轮向上"),zh(u8"滚轮向下")};
unsigned mouseOffset(int index){return index<5?GP_MOUSE+index:GP_WHEEL+index-5;}
int swapAction(int action,bool swapped){if(!swapped)return action;return action==12?17:action==17?12:action==14?16:action==16?14:action;}
int alternateOffset(int action){return action==14 || action==15?GP_KEYS+action+4:gp_second_offset(action);}
void fillKeys(QComboBox* box){
    box->addItem(zh(u8"未绑定"),0);
    box->addItem(zh(u8"波浪键（~ / `）"),0x35);
    for(int k=0;k<26;k++)box->addItem(QString(QChar('A'+k)),4+k);
    for(int k=0;k<10;k++)box->addItem(QString::number((k+1)%10),0x1e+k);
    const std::pair<const char*,int> keys[]={{"Enter",0x28},{"Esc",0x29},{"Backspace",0x2a},{"Tab",0x2b},{"Space",0x2c},{"-",0x2d},{"=",0x2e},{"[",0x2f},{"]",0x30},{"\\",0x31},{";",0x33},{"'",0x34},{",",0x36},{".",0x37},{"/",0x38},{"Caps Lock",0x39},{"Insert",0x49},{"Home",0x4a},{"Page Up",0x4b},{"Delete",0x4c},{"End",0x4d},{"Page Down",0x4e},{"Right",0x4f},{"Left",0x50},{"Down",0x51},{"Up",0x52},{"Left Ctrl",0xe0},{"Left Shift",0xe1},{"Left Alt",0xe2},{"Left Win",0xe3},{"Right Ctrl",0xe4},{"Right Shift",0xe5},{"Right Alt",0xe6},{"Right Win",0xe7}};
    for(auto item:keys)box->addItem(QString::fromLatin1(item.first),item.second);
    for(int k=0;k<12;k++)box->addItem(QStringLiteral("F%1").arg(k+1),0x3a+k);
}
void fillInputs(QComboBox* box){
    fillKeys(box);box->insertSeparator(box->count());
    for(int i=0;i<7;i++)box->addItem(mouseNames[i],GP_INPUT_MOUSE_LEFT+i);
    box->addItem(zh(u8"鼠标上移"),GP_INPUT_MOUSE_UP);box->addItem(zh(u8"鼠标下移"),GP_INPUT_MOUSE_DOWN);
    box->addItem(zh(u8"鼠标左移"),GP_INPUT_MOUSE_MOVE_LEFT);box->addItem(zh(u8"鼠标右移"),GP_INPUT_MOUSE_MOVE_RIGHT);
}
void selectData(QComboBox* box,int value){
    const QSignalBlocker blocker(box);int index=box->findData(value);
    if(index<0){box->addItem(QStringLiteral("HID 0x%1").arg(value,2,16,QLatin1Char('0')),value);index=box->count()-1;}box->setCurrentIndex(index);
}
int hidKey(const QKeyEvent* event){
    const int k=event->key();if(k>=Qt::Key_A && k<=Qt::Key_Z)return 4+k-Qt::Key_A;
    if(k>=Qt::Key_1 && k<=Qt::Key_9)return 0x1e+k-Qt::Key_1;if(k==Qt::Key_0)return 0x27;
    if(k>=Qt::Key_F1 && k<=Qt::Key_F12)return 0x3a+k-Qt::Key_F1;
    switch(k){case Qt::Key_Return:case Qt::Key_Enter:return 0x28;case Qt::Key_Backspace:return 0x2a;case Qt::Key_Tab:case Qt::Key_Backtab:return 0x2b;case Qt::Key_Space:return 0x2c;case Qt::Key_CapsLock:return 0x39;
    case Qt::Key_QuoteLeft:case Qt::Key_AsciiTilde:return 0x35;
    case Qt::Key_Right:return 0x4f;case Qt::Key_Left:return 0x50;case Qt::Key_Down:return 0x51;case Qt::Key_Up:return 0x52;
    case Qt::Key_Control:return event->nativeScanCode()==0x11d?0xe4:0xe0;case Qt::Key_Shift:return event->nativeScanCode()==0x36?0xe5:0xe1;case Qt::Key_Alt:return event->nativeScanCode()==0x138?0xe6:0xe2;
    case Qt::Key_Insert:return 0x49;case Qt::Key_Home:return 0x4a;case Qt::Key_PageUp:return 0x4b;case Qt::Key_Delete:return 0x4c;case Qt::Key_End:return 0x4d;case Qt::Key_PageDown:return 0x4e;
    default:return -1;}
}
class MapCanvas final : public QWidget {
public:
    std::function<void(QPainter&)> draw;
    std::function<void(QPointF,bool)> pointer;
    explicit MapCanvas(QWidget* parent):QWidget(parent){setMinimumSize(580,400);setMouseTracking(true);}
    double scale() const{return qMin(width()/900.0,height()/590.0);}
    QPointF origin() const{return {(width()-900*scale())/2,(height()-590*scale())/2};}
    void paintEvent(QPaintEvent*) override{QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.translate(origin());p.scale(scale(),scale());if(draw)draw(p);}
    void mouseMoveEvent(QMouseEvent* event) override{if(pointer)pointer((event->position()-origin())/scale(),false);}
    void mousePressEvent(QMouseEvent* event) override{if(event->button()==Qt::LeftButton && pointer)pointer((event->position()-origin())/scale(),true);}
    void leaveEvent(QEvent*) override{if(pointer)pointer({-1,-1},false);}
};
}

struct GamepadMappingWidget::Impl {
    GamepadMappingWidget* owner;
    janus::GamepadConfig config=janus::defaultGamepad();
    int selected=12,hover=-1,recordSource=0;bool preview=false,recording=false,advanced=false;
    MapCanvas* canvas{};QLabel *title{},*description{},*sources{},*switchSummary{},*captureHint{};
    QStackedWidget* inspector{};QWidget* buttonsPage{};
    std::array<QComboBox*,GP_EXTRA_SWITCH_COUNT> extraSwitch{};QComboBox* realInput{};QComboBox *forceNormal{},*forceSwapped{};
    std::array<QSpinBox*,GP_SWAP_DELAY_COUNT> switchDelays{};
    QComboBox *keyboard{},*alternate{},*third{},*stickSource{},*switchKey{},*walkKey{};
    QWidget *alternateRow{},*thirdRow{},*mouseExtras{};QPushButton *capture{},*alternateCapture{},*thirdCapture{},*previewButton{},*advancedButton{};
    std::array<QCheckBox*,7> mouse{};
    std::array<QComboBox*,4> movement{},dpad{},dpadAlternate{};
    QWidget *movementFields{},*mouseFields{};
    QCheckBox *invertX{},*invertY{};QSpinBox* walkPercent{};
    QCheckBox* pauseAim{};
    struct Hotspot {int id;QRectF rect;};
    std::vector<Hotspot> hits;
    explicit Impl(GamepadMappingWidget* widget):owner(widget){}
    QString keyName(int code) const{int index=keyboard->findData(code);return index<0?QStringLiteral("HID %1").arg(code,2,16,QLatin1Char('0')):keyboard->itemText(index);}
    unsigned stickOffset(int id) const {if(preview)id=id==LeftStick?RightStick:LeftStick;return id==LeftStick?GP_FORWARD:GP_RIGHT_INPUTS;}
    bool basic(int id) const{return id==LeftStick || id==RightStick || id==6 || id==7 || id==8 || id==9 || (id>=12 && id<=17);}
    QString sourceFor(int id) const{
        if(id==Dpad)return zh(u8"↑ ↓ ← → · 点击方向分别设置");
        if(id==LeftStick || id==RightStick){const unsigned at=stickOffset(id);bool mouse=true;for(int i=0;i<4;i++)mouse&=config[at+i]==GP_INPUT_MOUSE_UP+i;if(mouse)return zh(u8"鼠标上移 / 下移 / 左移 / 右移");return QStringLiteral("%1 / %2 / %3 / %4").arg(keyName(config[at]),keyName(config[at+1]),keyName(config[at+2]),keyName(config[at+3]));}
        const int base=swapAction(id,preview);QStringList labels;
        if(config[GP_KEYS+base])labels<<keyName(config[GP_KEYS+base]);
        const int second=alternateOffset(base);if(second>=0 && config[second])labels<<keyName(config[second]);
        if(base==15 && config[GP_Y_THIRD])labels<<keyName(config[GP_Y_THIRD]);
        if(base==14 && config[GP_X_THIRD])labels<<keyName(config[GP_X_THIRD]);
        for(int i=0;i<7;i++)if(config[mouseOffset(i)]==base)labels<<mouseNames[i];
        labels.removeDuplicates();return labels.isEmpty()?zh(u8"未绑定 · 点击设置"):labels.join(QStringLiteral(" / "));
    }
    void setInput(int action,int source,int code){
        const int at=source==2?(action==15?GP_Y_THIRD:action==14?GP_X_THIRD:-1):source==1?alternateOffset(action):GP_KEYS+action;if(at<0)return;
        if(!source && !config[at])for(int i=0;i<7;i++)if(config[mouseOffset(i)]==action){config[mouseOffset(i)]=255;break;}
        config[at]=static_cast<uint8_t>(code);changed();
    }
    void changed(){refresh();emit owner->configurationChanged();}
    void refresh(){
        for(unsigned i=0;i<switchDelays.size();++i)if(auto* delay=switchDelays[i]){QSignalBlocker block(delay);delay->setValue(config[GP_SWAP_DELAY+2*i]|(int(config[GP_SWAP_DELAY+2*i+1])<<8));}
        recording=false;capture->setText(zh(u8"录入键盘 / 鼠标按键"));alternateCapture->setText(zh(u8"录入第二个输入"));thirdCapture->setText(zh(u8"录入第三个输入"));
        title->setText(selected==LeftStick?zh(u8"LS  左摇杆"):selected==RightStick?zh(u8"RS  右摇杆"):selected==Dpad?zh(u8"十字方向键"):actionLabels.value(selected));
        sources->setText(sourceFor(selected));
        description->setText(preview?zh(u8"正在预览切换后的布局。返回基础布局即可编辑。"):
            (selected>=100?zh(u8"每个方向独立设置，可选择键盘键、鼠标按键或鼠标移动方向。十字键不参与摇杆控制。"):
             zh(u8"设置哪些键盘键或鼠标键触发这个手柄按键，可同时保留多个输入。")));
        inspector->setEnabled(!preview);capture->setVisible(selected<100);capture->setEnabled(!preview && selected<100);
        if(selected<100){
            inspector->setCurrentIndex(0);const int base=swapAction(selected,preview);
            int primary=config[GP_KEYS+base];if(!primary)for(int i=0;i<7;i++)if(config[mouseOffset(i)]==base){primary=GP_INPUT_MOUSE_LEFT+i;break;}
            const int second=alternateOffset(base);
            selectData(keyboard,primary);alternateRow->setVisible(second>=0 && (advanced || gp_second_offset(base)>=0 || base==15));thirdRow->setVisible(base==15||base==14);mouseExtras->setVisible(advanced);
            if(second>=0)selectData(alternate,config[second]);
            if(base==15||base==14)selectData(third,config[base==15?GP_Y_THIRD:GP_X_THIRD]);
            for(int i=0;i<7;i++){const QSignalBlocker block(mouse[i]);mouse[i]->setChecked(config[mouseOffset(i)]==base);}
        }else if(selected==Dpad){inspector->setCurrentIndex(2);for(int i=0;i<4;i++){selectData(dpad[i],config[GP_KEYS+i]);selectData(dpadAlternate[i],config[gp_second_offset(i)]);}}
        else {
            inspector->setCurrentIndex(1);const auto at=stickOffset(selected);const uint8_t wasd[]={0x1a,0x16,4,7};bool allMouse=true,allKeys=true;for(int i=0;i<4;i++){allMouse&=config[at+i]==GP_INPUT_MOUSE_UP+i;allKeys&=config[at+i]==wasd[i];}
            selectData(stickSource,allMouse?1:allKeys?0:2);movementFields->show();mouseFields->setVisible(advanced);
            for(int i=0;i<4;i++)selectData(movement[i],config[at+i]);selectData(walkKey,config[GP_WALK_KEY]);
            walkKey->setVisible(advanced);walkPercent->setVisible(advanced);
            const QSignalBlocker a(invertX),b(invertY),c(walkPercent);invertX->setChecked(config[GP_FLAGS]&2);invertY->setChecked(config[GP_FLAGS]&1);walkPercent->setValue(config[GP_WALK_PERCENT]);
        }
        selectData(switchKey,config[GP_SWAP_MOUSE]?256+config[GP_SWAP_MOUSE]:config[GP_SWAP_KEY]);
        for(unsigned i=0;i<extraSwitch.size();i++)selectData(extraSwitch[i],config[GP_SWITCH_INPUTS+i]);
        selectData(realInput,config[GP_REAL_INPUT_POLICY]);selectData(forceNormal,config[GP_FORCE_NORMAL]);selectData(forceSwapped,config[GP_FORCE_SWAPPED]);
        switchSummary->setText(zh(u8"左右摇杆、A / RT、X / LT 同时交换\n灵敏度、起动补偿等使用“型号与响应”中的切换后独立设置。\nB 与其他按键保持各自映射。\n按一次切换，再按一次恢复。"));
        captureHint->setVisible(recording);canvas->update();
    }
    void draw(QPainter& p){
        hits.clear();const QColor gold("#D5B56B"),muted("#8E887A"),ink("#F0EDE6"),edge("#302E28");
        p.setBrush(QColor("#141416"));p.setPen(QPen(edge,1));p.drawRoundedRect(QRectF(1,1,898,588),20,20);
        auto text=[&](QRectF rect,const QString& value,int size,QColor color,int align=Qt::AlignLeft|Qt::AlignVCenter){QFont font=owner->font();font.setPixelSize(size);p.setFont(font);p.setPen(color);p.drawText(rect,align,value);};
        text({28,20,590,26},zh(u8"手柄映射"),19,ink);text({28,50,780,24},zh(u8"选择手柄上的按键，设置它接收的键鼠输入"),12,muted);
        const QRectF artwork(214,166,476,357);GamepadArtwork::draw(p,artwork);
        auto button=[&](int id,double radius){
            if(!advanced && !basic(id))return;const auto at=GamepadArtwork::point(id,artwork);
            const QRectF rect(at.x()-radius,at.y()-radius,radius*2,radius*2);hits.push_back({id,rect});
            if(selected==id || hover==id){p.setBrush(QColor(213,181,107,28));p.setPen(QPen(gold,1.8));p.drawEllipse(rect);p.setPen(QPen(QColor(213,181,107,35),5));p.drawEllipse(rect.adjusted(-3,-3,3,3));}
        };
        for(int id:{0,1,2,3,4,5,8,9,10,12,13,14,15,16,17})button(id,id<4?11:id==8||id==9?19:17);
        button(LeftStick,31);button(RightStick,31);
        struct Callout {int id;QPointF anchor;double y;bool right;const char* label;};
        const Callout labels[]={{16,{333,124},100,false,"LT  /  左扳机"},{8,{333,163},164,false,"LB  /  左肩键"},{LeftStick,{339,253},228,false,"LS  /  左摇杆"},{5,{412,228},295,false,"Back  /  返回"},{Dpad,{380,344},365,false,"十字方向键"},{6,{339,253},445,false,"LS / L3 · 左摇杆按下"},{17,{575,124},100,true,"RT  /  右扳机"},{9,{575,163},164,true,"RB  /  右肩键"},{15,{569,225},228,true,"Y"},{14,{539,258},288,true,"X"},{13,{601,258},348,true,"B"},{12,{569,291},408,true,"A"},{RightStick,{529,346},468,true,"RS  /  右摇杆"}};
        for(auto c:labels){
            if(!advanced && !basic(c.id))continue;
            QRectF rect(c.right?699:22,c.y,180,53);hits.push_back({c.id,rect});bool active=selected==c.id || hover==c.id;
            const double end=c.right?rect.left():rect.right(),bend=c.right?687:214;QPolygonF line;const auto anchor=GamepadArtwork::point(c.id,artwork);line<<anchor<<QPointF(bend,anchor.y())<<QPointF(bend,rect.center().y())<<QPointF(end,rect.center().y());p.setPen(QPen(active?gold:QColor("#504B40"),active?1.5:1));p.drawPolyline(line);
            p.setBrush(active?gold:QColor("#8E887A"));p.setPen(Qt::NoPen);p.drawEllipse(anchor,2.5,2.5);
            p.setBrush(active?QColor("#332D21"):QColor("#1D1D20"));p.drawRoundedRect(rect,8,8);
            text(rect.adjusted(12,3,-10,-25),zh(c.label),13,active?gold:ink);
            QString source=sourceFor(c.id);QFont f=owner->font();f.setPixelSize(11);p.setFont(f);source=QFontMetrics(f).elidedText(source,Qt::ElideRight,156);
            text(rect.adjusted(12,27,-10,-3),source,11,muted);
        }
        p.setBrush(QColor("#25221B"));p.setPen(QPen(gold,1));p.drawRoundedRect(QRectF(484,389,100,28),6,6);
        hits.push_back({7,{484,389,100,28}});text({484,389,100,28},zh(u8"RS / R3 按下"),11,selected==7?gold:muted,Qt::AlignCenter);
        if(advanced){hits.push_back({4,{421,424,94,26}});text({421,424,94,26},QStringLiteral("Start / ≡"),12,selected==4?gold:muted,Qt::AlignCenter);}
        text({245,523,420,24},preview?zh(u8"切换布局预览 · 左右摇杆 / A 与 RT / X 与 LT"):zh(u8"基础布局 · 金色表示当前选中的控件"),12,gold,Qt::AlignCenter);
        text({28,556,840,18},advanced?zh(u8"高级映射 · 十字键 / 菜单键 / 摇杆按下 / 多输入"):zh(u8"基础映射 · 十字键与菜单键默认未绑定，可在高级映射中设置"),11,muted,Qt::AlignCenter);
    }
};

GamepadMappingWidget::GamepadMappingWidget(QWidget* parent):QWidget(parent),m(std::make_unique<Impl>(this)){
    auto* outer=new QVBoxLayout(this);outer->setContentsMargins(10,10,10,10);outer->setSpacing(10);
    auto* toolbar=new QHBoxLayout;auto* heading=new QLabel(zh(u8"手柄设置"));heading->setStyleSheet(QStringLiteral("font-size:18px;font-weight:600;"));toolbar->addWidget(heading);toolbar->addStretch();
    m->advancedButton=new QPushButton(zh(u8"高级映射"));m->advancedButton->setCheckable(true);toolbar->addWidget(m->advancedButton);
    m->previewButton=new QPushButton(zh(u8"预览切换布局"));m->previewButton->setCheckable(true);toolbar->addWidget(m->previewButton);auto* defaults=new QPushButton(zh(u8"恢复默认映射"));toolbar->addWidget(defaults);outer->addLayout(toolbar);
    auto* columns=new QHBoxLayout;outer->addLayout(columns,1);m->canvas=new MapCanvas(this);columns->addWidget(m->canvas,1);
    auto* panel=new QWidget;panel->setObjectName(QStringLiteral("mappingInspector"));panel->setStyleSheet(QStringLiteral("QWidget#mappingInspector {background:#19191C;border:1px solid #35332D;border-radius:14px;}"));
    auto* inspectorScroll=new QScrollArea;inspectorScroll->setFixedWidth(322);inspectorScroll->setWidgetResizable(true);inspectorScroll->setFrameShape(QFrame::NoFrame);inspectorScroll->setWidget(panel);columns->addWidget(inspectorScroll);
    auto* form=new QVBoxLayout(panel);form->setContentsMargins(20,20,20,20);form->setSpacing(14);
    auto* eyebrow=new QLabel(zh(u8"当前控件"));eyebrow->setStyleSheet(QStringLiteral("color:#8E887A;font-size:11px;"));form->addWidget(eyebrow);
    m->title=new QLabel;m->title->setStyleSheet(QStringLiteral("font-size:21px;font-weight:600;"));form->addWidget(m->title);
    m->sources=new QLabel;m->sources->setWordWrap(true);m->sources->setStyleSheet(QStringLiteral("color:#D5B56B;background:#25221B;border-radius:8px;padding:10px;"));form->addWidget(m->sources);
    m->description=new QLabel;m->description->setWordWrap(true);m->description->setStyleSheet(QStringLiteral("color:#ABA697;font-size:12px;"));form->addWidget(m->description);
    m->capture=new QPushButton(zh(u8"录入键盘 / 鼠标按键"));form->addWidget(m->capture);m->captureHint=new QLabel(zh(u8"请按键盘键、鼠标键或滚动滚轮；Esc 取消。"));m->captureHint->setWordWrap(true);form->addWidget(m->captureHint);
    m->inspector=new QStackedWidget;form->addWidget(m->inspector);
    m->buttonsPage=new QWidget;auto* buttonsLayout=new QVBoxLayout(m->buttonsPage);buttonsLayout->setContentsMargins(0,0,0,0);
    m->keyboard=new QComboBox;fillInputs(m->keyboard);buttonsLayout->addWidget(new QLabel(zh(u8"输入来源 1")));buttonsLayout->addWidget(m->keyboard);
    m->alternateRow=new QWidget;auto* altLayout=new QVBoxLayout(m->alternateRow);altLayout->setContentsMargins(0,0,0,0);altLayout->addWidget(new QLabel(zh(u8"输入来源 2（任一触发）")));m->alternate=new QComboBox;fillInputs(m->alternate);m->alternate->setToolTip(zh(u8"任意一个来源按下，就触发同一个手柄按键。同时按住两个来源时，松开其中一个仍然保持，全部松开才释放；选择未绑定可关闭第二个来源。"));altLayout->addWidget(m->alternate);m->alternateCapture=new QPushButton(zh(u8"录入第二个输入"));altLayout->addWidget(m->alternateCapture);buttonsLayout->addWidget(m->alternateRow);
    m->thirdRow=new QWidget;auto* thirdLayout=new QVBoxLayout(m->thirdRow);thirdLayout->setContentsMargins(0,0,0,0);thirdLayout->addWidget(new QLabel(zh(u8"输入来源 3（任一触发）")));m->third=new QComboBox;fillInputs(m->third);m->third->setToolTip(zh(u8"X、Y 都支持三个来源。任意一个按下都触发，同时按住时要全部松开才释放。选择未绑定可关闭这个来源。"));thirdLayout->addWidget(m->third);m->thirdCapture=new QPushButton(zh(u8"录入第三个输入"));thirdLayout->addWidget(m->thirdCapture);buttonsLayout->addWidget(m->thirdRow);
    m->mouseExtras=new QWidget;auto* extras=new QVBoxLayout(m->mouseExtras);extras->setContentsMargins(0,0,0,0);extras->addWidget(new QLabel(zh(u8"附加鼠标输入（可多选）")));buttonsLayout->addWidget(m->mouseExtras);
    for(int i=0;i<7;i++){m->mouse[i]=new QCheckBox(mouseNames[i]);extras->addWidget(m->mouse[i]);connect(m->mouse[i],&QCheckBox::toggled,this,[this,i](bool checked){if(m->selected>=100 || m->preview)return;auto& value=m->config[mouseOffset(i)];if(checked)value=static_cast<uint8_t>(m->selected);else if(value==m->selected)value=255;m->changed();});}
    buttonsLayout->addStretch();m->inspector->addWidget(m->buttonsPage);
    auto* stickPage=new QWidget;auto* stickLayout=new QVBoxLayout(stickPage);stickLayout->setContentsMargins(0,0,0,0);
    m->stickSource=new QComboBox;m->stickSource->setToolTip(zh(u8"快速填写当前这根摇杆的四个方向；另一根摇杆保持不变。你也可以分别选择每个方向的输入。"));m->stickSource->addItem(zh(u8"预设：键盘 WASD"),0);m->stickSource->addItem(zh(u8"预设：鼠标移动上下左右"),1);m->stickSource->addItem(zh(u8"自定义四个方向"),2);stickLayout->addWidget(m->stickSource);
    m->movementFields=new QWidget;auto* moves=new QGridLayout(m->movementFields);moves->setHorizontalSpacing(12);moves->setVerticalSpacing(6);moves->setContentsMargins(0,0,0,0);
    const QStringList directions={zh(u8"向上"),zh(u8"向下"),zh(u8"向左"),zh(u8"向右")};
    for(int i=0;i<4;i++){m->movement[i]=new QComboBox;fillInputs(m->movement[i]);moves->addWidget(new QLabel(directions[i]),(i/2)*2,i%2);moves->addWidget(m->movement[i],(i/2)*2+1,i%2);m->movement[i]->setMinimumWidth(0);m->movement[i]->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);m->movement[i]->setMinimumContentsLength(4);connect(m->movement[i],&QComboBox::currentIndexChanged,this,[this,i]{if(m->preview)return;m->config[m->stickOffset(m->selected)+i]=static_cast<uint8_t>(m->movement[i]->currentData().toUInt());m->changed();});}
    m->walkKey=new QComboBox;fillKeys(m->walkKey);m->walkKey->setToolTip(zh(u8"按住这个键时，键盘映射的摇杆只推到设定幅度，用于游戏中的慢走。未绑定时不启用。"));moves->addWidget(m->walkKey,4,0);m->walkPercent=new QSpinBox;m->walkPercent->setRange(1,100);m->walkPercent->setSuffix(QStringLiteral(" %"));m->walkPercent->setToolTip(zh(u8"按住慢走键时，摇杆推到的最大幅度。例如 45% 表示只推到满幅的 45%，不是固定的游戏移动速度；游戏是否慢走由游戏自身决定。"));m->walkPercent->setPrefix(zh(u8"慢走 "));moves->addWidget(m->walkPercent,4,1);stickLayout->addWidget(m->movementFields);
    m->mouseFields=new QWidget;auto* mouseLayout=new QVBoxLayout(m->mouseFields);mouseLayout->setContentsMargins(0,0,0,0);
    auto* axisHint=new QLabel(zh(u8"鼠标向上 → 摇杆向上\n鼠标向下 → 摇杆向下\n鼠标向左 → 摇杆向左\n鼠标向右 → 摇杆向右"));mouseLayout->addWidget(axisHint);
    m->invertX=new QCheckBox(zh(u8"反转水平"));m->invertY=new QCheckBox(zh(u8"反转垂直"));mouseLayout->addWidget(m->invertX);mouseLayout->addWidget(m->invertY);stickLayout->addWidget(m->mouseFields);stickLayout->addStretch();m->inspector->addWidget(stickPage);
    auto* dpadPage=new QWidget;auto* dp=new QVBoxLayout(dpadPage);dp->setContentsMargins(0,0,0,0);
    auto* dpadHint=new QLabel(zh(u8"每个方向可设置两个来源，任意一个输入即可触发。"));dpadHint->setWordWrap(true);dp->addWidget(dpadHint);
    for(int i=0;i<4;i++){dp->addWidget(new QLabel(actionLabels[i]));m->dpad[i]=new QComboBox;fillInputs(m->dpad[i]);m->dpad[i]->setToolTip(zh(u8"输入来源 1"));dp->addWidget(m->dpad[i]);m->dpadAlternate[i]=new QComboBox;fillInputs(m->dpadAlternate[i]);m->dpadAlternate[i]->setToolTip(zh(u8"输入来源 2：与来源 1 任意一个按下都触发这个方向，不影响两根摇杆。"));dp->addWidget(m->dpadAlternate[i]);connect(m->dpad[i],&QComboBox::currentIndexChanged,this,[this,i]{if(!m->preview)m->setInput(i,false,m->dpad[i]->currentData().toInt());});connect(m->dpadAlternate[i],&QComboBox::currentIndexChanged,this,[this,i]{if(!m->preview)m->setInput(i,true,m->dpadAlternate[i]->currentData().toInt());});}dp->addStretch();m->inspector->addWidget(dpadPage);
    form->addStretch();auto* switchTitle=new QLabel(zh(u8"一键切换布局"));switchTitle->setStyleSheet(QStringLiteral("color:#D5B56B;font-weight:600;"));form->addWidget(switchTitle);
    auto makeSwitchRow=[this](QComboBox* combo,unsigned index){
        auto* row=new QWidget;auto* items=new QHBoxLayout(row);items->setContentsMargins(0,0,0,0);items->setSpacing(8);
        combo->setMinimumWidth(0);combo->setMinimumContentsLength(6);combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        auto* delay=new QSpinBox;delay->setObjectName(QStringLiteral("gamepadSwitchDelay%1").arg(index+1));delay->setRange(0,5000);delay->setSuffix(" ms");delay->setMinimumWidth(88);
        delay->setToolTip(zh(u8"仅此切换按键的延迟，0 为立即切换。等待期间仍用原布局和响应；松开不取消，再按同键取消，按其它切换键则采用新按键的延迟。同时按多个时按列表顺序选择。不同延迟需要 API 13 固件。"));
        m->switchDelays[index]=delay;items->addWidget(combo,1);items->addWidget(delay);
        connect(delay,&QSpinBox::valueChanged,this,[this,index](int value){const unsigned at=GP_SWAP_DELAY+2*index;m->config[at]=uint8_t(value);m->config[at+1]=uint8_t(value>>8);m->changed();});
        return row;
    };
    m->switchKey=new QComboBox;m->switchKey->setObjectName("gamepadPrimarySwitch");
    m->switchKey->setToolTip(zh(u8"使用接在 Janus 上的原始键鼠输入切换左右摇杆、A/RT、X/LT；按此行延迟生效。切换键仍会触发原映射动作，长按只触发一次。"));
    fillKeys(m->switchKey);for(int i=0;i<7;i++)m->switchKey->addItem(mouseNames[i],257+i);
    form->addWidget(new QLabel(zh(u8"切换按键 1 / 独立延迟")));form->addWidget(makeSwitchRow(m->switchKey,0));
    auto* moreSwitch=new QPushButton(zh(u8"更多布局切换按键（最多 8 个）"));moreSwitch->setCheckable(true);form->addWidget(moreSwitch);
    auto* switches=new QWidget;auto* switchLayout=new QVBoxLayout(switches);switchLayout->setContentsMargins(0,0,0,0);switches->hide();form->addWidget(switches);
    connect(moreSwitch,&QPushButton::toggled,switches,&QWidget::setVisible);
    for(unsigned i=0;i<GP_EXTRA_SWITCH_COUNT;i++){
        auto* combo=new QComboBox;combo->setObjectName(QStringLiteral("gamepadExtraSwitch%1").arg(i+2));fillInputs(combo);
        for(int row=combo->count()-1;row>=0;--row)if(combo->itemData(row).toUInt()>GP_INPUT_WHEEL_DOWN)combo->removeItem(row);
        m->extraSwitch[i]=combo;switchLayout->addWidget(new QLabel(zh(u8"切换按键 ")+QString::number(i+2)+zh(u8" / 独立延迟")));switchLayout->addWidget(makeSwitchRow(combo,i+1));
        connect(combo,&QComboBox::currentIndexChanged,this,[this,i]{m->config[GP_SWITCH_INPUTS+i]=static_cast<uint8_t>(m->extraSwitch[i]->currentData().toUInt());m->changed();});
    }
    auto* forceTitle=new QLabel(zh(u8"强制定向选择布局（需 API 14）"));forceTitle->setStyleSheet(QStringLiteral("color:#D5B56B;font-weight:600;"));form->addWidget(forceTitle);
    for(unsigned i=0;i<2;i++){
        auto* combo=new QComboBox;combo->setObjectName(i?"gamepadForceSwapped":"gamepadForceNormal");fillInputs(combo);
        for(int row=combo->count()-1;row>=0;--row)if(combo->itemData(row).toUInt()>GP_INPUT_WHEEL_DOWN)combo->removeItem(row);
        combo->setToolTip(zh(u8"使用接在 Janus 上的原始键鼠输入，立即固定到对应布局并取消普通切换的等待。重复按不会翻转；按住时优先于普通切换，同时按两个强制键时常规布局优先。松开后保持该布局。"));
        if(i)m->forceSwapped=combo;else m->forceNormal=combo;
        form->addWidget(new QLabel(i?zh(u8"强制切换布局快捷键"):zh(u8"强制常规布局快捷键")));form->addWidget(combo);
        connect(combo,&QComboBox::currentIndexChanged,this,[this,i]{auto* box=i?m->forceSwapped:m->forceNormal;m->config[i?GP_FORCE_SWAPPED:GP_FORCE_NORMAL]=uint8_t(box->currentData().toUInt());m->changed();});
    }
    m->realInput=new QComboBox;m->realInput->setObjectName("gamepadRealInputPolicy");
    m->realInput->addItem(zh(u8"真实手柄 + 键鼠映射"),0);m->realInput->addItem(zh(u8"只接真实手柄（保留软件注入）"),1);m->realInput->addItem(zh(u8"只用键鼠映射"),2);
    form->addWidget(new QLabel(zh(u8"手柄输入来源（真实输入需 API 11）")));form->addWidget(m->realInput);
    auto* realHint=new QLabel(zh(u8"真实手柄支持标准 USB HID/DirectInput 报表，按描述符解析摇杆、方向键、按键和扳机。私有协议、蓝牙和接收器尚未验证。多键切换需要 API 11；切换键也会触发原映射动作。"));realHint->setWordWrap(true);form->addWidget(realHint);
    connect(m->realInput,&QComboBox::currentIndexChanged,this,[this]{m->config[GP_REAL_INPUT_POLICY]=static_cast<uint8_t>(m->realInput->currentData().toInt());m->changed();});
    m->pauseAim=new QCheckBox(zh(u8"交换布局时暂停瞄准热键"));m->pauseAim->setToolTip(zh(u8"开启后，以 API 9 固件上报的实际布局为准：交换布局期间暂停瞄准热键，切回原布局自动恢复。模式切换快捷键和原始键鼠回读仍然可用；界面预览不会暂停热键。"));form->addWidget(m->pauseAim);connect(m->pauseAim,&QCheckBox::toggled,this,&GamepadMappingWidget::pauseAimWhenSwappedChanged);
    m->switchSummary=new QLabel;m->switchSummary->setWordWrap(true);m->switchSummary->setStyleSheet(QStringLiteral("color:#ABA697;font-size:11px;"));form->addWidget(m->switchSummary);
    auto* footer=new QLabel(zh(u8"修改自动保存到电脑；点击窗口底部“应用手柄映射”后写入 Janus。第二输入与扩大后的响应范围需要 API 9；X 三来源及强制布局快捷键需要 API 14 固件。"));footer->setWordWrap(true);footer->setStyleSheet(QStringLiteral("color:#8E887A;font-size:11px;"));outer->addWidget(footer);
    m->canvas->draw=[this](QPainter& p){m->draw(p);};m->canvas->pointer=[this](QPointF point,bool clicked){int hit=-1;for(auto it=m->hits.rbegin();it!=m->hits.rend();++it)if(it->rect.contains(point)){hit=it->id;break;}if(clicked && hit>=0){m->selected=hit;m->refresh();}if(m->hover!=hit){m->hover=hit;m->canvas->setCursor(hit>=0?Qt::PointingHandCursor:Qt::ArrowCursor);m->canvas->update();}};
    connect(m->keyboard,&QComboBox::currentIndexChanged,this,[this]{if(m->selected<100 && !m->preview)m->setInput(m->selected,false,m->keyboard->currentData().toInt());});
    connect(m->alternate,&QComboBox::currentIndexChanged,this,[this]{if(!m->preview && m->selected<100)m->setInput(m->selected,true,m->alternate->currentData().toInt());});
    connect(m->third,&QComboBox::currentIndexChanged,this,[this]{if(!m->preview && (m->selected==15||m->selected==14))m->setInput(m->selected,2,m->third->currentData().toInt());});
    connect(m->stickSource,&QComboBox::currentIndexChanged,this,[this]{if(m->preview)return;const int preset=m->stickSource->currentData().toInt();if(preset==2)return;const uint8_t keys[]={0x1a,0x16,4,7};for(int i=0;i<4;i++)m->config[m->stickOffset(m->selected)+i]=preset==1?static_cast<uint8_t>(GP_INPUT_MOUSE_UP+i):keys[i];m->changed();});
    connect(m->walkKey,&QComboBox::currentIndexChanged,this,[this]{m->config[GP_WALK_KEY]=static_cast<uint8_t>(m->walkKey->currentData().toUInt());m->changed();});
    connect(m->walkPercent,&QSpinBox::valueChanged,this,[this](int value){m->config[GP_WALK_PERCENT]=static_cast<uint8_t>(value);m->changed();});
    const auto flags=[this]{m->config[GP_FLAGS]=static_cast<uint8_t>((m->invertX->isChecked()?2:0)|(m->invertY->isChecked()?1:0));m->changed();};connect(m->invertX,&QCheckBox::toggled,this,flags);connect(m->invertY,&QCheckBox::toggled,this,flags);
    connect(m->switchKey,&QComboBox::currentIndexChanged,this,[this]{int value=m->switchKey->currentData().toInt();m->config[GP_SWAP_KEY]=static_cast<uint8_t>(value>256?0:value);m->config[GP_SWAP_MOUSE]=static_cast<uint8_t>(value>256?value-256:0);m->changed();});
    connect(m->previewButton,&QPushButton::toggled,this,[this](bool on){m->preview=on;m->previewButton->setText(on?zh(u8"返回基础布局"):zh(u8"预览切换布局"));m->refresh();});
    connect(m->advancedButton,&QPushButton::toggled,this,[this](bool on){m->advanced=on;m->advancedButton->setText(on?zh(u8"返回基础映射"):zh(u8"高级映射"));if(!on && !m->basic(m->selected))m->selected=12;m->refresh();});
    connect(defaults,&QPushButton::clicked,this,[this]{auto defaults=janus::defaultGamepad();for(unsigned i=GP_WALK_PERCENT;i<44;i++)m->config[i]=defaults[i];for(unsigned i=48;i<GP_CONFIG_BYTES;i++)m->config[i]=defaults[i];m->config[GP_FLAGS]=0;m->changed();});
    connect(m->capture,&QPushButton::clicked,this,[this]{m->recording=true;m->recordSource=0;m->captureHint->show();m->capture->setText(zh(u8"等待输入… Esc 取消"));});
    connect(m->alternateCapture,&QPushButton::clicked,this,[this]{m->recording=true;m->recordSource=1;m->captureHint->show();m->alternateCapture->setText(zh(u8"等待输入… Esc 取消"));});
    connect(m->thirdCapture,&QPushButton::clicked,this,[this]{m->recording=true;m->recordSource=2;m->captureHint->show();m->thirdCapture->setText(zh(u8"等待输入… Esc 取消"));});
    qApp->installEventFilter(this);m->refresh();
}
GamepadMappingWidget::~GamepadMappingWidget(){qApp->removeEventFilter(this);}
void GamepadMappingWidget::setConfiguration(const janus::GamepadConfig& config){m->config=config;gp_upgrade(m->config.data());m->refresh();}
janus::GamepadConfig GamepadMappingWidget::configuration() const{return m->config;}
void GamepadMappingWidget::setPauseAimWhenSwapped(bool enabled){const QSignalBlocker block(m->pauseAim);m->pauseAim->setChecked(enabled);}
bool GamepadMappingWidget::eventFilter(QObject*,QEvent* event){
    if(!m->recording || !isVisible() || !window()->isActiveWindow())return false;
    if(event->type()==QEvent::KeyPress){auto* key=static_cast<QKeyEvent*>(event);if(key->isAutoRepeat())return true;if(key->key()==Qt::Key_Escape){m->refresh();return true;}const int hid=hidKey(key);if(hid>=0)m->setInput(m->selected,m->recordSource,hid);return true;}
    int source=-1;
    if(event->type()==QEvent::MouseButtonPress){const auto button=static_cast<QMouseEvent*>(event)->button();if(button==Qt::LeftButton)source=0;else if(button==Qt::RightButton)source=1;else if(button==Qt::MiddleButton)source=2;else if(button==Qt::XButton1)source=3;else if(button==Qt::XButton2)source=4;}
    if(event->type()==QEvent::Wheel){const int delta=static_cast<QWheelEvent*>(event)->angleDelta().y();if(delta)source=delta>0?5:6;}
    if(source>=0){m->setInput(m->selected,m->recordSource,GP_INPUT_MOUSE_LEFT+source);return true;}return false;
}
