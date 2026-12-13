// Operates the real main window with virtual cameras, off screen. Finds crashes that only show
// after a sequence of actions; build with -DFLUIDHEAD_ASAN=ON to catch every bad memory access.
//   fluidhead_ui_tests <demo.fluidhead> [steps of the random test] [seed]
//   fluidhead_ui_tests <project> images <folder> <en|ja>   pictures of the window for the manual
//   fluidhead_ui_tests <project> real      one real camera: home, then runs the preset 3 times
//   fluidhead_ui_tests <project> touch     one real camera: touches the timeline, then runs all presets in preset run mode
#include "ui/LivePanel.h"
#include "ui/CurveEditor.h"
#include "ui/FramingView.h"
#include "ui/FramingWindow.h"
#include "ui/HistoryDialog.h"
#include "core/Lang.h"
#include "deck/DeckController.h"
#include "drivers/CameraDriver.h"
#include "ui/QuickPanel.h"
#include "ui/CameraDialog.h"
#include "ui/DeckDialog.h"
#include "ui/MainWindow.h"
#include "ui/Theme.h"
#include "ui/TimelineWidget.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QMenu>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScrollBar>
#include <QSpinBox>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>

#include <array>
#include <cstdio>
#include <functional>

namespace {

int g_failures = 0;

void check(bool ok, const char *what)
{
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    std::fflush(stdout);
    if (!ok) ++g_failures;
}

void say(const QString &s)
{
    std::printf("%s\n", qPrintable(s));
    std::fflush(stdout);
}

QPushButton *button(QWidget &w, const QString &text, int nth = 0)
{
    for (auto *b : w.findChildren<QPushButton *>())
        if (b->text() == text && nth-- == 0) return b;
    return nullptr;
}

void click(QWidget &w, const QString &text, int nth = 0)
{
    auto *b = button(w, text, nth);
    if (!b) return check(false, qPrintable(QStringLiteral("button ") + text));
    b->click();
}

// Answers whatever dialog or menu is open. Cameras stay virtual: this must never reach a real one.
void answerDialog(bool accept)
{
    if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
        const auto acts = menu->actions();
        if (accept && !acts.isEmpty() && acts.first()->isEnabled()) menu->setActiveAction(acts.first());
        if (accept && menu->activeAction()) QTest::keyClick(menu, Qt::Key_Return);
        else menu->close();
        return;
    }
    if (auto *popup = QApplication::activePopupWidget()) {  // the list of a combo box
        popup->close();
        return;
    }
    QWidget *m = QApplication::activeModalWidget();
    if (!m) return;
    if (auto *box = qobject_cast<QMessageBox *>(m)) {
        QAbstractButton *b = accept ? box->button(QMessageBox::Yes) : box->button(QMessageBox::No);
        if (!b) b = box->button(QMessageBox::Discard);
        if (!b) b = box->button(QMessageBox::Ok);
        if (b) b->click();
        else box->reject();
        return;
    }
    if (m->inherits("QProgressDialog")) {
        if (!accept)
            if (auto *b = m->findChild<QPushButton *>()) b->click();
        return;
    }
    if (auto *dlg = qobject_cast<QDialog *>(m)) {
        if (m->inherits("fh::CameraDialog") && accept) {
            auto *protocol = m->findChild<QComboBox *>();
            protocol->setCurrentIndex(protocol->count() - 1);  // simulator
            dlg->accept();
        } else {
            dlg->reject();
        }
    }
}

void clickAndAccept(QWidget &w, const QString &text, int nth = 0)
{
    QTimer::singleShot(200, [] { answerDialog(true); });
    click(w, text, nth);
}

void use(QWidget &w, int ms)
{
    // Paints and moves the mouse over everything, as a user would.
    const double end = double(ms);
    for (double t = 0; t < end; t += 50) {
        w.grab();
        // Events run in between: a dialog may be gone before its turn comes.
        QList<QPointer<QWidget>> all;
        for (auto *c : w.findChildren<QWidget *>()) all << c;
        for (const auto &c : all)
            if (c && c->isVisible() && c->parentWidget() && (c->inherits("fh::TimelineWidget") || c->parentWidget()->inherits("fh::CurveEditor")))
                QTest::mouseMove(c, c->rect().center());
        QTest::qWait(50);
    }
}

