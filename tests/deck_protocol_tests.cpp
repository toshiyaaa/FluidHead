// Stream Deck HID protocol, checked byte for byte against the
// layouts in python-elgato-streamdeck (see deck/DeckProtocol.h).

#include "deck/DeckProtocol.h"

#include <QByteArray>
#include <QCoreApplication>

#include <cstdio>
#include <initializer_list>

using namespace fh::deck;

#define CHECK(...) do { if (!(__VA_ARGS__)) { std::fprintf(stderr, "STREAMDECK protocol check failed at line %d: %s\n", __LINE__, #__VA_ARGS__); return 1; } } while (false)

namespace {
QByteArray bytes(std::initializer_list<int> values) {
  QByteArray result;
  for (int value : values) result.append(char(value));
  return result;
}

QByteArray pattern(int size) {
  QByteArray result(size, '\0');
  for (int index = 0; index < size; ++index) result[index] = char((index * 7 + 3) & 0xff);
  return result;
}

QByteArray report(int length, std::initializer_list<std::pair<int, int>> values) {
  QByteArray result(length, '\0');
  result[0] = 0x01;
  for (const auto &[offset, value] : values) result[offset] = char(value);
  return result;
}

using Type = InputEvent::Type;
} // namespace

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);

  // USB IDs (ProductIDs.py), module variants included.
  const std::pair<int, ModelKind> ids[] = {
      {0x0063, ModelKind::Mini}, {0x0090, ModelKind::Mini}, {0x00b3, ModelKind::Mini},
      {0x00b8, ModelKind::Mini}, {0x009a, ModelKind::Neo}, {0x006d, ModelKind::Mk2},
      {0x0080, ModelKind::Mk2}, {0x00a5, ModelKind::Mk2}, {0x00b9, ModelKind::Mk2},
      {0x006c, ModelKind::Xl}, {0x008f, ModelKind::Xl}, {0x00ba, ModelKind::Xl},
      {0x0084, ModelKind::Plus}};
  for (const auto &[pid, kind] : ids) {
    const auto product = productFor(0x0fd9, quint16(pid));
    CHECK(product && product->kind == kind);
  }
  CHECK(!productFor(0x0fd9, 0x0060));   // original v1: different protocol
  CHECK(!productFor(0x0fd9, 0x0086));   // pedal: no display
  CHECK(!productFor(0x046d, 0x0063));   // other vendor

  const ModelInfo &mini = modelInfo(ModelKind::Mini);
  const ModelInfo &mk2 = modelInfo(ModelKind::Mk2);
  const ModelInfo &xl = modelInfo(ModelKind::Xl);
  const ModelInfo &neo = modelInfo(ModelKind::Neo);
  const ModelInfo &plus = modelInfo(ModelKind::Plus);
  CHECK(mini.keyCount == 6 && mini.columns == 3 && mini.rows == 2 && mini.keyPixels == 80);
  CHECK(mini.keyFormat == ImageFormat::Bmp && mini.keyRotation == 90 && !mini.keyFlipHorizontal && mini.keyFlipVertical);
  CHECK(mk2.keyCount == 15 && mk2.columns == 5 && mk2.keyPixels == 72 && mk2.keyFlipHorizontal && mk2.keyFlipVertical);
  CHECK(xl.keyCount == 32 && xl.columns == 8 && xl.keyPixels == 96);
  CHECK(neo.keyCount == 8 && neo.touchKeyCount == 2 && neo.keyPixels == 96 && neo.screenSize == QSize(248, 58));
  CHECK(plus.keyCount == 8 && plus.dialCount == 4 && plus.keyPixels == 120 && !plus.keyFlipHorizontal &&
        plus.screenSize == QSize(800, 100));

  // Mini: 16-byte header 02 01 page 00 last key+1, 1008 payload bytes.
  {
    const QByteArray image = pattern(54 + 80 * 80 * 3);   // 19254-byte BMP
    const auto reports = keyImageReports(mini, 2, image);
    CHECK(reports.size() == 20);                          // ceil(19254 / 1008)
    for (const auto &r : reports) CHECK(r.size() == 1024);
    CHECK(reports.first().left(16) == bytes({0x02, 0x01, 0x00, 0x00, 0x00, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
    CHECK(reports.first().mid(16) == image.left(1008));
    CHECK(reports.at(1).left(6) == bytes({0x02, 0x01, 0x01, 0x00, 0x00, 0x03}));
    CHECK(reports.last().left(16) == bytes({0x02, 0x01, 0x13, 0x00, 0x01, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
    const int tail = 19254 - 19 * 1008;                   // 102 bytes
    CHECK(reports.last().mid(16, tail) == image.right(tail));
    CHECK(reports.last().mid(16 + tail) == QByteArray(1024 - 16 - tail, '\0'));
  }
  // V2 family: 8-byte header 02 07 key last lenLE pageLE, 1016 payload bytes.
  {
    const QByteArray image = pattern(2500);
    const auto reports = keyImageReports(mk2, 14, image);
    CHECK(reports.size() == 3);
    CHECK(reports.first().left(8) == bytes({0x02, 0x07, 0x0e, 0x00, 0xf8, 0x03, 0x00, 0x00}));
    CHECK(reports.first().mid(8) == image.left(1016));
    CHECK(reports.at(1).left(8) == bytes({0x02, 0x07, 0x0e, 0x00, 0xf8, 0x03, 0x01, 0x00}));
    CHECK(reports.last().left(8) == bytes({0x02, 0x07, 0x0e, 0x01, 0xd4, 0x01, 0x02, 0x00}));
    CHECK(reports.last().mid(8, 468) == image.right(468));
    CHECK(reports.last().size() == 1024 && reports.last().mid(8 + 468) == QByteArray(1024 - 8 - 468, '\0'));
    // Exactly one payload: a single last report.
    const auto single = keyImageReports(xl, 31, pattern(1016));
    CHECK(single.size() == 1 && single.first().left(8) == bytes({0x02, 0x07, 0x1f, 0x01, 0xf8, 0x03, 0x00, 0x00}));
    CHECK(keyImageReports(xl, 31, pattern(1017)).size() == 2);
    CHECK(keyImageReports(neo, 0, pattern(4000)).size() == 4);
    // Out-of-range keys are refused (the Python check accepts key == count).
    CHECK(keyImageReports(mini, 6, image).isEmpty());
    CHECK(keyImageReports(mk2, -1, image).isEmpty());
    CHECK(keyImageReports(mk2, 0, {}).isEmpty());
  }
  // Neo info screen: 02 0B 00 last lenLE pageLE.
  {
    const auto reports = screenImageReports(neo, pattern(1500));
    CHECK(reports.size() == 2);
    CHECK(reports.first().left(8) == bytes({0x02, 0x0b, 0x00, 0x00, 0xf8, 0x03, 0x00, 0x00}));
    CHECK(reports.last().left(8) == bytes({0x02, 0x0b, 0x00, 0x01, 0xe4, 0x01, 0x01, 0x00}));
    CHECK(screenImageReports(mini, pattern(10)).isEmpty());
  }
  // Plus touch strip: 02 0C xLE yLE wLE hLE last pageLE lenLE 00.
  {
    const QByteArray image = pattern(3000);
    const auto reports = screenImageReports(plus, image, QRect(200, 0, 200, 100));
    CHECK(reports.size() == 3);   // ceil(3000 / 1008)
    CHECK(reports.first().left(16) == bytes({0x02, 0x0c, 0xc8, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x64, 0x00,
                                             0x00, 0x00, 0x00, 0xf0, 0x03, 0x00}));
    CHECK(reports.first().mid(16) == image.left(1008));
    CHECK(reports.last().left(16) == bytes({0x02, 0x0c, 0xc8, 0x00, 0x00, 0x00, 0xc8, 0x00, 0x64, 0x00,
                                            0x01, 0x02, 0x00, 0xd8, 0x03, 0x00}));
    const auto full = screenImageReports(plus, pattern(100));
    CHECK(full.size() == 1 && full.first().left(16) == bytes({0x02, 0x0c, 0, 0, 0, 0, 0x20, 0x03, 0x64, 0x00,
                                                              0x01, 0, 0, 0x64, 0, 0}));
  }
  // Key stream reset output report.
  CHECK(keyStreamResetReport(mk2) == bytes({0x02}) + QByteArray(1023, '\0'));

  // Feature reports: Mini 17 bytes, V2 family 32 bytes.
  CHECK(brightnessFeatureReport(mini, 50) == bytes({0x05, 0x55, 0xaa, 0xd1, 0x01, 0x32}) + QByteArray(11, '\0'));
  CHECK(brightnessFeatureReport(mini, 150).at(5) == 100);
  CHECK(brightnessFeatureReport(mk2, 70) == bytes({0x03, 0x08, 0x46}) + QByteArray(29, '\0'));
  CHECK(brightnessFeatureReport(plus, -5) == bytes({0x03, 0x08, 0x00}) + QByteArray(29, '\0'));
  CHECK(resetFeatureReport(mini) == bytes({0x0b, 0x63}) + QByteArray(15, '\0'));
  CHECK(resetFeatureReport(neo) == bytes({0x03, 0x02}) + QByteArray(30, '\0'));
  CHECK(resetFeatureReport(xl).size() == 32);

  // Input: Mini key states start at byte 1.
  {
    InputParser parser(mini);
    auto events = parser.parse(report(17, {{2, 1}}));
    CHECK(events == QList<InputEvent>({{Type::KeyDown, 1}}));
    CHECK(parser.parse(report(17, {{2, 1}})).isEmpty());   // no edge, no event
    events = parser.parse(report(17, {{1, 1}}));
    CHECK(events == QList<InputEvent>({{Type::KeyDown, 0}, {Type::KeyUp, 1}}));
    CHECK(parser.parse(bytes({0x02, 1, 1, 1})).isEmpty()); // other report IDs ignored
  }
  // MK.2: key states start at byte 4.
  {
    InputParser parser(mk2);
    CHECK(parser.parse(report(512, {{2, 0x0f}, {4 + 14, 1}})) == QList<InputEvent>({{Type::KeyDown, 14}}));
    CHECK(parser.parse(report(512, {{2, 0x0f}})) == QList<InputEvent>({{Type::KeyUp, 14}}));
    CHECK(parser.parse(report(10, {{4, 1}})).isEmpty());    // truncated report
  }
  // Neo: the two touch keys follow the eight keys (indices 8 and 9).
  {
    InputParser parser(neo);
    CHECK(parser.parse(report(512, {{4 + 8, 1}})) == QList<InputEvent>({{Type::KeyDown, 8}}));
    CHECK(parser.parse(report(512, {{4 + 9, 1}})) == QList<InputEvent>({{Type::KeyUp, 8}, {Type::KeyDown, 9}}));
    CHECK(parser.parse(report(512, {{4 + 3, 1}})) == QList<InputEvent>({{Type::KeyDown, 3}, {Type::KeyUp, 9}}));
  }
  // Plus: byte 1 selects keys (00), touch strip (02) or dials (03).
  {
    InputParser parser(plus);
    CHECK(parser.parse(report(512, {{1, 0x00}, {2, 0x08}, {4 + 2, 1}})) == QList<InputEvent>({{Type::KeyDown, 2}}));
    CHECK(parser.parse(report(512, {{1, 0x00}, {2, 0x08}})) == QList<InputEvent>({{Type::KeyUp, 2}}));
    // Dial turn: signed detents, dial 0 +1, dial 2 -2.
    CHECK(parser.parse(report(512, {{1, 0x03}, {2, 0x05}, {4, 0x01}, {5, 0x01}, {7, 0xfe}})) ==
          QList<InputEvent>({{Type::DialTurn, 0, 1}, {Type::DialTurn, 2, -2}}));
    CHECK(parser.parse(report(512, {{1, 0x03}, {4, 0x01}, {8, 0x7f}})) ==
          QList<InputEvent>({{Type::DialTurn, 3, 127}}));
    CHECK(parser.parse(report(512, {{1, 0x03}, {4, 0x01}, {8, 0x80}})) ==
          QList<InputEvent>({{Type::DialTurn, 3, -128}}));
    // Dial push and release.
    CHECK(parser.parse(report(512, {{1, 0x03}, {4, 0x00}, {6, 0x01}})) == QList<InputEvent>({{Type::DialDown, 1}}));
    CHECK(parser.parse(report(512, {{1, 0x03}, {4, 0x00}})) == QList<InputEvent>({{Type::DialUp, 1}}));
    // Touch tap at x=300, y=50; long press; drag 400 -> 200.
    InputEvent tap{Type::TouchShort};
    tap.x = 300; tap.y = 50;
    CHECK(parser.parse(report(512, {{1, 0x02}, {4, 1}, {6, 0x2c}, {7, 0x01}, {8, 0x32}})) == QList<InputEvent>({tap}));
    InputEvent hold{Type::TouchLong};
    hold.x = 799; hold.y = 99;
    CHECK(parser.parse(report(512, {{1, 0x02}, {4, 2}, {6, 0x1f}, {7, 0x03}, {8, 0x63}})) == QList<InputEvent>({hold}));
    InputEvent drag{Type::TouchDrag};
    drag.x = 400; drag.y = 40; drag.xOut = 200; drag.yOut = 45;
    CHECK(parser.parse(report(512, {{1, 0x02}, {4, 3}, {6, 0x90}, {7, 0x01}, {8, 40}, {10, 0xc8}, {12, 45}})) ==
          QList<InputEvent>({drag}));
    CHECK(parser.parse(report(512, {{1, 0x02}, {4, 9}})).isEmpty());
  }
  std::puts("STREAMDECK protocol test passed");
  return 0;
}
