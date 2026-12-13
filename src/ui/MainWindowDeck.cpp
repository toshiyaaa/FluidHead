// The parts of the main window for quick positions and Stream Decks.
#include "ui/MainWindow.h"

#include "core/Lang.h"
#include "deck/DeckController.h"
#include "drivers/CameraDriver.h"
#include "ui/DeckDialog.h"
#include "ui/LivePanel.h"
#include "ui/QuickPanel.h"
#include "ui/Style.h"
#include "ui/Theme.h"

#include <QAction>
#include <QApplication>
#include <QEvent>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace fh {

// ---------------------------------------------------------------- quick positions

bool MainWindow::quickAllowed() const
{
    const auto st = m_exec->state();
    const CameraDriver *d = m_live->driver();
    return d && d->isOnline() && !m_calibrating && (st == Executor::State::Idle || st == Executor::State::Ready);
}

void MainWindow::refreshQuick()
{
    const CameraConfig *c = std::as_const(m_project).camera(m_drivers.key(m_live->driver()));
    const bool allowed = quickAllowed();
    m_live->quick()->refresh(c, cameraIndex(), m_live->driver(), allowed);
    if (!m_quickWindow->isVisible()) return;
    m_quickWindow->refresh(c, cameraIndex(), m_live->driver(), allowed);
    m_quickWindow->window()->setWindowTitle(L("Quick positions: %1", "クイックポジション：%1").arg(c ? c->name : QStringLiteral("—")));
}

void MainWindow::setUpQuick()
{
    auto *window = new QWidget(this, Qt::Window);
    window->setObjectName(QStringLiteral("quickWindow"));
    window->setWindowTitle(L("Quick positions", "クイックポジション"));
    auto *lay = new QVBoxLayout(window);
    m_quickWindow = new QuickPanel(kQuickPositions, 8, true, window);
    lay->addWidget(m_quickWindow);
    window->resize(760, 360);
    window->addActions({m_actStop, m_actQuick});
    window->installEventFilter(this);
    connect(m_actQuick, &QAction::triggered, window, [this, window](bool on) {
        window->setVisible(on);
        if (on) window->activateWindow();
        refreshQuick();
    });
    for (QuickPanel *p : {m_live->quick(), m_quickWindow}) {
        connect(p, &QuickPanel::goRequested, this, &MainWindow::goQuick);
        connect(p, &QuickPanel::storeRequested, this, &MainWindow::storeQuick);
        connect(p, &QuickPanel::renameRequested, this, &MainWindow::renameQuick);
        connect(p, &QuickPanel::clearRequested, this, &MainWindow::clearQuick);
    }
    connect(m_live->quick(), &QuickPanel::windowRequested, this, [this] {
        if (m_actQuick->isChecked()) m_quickWindow->window()->activateWindow();
        else m_actQuick->trigger();
    });
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &MainWindow::refreshQuick);
    timer->start(150);
}

bool MainWindow::eventFilter(QObject *o, QEvent *e)
{
    if (e->type() == QEvent::Close && o->objectName() == QLatin1String("quickWindow")) m_actQuick->setChecked(false);
    return QMainWindow::eventFilter(o, e);
}

void MainWindow::goQuick(int number)
{
    CameraDriver *d = m_live->driver();
    const CameraConfig *c = std::as_const(m_project).camera(m_drivers.key(d));
    const QuickPosition *q = c ? c->quickPosition(number) : nullptr;
    if (!q || !quickAllowed()) return;
    // No longer at the start or the end of a preset: the cameras have to go there again.
    if (m_exec->state() != Executor::State::Idle) m_exec->stop();
    if (!m_atEnd.isEmpty()) {
        m_atEnd.clear();
        updateRunButtons();
    }
    const auto level = [&](int ch) {
        const double part[] = {0.25, 0.5, 1.0};
        return std::max(1, int(std::lround(double(d->config().cal[ch].speeds.size()) * part[QuickPanel::speed()])));
    };
    d->gotoPanTilt(q->pan, q->tilt, level(Pan), level(Tilt));
    if (!d->config().unsupported[Zoom]) d->gotoZoomAt(q->zoom, level(Zoom));
    // With auto focus the camera looks after that itself.
    if (d->focusIsManual() && std::isfinite(q->focus) && !d->config().unsupported[Focus]) d->gotoFocus(q->focus);
}

