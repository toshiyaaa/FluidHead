#include "deck/DeckSettings.h"

#include "core/Lang.h"
#include "core/Types.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSettings>

#include <algorithm>

namespace fh::deck {

const QString &noAction()
{
  static const QString none = QStringLiteral("none");
  return none;
}

QList<Action> keyActions()
{
  QList<Action> r;
  QString group;
  const auto add = [&](const char *id, const QString &name) { r << Action{QString::fromLatin1(id), group, name}; };
  const auto numbered = [&](const char *id, int count, const QString &name) {
    for (int n = 1; n <= count; ++n) r << Action{QString::fromLatin1(id) + QString::number(n), group, name.arg(n)};
  };
  group = L("Run", "実行");
  add("go", L("Run / next step of run mode", "実行／実行モードの次の操作"));
  add("cue", L("Go to start", "スタート位置へ"));
  add("stop", L("Stop all cameras", "すべて停止"));
  add("reverse", L("Reverse", "リバース"));
  add("reverseNext", L("Reverse next", "リバースネクスト"));
  add("runMode", L("Preset run mode on / off", "プリセット実行モードの入／切"));
  add("touch", L("Touch to move on / off", "さわって動かすの入／切"));
  group = L("Presets", "プリセット");
  add("presetPrev", L("Previous preset", "前のプリセット"));
  add("presetNext", L("Next preset", "次のプリセット"));
  numbered("preset", 32, L("Choose preset %1", "プリセット %1 を選ぶ"));
  group = L("Cameras", "カメラ");
  add("cameraPrev", L("Previous camera", "前のカメラ"));
  add("cameraNext", L("Next camera", "次のカメラ"));
  numbered("camera", 8, L("Choose camera %1", "カメラ %1 を選ぶ"));
  group = L("Quick positions", "クイックポジション");
  add("quickStore", L("Store (then press a number)", "記憶（続けて番号を押す）"));
  numbered("quick", 40, L("Quick position %1", "クイックポジション %1"));
  group = L("Move the camera (hold)", "カメラを動かす（押している間）");
  add("panLeft", L("Pan left", "左へパン"));
  add("panRight", L("Pan right", "右へパン"));
  add("tiltUp", L("Tilt up", "上へチルト"));
  add("tiltDown", L("Tilt down", "下へチルト"));
  add("zoomIn", L("Zoom in", "ズームイン"));
  add("zoomOut", L("Zoom out", "ズームアウト"));
  add("focusNear", L("Focus near", "フォーカスを近くへ"));
  add("focusFar", L("Focus far", "フォーカスを遠くへ"));
  group = L("Camera functions", "カメラの機能");
  add("home", L("Home position", "ホームに戻る"));
  add("af", L("Auto focus", "オートフォーカス"));
  add("mf", L("Manual focus", "マニュアルフォーカス"));
  add("irisUp", L("Iris +1", "アイリス ＋1"));
  add("irisDown", L("Iris −1", "アイリス −1"));
  add("addPoint", L("Add current position as a point", "今の位置を点として追加"));
  group = L("Pages", "ページ");
  add("pagePrev", L("Previous page", "前のページ"));
  add("pageNext", L("Next page", "次のページ"));
  return r;
}

QList<Action> dialActions()
{
  QList<Action> r{{noAction(), {}, L("Nothing", "なし")}};
  for (int ch = 0; ch < kChannelCount; ++ch) r << Action{QStringLiteral("ch%1").arg(ch), {}, channelName(ch)};
  r << Action{QStringLiteral("preset"), {}, L("Choose the preset", "プリセットを選ぶ")};
  r << Action{QStringLiteral("camera"), {}, L("Choose the camera", "カメラを選ぶ")};
  return r;
}

QString actionName(const QString &id)
{
  for (const auto &a : keyActions())
    if (a.id == id) return a.name;
  return L("Nothing", "なし");
}

Layout defaultLayout(ModelKind kind)
{
  const auto page = [](const char *ids) { return QString::fromLatin1(ids).split(QLatin1Char(' ')); };
  Layout l;
  switch (kind) {
  case ModelKind::Mini:
    l.pages = {page("presetPrev presetNext cue go stop pageNext"), page("quick1 quick2 quick3 quick4 quick5 pageNext"),
               page("cameraPrev tiltUp cameraNext panLeft tiltDown panRight")};
    l.pages[2][0] = QStringLiteral("pageNext");
    break;
  case ModelKind::Neo:     // pages: the two touch keys
  case ModelKind::Plus:    // pages: a swipe on the strip
    l.pages = {page("presetPrev presetNext cue go cameraPrev cameraNext reverse stop"), page("quick1 quick2 quick3 quick4 quick5 quick6 quick7 quick8"),
               page("zoomOut tiltUp zoomIn cameraNext panLeft tiltDown panRight stop")};
    if (kind == ModelKind::Plus) l.dials = page("ch0 ch1 ch2 ch3");
    break;
  case ModelKind::Mk2:
    l.pages = {page("presetPrev presetNext cue go stop camera1 camera2 camera3 reverse pageNext quick1 quick2 quick3 quick4 quick5"),
               page("zoomOut tiltUp zoomIn irisUp stop panLeft tiltDown panRight irisDown pageNext quick6 quick7 quick8 quick9 quick10")};
    break;
  case ModelKind::Xl:
    l.pages = {page("presetPrev presetNext cue go stop reverse reverseNext runMode "
                    "camera1 camera2 camera3 camera4 zoomOut tiltUp zoomIn home "
                    "quick1 quick2 quick3 quick4 panLeft tiltDown panRight quickStore "
                    "quick5 quick6 quick7 quick8 quick9 quick10 irisDown irisUp")};
    break;
  }
  return l;
}

QByteArray Settings::toJson() const
{
  QJsonObject all;
  for (auto it = layouts.cbegin(); it != layouts.cend(); ++it) {
    QJsonArray pages;
    for (const auto &p : it->pages) pages.append(QJsonArray::fromStringList(p));
    all.insert(QString::fromLatin1(modelInfo(ModelKind(it.key())).id), QJsonObject{{"pages", pages}, {"dials", QJsonArray::fromStringList(it->dials)}});
  }
  return QJsonDocument(QJsonObject{{"enabled", enabled}, {"brightness", brightness}, {"layouts", all}}).toJson(QJsonDocument::Compact);
}

Settings Settings::fromJson(const QByteArray &json)
{
  Settings s;
  const QJsonObject o = QJsonDocument::fromJson(json).object();
  s.enabled = o.value("enabled").toBool();
  s.brightness = std::clamp(o.value("brightness").toInt(70), 5, 100);
  QSet<QString> keys, dials;
  for (const auto &a : keyActions()) keys.insert(a.id);
  for (const auto &a : dialActions()) dials.insert(a.id);
  const auto list = [](const QJsonValue &v, int count, const QSet<QString> &known) {
    QStringList r;
    const QJsonArray a = v.toArray();
    for (int i = 0; i < count; ++i) r << (known.contains(a.at(i).toString()) ? a.at(i).toString() : noAction());
    return r;
  };
  const QJsonObject all = o.value("layouts").toObject();
  for (auto it = all.begin(); it != all.end(); ++it) {
    const auto kind = modelFromId(it.key());
    const QJsonArray pages = it->toObject().value("pages").toArray();
    if (!kind || pages.isEmpty()) continue;
    const ModelInfo &m = modelInfo(*kind);
    Layout l;
    for (int i = 0; i < pages.size() && i < kMaxPages; ++i) l.pages << list(pages.at(i), m.keyCount, keys);
    l.dials = list(it->toObject().value("dials"), m.dialCount, dials);
    s.layouts.insert(int(*kind), l);
  }
  return s;
}

Settings Settings::load() { return fromJson(QSettings().value(QStringLiteral("streamDeck")).toByteArray()); }
void Settings::save() const { QSettings().setValue(QStringLiteral("streamDeck"), toJson()); }

} // namespace fh::deck
