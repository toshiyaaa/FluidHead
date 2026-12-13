#pragma once

// Stream Deck device access behind an interface, so the
// controller can be tested with a fake device. The Windows HID backend is
// in DeckHid.cpp.

#include "deck/DeckProtocol.h"

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QRect>
#include <QString>

#include <memory>

namespace fh::deck {

struct DeviceInfo {
  QString path;      // unique while plugged in
  quint16 vendorId = 0;
  quint16 productId = 0;
  ModelKind kind = ModelKind::Mini;
  QString productName;
  bool operator==(const DeviceInfo &) const = default;
};

// Lives on the GUI thread. All calls return immediately; I/O happens on the
// implementation's own threads. Signals are delivered on the GUI thread.
class Device : public QObject {
  Q_OBJECT
public:
  explicit Device(const DeviceInfo &info, QObject *parent = nullptr)
      : QObject(parent), info_(info) {}
  const DeviceInfo &info() const { return info_; }
  const ModelInfo &model() const { return modelInfo(info_.kind); }

  virtual void open() = 0;
  virtual void setBrightness(int percent) = 0;
  // Replaces any image for the key still waiting to be written.
  virtual void setKeyImage(int key, const QByteArray &encoded) = 0;
  virtual void setScreenImage(const QByteArray &encoded, const QRect &area) = 0;
  // Optionally resets the display, then stops I/O. Bounded; safe to repeat.
  virtual void close(bool resetDisplay) = 0;

signals:
  void opened();
  void openFailed(const QString &detail);
  void inputReport(const QByteArray &report);
  void disconnected(const QString &detail);

private:
  DeviceInfo info_;
};

// Enumerates devices periodically off the GUI thread.
class Backend : public QObject {
  Q_OBJECT
public:
  using QObject::QObject;
  virtual void start() = 0;
  virtual void stop() = 0;
  virtual std::unique_ptr<Device> createDevice(const DeviceInfo &info) = 0;

signals:
  // elgatoSoftwareRunning: StreamDeck.exe is running and may fight over keys.
  void devicesEnumerated(const QList<fh::deck::DeviceInfo> &devices,
                         bool elgatoSoftwareRunning);
};

std::unique_ptr<Backend> createHidBackend();
// The Elgato Stream Deck application (StreamDeck.exe) is running.
bool elgatoSoftwareRunning();

} // namespace fh::deck