void MainWindow::storeQuick(int number)
{
    CameraDriver *d = m_live->driver();
    CameraConfig *c = m_project.camera(m_drivers.key(d));
    if (!c || !quickAllowed()) return;
    if (!d->hasValue(Pan) || !d->hasValue(Tilt) || !d->hasValue(Zoom)) {
        log(L("%1 has not told its position yet", "%1 の位置がまだ届いていません").arg(c->name));
        return;
    }
    QuickPosition q;
    q.number = number;
    if (const QuickPosition *old = c->quickPosition(number)) q.name = old->name;
    q.pan = d->value(Pan);
    q.tilt = d->value(Tilt);
    q.zoom = d->value(Zoom);
    q.focus = d->hasValue(Focus) ? d->value(Focus) : std::numeric_limits<double>::quiet_NaN();
    c->setQuickPosition(q);
    setDirty();
    refreshQuick();
    log(L("%1: quick position %2 stored", "%1：クイックポジション %2 を記憶しました").arg(c->name).arg(number));
}

void MainWindow::renameQuick(int number)
{
    const QString id = m_drivers.key(m_live->driver());
    const CameraConfig *c = std::as_const(m_project).camera(id);
    const QuickPosition *q = c ? c->quickPosition(number) : nullptr;
    if (!q) return;
    bool ok = false;
    const QString name = QInputDialog::getText(m_quickWindow->isActiveWindow() ? m_quickWindow->window() : this, L("Quick position %1", "クイックポジション %1").arg(number),
                                               L("Name", "名前"), QLineEdit::Normal, q->name, &ok);
    CameraConfig *now = m_project.camera(id);
    q = now ? now->quickPosition(number) : nullptr;
    if (!ok || !q) return;
    QuickPosition n = *q;
    n.name = name.trimmed();
    now->setQuickPosition(n);
    setDirty();
    refreshQuick();
}

void MainWindow::clearQuick(int number)
{
    CameraConfig *c = m_project.camera(m_drivers.key(m_live->driver()));
    if (!c) return;
    c->clearQuickPosition(number);
    setDirty();
    refreshQuick();
}

// ---------------------------------------------------------------- Stream Deck

void MainWindow::setUpDeck()
{
    deck::Controller::Hooks h;
    h.look = [this](const QString &id) { return deckLook(id); };
    h.key = [this](const QString &id, bool down) { deckKey(id, down); };
    h.dial = [this](const QString &id) { return deckDial(id); };
    h.turn = [this](const QString &id, int steps) { deckTurn(id, steps); };
    h.screen = [this] {
        deck::ScreenLook s;
        s.state = m_stateLabel->text();
        s.time = m_remain->text();
        s.name = m_shotTitle->text();
        s.live = m_exec->state() == Executor::State::Running;
        return s;
    };
    m_deck = new deck::Controller(deck::createHidBackend(), h, this);
    m_deckStop = new QTimer(this);
    m_deckStop->setSingleShot(true);
    m_deckStop->setInterval(180);
    connect(m_deckStop, &QTimer::timeout, this, [this] { deckDrive({}); });
    connect(m_deck, &deck::Controller::statusChanged, this, [this] {
        QStringList now;
        for (const auto &d : m_deck->connected()) now << d.productName;
        if (now != m_deckNames)
            log(now.isEmpty() ? L("Stream Deck disconnected", "Stream Deck が外れました") : L("Stream Deck connected: %1", "Stream Deck がつながりました：%1").arg(now.join(QLatin1String(", "))));
        m_deckNames = now;
    });
    m_deck->apply(deck::Settings::load());
}

void MainWindow::showDeckSettings()
{
    DeckDialog dlg(m_deck, this);
    dlg.exec();
}

namespace {

bool isDrive(const QString &id)
{
    static const QStringList all = QStringLiteral("panLeft panRight tiltUp tiltDown zoomIn zoomOut focusNear focusFar").split(QLatin1Char(' '));
    return all.contains(id);
}

// "camera3" -> 3 for the prefix "camera"; 0 if it is something else.
int numberOf(const QString &id, const char *prefix)
{
    const QLatin1String p(prefix);
    return id.startsWith(p) ? id.mid(p.size()).toInt() : 0;
}

} // namespace

