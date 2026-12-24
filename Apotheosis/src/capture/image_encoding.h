#pragma once
#include <string>
#include <vector>
namespace cv {class Mat;}
namespace AutoCapture {
std::vector<unsigned char> encodeImage(const cv::Mat& frame,const std::string& format,int quality);
}
