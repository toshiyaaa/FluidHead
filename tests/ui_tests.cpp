// Operates the real main window with virtual cameras, off screen. Finds crashes that only show
// after a sequence of actions; build with -DFLUIDHEAD_ASAN=ON to catch every bad memory access.
//   fluidhead_ui_tests <demo.fluidhead> [steps of the random test] [seed]
//   fluidhead_ui_tests <project> real      one real camera: home, then runs the preset 3 times
//   fluidhead_ui_tests <project> touch     one real camera: touches the timeline, then runs all presets in run mode
#include "ui/CurveEditor.h"
#include "ui/FramingView.h"
#include "ui/HistoryDialog.h"
#include "ui/MainWindow.h"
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
#include <QPushButton>
#include <QRandomGenerator>
#include <QScrollBar>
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
        for (auto *c : w.findChildren<QWidget *>())
            if (c->isVisible() && (c->inherits("fh::TimelineWidget") || c->parentWidget()->inherits("fh::CurveEditor")))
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
        case 7: QTest::keyClick(c, std::array{Qt::Key_Delete, Qt::Key_F10, Qt::Key_Return, Qt::Key_F7, Qt::Key_F8}[rnd.bounded(5)]); break;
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

} // namespace

int main(int argc, char *argv[])
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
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
            click(w, QStringLiteral("Run mode"));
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
        click(w, QStringLiteral("Copy"));
        auto *list = w.findChildren<QListWidget *>().last();
        check(list->count() == 2, "two presets");
        list->setCurrentRow(0);
        click(w, QStringLiteral("Run mode"));
        check(!button(w, QStringLiteral("Copy"))->isEnabled(), "editing is locked");
        w.activateWindow();
        const auto still = [&](const char *what) {
            QTest::qWait(700);
            check(waitState(QStringLiteral("Standby"), 0), what);
        };
        const auto enter = [&] { QTest::keyClick(&w, Qt::Key_Return); };
        still("entering the mode moves nothing");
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
        enter();
        check(waitState(QStringLiteral("Ready at start"), 20000), "Enter goes to its start");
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
        click(w, QStringLiteral("Run mode"));
        QTest::keyClick(&w, Qt::Key_Return);
        QTest::qWait(200);
        check(waitState(QStringLiteral("Standby"), 0), "Enter does nothing outside run mode");
        clickAndAccept(w, QStringLiteral("Delete"), 1);
        use(w, 300);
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
    click(w, QStringLiteral("Copy"));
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
