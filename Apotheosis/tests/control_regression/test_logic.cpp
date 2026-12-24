#include "mouse/dhzbox_driver.h"
#include <ws2tcpip.h>
#include "control/dynamic_fov.h"
#include "runtime/aim_path_config.h"
#include "mouse/am_trigger.h"
#include "mouse/trigger_scope.h"
#include "mouse/seamless_stop.h"
#include "mouse/switch31_shot_gate.h"
#include "mouse/post_shot_target.h"
#include "macro/rule_logic.h"
#include "macro/rule_executor.h"
#include "runtime/frame_crosshair.h"
#include "runtime/crosshair_frequency.h"
#include "keyboard/hotkey_selection.h"
#include <limits>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <thread>

void check(bool ok, const char* message) {
    if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}
bool nearlyEqual(double a, double b) { return std::abs(a - b) < 1e-6; }

void fovTests() {
    control::DynamicFov fov;
    fov.configure({240, 180}, true, 40, 200, 120);
    check(fov.contains({115, 85, 4, 4}, {}, false), "rectangle admits a corner box");
    check(!fov.contains({121, 0, 5, 5}, {}, false), "rectangle excludes outside box");
    fov.follow({100, 60, 10, 10}, {}, .1);
    check(nearlyEqual(fov.radii().x, 70) && nearlyEqual(fov.radii().y, 55), "continuous shrink reaches both midpoints together");
    fov.follow({100, 60, 10, 10}, {}, .1);
    check(nearlyEqual(fov.radii().x, 20) && nearlyEqual(fov.radii().y, 20), "shrink at exact deadline, even far away");
    check(fov.contains({100, 60, 10, 10}, {}, true), "established lock survives shrink");
    check(!fov.contains({100, 60, 10, 10}, {}, false), "shrink limits competitors");
    fov.release(.06);
    check(nearlyEqual(fov.radii().x, 70), "continuous expansion reaches its midpoint");
    fov.release(.06);
    check(nearlyEqual(fov.radii().x, 120), "expand at exact deadline");
    fov.follow({}, {}, .1);const auto halfway=fov.radii();fov.release(.001);const auto reversed=fov.radii();
    check(reversed.x>halfway.x && reversed.x<=halfway.x+1.25,
          "reversal is bounded by one millisecond of motion on the existing easing curve");
    fov.configure({240, 180}, true, 40, 0, 0); fov.follow({}, {}, .01);
    check(nearlyEqual(fov.radii().x, 20), "zero shrink wait");
    fov.release(.01); check(nearlyEqual(fov.radii().x, 120), "zero expansion wait");
    fov.follow({}, {}, .01); fov.release(.06); fov.follow({}, {}, .01); fov.release(.01);
    fov.configure({240, 180}, false, 40, 200, 120);
    check(nearlyEqual(fov.radii().x, 120), "disable restores base size");
    std::cout << "PASS rectangular FOV, continuous shrink/expand and smooth reversal\n";
}

