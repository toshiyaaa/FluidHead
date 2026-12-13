#pragma once
#include "core/Types.h"

#include <QColor>

namespace fh {

inline QColor channelColor(int ch)
{
    switch (ch) {
    case Pan: return QColor(0x4F, 0xC3, 0xF7);
    case Tilt: return QColor(0x81, 0xC7, 0x84);
    case Zoom: return QColor(0xFF, 0xB7, 0x4D);
    case Focus: return QColor(0xBA, 0x68, 0xC8);
    case Iris: return QColor(0xF0, 0x62, 0x92);
    case ColorTemp: return QColor(0xFF, 0xE0, 0x82);
    case RGain: return QColor(0xEF, 0x6A, 0x60);
    case BGain: return QColor(0x7A, 0x9C, 0xFF);
    case Saturation: return QColor(0x4D, 0xD0, 0xC0);
    case Brightness: return QColor(0xEC, 0xEF, 0xF1);
    case Contrast: return QColor(0xC8, 0xAA, 0x96);
    case Gain: return QColor(0xC5, 0xE1, 0x6B);
    case Shutter: return QColor(0x9F, 0xB4, 0xC0);
    case GainLimit: return QColor(0x8F, 0xA8, 0x4A);
    case Hue: return QColor(0xD8, 0x9B, 0xE8);
    case Sharpness: return QColor(0x7F, 0xD8, 0xEA);
    case Wdr: return QColor(0xFF, 0xA0, 0x80);
    }
    return Qt::white;
}

inline QString channelShort(int ch)
{
    static const char *s[] = {"P", "T", "Z", "F", "I", "K", "R", "B", "S", "Br", "C", "G", "Sh", "GL", "H", "Sp", "W"};
    return QString::fromLatin1(ch >= 0 && ch < kChannelCount ? s[ch] : "");
}

namespace colors {
inline QColor background() { return QColor(0x12, 0x14, 0x17); }
inline QColor panel() { return QColor(0x16, 0x19, 0x1D); }
inline QColor row() { return QColor(0x1C, 0x1F, 0x24); }
inline QColor rowSelected() { return QColor(0x25, 0x29, 0x30); }
inline QColor accentFill() { return QColor(0x2B, 0xD1, 0xBE, 40); }
inline QColor grid() { return QColor(0x3E, 0x43, 0x4C); }
inline QColor text() { return QColor(0xE3, 0xE2, 0xE8); }
inline QColor dimText() { return QColor(0x9A, 0xA0, 0xA6); }
inline QColor accent() { return QColor(0x2B, 0xD1, 0xBE); }
inline QColor start() { return QColor(0x81, 0xC9, 0x95); }
inline QColor end() { return QColor(0xF2, 0x8B, 0x82); }
inline QColor via() { return QColor(0xFD, 0xD6, 0x63); }
inline QColor warn() { return QColor(0xE5, 0x39, 0x35); }
inline QColor playhead() { return QColor(0xFF, 0x4A, 0x40); }
} // namespace colors

} // namespace fh