// Moves the camera on the right like its pad and sliders. An empty id stops what was started here.
void MainWindow::deckDrive(const QString &id, double amount)
{
    if (m_deckDriving != id && !m_deckDriving.isEmpty()) {
        m_live->pushPad(0, 0);
        m_live->pushZoom(0);
        m_live->pushFocus(0);
    }
    m_deckDriving = id;
    if (id == QLatin1String("panLeft")) m_live->pushPad(-amount, 0);
    else if (id == QLatin1String("panRight")) m_live->pushPad(amount, 0);
    else if (id == QLatin1String("tiltUp")) m_live->pushPad(0, amount);
    else if (id == QLatin1String("tiltDown")) m_live->pushPad(0, -amount);
    else if (id == QLatin1String("zoomIn")) m_live->pushZoom(int(100 * amount));
    else if (id == QLatin1String("zoomOut")) m_live->pushZoom(-int(100 * amount));
    else if (id == QLatin1String("focusFar")) m_live->pushFocus(int(100 * amount));
    else if (id == QLatin1String("focusNear")) m_live->pushFocus(-int(100 * amount));
}

void MainWindow::deckChoosePreset(int row)
{
    const auto st = m_exec->state();
    const bool busy = st != Executor::State::Idle && st != Executor::State::Ready;
    // Choosing another one would stop a running preset.
    if (!m_shotList->isEnabled() || busy || row < 0 || row >= m_shotList->count()) return;
    m_shotList->setCurrentRow(row);
}

void MainWindow::deckChooseCamera(int row)
{
    if (m_deckDriving.isEmpty() && row >= 0 && row < m_project.cameras.size()) showCamera(m_project.cameras[row].id);
}

int MainWindow::cameraIndex() const
{
    const QString id = m_drivers.key(m_live->driver());
    for (int i = 0; i < m_project.cameras.size(); ++i)
        if (m_project.cameras[i].id == id) return i;
    return -1;
}

void MainWindow::deckKey(const QString &id, bool down)
{
    if (isDrive(id)) {
        if (down && quickAllowed() && !QApplication::activeModalWidget()) {
            m_deckStop->stop();
            deckDrive(id, 0.6);
        } else if (!down && m_deckDriving == id) {
            deckDrive({});
        }
        return;
    }
    if (!down) return;
    if (id == QLatin1String("stop")) {  // always
        stopAll();
        return;
    }
    if (QApplication::activeModalWidget() || m_calibrating) return;
    CameraDriver *d = m_live->driver();
    const bool manual = quickAllowed();
    QuickPanel *quickPanel = m_live->quick();
    if (id == QLatin1String("go")) {
        if (m_showMode) go();
        else m_actTake->trigger();
    } else if (id == QLatin1String("cue")) {
        m_actCue->trigger();
    } else if (id == QLatin1String("reverse")) {
        m_actReverse->trigger();
    } else if (id == QLatin1String("reverseNext")) {
        m_actReverseNext->trigger();
    } else if (id == QLatin1String("runMode")) {
        m_actShow->trigger();
    } else if (id == QLatin1String("touch")) {
        m_actTouch->trigger();
    } else if (id == QLatin1String("presetPrev")) {
        deckChoosePreset(m_shotIndex - 1);
    } else if (id == QLatin1String("presetNext")) {
        deckChoosePreset(m_shotIndex + 1);
    } else if (const int preset = numberOf(id, "preset")) {
        deckChoosePreset(preset - 1);
    } else if (id == QLatin1String("cameraPrev")) {
        deckChooseCamera(cameraIndex() - 1);
    } else if (id == QLatin1String("cameraNext")) {
        deckChooseCamera(cameraIndex() + 1);
    } else if (const int camera = numberOf(id, "camera")) {
        deckChooseCamera(camera - 1);
    } else if (id == QLatin1String("quickStore")) {
        quickPanel->setArmed(!quickPanel->armed());
    } else if (const int quick = numberOf(id, "quick")) {
        if (quickPanel->armed()) {
            quickPanel->setArmed(false);
            storeQuick(quick);
        } else {
            goQuick(quick);
        }
    } else if (id == QLatin1String("addPoint")) {
        if (manual && !m_showMode) addKeyFromLive();
    } else if (d && manual) {
        if (id == QLatin1String("home")) d->gotoHome();
        else if (id == QLatin1String("af")) d->setFocusManual(false);
        else if (id == QLatin1String("mf")) d->setFocusManual(true);
        else if (id == QLatin1String("irisUp")) deckTurn(QStringLiteral("ch%1").arg(int(Iris)), 1);
        else if (id == QLatin1String("irisDown")) deckTurn(QStringLiteral("ch%1").arg(int(Iris)), -1);
    }
}

