#include "capture/auto_capture.h"
#include "capture/auto_capture_policy.h"
#include "capture/capture_destination.h"
#include "capture/image_encoding.h"
#include "capture/image_format.h"
#include "config/config.h"
#include "detector/detection_buffer.h"
#include <opencv2/opencv.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

Config config;std::recursive_mutex configMutex;DetectionBuffer detectionBuffer;std::atomic<bool> shouldExit{false};
std::atomic<bool> forceDown{false};
bool isAnyKeyPressed(const std::vector<std::string>& keys){return !keys.empty() && forceDown.load();}
bool isAllKeysPressed(const std::vector<std::string>& keys){return keys.size()==2 && forceDown.load();}
void require(bool b,const char* s){if(!b){std::cerr<<"FAIL: "<<s<<'\n';std::exit(1);}}
void waitCount(int count){
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);
    while(AutoCapture::g_saved_session.load()<count&&std::chrono::steady_clock::now()<end)std::this_thread::sleep_for(std::chrono::milliseconds(10));
    require(AutoCapture::g_saved_session.load()==count,"expected asynchronous saved count");
}
int main(){
    cv::Mat image(240,320,CV_8UC3);cv::randu(image,0,255);
    for(const std::string f:{"jpg","png","webp","bmp"}){
        const auto bytes=AutoCapture::encodeImage(image,f,92);const auto decoded=cv::imdecode(bytes,cv::IMREAD_COLOR);
        require(!decoded.empty()&&decoded.size()==image.size(),"each format decodes at original dimensions");
        if(f=="png"||f=="bmp")require(cv::norm(image,decoded,cv::NORM_INF)==0,"lossless format preserves source pixels");
        std::cout<<"PASS codec "<<f<<" bytes="<<bytes.size()<<'\n';
    }
    require(AutoCapture::encodeImage(image,"jpg",95).size()>AutoCapture::encodeImage(image,"jpg",20).size(),"JPEG quality changes encoded output");
    AutoCapture::Policy policy;policy.enabled=true;policy.aimOnly=true;policy.anyDetection=true;
    for (unsigned switches=0; switches<8; ++switches) {
        policy.onDetection=switches&1;
        policy.triggerOnly=switches&2;
        policy.aimOnly=switches&4;
        for (unsigned inputs=0; inputs<16; ++inputs) {
            const bool expected=(inputs&8) || (inputs & switches);
            require(policy.accepts(true, inputs&8, inputs&2, inputs&1, {.9f}, inputs&4)==expected,
                    "independent acquisition switches and force key");
        }
    }
    require(policy.accepts(true,false,false,1,{.9f},true),"aim-active images can pass ordinary conditions");
    const auto dir=std::filesystem::temp_directory_path()/("apotheosis-capture-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    config.auto_capture_profile_subdir=false;
    config.auto_capture_date_subdir=false;
    config.auto_capture_enabled=true;config.auto_capture_on_detection=false;config.auto_capture_aim_only=true;config.auto_capture_any_detection=true;
    config.auto_capture_cooldown_ms=0;config.auto_capture_output_dir=dir.string();config.auto_capture_format="png";config.auto_capture_quality=20;
    std::thread writer(AutoCapture::auto_capture_thread);
    while(!AutoCapture::g_running.load())std::this_thread::sleep_for(std::chrono::milliseconds(1));
    auto publish=[&](uint64_t sequence,bool aiming,std::vector<int> ids=std::vector<int>{0},std::vector<float> scores=std::vector<float>{}){
        const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const runtime::FrameContext frame{sequence,ns,320,240,aiming};AutoCapture::submit_frame(image,frame);
        {std::lock_guard lock(detectionBuffer.mutex);detectionBuffer.boxes.assign(ids.size(),{80,60,40,80});detectionBuffer.classes=ids;
            detectionBuffer.confidences=scores.empty()?std::vector<float>(ids.size(),.9f):scores;detectionBuffer.bumpVersionLocked(frame);}
        detectionBuffer.cv.notify_all();return frame;
    };
    publish(1,false);std::this_thread::sleep_for(std::chrono::milliseconds(150));require(AutoCapture::g_saved_session.load()==0,"idle-captured image rejected");
    publish(2,true,{});waitCount(1);
    {std::lock_guard lock(configMutex);config.auto_capture_format="jpg";config.auto_capture_quality=10;}
    publish(3,true);waitCount(2);
    publish(4,false);std::this_thread::sleep_for(std::chrono::milliseconds(150));require(AutoCapture::g_saved_session.load()==2,"release stops gated collection");
    {std::lock_guard lock(configMutex);config.auto_capture_trigger_only=true;}
    const auto firing=publish(5,true);AutoCapture::notify_trigger(firing,{{{80,60,40,80},0,.9}});waitCount(3);
    {std::lock_guard lock(configMutex);config.auto_capture_trigger_only=false;config.auto_capture_aim_only=false;config.auto_capture_on_detection=true;}
    publish(6,false);waitCount(4);
    {std::lock_guard lock(configMutex);config.auto_capture_excluded_classes={0};config.auto_capture_profile_subdir=true;config.auto_capture_date_subdir=true;config.setConfigPath("profiles/game-A.ini");}
    publish(7,false);std::this_thread::sleep_for(std::chrono::milliseconds(150));require(AutoCapture::g_saved_session.load()==4,"excluded-only frame cannot trigger collection");
    {std::lock_guard lock(configMutex);config.auto_capture_any_detection=false;}
    publish(8,false,{0,1},{.99f,.2f});std::this_thread::sleep_for(std::chrono::milliseconds(150));require(AutoCapture::g_saved_session.load()==4,"excluded high-confidence class cannot trigger a low-confidence allowed class");
    publish(9,false,{0,1});waitCount(5);
    {std::lock_guard lock(configMutex);config.setConfigPath(u8"profiles/游戏B.ini");}
    publish(10,false,{1});waitCount(6);
    {std::lock_guard lock(configMutex);config.auto_capture_trigger_only=true;config.auto_capture_on_detection=false;}
    const auto excludedShot=publish(11,false,{0,1});AutoCapture::notify_trigger(excludedShot,{{{80,60,40,80},0,.99},{{80,60,40,80},1,.99}},0);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));require(AutoCapture::g_saved_session.load()==6,"shot at excluded class is rejected even with another allowed class in the image");
    const auto allowedShot=publish(12,false,{1});AutoCapture::notify_trigger(allowedShot,{{{80,60,40,80},1,.99}},1);waitCount(7);
    const runtime::FrameContext queued{13,99999999,320,240,false};
    {std::lock_guard lock(configMutex);config.setConfigPath("profiles/game-A.ini");}AutoCapture::submit_frame(image,queued);
    {std::lock_guard lock(configMutex);config.setConfigPath(u8"profiles/游戏B.ini");}AutoCapture::notify_trigger(queued,{{{80,60,40,80},1,.99}});
    std::this_thread::sleep_for(std::chrono::milliseconds(150));require(AutoCapture::g_saved_session.load()==7,"queued previous-profile frame cannot be stored under the next scheme");
    {std::lock_guard lock(configMutex);config.auto_capture_force_all=true;config.auto_capture_force_keys={"Q","E"};}
    forceDown=true;
    publish(14,false,{});waitCount(8);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));waitCount(8);
    forceDown=false;
    shouldExit=true;detectionBuffer.cv.notify_all();writer.join();AutoCapture::clear_frames();
    require(std::filesystem::is_directory(dir/"game-A")&&std::filesystem::is_directory(dir/std::filesystem::u8path(u8"游戏B")),"writer creates current profile folders including Unicode");
    const auto today=AutoCapture::captureDateFolder(std::time(nullptr));
    require(std::filesystem::is_directory(dir/"game-A"/today)&&std::filesystem::is_directory(dir/std::filesystem::u8path(u8"游戏B")/today),"writer creates daily folders under each profile");
    int png=0,jpg=0,labels=0,emptyLabels=0;
    for(const auto& entry:std::filesystem::recursive_directory_iterator(dir)){
        const auto ext=entry.path().extension().string();png+=ext==".png";jpg+=ext==".jpg";labels+=ext==".txt";
        if(ext==".png"){
            std::ifstream f(entry.path(),std::ios::binary);std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(f)),{});
            require(cv::norm(cv::imdecode(bytes,cv::IMREAD_COLOR),image,cv::NORM_INF)==0,"writer produces actual lossless PNG");
        }
        if(ext==".txt"){
            if (entry.file_size()==0) {++emptyLabels;continue;}
            std::ifstream f(entry.path());int cls;double x,y,w,h;f>>cls>>x>>y>>w>>h;
            require(cls==(entry.path().parent_path()==dir?0:1)&&std::abs(w-.125)<1e-6,"labels remain aligned to source resolution");
        }
    }
    require(png==1&&jpg==7&&labels==8&&emptyLabels==2,"writer uses chosen extension and preserves paired labels");
    HotkeyProfile hotkey;
    hotkey.keys_chord=true;hotkey.keys={"RightMouseButton","X1MouseButton"};
    hotkey.block_hotkey=true;hotkey.block_second_key_only=true;hotkey.recoil_profile=1;
    config.hotkeys={hotkey,hotkey};config.hotkeys[1].recoil_profile=0;
    AimpointRecoilProfile weapon;weapon.name="test";config.aimpoint_recoil_profiles={weapon};
    const auto ini=dir/"config.ini";require(config.saveConfig(ini.string()),"capture config saves");Config restored;require(restored.loadConfig(ini.string()),"capture config reloads");
    require(restored.auto_capture_format=="jpg"&&restored.auto_capture_quality==10&&!restored.auto_capture_aim_only,"capture settings round-trip");
    require(restored.auto_capture_profile_subdir&&restored.auto_capture_excluded_classes==std::vector<int>{0},"capture folder and exclusion settings round-trip");
    require(restored.hotkeys.size()==2 && restored.hotkeys[0].block_second_key_only &&
        restored.hotkeys[0].recoil_profile==1 && restored.hotkeys[1].recoil_profile==0,
        "per-hotkey mask and recoil persist independently");
    require(!restored.auto_capture_on_detection && restored.auto_capture_trigger_only, "independent capture flags persist");
    require(restored.auto_capture_date_subdir,"daily capture folder setting round-trips");
    std::cout<<"PASS frame-time aim gate, trigger coexistence, live format/quality and paired labels\n";
}
