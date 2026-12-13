#pragma once
// What the keys and dials do, and the saved setup of every Stream Deck model (per PC, not per project).
#include "deck/DeckProtocol.h"

#include <QHash>
#include <QStringList>

namespace fh::deck {

struct Action {
  QString id, group, name;
};
const QString &noAction();
QList<Action> keyActions();     // in the current language, grouped
QList<Action> dialActions();
QString actionName(const QString &id);

struct Layout {
  QList<QStringList> pages;     // an action per key
  QStringList dials;
  bool operator==(const Layout &) const = default;
};
Layout defaultLayout(ModelKind kind);

struct Settings {
  bool enabled = false;
  int brightness = 70;
  QHash<int, Layout> layouts;   // by ModelKind; a missing one is the default
  Layout layout(ModelKind kind) const { return layouts.value(int(kind), defaultLayout(kind)); }

  QByteArray toJson() const;
  static Settings fromJson(const QByteArray &json);   // anything unknown becomes an empty key
  static Settings load();
  void save() const;
};
constexpr int kMaxPages = 10;

} // namespace fh::deck
