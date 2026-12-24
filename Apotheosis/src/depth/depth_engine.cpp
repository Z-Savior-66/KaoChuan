#include "depth_engine.h"
#include "control/world_types.h"
#include "mem/gpu_image.h"
#include <NvInfer.h>
#include <NvOnnxParser.h>
#include <cuda_runtime.h>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace depth {
namespace {
void cudaCheck(cudaError_t e){if(e!=cudaSuccess)throw std::runtime_error(cudaGetErrorString(e));}
struct Log: nvinfer1::ILogger {
    void log(Severity s,const char* msg) noexcept override {if(s<=Severity::kWARNING)std::cerr<<"[Depth TRT] "<<msg<<'\n';}
};
std::vector<char> readFile(const std::filesystem::path& p){
    std::ifstream f(p,std::ios::binary|std::ios::ate);
    if(!f || f.tellg()<=0)throw std::runtime_error("无法读取深度模型: "+p.u8string());
    const auto n=f.tellg();if(n>1024LL*1024*1024)throw std::runtime_error("深度模型超过 1 GiB");
    std::vector<char> bytes(static_cast<size_t>(n));f.seekg(0);f.read(bytes.data(),bytes.size());
    if(!f)throw std::runtime_error("深度模型读取不完整");return bytes;
}
size_t count(const nvinfer1::Dims& d){
    size_t n=1;for(int i=0;i<d.nbDims;++i){if(d.d[i]<=0 || d.d[i]>4096)throw std::runtime_error("深度张量尺寸无效");n*=size_t(d.d[i]);}
    if(n>size_t(3)*1036*1036)throw std::runtime_error("深度张量超出内存上限");return n;
}
}
struct Engine::Impl {
    Log logger;
    std::unique_ptr<nvinfer1::IRuntime> runtime;
    std::unique_ptr<nvinfer1::ICudaEngine> engine;
    std::unique_ptr<nvinfer1::IExecutionContext> context;
    cudaStream_t stream=nullptr;
    std::vector<cudaStream_t> auxiliary;
    void* input=nullptr;void* output=nullptr;
    size_t inputBytes=0,outputBytes=0;
    std::string inputName,outputName;
    ~Impl(){if(stream)cudaStreamSynchronize(stream);if(input)cudaFree(input);if(output)cudaFree(output);for(auto auxiliaryStream:auxiliary)cudaStreamDestroy(auxiliaryStream);if(stream)cudaStreamDestroy(stream);}
};
Engine::Engine():impl_(std::make_unique<Impl>()){}
Engine::~Engine()=default;
void Engine::load(const std::string& path,const std::function<void(bool,const std::string&)>& progress){
    if(progress)progress(false,"正在读取深度模型文件");
    auto next=std::make_unique<Impl>();
    cudaCheck(cudaSetDevice(0));
    auto bytes=readFile(std::filesystem::u8path(path));
    const auto source=std::filesystem::u8path(path);
    std::vector<char> plan;
    if(source.extension()==".onnx"){
        uint64_t hash=1469598103934665603ULL;
        for(unsigned char c:bytes){hash^=c;hash*=1099511628211ULL;}
        cudaDeviceProp gpu{};cudaCheck(cudaGetDeviceProperties(&gpu,0));
        std::ostringstream suffix;suffix<<".depth-"<<NV_TENSORRT_MAJOR<<'.'<<NV_TENSORRT_MINOR<<'.'<<NV_TENSORRT_PATCH
            <<'-'<<gpu.name<<'-'<<std::hex<<hash<<"-224-392-1036.engine";
        auto cache=source;cache+=suffix.str();
        if(std::filesystem::exists(cache)) {if(progress)progress(false,"正在读取本机深度引擎缓存");try{plan=readFile(cache);}catch(...){plan.clear();}}
        if(plan.empty()){
            if(progress)progress(true,"正在构建 TensorRT 深度引擎（首次可能数分钟）");
            std::unique_ptr<nvinfer1::IBuilder> builder(nvinfer1::createInferBuilder(next->logger));
            if(!builder)throw std::runtime_error("无法创建深度 TensorRT 构建器");
            std::unique_ptr<nvinfer1::INetworkDefinition> net(builder->createNetworkV2(0));
            std::unique_ptr<nvonnxparser::IParser> parser(nvonnxparser::createParser(*net,next->logger));
            if(!parser || !parser->parse(bytes.data(),bytes.size()))throw std::runtime_error("深度 ONNX 解析失败");
            if(net->getNbInputs()!=1 || net->getNbOutputs()!=1)throw std::runtime_error("需单输入、单输出的 Depth Anything V2 ONNX");
            auto* in=net->getInput(0);const auto shape=in->getDimensions();
            if(shape.nbDims!=4 || shape.d[1]!=3 || shape.d[2]!=-1 || shape.d[3]!=-1)
                throw std::runtime_error("深度模型必须支持动态 H/W，输入为 [1,3,H,W]");
            if(in->getType()!=nvinfer1::DataType::kFLOAT || net->getOutput(0)->getType()!=nvinfer1::DataType::kFLOAT)
                throw std::runtime_error("深度模型输入输出需为 float32");
            std::unique_ptr<nvinfer1::IBuilderConfig> cfg(builder->createBuilderConfig());
            cfg->setMaxAuxStreams(0); // Prefer foreground detection over parallel depth kernels.
            auto* profile=builder->createOptimizationProfile();
            if(!profile || !profile->setDimensions(in->getName(),nvinfer1::OptProfileSelector::kMIN,nvinfer1::Dims4{1,3,224,224}) ||
                !profile->setDimensions(in->getName(),nvinfer1::OptProfileSelector::kOPT,nvinfer1::Dims4{1,3,392,392}) ||
                !profile->setDimensions(in->getName(),nvinfer1::OptProfileSelector::kMAX,nvinfer1::Dims4{1,3,1036,1036}) ||
                cfg->addOptimizationProfile(profile)<0)throw std::runtime_error("深度动态尺寸 profile 创建失败");
            cfg->setMemoryPoolLimit(nvinfer1::MemoryPoolType::kWORKSPACE,512ULL*1024*1024);
            cfg->setFlag(nvinfer1::BuilderFlag::kFP16);cfg->clearFlag(nvinfer1::BuilderFlag::kTF32);
            cfg->setBuilderOptimizationLevel(3);
            std::unique_ptr<nvinfer1::IHostMemory> serialized(builder->buildSerializedNetwork(*net,*cfg));
            if(!serialized)throw std::runtime_error("深度引擎构建失败，请检查显存与 TensorRT 日志");
            plan.assign(static_cast<const char*>(serialized->data()),static_cast<const char*>(serialized->data())+serialized->size());
            auto temporary=cache;temporary+=".tmp";
            std::ofstream f(temporary,std::ios::binary);f.write(plan.data(),plan.size());f.close();
            if(f){std::error_code ec;std::filesystem::rename(temporary,cache,ec);}
        }
    }else if(source.extension()==".engine") plan=std::move(bytes);
    else throw std::runtime_error("深度模型仅支持 .onnx / .engine");
    if(progress)progress(false,"正在加载深度引擎与推理上下文");
    next->runtime.reset(nvinfer1::createInferRuntime(next->logger));
    if(!next->runtime)throw std::runtime_error("无法创建深度 TensorRT runtime");
    next->engine.reset(next->runtime->deserializeCudaEngine(plan.data(),plan.size()));
    if(!next->engine)throw std::runtime_error("深度引擎反序列化失败，请删除对应深度缓存重建");
    if(next->engine->getNbIOTensors()!=2)throw std::runtime_error("深度引擎需一个输入和一个输出");
    for(int i=0;i<2;++i){const char* name=next->engine->getIOTensorName(i);
        if(next->engine->getTensorDataType(name)!=nvinfer1::DataType::kFLOAT)throw std::runtime_error("深度引擎 IO 需为 float32");
        (next->engine->getTensorIOMode(name)==nvinfer1::TensorIOMode::kINPUT?next->inputName:next->outputName)=name;}
    const auto shape=next->engine->getTensorShape(next->inputName.c_str());
    if(shape.nbDims!=4 || shape.d[1]!=3 || shape.d[2]!=-1 || shape.d[3]!=-1)throw std::runtime_error("深度引擎的 H/W 不是动态尺寸");
    next->context.reset(next->engine->createExecutionContext());
    if(!next->context)throw std::runtime_error("无法创建深度推理上下文");
    int least=0,greatest=0;cudaCheck(cudaDeviceGetStreamPriorityRange(&least,&greatest));
    cudaCheck(cudaStreamCreateWithPriority(&next->stream,cudaStreamNonBlocking,least));
    for(int i=0;i<next->engine->getNbAuxStreams();++i){cudaStream_t auxiliary=nullptr;cudaCheck(cudaStreamCreateWithPriority(&auxiliary,cudaStreamNonBlocking,least));next->auxiliary.push_back(auxiliary);}
    impl_=std::move(next);
}
std::vector<float> Engine::infer(const GpuImage& device,int w,int h,int& ow,int& oh){
    if(!impl_->stream)throw std::runtime_error("深度模型未加载");
    if(device.empty())throw std::runtime_error("深度 GPU 图像为空");
    cv::Mat image(device.rows(),device.cols(),CV_MAKETYPE(CV_8U,device.channels()));
    if(device.readyEvent())cudaCheck(cudaStreamWaitEvent(impl_->stream,device.readyEvent(),0));
    cudaCheck(cudaMemcpy2DAsync(image.data,image.step,device.data(),device.step(),size_t(device.cols())*device.channels(),device.rows(),cudaMemcpyDeviceToHost,impl_->stream));
    cudaCheck(cudaStreamSynchronize(impl_->stream));
    return infer(image,w,h,ow,oh);
}
std::vector<float> Engine::infer(const cv::Mat& bgr,int w,int h,int& ow,int& oh){
    auto& p=*impl_;if(!p.context)throw std::runtime_error("深度模型未加载");
    if(bgr.empty() || (bgr.channels()!=3&&bgr.channels()!=4))throw std::runtime_error("深度输入需 BGR/BGRA 图像");
    if(w!=control::depthDimension(w)||h!=control::depthDimension(h))throw std::runtime_error("深度尺寸需为 224..1036 范围内 14 的倍数");
    if(!p.context->setInputShape(p.inputName.c_str(),nvinfer1::Dims4{1,3,h,w}))throw std::runtime_error("当前深度引擎 profile 不支持所选尺寸");
    const auto shape=p.context->getTensorShape(p.outputName.c_str());
    if((shape.nbDims!=3&&shape.nbDims!=4) || shape.d[0]!=1 || (shape.nbDims==4 && shape.d[1]!=1))
        throw std::runtime_error("深度输出需 [1,H,W] 或 [1,1,H,W]");
    oh=int(shape.d[shape.nbDims-2]);ow=int(shape.d[shape.nbDims-1]);
    if(ow!=w||oh!=h)throw std::runtime_error("深度模型输出未随输入尺寸变化，请使用经过验证的动态 ONNX");
    const auto outputCount=count(shape);
    cv::Mat rgb,resized;cv::cvtColor(bgr,rgb,bgr.channels()==4?cv::COLOR_BGRA2RGB:cv::COLOR_BGR2RGB);
    cv::resize(rgb,resized,{w,h},0,0,cv::INTER_CUBIC);
    std::vector<float> input(size_t(w)*h*3);
    constexpr float mean[]{.485f,.456f,.406f},sd[]{.229f,.224f,.225f};
    for(int y=0;y<h;++y){const auto* row=resized.ptr<cv::Vec3b>(y);
        for(int x=0;x<w;++x)for(int c=0;c<3;++c)input[size_t(c)*w*h+size_t(y)*w+x]=(row[x][c]/255.f-mean[c])/sd[c];}
    const size_t ib=input.size()*sizeof(float),ob=outputCount*sizeof(float);
    if(ib>p.inputBytes){if(p.input){cudaCheck(cudaFree(p.input));p.input=nullptr;}p.inputBytes=0;cudaCheck(cudaMalloc(&p.input,ib));p.inputBytes=ib;}
    if(ob>p.outputBytes){if(p.output){cudaCheck(cudaFree(p.output));p.output=nullptr;}p.outputBytes=0;cudaCheck(cudaMalloc(&p.output,ob));p.outputBytes=ob;}
    if(!p.context->setTensorAddress(p.inputName.c_str(),p.input)||!p.context->setTensorAddress(p.outputName.c_str(),p.output))
        throw std::runtime_error("无法绑定深度张量");
    cudaCheck(cudaMemcpyAsync(p.input,input.data(),ib,cudaMemcpyHostToDevice,p.stream));
    if(!p.auxiliary.empty())p.context->setAuxStreams(p.auxiliary.data(),int(p.auxiliary.size()));
    if(!p.context->enqueueV3(p.stream))throw std::runtime_error("深度 enqueueV3 失败");
    std::vector<float> output(outputCount);
    cudaCheck(cudaMemcpyAsync(output.data(),p.output,ob,cudaMemcpyDeviceToHost,p.stream));
    cudaCheck(cudaStreamSynchronize(p.stream));return output;
}
}
