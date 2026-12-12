#pragma once
// Shared basic types: the controllable channels of a camera.
#include <QString>
#include <array>

namespace fh {

// Pan..Focus follow speed commands. Iris and the picture channels after it are set by value.
// The order is the order of the arrays in project files: add new channels at the end.
enum Channel : int { Pan = 0, Tilt, Zoom, Focus, Iris, ColorTemp, RGain, BGain, Saturation, Brightness, Contrast };
constexpr int kChannelCount = 11;

using ChValues = std::array<double, kChannelCount>;
using ChFlags = std::array<bool, kChannelCount>;

// Stable key used in project files.
const char *channelKey(int ch);
// Name shown in the UI.
QString channelName(int ch);

// Channels driven by a speed (velocity) command; the others are only set by value.
inline bool channelHasSpeed(int ch) { return ch < Iris; }
// Picture ("look") channels: color temperature, gains, saturation, brightness, contrast.
inline bool isLookChannel(int ch) { return ch >= ColorTemp && ch < kChannelCount; }

// Smallest change sent to a camera (color temperature: 10 K, saturation: 10 %).
double channelStep(int ch);
// v rounded to a step the camera accepts and limited to the channel's range (look channels only).
double channelSnap(int ch, double v);
double lookMin(int ch);
double lookMax(int ch);
double lookDefault(int ch);       // neutral value, used when the camera did not tell its own
QString channelUnit(int ch);      // " K", " %" or empty

} // namespace fh