// Actions at random, with the dialogs they open answered at random.
void monkey(QWidget &w, int steps, quint32 seed)
{
    QRandomGenerator rnd(seed);
    QObject alive;
    int step = 0, lastStep = -1, stuck = 0;
    QString doing;
    // Arms itself again first: an answer can open the next dialog before it returns.
    std::function<void()> answer = [&] {
        QTimer::singleShot(120, &alive, answer);
        stuck = step == lastStep ? stuck + 1 : 0;
        lastStep = step;
        if (stuck == 100) {
            const QWidget *m = QApplication::activeModalWidget(), *p = QApplication::activePopupWidget();
            check(false, qPrintable(QStringLiteral("stuck at step %1: %2; modal %3, popup %4").arg(step).arg(doing,
                  QString::fromLatin1(m ? m->metaObject()->className() : "-"), QString::fromLatin1(p ? p->metaObject()->className() : "-"))));
        }
        answerDialog(rnd.bounded(3) != 0);
    };
    QTimer::singleShot(120, &alive, answer);
    for (int i = 0; i < steps; ++i) {
        step = i;
        QList<QWidget *> all;
        for (auto *c : w.findChildren<QWidget *>())
            if (c->isVisible() && c->isEnabled() && !c->inherits("QMenuBar") && !c->inherits("QMenu")) all << c;
        if (all.isEmpty()) break;
        // The timeline and the curves are few among many widgets: choose them more often.
        QWidget *c = all[rnd.bounded(int(all.size()))];
        const int pick = rnd.bounded(4);
        for (auto *x : all)
            if ((pick == 0 && x->inherits("fh::TimelineWidget")) || (pick == 1 && x->parentWidget()->inherits("fh::CurveEditor") && x->height() > 150)) c = x;
        const QPoint a(rnd.bounded(std::max(1, c->width())), rnd.bounded(std::max(1, c->height())));
        const QPoint b(rnd.bounded(std::max(1, c->width())), rnd.bounded(std::max(1, c->height())));
        const int action = rnd.bounded(11);
        doing = QStringLiteral("action %1 on %2").arg(action).arg(QString::fromLatin1(c->metaObject()->className()));
        if (qEnvironmentVariableIsSet("FH_TRACE")) say(QStringLiteral("%1 %2 %3,%4").arg(i).arg(doing).arg(a.x()).arg(a.y()));
        switch (action) {
        case 0:
        case 1:
        case 2: QTest::mouseClick(c, Qt::LeftButton, {}, a); break;
        case 3: QTest::mouseDClick(c, Qt::LeftButton, {}, a); break;
        case 4:
            QTest::mousePress(c, Qt::LeftButton, {}, a);
            QTest::mouseMove(c, (a + b) / 2);
            QTest::qWait(20);
            QTest::mouseMove(c, b);
            QTest::mouseRelease(c, Qt::LeftButton, {}, b);
            break;
        case 5: {
            QContextMenuEvent e(QContextMenuEvent::Mouse, a, c->mapToGlobal(a));
            QApplication::sendEvent(c, &e);
            break;
        }
        case 6: {
            QWheelEvent e(a, c->mapToGlobal(a), {}, {0, rnd.bounded(2) ? 120 : -120}, Qt::NoButton,
                          rnd.bounded(2) ? Qt::ControlModifier : Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(c, &e);
            break;
        }
        case 7: QTest::keyClick(c, std::array{Qt::Key_Delete, Qt::Key_F10, Qt::Key_Return, Qt::Key_F7, Qt::Key_F8, Qt::Key_F6}[rnd.bounded(6)], rnd.bounded(4) ? Qt::NoModifier : Qt::ShiftModifier); break;
        case 10: emit w.findChild<fh::TimelineWidget *>()->alignRequested(); break;
        case 8: QTest::keyClick(&w, rnd.bounded(2) ? Qt::Key_Z : Qt::Key_Y, Qt::ControlModifier); break;
        case 9:
            if (auto *dlg = w.findChild<fh::HistoryDialog *>(); !dlg) QTest::keyClick(&w, Qt::Key_H, Qt::ControlModifier);
            else if (auto *list = dlg->findChild<QTreeWidget *>(); list->topLevelItemCount() > 0) {
                list->setCurrentItem(list->topLevelItem(rnd.bounded(list->topLevelItemCount())));
                const auto buttons = dlg->findChildren<QPushButton *>();
                buttons[rnd.bounded(int(buttons.size()))]->click();
            }
            break;
        }
        QTest::qWait(rnd.bounded(60));
        if (i % 200 == 199) say(QStringLiteral("  %1 steps").arg(i + 1));
    }
    while (QApplication::activeModalWidget() || QApplication::activePopupWidget()) QTest::qWait(100);
}

// Pictures of the window while editing, running, at the next start and going backwards.
int images(QApplication &app, const QStringList &args, const QString &project)
{
    fh::setLanguage(fh::languageFromCode(args.value(4)));
    const bool ja = args.value(4) == QStringLiteral("ja");
    fh::applyTheme(app);
    fh::MainWindow w;
    w.setAttribute(Qt::WA_DontShowOnScreen);
    w.resize(1500, 1000);
    if (!w.openFile(project)) return 2;
    w.show();
    const auto save = [&](const char *name) {
        const QString file = QStringLiteral("%1/%2_%3.png").arg(args.value(3), QString::fromLatin1(name), args.value(4));
        check(w.grab().save(file), qPrintable(file));
    };
    // The keys need an active window, which this one is not.
    const auto press = [&](const char *kind) {
        for (auto *b : w.findChildren<QPushButton *>())
            if (b->property("kind").toString() == QLatin1String(kind)) return b->click();
    };
    const auto enter = [&] { press("take"); };
    auto *view = w.findChild<fh::FramingView *>();
    const auto next = [&](int k, int ms) { return QTest::qWaitFor([&] { return view->nextPoint() == k; }, ms); };
    auto *list = w.findChildren<QListWidget *>().last();
    QTest::qWait(1500);
    const QPointF middle(330, 70);
    if (auto *tl = w.findChild<fh::TimelineWidget *>()) QTest::mouseClick(tl, Qt::LeftButton, {}, middle.toPoint());
    QTest::qWait(200);
    save("main");
    click(w, ja ? QStringLiteral("色・画質") : QStringLiteral("Picture"));
    QTest::qWait(100);
    save("picture");
    click(w, ja ? QStringLiteral("露出") : QStringLiteral("Exposure"));
    QTest::qWait(100);
    save("exposure");
    click(w, ja ? QStringLiteral("PTZ・レンズ") : QStringLiteral("PTZ / lens"));
    click(w, ja ? QStringLiteral("プリセット実行モード") : QStringLiteral("Preset run mode"));
    QTest::qWait(200);
    save("run_standby");
    enter();
    check(next(1, 25000), "ready");
    QTest::qWait(300);
    save("run_ready");
    enter();
    QTest::qWait(3500);
    save("run");
    check(QTest::qWaitFor([&] { return list->currentRow() == 1; }, 40000), "finished");
    QTest::qWait(300);
    save("run_next_standby");
    press("reverse");
    QTest::qWait(3000);
    save("run_reverse");
    press("stop");
    QTest::qWait(500);
    click(w, ja ? QStringLiteral("プリセット実行モード") : QStringLiteral("Preset run mode"));
    const auto grab = [&](QWidget *x, const char *name) {
        const QString file = QStringLiteral("%1/%2_%3.png").arg(args.value(3), QString::fromLatin1(name), args.value(4));
        check(x->grab().save(file), qPrintable(file));
    };
    // Windows of their own: framing of all cameras, quick positions, Stream Deck.
    auto *live = w.findChild<fh::LivePanel *>();
    const QString names[] = {ja ? QStringLiteral("全体") : QStringLiteral("Whole stage"), ja ? QStringLiteral("演台") : QStringLiteral("Lectern"), ja ? QStringLiteral("スクリーン") : QStringLiteral("Screen")};
    fh::Project p;
    QString err;
    check(fh::Project::load(project, &p, &err), "load");
    for (auto &c : p.cameras)
        for (int i = 0; i < 3; ++i) c.setQuickPosition({i + 1, names[i], i * 200.0 - 200, i * 60.0, i * 2000.0, 0.0});
    check(p.save(project, &err) && w.openFile(project), "with quick positions");
    QTest::qWait(1500);
    live->quick()->goRequested(2);
    QTest::qWait(5000);
    for (auto *x : w.findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
        if (x->isWindow()) x->setAttribute(Qt::WA_DontShowOnScreen);
    for (auto *a : w.findChildren<QAction *>())
        if (a->shortcut() == QKeySequence(Qt::Key_F2) || a->shortcut() == QKeySequence(Qt::Key_F3)) a->trigger();
    QTest::qWait(500);
    save("quick_main");
    for (auto *x : w.findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
        if (x->isWindow() && x->isVisible()) grab(x, x->objectName() == QStringLiteral("quickWindow") ? "quick" : "framing");
    fh::DeckDialog dlg(w.findChild<fh::deck::Controller *>(), &w);
    dlg.setAttribute(Qt::WA_DontShowOnScreen);
    dlg.findChild<QComboBox *>()->setCurrentIndex(2);
    dlg.show();
    QTest::qWait(500);
    grab(&dlg, "deck");
    dlg.findChild<QComboBox *>()->setCurrentIndex(4);
    QTest::qWait(400);
    grab(&dlg, "deck_plus");
    fh::CameraDialog cam(p.cameras[0], p, nullptr, &w);
    cam.setAttribute(Qt::WA_DontShowOnScreen);
    cam.show();
    QTest::qWait(200);
    grab(&cam, "camera");
    return g_failures ? 1 : 0;
}

} // namespace

// A Stream Deck that is not there.
struct FakeDeck : fh::deck::Device {
    using Device::Device;
    static inline FakeDeck *last = nullptr;
    QHash<int, QByteArray> images;
    int screens = 0;
    void open() override { last = this; QMetaObject::invokeMethod(this, [this] { emit opened(); }, Qt::QueuedConnection); }
    void setBrightness(int) override {}
    void setKeyImage(int key, const QByteArray &data) override { images.insert(key, data); }
    void setScreenImage(const QByteArray &, const QRect &) override { ++screens; }
    void close(bool) override { last = nullptr; }
};
struct FakeBackend : fh::deck::Backend {
    void start() override {}
    void stop() override {}
    std::unique_ptr<fh::deck::Device> createDevice(const fh::deck::DeviceInfo &info) override { return std::make_unique<FakeDeck>(info); }
};

void testDeck()
{
    using namespace fh::deck;
    say(QStringLiteral("stream deck"));
    for (ModelKind k : allModels()) {
        const ModelInfo &m = modelInfo(k);
        const Layout l = defaultLayout(k);
        bool ok = !l.pages.isEmpty() && l.dials.size() == m.dialCount;
        QStringList ids;
        for (const auto &a : keyActions()) ids << a.id;
        for (const auto &p : l.pages) {
            ok = ok && p.size() == m.keyCount;
            for (const auto &id : p) ok = ok && ids.contains(id);
        }
        check(ok, m.name);
    }
    Settings s;
    s.enabled = true;
    Layout l = defaultLayout(ModelKind::Plus);
    l.pages[0][3] = QStringLiteral("quick7");
    s.layouts.insert(int(ModelKind::Plus), l);
    const Settings again = Settings::fromJson(s.toJson());
    check(again.enabled && again.layout(ModelKind::Plus) == l && again.layout(ModelKind::Mini) == defaultLayout(ModelKind::Mini), "settings are kept");
    check(Settings::fromJson("{\"layouts\":{\"mini\":{\"pages\":[[\"what\",3]]}}}").layout(ModelKind::Mini).pages[0] == QStringList(6, noAction()), "unknown actions become empty keys");

    QStringList calls;
    Controller::Hooks h;
    h.look = [](const QString &id) { KeyLook k; k.title = id; return k; };
    h.key = [&](const QString &id, bool down) { calls << id + (down ? "+" : "-"); };
    h.dial = [](const QString &id) { return DialLook{id, QStringLiteral("1")}; };
    h.turn = [&](const QString &id, int n) { calls << QStringLiteral("%1*%2").arg(id).arg(n); };
    h.screen = [] { return ScreenLook{}; };
    auto backend = std::make_unique<FakeBackend>();
    auto *b = backend.get();
    Controller c(std::move(backend), h);
    c.apply(s);
    emit b->devicesEnumerated({DeviceInfo{QStringLiteral("x"), kElgatoVendorId, 0x84, ModelKind::Plus, QStringLiteral("+")}}, false);
    QTest::qWait(150);
    FakeDeck *d = FakeDeck::last;
    check(d && c.connected().size() == 1 && d->images.size() == 8 && d->screens > 0 && d->images[0].startsWith("\xFF\xD8"), "found, opened and drawn");
    if (!d) return;
    const auto keys = [&](int down) {
        QByteArray r(32, '\0');
        r[0] = 1;
        if (down >= 0) r[4 + down] = 1;
        emit d->inputReport(r);
    };
    keys(3);
    keys(-1);
    check(calls == QStringList({QStringLiteral("quick7+"), QStringLiteral("quick7-")}), "a key is pressed and released");
    calls.clear();
    QByteArray r(32, '\0');
    r[0] = 1;
    r[1] = 3;
    r[4] = 1;
    r[5] = '\xFE';
    emit d->inputReport(r);
    check(calls == QStringList(QStringLiteral("ch0*-2")), "a dial is turned");
    calls.clear();
    keys(0);
    emit b->devicesEnumerated({}, false);
    check(calls == QStringList({QStringLiteral("presetPrev+"), QStringLiteral("presetPrev-")}) && c.connected().isEmpty(), "unplugged with a key down: released");
}

int main(int argc, char *argv[])
{
    const bool pictures = argc > 4 && QByteArray(argv[2]) == "images";
    if (!pictures) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);
    QTemporaryDir dir;
    // Not the user's settings and not the sample itself.
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    QApplication::setOrganizationName(QStringLiteral("FluidHeadTest"));
    QApplication::setApplicationName(QStringLiteral("FluidHeadTest"));
    const QStringList args = QApplication::arguments();
    const QString project = dir.filePath(QStringLiteral("test.fluidhead"));
    if (args.size() < 2 || !QFile::copy(args[1], project)) {
        say(QStringLiteral("usage: fluidhead_ui_tests <demo.fluidhead> [random steps] [seed]"));
        return 2;
    }

    if (pictures) {
        // The messages in the picture show the file: without the folders of this computer.
        QStringList a = args;
        a[3] = QDir(args[3]).absolutePath();
        QDir::setCurrent(dir.path());
        const int result = images(app, a, QStringLiteral("test.fluidhead"));
        QDir::setCurrent(a[3]);
        return result;
    }

    fh::MainWindow w;
    check(w.openFile(project), "open the demo");
    w.show();
    use(w, 300);

    if (args.value(2) == QStringLiteral("real") || args.value(2) == QStringLiteral("touch")) {
        const auto values = [&](const char *when) {
            QStringList v;
            for (auto *l : w.findChildren<QLabel *>())
                if (l->property("role").toString() == QStringLiteral("value")) v << l->text();
            say(QStringLiteral("%1: %2").arg(QString::fromLatin1(when), v.join(QStringLiteral(" "))));
            return v;
        };
        use(w, 2000);
        values("connected");
        if (args.value(2) == QStringLiteral("touch")) {
            const auto state = [&] {  // there is another one for the connection
                QStringList all;
                for (auto *l : w.findChildren<QLabel *>())
                    if (l->property("role").toString() == QStringLiteral("state")) all << l->text();
                return all;
            };
            const auto until = [&](const QString &text, int ms) {
                QElapsedTimer t;
                t.start();
                const bool ok = QTest::qWaitFor([&] { return state().contains(text); }, ms);
                say(QStringLiteral("  %1 after %2 ms").arg(state().join(QStringLiteral(" / "))).arg(t.elapsed()));
                return ok;
            };
            QWidget *tl = nullptr;
            for (auto *c : w.findChildren<QWidget *>())
                if (c->inherits("fh::TimelineWidget")) tl = c;
            click(w, QStringLiteral("Touch to move"));
            const int left = 205, right = tl->width() - 30;
            for (int x : {right, left, (left + right) / 2}) {  // clicks
                QTest::mouseClick(tl, Qt::LeftButton, {}, QPoint(x, 8));
                check(until(QStringLiteral("Standby"), 25000), "click arrives");
                use(w, 400);
                values("after the click");
            }
            QTest::mousePress(tl, Qt::LeftButton, {}, QPoint((left + right) / 2, 8));
            for (int i = 0; i <= 100; ++i) {  // a drag to the end and back to the start
                const double f = i < 50 ? 0.5 + i / 100.0 : 1.0 - (i - 50) / 50.0;
                QTest::mouseMove(tl, QPoint(int(left + f * (right - left)), 8));
                QTest::qWait(60);
                if (i % 20 == 0) values("dragging");
            }
            QTest::mouseRelease(tl, Qt::LeftButton, {}, QPoint(left, 8));
            check(until(QStringLiteral("Standby"), 25000), "drag arrives");
            use(w, 400);
            values("after the drag");
            auto *list = w.findChildren<QListWidget *>().last();
            click(w, QStringLiteral("Preset run mode"));
            for (int i = 0; i < list->count(); ++i) {
                check(until(QStringLiteral("Standby"), 25000) && list->currentRow() == i, "chosen");
                use(w, 1500);
                values("still at the end before");
                QTest::keyClick(&w, Qt::Key_Return);
                check(until(QStringLiteral("Ready at start"), 25000), "Enter goes to the start");
                values("at the start");
                QTest::keyClick(&w, Qt::Key_Return);
                check(until(QStringLiteral("Running"), 1000), "Enter runs it");
                until(QStringLiteral("Settling at end"), 60000);
                values("at the end");
            }
            check(until(QStringLiteral("Standby"), 25000), "stays at the end");
            say(w.findChild<QPlainTextEdit *>()->toPlainText());
            return g_failures ? 1 : 0;
        }
        auto *home = button(w, QStringLiteral("Home position"));
        check(home && home->isEnabled(), "home button enabled");
        click(w, QStringLiteral("Home position"));
        use(w, 5000);
        const QStringList v = values("home");
        check(std::abs(v.value(0).toInt()) <= 2 && std::abs(v.value(1).toInt()) <= 2, "at home");
        for (int i = 0; i < 3; ++i) {
            click(w, QStringLiteral("Run"));
            use(w, 18000);
            values("after the run");
        }
        say(w.findChild<QPlainTextEdit *>()->toPlainText());
        return g_failures ? 1 : 0;
    }
    {
        // Time scroll bar: the whole preset is shown at first; zoomed in, the bar moves the view.
        QWidget *tl = nullptr;
        for (auto *c : w.findChildren<QWidget *>())
            if (c->inherits("fh::TimelineWidget")) tl = c;
        QScrollBar *bar = nullptr;
        for (auto *b : w.findChildren<QScrollBar *>())
            if (b->toolTip().contains(QStringLiteral("Ctrl"))) bar = b;
        check(tl && bar && bar->isVisible(), "time scroll bar");
        const int page = bar->pageStep();
        const QPointF at(tl->width() - 100, 60);
        for (int i = 0; i < 6; ++i) {
            QWheelEvent e(at, tl->mapToGlobal(at), {}, {0, 120}, Qt::NoButton, Qt::ControlModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(tl, &e);
        }
        check(bar->pageStep() < page / 2 && bar->value() > bar->minimum(), "zooming in shortens the page");
        const QImage before = tl->grab().toImage();
        bar->setValue(bar->minimum());
        check(tl->grab().toImage() != before, "the bar scrolls the timeline");
        QTest::mouseDClick(tl, Qt::LeftButton, {}, QPoint(tl->width() / 2, 8));
        check(bar->pageStep() == page, "double click on the ruler shows everything");
        for (int i = 0; i < 10; ++i) {
            bar->setValue(bar->maximum());
        }
        check(bar->value() > 4 * page, "scrolling on leads to ever later times");
        auto *line = dynamic_cast<fh::TimelineWidget *>(tl);
        line->fitToView();
        check(bar->value() == bar->minimum() && bar->maximum() < page, "and back");
        line->select(0, 2, -1);
        line->jumpToKey(1);
        while (line->selectedKey() != 2 || line->playhead() == 0) line->jumpToKey(1);
        const double end = line->playhead();
        int x = tl->width() - 1;
        while (x > 250 && tl->cursor().shape() != Qt::SizeHorCursor) QTest::mouseMove(tl, QPoint(--x, 60));
        x -= 5;
        QTest::mousePress(tl, Qt::LeftButton, {}, QPoint(x, 60));
        QTest::mouseMove(tl, QPoint(tl->width() - 2, 60));
        QTest::qWait(1500);
        QTest::mouseRelease(tl, Qt::LeftButton, {}, QPoint(tl->width() - 2, 60));
        line->setPlayhead(0);
        while (line->playhead() < end) {
            const double before2 = line->playhead();
            line->jumpToKey(1);
            if (line->playhead() == before2) break;
        }
        say(QStringLiteral("  the end went from %1 s to %2 s").arg(end).arg(line->playhead()));
        check(line->playhead() > end + 2 && line->selectedKey() == 2, "a point held at the edge goes on to later times");
        check(bar->value() > bar->minimum(), "and the timeline follows");
        w.openFile(project);
    }
    {
        say(QStringLiteral("the same camera in the list, on the right and on the timeline"));
        // A second camera with a row of its own, still without points.
        fh::Project two;
        QString err;
        check(fh::Project::load(project, &two, &err), "load");
        fh::CameraConfig c2 = two.cameras[0];
        c2.id = QStringLiteral("second");
        c2.name = QStringLiteral("Camera 2");
        two.cameras << c2;
        fh::CameraTrack t2;
        t2.cameraId = c2.id;
        two.shots[0].tracks << t2;
        const QString file = dir.filePath(QStringLiteral("two.fluidhead"));
        check(two.save(file, &err) && w.openFile(file), "project with two cameras");
        use(w, 300);
        auto *line = w.findChild<fh::TimelineWidget *>();
        auto *live = w.findChild<fh::LivePanel *>();
        auto *cams = w.findChildren<QListWidget *>().first();
        check(cams->count() >= 2, "two cameras");
        const auto same = [&](int track, const char *what) {
            check(line->selectedTrack() == track && live->driver() && cams->currentItem() && live->driver()->config().name == cams->currentItem()->text().section(QLatin1Char('\n'), 0, 0), what);
        };
        for (bool touch : {false, true}) {
            if (touch) {
                click(w, QStringLiteral("Touch to move"));
                QTest::mouseClick(line, Qt::LeftButton, {}, QPoint(400, 8));
                use(w, 300);
            }
            cams->setCurrentRow(1);
            same(1, "chosen in the list");
            use(w, 300);
            check(live->quick()->findChild<QLabel *>(QStringLiteral("quickTarget"))->text() == QStringLiteral("Camera 2"), "the quick positions name the camera");
            const QString second = live->driver()->config().id;
            line->select(0, -1, -1);
            same(0, "chosen on the timeline");
            check(live->driver()->config().id != second, "another camera");
            cams->setCurrentRow(1);
            same(1, "chosen in the list again");
            if (touch) {  // the points go to the chosen camera, not to the first one
                const auto points = [&] {
                    use(w, 200);
                    return live->framing()->pointCount();
                };
                check(points() == 0, "no points yet");
                click(w, QStringLiteral("Stop"));
                click(w, QStringLiteral("Touch to move"));
                cams->setCurrentRow(1);
                click(w, QStringLiteral("Add current position as a point"));
                check(points() == 1, "a point for the second camera");
                line->select(0, -1, -1);
                check(points() == two.shots[0].tracks[0].keys.size(), "none for the first");
            }
        }
        click(w, QStringLiteral("Stop"));
        for (auto *a : w.findChildren<QAction *>())
            if (a->text().startsWith(QStringLiteral("Framing of"))) a->trigger();
        use(w, 300);
        int windows = 0;
        for (auto *f : w.findChildren<QWidget *>()) {
            if (!f->inherits("fh::FramingWindow")) continue;
            ++windows;
            const auto views = f->findChildren<fh::FramingView *>();
            const bool all = f->windowTitle().contains(QStringLiteral("all"));
            check(f->isVisible() && views.size() == (all ? cams->count() : 1), "framing window");
            QVector<fh::ValueStrip *> strips;
            for (auto *x : f->findChildren<QWidget *>())
                if (auto *s = dynamic_cast<fh::ValueStrip *>(x)) strips << s;
            check(strips.size() == (all ? cams->count() : 0), "values below each camera");
            if (all) {
                cams->setCurrentRow(1);
                live->driver()->setPoint(fh::Iris, 3);
                live->driver()->setPoint(fh::Saturation, 150);
                cams->setCurrentRow(0);
                QTest::qWait(200);
                check(strips[1]->shown(fh::Iris) == 3 && strips[1]->shown(fh::Saturation) == 150 && strips[0]->shown(fh::Saturation) != 150, "each its own values");
            }
            if (!all) check(views[0]->name() == live->driver()->config().name, "shows the chosen camera");
            else {
                QTest::mouseClick(views[0], Qt::LeftButton);
                same(0, "clicked in the window");
            }
            f->grab().save(QStringLiteral("build/framing-%1.png").arg(all ? "all" : "one"));
        }
        check(windows == 2, "two framing windows");
        QAction *all = nullptr;
        for (auto *a : w.findChildren<QAction *>())
            if (a->text().startsWith(QStringLiteral("Framing of"))) {
                check(a->isChecked(), "checked in the menu");
                if (a->text().contains(QStringLiteral("all"))) all = a;
            }
        w.openFile(project);   // one camera less while the windows are open
        QTest::qWait(300);
        for (auto *f : w.findChildren<QWidget *>())
            if (f->inherits("fh::FramingWindow")) {
                check(f->findChildren<fh::FramingView *>().size() == 1, "the window follows the project");
                f->close();
            }
        check(all && !all->isChecked(), "closed: not checked any more");
        w.activateWindow();
        QTest::qWait(100);
    }
    testDeck();
    {
        say(QStringLiteral("quick positions"));
        const QString file = dir.filePath(QStringLiteral("quick.fluidhead"));
        check(QFile::copy(project, file) && w.openFile(file), "a copy");
        use(w, 300);
        auto *live = w.findChild<fh::LivePanel *>();
        auto *quick = live->quick();
        const auto number = [&](int n) {
            for (auto *b : quick->findChildren<QPushButton *>())
                if (b->text() == QString::number(n)) return b;
            return static_cast<QPushButton *>(nullptr);
        };
        const auto pos = [&] { return live->driver()->value(fh::Pan); };
        const auto rest = [&] {  // until the camera stands still
            double last = pos() + 100;
            QTest::qWait(300);
            for (int i = 0; i < 60 && std::abs(pos() - last) > 0.5; ++i) {
                last = pos();
                QTest::qWait(400);
            }
        };
        live->driver()->gotoPanTilt(300, 100, 20, 15);
        rest();
        const double a = pos();
        number(2)->click();
        QTest::qWait(400);
        check(std::abs(pos() - a) < 1 && !number(2)->property("used").toBool(), "an empty number does nothing");
        click(*quick, QStringLiteral("Store"));
        check(quick->armed(), "armed");
        number(2)->click();
        QTest::qWait(300);
        check(!quick->armed() && number(2)->property("used").toBool() && number(2)->property("there").toBool(), "stored, and the camera is there");
        live->driver()->gotoPanTilt(-200, 0, 20, 15);
        rest();
        check(std::abs(pos() - a) > 300 && !number(2)->property("there").toBool(), "elsewhere");
        number(2)->click();
        rest();
        check(std::abs(pos() - a) < 5 && number(2)->property("there").toBool(), "back at the position");
        QTest::keyClick(&w, Qt::Key_S, Qt::ControlModifier);
        fh::Project saved;
        QString err;
        check(fh::Project::load(file, &saved, &err) && saved.cameras[0].quick.size() == 1 && saved.cameras[0].quick[0].number == 2, "saved with the project");
        click(*quick, QStringLiteral("More"));
        QTest::qWait(300);
        auto *window = w.findChild<QWidget *>(QStringLiteral("quickWindow"));
        check(window && window->isVisible() && window->findChildren<QPushButton *>().size() > 40, "window with more");
        window->grab().save(QStringLiteral("build/quick.png"));
        window->close();
        live->grab().save(QStringLiteral("build/live.png"));
        w.activateWindow();
        QTest::qWait(100);
        const int before = w.findChildren<QListWidget *>().last()->count();
        QTest::keyClick(&w, Qt::Key_D, Qt::ControlModifier);
        check(w.findChildren<QListWidget *>().last()->count() == before + 1, "Ctrl+D duplicates the preset");
        w.grab().save(QStringLiteral("build/window.png"));
        w.openFile(project);
    }
    say(QStringLiteral("run twice"));
    for (int i = 0; i < 3; ++i) {
        click(w, QStringLiteral("Run"));
        use(w, 2500);
        click(w, QStringLiteral("Stop"));
        use(w, 200);
    }
    say(QStringLiteral("touch the timeline"));
    const auto waitState = [&](const QString &text, int ms) {
        return QTest::qWaitFor([&] {
            for (auto *l : w.findChildren<QLabel *>())
                if (l->property("role").toString() == QStringLiteral("state") && l->text() == text) return true;
            return false;
        }, ms);
    };
    const auto shows = [&](const QString &part) {
        for (auto *l : w.findChildren<QLabel *>())
            if (l->isVisible() && l->text().contains(part)) return true;
        return false;
    };
    {
        QWidget *tl = nullptr;
        for (auto *c : w.findChildren<QWidget *>())
            if (c->inherits("fh::TimelineWidget")) tl = c;
        click(w, QStringLiteral("Touch to move"));
        QTest::mousePress(tl, Qt::LeftButton, {}, QPoint(tl->width() / 2, 60));
        check(waitState(QStringLiteral("Following the timeline"), 500), "pressing moves the cameras");
        for (int i = 0; i < 20; ++i) {
            QTest::mouseMove(tl, QPoint(tl->width() / 2 + i * 8, 60));
            QTest::qWait(30);
        }
        QTest::mouseRelease(tl, Qt::LeftButton, {}, QPoint(tl->width() / 2 + 160, 60));
        check(waitState(QStringLiteral("Standby"), 20000), "standby after the arrival");
        QTest::mousePress(tl, Qt::LeftButton, {}, QPoint(220, 60));
        QTest::qWait(200);
        QTest::keyClick(&w, Qt::Key_Escape);
        QTest::mouseMove(tl, QPoint(400, 60));
        QTest::qWait(100);
        check(waitState(QStringLiteral("Standby"), 0), "Esc stops although the button is down");
        QTest::mouseRelease(tl, Qt::LeftButton, {}, QPoint(400, 60));
        // Shift + arrows: from point to point; in touch mode the cameras go along.
        auto *line = dynamic_cast<fh::TimelineWidget *>(tl);
        const auto jump = [&](Qt::Key k) {
            QTest::keyClick(&w, k, Qt::ShiftModifier);
            return line->playhead();
        };
        jump(Qt::Key_Right);
        while (jump(Qt::Key_Left) > 0.0) {}
        check(line->selectedKey() == 0, "Shift + Left goes back to the first point");
        const double second = jump(Qt::Key_Right), third = jump(Qt::Key_Right);
        check(second > 0 && third > second && line->selectedKey() == 2, "Shift + Right goes from point to point");
        check(jump(Qt::Key_Right) == third, "and stays on the last one");
        check(waitState(QStringLiteral("Following the timeline"), 200) && waitState(QStringLiteral("Standby"), 20000), "the cameras go along");
        click(w, QStringLiteral("Touch to move"));
        check(jump(Qt::Key_Left) == second, "works without touch mode");
        QTest::qWait(200);
        check(waitState(QStringLiteral("Standby"), 0), "then the cameras stay");
    }
    say(QStringLiteral("points in the framing view"));
    {
        auto *view = w.findChild<fh::FramingView *>();
        check(view->pointCount() == 3 && view->nextPoint() == -1, "all points, none to head for");
        click(w, QStringLiteral("Go to start"));
        check(view->nextPoint() == 0, "heading for the start");
        check(waitState(QStringLiteral("Ready at start"), 20000) && view->nextPoint() == 1, "then for the first point");
        click(w, QStringLiteral("Run"));
        check(waitState(QStringLiteral("Running"), 1500) && view->nextPoint() == 1, "still at the beginning of the run");
        check(QTest::qWaitFor([&] { return view->nextPoint() == 2; }, 6000), "passing it: on to the end");
        check(waitState(QStringLiteral("Settling at end"), 10000) && view->nextPoint() == 2, "the end until it has arrived");
        check(waitState(QStringLiteral("Standby"), 10000) && view->nextPoint() == -1, "done");
    }
    say(QStringLiteral("a curve per channel"));
    {
        auto *line = w.findChild<fh::TimelineWidget *>();
        auto *curve = w.findChild<fh::CurveEditor *>();
        line->select(0, -1, 0);
        const auto looks = [&](const QString &tab) {
            click(*curve, tab);
            return curve->grab().toImage();
        };
        const QImage tilt = looks(QStringLiteral("Tilt")), pan = looks(QStringLiteral("Pan"));
        check(curve->selectedChannel() == fh::Pan, "pan is chosen");
        click(*curve, QStringLiteral("Constant speed"));
        check(looks(QStringLiteral("Pan")) != pan, "the curve of pan changed");
        const auto warns = [&] {
            for (auto *l : curve->findChildren<QLabel *>())
                if (l->text().contains(QStringLiteral("different curves"))) return true;
            return false;
        };
        check(!warns(), "no note while editing one channel");
        click(*curve, QStringLiteral("All"));
        check(warns(), "All tells that the curves differ");
        click(*curve, QStringLiteral("Operator"));
        check(!warns() && looks(QStringLiteral("Tilt")) == tilt, "All makes them the same again");
        click(*curve, QStringLiteral("All"));
        check(!button(*curve, QStringLiteral("Iris"))->isEnabled(), "a channel outside the move cannot be chosen");
    }
    say(QStringLiteral("undo and history"));
    {
        w.openFile(project);
        auto *line = w.findChild<fh::TimelineWidget *>();
        auto *curve = w.findChild<fh::CurveEditor *>();
        const auto picture = [&] { return curve->grab().toImage(); };
        line->select(0, -1, 0);
        check(!button(w, QStringLiteral("↶ Undo"))->isEnabled(), "nothing to undo at first");
        QTest::qWait(50);
        const QImage first = picture();
        click(*curve, QStringLiteral("Constant speed"));
        QTest::qWait(50);
        const QImage second = picture();
        click(*curve, QStringLiteral("Soft start, soft stop"));
        QTest::qWait(50);
        const QImage third = picture();
        check(first != second && second != third, "two changes");
        QTest::keyClick(&w, Qt::Key_Z, Qt::ControlModifier);
        check(picture() == second, "Ctrl+Z: one step back");
        click(w, QStringLiteral("↶ Undo"));
        check(picture() == first && !button(w, QStringLiteral("↶ Undo"))->isEnabled(), "and another");
        QTest::keyClick(&w, Qt::Key_Y, Qt::ControlModifier);
        click(w, QStringLiteral("↷ Redo"));
        check(picture() == third, "forward again");

        click(w, QStringLiteral("History"));
        auto *dlg = w.findChild<fh::HistoryDialog *>();
        auto *list = dlg ? dlg->findChild<QTreeWidget *>() : nullptr;
        check(list && list->topLevelItemCount() == 2, "both changes are listed, undone or not");
        list->setCurrentItem(list->topLevelItem(1));
        click(*dlg, QStringLiteral("Use the changed value"));
        check(picture() == second && list->topLevelItemCount() == 3, "an earlier value is called up, as a new entry");
        QTest::keyClick(&w, Qt::Key_Z, Qt::ControlModifier);
        check(picture() == third, "which can be undone");
        list->setCurrentItem(list->topLevelItem(2));
        click(*dlg, QStringLiteral("Use the value before"));
        check(picture() == first, "the value before the change");
        list->setCurrentItem(list->topLevelItem(3));
        click(*dlg, QStringLiteral("Bring back the whole project of that time"));
        check(picture() == second, "the whole project of that time");

        // A drag is one step.
        const int before = list->topLevelItemCount();
        auto *canvas = curve->findChildren<QWidget *>().last();
        for (auto *c : curve->findChildren<QWidget *>())
            if (c->height() > 150) canvas = c;
        QPoint handle;
        for (int y = 5; y < canvas->height() && handle.isNull(); y += 4)
            for (int x = 50; x < canvas->width() && handle.isNull(); x += 4) {
                QTest::mouseMove(canvas, QPoint(x, y));
                if (canvas->cursor().shape() == Qt::OpenHandCursor) handle = QPoint(x, y);
            }
        check(!handle.isNull(), "found a handle");
        QTest::mousePress(canvas, Qt::LeftButton, {}, handle);
        for (int i = 1; i < 8; ++i) {
            QTest::mouseMove(canvas, handle + QPoint(i * 6, i * 3));
            QTest::qWait(40);
        }
        QTest::mouseRelease(canvas, Qt::LeftButton, {}, handle + QPoint(42, 21));
        QTest::qWait(150);
        check(list->topLevelItemCount() == before + 1, "a drag is one change");

        // Kept in the file.
        const int kept = list->topLevelItemCount();
        QFile saved(project);
        QTest::keyClick(dlg, Qt::Key_S, Qt::ControlModifier);  // works from the history window, too
        QTest::qWait(50);
        check(saved.open(QIODevice::ReadOnly) && saved.readAll().contains("\"history\""), "Ctrl+S writes the history");
        saved.close();
        w.openFile(project);
        say(QStringLiteral("  entries %1, saved %2, undo '%3'").arg(list->topLevelItemCount()).arg(kept).arg(button(w, QStringLiteral("↶ Undo"))->toolTip()));
        check(list->topLevelItemCount() == kept && !button(w, QStringLiteral("↶ Undo"))->isEnabled(), "saved with the project; undo starts anew");
        dlg->close();
    }
    say(QStringLiteral("run mode"));
    {
        click(w, QStringLiteral("Duplicate"));
        auto *list = w.findChildren<QListWidget *>().last();
        check(list->count() == 2, "two presets");
        list->setCurrentRow(0);
        click(w, QStringLiteral("Preset run mode"));
        check(!button(w, QStringLiteral("Duplicate"))->isEnabled(), "editing is locked");
        w.activateWindow();
        const auto still = [&](const char *what) {
            QTest::qWait(700);
            check(waitState(QStringLiteral("Standby"), 0), what);
        };
        const auto enter = [&] { QTest::keyClick(&w, Qt::Key_Return); };
        const auto says = [&](const char *text) { auto *b = button(w, QString::fromUtf8(text)); return b && b->isVisible(); };
        const auto back = [&](const char *text) { auto *b = button(w, QString::fromUtf8(text)); return b && b->isEnabled(); };
        still("entering the mode moves nothing");
        check(says("Standby") && !says("● Rec") && !says("Go to start"), "the button says Standby, buttons for editing are gone");
        check(!back("◀ Reverse") && !back("◀ Reverse next"), "nothing to reverse yet");
        enter();
        check(waitState(QStringLiteral("Moving to start"), 500), "Enter goes to the start");
        enter();
        check(waitState(QStringLiteral("Ready at start"), 20000), "a second Enter on the way does not start it");
        QTest::qWait(500);
        check(waitState(QStringLiteral("Ready at start"), 0), "waits at the start");
        enter();
        check(waitState(QStringLiteral("Running"), 1500), "Enter runs it");
        enter();
        check(list->currentRow() == 0, "Enter during the run does nothing");
        check(waitState(QStringLiteral("Standby"), 40000) && list->currentRow() == 1, "the next one is chosen");
        still("the cameras stay at the end");
        check(list->hasFocus(), "the arrow keys still choose");
        check(says("Next standby"), "at the end the button says Next standby");

        // Back the same way, and there once more; then back and on to the next one.
        auto *view = w.findChild<fh::FramingView *>();
        check(back("◀ Reverse") && back("◀ Reverse next"), "can be reversed");
        QTest::keyClick(&w, Qt::Key_F6);
        check(list->currentRow() == 0 && waitState(QStringLiteral("Reversing"), 3000), "Reverse runs the first one backwards");
        check(view->nextPoint() == 1 && says("Reversing") && !back("◀ Reverse"), "heading for the point before the end");
        enter();
        check(waitState(QStringLiteral("Reversing"), 0), "Enter does nothing meanwhile");
        check(waitState(QStringLiteral("Ready at start"), 40000) && list->currentRow() == 0 && says("Run"), "back at the start, ready to run again");
        check(!back("◀ Reverse"), "not backwards from the start");
        enter();
        check(waitState(QStringLiteral("Running"), 1500) && waitState(QStringLiteral("Settling at end"), 40000), "runs again");
        check(says("Next standby") && back("◀ Reverse next"), "both are offered as soon as the end is reached");
        click(w, QStringLiteral("◀ Reverse next"));
        check(list->currentRow() == 0 && waitState(QStringLiteral("Reversing"), 3000), "Reverse next goes back first");
        check(waitState(QStringLiteral("Standby"), 40000) && list->currentRow() == 1 && says("Next standby"), "then the next one is chosen");
        still("and nothing moves");
        check(!back("◀ Reverse"), "no second time backwards");
        enter();
        check(waitState(QStringLiteral("Moving to start"), 500) && says("Next standby"), "on the way to the next start");
        check(waitState(QStringLiteral("Ready at start"), 20000) && says("Next run"), "there the button says Next run");
        enter();
        check(waitState(QStringLiteral("Running"), 1500) && waitState(QStringLiteral("Standby"), 40000), "Enter runs the last one");
        check(shows(QStringLiteral("All presets have been run")), "the end is shown");
        enter();
        check(list->currentRow() == 0, "Enter goes back to the first");
        still("without moving");

        // Without the automatic choice the user has to choose.
        for (auto *c : w.findChildren<QCheckBox *>())
            if (c->text().contains(QStringLiteral("automatically"))) c->click();
        enter();
        check(waitState(QStringLiteral("Ready at start"), 20000), "to the start");
        enter();
        check(waitState(QStringLiteral("Running"), 1500) && waitState(QStringLiteral("Standby"), 40000), "runs");
        check(list->currentRow() == 0 && shows(QStringLiteral("Choose the next preset")), "asks to choose the next one");
        check(says("Choose next") && !back("Choose next"), "the button waits for the choice");
        enter();
        still("Enter moves nothing before that");
        QTest::keyClick(list, Qt::Key_Down);
        check(list->currentRow() == 1, "chosen with the arrow key");
        still("choosing moves nothing");
        enter();
        check(waitState(QStringLiteral("Moving to start"), 500), "Enter goes to the start of the choice");
        QTest::keyClick(&w, Qt::Key_Escape);
        check(waitState(QStringLiteral("Standby"), 500) && list->currentRow() == 1, "Esc stops and stays");
        still("nothing moves after Esc");
        for (auto *c : w.findChildren<QCheckBox *>())
            if (c->text().contains(QStringLiteral("automatically"))) c->click();
        click(w, QStringLiteral("Preset run mode"));
        QTest::keyClick(&w, Qt::Key_Return);
        QTest::qWait(200);
        check(waitState(QStringLiteral("Standby"), 0), "Enter does nothing outside run mode");
        clickAndAccept(w, QStringLiteral("Delete"), 1);
        use(w, 300);
    }
    {
        say(QStringLiteral("iris, exposure and picture: stored, updated, saved and repeated, two cameras"));
        fh::Project two;
        QString err;
        check(fh::Project::load(project, &two, &err), "load");
        fh::CameraConfig c2 = two.cameras[0];
        c2.id = QStringLiteral("second");
        c2.name = QStringLiteral("Camera 2");
        two.cameras << c2;
        fh::Shot shot = two.shots[0];
        shot.tracks = {shot.tracks[0]};
        shot.tracks[0].keys.clear();
        shot.tracks[0].segs.clear();
        for (auto &lane : shot.tracks[0].automation) lane.clear();
        shot.tracks[0].enabled = fh::ChFlags{true, true, true};  // a row from before: pan, tilt and zoom only
        two.shots = {shot};
        const QString file = dir.filePath(QStringLiteral("look.fluidhead"));
        check(two.save(file, &err) && w.openFile(file), "two cameras, no points");
        use(w, 300);
        auto *live = w.findChild<fh::LivePanel *>();
        auto *line = w.findChild<fh::TimelineWidget *>();
        auto *cams = w.findChildren<QListWidget *>().first();
        auto *shots = w.findChildren<QListWidget *>().at(1);
        shots->setCurrentRow(0);
        const auto panel = [&](int ch) -> QWidget * {
            for (auto *l : live->findChildren<QLabel *>())
                if (l->text() == fh::channelName(ch) && l->parentWidget()->inherits("fh::LookPanel")) return l->parentWidget();
            return nullptr;
        };
        const auto set = [&](int ch, int v) {  // as typed into the field
            static const QVector<int> picture{fh::ColorTemp, fh::RGain, fh::BGain, fh::Saturation, fh::Hue, fh::Brightness, fh::Contrast, fh::Sharpness},
                exposure{fh::Iris, fh::Gain, fh::Shutter, fh::GainLimit, fh::Wdr};
            const auto spins = panel(ch)->findChildren<QSpinBox *>();
            const auto &list = picture.contains(ch) ? picture : exposure;
            spins[list.indexOf(ch)]->setValue(v);
        };
        const auto saved = [&] {
            for (auto *a : w.findChildren<QAction *>())
                if (a->shortcut() == QKeySequence(QKeySequence::Save)) a->trigger();
            fh::Project p;
            fh::Project::load(file, &p, &err);
            return p;
        };
        using fh::Exposure, fh::WhiteBalance;
        const int iris[2][2] = {{4, 9}, {7, 11}}, shutter[2][2] = {{3, 6}, {5, 8}}, gain[2][2] = {{2, 6}, {4, 9}}, sat[2][2] = {{80, 130}, {120, 70}},
                  r[2][2] = {{90, 140}, {110, 95}};
        for (int c = 0; c < 2; ++c) {
            cams->setCurrentRow(c);
            fh::CameraDriver *d = live->driver();
            d->setExposure(Exposure::Manual);
            d->setPoint(fh::Shutter, 16);  // left behind at its darkest step
            click(*panel(fh::Iris), QStringLiteral("Auto"));
            QTest::qWait(400);
            click(w, QStringLiteral("Add current position as a point"));
            fh::CameraTrack t = saved().shots[0].tracks.value(c);
            check(t.keys.size() == 1 && std::isnan(t.keys[0].v[fh::Shutter]) && std::isnan(t.keys[0].v[fh::Iris]), "automatic exposure: the idle shutter is not stored");
            click(*panel(fh::Iris), QStringLiteral("Manual"));
            click(*panel(fh::RGain), QStringLiteral("Manual"));
            for (int k = 0; k < 2; ++k) {
                set(fh::Iris, iris[c][k]);
                set(fh::Shutter, shutter[c][k]);
                set(fh::Gain, gain[c][k]);
                set(fh::Saturation, sat[c][k]);
                set(fh::RGain, r[c][k]);
                // At once: the camera is still gliding to the values.
                if (k == 0) {
                    line->select(c, 0, -1);
                    click(w, QStringLiteral("Update point"));
                } else {
                    line->setPlayhead(2.0);
                    click(w, QStringLiteral("Add current position as a point"));
                }
                t = saved().shots[0].tracks.value(c);
                const fh::ChValues v = t.keys.value(k).v;
                say(QStringLiteral("  iris %1, shutter %2, gain %3, saturation %4, R %5").arg(v[fh::Iris]).arg(v[fh::Shutter]).arg(v[fh::Gain]).arg(v[fh::Saturation]).arg(v[fh::RGain]));
                check(t.keys.size() == k + 1 && v[fh::Iris] == iris[c][k] && v[fh::Shutter] == shutter[c][k] && v[fh::Gain] == gain[c][k] &&
                      v[fh::Saturation] == sat[c][k] && v[fh::RGain] == r[c][k], k ? "added with what was just set" : "updated with what was just set");
                check(t.exposure == Exposure::Manual && t.whiteBalance == WhiteBalance::Manual, "the modes too");
                bool on = true;
                for (int ch : {fh::Iris, fh::Shutter, fh::Gain, fh::Saturation, fh::RGain}) on = on && t.acts(ch);
                check(on, "part of the move");
            }
        }
        // Open it again, with cameras that stand differently.
        w.openFile(file);
        use(w, 400);
        w.findChildren<QListWidget *>().at(1)->setCurrentRow(0);
        QVector<fh::CameraDriver *> d;
        for (int c = 0; c < 2; ++c) {
            cams->setCurrentRow(c);
            d << live->driver();
            d[c]->setExposure(Exposure::Auto);
            d[c]->setWhiteBalance(WhiteBalance::Auto);
        }
        const auto at = [&](int k) {
            bool ok = true;
            for (int c = 0; c < 2; ++c)
                ok = ok && d[c]->value(fh::Iris) == iris[c][k] && d[c]->value(fh::Shutter) == shutter[c][k] && d[c]->value(fh::Gain) == gain[c][k] &&
                     d[c]->value(fh::Saturation) == sat[c][k] && d[c]->value(fh::RGain) == r[c][k] && d[c]->exposure() == Exposure::Manual &&
                     d[c]->whiteBalance() == WhiteBalance::Manual;
            return ok;
        };
        const auto trigger = [&](const QString &text) {
            for (auto *a : w.findChildren<QAction *>())
                if (a->text() == text) a->trigger();
        };
        trigger(QStringLiteral("Go to start"));
        check(QTest::qWaitFor([&] { return at(0); }, 8000), "the start has the stored values, both cameras");
        trigger(QStringLiteral("▶ Run"));
        check(QTest::qWaitFor([&] { return at(1); }, 12000), "and ends with them");
        QTest::qWait(1500);
        click(w, QStringLiteral("Stop"));
        line->select(1, 0, -1);
        click(w, QStringLiteral("Go to point"));
        check(QTest::qWaitFor([&] { return d[1]->value(fh::Iris) == iris[1][0] && d[1]->value(fh::Shutter) == shutter[1][0]; }, 2000), "go to a point");
        // A row of an earlier version with points, only pan, tilt and zoom turned on.
        two.shots[0].tracks[0].keys = fh::Project(saved()).shots[0].tracks[0].keys;
        two.shots[0].tracks[0].segs.resize(1);
        check(two.save(file, &err) && w.openFile(file), "an old row");
        use(w, 300);
        w.findChildren<QListWidget *>().at(1)->setCurrentRow(0);
        cams->setCurrentRow(0);
        live->driver()->setExposure(Exposure::Manual);
        live->driver()->setPoint(fh::Iris, 5);
        line->select(0, 1, -1);
        click(w, QStringLiteral("Update point"));
        const fh::CameraTrack t = saved().shots[0].tracks[0];
        check(t.keys[1].v[fh::Iris] == 5 && t.keys[0].v[fh::Iris] == iris[0][0] && t.acts(fh::Iris) && t.acts(fh::Saturation) && t.acts(fh::Shutter), "everything takes part once a point is stored again");
        w.openFile(project);
        use(w, 300);
    }
    {
        say(QStringLiteral("one push white balance: arm, then measure"));
        auto *live = w.findChild<fh::LivePanel *>();
        check(live && live->driver(), "a camera is chosen");
        auto *b = button(w, QStringLiteral("One push"));
        const auto autoMode = [&] { click(*b->parentWidget(), QStringLiteral("Auto")); };  // not the one of the exposure
        const auto red = [&] { return b->property("live").toBool(); };
        const auto mode = [&] { return live->driver()->whiteBalance(); };
        autoMode();
        click(w, QStringLiteral("One push"));
        check(red() && mode() != fh::WhiteBalance::OnePush, "the first click only turns it red");
        click(w, QStringLiteral("One push"));
        check(red() && mode() == fh::WhiteBalance::OnePush, "the second click measures");
        check(QTest::qWaitFor([&] { return !red(); }, 2000), "back to normal when it is done");
        autoMode();
        click(w, QStringLiteral("One push"));
        autoMode();
        check(!red() && mode() == fh::WhiteBalance::Auto, "another mode cancels");
        click(w, QStringLiteral("One push"));
        check(QTest::qWaitFor([&] { return !red(); }, 6000) && mode() == fh::WhiteBalance::Auto, "no second click: nothing happens");
    }
    say(QStringLiteral("add cameras"));
    for (int i = 0; i < 3; ++i) {
        clickAndAccept(w, QStringLiteral("Add"));
        use(w, 300);
    }
    say(QStringLiteral("add a point"));
    click(w, QStringLiteral("Add current position as a point"));
    use(w, 300);
    say(QStringLiteral("copy and delete a preset"));
    click(w, QStringLiteral("Duplicate"));
    use(w, 200);
    clickAndAccept(w, QStringLiteral("Delete"), 1);
    use(w, 200);
    say(QStringLiteral("delete a camera"));
    clickAndAccept(w, QStringLiteral("Delete"), 0);
    use(w, 300);
    say(QStringLiteral("calibrate, then cancel"));
    QTimer::singleShot(200, [] { answerDialog(true); });
    QTimer::singleShot(3000, [] { answerDialog(false); });
    QTimer::singleShot(3500, [] { answerDialog(true); });
    click(w, QStringLiteral("Calibrate"));
    use(w, 4500);
    check(!QApplication::activeModalWidget(), "no dialog left open");

    const int steps = args.size() > 2 ? args[2].toInt() : 300;
    const quint32 seed = args.size() > 3 ? args[3].toUInt() : 1;
    say(QStringLiteral("random: %1 steps, seed %2").arg(steps).arg(seed));
    w.openFile(project);
    monkey(w, steps, seed);
    check(true, "still running");
    std::printf(g_failures ? "%d failed\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
