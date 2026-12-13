#include "deck/DeckProtocol.h"

#include <algorithm>

namespace fh::deck {
namespace {
constexpr char kReportImage = 0x02;

const ModelInfo kModels[] = {
    // Mini / Mini MK.2: 80 px BMP, rotated 90 degrees then flipped top-bottom.
    {ModelKind::Mini, "mini", "Stream Deck Mini", Protocol::Mini, 6, 3, 2, 80,
     ImageFormat::Bmp, false, true, 90, 1024, 16, 17, 1, 1 + 6, 0, 0, {}, false},
    // Neo: 96 px JPEG flipped both ways, two touch keys, 248x58 info screen.
    {ModelKind::Neo, "neo", "Stream Deck Neo", Protocol::V2, 8, 4, 2, 96,
     ImageFormat::Jpeg, true, true, 0, 1024, 8, 32, 4, 4 + 8 + 2, 2, 0, {248, 58}, true},
    // Original v2 / MK.2: 72 px JPEG flipped both ways.
    {ModelKind::Mk2, "mk2", "Stream Deck MK.2", Protocol::V2, 15, 5, 3, 72,
     ImageFormat::Jpeg, true, true, 0, 1024, 8, 32, 4, 4 + 15, 0, 0, {}, false},
    // XL: 96 px JPEG flipped both ways.
    {ModelKind::Xl, "xl", "Stream Deck XL", Protocol::V2, 32, 8, 4, 96,
     ImageFormat::Jpeg, true, true, 0, 1024, 8, 32, 4, 4 + 32, 0, 0, {}, false},
    // Plus: 120 px JPEG unflipped, four dials, 800x100 touch strip.
    {ModelKind::Plus, "plus", "Stream Deck +", Protocol::V2, 8, 4, 2, 120,
     ImageFormat::Jpeg, false, false, 0, 1024, 8, 32, 4, 14, 0, 4, {800, 100}, false},
};

void putLe16(QByteArray &report, int offset, int value) {
  report[offset] = char(value & 0xff);
  report[offset + 1] = char((value >> 8) & 0xff);
}

int u8(const QByteArray &report, int offset) {
  return offset < report.size() ? static_cast<unsigned char>(report.at(offset)) : 0;
}
} // namespace

const QList<ModelKind> &allModels() {
  static const QList<ModelKind> models{ModelKind::Mini, ModelKind::Neo, ModelKind::Mk2,
                                       ModelKind::Xl, ModelKind::Plus};
  return models;
}

const ModelInfo &modelInfo(ModelKind kind) {
  for (const auto &model : kModels)
    if (model.kind == kind) return model;
  return kModels[0];
}

std::optional<ModelKind> modelFromId(const QString &id) {
  for (const auto &model : kModels)
    if (id == QLatin1StringView(model.id)) return model.kind;
  return std::nullopt;
}

const QList<ProductInfo> &products() {
  // ProductIDs.py / DeviceManager.py. The original (v1, 0x0060), Pedal,
  // Studio and Plus XL use other protocols or have no keys and are not listed.
  static const QList<ProductInfo> table{
      {0x0063, ModelKind::Mini, "Stream Deck Mini"},
      {0x0090, ModelKind::Mini, "Stream Deck Mini MK.2"},
      {0x00b3, ModelKind::Mini, "Stream Deck Mini (Discord)"},
      {0x00b8, ModelKind::Mini, "Stream Deck Mini MK.2 Module"},
      {0x009a, ModelKind::Neo, "Stream Deck Neo"},
      {0x006d, ModelKind::Mk2, "Stream Deck Original v2"},
      {0x0080, ModelKind::Mk2, "Stream Deck MK.2"},
      {0x00a5, ModelKind::Mk2, "Stream Deck MK.2 (Scissor)"},
      {0x00b9, ModelKind::Mk2, "Stream Deck MK.2 v2 / Module"},
      {0x006c, ModelKind::Xl, "Stream Deck XL"},
      {0x008f, ModelKind::Xl, "Stream Deck XL v2"},
      {0x00ba, ModelKind::Xl, "Stream Deck XL v2 Module"},
      {0x0084, ModelKind::Plus, "Stream Deck +"},
  };
  return table;
}

std::optional<ProductInfo> productFor(quint16 vendorId, quint16 productId) {
  if (vendorId != kElgatoVendorId) return std::nullopt;
  for (const auto &product : products())
    if (product.productId == productId) return product;
  return std::nullopt;
}

QList<QByteArray> keyImageReports(const ModelInfo &model, int key, const QByteArray &image) {
  QList<QByteArray> reports;
  if (key < 0 || key >= model.keyCount || image.isEmpty()) return reports;
  const int payloadLength = model.imageReportLength - model.imageHeaderLength;
  int page = 0;
  for (qsizetype sent = 0; sent < image.size(); sent += payloadLength, ++page) {
    const int length = int(std::min<qsizetype>(payloadLength, image.size() - sent));
    const bool last = sent + length >= image.size();
    QByteArray report(model.imageReportLength, '\0');
    report[0] = kReportImage;
    if (model.protocol == Protocol::Mini) {
      // 02 01 page 00 last key+1, zero padded to 16 bytes.
      report[1] = 0x01;
      report[2] = char(page & 0xff);
      report[3] = 0;
      report[4] = last ? 1 : 0;
      report[5] = char(key + 1);
    } else {
      // 02 07 key last lenLE pageLE.
      report[1] = 0x07;
      report[2] = char(key);
      report[3] = last ? 1 : 0;
      putLe16(report, 4, length);
      putLe16(report, 6, page);
    }
    std::copy_n(image.constData() + sent, length, report.data() + model.imageHeaderLength);
    reports.append(report);
  }
  return reports;
}

QList<QByteArray> screenImageReports(const ModelInfo &model, const QByteArray &image,
                                     const QRect &area) {
  QList<QByteArray> reports;
  if (model.screenSize.isEmpty() || image.isEmpty()) return reports;
  const bool plus = model.kind == ModelKind::Plus;
  // Plus touch strip reports have a 16-byte header; Neo uses the key layout.
  const int header = plus ? 16 : 8;
  const int payloadLength = model.imageReportLength - header;
  const QRect target = area.isValid() ? area : QRect(QPoint(0, 0), model.screenSize);
  int page = 0;
  for (qsizetype sent = 0; sent < image.size(); sent += payloadLength, ++page) {
    const int length = int(std::min<qsizetype>(payloadLength, image.size() - sent));
    const bool last = sent + length >= image.size();
    QByteArray report(model.imageReportLength, '\0');
    report[0] = kReportImage;
    if (plus) {
      // 02 0C xLE yLE wLE hLE last pageLE lenLE 00
      report[1] = 0x0c;
      putLe16(report, 2, target.x());
      putLe16(report, 4, target.y());
      putLe16(report, 6, target.width());
      putLe16(report, 8, target.height());
      report[10] = last ? 1 : 0;
      putLe16(report, 11, page);
      putLe16(report, 13, length);
      report[15] = 0;
    } else {
      // 02 0B 00 last lenLE pageLE
      report[1] = 0x0b;
      report[2] = 0;
      report[3] = last ? 1 : 0;
      putLe16(report, 4, length);
      putLe16(report, 6, page);
    }
    std::copy_n(image.constData() + sent, length, report.data() + header);
    reports.append(report);
  }
  return reports;
}

QByteArray keyStreamResetReport(const ModelInfo &model) {
  QByteArray report(model.imageReportLength, '\0');
  report[0] = kReportImage;
  return report;
}

QByteArray brightnessFeatureReport(const ModelInfo &model, int percent) {
  const char value = char(std::clamp(percent, 0, 100));
  QByteArray report(model.featureReportLength, '\0');
  if (model.protocol == Protocol::Mini) {
    const char bytes[] = {0x05, 0x55, '\xaa', '\xd1', 0x01, value};
    std::copy(std::begin(bytes), std::end(bytes), report.begin());
  } else {
    report[0] = 0x03;
    report[1] = 0x08;
    report[2] = value;
  }
  return report;
}

QByteArray resetFeatureReport(const ModelInfo &model) {
  QByteArray report(model.featureReportLength, '\0');
  if (model.protocol == Protocol::Mini) {
    report[0] = 0x0b;
    report[1] = 0x63;
  } else {
    report[0] = 0x03;
    report[1] = 0x02;
  }
  return report;
}

InputParser::InputParser(const ModelInfo &model) : model_(&model) { reset(); }

void InputParser::reset() {
  keys_ = QList<bool>(model_->keyCount + model_->touchKeyCount, false);
  dials_ = QList<bool>(model_->dialCount, false);
}

QList<InputEvent> InputParser::parse(const QByteArray &report) {
  QList<InputEvent> events;
  if (report.isEmpty() || report.at(0) != 0x01) return events;
  using Type = InputEvent::Type;
  const auto keyStates = [&](int offset, int count) {
    if (report.size() < offset + count) return;
    for (int index = 0; index < count && index < keys_.size(); ++index) {
      const bool down = report.at(offset + index) != 0;
      if (down == keys_[index]) continue;
      keys_[index] = down;
      events.append({down ? Type::KeyDown : Type::KeyUp, index});
    }
  };
  if (model_->kind != ModelKind::Plus) {
    keyStates(model_->keyStateOffset, model_->keyCount + model_->touchKeyCount);
    return events;
  }
  // Plus: byte 1 is the event type. 0x00 keys, 0x02 touch strip, 0x03 dials.
  switch (u8(report, 1)) {
  case 0x00:
    keyStates(4, model_->keyCount);
    break;
  case 0x02: {
    const int kind = u8(report, 4);
    if (kind < 1 || kind > 3) break;
    InputEvent event;
    event.type = kind == 1 ? Type::TouchShort : kind == 2 ? Type::TouchLong : Type::TouchDrag;
    event.x = u8(report, 6) | (u8(report, 7) << 8);
    event.y = u8(report, 8) | (u8(report, 9) << 8);
    if (event.type == Type::TouchDrag) {
      event.xOut = u8(report, 10) | (u8(report, 11) << 8);
      event.yOut = u8(report, 12) | (u8(report, 13) << 8);
    }
    events.append(event);
    break;
  }
  case 0x03: {
    const int kind = u8(report, 4);
    for (int dial = 0; dial < model_->dialCount; ++dial) {
      const int value = u8(report, 5 + dial);
      if (kind == 0x01) {
        // Signed 8-bit detent count: 0x01 = +1, 0xFF = -1.
        if (value) events.append({Type::DialTurn, dial, value < 0x80 ? value : value - 0x100});
      } else if (kind == 0x00) {
        const bool down = value != 0;
        if (down == dials_[dial]) continue;
        dials_[dial] = down;
        events.append({down ? Type::DialDown : Type::DialUp, dial});
      }
    }
    break;
  }
  default:
    break;
  }
  return events;
}

QString describe(const InputEvent &event) {
  using Type = InputEvent::Type;
  switch (event.type) {
  case Type::KeyDown: return QStringLiteral("key %1 down").arg(event.index);
  case Type::KeyUp: return QStringLiteral("key %1 up").arg(event.index);
  case Type::DialTurn: return QStringLiteral("dial %1 turn %2").arg(event.index).arg(event.delta);
  case Type::DialDown: return QStringLiteral("dial %1 down").arg(event.index);
  case Type::DialUp: return QStringLiteral("dial %1 up").arg(event.index);
  case Type::TouchShort: return QStringLiteral("touch short x=%1 y=%2").arg(event.x).arg(event.y);
  case Type::TouchLong: return QStringLiteral("touch long x=%1 y=%2").arg(event.x).arg(event.y);
  case Type::TouchDrag:
    return QStringLiteral("touch drag %1,%2 -> %3,%4").arg(event.x).arg(event.y).arg(event.xOut).arg(event.yOut);
  }
  return {};
}

} // namespace fh::deck
