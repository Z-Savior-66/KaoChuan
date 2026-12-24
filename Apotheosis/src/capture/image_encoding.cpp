#include "image_encoding.h"
#include "image_format.h"
#include <opencv2/imgcodecs.hpp>
#include <stdexcept>
namespace AutoCapture {
std::vector<unsigned char> encodeImage(const cv::Mat& frame,const std::string& format,int quality){
    const auto f=imageFormat(format);const auto extension="."+f;
    if(!cv::haveImageWriter(extension))throw std::runtime_error("当前 OpenCV 不支持图片格式: "+f);
    std::vector<int> parameters;
    if(f=="jpg")parameters={cv::IMWRITE_JPEG_QUALITY,std::clamp(quality,1,100)};
    else if(f=="webp")parameters={cv::IMWRITE_WEBP_QUALITY,std::clamp(quality,1,100)};
    else if(f=="png")parameters={cv::IMWRITE_PNG_COMPRESSION,3};
    std::vector<unsigned char> bytes;
    if(!cv::imencode(extension,frame,bytes,parameters))throw std::runtime_error("图片编码失败: "+f);
    return bytes;
}
}