void curveTests() {
    HotkeyProfile inactive;inactive.aim_path_influence=100;
    for(int mode:{0,1,2,4}){inactive.aim_path_mode=mode;check(!runtime::aim_loop::hasConfiguredCurve(inactive),"straight/unconfigured paths preserve original deadzone behavior");}
    for (int mode : {1, 2, 4}) for (double kp : {.05, .2, .8, 1.6}) {
        HotkeyProfile hk;
        hk.aim_path_mode = mode; hk.aim_path_influence = 100;
        hk.aim_path_bezier_cx1 = 1.0 / 3; hk.aim_path_bezier_cx2 = 2.0 / 3;
        hk.aim_path_bezier_cy1 = hk.aim_path_bezier_cy2 = .08 / 3;
        auto samples = std::make_shared<std::vector<float>>(32768);
        for (int i = 0; i < 32768; ++i) {
            const double t = double(i) / 32767;
            (*samples)[i] = float(.08 * t * (1 - t));
        }
        hk.aim_path_custom_samples = samples;
        hk.aim_path_neural_trained = true;
        hk.aim_path_neural_weights[24] = float(std::atanh(.02));
        boss::AimPathDriver path; path.configure(runtime::aim_loop::pathParamsFrom(hk));
        double x = 0, y = 0, peak = 0, minimum = 0, carryX = 0, carryY = 0;
        for (int i = 0; i < 300; ++i) {
            const double rawX = kp * (400 - x) / .91 + carryX;
            const double rawY = -kp * y / .91 + carryY;
            const double bx = std::trunc(rawX), by = std::trunc(rawY);
            carryX = rawX - bx; carryY = rawY - by;
            const auto move = path.step(400, 0, x, y, .01, 10, bx, by);
            check(std::isfinite(move.move_x) && std::isfinite(move.move_y), "finite curved move");
            check(std::hypot(move.move_x, move.move_y) <= std::hypot(bx, by) + 1e-6, "curve cannot amplify PID magnitude");
            x += std::round(move.move_x) * .91; y += std::round(move.move_y) * .91;
            peak = std::max(peak, y); minimum = std::min(minimum, y);
        }
        check(peak <= 8.91 && minimum >= -.91, "micro arc stays inside trained envelope across KP values");
        check(std::hypot(400 - x, y) < 10, "curve still converges");
        const auto residual = path.step(400, 0, 350, 0, .01, 10, 7, .25);
        check(nearlyEqual(residual.move_x, 7) && nearlyEqual(residual.move_y, .25), "completed curve does not restart for same target");
        hk.aim_path_mode = 0; path.configure(runtime::aim_loop::pathParamsFrom(hk));
        for (int i = 0; i < 20; ++i) {
            const auto move = path.step(400, 0, 0, 0, .01, 10, 9.25, -3.5);
            check(move.move_x == 9.25 && move.move_y == -3.5, "curve off is exact passthrough");
        }
        hk.aim_path_mode = mode; hk.aim_path_influence = 0;
        path.configure(runtime::aim_loop::pathParamsFrom(hk));
        const auto zero = path.step(400, 0, 0, 0, .01, 10, .1, -.1);
        check(zero.move_x == .1 && zero.move_y == -.1, "zero influence preserves tiny moves");
        std::cout << "PASS curve mode=" << mode << " kp=" << kp << " peak_px=" << peak << " min_px=" << minimum << '\n';
    }
    boss::AimPathDriver straight;
    boss::AimPathDriver::Params empty;
    empty.mode = boss::AimPathDriver::Mode::Custom;
    empty.strength = 1;
    empty.custom_samples = std::make_shared<std::vector<float>>(256, 0.0f);
    straight.configure(empty);
    straight.step(400, 0, 0, 0, .01, 1, 10, 0);
    const auto filtered = straight.step(400, 0, 100, 3, .01, 1, 10, -.25);
    check(filtered.move_x == 10 && filtered.move_y == -.25, "straight custom path preserves PID lateral damping");
}

void triggerTests() {
    boss::AmTriggerFsm trigger;
    trigger.configure(boss::AmFireMode::SmartContinuous, 20);
    check(!trigger.tick({false, true, -1, 0, true}, true, 0, 0, 0, 0, 0, 0, 0).press_left,
          "target presence alone cannot start shooting");
    check(trigger.tick({true, true, 1, 10, true}, true, 0, 0, 0, 0, 0, 0, 0).press_left,
          "first hit starts shooting");
    for (int time : {20, 200, 2000}) {
        check(trigger.smartContinuousActive(true), "body/another class retains smart continuous");
        check(!trigger.tick({false, true, -1, time, true}, true, 0, 0, 0, 0, 0, 0, 0).release_left,
              "off-zone/missing head does not stop while any target remains");
    }
    check(!trigger.tick({false, true, -1, 2010, false}, true, 0, 0, 0, 0, 0, 0, 0).release_left,
          "loss grace starts when all detections disappear");
    check(trigger.tick({false, true, -1, 2030, false}, true, 0, 0, 0, 0, 0, 0, 0).release_left,
          "all targets gone stops at grace deadline");
    trigger.configure(boss::AmFireMode::Continuous, 0);
    trigger.tick({true, true, 1, 3000}, true, 0, 60, 0, 0, 0, 0, 0);
    trigger.confirmPress(3000);
    check(!trigger.releaseIfDue(3059) && trigger.releaseIfDue(3060),
          "ordinary continuous releases at its configured duration");
    check(!trigger.tick({true, true, 1, 4000}, true, 0, 60, 0, 0, 0, 0, 0).press_left,
          "holding the same hotkey cannot start another timed press");
    trigger.reset();
    std::cout << "PASS smart continuous target-presence policy\n";
}

