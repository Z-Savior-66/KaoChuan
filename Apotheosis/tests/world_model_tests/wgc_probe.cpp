#include "capture/wgc_capture.h"
#include <QApplication>
#include <QPainter>
#include <QThread>
#include <QTimer>
#include <QWidget>
#include <chrono>
#include <iostream>

class Pattern : public QWidget {
public:int tick=0;
protected:void paintEvent(QPaintEvent*)override{QPainter p(this);p.fillRect(rect(),QColor(20,100,200));
    p.fillRect(width()/2-50+(tick%15),height()/2-65,70,130,QColor(230,160,30));p.setPen(Qt::white);p.drawText(20,30,"WGC capture test "+QString::number(tick));}
};
int main(int argc,char** argv){
    QApplication app(argc,argv);Pattern window;window.setWindowTitle("Apotheosis WGC regression target");window.resize(640,480);window.show();
    QTimer timer;QObject::connect(&timer,&QTimer::timeout,[&]{++window.tick;window.update();});timer.start(16);
    std::unique_ptr<IScreenCapture> capture;int frames=0;cv::Mat latest;
    auto collect=[&](int milliseconds){const auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(milliseconds);
        while(std::chrono::steady_clock::now()<end){app.processEvents();if(capture){auto f=capture->GetNextFrameCpu();if(!f.empty()){++frames;latest=f;}}QThread::msleep(5);}};
    collect(200);std::string target;
    for(const auto& t:wgc_capture::EnumerateTargets())if(t.label.find("Apotheosis WGC regression target")!=std::string::npos)target=t.id;
    if(target.empty()){std::cerr<<"FAIL WGC target enumeration\n";return 1;}
    capture=wgc_capture::Create(target,224);capture->SetTargetFps(30);collect(2500);
    if(frames<3||latest.size()!=cv::Size(224,224)||latest.channels()!=3){std::cerr<<"FAIL WGC frames: "<<wgc_capture::ReadStatus().message<<" count="<<frames<<'\n';return 1;}
    cv::Scalar mean,deviation;cv::meanStdDev(latest,mean,deviation);if(deviation[0]+deviation[1]+deviation[2]<10){std::cerr<<"FAIL WGC blank frame\n";return 1;}
    const int previous=frames;window.resize(800,600);collect(1500);if(frames<=previous+2){std::cerr<<"FAIL WGC resize continuity\n";return 1;}
    if(capture->GetLastFrameCaptureNs()<=0||capture->GetDeviceFrameAgeUs()<0){std::cerr<<"FAIL WGC timestamp\n";return 1;}
    capture.reset();window.close();std::cout<<"PASS WGC actual window capture, resize, centre crop, timestamps and shutdown; frames="<<frames<<'\n';
}
