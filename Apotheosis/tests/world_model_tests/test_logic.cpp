#include "control/recovered_aim_controller.h"
#include "control/head_body_fusion.h"
#include "config/config.h"
#include "runtime/world_state.h"
#include "widgets/world_scene_motion.h"
#include "depth/depth_budget.h"
#include "runtime/inference_geometry.h"
#include "runtime/frame_crosshair.h"
#include "runtime/aim_loop.h"
#include <type_traits>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <cstdlib>

void require(bool b,const char* why){if(!b){std::cerr<<"FAIL: "<<why<<'\n';std::exit(1);}}
using namespace control;
#include "test_feature_batch.h"
void switches(){
    WorldSettings cfg;cfg.enabled=true;
    TargetSwitchPolicy s;
    require(s.select({{1,.9,1},{2,.6,1}},cfg,1000000,1000000)==1,"acquire best");
    require(s.select({{1,.5,1},{2,.9,1}},cfg,1100000,1100000)==1,"cooldown blocks challenger");
    require(s.select({{1,.5,1},{2,.9,1}},cfg,1600000,1600000)==1,"start confirmation");
    require(s.select({{1,.5,1},{2,.9,1}},cfg,1850000,1600000)==1,"repeated frame cannot confirm");
    require(s.select({{1,.5,1},{2,.9,1}},cfg,1860000,1860000)==2,"confirmed sustained advantage switches");
    require(s.select({{1,.99,1},{2,.4,1}},cfg,1870000,1870000)==2,"no immediate switch back");
    require(s.select({{1,.99,1}},cfg,1960000,1960000)==-1&&s.lockedId()==2,"miss retains identity with no output");
    require(s.select({{1,.99,1},{2,.4,1}},cfg,2060000,2060000)==2,"return during grace restores old target");
    require(s.select({{1,.99,1}},cfg,2070000,2070000)==-1,"grace restarts from actual observation");
    require(s.select({{1,.99,1}},cfg,2330000,2330000)==1,"loss expiry bypasses cooldown");
    require(s.select({{1,.4,1},{2,.99,1}},cfg,2340000,2340000,2)==2,"manual switch bypasses guards");
    for(int fps:{30,60,144}){
        TargetSwitchPolicy p;p.select({{1,.9,1}},cfg,1000000,1000000);
        int64_t release=0;
        for(int64_t now=1000000+1000000/fps;now<1500000;now+=1000000/fps){
            if(p.select({{2,.8,1}},cfg,now,now)==2){release=now;break;}}
        require(release>=1260000&&release<1260000+1000000/fps+2,"grace uses milliseconds at every FPS");
    }
    std::cout<<"PASS switch confirmation, duplicate frames, cooldown, loss and 30/60/144 FPS\n";
}
RecoveredTrack observation(int id,Box box,int cls=0){RecoveredTrack t;t.id=id;t.classId=cls;t.box=t.observedBox=box;t.confidence=.9;return t;}
void memory(){
    WorldSettings cfg;cfg.enabled=true;cfg.references[0]={200,.125,0,"test"};
    WorldMemory m;const Box box{20,100,20,40};
    auto first=m.update({observation(1,box)},cfg,0,"test",320,320,-1,-1,1000000,1,1000000,{},{});
    require(first.size()==1,"birth");const int id=first[0].id;
    m.update({},cfg,0,"test",320,320,-1,-1,1080000,2,1080000,{},{});
    auto again=m.update({observation(99,box)},cfg,0,"test",320,320,-1,-1,1120000,3,1120000,{},{});
    require(again[0].id==id,"identity survives raw tracker ID change");
    require(std::abs(m.view(1120000,0).targets[0].rangeMeters-200)<1e-6,"range reference estimates same class size");
    require(m.update({observation(99,box)},cfg,0,"test",320,320,-1,-1,1120000,3,1130000,{},{}).empty(),"same image is not another observation");
    m.update({},cfg,0,"test",320,320,-1,-1,3000000,4,3000000,{},{});
    require(m.view(3000000,0).targets.empty(),"empty frames expire memory");
    m.reset();
    auto body=m.update({observation(10,{100,100,40,100},1)},cfg,0,"test",320,320,0,1,4000000,5,4000000,{},{});
    auto head=m.update({observation(11,{110,100,20,20},0)},cfg,0,"test",320,320,0,1,4010000,6,4010000,{},{});
    require(body[0].id==head[0].id,"head and body share entity");
    m.reset();cfg.mode=1;
    m.update({observation(1,box)},cfg,0,"test",320,320,-1,-1,5000000,7,5000000,{},{});
    auto depth=std::make_shared<DepthFrame>();depth->capturedUs=5000000;depth->sequence=7;depth->generation=1;
    depth->width=depth->height=320;depth->sourceWidth=depth->sourceHeight=320;depth->median=5;depth->spread=3;
    depth->inverseDepth.resize(320*320);for(int y=0;y<320;++y)for(int x=0;x<320;++x)depth->inverseDepth[y*320+x]=x<45?2.f:8.f;
    m.update({observation(1,{48,100,20,40})},cfg,0,"test",320,320,-1,-1,5020000,8,5020000,{},depth);
    auto view=m.view(5020000,1);
    require(view.targets[0].inverseDepth==2,"late depth samples historical box, not current box");
    depth->capturedUs=5020000;depth->sequence=999;depth->generation=2;depth->inverseDepth.assign(320*320,30);
    m.update({observation(1,{49,100,20,40})},cfg,0,"test",320,320,-1,-1,5030000,9,5030000,{},depth);
    require(m.view(5030000,1).targets[0].inverseDepth==2,"wrong depth sequence rejected");
    require(m.view(5030000,1).targets[0].z==2.5,"depth position stays in the sampled frame's scale");
    depth->median=100;depth->generation=3;
    m.update({observation(1,{50,100,20,40})},cfg,0,"test",320,320,-1,-1,5035000,10,5035000,{},depth);
    require(m.view(5035000,1).targets[0].z==2.5,"unrelated new frame median cannot rescale an old object's depth");
    cfg.mode=0;m.update({observation(1,box)},cfg,2,"changed",320,320,-1,-1,5040000,10,5040000,{},{});
    require(m.view(5040000,0).targets[0].rangeMeters<0,"different bank/context cannot reuse calibration");
    std::cout<<"PASS stable identity, head/body, expiry, range and exact-frame depth alignment\n";
}
void controller(){
    RecoveredAimController ctl;ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=320;cfg.fovWidth=cfg.fovHeight=320;
    cfg.buckets.byClassId={Bucket::Aim};cfg.world.enabled=true;cfg.worldContext="test";
    RecoveredPidConfig pid;ctl.setConfig(cfg,pid);
    ControlInput in;in.dtSec=in.trackingDtSec=.01;in.cross={160,160};in.nowUs=in.observationTimeUs=1000000;in.captureSequence=1;
    in.candidates={{{145,130,30,60},0,.9}};auto a=ctl.update(in);require(a.hasTarget,"world controller acquires");
    in.candidates.clear();for(int i=1;i<=6;++i){in.nowUs=in.observationTimeUs=1000000+i*10000;in.captureSequence++;
        auto lost=ctl.update(in);require(!lost.hasTarget && lost.counts.x==0&&lost.counts.y==0,"no movement during remembered loss");}
    in.candidates={{{145,130,30,60},0,.9}};in.nowUs=in.observationTimeUs=1080000;in.captureSequence++;
    auto b=ctl.update(in);require(b.hasTarget&&b.targetId==a.targetId,"controller preserves identity beyond three missed frames");
    in.candidates.push_back({{220,130,30,60},0,.9});in.nowUs=in.observationTimeUs=1085000;in.captureSequence++;
    in.macro.commandSerial=1;in.macro.command=3;in.macro.x=235;in.macro.y=160;
    auto transfer=ctl.update(in);require(transfer.hasTarget&&transfer.targetId!=b.targetId&&
        transfer.world.previousTargetId==b.targetId&&transfer.world.switchedUs==in.nowUs,"scene receives actual target-switch event");
    cfg.world.mode=1;ctl.setConfig(cfg,pid);in.nowUs=in.observationTimeUs=1090000;in.captureSequence++;
    require(ctl.update(in).hasTarget,"3D without depth continues 2D tracking");
    cfg.world.enabled=false;ctl.setConfig(cfg,pid);in.nowUs=in.observationTimeUs=1100000;in.captureSequence++;
    require(ctl.update(in).hasTarget,"legacy mode remains usable");
    std::cout<<"PASS controller loss/reacquisition and 2D/3D/legacy transitions\n";
}
void persistence(){
    require(depthDimension(std::numeric_limits<int>::max())==1036&&depthDimension(-99)==224&&depthDimension(400)==406,"size bounds/alignment overflow safe");
    const auto path=std::filesystem::temp_directory_path()/"apotheosis-world-test.ini";
    Config c;c.world.enabled=true;c.world.mode=1;c.world.depthFps=7;c.world.depthWidth=280;c.world.depthHeight=518;
    c.world.references[2]={175,.123456789,2,"source|model|scope"};
    c.world.trainingHeadClass=0;c.world.trainingBodyClass=1;c.world.combatHeadClass=2;c.world.combatBodyClass=3;
    c.world.references[2].headHeightRatio=.0246913578;c.world.references[2].bodyHeightRatio=.123456789;
    c.world.inferVirtualPerson=true;c.world.smallTargetHeight=28;
    c.lua_enabled=true;c.lua_stop_key="F10";c.lua_script="-- 中文 Lua 5.1\nfunction OnEvent(e,a)\n OutputLogMessage('test %d',a)\nend\n";
    c.auto_flash_mode=1;c.auto_flash_distance_meters=135.5;c.auto_flash_distance_rules={{2,250},{3,500}};
    HotkeyProfile hotkey;hotkey.ctl_nearest_y=true;hotkey.ctl_regions_enabled=true;hotkey.ctl_regions={{.5,.8,.1,3},{.4,.6,.15,1}};
    hotkey.ctl_aim_motion_mode=3;hotkey.ctl_aim_motion_speed_percent=47.5;c.hotkeys={hotkey};
    require(c.saveConfig(path.string()),"save configuration");Config restored;require(restored.loadConfig(path.string()),"load configuration");
    require(restored.world==c.world,"all world settings round-trip without losing calibration precision");
    require(restored.lua_enabled&&restored.lua_stop_key=="F10"&&restored.lua_script==c.lua_script,"Lua multiline UTF-8 source and controls round-trip");
    require(restored.auto_flash_mode==1&&restored.auto_flash_distance_meters==135.5&&restored.auto_flash_distance_rules[1].area_percent==500,"flash distance mode and values beyond 100m survive persistence");
    require(restored.hotkeys[0].ctl_nearest_y&&restored.hotkeys[0].ctl_regions_enabled&&restored.hotkeys[0].ctl_regions==hotkey.ctl_regions,"weighted points and nearest-Y survive persistence");
    require(restored.hotkeys[0].ctl_aim_motion_mode==3&&restored.hotkeys[0].ctl_aim_motion_speed_percent==47.5,"motion mode and speed survive profile persistence");
    const auto compiled=runtime::aim_loop::toControllerConfig(runtime::aim_loop::flattenProfile(restored.hotkeys[0],320,{},restored));
    require(compiled.aimPoint.motionMode==3&&compiled.aimPoint.motionSpeedPercent==47.5,"saved profile compiles motion settings into the actual controller");
    {std::ofstream out(path);out<<"[world_model]\nenabled=true\ndepth_fps=999\ndepth_width=2147483647\ndepth_height=-50\nscore_margin=nan\n";}
    require(restored.loadConfig(path.string()),"invalid config load");
    require(restored.world.depthFps==120&&restored.world.depthWidth==1036&&restored.world.depthHeight==224&&std::isfinite(restored.world.scoreMargin),"invalid config clamped");
    {std::ofstream out(path);out<<"[world_model]\nmode=0\n";}
    require(restored.loadConfig(path.string())&&!restored.world.enabled&&!restored.world.references[2].valid(),"old profile cannot inherit new settings");
    for(const auto& h:restored.hotkeys)require(h.ctl_aim_motion_mode==0&&h.ctl_aim_motion_speed_percent==25,"old profiles leave continuous motion off");
    std::error_code ec;std::filesystem::remove(path,ec);std::cout<<"PASS configuration migration, round-trip and bounds\n";
}
void mappedPeople(){
    WorldSettings cfg;cfg.enabled=true;cfg.trainingHeadClass=0;cfg.trainingBodyClass=1;cfg.combatHeadClass=2;cfg.combatBodyClass=3;
    cfg.references[0]={200,100./320,1,"mapped"};cfg.references[0].headHeightRatio=20./320;cfg.references[0].bodyHeightRatio=100./320;
    WorldMemory m;const Box head{110,100,20,20},body{100,100,40,100};
    auto tracks=m.update({observation(1,head,2),observation(2,body,3)},cfg,0,"mapped",320,320,-1,-1,1000000,1,1000000,{},{});
    auto view=m.view(1000000,0);require(view.targets.size()==1&&tracks.size()==2&&tracks[0].id==tracks[1].id,"simultaneous combat head/body are one person without aim fusion");
    require(std::abs(view.targets[0].rangeMeters-200)<1e-8,"training body calibration transfers to combat body");const int id=view.targets[0].id;
    cfg.inferVirtualPerson=true;
    m.update({observation(3,head,2)},cfg,0,"mapped",320,320,-1,-1,1010000,2,1010000,{},{});view=m.view(1010000,0);
    require(view.targets.size()==1&&view.targets[0].id==id&&view.targets[0].inferredPerson&&view.targets[0].inferredBox.h==100,"head-only continuity and virtual body preserve one identity");
    require(std::abs(view.targets[0].rangeMeters-200)<1e-8,"combat head uses paired training head height");
    m.update({observation(4,head,2),observation(5,body,3)},cfg,0,"mapped",320,320,-1,-1,1020000,3,1020000,{},{});view=m.view(1020000,0);
    require(!view.targets[0].inferredPerson&&view.targets[0].id==id,"full body restores observed person");
    WorldMemory two;auto twoTracks=two.update({observation(1,head,2),observation(2,body,3),observation(3,{170,100,20,20},2),observation(4,{160,100,40,100},3)},cfg,0,"mapped",320,320,-1,-1,1000000,1,1000000,{},{});
    require(two.view(1000000,0).targets.size()==2&&twoTracks.size()==4,"one-to-one pairs preserve two nearby people");
    std::vector<Candidate> ambiguous{{head,2,.9},{{112,101,18,18},2,.9},{body,3,.9}};
    fuseHeadBody(ambiguous,2,3);require(ambiguous.size()==2,"aim fusion cannot consume two heads into one body");
    runtime::publishWorldView({});runtime::observeWorld({{head,2,.9},{body,3,.9}},cfg,"mapped",320,320,10,2000000,2000000,{});
    view=runtime::readWorldView();require(view.targets.size()==1&&view.lockedId<0&&view.targets[0].rangeMeters==200,"passive perception publishes persons and metres with no hotkey");
    auto snapshot=runtime::readWorldObservation(10,2000000);require(bool(snapshot),"exact-frame scene observation is available to controller");
    RecoveredAimController ctl;ControllerConfig cc;cc.world=cfg;cc.worldContext="mapped";cc.frameWidth=cc.frameHeight=320;cc.fovWidth=cc.fovHeight=320;
    cc.buckets.byClassId={Bucket::Delete,Bucket::Delete,Bucket::Aim,Bucket::Aim};cc.classPriorityById={-1,-1,0,1};ctl.setConfig(cc,{});
    ControlInput in;in.dtSec=in.trackingDtSec=.01;in.cross={120,140};in.nowUs=in.observationTimeUs=2000000;in.captureSequence=10;in.worldObservation=snapshot;in.candidates={{head,2,.9},{body,3,.9}};
    auto output=ctl.update(in);require(output.hasTarget&&output.targetId==view.targets[0].id&&output.targetClassId==2,"head priority uses same passive entity ID");
    runtime::publishWorldDecision(output.world);runtime::clearWorldSelection();view=runtime::readWorldView();
    require(view.lockedId<0&&view.targets.size()==1&&view.targets[0].rangeMeters==200,"releasing hotkey preserves passive scene and distance");
    cc.world.references[0].meters=20;cc.world.references[0].heightRatio=.5;ctl.setConfig(cc,{});in.worldObservation.reset();in.candidates={{{150,140,10,20},3,.9}};in.nowUs=in.observationTimeUs=3000000;in.captureSequence=20;
    output=ctl.update(in);require(output.hasTarget&&output.world.targets[0].rangeMeters>20,"reference metres never restrict acquisition beyond calibration distance");
    require(runtime::flashDistanceSatisfied(50,50)&&!runtime::flashDistanceSatisfied(51,50)&&!runtime::flashDistanceSatisfied(-1,50)&&!runtime::flashDistanceSatisfied(std::numeric_limits<double>::quiet_NaN(),50),"flash distance boundary and unknown range are explicit");
    bool latched=false;int64_t lastFire=0;
    require(!runtime::advanceAutoFlashLatch(false,false,1000,lastFire,latched)&&!latched,"unknown distance cannot fire");
    require(runtime::advanceAutoFlashLatch(true,true,1100,lastFire,latched)&&latched,"known qualifying distance fires once");
    require(!runtime::advanceAutoFlashLatch(false,false,1400,lastFire,latched)&&latched,"unknown distance does not rearm ongoing match");
    require(!runtime::advanceAutoFlashLatch(true,true,1500,lastFire,latched),"returning known distance cannot repeat sustained flash");
    require(!runtime::advanceAutoFlashLatch(false,true,1600,lastFire,latched)&&!latched,"known outside distance rearms");
    require(runtime::advanceAutoFlashLatch(true,true,1700,lastFire,latched),"re-entering known range can fire again");
    std::cout<<"PASS passive scene, mapped calibration, unfused parts, virtual body, unlimited range and distance flash\n";
}
void aimPoints(){
    AimPointConfig cfg;cfg.yOffset=.6;cfg.yOffsetMax=1;cfg.xOffset=.5;cfg.xOffsetMax=.5;cfg.nearestY=true;
    const Box box{100,100,40,100};const Vec2 center=box.center();Vec2 cross{160,130};
    require(computeAnchor(center,box,cfg,1,&cross).y==130,"nearest Y keeps crosshair height inside allowed interval");
    cross.y=160;require(computeAnchor(center,box,cfg,1,&cross).y==140,"nearest Y clamps to bottom boundary");
    cross.y=80;require(computeAnchor(center,box,cfg,1,&cross).y==100,"nearest Y clamps to top boundary");
    cfg.nearestY=false;cfg.regionsEnabled=true;cfg.regions={{.25,.8,.05,3},{.75,.2,.05,1}};
    int upper=0;for(int i=0;i<10000;++i){const auto point=computeAnchor(center,box,cfg,i);
        upper+=point.y<150;const auto& region=point.y<150?cfg.regions[0]:cfg.regions[1];const Vec2 rc{center.x+(region.x-.5)*box.w,center.y+(.5-region.y)*box.h};
        require((point-rc).norm()<=region.radius*40+1e-8,"weighted sample remains inside selected circle");
        const auto again=computeAnchor(center,box,cfg,i);require(again.x==point.x&&again.y==point.y,"same lock sample stays fixed");}
    require(upper>7300&&upper<7700,"weighted region probabilities follow 3:1 ratio");
    cfg.regions={{.5,.5,.2,1}};cfg.nearestY=true;cross.y=150;
    require(computeAnchor(center,box,cfg,123,&cross).y==150,"nearest Y works inside selected weighted region");
    std::cout<<"PASS nearest-Y boundaries, stable weighted sampling and probability distribution\n";
}
void intermittentIdentity(){
    WorldMemory memory;WorldSettings cfg;cfg.enabled=true;int entity=-1;int64_t sequence=0;
    for(int ms=0;ms<=700;ms+=5){
        const bool missing=(ms>=140&&ms<270)||(ms>=420&&ms<500);
        const double x=60+std::min(ms,550)*.16;
        std::vector<RecoveredTrack> raw;if(!missing)raw.push_back(observation(-1,{x,100,5,8}));
        const auto tracks=memory.update(raw,cfg,0,"intermittent",320,320,-1,-1,1000000+ms*1000,++sequence,1000000+ms*1000,{},{});
        if(!missing){require(tracks.size()==1,"moving tiny target is observed");if(entity<0)entity=tracks[0].id;
            require(tracks[0].id==entity,"moving small target preserves ID across gaps and a sudden stop");
            require(memory.view(1000000+ms*1000,0).targets.size()==1,"reacquisition cannot accumulate ghost entities");}
    }
    std::cout<<"PASS 200 FPS tiny-target identity through 130/80 ms misses and sudden stop\n";
}
void sceneMotion(){
    WorldSettings cfg;cfg.enabled=true;cfg.mode=1;cfg.references[0]={200,.125,0,"scene"};
    WorldSceneMotion motion;WorldView view;view.context="scene";view.mode=1;
    WorldTarget t;t.id=1;t.classId=0;t.observed=true;t.rangeMeters=80;t.depthQuality=.9;t.z=.75;
    double rawEnergy=0,filteredEnergy=0;WorldScenePose pose;
    const int64_t begin=10000000;
    for(int i=0;i<180;++i){
        const int64_t now=begin+i*33333;t.lastSeenUs=t.depthUs=now;t.box={150+(i%2?2.:-2.),120,20,40};
        t.z=i%2?.9:.6;t.rangeMeters=i%2?88:72;view.timeUs=now;view.targets={t};
        const auto out=motion.advance(view,cfg,true,320,320,now);require(out.size()==1,"scene pose is available");pose=out[0];
        if(i>30){const double raw=(t.box.centerX()-160)/(320/(2*std::tan(60*.008726646259971648)));
            rawEnergy+=raw*raw;filteredEnergy+=std::pow(pose.x/pose.z,2);}
    }
    require(filteredEnergy<rawEnergy*.3,"scene smoothing reduces small angular jitter without changing raw detections");
    const double heldX=pose.x,heldZ=pose.z,heldRange=pose.target.rangeMeters;const int64_t seen=t.lastSeenUs;
    t.observed=false;t.depthQuality=0;t.z=0;t.box.x=20;t.rangeMeters=300;view.targets={t};
    for(int i=1;i<=20;++i){const int64_t now=seen+i*33333;view.timeUs=now;const auto lost=motion.advance(view,cfg,false,320,320,now);
        if(i<=13){require(lost.size()==1,"short occlusion keeps a brief coast");pose=lost[0];
            require(pose.x==heldX&&pose.z==heldZ,"missing person without camera evidence holds its display pose");
            require(pose.target.rangeMeters==heldRange,"missing range cannot jump to a new fallback range");}
        else require(lost.empty(),"prediction older than 450ms cannot clutter the preview");}
    require(pose.opacity<1&&pose.opacity>0,"remembered loss fades gradually");
    t.observed=true;t.box={220,120,20,40};t.lastSeenUs=seen+21*33333;t.rangeMeters=80;t.depthQuality=.9;t.z=.75;t.depthUs=t.lastSeenUs;view.targets={t};view.timeUs=t.lastSeenUs;
    pose=motion.advance(view,cfg,true,320,320,t.lastSeenUs)[0];
    const double rawU=(t.box.centerX()-160)/(320/(2*std::tan(60*.008726646259971648)));
    require(std::abs(pose.x/pose.z-heldX/heldZ)<std::abs(rawU-heldX/heldZ)*.3,"reacquisition blends back instead of snapping");
    const auto rawBox=t.box;require(view.targets[0].box.x==rawBox.x&&view.targets[0].rangeMeters==80,"presentation cannot change controller observations");
    WorldSceneMotion fallback;t.box={160,120,20,40};t.lastSeenUs=t.depthUs=20000000;t.z=2;t.rangeMeters=20;t.depthQuality=.9;view.timeUs=t.lastSeenUs;view.targets={t};
    auto depthPose=fallback.advance(view,cfg,true,320,320,t.lastSeenUs)[0];
    t.depthQuality=0;t.lastSeenUs+=100000;view.timeUs=t.lastSeenUs;view.targets={t};
    auto metricPose=fallback.advance(view,cfg,false,320,320,t.lastSeenUs)[0];
    require(std::abs(metricPose.z-depthPose.z)<1e-9,"visible depth-to-metric fallback preserves the learned scene scale");
    t.observed=false;view.targets={t};view.timeUs=t.lastSeenUs+1600000;
    require(fallback.advance(view,cfg,false,320,320,view.timeUs).empty(),"expired entity and its render history are removed");
    std::cout<<"PASS scene jitter RMS ratio="<<std::sqrt(filteredEnergy/rawEnergy)<<", depth fallback, lost-pose freeze, fade and eased reacquisition\n";
}
void cameraAssociation(){
    WorldSettings cfg;cfg.enabled=true;WorldMemory memory;CameraMotion pan;pan.valid=true;pan.confidence=1;
    int id=-1;int64_t us=1000000;double x=260;
    for(int i=0;i<6;++i){
        if(i){x-=35;pan.transform=ImageTransform::translation(-35,2);}
        auto tracks=memory.update({observation(-1,{x,100.+i*2,8,14})},cfg,0,"pan",320,320,-1,-1,us,i+1,us,{}, {},pan);
        require(tracks.size()==1,"fast pan keeps measured tiny target");
        if(id<0)id=tracks[0].id;
        require(tracks[0].id==id&&memory.view(us,0).targets.size()==1,"camera pan cannot accumulate lost duplicate IDs");us+=10000;
    }
    const auto measured=memory.view(us,0).targets[0].box;pan.transform=ImageTransform::translation(-10,0);
    for(int i=0;i<3;++i){
        require(memory.update({},cfg,0,"pan",320,320,-1,-1,us,10+i,us,{}, {},pan).empty(),"camera-coasted geometry is never a control candidate");
        const auto target=memory.view(us,0).targets[0];
        require(target.box.x==measured.x&&std::abs(target.projectedBox.x-(measured.x-10*(i+1)))<1e-6,"camera transforms accumulate across occlusion without rewriting measurement");us+=10000;
    }
    x-=40;const auto again=memory.update({observation(-1,{x,110,8,14})},cfg,0,"pan",320,320,-1,-1,us,20,us,{}, {},pan);
    require(again.size()==1&&again[0].id==id,"reacquisition after camera-aligned occlusion preserves ID");
    pan.transform=ImageTransform::translation(-200,0);us+=10000;
    memory.update({},cfg,0,"pan",320,320,-1,-1,us,21,us,{}, {},pan);
    require(memory.view(us,0).targets[0].outOfView,"panned-out memory is marked outside the field of view");
    pan.transform=ImageTransform::translation(200,0);us+=10000;
    require(memory.update({observation(-1,{x,110,8,14})},cfg,0,"pan",320,320,-1,-1,us,22,us,{}, {},pan)[0].id==id,"turning back reconnects the same entity");
    pan.cut=true;pan.valid=false;us+=10000;
    const auto cut=memory.update({observation(-1,{200,100,8,14})},cfg,0,"pan",320,320,-1,-1,us,23,us,{}, {},pan);
    require(cut.size()==1&&cut[0].id!=id&&memory.view(us,0).targets.size()==1,"scene cut clears unrelated remembered people");
    std::cout<<"PASS explicit transform geometry, occlusion and relocalisation (no runtime background observer)\n";
}
void detectionOnlyWorldObservation(){
    using Observe=void(*)(const std::vector<Candidate>&,const WorldSettings&,const std::string&,
        int,int,uint64_t,int64_t,int64_t,const std::shared_ptr<const DepthFrame>&);
    static_assert(std::is_same_v<decltype(&runtime::observeWorld),Observe>,"world observation must not accept source images");
    for(int mode:{0,1}){
        runtime::publishWorldView({});WorldSettings settings;settings.enabled=true;settings.mode=mode;
        settings.references[0]={200,40./320,0,"detections-only"};
        int id=-1;
        for(int i=0;i<6;++i){const int64_t us=3000000+i*10000;
            runtime::observeWorld({{{140.+i,120,20,40},0,.95}},settings,"detections-only",320,320,i+1,us,us,{});
            const auto view=runtime::readWorldView();
            require(view.targets.size()==1&&view.targets[0].observed,"detection-only observation publishes targets in both modes");
            if(i==0)id=view.targets[0].id;
            require(view.targets[0].id==id&&std::abs(view.targets[0].rangeMeters-200)<1e-6,"identity and range remain available without background observation");
            require(!view.cameraMotion.valid&&!view.cameraMotion.cut&&view.cameraMotion.processingMs==0,"no background motion estimator contributes to frame publication");
            const auto point=view.cameraPose.map({100,100});
            require(point.x==100&&point.y==100,"no inferred background camera transform is applied");
            require(bool(runtime::readWorldObservation(i+1,us)),"same-frame snapshot remains available without an image dependency");
        }
        runtime::clearWorldSelection();require(runtime::readWorldView().targets.size()==1,"passive target memory remains after releasing the hotkey");
        settings.enabled=false;runtime::observeWorld({},settings,"detections-only",320,320,7,3070000,3070000,{});
        require(runtime::readWorldView().targets.empty(),"disabling world perception still clears memory");
    }
    std::cout<<"PASS detection/depth-only observation: no background image, identity, range, frame alignment and passive memory\n";
}
void cameraPreview(){
    WorldSettings cfg;cfg.enabled=true;WorldSceneMotion scene;WorldView view;view.context="camera-scene";view.timeUs=view.capturedUs=1000000;
    WorldTarget t;t.id=1;t.observed=true;t.lastSeenUs=1000000;t.box={150,100,20,50};view.targets={t};
    const auto before=scene.advance(view,cfg,false,320,320,1000000)[0];
    t.observed=false;t.projectedBox={110,100,20,50};view.targets={t};view.timeUs=view.capturedUs=1010000;
    view.cameraMotion.valid=true;view.cameraMotion.transform=ImageTransform::translation(-40,0);
    const auto after=scene.advance(view,cfg,false,320,320,1010000)[0];
    const double focal=320/(2*std::tan(60*.008726646259971648));
    require(std::abs(after.x/after.z-before.x/before.z+40/focal)<1e-6,"preview follows camera even during target occlusion");
    const auto repeated=scene.advance(view,cfg,false,320,320,1020000)[0];
    require(std::abs(repeated.x/ repeated.z-after.x/after.z)<1e-6,"UI refresh cannot apply the same camera transform twice");
    t.outOfView=true;view.targets={t};require(scene.advance(view,cfg,false,320,320,1030000).empty(),"out-of-view coast is hidden immediately");
    t.outOfView=false;t.stable=false;view.targets={t};require(scene.advance(view,cfg,false,320,320,1040000).empty(),"single-frame tentative people do not clutter preview");
    WorldMemory memory;WorldSceneMotion slowScene;CameraMotion step;step.valid=true;
    auto us=int64_t(2000000);double x=150;
    memory.update({observation(-1,{x,100,20,50})},cfg,0,"slow-ui",320,320,-1,-1,us,1,us,{}, {},step);
    us+=10000;memory.update({observation(-1,{x,100,20,50})},cfg,0,"slow-ui",320,320,-1,-1,us,2,us,{}, {},step);
    const auto start=slowScene.advance(memory.view(us,0),cfg,false,320,320,us)[0];
    step.transform=ImageTransform::translation(-12,0);
    for(int i=0;i<6;++i){us+=10000;x-=12;memory.update({observation(-1,{x,100,20,50})},cfg,0,"slow-ui",320,320,-1,-1,us,3+i,us,{}, {},step);}
    const auto skipped=slowScene.advance(memory.view(us,0),cfg,false,320,320,us)[0];
    require(std::abs(skipped.x/skipped.z-start.x/start.z+72/focal)<1e-6,"slower UI composes every intervening camera step without trailing");
    std::cout<<"PASS camera-aligned display, refresh deduplication and hidden stale/tentative people\n";
}
void distanceStability(){
    WorldSettings cfg;cfg.enabled=true;cfg.references[0]={200,20./320,0,"distance"};
    double worstRaw=0,worstFiltered=0,minEnd=1e9,maxEnd=0;
    for(int fps:{30,60,144,240}){
        WorldMemory memory;uint64_t sequence=0;int64_t us=1000000;
        auto observe=[&](double height,int bank=0){
            memory.update({observation(-1,{150,130-height*.5,10,height})},cfg,bank,"distance",320,320,-1,-1,us,++sequence,us,{},{});
            return memory.view(us,0).targets[0];
        };
        observe(20);
        for(int i=1;i<=fps*2;++i){
            us=1000000+int64_t(i)*1000000/fps;
            const double height=i%17==0?11:i%3==0?18:i%3==1?22:20;
            const auto t=observe(height);
            worstRaw=std::max(worstRaw,std::abs(t.rawRangeMeters-200));
            worstFiltered=std::max(worstFiltered,std::abs(t.rangeMeters-200));
            require(t.rangeMeters>190&&t.rangeMeters<210,"small distant-box jitter and isolated occlusion cannot move range by tens of metres");
        }
        // Sustained real range change is accepted after confirmation and moves
        // gradually; a single/short burst cannot teleport the person.
        for(int i=1;i<=fps*5;++i){
            us=3000000+int64_t(i)*1000000/fps;const auto t=observe(4000./300);
            if(i*1000/fps<=100)require(t.rangeMeters<211,"distance jump cannot pass on a short burst");
            if(i==fps*5)require(t.rangeMeters>285&&t.rangeMeters<301,"persistent new range eventually converges");
        }
        // Start a separate identity/state for a smooth 15 m/s approach.
        memory.reset();us=10000000;observe(20);
        for(int i=1;i<=fps*4;++i){us=10000000+int64_t(i)*1000000/fps;observe(4000./(200.-60.*i/(fps*4)));}
        const double end=memory.view(us,0).targets[0].rangeMeters;
        require(end>140&&end<152,"continuous approach remains responsive");minEnd=std::min(minEnd,end);maxEnd=std::max(maxEnd,end);
        cfg.references[1]={80,20./320,0,"distance"};us+=1000000/fps;
        require(std::abs(observe(20,1).rangeMeters-80)<1e-8,"bank changes do not blend incompatible calibration scales");
        cfg.references[1]={};us+=1000000/fps;require(observe(20,1).rangeMeters<0,"invalid reference cannot retain a filtered known distance");
    }
    require(maxEnd-minEnd<1.5,"distance dynamics use elapsed time across detector frame rates");
    WorldMemory memory;int64_t us=20000000;uint64_t seq=1;
    for(int i=0;i<35;++i){us+=10000;memory.update({observation(-1,{150,120,10,i<30?20.:13.5})},cfg,0,"distance",320,320,-1,-1,us,seq++,us,{},{});}
    auto view=memory.view(us,0);require(view.targets[0].rawRangeMeters>290&&view.targets[0].rangeMeters<210,"raw current-frame estimate remains available beside stable distance");
    RecoveredAimController ctl;ControllerConfig cc;cc.world=cfg;cc.worldContext="distance";cc.frameWidth=cc.frameHeight=320;cc.fovWidth=cc.fovHeight=320;cc.buckets.byClassId={Bucket::Aim};ctl.setConfig(cc,{});
    ControlInput in;in.dtSec=in.trackingDtSec=.01;in.cross={160,160};in.nowUs=in.observationTimeUs=us;in.captureSequence=view.sequence;
    in.worldObservation=std::make_shared<const WorldView>(view);in.candidates={{{150,120,10,13.5},0,.9}};
    const auto output=ctl.update(in);require(output.hasTarget&&output.world.targets[0].rangeMeters==view.targets[0].rangeMeters,"controller cannot overwrite stabilised perception metres with raw box jitter");
    WorldSceneMotion scene;cfg.mode=1;WorldTarget t;t.id=1;t.observed=true;t.box={150,120,20,40};t.depthQuality=.9;t.z=1;
    WorldView depthView;depthView.context="relative-depth";double lastZ=0;
    for(int i=0;i<50;++i){us=30000000+i*33333;t.lastSeenUs=t.depthUs=us;t.z=i>=20&&i<23?4:1;depthView.targets={t};depthView.timeUs=us;
        const auto pose=scene.advance(depthView,cfg,true,320,320,us)[0];if(i==19)lastZ=pose.z;
        if(i>=20)require(std::abs(pose.z-lastZ)<.02,"brief relative-depth spikes cannot eject a person into the distance");}
    std::cout<<"PASS range jitter, outlier bursts, sustained changes, calibration reset, controller handoff and depth spikes; raw max="<<worstRaw<<"m filtered max="<<worstFiltered<<"m, FPS spread="<<maxEnd-minEnd<<"m\n";
}
void depthControlStability(){
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=320;cfg.fovWidth=cfg.fovHeight=320;cfg.buckets.byClassId={Bucket::Aim};cfg.world.enabled=true;cfg.worldContext="same-control";
    RecoveredAimController base,enhanced;RecoveredPidConfig pid;base.setConfig(cfg,pid);auto three=cfg;three.world.mode=1;enhanced.setConfig(three,pid);
    WorldMemory memory;int64_t us=40000000;
    for(int i=0;i<200;++i){
        us+=8333;const double offset=std::sin(i*.03)*4;
        std::vector<Candidate> boxes{{{140+offset,140,10,40},0,.9},{{170+offset,140,10,40},0,.9}};
        memory.update({observation(-1,boxes[0].box),observation(-1,boxes[1].box)},cfg.world,0,cfg.worldContext,320,320,-1,-1,us,i+1,us,{},{});
        auto view=memory.view(us,0),depthView=view;depthView.mode=1;
        for(size_t j=0;j<depthView.targets.size();++j){auto& t=depthView.targets[j];t.depthQuality=(i+j)%2?1:0;t.z=(i%3?8:.1);t.depthUs=us;t.inverseDepth=i%2?.1:100;}
        if(i==70){three.world.depthWidth=518;enhanced.setConfig(three,pid);}
        if(i==110){three.world.mode=0;enhanced.setConfig(three,pid);}
        if(i==140){three.world.mode=1;enhanced.setConfig(three,pid);}
        ControlInput input;input.dtSec=input.trackingDtSec=.008333;input.cross={160,160};input.nowUs=input.observationTimeUs=us;input.captureSequence=i+1;input.candidates=boxes;
        input.worldObservation=std::make_shared<const WorldView>(view);const auto a=base.update(input);
        input.worldObservation=std::make_shared<const WorldView>(depthView);const auto b=enhanced.update(input);
        require(a.hasTarget&&b.hasTarget&&a.targetId==b.targetId&&a.counts.x==b.counts.x&&a.counts.y==b.counts.y,"3D depth noise, resolution/mode changes cannot alter PID output or target identity");
    }
    runtime::publishWorldView({});WorldSettings settings;settings.enabled=true;
    runtime::observeWorld({{{140,140,10,40},0,.9}},settings,"mode-switch",320,320,1,us+10000,us+10000,{});
    const int id=runtime::readWorldView().targets[0].id;settings.mode=1;
    runtime::observeWorld({{{140,140,10,40},0,.9}},settings,"mode-switch",320,320,2,us+20000,us+20000,{});
    require(runtime::readWorldView().targets[0].id==id,"enabling depth preserves passive world IDs");
    require(depth::budgetPeriodUs(15,20,true)>=250000&&depth::budgetPeriodUs(15,20,false)>=80000&&depth::budgetPeriodUs(5,1,false)==200000,"depth scheduling respects FPS cap and prioritises foreground aiming");
    std::cout<<"PASS exact 2D/3D control equivalence under depth spikes, live mode/size changes, passive identity retention and GPU budget\n";
}
void adaptiveSizes(){
    const runtime::ImageSize requested[]={{640,480},{512,384},{416,320},{320,256},{256,192}};
    for(const auto expected:requested){
        const int width=expected.width;
        const auto size=runtime::detectionSize(width,true);
        require(size.width==width&&size.height==expected.height,"all corrected crop sizes are exact stride multiples");
        require(runtime::detectionSize(width,false).height==width,"disabled adaptive mode keeps square capture");
        const auto aligned=runtime::alignedModelSize(size);
        require(aligned.width%32==0&&aligned.height%32==0&&aligned.height==size.height&&aligned.width==size.width,"capture and dynamic model use identical dimensions without padding");
        for(const auto model:{aligned,runtime::ImageSize{width,width},runtime::ImageSize{640,640}}){
            const auto m=runtime::inputMapping(width,size.height,model.width,model.height,true);
            require(std::abs(m.sourceX(m.left+m.width*.5)-width*.5)<.001&&std::abs(m.sourceY(m.top+m.height*.5)-size.height*.5)<.001,"static and dynamic model centers map back to crop center");
            require(std::abs(m.sourceX(m.left+m.width)-width)<.001&&std::abs(m.sourceY(m.top+m.height)-size.height)<.001,"padded model edges map back without height stretch");
        }
        runtime::FrameContext frame{1,100,width,size.height};
        runtime::FrameCrosshair point{frame,width*.5,size.height*.5,0,true};
        const auto mapped=point.forDetection(frame,0,width,size.height);
        require(mapped&&mapped->x==width*.5&&mapped->y==size.height*.5,"color crosshair stays in rectangular pixels");
        runtime::CrosshairFrameHold hold;
        const auto fallback=hold.resolve(frame,{},0,width,0,1,size.height);
        require(fallback.x==width*.5&&fallback.y==size.height*.5,"color miss falls back to rectangle center");
        Config c;c.detection_resolution=width;
        const auto original=runtime::worldContextKey(c);
        c.world.references[0]={200,.125,0,original,.025,.125};
        runtime::setAdaptiveInferenceSize(c,true);
        const auto ctl=runtime::aim_loop::toControllerConfig(runtime::aim_loop::flattenProfile(HotkeyProfile{},width,{},c));
        require(ctl.frameWidth==size.width&&ctl.frameHeight==size.height,"controller uses exact crop dimensions for clamping and tracking");
        const auto& ref=c.world.references[0];
        require(ref.context==runtime::worldContextKey(c)&&std::abs(ref.heightRatio*size.height-.125*width)<1e-9,"crop switch preserves calibrated object pixel height and range");
        runtime::setAdaptiveInferenceSize(c,false);
        require(c.world.references[0].context==original&&std::abs(c.world.references[0].heightRatio-.125)<1e-9,"switching off restores original calibration without drift");
        if(expected.height!=width*3/4){
            runtime::setAdaptiveInferenceSize(c,true);
            auto& legacy=c.world.references[0];
            legacy.context=runtime::worldContextKey(c);legacy.context.resize(legacy.context.size()-std::string("|stride32").size());
            legacy.heightRatio=.125*width/(width*3/4);legacy.headHeightRatio=.025*width/(width*3/4);legacy.bodyHeightRatio=legacy.heightRatio;
            runtime::migrateAdaptiveCropReferences(c);
            require(legacy.context==runtime::worldContextKey(c)&&std::abs(legacy.heightRatio*expected.height-.125*width)<1e-9&&std::abs(legacy.headHeightRatio*expected.height-.025*width)<1e-9,"previous unaligned adaptive calibration migrates to actual crop height");
            const auto converted=legacy;runtime::migrateAdaptiveCropReferences(c);
            require(converted==legacy,"adaptive calibration migration cannot run twice");
        }
    }
    std::cout<<"PASS stride-aligned adaptive crops, identical dynamic inputs, static compatibility, color centers and calibration migration\n";
}
void algorithmIsolation(){
    WorldSettings settings;settings.enabled=true;
    for(int from:{0,1,2,3})for(int to:{0,1,2,3})if(from!=to){
        runtime::setWorldControlAlgorithm(from);runtime::publishWorldView({});
        runtime::observeWorld({{{40,100,10,40},0,.9}},settings,"algorithm-isolation",320,320,100,50000000,50000000,{});
        require(runtime::readWorldObservation(100,50000000)!=nullptr,"active algorithm owns its observation cache");
        auto decision=runtime::readWorldView();require(!decision.targets.empty(),"source world identity exists");
        decision.lockedId=decision.targets[0].id;runtime::publishWorldDecision(decision);
        runtime::setWorldControlAlgorithm(to);
        require(runtime::readWorldView().targets.empty()&&runtime::readWorldView().lockedId<0,"world identity and decisions do not cross algorithms");
        require(!runtime::readWorldObservation(100,50000000),"old algorithm observations cannot enter the new controller");
        runtime::observeWorld({{{240,100,10,40},0,.9}},settings,"algorithm-isolation",320,320,101,50004167,50004167,{});
        require(runtime::readWorldObservation(101,50004167)!=nullptr,"destination records its own observation");
        require(runtime::readWorldView().targets.size()==1,"destination has no retained source entities");
        runtime::setWorldControlAlgorithm(from);
        require(!runtime::readWorldObservation(100,50000000)&&runtime::readWorldView().targets.empty(),"returning to an algorithm starts a fresh world history");
    }
    runtime::setWorldControlAlgorithm(0);runtime::publishWorldView({});
    std::cout<<"PASS all twelve world-perception algorithm switches isolate identity, observations and decisions\n";
}
int main(){featureBatchPersistence();adaptiveSizes();switches();memory();controller();mappedPeople();aimPoints();persistence();intermittentIdentity();sceneMotion();cameraAssociation();detectionOnlyWorldObservation();cameraPreview();distanceStability();depthControlStability();algorithmIsolation();}