void neuralTrainingTests() {
    std::vector<boss::NeuralTrajectory> recordings(10);
    for (size_t j = 0; j < recordings.size(); ++j) {
        for (int i = 0; i < boss::kNeuralTrainingSamples; ++i) {
            const double t = double(i) / (boss::kNeuralTrainingSamples - 1);
            const double peak = .02 + .0002 * (int(j) - 5);
            recordings[j].push_back({t, peak * 4 * t * (1 - t)});
        }
    }
    const auto trained = boss::trainNeuralCurve(recordings);
    check(trained.success && trained.quality.validationRmse < .001, "micro-arc training quality");
    double peak = 0;
    for (int i = 0; i <= 100; ++i) {
        const double value = boss::evaluateNeuralCurve(trained.weights, i / 100.0);
        check(value >= -.0001 && value <= .021, "trained micro arc has no wave or amplified peak");
        peak = std::max(peak, value);
    }
    check(peak >= .018, "training preserves the micro arc");
    std::cout << "PASS recorded micro-arc training: peak_ratio=" << peak
              << " validation_rmse=" << trained.quality.validationRmse << '\n';
}

void chordTests() {
    macros::Program p; p.enabled = true; p.trigger = "LeftControl+U";
    for (bool reverse : {false, true}) {
        macros::RuleGate gate; macros::RuleSnapshot s;
        check(!gate.poll(p, s), "initialize gate");
        s.now = 10; s.keys.insert(reverse ? "U" : "LeftControl");
        check(!gate.poll(p, s), "one key cannot trigger chord");
        s.now = 20; s.keys.insert(reverse ? "LeftControl" : "U");
        check(gate.poll(p, s), "both keys trigger in either order");
        s.now = 30; check(!gate.poll(p, s), "held chord cannot retrigger key-down");
        s.keys.erase("U"); check(!macros::keyDown(s, p.trigger), "either release ends held chord");
    }
    check(macros::decodeText(macros::encodeText(p.trigger)) == p.trigger, "chord roundtrip persistence");
    std::cout << "PASS simultaneous chord order and persistence\n";
}

