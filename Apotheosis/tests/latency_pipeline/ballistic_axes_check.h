#pragma once
#include "ballistic-axes-reference/before_axes.h"

void ballisticAxes(){
    using namespace control;
    for(int fps:{60,120,240,480})for(int scenario:{0,1,2}){
        RecoveredPidConfig p;p.algorithm=3;p.ballisticStrength=.5f+scenario;
        p.ballisticMaxTimeMs=250+scenario*500;p.ballisticMaxOffsetPercent=20+scenario*30;
        const auto explicitAxes=resolvedBallisticAxes(p);
        BallisticLead next;BallisticLeadBeforeAxes old;
        for(int k=0;k<fps*3;++k){
            const double t=double(k)/fps;const Box box{200+3*std::sin(17*t),150,12,16+2*std::sin(7*t)};
            const Vec2 motion{80./fps,45./fps};const auto stamp=1000000+int64_t(k*1e6/fps);
            const auto a=next.update(box,motion,640,480,explicitAxes,1./fps,stamp,true);
            const auto b=old.update(box,motion,640,480,p,1./fps,stamp,true);
            near(a.applied,b.applied,"equal-axis X lead preserves previous predictor");
            near(a.appliedY,b.appliedY,"equal-axis Y lead preserves previous predictor");
            near(a.velocity.x,b.velocity.x,"equal-axis X observer parity");near(a.velocity.y,b.velocity.y,"equal-axis Y observer parity");
            near(a.predictionMs,b.predictionMs,"equal-axis X prediction parity");near(a.predictionMsY,b.predictionMs,"equal-axis Y prediction parity");
        }
    }
    for(bool changeY:{false,true}){
        RecoveredPidConfig p;p.algorithm=3;p.ballisticStrength=.7f;p.ballisticStrengthY=.6f;
        p.ballisticMaxTimeMs=p.ballisticMaxTimeMsY=1000;p.ballisticMaxOffsetPercent=p.ballisticMaxOffsetPercentY=80;
        BallisticLead a,b;
        for(int k=0;k<1200;++k){
            auto changed=p;const int phase=(k/40)%4;
            if(changeY){changed.ballisticStrengthY=phase?float(phase):0;changed.ballisticMaxTimeMsY=phase?70.f*phase:1000.f;changed.ballisticMaxOffsetPercentY=phase?float(phase):100;}
            else{changed.ballisticStrength=phase?float(phase):0;changed.ballisticMaxTimeMs=phase?70.f*phase:1000.f;changed.ballisticMaxOffsetPercent=phase?float(phase):100;}
            const double t=k*.005;const Box box{200+2*std::sin(t*9),180+3*std::cos(t*11),10,30+4*std::sin(t*5)};
            const Vec2 motion{.4,.25};const auto stamp=1000000+k*5000;
            const auto x=a.update(box,motion,640,480,p,.005,stamp,true),y=b.update(box,motion,640,480,changed,.005,stamp,true);
            if(changeY){near(x.applied,y.applied,"Y settings cannot alter X lead");near(x.velocity.x,y.velocity.x,"Y settings cannot alter X fitting window");near(x.responseConfidence.x,y.responseConfidence.x,"Y settings cannot alter X response");}
            else{near(x.appliedY,y.appliedY,"X settings cannot alter Y lead");near(x.velocity.y,y.velocity.y,"X settings cannot alter Y fitting window");near(x.responseConfidence.y,y.responseConfidence.y,"X settings cannot alter Y response");}
        }
    }
    RecoveredPidConfig p;p.algorithm=3;p.ballisticStrength=1;p.ballisticStrengthY=2;
    p.ballisticMaxTimeMs=150;p.ballisticMaxTimeMsY=350;p.ballisticMaxOffsetPercent=100;p.ballisticMaxOffsetPercentY=100;
    BallisticLead lead;BallisticLead::Result r;int stamp=1000000;
    auto step=[&]{stamp+=5000;return lead.update({300,250,20,64},{.5,.25},640,640,p,.005,stamp,true);};
    for(int k=0;k<500;++k)r=step();
    near(r.predictionMs,150,"X independent forecast cap");near(r.predictionMsY,350,"Y independent forecast cap");
    near(r.applied,15,"X independent strength/time",.01);near(r.appliedY,17.5,"Y independent strength/time",.01);
    check((r.flags&BallisticLead::TimeLimit)&&(r.flags&BallisticLead::TimeLimitY),"per-axis time flags");
    p.ballisticStrengthY=0;r=step();near(r.appliedY,0,"Y strength zero disables Y immediately");near(r.applied,15,"disabling Y preserves X",.01);
    p.ballisticStrengthY=2;p.ballisticMaxOffsetPercentY=1;for(int k=0;k<300;++k)r=step();
    near(r.appliedY,6.4,"Y own frame-height cap",.01);near(r.applied,15,"Y cap preserves X",.01);
    p.ballisticStrength=0;r=step();near(r.applied,0,"X strength zero disables X immediately");check(r.appliedY>6,"Y persists while X disabled");
    p.ballisticMaxTimeMsY=0;r=lead.update({300,250,20,64},{},640,640,p,.005,stamp,true);
    near(r.appliedY,0,"same timestamp honors per-axis disable");near(r.predictionMsY,0,"disabled Y time is zero");

    QTemporaryDir temp;Config source;source.hotkeys.resize(1);auto& h=source.hotkeys[0];
    for(int bank=0;bank<3;++bank){auto& saved=h.pid_parameters[bank];saved.seed(hotkey_pid::active(h,bank));
        for(int mode=0;mode<4;++mode){auto& c=saved.algorithms[mode];c.ballisticStrength=.5f+bank*.5f;
            c.ballisticMaxTimeMs=300+bank*100;c.ballisticMaxOffsetPercent=20+bank*10;
            c.ballisticStrengthY=.25f+mode*.25f;c.ballisticMaxTimeMsY=125+mode*125;c.ballisticMaxOffsetPercentY=5+mode*5;}
        hotkey_pid::active(h,bank)=saved.algorithms[3];}
    auto verify=[&](const HotkeyProfile& profile){for(int bank=0;bank<3;++bank)for(int mode=0;mode<4;++mode){
        const auto expected=hotkey_pid::snapshot(h,bank).algorithms[mode],actual=hotkey_pid::snapshot(profile,bank).algorithms[mode];
        near(actual.ballisticStrength,expected.ballisticStrength,"twelve X strengths persist");near(actual.ballisticStrengthY,expected.ballisticStrengthY,"twelve Y strengths persist");
        near(actual.ballisticMaxTimeMsY,expected.ballisticMaxTimeMsY,"twelve Y times persist");near(actual.ballisticMaxOffsetPercentY,expected.ballisticMaxOffsetPercentY,"twelve Y limits persist");}};
    const auto ini=temp.filePath("axes.ini"),json=temp.filePath("axes.json");QString error;
    check(source.saveConfig(ini.toStdString()),"save split-axis INI");Config loaded;
    check(loaded.loadConfig(ini.toStdString()),"load split-axis INI");verify(loaded.hotkeys[0]);
    check(aim_controller_file::save(json,h,error),"save split-axis JSON");HotkeyProfile imported;
    check(aim_controller_file::load(json,imported,error),"load split-axis JSON");verify(imported);
    // Remove only the additive Y fields to reproduce the preceding v4 format.
    auto legacy=aim_controller_file::bank(h.recovered_pid);
    for(const auto* key:{"ballistic_strength_y","ballistic_max_time_ms_y","ballistic_max_offset_percent_y"})legacy.remove(key);
    RecoveredPidConfig restored;
    check(aim_controller_file::readBank(legacy,restored,error,true),"legacy shared-axis JSON accepted");
    near(restored.ballisticStrengthY,restored.ballisticStrength,"legacy JSON copies X strength to Y");
    near(restored.ballisticMaxTimeMsY,restored.ballisticMaxTimeMs,"legacy JSON copies X time to Y");
    near(restored.ballisticMaxOffsetPercentY,restored.ballisticMaxOffsetPercent,"legacy JSON copies X limit to Y");
    legacy.insert("ballistic_strength_y",6);const auto before=restored;
    check(!aim_controller_file::readBank(legacy,restored,error,true),"invalid Y import rejected");
    near(restored.ballisticStrengthY,before.ballisticStrengthY,"invalid Y import is atomic");
    {QFile f(ini);check(f.open(QIODevice::ReadOnly),"read INI fixture");auto text=f.readAll();f.close();
        auto lines=text.split('\n');QByteArray old;
        for(const auto& line:lines)if(!line.contains("ballistic_strength_y")&&!line.contains("ballistic_max_time_ms_y")&&!line.contains("ballistic_max_offset_percent_y"))old+=line+'\n';
        check(f.open(QIODevice::WriteOnly|QIODevice::Truncate),"write old shared-axis INI");f.write(old);}
    check(loaded.loadConfig(ini.toStdString()),"old INI migration");
    for(int bank=0;bank<3;++bank)for(int mode=0;mode<4;++mode){const auto c=hotkey_pid::snapshot(loaded.hotkeys[0],bank).algorithms[mode];
        near(c.ballisticStrengthY,c.ballisticStrength,"old INI Y inherits bank's loaded X strength");
        near(c.ballisticMaxTimeMsY,c.ballisticMaxTimeMs,"old INI Y inherits bank's loaded X time");
        near(c.ballisticMaxOffsetPercentY,c.ballisticMaxOffsetPercent,"old INI Y inherits bank's loaded X limit");}
    QWidget panel;auto* controls=createBallisticControls("split",&panel);
    auto* x=controls->findChild<QDoubleSpinBox*>("splitBallisticStrength");auto* y=controls->findChild<QDoubleSpinBox*>("splitBallisticStrengthY");
    check(controls->findChildren<QDoubleSpinBox*>().size()==6,"six split-axis widgets");x->setValue(3);y->setValue(.25);
    near(x->value(),3,"Y widget does not change X");near(y->value(),.25,"separate Y editable");
    std::cout<<"PASS separate XY: prior predictor parity, per-axis window independence, enable/caps, twelve-bank INI/JSON migration and six widgets\n";
}
