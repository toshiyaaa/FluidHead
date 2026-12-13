#include "core/Types.h"
#include "core/Lang.h"

#include <algorithm>
#include <cmath>

namespace fh {

const char *channelKey(int ch)
{
    static const char *keys[kChannelCount] = {"pan", "tilt", "zoom", "focus", "iris", "colorTemp",
                                              "rGain", "bGain", "saturation", "brightness", "contrast",
                                              "gain", "shutter", "gainLimit", "hue", "sharpness", "wdr"};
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
    case Gain: return L("Gain", "ゲイン");
    case Shutter: return L("Shutter", "シャッター");
    case GainLimit: return L("Gain limit", "ゲインリミット");
    case Hue: return L("Hue", "色相");
    case Sharpness: return L("Sharpness", "シャープネス");
    case Wdr: return QStringLiteral("WDR");
    }
    return {};
}

double channelStep(int ch)
{
    return ch == ColorTemp ? 10.0 : ch == Saturation ? 10.0 : 1.0;
}

// The widest range of all cameras; their drivers narrow it (pointMin, pointMax).
double lookMin(int ch) { return ch == ColorTemp ? 2000.0 : ch == Saturation ? 50.0 : 0.0; }

double lookMax(int ch)
{
    switch (ch) {
    case Iris:
    case Brightness: return 100.0;
    case ColorTemp: return 15000.0;
    case RGain:
    case BGain: return 255.0;
    case Saturation: return 200.0;
    case Gain: return 50.0;
    case Shutter: return 40.0;
    case Hue: return 62.0;
    case GainLimit:
    case Sharpness: return 15.0;
    case Wdr: return 8.0;
    default: return 14.0;  // contrast
    }
}

double lookDefault(int ch)
{
    switch (ch) {
    case Iris: return 8.0;
    case ColorTemp: return 5600.0;
    case RGain:
    case BGain: return 128.0;
    case Saturation: return 100.0;
    case Gain: return 0.0;
    case Shutter:
    case Sharpness: return 5.0;
    case GainLimit: return 3.0;
    case Wdr: return 1.0;
    default: return 7.0;
    }
}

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
