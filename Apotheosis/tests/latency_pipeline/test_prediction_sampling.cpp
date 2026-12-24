#define main archived_observed_prediction_main
#include "test_observed_prediction.cpp"
#undef main
#include "control/prediction_reference_sampler.h"
#include "prediction-sampling/observed_prediction_before.h"
#include "widgets/PidAlgorithmSelector.h"
#include <QToolButton>
#include <chrono>

using control::PredictionReferenceSampler;
control::Candidate central(double h=64,int cls=0){return {{196,160-h*.5,24,h},cls,.99};}
void samplingKernel(){
    for(int mode=0;mode<7;++mode){
        PredictionReferenceSampler sampler;sampler.begin(0,0,{0});
        for(int i=1;i<=20;++i){
            auto c=central(mode==3?(i%2?64:128):64);
            std::vector<control::Candidate> candidates{c};
            if(mode==1&&i<=5)candidates.clear();
            if(mode==2)candidates.push_back(central(64));
            if(mode==4)candidates[0].box.x=0;
            if(mode==5&&i==10)candidates[0].box.h=100;
            sampler.observe(i,i*1000000,mode==6&&i==20?640:416,320,candidates);
            const int total=sampler.total();sampler.observe(i+100,i*1000000,416,320,{central()});
            check(sampler.total()==total,"duplicate capture is never a new sample");
        }
        const auto r=sampler.result();
        if(mode==0||mode==5){check(r.valid,"stable/outlier-resistant samples succeed");near(r.percent,20,"median converted to actual frame percent");check(r.classId==0,"sample class locked");}
        else check(!r.valid,"missing/multiple/clipped/unstable/changed-geometry samples rejected");
    }
    PredictionReferenceSampler priority;priority.begin(0,0,{1,0});
    for(int i=1;i<=12;++i)priority.observe(i,i*1000000,416,320,{central(),central(16,1)});
    const auto r=priority.result();check(r.valid&&r.classId==1,"sampler follows selected hotkey class priority");near(r.percent,5,"reference uses same selected part");
}
void expandedRange(const QTemporaryDir& temp){
    using namespace control;
    for(int fps:{60,120,240,480}){
        for(float amount:{0.f,.5f,1.f,3.f,5.f}){
            ObservedPrediction current;prediction_sample_reference::ObservedPrediction before;RecoveredPidConfig p;p.leadHalfBox=amount;
            for(int k=0;k<fps;++k){
                const double t=double(k)/fps;const Box b{300+std::sin(t*15),260,24,64};
                const auto a=current.update(b,b.center(),{100./fps,0},{100+3*std::sin(t*20),0},{3,3},1./fps,p,0,false,false,true,640);
                const auto old=before.update(b,b.center(),{100./fps,0},{100+3*std::sin(t*20),0},{3,3},1./fps,p,0,false,false,true,640);
                near(a.applied.x,old.applied.x,"0..5 existing predictor unchanged",0);
            }
        }
        ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
        RecoveredPidConfig p;p.algorithm=1;p.prediction.x.fill(100);p.prediction.y.fill(100);p.kpX=p.kpY=p.kiX=p.kiY=p.kdX=p.kdY=0;
        RecoveredAimController c;c.setConfig(cfg,p);ControlOutput out;
        for(int k=0;k<fps*2;++k){ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=1./fps;
            in.nowUs=in.observationTimeUs=1000000+int64_t(k*1000000./fps);in.candidates={{{308,288,24,64},0,.99}};
            in.motionEventSum={100./fps/p.motionPixelsPerCountX,150./fps/p.motionPixelsPerCountY};out=c.update(in);}
        check(out.hasTarget&&std::isfinite(out.leadApplied)&&std::isfinite(out.ballisticAppliedY),"strength 100 full path finite");
        check(out.leadApplied>60&&out.ballisticAppliedY>160,"both axes exceed previous strength-5 bounds");
        near(out.leadLimit,1200,"100 X bound");near(out.ballisticLimitY,3200,"100 Y bound");
        p.prediction.x.fill(101);p.prediction.y.fill(101);c.setConfig(cfg,p);
        ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;in.nowUs=in.observationTimeUs=4000000;
        in.candidates={{{308,288,24,64},0,.99}};out=c.update(in);
        check(out.leadLimit<=1200&&out.ballisticLimitY<=3200,"runtime clamps above 100");
    }
    Config source;source.hotkeys.resize(1);auto& h=source.hotkeys[0];
    for(int bank=0;bank<3;++bank){auto& saved=h.pid_parameters[bank];saved.seed(hotkey_pid::active(h,bank));
        for(auto& p:saved.algorithms)for(int i=0;i<6;++i){p.prediction.x[i]=100-i;p.prediction.y[i]=70+i;
            p.prediction.nearSize[i]=20;p.prediction.farSize[i]=5;p.prediction.nearClass[i]=p.prediction.farClass[i]=2;}
        hotkey_pid::active(h,bank)=saved.algorithms[1];
    }
    const auto verify=[&](const HotkeyProfile& loaded){for(int b=0;b<3;++b){const auto bank=hotkey_pid::snapshot(loaded,b);
        for(const auto& p:bank.algorithms)for(int i=0;i<6;++i){near(p.prediction.x[i],100-i,"high X saved");near(p.prediction.y[i],70+i,"high Y saved");near(p.prediction.nearClass[i],2,"sample class persisted");}}};
    const auto ini=temp.filePath("hundred.ini");check(source.saveConfig(ini.toStdString()),"high INI saved");Config loaded;
    check(loaded.loadConfig(ini.toStdString()),"high INI reopens");verify(loaded.hotkeys[0]);QString error;
    const auto json=temp.filePath("hundred.json");check(aim_controller_file::save(json,h,error),"high JSON saved");HotkeyProfile imported;
    check(aim_controller_file::load(json,imported,error),"high JSON reopens");verify(imported);
    ObservedPrediction predictor;RecoveredPidConfig p;p.prediction.x.fill(2);p.prediction.nearReduction=50;p.prediction.nearSize[0]=20;p.prediction.farSize[0]=5;
    p.prediction.nearClass[0]=p.prediction.farClass[0]=2;
    auto a=predictor.update({300,250,24,128},{312,314},{},{100,0},{1,1},.01,p,0,false,false,true,640,1000000,2);
    near(a.distanceFactor,.5,"sampled matching class enables near reduction");
    a=predictor.update({300,250,24,128},{312,314},{},{100,0},{1,1},.01,p,0,false,false,true,640,1010000,3);
    near(a.distanceFactor,1,"different target part cannot use sampled reference");
}
void retiredAlgorithms(const QTemporaryDir& temp){
    auto* selector=createPidAlgorithmSelector("test");check(selector->count()==2,"only two algorithms");
    check(selector->findData(0)<0&&selector->findData(3)<0,"retired IDs not selectable");delete selector;
    for(int old:{0,3}){
        Config source;source.hotkeys.resize(1);auto& h=source.hotkeys[0];
        for(int b=0;b<3;++b){auto& s=h.pid_parameters[b];s.seed(hotkey_pid::active(h,b));
            s.algorithms[1].kpX=float(2+b);s.algorithms[2].kpX=float(4+b);s.algorithms[old].kpX=float(11+b);
            hotkey_pid::active(h,b)=s.algorithms[old];}
        const auto checkMigration=[&](const HotkeyProfile& got){for(int b=0;b<3;++b){
            const int expected=old==0?2:1;check(hotkey_pid::active(got,b).algorithm==expected,"retired selection migrated");
            near(hotkey_pid::active(got,b).kpX,(old==0?4:2)+b,"migration selects saved destination coefficients");
            near(hotkey_pid::snapshot(got,b).algorithms[old].kpX,11+b,"retired parameters archived unchanged");}};
        const auto ini=temp.filePath(QString("old-%1.ini").arg(old));check(source.saveConfig(ini.toStdString()),"retired INI fixture");
        Config loaded;check(loaded.loadConfig(ini.toStdString()),"retired INI loads");checkMigration(loaded.hotkeys[0]);
        QString error;const auto json=temp.filePath(QString("old-%1.json").arg(old));check(aim_controller_file::save(json,h,error),"retired JSON fixture");
        HotkeyProfile imported;check(aim_controller_file::load(json,imported,error),"retired JSON loads");checkMigration(imported);
        control::RecoveredPidConfig p;p.algorithm=old;control::RecoveredAimController c;c.setConfig({},p);
        check(c.algorithm()==(old==0?2:1),"runtime cannot activate retired branch");
    }
    // Cold switches between the remaining algorithms must match fresh chains.
    control::ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={control::Bucket::Aim};
    for(int from:{1,2})for(int to:{1,2})if(from!=to){
        control::RecoveredAimController warm,fresh;control::RecoveredPidConfig p;p.algorithm=from;warm.setConfig(cfg,p);
        control::ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;in.candidates={{{350,280,24,64},0,.99}};
        for(int i=0;i<40;++i){in.nowUs=in.observationTimeUs=1000000+i*10000;warm.update(in);}
        p.algorithm=to;warm.setConfig(cfg,p);fresh.setConfig(cfg,p);
        for(int i=0;i<40;++i){in.nowUs=in.observationTimeUs=2000000+i*10000;same(warm.update(in),fresh.update(in));}
    }
}
void sampleUi(QApplication& app,const QString& image){
    config=Config{};config.hotkeys.resize(2);config.detection_resolution=416;config.adaptive_inference_size=true;
    for(auto& h:config.hotkeys)for(int b=0;b<3;++b)hotkey_pid::active(h,b).algorithm=1;
    runtime::g_predictionScope.store(1);PredictionPage page;page.resize(900,1100);page.show();app.processEvents();
    page.findChild<QToolButton*>("predictionAdvanced")->setChecked(true);
    auto* nearButton=page.findChild<QPushButton*>("predictionSampleNear");auto* farButton=page.findChild<QPushButton*>("predictionSampleFar");
    check(nearButton&&farButton,"sampling buttons beside both fields");
    double height=64;int cls=0;bool visible=true,aimed=false;int width=416;
    QTimer producer;producer.setInterval(20);
    QObject::connect(&producer,&QTimer::timeout,&page,[&]{
        std::lock_guard<std::mutex> lock(detectionBuffer.mutex);detectionBuffer.boxes.clear();detectionBuffer.precise_boxes.clear();detectionBuffer.classes.clear();detectionBuffer.confidences.clear();
        if(visible){detectionBuffer.boxes={{196,int(160-height/2),24,int(height)}};detectionBuffer.precise_boxes={{196.f,float(160-height/2),24.f,float(height)}};detectionBuffer.classes={cls};detectionBuffer.confidences={.99f};}
        const auto stamp=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        runtime::FrameContext frame{uint64_t(detectionBuffer.version+1),stamp,width,320,aimed};detectionBuffer.bumpVersionLocked(frame);
    });producer.start();
    auto finish=[&]{QEventLoop loop;QTimer poll,timeout;poll.setInterval(20);timeout.setSingleShot(true);
        QObject::connect(&poll,&QTimer::timeout,&loop,[&]{if(!page.property("predictionSampling").toBool())loop.quit();});
        QObject::connect(&timeout,&QTimer::timeout,&loop,&QEventLoop::quit);poll.start();timeout.start(3000);loop.exec();
        check(!page.property("predictionSampling").toBool(),"sampling completes/cancels without blocking UI");};
    auto value=[&](bool near){const auto p=hotkey_pid::snapshot(config.hotkeys[0],0).algorithms[1].prediction;return near?p.nearSize[1]:p.farSize[1];};
    nearButton->click();check(page.property("predictionSampling").toBool(),"near capture started");finish();near(value(true),20,"near median captured");
    height=16;farButton->click();finish();near(value(false),5,"far median captured");
    check(config.hotkeys[0].recovered_pid.prediction.nearClass[1]==0,"sample class stored");
    near(hotkey_pid::snapshot(config.hotkeys[0],1).algorithms[1].prediction.nearSize[1],0,"sample does not write another bank");
    near(hotkey_pid::snapshot(config.hotkeys[1],0).algorithms[1].prediction.nearSize[1],0,"sample does not write another profile");
    nearButton->click();nearButton->click();check(!page.property("predictionSampling").toBool(),"same button cancels");near(value(true),20,"cancel preserves reference");
    visible=false;farButton->click();finish();near(value(false),5,"empty sampling preserves prior value");visible=true;
    cls=1;farButton->click();finish();near(value(false),5,"mismatched near/far classes rejected");cls=0;
    height=8;nearButton->click();finish();near(value(true),20,"reversed near/far references rejected");
    height=64;nearButton->click();runtime::g_predictionScope.store(3);finish();near(value(true),20,"F switch cannot overwrite source reference");
    runtime::g_predictionScope.store(1);app.processEvents();
    nearButton->click();config.ai_model+="-changed";finish();near(value(true),20,"model change cancels sample");
    samplingAimHotkey=0;nearButton->click();check(!page.property("predictionSampling").toBool(),"active aiming refuses sampling");samplingAimHotkey=-1;
    nearButton->click();QTimer::singleShot(150,&page,[&]{width=640;});finish();near(value(true),20,"geometry change cancels sample");width=416;
    page.findChild<QDoubleSpinBox*>("predictionNearSize")->setValue(3);
    page.findChild<QDoubleSpinBox*>("predictionNearReduction")->setValue(50);
    near(config.hotkeys[0].recovered_pid.prediction.nearReduction,0,"invalid reference pair cannot enable reduction");
    height=64;nearButton->click();finish();near(value(true),20,"sampling can restart after cancellation");
    near(page.findChild<QDoubleSpinBox*>("predictionNearReduction")->value(),config.hotkeys[0].recovered_pid.prediction.nearReduction,"sampling resynchronizes rejected pending edits");
    producer.stop();app.processEvents();check(!config.world.enabled,"sampling needs no world model");
    check(page.grab().save(image),"sampling page rendered");page.close();
}
int main(int argc,char** argv){
    QApplication app(argc,argv);QTemporaryDir temp;check(temp.isValid(),"temporary directory");
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());ApotheosisTheme::apply(app);
    if(argc>2){QFile sheet(QString::fromLocal8Bit(argv[2]));check(sheet.open(QIODevice::ReadOnly),"existing theme loaded");app.setStyleSheet(QString::fromUtf8(sheet.readAll()));}
    const auto id=QFontDatabase::addApplicationFont(QString::fromLocal8Bit(qgetenv("WINDIR"))+"/Fonts/msyh.ttc");
    const auto fonts=QFontDatabase::applicationFontFamilies(id);if(!fonts.isEmpty())app.setFont(QFont(fonts.front(),10));
    parity();selector();properties();gaps();persistence(temp);samplingKernel();expandedRange(temp);retiredAlgorithms(temp);
    ui(app,temp.filePath("range.png"));lan(temp);sampleUi(app,argc>1?QString::fromLocal8Bit(argv[1]):temp.filePath("sampling.png"));
    std::cout<<"PASS "<<checks<<" range, retirement, sampling and retained-path assertions\n";
}
