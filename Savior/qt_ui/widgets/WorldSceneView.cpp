#include "widgets/WorldSceneView.h"
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QWheelEvent>
#include <QTimer>
#include <QShowEvent>
#include <QHideEvent>
#include <array>
#include <chrono>

namespace {
struct V3 {
    double x,y,z;
    V3 operator-(V3 b)const{return {x-b.x,y-b.y,z-b.z};}
    double dot(V3 b)const{return x*b.x+y*b.y+z*b.z;}
};
struct Projected {QPointF pixel;double depth;};
struct Face {QPolygonF polygon;QColor color;double depth;bool wire=false;};
}
WorldSceneView::WorldSceneView(QWidget* parent):QWidget(parent){
    setObjectName("worldScenePreview");setMinimumHeight(380);
    setToolTip(QStringLiteral("感知视角以当前采集镜头为中心；拖动旋转，滚轮缩放。浅色为实时目标，半透明虚线为短时预测。"));
    renderTimer_=new QTimer(this);renderTimer_->setInterval(33);
    connect(renderTimer_,&QTimer::timeout,this,[this]{if(isVisible())update();});
}
void WorldSceneView::setScene(control::WorldView view,const control::WorldSettings& settings,bool fresh,int width,int height){
    view_=std::move(view);settings_=settings;depthFresh_=fresh;
    sourceWidth_=std::max(1,width);sourceHeight_=std::max(1,height);update();
}
void WorldSceneView::setCameraView(bool camera){cameraView_=camera;update();}
void WorldSceneView::paintEvent(QPaintEvent*){
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
    QPainterPath clip;clip.addRoundedRect(QRectF(rect()),12,12);p.setClipPath(clip);
    QLinearGradient background(0,0,0,height());background.setColorAt(0,QColor("#10171f"));background.setColorAt(1,QColor("#192831"));p.fillRect(rect(),background);
    const int64_t now=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const double cy=std::cos(yaw_),sy=std::sin(yaw_),cp=std::cos(pitch_),sp=std::sin(pitch_);
    const V3 center{0,-.3,2.0};
    const V3 eye=cameraView_?V3{0,0,0}:V3{sy*cp*radius_,center.y+sp*radius_,center.z-cy*cp*radius_};
    const V3 forward=cameraView_?V3{0,0,1}:V3{-sy*cp,-sp,cy*cp};
    const V3 right=cameraView_?V3{1,0,0}:V3{cy,0,sy};
    const V3 up=cameraView_?V3{0,1,0}:V3{-sy*sp,cp,cy*sp};
    const double fov=std::clamp(settings_.horizontalFov,10.,150.);
    const double sourceFocal=sourceWidth_/(2*std::tan(fov*.008726646259971648));
    const double lens=cameraView_?sourceFocal*height()/sourceHeight_:height()*1.12;
    auto project=[&](V3 v){const auto d=v-eye;const double z=d.dot(forward);
        return Projected{{width()*.5+lens*d.dot(right)/std::max(z,.05),height()*.52-lens*d.dot(up)/std::max(z,.05)},z};};
    auto line=[&](V3 a,V3 b,QColor color,double weight=1,Qt::PenStyle style=Qt::SolidLine){
        const auto pa=project(a),pb=project(b);if(pa.depth>.05&&pb.depth>.05){p.setPen(QPen(color,weight,style));p.drawLine(pa.pixel,pb.pixel);}};
    auto polygon=[&](const std::vector<V3>& points,QColor fill){
        QPolygonF path;for(auto point:points){const auto v=project(point);if(v.depth<=.05)return;path<<v.pixel;}
        p.setPen(Qt::NoPen);p.setBrush(fill);p.drawPolygon(path);
    };
    constexpr double floor=-.7;
    polygon({{-7,floor,.12},{7,floor,.12},{7,floor,10},{-7,floor,10}},QColor("#1b2b34"));
    const double extent=std::tan(fov*.008726646259971648)*9;
    polygon({{0,floor,.12},{-extent,floor,9},{extent,floor,9}},QColor(81,167,191,15));
    for(int x=-7;x<=7;++x)line({double(x),floor,.12},{double(x),floor,10},QColor(81,114,133,65),.8);
    for(int z=1;z<=10;++z)line({-7,floor,double(z)},{7,floor,double(z)},QColor(81,114,133,65),.8);
    line({0,floor,.12},{-extent,floor,9},QColor(106,186,210,95),1.2);
    line({0,floor,.12},{extent,floor,9},QColor(106,186,210,95),1.2);
    line({0,floor,.2},{0,floor,9},QColor(126,180,201,90),1,Qt::DashLine);
    const auto& reference=settings_.references[std::clamp(view_.bank,0,2)];
    if(!cameraView_&&settings_.mode==0&&reference.valid())for(int z:{1,2,4,6,8}){
        const auto label=project({-.15,floor+.01,double(z)});
        if(label.depth>.1){p.setPen(QColor("#6b8999"));p.drawText(label.pixel+QPointF(7,-3),QStringLiteral("%1m").arg(reference.meters*z/4,0,'f',0));}
    }
    const auto poses=motion_.advance(view_,settings_,depthFresh_,sourceWidth_,sourceHeight_,now);
    struct Person {const control::WorldTarget* target;V3 foot;Projected label;double opacity;};
    std::vector<Person> people;
    if(settings_.enabled&&now-view_.timeUs<1500000)for(const auto& pose:poses){
        const V3 foot{pose.x,floor,pose.z};const auto label=project({pose.x,floor+.78,pose.z});
        if(label.depth>.1&&label.pixel.x()>-80&&label.pixel.x()<width()+80)people.push_back({&pose.target,foot,label,pose.opacity});
    }
    std::vector<Face> faces;bool wire=false;
    auto cube=[&](V3 c,V3 size,QColor color){
        std::array<V3,8> vertices;
        for(int i=0;i<8;++i)vertices[i]={c.x+((i&1)?1:-1)*size.x*.5,c.y+((i&2)?1:-1)*size.y*.5,c.z+((i&4)?1:-1)*size.z*.5};
        constexpr int indices[6][4]={{0,1,3,2},{4,6,7,5},{0,4,5,1},{2,3,7,6},{0,2,6,4},{1,5,7,3}};
        constexpr int light[6]={95,75,70,120,85,108};
        for(int f=0;f<6;++f){Face face;face.color=color.lighter(light[f]);face.depth=0;face.wire=wire;bool valid=true;
            for(int k=0;k<4;++k){const auto v=project(vertices[indices[f][k]]);valid&=v.depth>.05;face.polygon<<v.pixel;face.depth+=v.depth*.25;}
            if(valid)faces.push_back(std::move(face));
        }
    };
    if(!cameraView_){
        // The ego marker denotes the capture viewpoint, not a reconstructed car.
        cube({0,floor+.10,.12},{.28,.20,.32},QColor("#6a91a4"));
        polygon({{-.16,floor+.01,.35},{.16,floor+.01,.35},{0,floor+.01,.65}},QColor("#8ed8e4"));
    }
    for(const auto& person:people){
        const auto& t=*person.target;const auto b=person.foot;constexpr double h=.68;
        wire=!t.observed||(settings_.inferVirtualPerson&&t.inferredPerson);
        const bool locked=t.id==view_.lockedId,challenger=t.id==view_.challengerId;
        QColor color=!t.observed?QColor("#7c9aab"):locked?QColor("#edc57f"):challenger?QColor("#db9b79"):QColor("#beced7");
        color.setAlphaF(person.opacity);
        const auto base=project(b);const double radius=std::clamp(lens*.17/base.depth,4.,18.);
        p.setPen(QPen(locked?QColor("#e7bd72"):QColor(140,182,199,75),locked?1.8:.8));
        p.setBrush(QColor(0,0,0,int(50*person.opacity)));p.drawEllipse(base.pixel,radius,radius*.34);
        cube({b.x,b.y+h*.88,b.z},{h*.23,h*.23,h*.22},color.lighter(110));
        cube({b.x,b.y+h*.56,b.z},{h*.33,h*.36,h*.19},color);
        for(double sign:{-1.,1.}){
            cube({b.x+sign*h*.21,b.y+h*.55,b.z},{h*.09,h*.34,h*.13},color);
            cube({b.x+sign*h*.09,b.y+h*.18,b.z},{h*.12,h*.36,h*.14},color.darker(112));
        }
    }
    std::sort(faces.begin(),faces.end(),[](const auto& a,const auto& b){return a.depth>b.depth;});
    for(const auto& face:faces){
        if(face.wire){p.setBrush(Qt::NoBrush);p.setPen(QPen(face.color,1,Qt::DashLine));}
        else{p.setBrush(face.color);p.setPen(QPen(face.color.darker(125),.55));}p.drawPolygon(face.polygon);
    }
    std::stable_sort(people.begin(),people.end(),[&](const auto& a,const auto& b){
        const bool al=a.target->id==view_.lockedId,bl=b.target->id==view_.lockedId;
        return al!=bl?al:a.label.depth<b.label.depth;});
    std::vector<QRectF> labels;int live=0,coasting=0;
    for(const auto& person:people){
        const auto& t=*person.target;const bool locked=t.id==view_.lockedId;
        if(t.observed)++live;else{++coasting;if(!locked)continue;}
        const QString state=locked?(t.observed?QStringLiteral("锁定 "):QStringLiteral("短时预测 ")):QString{};
        const QString text=state+QStringLiteral("ID %1").arg(t.id)+
            (t.rangeMeters>0?QStringLiteral(" · 约%1m").arg(t.rangeMeters,0,'f',0):QString{})+
            (settings_.inferVirtualPerson&&t.inferredPerson?QStringLiteral(" · 推测"):QString{});
        const auto bounds=p.fontMetrics().boundingRect(text);
        QRectF label(person.label.pixel.x()-bounds.width()*.5-7,person.label.pixel.y()-bounds.height()-5,bounds.width()+14,bounds.height()+9);
        label.moveLeft(std::clamp(label.left(),12.,std::max(12.,width()-label.width()-12.)));
        for(int tries=0;tries<8;++tries){
            const bool overlap=std::any_of(labels.begin(),labels.end(),[&](const auto& r){return r.adjusted(-4,-4,4,4).intersects(label);});
            if(!overlap)break;label.translate(0,-label.height()-3);
        }
        if(label.top()<68&&!locked)continue;
        label.moveTop(std::max(68.,label.top()));labels.push_back(label);
        const QColor ink=locked?QColor("#f2cf91"):QColor("#c6d8e2");
        if((label.center()-person.label.pixel).manhattanLength()>30){p.setPen(QPen(QColor(131,167,187,90),.8));p.drawLine(person.label.pixel,label.center());}
        p.setPen(QPen(locked?QColor(237,197,127,140):QColor(122,162,182,50),1));p.setBrush(QColor(15,25,34,220));p.drawRoundedRect(label,5,5);
        p.setPen(ink);p.drawText(label,Qt::AlignCenter,text);
    }
    const auto old=std::find_if(people.begin(),people.end(),[&](const auto& person){return person.target->id==view_.previousTargetId;});
    const auto current=std::find_if(people.begin(),people.end(),[&](const auto& person){return person.target->id==view_.lockedId;});
    if(view_.previousTargetId>=0&&now>=view_.switchedUs&&now-view_.switchedUs<1000000&&old!=people.end()&&current!=people.end()){
        const auto a=old->label.pixel+QPointF(0,8),b=current->label.pixel+QPointF(0,8);p.setPen(QPen(QColor("#e8c17c"),1.5,Qt::DashLine));p.drawLine(a,b);
        const auto d=b-a;const double length=std::hypot(d.x(),d.y());
        if(length>1){const QPointF unit=d/length,side(-unit.y(),unit.x());p.drawLine(b,b-unit*8+side*4);p.drawLine(b,b-unit*8-side*4);}
    }
    // A compact HUD avoids a wall of individual lost-target labels.
    p.setPen(QColor("#d5e5ed"));auto titleFont=p.font();titleFont.setBold(true);p.setFont(titleFont);
    p.drawText(16,27,cameraView_?QStringLiteral("镜头感知"):QStringLiteral("周围感知"));
    titleFont.setBold(false);p.setFont(titleFont);p.setPen(QColor("#7895a7"));
    p.drawText(16,48,QStringLiteral("%1 个实时目标%2").arg(live).arg(coasting?QStringLiteral(" · %1 个短时预测").arg(coasting):QString{}));
    const QString tracking=view_.cameraMotion.cut?QStringLiteral("视角重建"):view_.cameraMotion.valid?QStringLiteral("视角跟随"):QStringLiteral("感知中");
    const QRectF badge(width()-112,16,96,28);p.setPen(QPen(QColor(112,176,198,55),1));p.setBrush(QColor(33,61,75,150));p.drawRoundedRect(badge,14,14);
    p.setPen(view_.cameraMotion.cut?QColor("#e8bd7c"):QColor("#95cadb"));p.drawText(badge,Qt::AlignCenter,tracking);
    p.setPen(QColor("#7895a7"));p.drawText(16,height()-16,settings_.mode==1?QStringLiteral("相对景深 · 示意地面"):reference.valid()?QStringLiteral("标定距离 · 示意地面"):QStringLiteral("相对距离 · 示意地面"));
    const QString hint=cameraView_?QStringLiteral("当前镜头方向"):QStringLiteral("拖动旋转 · 滚轮缩放");
    p.drawText(QRectF(width()-220,height()-34,204,24),Qt::AlignRight|Qt::AlignVCenter,hint);
}
void WorldSceneView::mousePressEvent(QMouseEvent* e){mouse_=e->position();}
void WorldSceneView::mouseMoveEvent(QMouseEvent* e){if(!cameraView_&&(e->buttons()&Qt::LeftButton)){
    const auto d=e->position()-mouse_;yaw_-=d.x()*.008;pitch_=std::clamp(pitch_+d.y()*.006,.08,1.35);mouse_=e->position();update();}}
void WorldSceneView::wheelEvent(QWheelEvent* e){if(!cameraView_){radius_=std::clamp(radius_*std::exp(-e->angleDelta().y()*.001),2.5,16.);update();e->accept();}}
void WorldSceneView::showEvent(QShowEvent* e){QWidget::showEvent(e);renderTimer_->start();}
void WorldSceneView::hideEvent(QHideEvent* e){renderTimer_->stop();QWidget::hideEvent(e);}
