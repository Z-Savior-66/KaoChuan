#pragma once
#include <algorithm>
#include <cctype>
#include <string>
namespace AutoCapture {
inline std::string imageFormat(std::string format) {
    std::transform(format.begin(),format.end(),format.begin(),[](unsigned char c){return char(std::tolower(c));});
    if(format=="jpeg")format="jpg";
    return format=="jpg"||format=="png"||format=="webp"||format=="bmp"?format:"jpg";
}
inline bool hasLossyQuality(const std::string& format){const auto f=imageFormat(format);return f=="jpg"||f=="webp";}
}
