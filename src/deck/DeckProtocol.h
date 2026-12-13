#pragma once

// Elgato Stream Deck USB HID protocol (no Elgato software).
// Pure Qt Core: model table, image report chunking, feature reports and input
// report parsing. Image transformation/encoding lives in DeckRender.
//
// Reimplemented in C++ from the MIT-licensed python-elgato-streamdeck library
// (Copyright Dean Camera), which documents the device protocol:
//   https://github.com/abcminiuser/python-elgato-streamdeck/blob/master/src/StreamDeck/ProductIDs.py
//   https://github.com/abcminiuser/python-elgato-streamdeck/blob/master/src/StreamDeck/DeviceManager.py
//   https://github.com/abcminiuser/python-elgato-streamdeck/blob/master/src/StreamDeck/Devices/StreamDeckMini.py
//   https://github.com/abcminiuser/python-elgato-streamdeck/blob/master/src/StreamDeck/Devices/StreamDeckOriginalV2.py
//   https://github.com/abcminiuser/python-elgato-streamdeck/blob/master/src/StreamDeck/Devices/StreamDeckXL.py
//   https://github.com/abcminiuser/python-elgato-streamdeck/blob/master/src/StreamDeck/Devices/StreamDeckNeo.py
//   https://github.com/abcminiuser/python-elgato-streamdeck/blob/master/src/StreamDeck/Devices/StreamDeckPlus.py
//   https://github.com/abcminiuser/python-elgato-streamdeck/blob/master/src/StreamDeck/ImageHelpers/PILHelper.py
//
// Byte offsets below count the HID report ID as byte 0, as Windows ReadFile
// and hidapi return it (the Python code strips it in some models).

#include <QByteArray>
#include <QList>
#include <QRect>
#include <QSize>
#include <QString>

#include <optional>

namespace fh::deck {

inline constexpr quint16 kElgatoVendorId = 0x0fd9;

enum class ModelKind { Mini, Neo, Mk2, Xl, Plus };
enum class Protocol { Mini, V2 };
enum class ImageFormat { Bmp, Jpeg };

struct ModelInfo {
  ModelKind kind;
  const char *id;         // settings id: mini, neo, mk2, xl, plus
  const char *name;       // family name shown in Settings
  Protocol protocol;
  int keyCount;
  int columns;
  int rows;
  int keyPixels;          // square key images
  ImageFormat keyFormat;
  bool keyFlipHorizontal; // PIL FLIP_LEFT_RIGHT
  bool keyFlipVertical;   // PIL FLIP_TOP_BOTTOM
  int keyRotation;        // PIL rotate() degrees (counter-clockwise)
  int imageReportLength;  // output report incl. report ID
  int imageHeaderLength;
  int featureReportLength;
  int keyStateOffset;     // first key state byte in an input report
  int inputReportLength;  // bytes the library reads per input report
  int touchKeyCount;      // Neo: two touch keys after the 8 keys
  int dialCount;          // Plus: four dials
  QSize screenSize;       // Neo info screen / Plus touch strip, else empty
  bool screenFlip;        // Neo info screen is flipped both ways
};

struct ProductInfo {
  quint16 productId;
  ModelKind kind;
  const char *name;
};

const QList<ModelKind> &allModels();
const ModelInfo &modelInfo(ModelKind kind);
std::optional<ModelKind> modelFromId(const QString &id);
const QList<ProductInfo> &products();
std::optional<ProductInfo> productFor(quint16 vendorId, quint16 productId);

// Output reports (each exactly imageReportLength bytes, report ID 0x02).
QList<QByteArray> keyImageReports(const ModelInfo &model, int key, const QByteArray &image);
// Neo info screen (command 0x0B) or Plus touch strip (command 0x0C at area).
QList<QByteArray> screenImageReports(const ModelInfo &model, const QByteArray &image,
                                     const QRect &area = {});
// Report sent once after opening: clears a partially received image stream.
QByteArray keyStreamResetReport(const ModelInfo &model);

// Feature reports (featureReportLength bytes).
QByteArray brightnessFeatureReport(const ModelInfo &model, int percent);
QByteArray resetFeatureReport(const ModelInfo &model);

struct InputEvent {
  enum class Type { KeyDown, KeyUp, DialTurn, DialDown, DialUp, TouchShort, TouchLong, TouchDrag };
  Type type = Type::KeyDown;
  int index = 0;   // key (Neo touch keys are 8 and 9) or dial
  int delta = 0;   // DialTurn: positive = clockwise
  int x = 0, y = 0, xOut = 0, yOut = 0;
  bool operator==(const InputEvent &) const = default;
};

// Keeps previous key/dial states so a report becomes edge events.
class InputParser {
public:
  explicit InputParser(const ModelInfo &model);
  QList<InputEvent> parse(const QByteArray &report);
  void reset();

private:
  const ModelInfo *model_;
  QList<bool> keys_;
  QList<bool> dials_;
};

QString describe(const InputEvent &event);

} // namespace fh::deck
