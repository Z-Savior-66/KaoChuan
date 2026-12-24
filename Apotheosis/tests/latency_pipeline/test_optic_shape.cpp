#include "runtime/optic_shape_model.h"
#include "runtime/optic_recognition.h"
#include "runtime/prediction_scope.h"
#include "control/optic_matcher.h"
#include "control/optic_holo_zoom_reader.h"
#include "control/optic_zoom_reader.h"
#include "capture/optic_luma.h"
#include "capture/raw_nv12_frame.h"
#include "mem/gpu_image.h"
#include <opencv2/imgcodecs.hpp>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <chrono>
#include <iostream>
#include <thread>
#include <cstring>
using Model=runtime::optics::detail::ShapeOpticModel;
int assertions=0;
void check(bool ok,const char* message){++assertions;if(!ok){std::cerr<<"FAIL "<<message<<'\n';std::exit(1);}}
QByteArray bytes(const QString& path){QFile f(path);check(f.open(QIODevice::ReadOnly),"fixture open");return f.readAll();}
cv::Mat readImage(const QString& path){const auto b=bytes(path);return cv::imdecode(std::vector<unsigned char>(b.begin(),b.end()),cv::IMREAD_COLOR);}
int64_t ns(){return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
void pause(int ms){std::this_thread::sleep_for(std::chrono::milliseconds(ms));}
cv::Mat zoomReference(int magnification){
    const auto path=QStringLiteral("D:/Kaochuan/Apotheosis/build/local-release/pipeline-checks/nov15-features/optic-references/");
    auto source=readImage(path+(magnification==2?QStringLiteral("2x-4x_AOG_View.jpg"):QStringLiteral("2x-4x_AOG_View2.jpg")));
    check(!source.empty(),"full AOG reference frame can be opened");
    cv::Mat scaled;
    cv::resize(source,scaled,{},1.53,1.53,cv::INTER_LINEAR);
    return scaled(cv::Rect(scaled.cols/2-320,scaled.rows/2-160,640,320)).clone();
}
cv::Mat holoReference(int magnification){
    const auto path=QStringLiteral("D:/Kaochuan/Apotheosis/build/local-release/pipeline-checks/nov15-features/optic-references/");
    return readImage(path+(magnification==1?QStringLiteral("1x-2x_Holo_View.jpg"):QStringLiteral("1x-2x_Holo_View2.jpg")));
}
void wideReadout(){
    control::OpticZoomReader reader;
    capture::OpticLumaTap tap;
    tap.setArea(capture::OpticLumaArea::RightIndicator);
    int64_t stamp=1000000000;
    for(const int zoom:{2,4}){
        const auto wide=zoomReference(zoom);
        cv::Mat gray;
        cv::cvtColor(wide,gray,cv::COLOR_BGR2GRAY);
        tap.offer(gray.ptr<unsigned char>(),gray.cols,gray.rows,int(gray.step),1,stamp);
        const auto retained=tap.take();
        check(retained.gray.size()==cv::Size(640,160)&&retained.capturedNs==stamp,"capture tap retains source width and timestamp");
        check(reader.read(retained.gray).magnification==zoom,"full readout confirms on the wide source band");
        check(reader.read(retained.gray(cv::Rect(112,0,416,160))).magnification==0,"center inference crop cannot invent missing glyphs");
        stamp+=100000000;
    }
}
void lowerReadout(){
    control::OpticHoloZoomReader reader;
    capture::OpticLumaTap tap;
    tap.setArea(capture::OpticLumaArea::LowerIndicator);
    int64_t stamp=1000000000;
    for(const int zoom:{1,2}){
        const auto source=holoReference(zoom);
        cv::Mat gray;
        cv::cvtColor(source,gray,cv::COLOR_BGR2GRAY);
        const cv::Point center{gray.cols/2,gray.rows/2};
        const cv::Rect delivered{center.x-320,center.y-240,640,480};
        check(reader.read(gray(delivered),{320,240}).magnification==zoom,"visible lower label reads from a 640x480 crop");
        check(reader.read(gray(cv::Rect(center.x-208,center.y-160,416,320)),{208,160}).magnification==0,
              "center crop excluding lower text cannot switch holo magnification");
        for(const cv::Rect missing: {cv::Rect(764,585,16,23),cv::Rect(780,586,15,24)}){
            cv::Mat occluded=gray.clone();
            occluded(missing).setTo(cv::Scalar(35));
            check(reader.read(occluded(delivered),{320,240}).magnification==0,"an occluded digit or x is not a full readout");
        }
        tap.offer(source,stamp);
        const auto sample=tap.take();
        check(sample.area==capture::OpticLumaArea::LowerIndicator&&sample.capturedNs==stamp&&sample.center.y<0,
              "lower capture region preserves source center and timestamp");
        check(reader.read(sample.gray,sample.center).magnification==zoom,"native lower capture band reads both holo magnifications");
        stamp+=100000000;
    }
    tap.offer(holoReference(1),stamp);
    tap.setArea(capture::OpticLumaArea::RightIndicator);
    check(tap.take().gray.empty(),"area switch discards in-flight lower samples");
}

void lowerWorker(capture::RawNv12Frame& raw){
    using capture::OpticLumaArea;
    runtime::optics::zoomKeys(false,false,false,true);
    check(runtime::optics::zoomLumaArea()==OpticLumaArea::LowerIndicator,"confirmed variable holo requests the lower band");
    capture::OpticLumaTap tap;
    tap.setArea(OpticLumaArea::LowerIndicator);
    for(int zoom:{2,1}){
        const auto image=holoReference(zoom);
        if(zoom==1){
            runtime::optics::zoomKeys(false,false,false,false);
            check(runtime::optics::snapshot().selection.scope==1&&runtime::optics::zoomLumaArea()==OpticLumaArea::None,
                  "closing variable holo holds 2x and stops reading");
            runtime::optics::zoomKeys(false,false,false,true);
            for(int frame=0;frame<4;++frame){raw.captureNs=ns();runtime::optics::submit(raw,{},{},raw.captureNs);pause(70);}
            check(runtime::optics::snapshot().selection.scope==1,"reopening with missing text holds the confirmed 2x");
        }
        for(int frame=0;frame<9;++frame){
            raw.captureNs=ns();
            tap.offer(image,raw.captureNs);
            runtime::optics::publishZoomLuma(tap.take());
            runtime::optics::submit(raw,{},{},raw.captureNs);
            pause(70);
        }
        const auto state=runtime::optics::snapshot();
        check(state.selection.kind==control::OpticKind::Variable12&&state.selection.scope==zoom-1&&
              state.selection.readoutSynced&&state.zoomSourceDepth>160,
              "native lower label sets correct variable holo magnification with manual listener off");
    }
}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
    if(argc==4&&std::string(argv[1])=="--baseline-only"){
        const auto input=QJsonDocument::fromJson(bytes(QString::fromLocal8Bit(argv[2]))).object();control::OpticMatcher matcher;int accepted=0,correct=0,rawCorrect=0;QJsonArray records;
        for(const auto& item:input["examples"].toArray()){
            const auto row=item.toObject();const auto result=matcher.match(readImage(row["path"].toString()));int label=5;
            switch(result.kind){case control::OpticKind::Classic1:label=0;break;case control::OpticKind::Holo1:case control::OpticKind::Variable12:label=1;break;case control::OpticKind::Bruiser2:label=2;break;case control::OpticKind::Variable24:label=3;break;case control::OpticKind::Ranger3:label=4;break;default:break;}
            const int truth=row["label"].toInt();rawCorrect+=label==truth;if(label<5){++accepted;correct+=label==truth;}
            records.append(QJsonObject{{"id",row["id"]},{"truth",truth},{"prediction",label},{"kind",int(result.kind)},{"score",result.score}});
        }
        QFile out(QString::fromLocal8Bit(argv[3]));check(out.open(QIODevice::WriteOnly),"baseline output");out.write(QJsonDocument(QJsonObject{{"accepted",accepted},{"accepted_correct",correct},{"raw_correct",rawCorrect},{"frames",records.size()},{"records",records}}).toJson());std::cout<<"PASS legacy same-image comparison\n";return 0;
    }
    check(argc==3,"manifest and report arguments");const auto manifest=QJsonDocument::fromJson(bytes(QString::fromLocal8Bit(argv[1]))).object();
    // Cache-based helpers must use the same runtime as the deployed EXE. A tiny
    // Windows System32 onnxruntime.dll shim otherwise precedes PATH resolution.
    QLibrary library(QStringLiteral("D:/Kaochuan/Apotheosis/Release/onnxruntime.dll"));library.setLoadHints(QLibrary::PreventUnloadHint);check(library.load(),"load actual release ORT runtime");
    const auto api=reinterpret_cast<const OrtApiBase*(ORT_API_CALL*)()>(library.resolve("OrtGetApiBase"));check(api!=nullptr,"release runtime exports ORT API");const auto* table=api()->GetApi(ORT_API_VERSION);check(table!=nullptr,"release runtime API version");Ort::InitApi(table);
    const auto modelBytes=bytes(QStringLiteral(":/models/optic_shape.onnx"));check(QCryptographicHash::hash(modelBytes,QCryptographicHash::Sha256).toHex()==manifest["model_sha256"].toString().toLower().toUtf8(),"embedded selected model hash");
    Model model;check(model.load({reinterpret_cast<const unsigned char*>(modelBytes.data()),size_t(modelBytes.size())}),"real ORT1.22 embedded model loads");check(model.ready(),"model ready");
    wideReadout();
    lowerReadout();
    double largestInputError=0,largestOutputError=0;int correct=0,accepted=0,acceptedCorrect=0,workerAccepted=0,workerCorrect=0;control::OpticMatcher legacy;
    const auto examples=manifest["examples"].toArray();runtime::optics::configure(true);bool checkedReopen=false,checkedHolo=false,checkedRealHolo=false;
    for(const auto& value:examples){runtime::optics::resetSource();runtime::optics::zoomKeys(false,false,false,true);const auto r=value.toObject();const auto image=readImage(r["path"].toString());check(!image.empty(),"real capture decode");
        const auto input=Model::input(image);const auto expected=bytes(r["input"].toString());check(expected.size()==qsizetype(input.size()*sizeof(float)),"input shape parity");
        for(size_t i=0;i<input.size();++i){float f;std::memcpy(&f,expected.constData()+i*sizeof(float),sizeof(float));largestInputError=std::max(largestInputError,std::abs(double(f)-input[i]));}
        auto p=model.predict(image);const auto ref=r["probabilities"].toArray();for(int i=0;i<6;++i)largestOutputError=std::max(largestOutputError,std::abs(double(p.probabilities[i])-ref[i].toDouble()));
        const int truth=r["label"].toInt();correct+=p.label==truth;const bool ok=p.label<5&&p.score>=Model::entryThreshold&&p.margin>=Model::entryMargin;accepted+=ok;acceptedCorrect+=ok&&p.label==truth;
        control::OpticHoloZoomReader holoReader;
        cv::Mat luma;
        int holoText=0;
        if(r["id"].toInt()==10671||(!checkedHolo&&p.kind==control::OpticKind::Variable12&&r["nv12"].toBool())){
            cv::cvtColor(image,luma,cv::COLOR_BGR2GRAY);
            holoText=holoReader.read(luma,{luma.cols/2,luma.rows/2}).magnification;
            if(r["id"].toInt()==10671){
                check(holoText==1,"real user capture reads 1x directly from its lower label");
                checkedRealHolo=true;
            }
        }
        std::vector<cv::Mat> channels;cv::split(image,channels);std::rotate(channels.begin(),channels.begin()+1,channels.end());cv::Mat recolored;cv::merge(channels,recolored);check(Model::input(recolored)==input,"hue channel permutation exact invariance");
        auto expectedKind=ok?p.kind:control::OpticKind::Unknown;const auto structural=legacy.match(image);
        if(structural.kind==control::OpticKind::Sniper6||structural.kind==control::OpticKind::Variable48||(structural.bestKind==control::OpticKind::AmbiguousSniper&&structural.score>=.85))expectedKind=control::OpticKind::Unknown;
        for(int frame=0;frame<4;++frame){runtime::optics::submit({},image,{},ns());pause(60);}
        const auto state=runtime::optics::snapshot();check(state.shapeModelReady,"real worker uses embedded model");
        check(state.selection.confirmed==(expectedKind!=control::OpticKind::Unknown&&expectedKind!=control::OpticKind::AmbiguousSniper),"real worker gate/expiry agrees with standalone decision");
        if(state.selection.confirmed){check(state.selection.kind==expectedKind,"real worker class identity");++workerAccepted;const int label=state.selection.kind==control::OpticKind::Classic1?0:state.selection.kind==control::OpticKind::Variable12?1:state.selection.kind==control::OpticKind::Bruiser2?2:state.selection.kind==control::OpticKind::Variable24?3:state.selection.kind==control::OpticKind::Ranger3?4:5;workerCorrect+=label==truth;}
        if(r["nv12"].toBool()){
            cv::Mat planar;cv::cvtColor(image,planar,cv::COLOR_BGR2YUV_I420);const size_t pixels=image.total();auto storage=std::make_shared<std::vector<uint8_t>>(pixels*3/2);std::copy(planar.data,planar.data+pixels,storage->data());
            for(size_t i=0;i<pixels/4;++i){(*storage)[pixels+2*i]=planar.data[pixels+pixels/4+i];(*storage)[pixels+2*i+1]=planar.data[pixels+pixels/4+i];}
            capture::RawNv12Frame raw;raw.storage=storage;raw.width=raw.stride=image.cols;raw.height=image.rows;raw.viewWidth=raw.viewHeight=160;raw.left=(image.cols-160)/2;raw.top=(image.rows-160)/2;raw.limitedRange=true;raw.colorMatrix=capture::Nv12ColorMatrix::Bt601;
            for(int frame=0;frame<4;++frame){raw.captureNs=ns();runtime::optics::submit(raw,{},{},raw.captureNs);pause(60);}
            const auto nv12=runtime::optics::snapshot();check(nv12.shapeModelReady&&nv12.selection.confirmed&&nv12.selection.kind==p.kind,"owned source NV12 feeds shape model outside inference crop");
            if(p.kind==control::OpticKind::Variable24||p.kind==control::OpticKind::Variable12){
                runtime::optics::zoomKeys(false,true,true,true);runtime::optics::zoomKeys(false,false,true,true);
                runtime::optics::zoomKeys(true,false,true,true);check(runtime::optics::snapshot().selection.high,"variable optic key chooses high");
                runtime::optics::zoomKeys(true,false,true,true);check(runtime::optics::snapshot().selection.high,"held key never toggles twice");
                if(p.kind==control::OpticKind::Variable24&&!checkedReopen){
                    checkedReopen=true;
                    runtime::optics::zoomKeys(false,false,true,false);pause(1080);
                    check(runtime::optics::snapshot().selection.scope==3,"closed optic retains confirmed 4x");
                    runtime::optics::zoomKeys(false,false,true,true);
                    for(int frame=0;frame<4;++frame){raw.captureNs=ns();runtime::optics::submit(raw,{},{},raw.captureNs);pause(60);}
                    auto reopen=runtime::optics::snapshot().selection;
                    check(reopen.confirmed&&reopen.scope==3,"NV12 reopen recovers the prior 4x state");
                    runtime::optics::zoomKeys(false,true,true,false);
                    check(runtime::optics::snapshot().selection.scope==1,"reset works with ADS released");
                    runtime::optics::zoomKeys(false,false,true,true);
                    runtime::optics::zoomKeys(true,true,true,true);
                    check(runtime::optics::snapshot().selection.scope==1,"simultaneous switch and reset favors reset");
                    runtime::optics::zoomKeys(false,false,true,true);
                    const auto view=zoomReference(4);
                    cv::Mat gray;
                    cv::cvtColor(view(cv::Rect(0,80,640,160)),gray,cv::COLOR_BGR2GRAY);
                    for(int frame=0;frame<9;++frame){
                        raw.captureNs=ns();
                        runtime::optics::publishZoomLuma({gray,raw.captureNs,capture::OpticLumaArea::RightIndicator,{gray.cols/2,gray.rows/2}});
                        runtime::optics::submit(raw,{},{},raw.captureNs);pause(60);
                    }
                    const auto synced=runtime::optics::snapshot();
                    check(synced.selection.scope==3&&synced.selection.readoutSynced&&synced.zoomSourceWidth==640,
                          "wide source syncs 4x independently of the narrow inference image");
                }else{
                    runtime::optics::zoomKeys(false,false,true,true);runtime::optics::zoomKeys(true,false,true,true);
                    check(!runtime::optics::snapshot().selection.high,"next edge returns low");
                }
                runtime::optics::zoomKeys(false,false,true,true);
                if(p.kind==control::OpticKind::Variable12&&!checkedHolo&&holoText==0){
                    lowerWorker(raw);
                    checkedHolo=true;
                }
            }
        }
    }
    check(largestInputError<2e-7,"C++/Python shape preprocessing parity");check(largestOutputError<2e-4,"C++ ORT1.22/Python ORT output parity");
    check(checkedReopen,"a real NV12 variable 2–4x fixture exercises memory and reset");
    check(checkedHolo&&checkedRealHolo,"real variable holo exercises capture and both automatic transitions");
    check(model.predict(cv::Mat()).kind==control::OpticKind::Unknown,"empty frame rejected");for(int level:{0,127,255})check(model.predict(cv::Mat(320,416,CV_8UC3,cv::Scalar::all(level))).kind==control::OpticKind::Unknown,"blank frame rejected");
    const auto retained=runtime::optics::snapshot().selection;pause(260);
    check(runtime::optics::snapshot().selection.kind==retained.kind,"capture gaps preserve last optic");runtime::optics::configure(false);check(runtime::g_predictionScope==0&&!runtime::optics::snapshot().selection.confirmed,"disable resets live scope");
    QJsonObject report{{"assertions",assertions},{"frames",examples.size()},{"correct_raw",correct},{"accepted",accepted},{"accepted_correct",acceptedCorrect},{"worker_accepted",workerAccepted},{"worker_correct",workerCorrect},{"input_max_abs_error",largestInputError},{"output_max_abs_error",largestOutputError},{"resource_bytes",modelBytes.size()}};
    QFile out(QString::fromLocal8Bit(argv[2]));check(out.open(QIODevice::WriteOnly),"report output");out.write(QJsonDocument(report).toJson());std::cout<<"PASS "<<assertions<<" embedded model, full worker, CPU/NV12, hue invariance and variable zoom assertions\n";return 0;
}
