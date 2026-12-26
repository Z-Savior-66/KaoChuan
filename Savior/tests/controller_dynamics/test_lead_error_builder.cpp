#include "control/lead_error_builder.h"
#include <iostream>
#include <cstdlib>
using namespace control;
void check(bool ok,const char* reason){if(!ok){std::cerr<<reason<<'\n';std::exit(1);}}
void near(double a,double b,double tol,const char* reason){if(std::abs(a-b)>tol)std::cerr<<"actual="<<a<<" expected="<<b<<'\n';check(std::abs(a-b)<=tol,reason);}
RecoveredPidConfig tune(){RecoveredPidConfig p;p.kpX=1;p.kiX=p.kiY=p.kdX=p.kdY=0;p.deadzoneX=p.deadzoneY=0;p.leadHalfBox=1;p.motionPixelsPerCountX=1;p.smoothMaxPixel=100;return p;}
int main(){
 for(int fps:{120,240,480}){
    auto p=tune();RecoveredPid pid;pid.setConfig(p);LeadErrorBuilder b;
    double x=0;int64_t stamp=1000000;const double dt=1./fps;
    auto step=[&](double v,Vec2 e=Vec2{},Vec2 ff=Vec2{},double own=0.){
        x+=v*dt-own;stamp+=int64_t(std::llround(dt*1e6));
        return b.update(x,own,80,stamp,dt,dt,true,e,ff,pid);
    };
    step(0);
    for(int i=0;i<20;++i)near(step(i%2?15:-15).applied,0,1e-9,"noise must not activate");
    for(int i=0;i<20;++i)near(step(10).applied,0,1e-9,"small movement must not activate");
    LeadErrorBuilder::Result r;
    for(int i=0;i<5;++i)r=step(240);
    near(r.applied,240*dt*3,.003,"tracking deficit must build within five images");
    check(r.applied<r.limit/2,"cap must not become the demand");
    const auto original=pid;for(int i=0;i<10;++i)step(240);
    auto unchanged=original;near(pid.update({3,0},{},dt).beforeRounding.x,unchanged.update({3,0},{},dt).beforeRounding.x,0,"estimation must not mutate PID");
    for(int i=0;i<5;++i)r=step(960);
    near(r.applied,960*dt*3,.003,"acceleration must refresh demand");
    for(int i=0;i<5;++i)r=step(0);
    near(r.applied,0,1e-9,"stop must clear extra error");
    for(int i=0;i<5;++i)r=step(-240);
    check(r.applied<0,"reverse must construct opposite error");
    for(int i=0;i<5;++i)r=step(0,{}, {},4);
    near(r.applied,0,1e-9,"camera movement around still target must not trigger");
    for(int i=0;i<5;++i)r=step(240,{20,0});
    near(r.applied,0,1e-9,"adequate original correction must not receive extra error");
    p.feedforwardX=1;pid.setConfig(p);
    for(int i=0;i<5;++i)r=step(240,{}, {20,0});
    near(r.applied,0,1e-9,"adequate FF must not receive extra error");
    p.leadHalfBox=0;pid.setConfig(p);near(step(240).applied,0,0,"zero setting bypasses builder");
    p=tune();p.leadHalfBox=.1f;pid.setConfig(p);b.reset();step(0);
    for(int i=0;i<5;++i)r=step(24000);
    check(r.limited&&r.applied<=4.00001,"unreachable demand must remain capped and report the limit");
    const double held=r.applied;
    near(b.update(x,0,80,stamp,dt,dt,true,{}, {},pid).applied,held,0,"duplicate image cannot advance construction");
    near(b.update(x,0,80,stamp+1,dt,dt,false,{}, {},pid).applied,0,0,"stale image must clear construction");
    p=tune();p.kdX=.12f;p.smoothMaxPixel=5;pid=RecoveredPid{};pid.setConfig(p);pid.update({}, {},dt);b.reset();step(0);
    for(int i=0;i<5;++i)r=step(240);
    check(std::isfinite(r.applied)&&r.limited,"real derivative saturation must limit fast construction");
 }
 std::cout<<"PASS bounded error demand, 5-frame response, motion gates and PID isolation\n";
}
