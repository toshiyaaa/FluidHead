#pragma once
// Drives the connected Stream Decks over USB, without Elgato's software: finds them, draws the keys,
// and turns presses into actions. What an action does and how its key looks comes from the hooks.
#include "deck/DeckDevice.h"
#include "deck/DeckRender.h"
#include "deck/DeckSettings.h"

#include <QHash>
#include <QObject>
#include <QTimer>

#include <functional>
#include <map>
#include <memory>

namespace fh::deck {

class Controller : public QObject {
  Q_OBJECT
public:
  struct Hooks {
    std::function<KeyLook(const QString &id)> look;
    std::function<void(const QString &id, bool down)> key;   // every press is followed by a release
    std::function<DialLook(const QString &id)> dial;
    std::function<void(const QString &id, int steps)> turn;
    std::function<ScreenLook()> screen;
  };
  Controller(std::unique_ptr<Backend> backend, Hooks hooks, QObject *parent = nullptr);
  ~Controller() override;

  void apply(const Settings &settings);
  void stop();                   // blanks the decks and ends all I/O, for good
  QList<DeviceInfo> connected() const;
  QStringList failures() const { return m_failures.values(); }
  bool elgatoRunning() const { return m_elgato; }
  KeyLook look(const QString &id, int page, int pages) const;

signals:
  void statusChanged();

private:
  struct Slot {
    explicit Slot(std::unique_ptr<Device> d) : device(std::move(d)), parser(device->model()) {}
    std::unique_ptr<Device> device;
    InputParser parser;
    Layout layout;
    int page = 0;
    bool ready = false;
    QHash<int, QString> held;    // key -> action pressed with it
    QHash<int, QImage> sentKeys;
    QImage sentScreen;
  };
  void enumerated(const QList<DeviceInfo> &devices, bool elgato);
  void add(const DeviceInfo &info);
  void remove(const QString &path, bool resetDisplay);
  void removeLater(const QString &path);
  void closeAll();
  void report(const QString &path, const QByteArray &data);
  void release(Slot &slot);
  void turnPage(Slot &slot, int delta);
  void refresh();
  void render(Slot &slot);

  std::unique_ptr<Backend> m_backend;
  Hooks m_hooks;
  Settings m_settings;
  bool m_searching = false, m_stopped = false, m_elgato = false;
  std::map<QString, std::unique_ptr<Slot>> m_slots;
  QHash<QString, QString> m_failures;
  QTimer m_timer;
};

} // namespace fh::deck