void MainWindow::deckTurn(const QString &id, int steps)
{
    if (!steps || QApplication::activeModalWidget() || m_calibrating) return;
    if (id == QLatin1String("preset")) {
        deckChoosePreset(std::clamp(m_shotIndex + steps, 0, std::max(0, int(m_project.shots.size()) - 1)));
        return;
    }
    if (id == QLatin1String("camera")) {
        deckChooseCamera(std::clamp(cameraIndex() + steps, 0, std::max(0, int(m_project.cameras.size()) - 1)));
        return;
    }
    CameraDriver *d = m_live->driver();
    if (!d || !d->isOnline() || !id.startsWith(QLatin1String("ch"))) return;
    const int ch = id.mid(2).toInt();
    if (ch < 0 || ch >= kChannelCount || d->config().unsupported[ch]) return;
    if (ch < Iris) {
        // The camera moves as long as the dial is being turned, faster with faster turns.
        if (!quickAllowed()) return;
        static const char *const ids[][2] = {{"panLeft", "panRight"}, {"tiltDown", "tiltUp"}, {"zoomOut", "zoomIn"}, {"focusNear", "focusFar"}};
        deckDrive(QString::fromLatin1(ids[ch][steps > 0]), std::clamp(0.25 + 0.15 * std::abs(steps), 0.25, 1.0));
        m_deckStop->start();
        return;
    }
    if (!quickAllowed() && !m_recording) return;
    // Quick turns add up although the camera has not told the new value yet.
    const double now = nowSec();
    if (m_deckChannel != ch || m_deckCamera != d || now - m_deckTurned > 1.5) {
        if (!d->hasValue(ch) && ch == Iris) return;
        m_deckValue = d->hasValue(ch) ? d->value(ch) : d->pointDefault(ch);
    }
    m_deckChannel = ch;
    m_deckCamera = d;
    m_deckTurned = now;
    const double step = ch == Iris ? 1.0 : channelStep(ch);
    m_deckValue = std::clamp(channelSnap(ch, m_deckValue + steps * step), d->pointMin(ch), d->pointMax(ch));
    d->setPoint(ch, m_deckValue);
    emit m_live->valueTouched(ch, m_deckValue);
}

deck::DialLook MainWindow::deckDial(const QString &id) const
{
    deck::DialLook l;
    if (id == QLatin1String("preset")) {
        l.name = L("Preset", "プリセット");
        l.value = m_shotIndex >= 0 ? QString::number(m_shotIndex + 1) : QStringLiteral("—");
    } else if (id == QLatin1String("camera")) {
        l.name = L("Camera", "カメラ");
        l.value = QString::number(cameraIndex() + 1);
    } else {
        const int ch = id.mid(2).toInt();
        const CameraDriver *d = m_live->driver();
        l.name = channelName(ch);
        l.color = channelColor(ch);
        l.value = d && d->hasValue(ch) ? QString::number(std::lround(d->value(ch))) : QStringLiteral("—");
    }
    return l;
}

