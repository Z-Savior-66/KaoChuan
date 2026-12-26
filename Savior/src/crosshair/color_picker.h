#ifndef CROSSHAIR_COLOR_PICKER_H
#define CROSSHAIR_COLOR_PICKER_H

#include "crosshair/color_lab.h"

namespace cv { class Mat; }

namespace crosshair
{

constexpr int kPickHalf = 2;

// A click may land on an antialiased edge: keep brighter, more saturated core
// pixels in the generated range. Neutral pixels have no meaningful hue.
inline std::vector<ColorLabBand> PickedColorBands(int h, int s, int v)
{
    h = ((h % 180) + 180) % 180;
    s = std::clamp(s, 0, 255);
    v = std::clamp(v, 0, 255);
    if (v <= 75)
        return {{0, 179, 0, 255, 0, std::min(100, v + 25)}};
    if (s <= 20)
        return {{0, 179, 0, 45, std::max(0, v - 25), 255}};
    const int sLo = std::max(0, s - 25), vLo = std::max(0, v - 25);
    const int lo = h - 5, hi = h + 5;
    if (lo < 0)
        return {{0, hi, sLo, 255, vLo, 255}, {180 + lo, 179, sLo, 255, vLo, 255}};
    if (hi > 179)
        return {{0, hi - 180, sLo, 255, vLo, 255}, {lo, 179, sLo, 255, vLo, 255}};
    return {{lo, hi, sLo, 255, vLo, 255}};
}

int  ArmColorPick(int sampleHalf = kPickHalf);
void CancelColorPick();
bool IsColorPickArmed();
int  ArmedToken();
int  PickHalf();

void SubmitPickedColor(int h, int s, int v);

bool TakePickedColor(int token, int& h, int& s, int& v);

bool SampleRegionHSV(const cv::Mat& bgr, int cx, int cy, int half,
                     int& h, int& s, int& v);

void SetColorLabPreview(std::vector<ColorLabBand> bands);
std::vector<ColorLabBand> ColorLabPreviewBands();

}

#endif // CROSSHAIR_COLOR_PICKER_H