void hotkeyPriorityTests(){
    std::vector<HotkeyProfile> profiles(4);for(auto& p:profiles){p.group="main";p.enabled=true;}
    profiles[0].keys={"RightMouseButton"};profiles[1].keys={"X2MouseButton"};
    profiles[2].keys={"RightMouseButton","LeftControl"};profiles[2].keys_chord=true;profiles[3].group="other";
    const auto pressed=[](const std::vector<std::string>& keys){return keys.empty()||keys[0]=="RightMouseButton"||keys[0]=="X2MouseButton"||keys[0]=="LeftControl";};
    check(selectActiveHotkeyIndex(profiles,"main",pressed)==2,"a held chord wins over either constituent key");
    profiles[2].enabled=false;
    std::swap(profiles[0],profiles[1]);check(selectActiveHotkeyIndex(profiles,"main",pressed)==0&&profiles[0].keys[0]=="X2MouseButton","reordering changes runtime priority");
    profiles[0].enabled=false;check(selectActiveHotkeyIndex(profiles,"main",pressed)==1,"disabled higher priority yields to next");
    profiles[0]=profiles[1];profiles[0].enabled=true;check(preferredHotkey(profiles,1)==0,"identical bindings default to top");
    activateHotkey(profiles,1);check(selectActiveHotkeyIndex(profiles,"main",pressed)==1,"explicit same-binding activation remains supported");
    std::cout<<"PASS top-to-bottom hotkey priority, order changes, disabled/group isolation and explicit activation\n";
}
void dhzTests() {
    hotkeyPriorityTests();
    WSADATA wsa{}; check(!WSAStartup(MAKEWORD(2, 2), &wsa), "test Winsock startup");
    SOCKET server = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in address{}; address.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    check(!bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)), "test UDP bind");
    int length = sizeof(address); getsockname(server, reinterpret_cast<sockaddr*>(&address), &length);
    DWORD timeout = 500; setsockopt(server, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&timeout), sizeof(timeout));
    {
        mouse_driver::DhzboxMiniDriver driver("127.0.0.1", ntohs(address.sin_port), 88);
        check(driver.isOpen() && driver.monitorAvailable(), "DHZ sender and monitor initialized");
        check(!driver.deviceConfirmed(), "socket alone does not claim device confirmation");
        char data[96]; const int count = recv(server, data, 95, 0); check(count > 0, "monitor registration sent");
        std::string registration = mouse_driver::DhzboxMiniDriver::encode(std::string(data, count), -88);
        int port = 0; check(std::sscanf(registration.c_str(), "monitor(%d)", &port) == 1 && port > 0, "valid monitor port");
        sockaddr_in monitor = address; monitor.sin_port = htons(port);
        const char* invalid = "0|2|0|0|0|";
        sendto(server, invalid, 10, 0, reinterpret_cast<sockaddr*>(&monitor), sizeof(monitor));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        check(!driver.deviceConfirmed(), "invalid report ignored");
        const char* report = "1|0|1|0|1|";
        sendto(server, report, 10, 0, reinterpret_cast<sockaddr*>(&monitor), sizeof(monitor));
        for (int i = 0; i < 50 && !driver.deviceConfirmed(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        check(driver.deviceConfirmed(), "physical report confirms connection");
        check(driver.physicalButtonPressed(1) == 1 && driver.physicalButtonPressed(2) == 1 &&
              driver.physicalButtonPressed(3) == 0 && driver.physicalButtonPressed(5) == 1, "report button order");
        check((driver.capabilities()&mouse_driver::kCapKeyboard)!=0,"DHZ declares keyboard send capability");
        check(driver.tapKey(32,1)&&driver.tapKey(30,1),"31 uses keyboard taps on DHZ");
        for(const char* expected:{"keydown(KEY_3)","keyup(KEY_3)","keydown(KEY_1)","keyup(KEY_1)"}){
            const int n=recv(server,data,95,0);check(n>0&&mouse_driver::DhzboxMiniDriver::encode(std::string(data,n),-88)==expected,"DHZ sends symbolic key names with paired releases");
        }
        check(driver.keyDown(224)&&driver.keyUp(224),"DHZ supports modifier keys");
        for(const char* expected:{"keydown(KEY_MOD_LCTRL)","keyup(KEY_MOD_LCTRL)"}){
            const int n=recv(server,data,95,0);check(n>0&&mouse_driver::DhzboxMiniDriver::encode(std::string(data,n),-88)==expected,"DHZ modifier follows official names");
        }
        const auto begin = std::chrono::steady_clock::now();
        for (int i = 0; i < 500; ++i) {
            check(driver.move(1500, -900), "large DHZ move sends successfully");
            const int n = recv(server, data, 95, 0);
            check(n > 0 && mouse_driver::DhzboxMiniDriver::encode(std::string(data, n), -88) == "move(1500,-900)",
                  "one full displacement per UDP packet");
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        std::cout << "PASS DHZ loopback: 500 large moves, ms_per_send_and_receive=" << ms / 500 << '\n';
    }
    closesocket(server); WSACleanup();
    mouse_driver::DhzboxMiniDriver invalid("invalid-ip", 8888, 88);
    check(!invalid.isOpen() && !invalid.lastError().empty(), "invalid DHZ endpoint reports failure");
}

void crosshairTests() {
    using Source = runtime::CrosshairFrameHold::Source;
    const auto frame = [](uint64_t seq) { return runtime::FrameContext{seq, int64_t(seq)*1000000, 320, 320}; };
    const runtime::FrameCrosshair hit{frame(10),100,110,0,true};
    runtime::CrosshairFrameHold hold;
    check(hold.resolve(frame(10),hit,0,320,0,1).source==Source::CurrentFrame,"original exact-image hit");
    for(uint64_t seq=11;seq<=13;++seq)
        check(hold.resolve(frame(seq),{},0,320,0,int(seq)).source==Source::PreviousFrame,"original three-capture-frame hold");
    check(hold.resolve(frame(13),{},0,320,0,99).source==Source::PreviousFrame,"same image does not age hold");
    check(hold.resolve(frame(14),{},0,320,0,100).source==Source::Center,"fourth MISS returns to center");
    check(!hit.forDetection(frame(12),0,320),"preceding image rejected as a new observation");
    check(!hit.forDetection(frame(9),0,320),"future image rejected");
    check(!hit.forDetection(frame(10),1,320),"another hotkey rejected");
    auto resized=frame(10);resized.width=640;
    check(!hit.forDetection(resized,0,320),"different dimensions rejected");
    auto invalid=hit;invalid.x=std::numeric_limits<double>::quiet_NaN();
    check(!invalid.forDetection(frame(10),0,320),"nonfinite pivot rejected");
    std::cout<<"PASS original crosshair image pairing and fixed three-frame hold.\n";
}

void concurrentMacros(){
    std::set<int> held;std::vector<int> pressed,released;macros::RuleHost host;
    host.button=[&](bool keyboard,int code,bool down){check(keyboard,"concurrency fixture sends keyboard only");if(down){held.insert(code);pressed.push_back(code);}else {held.erase(code);released.push_back(code);}return true;};
    host.action=[](const auto&,const auto&,std::string&){return true;};host.release=[](bool){};
    macros::RuleExecutor executor(host);macros::Program trigger,aim;trigger.id="trigger";trigger.name="Y";trigger.enabled=true;trigger.options["event"]="trigger_start";
    macros::Action a;a.type=macros::ActionType::KeyPress;a.key="Y";a.b=30;trigger.actions={a};
    aim=trigger;aim.id="aim";aim.name="five keys";aim.options["event"]="aim_start";aim.actions[0].key="Q+A+D+E+C";aim.actions[0].b=60;
    executor.configure({trigger,aim});macros::RuleSnapshot s;s.now=100;s.values["trigger.active"]=macros::Value::numeric(0);s.values["aim.active"]=macros::Value::numeric(0);executor.tick(s);
    s.now=101;s.values["trigger.active"]=macros::Value::numeric(1);s.values["aim.active"]=macros::Value::numeric(1);executor.tick(s);
    check(executor.records().size()==2&&held.size()==6&&pressed.size()==6,"trigger Y and five-key aim chord run concurrently");
    s.now=132;executor.tick(s);check(held.size()==5&&released.size()==1,"finishing one macro does not release the other macro keys");
    executor.stop();check(held.empty()&&released.size()==6,"stop releases all concurrent keys");
    trigger.options["mutex"]="same";aim.options["mutex"]="same";executor.configure({trigger,aim});s.now=200;s.values["trigger.active"]=macros::Value::numeric(0);s.values["aim.active"]=macros::Value::numeric(0);executor.tick(s);s.now=201;s.values["trigger.active"]=macros::Value::numeric(1);s.values["aim.active"]=macros::Value::numeric(1);executor.tick(s);check(executor.records().size()==1,"explicit mutex still excludes concurrent rules");executor.stop();
    macros::Program migrated; migrated.options["parallel"]="0";macros::normalize(migrated);check(macros::number(migrated,"parallel")==1,"old default execution lock migrates");migrated.options["parallel"]="0";macros::normalize(migrated);check(macros::number(migrated,"parallel")==0,"subsequent explicit exclusive scheduling persists");
    std::cout<<"PASS simultaneous trigger Y / aim five-key macros, independent release, explicit mutex and old default migration.\n";
}
void triggerWorkflowTests() {
    using Guard = boss::PostShotTargetGuard;
    Guard guard;
    guard.arm(1,{100,100,20,40},100000000);
    std::vector<control::Candidate> scene{{{90,100,20,40},1,.9}};
    check(guard.observe(scene,true,110000000,20,{10,0},.5)==Guard::State::Present,
          "fired target survives camera motion using frame-aligned movement");
    scene={{{220,100,20,40},1,.9},{{90,100,20,40},2,.9}};
    check(guard.observe(scene,true,120000000,20,{},.5)==Guard::State::Waiting,
          "unrelated target and alternate class do not conceal shot target loss");
    check(guard.observe(scene,true,120000000,20,{},.5)==Guard::State::Waiting,
          "duplicate image cannot confirm loss");
    check(guard.observe(scene,false,160000000,20,{},.5)==Guard::State::Waiting,
          "stale image cannot confirm loss");
    check(guard.observe(scene,true,140000000,20,{},.5)==Guard::State::Lost,
          "new images confirm loss at requested deadline");
    guard.reset();guard.arm(1,{90,100,20,40},200000000);
    check(guard.observe({},true,201000000,0,{},.5)==Guard::State::Lost,"zero loss delay releases immediately");
    guard.reset();check(!guard.active(),"target reset permits a new full workflow");

    for (int mode : {1,2}) {
        boss::ScopeController scope(true);
        boss::AmTriggerFsm fire;fire.configure(boss::AmFireMode::SmartClick,20);
        mouse_async::Switch31ShotGate gate;
        for (int cycle=0;cycle<2;++cycle) {
            const int64_t base=1000+cycle*1000;
            check(scope.tick(true,true,mode,30,base).press_right,"every 31 cycle opens scope once");
            check(!scope.tick(false,true,mode,30,base+20).press_right,"leaving hit zone never opens scope twice");
            check(!scope.ready(true,mode,30,base+49,50),"scope settle delay is honored");
            scope.tick(false,true,mode,30,base+50);
            check(scope.ready(true,mode,30,base+50,50),"scope stays latched after leaving zone");
            boss::AmTriggerFsm::Input in{true,true,7,base+50,true,true};
            check(!fire.tick(in,false,40,20,100,0,0,0,0).press_left,"auto-scope SmartClick honors firing wait");
            in.now_ms=base+89;check(!fire.tick(in,false,40,20,100,0,0,0,0).press_left,"no premature scope shot");
            in.now_ms=base+90;check(fire.tick(in,false,40,20,100,0,0,0,0).press_left,"latched shot fires when delay expires");
            gate.onPress(true,true,50,20,base+90);
            check(gate.onRelease(base+91)==50,"early target disappearance still completes accepted 31");
            check(gate.onRelease(base+92)==-1,"one successful shot schedules 31 only once");
            fire.reset();scope.forceRelease();
            check(!fire.started()&&!scope.engaged(),"31 completion resets all prerequisites");
        }
        gate.onPress(false,true,50,20,4000);check(gate.onRelease(5000)==-1,"failed shot never switches");
    }
    struct Keyboard {
        std::array<int,256> physical{};
        std::vector<std::pair<int,int>> events;
        bool failUnmask=false, failDown=false;
        int physicalKeyPressed(int key){return physical[key];}
        bool maskRealKeyboard(int ms){events.emplace_back(-1,ms);return !(ms==0&&failUnmask);}
        bool keyUp(int key){events.emplace_back(key,0);return true;}
        bool keyDown(int key){events.emplace_back(key,1);return !failDown;}
    } keyboard;
    boss::SeamlessStopController stop;
    keyboard.physical[26]=keyboard.physical[4]=1;
    check(stop.start(keyboard,100,60)&&stop.masked(),"seamless stop captures then masks physical hardware WASD");
    check(keyboard.events.size()==3&&keyboard.events[0].second==2000&&keyboard.events[1]==std::pair(26,0),"mask is followed by key-up for snapshot");
    keyboard.physical[4]=0;
    stop.tick(keyboard,159);check(stop.masked(),"mask survives before deadline");
    keyboard.failUnmask=true;stop.tick(keyboard,160);check(stop.masked(),"failed unmask retains retry state");
    keyboard.failUnmask=false;stop.tick(keyboard,162);
    check(!stop.masked()&&stop.needsService(),"timer restores held key even without a detection frame");
    check(keyboard.events.back()==std::pair(26,1),"only the still physically held key is restored");
    keyboard.physical[26]=0;stop.tick(keyboard,164);
    check(!stop.needsService()&&keyboard.events.back()==std::pair(26,0),"physical release clears injected restore without stuck WASD");
    keyboard.physical[22]=1;check(stop.start(keyboard,200,100),"next cycle starts independently");
    stop.cancel(keyboard,201);check(!stop.masked(),"target loss immediately restores the keyboard");
    stop.shutdown(keyboard);check(!stop.needsService()&&keyboard.events.back()==std::pair(22,0),"device shutdown releases owned injected keys");
    keyboard.failDown=true;check(stop.start(keyboard,250,10),"new seamless cycle snapshots held key");
    stop.tick(keyboard,260);check(stop.needsService(),"failed restore remains queued for retry");
    keyboard.failDown=false;stop.tick(keyboard,262);check(keyboard.events.back()==std::pair(22,1),"retry restores original held key");
    keyboard.physical[22]=0;stop.tick(keyboard,264);check(!stop.needsService(),"retried restore releases cleanly");
    keyboard.physical[26]=-1;check(!stop.start(keyboard,300,60),"unknown hardware input never falls back to inference-PC keyboard");
    std::cout << "PASS scope-latched firing, fresh-image target loss, one 31 per full cycle and seamless WASD restore.\n";
}
int main() { triggerWorkflowTests();concurrentMacros();crosshairTests(); fovTests(); curveTests(); neuralTrainingTests(); triggerTests(); chordTests(); dhzTests(); std::cout << "All control regressions passed.\n"; }
