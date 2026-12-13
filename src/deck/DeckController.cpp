#include "deck/DeckController.h"

#include <QSet>

#include <algorithm>

namespace fh::deck {

Controller::Controller(std::unique_ptr<Backend> backend, Hooks hooks, QObject *parent)
    : QObject(parent), m_backend(std::move(backend)), m_hooks(std::move(hooks))
{
  m_timer.setInterval(100);
  connect(&m_timer, &QTimer::timeout, this, &Controller::refresh);
  connect(m_backend.get(), &Backend::devicesEnumerated, this, &Controller::enumerated);
}

Controller::~Controller() { stop(); }

void Controller::apply(const Settings &settings)
{
  if (m_stopped) return;
  m_settings = settings;
  if (!settings.enabled) {
    if (m_searching) m_backend->stop();
    m_searching = false;
    closeAll();
    m_failures.clear();
    m_elgato = false;
    emit statusChanged();
    return;
  }
  for (auto &[path, slot] : m_slots) {
    release(*slot);
    slot->layout = settings.layout(slot->device->info().kind);
    slot->page = std::clamp(slot->page, 0, int(slot->layout.pages.size()) - 1);
    if (slot->ready) slot->device->setBrightness(settings.brightness);
  }
  if (!m_searching) m_backend->start();
  m_searching = true;
  refresh();
  emit statusChanged();
}

void Controller::stop()
{
  if (m_stopped) return;
  m_stopped = true;
  m_timer.stop();
  if (m_searching) m_backend->stop();
  closeAll();
}

QList<DeviceInfo> Controller::connected() const
{
  QList<DeviceInfo> r;
  for (const auto &[path, slot] : m_slots)
    if (slot->ready) r << slot->device->info();
  return r;
}

void Controller::enumerated(const QList<DeviceInfo> &devices, bool elgato)
{
  if (m_stopped || !m_settings.enabled) return;
  bool changed = elgato != m_elgato;
  m_elgato = elgato;
  QSet<QString> present;
  for (const auto &d : devices) {
    present.insert(d.path);
    if (m_slots.count(d.path)) continue;
    add(d);
    changed = true;
  }
  QStringList gone;
  for (const auto &[path, slot] : m_slots)
    if (!present.contains(path)) gone << path;
  for (const auto &path : gone) remove(path, false);
  changed = changed || !gone.isEmpty() || m_failures.removeIf([&](auto it) { return !present.contains(it.key()); }) > 0;
  if (changed) emit statusChanged();
}

void Controller::add(const DeviceInfo &info)
{
  auto slot = std::make_unique<Slot>(m_backend->createDevice(info));
  slot->layout = m_settings.layout(info.kind);
  Device *d = slot->device.get();
  const QString path = info.path;
  connect(d, &Device::opened, this, [this, path] {
    const auto it = m_slots.find(path);
    if (it == m_slots.end()) return;
    it->second->ready = true;
    it->second->parser.reset();
    m_failures.remove(path);
    it->second->device->setBrightness(m_settings.brightness);
    render(*it->second);
    m_timer.start();
    emit statusChanged();
  });
  connect(d, &Device::openFailed, this, [this, path, name = info.productName](const QString &detail) {
    m_failures.insert(path, QStringLiteral("%1: %2").arg(name, detail));
    removeLater(path);   // tried again with the next search
  });
  connect(d, &Device::inputReport, this, [this, path](const QByteArray &data) { report(path, data); });
  connect(d, &Device::disconnected, this, [this, path] { removeLater(path); });
  m_slots.emplace(path, std::move(slot));
  d->open();
}

// Never destroys a device inside its own signal.
void Controller::removeLater(const QString &path)
{
  QMetaObject::invokeMethod(this, [this, path] {
    remove(path, false);
    emit statusChanged();
  }, Qt::QueuedConnection);
}

void Controller::remove(const QString &path, bool resetDisplay)
{
  const auto it = m_slots.find(path);
  if (it == m_slots.end()) return;
  const auto slot = std::move(it->second);
  m_slots.erase(it);
  release(*slot);   // unplugged with a key held down: the camera must not go on moving
  slot->device->disconnect(this);
  slot->device->close(resetDisplay);
  if (m_slots.empty()) m_timer.stop();
}

void Controller::closeAll()
{
  while (!m_slots.empty()) remove(m_slots.begin()->first, true);
}

void Controller::release(Slot &slot)
{
  const auto held = std::exchange(slot.held, {});
  for (const QString &id : held) m_hooks.key(id, false);
}

void Controller::turnPage(Slot &slot, int delta)
{
  const int n = int(slot.layout.pages.size());
  if (n > 1) slot.page = (slot.page + delta + n) % n;
}

void Controller::report(const QString &path, const QByteArray &data)
{
  auto it = m_slots.find(path);
  if (it == m_slots.end() || !it->second->ready) return;
  Slot *slot = it->second.get();
  const ModelInfo &model = slot->device->model();
  for (const auto &e : slot->parser.parse(data)) {
    // An action may have changed the setup or removed the device.
    it = m_slots.find(path);
    if (it == m_slots.end() || it->second.get() != slot) return;
    using Type = InputEvent::Type;
    switch (e.type) {
    case Type::KeyDown: {
      if (e.index >= model.keyCount) {   // touch keys of the Neo
        turnPage(*slot, e.index == model.keyCount ? -1 : 1);
        break;
      }
      const QString id = slot->layout.pages[slot->page].value(e.index, noAction());
      if (id == QLatin1String("pageNext")) turnPage(*slot, 1);
      else if (id == QLatin1String("pagePrev")) turnPage(*slot, -1);
      else if (id != noAction()) {
        slot->held.insert(e.index, id);
        m_hooks.key(id, true);
      }
      break;
    }
    case Type::KeyUp:
      if (slot->held.contains(e.index)) m_hooks.key(slot->held.take(e.index), false);
      break;
    case Type::DialTurn:
      if (const QString id = slot->layout.dials.value(e.index, noAction()); id != noAction()) m_hooks.turn(id, e.delta);
      break;
    case Type::TouchDrag:
      if (std::abs(e.xOut - e.x) >= 60) turnPage(*slot, e.xOut > e.x ? -1 : 1);
      break;
    default: break;
    }
  }
  refresh();
}

KeyLook Controller::look(const QString &id, int page, int pages) const
{
  const bool next = id == QLatin1String("pageNext");
  if (next || id == QLatin1String("pagePrev")) {
    KeyLook l;
    l.title = QStringLiteral("PAGE");
    l.glyph = next ? Glyph::Right : Glyph::Left;
    l.detail = QStringLiteral("%1/%2").arg(page + 1).arg(pages);
    l.dim = pages <= 1;
    return l;
  }
  if (id == noAction()) {
    KeyLook l;
    l.background = Qt::black;
    return l;
  }
  return m_hooks.look(id);
}

void Controller::refresh()
{
  if (m_stopped) return;
  for (auto &[path, slot] : m_slots)
    if (slot->ready) render(*slot);
}

// Only what has changed is written.
void Controller::render(Slot &slot)
{
  const ModelInfo &m = slot.device->model();
  const QStringList &page = slot.layout.pages[slot.page];
  for (int key = 0; key < m.keyCount; ++key) {
    const QImage image = renderKey(look(page.value(key, noAction()), slot.page, int(slot.layout.pages.size())), m.keyPixels);
    if (slot.sentKeys.value(key) == image) continue;
    const QByteArray data = encodeKeyImage(m, image);
    if (data.isEmpty()) continue;
    slot.device->setKeyImage(key, data);
    slot.sentKeys.insert(key, image);
  }
  if (m.screenSize.isEmpty()) return;
  QImage screen;
  if (m.kind == ModelKind::Plus) {
    QList<DialLook> dials;
    for (const QString &id : slot.layout.dials) dials << (id == noAction() ? DialLook{} : m_hooks.dial(id));
    screen = renderTouchStrip(dials, m_hooks.screen(), m.screenSize);
  } else {
    screen = renderInfoScreen(m_hooks.screen(), m.screenSize);
  }
  if (screen == slot.sentScreen) return;
  const QByteArray data = encodeScreenImage(m, screen);
  if (data.isEmpty()) return;
  slot.device->setScreenImage(data, QRect(QPoint(0, 0), m.screenSize));
  slot.sentScreen = screen;
}

} // namespace fh::deck