deck::KeyLook MainWindow::deckLook(const QString &id) const
{
    using deck::Glyph;
    static const QColor red(0xC5, 0x22, 0x1F), green(0x13, 0x73, 0x33), teal(0x14, 0x85, 0x7A);
    const auto st = m_exec->state();
    const bool running = st == Executor::State::Running, backwards = m_exec->backwards();
    const bool manual = quickAllowed();
    deck::KeyLook l;
    const auto glyph = [&](Glyph g, const QString &title) {
        l.glyph = g;
        l.title = title;
    };
    if (id == QLatin1String("go")) {
        l.title = m_btnTake->text();
        if (running && !backwards) {
            l.background = red;
            l.detail = m_remain->text();
        } else if (st == Executor::State::Ready) {
            l.background = green;
        } else {
            l.border = teal;
        }
        l.dim = !m_btnTake->isEnabled();
    } else if (id == QLatin1String("cue")) {
        l.title = L("To start", "スタートへ");
        if (st == Executor::State::Ready) l.background = green;
        else if (st == Executor::State::Cueing && !backwards) l.border = QColor(0xFD, 0xD6, 0x63);
    } else if (id == QLatin1String("stop")) {
        l.title = L("STOP", "停止");
        l.foreground = QColor(0xFF, 0x8A, 0x80);
        l.border = red;
    } else if (id == QLatin1String("reverse") || id == QLatin1String("reverseNext")) {
        const bool next = id == QLatin1String("reverseNext");
        glyph(Glyph::Left, next ? L("Reverse next", "リバース ネクスト") : L("Reverse", "リバース"));
        l.dim = !(next ? m_actReverseNext : m_actReverse)->isEnabled();
        if (running && backwards && next == m_thenNext) {
            l.background = red;
            l.dim = false;
        }
    } else if (id == QLatin1String("runMode")) {
        l.title = L("Run mode", "実行 モード");
        if (m_showMode) l.background = teal;
    } else if (id == QLatin1String("touch")) {
        l.title = L("Touch", "さわって 動かす");
        if (m_touchMode) l.background = teal;
    } else if (id == QLatin1String("presetPrev") || id == QLatin1String("presetNext")) {
        const bool next = id == QLatin1String("presetNext");
        const int i = m_shotIndex + (next ? 1 : -1);
        glyph(next ? Glyph::Down : Glyph::Up, L("Preset", "プリセット"));
        l.dim = i < 0 || i >= m_project.shots.size();
        l.detail = l.dim ? QStringLiteral("—") : m_project.shots[i].name;
    } else if (const int preset = numberOf(id, "preset")) {
        l.top = L("PRESET", "プリセット");
        l.title = QString::number(preset);
        l.dim = preset > m_project.shots.size();
        if (!l.dim) l.detail = m_project.shots[preset - 1].name;
        if (preset - 1 == m_shotIndex) l.background = teal;
    } else if (id == QLatin1String("cameraPrev") || id == QLatin1String("cameraNext")) {
        const bool next = id == QLatin1String("cameraNext");
        const int i = cameraIndex() + (next ? 1 : -1);
        glyph(next ? Glyph::Right : Glyph::Left, L("Camera", "カメラ"));
        l.dim = i < 0 || i >= m_project.cameras.size();
        l.detail = l.dim ? QStringLiteral("—") : m_project.cameras[i].name;
    } else if (const int camera = numberOf(id, "camera")) {
        l.top = L("CAMERA", "カメラ");
        l.title = QString::number(camera);
        l.dim = camera > m_project.cameras.size();
        if (!l.dim) {
            const CameraDriver *d = m_drivers.value(m_project.cameras[camera - 1].id);
            l.detail = m_project.cameras[camera - 1].name;
            if (!d || !d->isOnline()) l.border = red;
        }
        if (camera - 1 == cameraIndex()) l.background = teal;
    } else if (id == QLatin1String("quickStore")) {
        l.title = L("Store", "記憶");
        l.dim = !manual;
        if (m_live->quick()->armed()) l.background = red;
    } else if (const int number = numberOf(id, "quick")) {
        const CameraDriver *d = m_live->driver();
        const CameraConfig *c = m_project.camera(m_drivers.key(m_live->driver()));
        const QuickPosition *q = c ? c->quickPosition(number) : nullptr;
        l.top = L("QUICK", "クイック");
        l.title = QString::number(number);
        l.detail = q ? q->name : QString();
        l.dim = !q || !manual;
        if (q && d && d->isOnline() && isAt(*q, *d)) l.background = teal;
        if (m_live->quick()->armed()) {
            l.border = red;
            l.dim = false;
        }
    } else if (isDrive(id)) {
        if (id.startsWith(QLatin1String("zoom"))) {
            l.top = channelName(Zoom);
            l.title = id == QLatin1String("zoomIn") ? QStringLiteral("＋") : QStringLiteral("－");
        } else if (id.startsWith(QLatin1String("focus"))) {
            l.top = channelName(Focus);
            l.title = id == QLatin1String("focusNear") ? L("Near", "近く") : L("Far", "遠く");
        } else if (id.startsWith(QLatin1String("pan"))) {
            glyph(id == QLatin1String("panLeft") ? Glyph::Left : Glyph::Right, channelName(Pan));
        } else {
            glyph(id == QLatin1String("tiltUp") ? Glyph::Up : Glyph::Down, channelName(Tilt));
        }
        l.dim = !manual;
        if (m_deckDriving == id) l.background = teal;
    } else if (id == QLatin1String("irisUp") || id == QLatin1String("irisDown")) {
        const CameraDriver *d = m_live->driver();
        l.top = channelName(Iris);
        l.title = id == QLatin1String("irisUp") ? QStringLiteral("＋1") : QStringLiteral("－1");
        l.detail = d && d->hasValue(Iris) ? QString::number(std::lround(d->value(Iris))) : QString();
        l.dim = !manual;
    } else if (id == QLatin1String("home")) {
        l.title = L("Home", "ホーム");
        l.dim = !manual;
    } else if (id == QLatin1String("af") || id == QLatin1String("mf")) {
        l.title = id.toUpper();
        l.dim = !manual;
    } else if (id == QLatin1String("addPoint")) {
        l.title = L("Add point", "点を 追加");
        l.dim = !manual || m_showMode;
    }
    return l;
}

} // namespace fh
