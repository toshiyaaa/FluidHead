#pragma once
// Pictures of Stream Deck keys and screens, and their device encoding (orientation, BMP or JPEG).
// What they show is decided elsewhere (ui/MainWindowDeck.cpp).
#include "deck/DeckProtocol.h"

#include <QColor>
#include <QImage>
#include <QList>
#include <QString>

namespace fh::deck {

enum class Glyph { None, Play, Pause, Up, Down, Left, Right };

struct KeyLook {
  QString top;      // small line above the title
  QString title;    // main label (one or two words)
  QString detail;   // small line below
  QColor background = QColor(0x25, 0x29, 0x30);
  QColor foreground = Qt::white;
  QColor border = Qt::transparent;
  Glyph glyph = Glyph::None;
  bool dim = false;
  bool wrapDetail = false;
  bool empty() const { return title.isEmpty() && detail.isEmpty() && top.isEmpty() && glyph == Glyph::None; }
};
struct DialLook {
  QString name, value;
  QColor color = Qt::white;
};
struct ScreenLook {
  QString state, time, name;
  bool live = false;
};

// Display orientation (as it looks on the device).
QImage renderKey(const KeyLook &look, int pixels);
QImage renderInfoScreen(const ScreenLook &look, const QSize &size);                          // Neo
QImage renderTouchStrip(const QList<DialLook> &dials, const ScreenLook &look, const QSize &size);  // Plus

// Device bytes for a display-orientation image.
QByteArray encodeKeyImage(const ModelInfo &model, const QImage &image);
QByteArray encodeScreenImage(const ModelInfo &model, const QImage &image);
// 24-bit bottom-up BMP (54-byte header), as the Mini expects.
QByteArray encodeBmp(const QImage &image);
// Applies PIL's rotate(degrees counter-clockwise) then the flips.
QImage toDeviceOrientation(const QImage &image, int rotation, bool flipHorizontal, bool flipVertical);

} // namespace fh::deck
