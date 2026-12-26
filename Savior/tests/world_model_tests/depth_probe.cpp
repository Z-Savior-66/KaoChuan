#include "depth/depth_engine.h"
#include "depth/depth_worker.h"
#include <opencv2/imgproc.hpp>
#include <chrono>
#include <thread>
#include <iostream>
#include <cstdlib>
using Clock=std::chrono::steady_clock;
void require(bool b,const char* s){if(!b){std::cerr<<"FAIL: "<<s<<'\n';std::exit(1);}}
int64_t nowUs(){return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();}
int main(int argc,char** argv){
    if(argc<2)return 2;
    try{
        cv::Mat image(320,320,CV_8UC3);cv::randu(image,0,255);cv::rectangle(image,{90,60,60,180},{220,90,30},-1);
        {depth::Engine engine;engine.load(argv[1]);
            GpuImage gpu;require(gpu.upload(image.data,image.rows,image.cols,3,image.step),"upload exact GPU depth image");
            int cw=0,ch=0,gw=0,gh=0;const auto cpu=engine.infer(image,224,224,cw,ch);const auto device=engine.infer(gpu,224,224,gw,gh);
            require(cw==gw&&ch==gh&&cpu.size()==device.size(),"CPU/GPU depth source dimensions match");
            double difference=0;for(size_t i=0;i<cpu.size();++i)difference=std::max(difference,double(std::abs(cpu[i]-device[i])));
            require(difference<1e-4,"nonblocking-stream GPU readback preserves exact image and depth");
            std::cout<<"PASS CPU/GPU depth source equivalence max_difference="<<difference<<std::endl;
            for(auto shape:{cv::Size(224,224),cv::Size(392,280),cv::Size(518,518),cv::Size(1036,224),cv::Size(224,1036)}){
                int w=0,h=0;const auto start=Clock::now();auto output=engine.infer(image,shape.width,shape.height,w,h);
                require(w==shape.width&&h==shape.height&&output.size()==size_t(w)*h,"dynamic output follows BOTH dimensions");
                size_t valid=0;for(float v:output)valid+=std::isfinite(v)&&v>0;
                require(valid>output.size()*.99,"finite positive relative depth");
                std::cout<<"PASS TensorRT dynamic "<<w<<'x'<<h<<" elapsed_ms="<<std::chrono::duration<double,std::milli>(Clock::now()-start).count()<<std::endl;
            }
        }
        control::WorldSettings cfg;cfg.enabled=true;cfg.mode=1;cfg.depthFps=5;cfg.depthModel=argv[1];cfg.depthWidth=cfg.depthHeight=224;
        cfg.enabled=false;cfg.mode=0;depth::configure(cfg,"test");require(depth::status().message.find("已关闭")!=std::string::npos,"disabled world has explicit status");
        cfg.enabled=true;depth::configure(cfg,"test");require(depth::status().message.find("2D")!=std::string::npos,"2D enabled status differs from disabled world");
        cfg.mode=1;depth::configure(cfg,"test");require(depth::status().phase==depth::Phase::Stopped,"3D selected before session is visibly stopped");
        depth::start();depth::configure(cfg,"test");require(depth::status().phase==depth::Phase::WaitingFrame,"3D without calibration waits only for frames");
        uint64_t seq=0;
        auto feed=[&](int ms){const auto until=Clock::now()+std::chrono::milliseconds(ms);while(Clock::now()<until){
            depth::submit(image,{}, {++seq,nowUs()*1000,320,320},cfg,"test");std::this_thread::sleep_for(std::chrono::milliseconds(10));}};
        feed(2500);auto stats=depth::status();std::cout<<"worker "<<stats.message<<" completed="<<stats.completed<<" actual_fps="<<stats.actualFps<<std::endl;
        require(stats.ready&&stats.completed>=4&&stats.completed<=13&&stats.actualFps>=4.5&&stats.actualFps<=5.5,"FPS limiter independent of 100 Hz submissions");
        cfg.depthWidth=280;cfg.depthHeight=392;depth::configure(cfg,"test");require(!depth::latest(),"size change invalidates published depth immediately");
        feed(1000);auto frame=depth::latest();require(frame&&frame->width==280&&frame->height==392,"worker changes dynamic size without rebuilding model");
        cfg.mode=0;depth::configure(cfg,"test");feed(300);require(!depth::latest(),"2D does not publish depth");
        depth::stop();require(!depth::latest(),"stop clears depth");std::cout<<"PASS independent FPS, live size, 2D release and stop\n";
    }catch(const std::exception& e){depth::stop();std::cerr<<e.what()<<'\n';return 1;}
}
