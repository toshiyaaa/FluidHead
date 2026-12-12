#include "core/Types.h"
#include "core/Lang.h"

#include <algorithm>
#include <cmath>

namespace fh {

const char *channelKey(int ch)
{
    static const char *keys[kChannelCount] = {"pan", "tilt", "zoom", "focus", "iris", "colorTemp",
                                              "rGain", "bGain", "saturation", "brightness", "contrast"};
    return (ch >= 0 && ch < kChannelCount) ? keys[ch] : "";
}

QString channelName(int ch)
{
    switch (ch) {
    case Pan: return L("Pan", "パン");
    case Tilt: return L("Tilt", "チルト");
    case Zoom: return L("Zoom", "ズーム");
    case Focus: return L("Focus", "フォーカス");
    case Iris: return L("Iris", "アイリス");
    case ColorTemp: return L("Color temp", "色温度");
    case RGain: return L("R gain", "R ゲイン");
    case BGain: return L("B gain", "B ゲイン");
    case Saturation: return L("Saturation", "彩度");
    case Brightness: return L("Brightness", "明るさ");
    case Contrast: return L("Contrast", "コントラスト");
    }
    return {};
}

double channelStep(int ch)
{
    return ch == ColorTemp ? 10.0 : ch == Saturation ? 10.0 : 1.0;
}

// FMK20SDI: 2400-7100 K, saturation 60-200 % (manual V3.2), gains 0-255, brightness and contrast
// 0-14 (tried on the camera: larger values are refused).
double lookMin(int ch) { return ch == ColorTemp ? 2400.0 : ch == Saturation ? 60.0 : 0.0; }
double lookMax(int ch) { return ch == ColorTemp ? 7100.0 : ch == Saturation ? 200.0 : ch == RGain || ch == BGain ? 255.0 : 14.0; }
double lookDefault(int ch) { return ch == ColorTemp ? 5600.0 : ch == Saturation ? 100.0 : ch == RGain || ch == BGain ? 128.0 : 7.0; }

double channelSnap(int ch, double v)
{
    const double s = channelStep(ch);
    v = std::round(v / s) * s;
    return isLookChannel(ch) ? std::clamp(v, lookMin(ch), lookMax(ch)) : v;
}

QString channelUnit(int ch)
{
    return ch == ColorTemp ? QStringLiteral(" K") : ch == Saturation ? QStringLiteral(" %") : QString();
}

} // namespace fh
