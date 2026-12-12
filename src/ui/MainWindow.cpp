#include "ui/MainWindow.h"
#include "core/Lang.h"

#include "core/Calibrator.h"
#include "drivers/CameraDriver.h"
#include "drivers/DriverFactory.h"
#include "ui/CameraDialog.h"
#include "ui/CurveEditor.h"
#include "ui/FramingView.h"
#include "ui/HistoryDialog.h"
#include "ui/LivePanel.h"
#include "ui/Style.h"
#include "ui/Theme.h"
#include "ui/TimelineWidget.h"
#include "version.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QUrl>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QTimer>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace fh {
namespace {

QPushButton *smallButton(const QString &text, QWidget *parent, const QString &tip = {})
{
    auto *b = new QPushButton(text, parent);
    b->setToolTip(tip);
    return b;
}

// Connection lamp for the camera list.
QIcon lampIcon(bool on)
{
    QPixmap pm(24, 24);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(on ? colors::start() : colors::dimText(), 2));
    p.setBrush(on ? QBrush(QColor(0x13, 0x73, 0x33)) : QBrush(Qt::NoBrush));
    p.drawEllipse(QRectF(4, 4, 16, 16));
    p.end();
    QIcon icon;
    for (auto mode : {QIcon::Normal, QIcon::Selected, QIcon::Disabled}) icon.addPixmap(pm, mode);
    return icon;
}

// mm:ss.cc
QString clockText(double t)
{
    const int cs = int(std::lround(std::max(0.0, t) * 100));
    const QLatin1Char zero('0');
    return QStringLiteral("%1:%2.%3").arg(cs / 6000, 2, 10, zero).arg(cs / 100 % 60, 2, 10, zero).arg(cs % 100, 2, 10, zero);
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    m_exec = new Executor(this);
    connect(m_exec, &Executor::stateChanged, this, &MainWindow::onExecutorState);
    connect(m_exec, &Executor::timeChanged, this, [this](double t) {
        m_timeline->setPlayhead(t);
        updateTarget();
    });
    connect(m_exec, &Executor::message, this, &MainWindow::log);
    connect(m_exec, &Executor::finished, this, [this] {
        log(L("The preset has finished", "プリセットの実行が終わりました"));
        if (m_showMode && !m_showEnd) presetDone();
    });

    // A change becomes one undo step when the mouse button is up again: a drag is one step.
    m_commitTimer = new QTimer(this);
    m_commitTimer->setSingleShot(true);
    connect(m_commitTimer, &QTimer::timeout, this, [this] {
        // Not while a dialog or menu is open either: its caller may hold a pointer into the project,
        // and writing through that would change the copy in the history, too.
        if (QApplication::mouseButtons() != Qt::NoButton || QApplication::activeModalWidget() || QApplication::activePopupWidget())
            m_commitTimer->start(50);
        else commitChange();
    });

    m_previewTimer = new QTimer(this);
    m_previewTimer->setInterval(30);
    connect(m_previewTimer, &QTimer::timeout, this, [this] {
        Shot *s = currentShot();
        const double t = nowSec() - m_previewStart;
        m_timeline->setPlayhead(t);
        updateTarget();
        if (!s || t >= s->duration()) togglePreview();
    });

    buildUi();
    buildActions();

    const QString last = QSettings().value(QStringLiteral("lastProject")).toString();
    if (last.isEmpty() || !QFileInfo::exists(last) || !loadFrom(last)) newProject();
    resize(1500, 900);
}

MainWindow::~MainWindow()
{
    m_exec->stop();
    for (auto *d : m_drivers) d->close();
}

// ------------------------------------------------------------------------------- UI

void MainWindow::buildUi()
{
    auto *split = new QSplitter(Qt::Horizontal, this);

    // Left: cameras and presets.
    auto *left = makePanel(split);
    auto *ll = new QVBoxLayout(left);
    ll->setContentsMargins(10, 10, 10, 10);
    auto *lh = new QHBoxLayout;
    lh->addWidget(makeLabel(L("CAMERAS", "カメラ"), "deckTag", left));
    lh->addStretch();
    m_cameraCount = makeLabel(QString(), "count", left);
    lh->addWidget(m_cameraCount);
    ll->addLayout(lh);
    auto *camBox = new QWidget(left);
    auto *cl = new QVBoxLayout(camBox);
    cl->setContentsMargins(0, 0, 0, 0);
    m_cameraList = new QListWidget(camBox);
    m_cameraList->setToolTip(L("Double-click for settings", "ダブルクリックで設定"));
    cl->addWidget(m_cameraList);
    auto *cb1 = new QHBoxLayout;
    auto *bAddCam = smallButton(L("Add", "追加"), camBox);
    auto *bEditCam = smallButton(L("Settings", "設定"), camBox);
    auto *bDelCam = smallButton(L("Delete", "削除"), camBox);
    bDelCam->setProperty("danger", true);
    cb1->addWidget(bAddCam);
    cb1->addWidget(bEditCam);
    cb1->addWidget(bDelCam);
    cl->addLayout(cb1);
    auto *cb2 = new QHBoxLayout;
    m_btnConnect = smallButton(QString(), camBox);
    auto *bCal = smallButton(L("Calibrate", "速さを測る（校正）"), camBox,
                             L("Measures the camera's real speed at every speed step. Do this once first for smooth, accurate moves", "カメラの速さの段ごとの本当の速さを測ります。なめらかに正確に動かすために、最初に一度行ってください"));
    cb2->addWidget(m_btnConnect);
    cb2->addWidget(bCal);
    cl->addLayout(cb2);
    ll->addWidget(camBox, 2);
    connect(bAddCam, &QPushButton::clicked, this, &MainWindow::addCamera);
    connect(bEditCam, &QPushButton::clicked, this, &MainWindow::editCamera);
    connect(bDelCam, &QPushButton::clicked, this, &MainWindow::removeCamera);
    connect(m_btnConnect, &QPushButton::clicked, this, &MainWindow::toggleConnection);
    connect(bCal, &QPushButton::clicked, this, &MainWindow::calibrateCamera);
    connect(m_cameraList, &QListWidget::itemDoubleClicked, this, &MainWindow::editCamera);
    connect(m_cameraList, &QListWidget::currentRowChanged, this, [this] {
        updateConnectButton();
        // Without a track selected, the live panel follows the camera list.
        const QString id = selectedCameraId();
        if (!id.isEmpty() && m_exec->state() == Executor::State::Idle) m_live->setDriver(m_drivers.value(id));
        updateTarget();
    });

    auto *ph = new QHBoxLayout;
    ph->addWidget(makeLabel(L("PRESETS", "プリセット"), "deckTag", left));
    ph->addStretch();
    m_shotCount = makeLabel(QString(), "count", left);
    ph->addWidget(m_shotCount);
    ll->addSpacing(6);
    ll->addLayout(ph);
    auto *shotBox = new QWidget(left);
    auto *sl = new QVBoxLayout(shotBox);
    sl->setContentsMargins(0, 0, 0, 0);
    m_shotList = new QListWidget(shotBox);
    m_shotList->setToolTip(L("Double-click to rename", "ダブルクリックで名前を変更"));
    sl->addWidget(m_shotList);
    auto *sb = new QHBoxLayout;
    auto *bAddShot = smallButton(L("New", "新規"), shotBox);
    auto *bDupShot = smallButton(L("Copy", "複製"), shotBox);
    auto *bDelShot = smallButton(L("Delete", "削除"), shotBox);
    bDelShot->setProperty("danger", true);
    sb->addWidget(bAddShot);
    sb->addWidget(bDupShot);
    sb->addWidget(bDelShot);
    sl->addLayout(sb);
    ll->addWidget(shotBox, 3);
    connect(bAddShot, &QPushButton::clicked, this, &MainWindow::addShot);
    connect(bDupShot, &QPushButton::clicked, this, &MainWindow::duplicateShot);
    connect(bDelShot, &QPushButton::clicked, this, &MainWindow::removeShot);
    connect(m_shotList, &QListWidget::currentRowChanged, this, &MainWindow::selectShot);
    m_editButtons << bAddCam << bEditCam << bDelCam << bCal << bAddShot << bDupShot << bDelShot;
    connect(m_shotList, &QListWidget::itemClicked, this, [this] {
        if (m_showMode && m_showEnd) standby();  // the same preset once more
    });
    connect(m_shotList, &QListWidget::itemDoubleClicked, this, [this] {
        Shot *s = currentShot();
        if (!s || m_showMode) return;
        bool ok = false;
        const QString n = QInputDialog::getText(this, L("Preset name", "プリセットの名前"), L("Name", "名前"), QLineEdit::Normal, s->name, &ok);
        if (ok && !n.trimmed().isEmpty()) {
            s->name = n.trimmed();
            rebuildShotList();
            setDirty();
        }
    });

    // Centre: timeline above, curve editor below.
    auto *mid = makePanel(split);
    auto *ml = new QVBoxLayout(mid);
    ml->setContentsMargins(10, 10, 10, 10);
    ml->setSpacing(8);

    auto *mh = new QHBoxLayout;
    m_runTag = makeLabel(L("TIMELINE", "タイムライン"), "deckTag", mid);
    mh->addWidget(m_runTag);
    mh->addSpacing(4);
    m_shotTitle = makeLabel(QString(), "heading", mid);
    mh->addWidget(m_shotTitle, 1);
    m_stateLabel = makeLabel(QString(), "state", mid);
    mh->addWidget(m_stateLabel);
    ml->addLayout(mh);

    // Counter and position, then the run buttons.
    auto *clock = makePanel(mid, "inset");
    auto *ckl = new QVBoxLayout(clock);
    ckl->setContentsMargins(12, 4, 12, 8);
    ckl->setSpacing(4);
    auto *ck = new QHBoxLayout;
    const auto counter = [&](const QString &name, const char *role) {
        ck->addWidget(makeLabel(name, "muted", clock));
        auto *l = makeLabel(QString(), role, clock);
        ck->addWidget(l);
        return l;
    };
    ck->addStretch();
    m_elapsed = counter(L("Elapsed", "経過"), "clock");
    ck->addSpacing(28);
    m_remain = counter(L("Remaining", "残り"), "clockSmall");
    ck->addSpacing(20);
    m_total = counter(L("Total", "全体"), "clockSmall");
    ck->addStretch();
    ckl->addLayout(ck);
    m_position = new QProgressBar(clock);
    m_position->setProperty("role", QStringLiteral("position"));
    m_position->setRange(0, 1000);
    m_position->setTextVisible(false);
    ckl->addWidget(m_position);
    ml->addWidget(clock);

    auto *run = new QHBoxLayout;
    const auto transport = [&](const QString &text, const char *kind, const QString &tip, void (MainWindow::*slot)(), int stretch) {
        auto *b = smallButton(text, mid, tip);
        b->setProperty("kind", QString::fromLatin1(kind));
        b->setFocusPolicy(Qt::NoFocus);  // Space must not start a move by accident
        connect(b, &QPushButton::clicked, this, slot);
        run->addWidget(b, stretch);
        return b;
    };
    m_btnCue = transport(L("Go to start", "スタート位置へ"), "transport",
                         L("Moves the preset's cameras to their start positions and waits (F9)", "プリセットに入っているカメラをスタート位置へ動かして待ちます（F9）"), &MainWindow::cue, 2);
    m_btnTake = transport(L("Run", "実行"), "take",
                          L("Runs the preset. Cameras that are not at their start position go there first (F10)", "プリセットを実行します。スタート位置にいなければ、先にスタート位置へ動かしてから始めます（F10）"),
                          &MainWindow::take, 5);
    m_btnRec = transport(L("● Rec", "● 記録"), "rec",
                         L("Records automation: press this, then Run. While the cameras move, change the color, brightness or iris on the right. The changes are repeated from the next run (Ctrl+R)",
                           "オートメーションの記録：これを押してから「実行」します。カメラが動いている間に、右で色・明るさ・アイリスを操作すると記録され、次の実行から同じように変わります（Ctrl+R）"),
                         &MainWindow::toggleRecordArm, 2);
    transport(L("Stop", "停止"), "transport", L("Stops every camera (Esc)", "すべてのカメラを止めます（Esc）"), &MainWindow::stopAll, 2);
    m_btnPreview = transport(L("Preview", "プレビュー"), "transport",
                             L("Plays the timeline on screen without moving the cameras (F5)", "カメラを動かさずに、タイムラインの動きを画面で確かめます（F5）"), &MainWindow::togglePreview, 2);
    ml->addLayout(run);

    // The two ways of working: touching the timeline, and running the presets one after another.
    auto *modes = new QHBoxLayout;
    const auto modeButton = [&](const QString &text, const QString &tip, void (MainWindow::*slot)(bool)) {
        auto *b = smallButton(text, mid, tip);
        b->setCheckable(true);
        b->setFocusPolicy(Qt::NoFocus);
        connect(b, &QPushButton::clicked, this, slot);
        modes->addWidget(b);
        return b;
    };
    m_btnTouch = modeButton(L("Touch to move", "さわって動かす"),
                            L("While this is on, pressing or dragging on the timeline moves the cameras to that moment of the preset. Points cannot be dragged meanwhile (F7)",
                              "オンの間、タイムラインをマウスで押すかなぞると、カメラがその時刻の位置へ動きます。点の時刻はドラッグで変えられなくなります（F7）"),
                            &MainWindow::setTouchMode);
    m_btnShow = modeButton(L("Run mode", "プリセット実行モード"),
                           L("Runs the presets one after another: Enter moves the cameras to the start, Enter again runs the preset. Then they stay at the end until the next Enter. Editing is locked (F8)",
                             "プリセットを順に実行します。Enter でスタート位置へ動き、もう一度 Enter で実行します。終わると、次の Enter までエンドの位置で止まっています。編集はできなくなります（F8）"),
                           &MainWindow::setShowMode);
    modes->addSpacing(8);
    m_autoNext = new QCheckBox(L("Choose the next preset automatically", "次のプリセットへ自動で進む"), mid);
    m_autoNext->setFocusPolicy(Qt::NoFocus);
    m_autoNext->setToolTip(L("On: when a preset has finished, the next one is chosen. The cameras stay at the end until you press Enter.\nOff: you choose the next preset yourself in the list",
                             "オン：実行が終わると、次のプリセットが選ばれます。カメラは Enter を押すまでエンドの位置から動きません。\nオフ：次のプリセットは、左の一覧で自分で選びます"));
    m_autoNext->setChecked(QSettings().value(QStringLiteral("autoNextPreset"), true).toBool());
    connect(m_autoNext, &QCheckBox::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("autoNextPreset"), on);
        if (on && m_showMode && m_showEnd && nextShot(m_shotIndex + 1) >= 0) advance();
        updateShowInfo();
    });
    modes->addWidget(m_autoNext);
    modes->addStretch();
    const auto editButton = [&](const QString &text, const QString &tip, void (MainWindow::*slot)()) {
        auto *b = smallButton(text, mid, tip);
        b->setFocusPolicy(Qt::NoFocus);
        connect(b, &QPushButton::clicked, this, slot);
        modes->addWidget(b);
        return b;
    };
    m_btnUndo = editButton(L("↶ Undo", "↶ 元に戻す"), {}, &MainWindow::undo);
    m_btnRedo = editButton(L("↷ Redo", "↷ やり直し"), {}, &MainWindow::redo);
    editButton(L("History", "履歴"), L("Every change with its values before and after, to call them up again (Ctrl+H)", "変更した項目と、変更前・変更後の値の一覧です。値を呼び出せます（Ctrl+H）"), &MainWindow::showHistory);
    ml->addLayout(modes);

    m_showBar = makePanel(mid, "inset");
    auto *sbl = new QHBoxLayout(m_showBar);
    sbl->setContentsMargins(12, 6, 12, 6);
    m_showNow = makeLabel(QString(), "heading", m_showBar);
    m_showNext = makeLabel(QString(), "muted", m_showBar);
    for (auto *l : {m_showNow, m_showNext}) {
        l->setTextFormat(Qt::PlainText);
        l->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // long names must not widen the window
    }
    sbl->addWidget(m_showNow, 3);
    sbl->addWidget(m_showNext, 2);
    m_showBar->hide();
    ml->addWidget(m_showBar);

    auto *centre = new QSplitter(Qt::Vertical, mid);
    centre->setHandleWidth(8);
    ml->addWidget(centre, 1);
    auto *tlBox = new QWidget(centre);
    auto *tll = new QVBoxLayout(tlBox);
    tll->setContentsMargins(0, 0, 0, 0);
    tll->setSpacing(2);
    auto *tlScroll = new QScrollArea(tlBox);
    tlScroll->setWidgetResizable(true);
    tlScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tll->addWidget(tlScroll, 1);
    m_timeline = new TimelineWidget(tlScroll);
    tlScroll->setWidget(m_timeline);
    m_curve = new CurveEditor(centre);
    auto *timeBar = new QScrollBar(Qt::Horizontal, tlBox);
    timeBar->setToolTip(L("Scrolls the time. Ctrl + wheel on the timeline zooms; double-click the ruler to show everything",
                          "時間方向のスクロール。タイムラインの上で Ctrl＋ホイールで拡大・縮小、目盛りをダブルクリックで全体を表示"));
    auto *tbl = new QHBoxLayout;
    tbl->addSpacing(TimelineWidget::headerWidth());
    tbl->addWidget(timeBar);
    tll->addLayout(tbl);
    m_timeline->setTimeScrollBar(timeBar);
    m_curve->setProject(&m_project);
    centre->addWidget(tlBox);
    centre->addWidget(m_curve);
    centre->setStretchFactor(0, 2);
    centre->setStretchFactor(1, 2);
    centre->setSizes({270, 310});  // two cameras and the buttons below them fit

    connect(m_timeline, &TimelineWidget::selectionChanged, this, &MainWindow::onSelectionChanged);
    connect(m_timeline, &TimelineWidget::edited, this, [this] {
        setDirty();
        m_curve->refresh();
    });
    connect(m_timeline, &TimelineWidget::playheadMoved, this, [this] { updateTarget(); });
    connect(m_timeline, &TimelineWidget::touchStarted, this, [this](double t) {
        Shot *s = currentShot();
        if (!s) return;
        if (m_previewTimer->isActive()) togglePreview();
        m_timeline->setPlayhead(t);
        if (!m_exec->followStart(*s, t)) m_timeline->cancelDrag();
    });
    connect(m_timeline, &TimelineWidget::touchMoved, m_exec, &Executor::followTo);
    connect(m_timeline, &TimelineWidget::touchEnded, m_exec, &Executor::followEnd);
    connect(m_timeline, &TimelineWidget::addKeyRequested, this, &MainWindow::addKey);
    connect(m_timeline, &TimelineWidget::updateKeyRequested, this, &MainWindow::updateKey);
    connect(m_timeline, &TimelineWidget::gotoKeyRequested, this, &MainWindow::gotoKey);
    connect(m_timeline, &TimelineWidget::deleteKeyRequested, this, &MainWindow::deleteKey);
    connect(m_timeline, &TimelineWidget::addTrackRequested, this, &MainWindow::addTrack);
    connect(m_timeline, &TimelineWidget::removeTrackRequested, this, &MainWindow::removeTrack);
    connect(m_timeline, &TimelineWidget::alignRequested, this, &MainWindow::alignCameras);
    connect(m_timeline, &TimelineWidget::channelTurnedOn, this, [this](int track, int ch) {
        if (isLookChannel(ch)) fillUnknownLook(track);
    });
    connect(m_curve, &CurveEditor::edited, this, [this] {
        setDirty();
        m_timeline->update();
    });

    // Right: live control.
    auto *right = makePanel(split);
    right->setMinimumWidth(330);
    auto *rl = new QVBoxLayout(right);
    rl->setContentsMargins(10, 10, 10, 10);
    auto *rightScroll = new QScrollArea(right);
    rl->addWidget(rightScroll);
    rightScroll->setWidgetResizable(true);
    m_live = new LivePanel(rightScroll);
    rightScroll->setWidget(m_live);
    m_live->setAutoFillBackground(false);  // setWidget() turned it on; show the panel behind
    rightScroll->viewport()->setAutoFillBackground(false);
    rightScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    connect(m_live, &LivePanel::valueTouched, this, [this](int ch, double v) {
        if (!m_recording || !m_live->driver()) return;
        m_exec->releaseChannel(m_live->driver(), ch);
        m_rec[m_drivers.key(m_live->driver())][ch].push_back({m_exec->time(), v});
    });
    connect(m_live, &LivePanel::addPointRequested, this, &MainWindow::addKeyFromLive);
    connect(m_live, &LivePanel::updatePointRequested, this, [this] { updateKey(m_timeline->selectedTrack(), m_timeline->selectedKey()); });
    connect(m_live, &LivePanel::gotoPointRequested, this, [this] { gotoKey(m_timeline->selectedTrack(), m_timeline->selectedKey()); });

    split->addWidget(left);
    split->addWidget(mid);
    split->addWidget(right);
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    split->setStretchFactor(2, 0);
    split->setSizes({280, 880, 340});
    split->setHandleWidth(8);
    split->setChildrenCollapsible(false);

    // Bottom: log.
    auto *outer = new QSplitter(Qt::Vertical, this);
    outer->addWidget(split);
    auto *foot = makePanel(outer);
    auto *fl = new QVBoxLayout(foot);
    fl->setContentsMargins(10, 8, 10, 8);
    m_log = new QPlainTextEdit(foot);
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(500);
    m_log->setMinimumHeight(36);
    fl->addWidget(m_log);
    outer->addWidget(foot);
    outer->setStretchFactor(0, 1);
    outer->setSizes({800, 86});
    outer->setHandleWidth(8);
    outer->setChildrenCollapsible(false);
    auto *root = new QWidget(this);
    auto *rootLay = new QVBoxLayout(root);
    rootLay->setContentsMargins(8, 8, 8, 8);
    rootLay->addWidget(outer);
    setCentralWidget(root);
    onExecutorState(Executor::State::Idle);
}

void MainWindow::buildActions()
{
    auto *file = menuBar()->addMenu(L("&File", "ファイル(&F)"));
    file->addAction(L("&New", "新規(&N)"), QKeySequence::New, this, [this] { if (confirmDiscard()) newProject(); });
    file->addAction(L("&Open…", "開く(&O)…"), QKeySequence::Open, this, &MainWindow::openProject);
    m_actSave = file->addAction(L("&Save", "保存(&S)"), QKeySequence::Save, this, &MainWindow::saveProject);
    file->addAction(L("Save &As…", "名前を付けて保存(&A)…"), QKeySequence::SaveAs, this, &MainWindow::saveProjectAs);
    file->addSeparator();
    file->addAction(L("E&xit", "終了(&X)"), this, &QWidget::close);

    auto *edit = menuBar()->addMenu(L("&Edit", "編集(&E)"));
    m_actUndo = edit->addAction(L("Undo", "元に戻す"), QKeySequence(Qt::CTRL | Qt::Key_Z), this, &MainWindow::undo);
    m_actRedo = edit->addAction(L("Redo", "やり直し"), this, &MainWindow::redo);
    m_actRedo->setShortcuts({QKeySequence(Qt::CTRL | Qt::Key_Y), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)});
    edit->addSeparator();
    edit->addAction(L("History of changes…", "変更の履歴…"), QKeySequence(Qt::CTRL | Qt::Key_H), this, &MainWindow::showHistory);

    auto *run = menuBar()->addMenu(L("&Run", "実行(&R)"));
    m_actCue = run->addAction(L("Go to start", "スタート位置へ"), this, &MainWindow::cue);
    m_actCue->setShortcut(Qt::Key_F9);
    m_actCue->setToolTip(L("Moves the preset's cameras to their start positions and waits (F9)", "プリセットに入っているカメラをスタート位置へ動かして待ちます（F9）"));
    m_actTake = run->addAction(L("▶ Run", "▶ 実行"), this, &MainWindow::take);
    m_actTake->setShortcut(Qt::Key_F10);
    m_actTake->setAutoRepeat(false);
    m_actTake->setToolTip(L("Runs the preset. Cameras that are not at their start position go there first (F10)", "プリセットを実行します。スタート位置にいなければ、先にスタート位置へ動かしてから始めます（F10）"));
    m_actStop = run->addAction(L("■ Stop", "■ 停止"), this, &MainWindow::stopAll);
    m_actStop->setShortcuts({QKeySequence(Qt::Key_Escape), QKeySequence(Qt::Key_F12)});
    m_actStop->setShortcutContext(Qt::ApplicationShortcut);
    m_actStop->setToolTip(L("Stops every camera (Esc)", "すべてのカメラを止めます（Esc）"));
    run->addAction(L("Record automation", "オートメーションを記録"), QKeySequence(Qt::CTRL | Qt::Key_R), this, &MainWindow::toggleRecordArm);
    run->addSeparator();
    m_actPreview = run->addAction(L("Preview (cameras do not move)", "プレビュー（カメラは動かさない）"), this, &MainWindow::togglePreview);
    m_actPreview->setShortcut(Qt::Key_F5);
    run->addAction(L("Previous point", "前の点へ"), QKeySequence(Qt::SHIFT | Qt::Key_Left), this, [this] { jumpToKey(-1); });
    run->addAction(L("Next point", "次の点へ"), QKeySequence(Qt::SHIFT | Qt::Key_Right), this, [this] { jumpToKey(1); });
    run->addSeparator();
    m_actTouch = run->addAction(L("Touch the timeline to move", "タイムラインをさわって動かす"), this, &MainWindow::setTouchMode);
    m_actTouch->setCheckable(true);
    m_actTouch->setShortcut(Qt::Key_F7);
    m_actShow = run->addAction(L("Run mode", "プリセット実行モード"), this, &MainWindow::setShowMode);
    m_actShow->setCheckable(true);
    m_actShow->setShortcut(Qt::Key_F8);
    m_actGo = run->addAction(L("Next step of run mode", "プリセット実行モードの次の操作"), this, &MainWindow::go);
    m_actGo->setShortcuts({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)});
    m_actGo->setAutoRepeat(false);
    updateModes();

    auto *view = menuBar()->addMenu(L("&View", "表示(&V)"));
    m_actFullScreen = view->addAction(L("Full screen", "フルスクリーン"), this, &MainWindow::toggleFullScreen);
    m_actFullScreen->setShortcut(Qt::Key_F11);
    m_actFullScreen->setCheckable(true);
    view->addSeparator();
    auto *lang = view->addMenu(QStringLiteral("Language / 言語"));
    auto *langs = new QActionGroup(this);
    for (Language l : {Language::English, Language::Japanese}) {
        QAction *a = lang->addAction(l == Language::English ? QStringLiteral("English") : QStringLiteral("日本語"));
        a->setCheckable(true);
        a->setChecked(l == language());
        langs->addAction(a);
        connect(a, &QAction::triggered, this, [this, l] { changeLanguage(l); });
    }

    auto *help = menuBar()->addMenu(L("&Help", "ヘルプ(&H)"));
    help->addAction(L("User manual", "ユーザーマニュアル"), QKeySequence(Qt::Key_F1), this, [] {
        const QString name = L("FluidHead-Manual-en.pdf", "FluidHead-Manual-ja.pdf");
        const QString file = QCoreApplication::applicationDirPath() + QStringLiteral("/manual/") + name;
        QDesktopServices::openUrl(QFileInfo::exists(file) ? QUrl::fromLocalFile(file) : QUrl(QStringLiteral("https://apps.fhs.co.jp/fluidhead/") + name));
    });
    help->addAction(L("Web site (apps.fhs.co.jp)", "Web サイト（apps.fhs.co.jp）"), this, [] {
        QDesktopServices::openUrl(QUrl(L("https://apps.fhs.co.jp/fluidhead/en/", "https://apps.fhs.co.jp/fluidhead/")));
    });
    help->addAction(L("Licenses…", "ライセンス情報…"), this, [this] {
        const QString dir = QCoreApplication::applicationDirPath() + QStringLiteral("/licenses");
        if (QFileInfo::exists(dir)) QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
        else QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/toshiyaaa/FluidHead")));
    });
    help->addAction(L("About FluidHead", "FluidHead について"), this, [this] {
        const QString stage = QStringLiteral(FLUIDHEAD_STAGE);
        QMessageBox box(this);
        box.setWindowTitle(L("About FluidHead", "FluidHead について"));
        box.setIconPixmap(windowIcon().pixmap(72, 72));
        box.setTextFormat(Qt::RichText);
        box.setText(L("<b>FluidHead</b> %1<br>Moves PTZ cameras as smoothly as a human operator.<br><br>%2<br>Distributed under the GNU General Public License v3, without any warranty.<br>Contact: apps@fhs.fukuoka.jp",
                      "<b>FluidHead</b> %1<br>PTZ カメラを、人が操作しているようななめらかな動きで動かします。<br><br>%2<br>GNU General Public License v3 で配布します。無保証です。<br>連絡先：apps@fhs.fukuoka.jp")
                        .arg(QStringLiteral(FLUIDHEAD_VERSION) + (stage == QLatin1String("beta") ? L(" (beta)", "（ベータ版）") : QString()), QStringLiteral(FLUIDHEAD_COPYRIGHT)));
        box.exec();
    });
}

void MainWindow::toggleFullScreen()
{
    setWindowState(windowState() ^ Qt::WindowFullScreen);  // keeps "maximized" for the way back
}

void MainWindow::changeEvent(QEvent *e)
{
    QMainWindow::changeEvent(e);
    if (e->type() == QEvent::WindowStateChange && m_actFullScreen) m_actFullScreen->setChecked(isFullScreen());
}

void MainWindow::changeLanguage(Language l)
{
    if (l == language()) return;
    // The window is built again, which reconnects the cameras: not while one is moving.
    const auto st = m_exec->state();
    const bool busy = m_calibrating || (st != Executor::State::Idle && st != Executor::State::Ready);
    if (busy)
        QMessageBox::information(this, L("Language", "言語"),
                                 L("Stop the cameras before changing the language.", "カメラを止めてから言語を変えてください。"));
    if (busy || !confirmDiscard()) {
        for (QAction *a : findChildren<QActionGroup *>().constFirst()->actions())
            a->setChecked(a->text() == (language() == Language::English ? QStringLiteral("English") : QStringLiteral("日本語")));
        return;
    }
    m_exec->stop();
    QSettings().setValue(QStringLiteral("language"), languageCode(l));
    QApplication::exit(kRebuildForLanguage);
}

void MainWindow::updateConnectButton()
{
    const CameraDriver *d = m_drivers.value(selectedCameraId());
    m_btnConnect->setText(d && d->isOnline() ? L("Disconnect", "切断") : L("Connect", "接続"));
    m_btnConnect->setEnabled(d != nullptr);
}

void MainWindow::log(const QString &text)
{
    m_log->appendPlainText(QStringLiteral("%1  %2").arg(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")), text));
}

void MainWindow::setDirty(bool d)
{
    m_dirty = d;
    if (d) m_commitTimer->start(0);
    updateTitle();
    updateTarget();
    // Keep the preset list's "cameras / seconds" line current.
    if (Shot *s = currentShot(); s && m_shotList->item(m_shotIndex))
        m_shotList->item(m_shotIndex)->setText(
            L("%1\nCameras: %2 · %3 s", "%1\n%2 台・%3 秒").arg(s->name).arg(s->tracks.size()).arg(s->duration(), 0, 'f', 1));
}

void MainWindow::updateTitle()
{
    const QString name = m_path.isEmpty() ? L("Untitled", "無題") : QFileInfo(m_path).completeBaseName();
    setWindowTitle(QStringLiteral("%1%2 - FluidHead").arg(name, m_dirty ? QStringLiteral(" *") : QString()));
}

// ------------------------------------------------------------------------- undo and history

void MainWindow::commitChange()
{
    m_commitTimer->stop();
    if (m_history.commit(m_project) && m_historyDialog) m_historyDialog->refresh();
    updateUndo();
}

bool MainWindow::canEdit() const
{
    const auto st = m_exec->state();
    return !m_showMode && !m_calibrating && (st == Executor::State::Idle || st == Executor::State::Ready);
}

void MainWindow::updateUndo()
{
    if (!m_actGo) return;  // the window is being built
    const bool edit = canEdit(), u = edit && m_history.canUndo(), r = edit && m_history.canRedo();
    const QString ut = m_history.undoText(), rt = m_history.redoText();
    m_actUndo->setEnabled(u);
    m_btnUndo->setEnabled(u);
    m_actRedo->setEnabled(r);
    m_btnRedo->setEnabled(r);
    const auto with = [](const QString &name, const QString &what) { return what.isEmpty() ? name : L("%1: %2", "%1：%2").arg(name, what); };
    m_actUndo->setText(with(L("Undo", "元に戻す"), ut).replace(QLatin1Char('&'), QStringLiteral("&&")));
    m_actRedo->setText(with(L("Redo", "やり直し"), rt).replace(QLatin1Char('&'), QStringLiteral("&&")));
    m_btnUndo->setToolTip(with(L("Undo (Ctrl+Z)", "1 つ前に戻す（Ctrl+Z）"), ut));
    m_btnRedo->setToolTip(with(L("Redo (Ctrl+Y)", "やり直す（Ctrl+Y）"), rt));
    if (m_historyDialog) m_historyDialog->setAllowed(edit);
}

void MainWindow::undo()
{
    if (!canEdit() || QApplication::mouseButtons() != Qt::NoButton) return;
    commitChange();
    if (!m_history.canUndo()) return;
    const HistoryEntry e = m_history.undo();
    replaceProject(e.before, e.changes);
    log(L("Undone: %1", "元に戻しました：%1").arg(e.title()));
}

void MainWindow::redo()
{
    if (!canEdit() || QApplication::mouseButtons() != Qt::NoButton) return;
    commitChange();
    if (!m_history.canRedo()) return;
    const HistoryEntry e = m_history.redo();
    replaceProject(e.after, e.changes);
    log(L("Redone: %1", "やり直しました：%1").arg(e.title()));
}

void MainWindow::showHistory()
{
    commitChange();
    if (!m_historyDialog) {
        m_historyDialog = new HistoryDialog(&m_history, this);
        m_historyDialog->addActions({m_actUndo, m_actRedo, m_actSave});  // their keys work there, too
        connect(m_historyDialog, &HistoryDialog::recallChange, this, &MainWindow::recallChange);
        connect(m_historyDialog, &HistoryDialog::recallState, this, &MainWindow::recallState);
        updateUndo();
    }
    m_historyDialog->show();
    m_historyDialog->raise();
    m_historyDialog->activateWindow();
}

void MainWindow::recallChange(int entry, int change, bool before)
{
    if (!canEdit()) return;
    commitChange();
    if (entry < 0 || entry >= m_history.entries().size()) return;
    const HistoryEntry e = m_history.entries()[entry];
    Project p = m_project;
    QVector<Change> wanted = e.changes;
    if (change >= 0 && change < wanted.size()) wanted = {e.changes[change]};
    QStringList failed;
    for (const Change &c : wanted)
        if (!applyChange(c, before ? e.before : e.after, &p)) failed << c.what;
    if (!failed.isEmpty())
        log(L("Could not be called up, because its place no longer exists: %1", "呼び出せませんでした（今のプロジェクトに、あてはまる場所がありません）：%1").arg(failed.join(L(", ", "、"))));
    if (failed.size() == wanted.size()) {
        QMessageBox::information(m_historyDialog, L("History of changes", "変更の履歴"),
                                 L("This value cannot be used now: the preset, camera or point it belongs to no longer exists, or has moved to another time.",
                                   "この値は今は使えません。対象のプリセット・カメラ・点がなくなったか、点の時刻が変わっています。"));
        return;
    }
    if (p.toJson() == m_project.toJson()) {
        log(L("Already has this value: %1", "すでにこの値です：%1").arg(e.title()));
        return;
    }
    replaceProject(p, wanted);
    m_history.commit(m_project, true);
    m_historyDialog->refresh();
    updateUndo();
    log(L("Called up from the history: %1", "履歴から呼び出しました：%1").arg(m_history.undoText()));
}

void MainWindow::recallState(int entry)
{
    if (!canEdit()) return;
    commitChange();
    if (entry < 0 || entry >= m_history.entries().size()) return;
    const HistoryEntry e = m_history.entries()[entry];
    Project p = e.after;
    for (auto &c : p.cameras) {  // measuring takes minutes: keep what was measured since
        const CameraConfig *now = std::as_const(m_project).camera(c.id);
        if (!now) continue;
        for (int ch = 0; ch < kChannelCount; ++ch) {
            if (!now->cal[ch].measured) continue;
            c.cal[ch] = now->cal[ch];
            c.rangeMin[ch] = now->rangeMin[ch];
            c.rangeMax[ch] = now->rangeMax[ch];
        }
    }
    if (p.toJson() == m_project.toJson()) {
        log(L("The project is already as it was then", "今のプロジェクトは、すでにその時点と同じです"));
        return;
    }
    replaceProject(p, findChanges(m_project, p));
    m_history.commit(m_project, true);
    m_historyDialog->refresh();
    updateUndo();
    log(L("Brought back the project of %1", "%1 の時点に戻しました").arg(e.when.toString(QStringLiteral("MM/dd HH:mm:ss"))));
}

void MainWindow::replaceProject(const Project &p, const QVector<Change> &changes)
{
    if (m_previewTimer->isActive()) togglePreview();
    m_timeline->cancelDrag();
    const QString shotId = currentShot() ? currentShot()->id : QString();
    const Project old = m_project;
    const auto connects = [](const CameraConfig &a, const CameraConfig &b) {
        return a.protocol == b.protocol && a.host == b.host && a.port == b.port && a.address == b.address;
    };
    // Only cameras that are gone or reached another way are disconnected.
    for (const QString &id : m_drivers.keys()) {
        const CameraConfig *a = old.camera(id), *b = p.camera(id);
        if (a && b && connects(*a, *b)) continue;
        m_exec->stop();
        destroyDriver(id);
    }
    m_project = p;
    for (const auto &c : std::as_const(m_project).cameras) {
        if (auto *d = m_drivers.value(c.id)) d->setConfig(c);
        else createDriver(c);
    }
    rebuildCameraList();

    // Stay on the preset, unless the change was made in another one: show that.
    QString show = shotId;
    const auto touches = [&](const QString &id) {
        return std::any_of(changes.cbegin(), changes.cend(), [&](const Change &c) { return c.shot == id; });
    };
    if (!touches(shotId))
        for (const Change &c : changes)
            if (!c.shot.isEmpty() && std::any_of(p.shots.cbegin(), p.shots.cend(), [&](const Shot &s) { return s.id == c.shot; })) {
                show = c.shot;
                break;
            }
    int index = -1;
    for (int i = 0; i < p.shots.size(); ++i)
        if (p.shots[i].id == show) index = i;
    if (index >= 0 && show == shotId) {
        m_shotIndex = index;
        rebuildShotList();
        m_timeline->showShot(index);   // keeps the zoom and the selection
        onSelectionChanged();
    } else {
        if (index < 0) index = std::min<int>(std::max(m_shotIndex, 0), int(p.shots.size()) - 1);
        m_shotIndex = index;
        rebuildShotList();
        selectShot(index);
    }
    m_curve->refresh();
    setDirty();
    updateUndo();
}

bool MainWindow::confirmDiscard()
{
    commitChange();
    if (!m_dirty) return true;
    const auto r = QMessageBox::question(this, L("Save changes", "保存の確認"), L("Do you want to save your changes?", "変更を保存しますか？"),
                                         QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    if (r == QMessageBox::Save) return saveProject();
    return r == QMessageBox::Discard;
}

void MainWindow::closeEvent(QCloseEvent *e)
{
    if (!confirmDiscard()) {
        e->ignore();
        return;
    }
    m_exec->stop();
    e->accept();
}

// ------------------------------------------------------------------------- files

void MainWindow::newProject()
{
    m_exec->stop();
    Project p;
    CameraConfig sim = makeDefaultCamera(Protocol::Simulator);
    sim.name = L("Virtual camera 1", "仮想カメラ 1");
    p.cameras.push_back(sim);
    Shot s;
    s.id = newId();
    s.name = L("Preset 1", "プリセット 1");
    CameraTrack tr;
    tr.cameraId = sim.id;
    s.tracks.push_back(tr);
    p.shots.push_back(s);
    m_project = p;
    m_path.clear();
    applyProject();
    setDirty(false);
    log(L("New project. Try moves with the virtual camera first. Add a real camera with \"Add\" under CAMERAS", "新しいプロジェクト。まずは仮想カメラで動きを試せます。実機は「カメラ」の「追加」から登録してください"));
}

void MainWindow::openProject()
{
    if (!confirmDiscard()) return;
    const QString path = QFileDialog::getOpenFileName(this, L("Open project", "プロジェクトを開く"), QFileInfo(m_path).absolutePath(),
                                                      L("FluidHead project (*.fluidhead);;All files (*)", "FluidHead プロジェクト (*.fluidhead);;すべてのファイル (*)"));
    if (!path.isEmpty()) loadFrom(path);
}

bool MainWindow::loadFrom(const QString &path)
{
    Project p;
    QString err;
    QJsonValue history;
    if (!Project::load(path, &p, &err, &history)) {
        QMessageBox::warning(this, L("Cannot open", "開けません"), QStringLiteral("%1\n%2").arg(path, err));
        return false;
    }
    m_exec->stop();
    m_project = p;
    m_path = path;
    QSettings().setValue(QStringLiteral("lastProject"), path);
    applyProject();
    m_history.entriesFromJson(history);
    if (m_historyDialog) m_historyDialog->refresh();
    setDirty(false);
    log(L("Opened: %1", "開きました：%1").arg(path));
    return true;
}

bool MainWindow::saveProject()
{
    if (m_path.isEmpty()) return saveProjectAs();
    QString err;
    commitChange();
    if (!m_project.save(m_path, &err, m_history.toJson())) {
        QMessageBox::warning(this, L("Cannot save", "保存できません"), err);
        return false;
    }
    QSettings().setValue(QStringLiteral("lastProject"), m_path);
    setDirty(false);
    log(L("Saved: %1", "保存しました：%1").arg(m_path));
    return true;
}

bool MainWindow::saveProjectAs()
{
    QString path = QFileDialog::getSaveFileName(this, L("Save as", "名前を付けて保存"), m_path,
                                                L("FluidHead project (*.fluidhead)", "FluidHead プロジェクト (*.fluidhead)"));
    if (path.isEmpty()) return false;
    if (!path.endsWith(QStringLiteral(".fluidhead"), Qt::CaseInsensitive)) path += QStringLiteral(".fluidhead");
    m_path = path;
    return saveProject();
}

void MainWindow::applyProject()
{
    setShowMode(false);
    m_commitTimer->stop();
    m_history.reset(m_project);
    if (m_historyDialog) m_historyDialog->refresh();
    updateUndo();
    for (const QString &id : m_drivers.keys()) destroyDriver(id);
    for (const auto &c : m_project.cameras) createDriver(c);
    rebuildCameraList();
    m_shotIndex = -1;
    rebuildShotList();
    m_shotList->setCurrentRow(m_project.shots.isEmpty() ? -1 : 0);
    selectShot(m_shotList->currentRow());
}

// ------------------------------------------------------------------------- cameras

void MainWindow::createDriver(const CameraConfig &cfg)
{
    CameraDriver *d = fh::createDriver(cfg, this);
    if (!d) return;
    m_drivers.insert(cfg.id, d);
    m_exec->setDriver(cfg.id, d);
    connect(d, &CameraDriver::message, this, &MainWindow::log);
    connect(d, &CameraDriver::onlineChanged, this, [this, d](bool on) {
        log(L("%1: %2", "%1：%2").arg(d->config().name, on ? L("connected", "つながりました") : L("disconnected", "切れました")));
        rebuildCameraList();
    });
    d->open();
}

void MainWindow::destroyDriver(const QString &id)
{
    CameraDriver *d = m_drivers.take(id);
    if (!d) return;
    m_exec->removeDriver(id);
    if (m_live->driver() == d) m_live->setDriver(nullptr);
    d->close();
    d->deleteLater();
}

QString MainWindow::selectedCameraId() const
{
    const auto *item = m_cameraList->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void MainWindow::rebuildCameraList()
{
    const QString cur = selectedCameraId();
    const QSignalBlocker b(m_cameraList);
    m_cameraList->clear();
    for (const auto &c : m_project.cameras) {
        const CameraDriver *d = m_drivers.value(c.id);
        const bool online = d && d->isOnline();
        bool measured = true;
        for (int ch : {Pan, Tilt, Zoom, Focus}) measured = measured && c.cal[ch].measured;
        QString detail = c.protocol == Protocol::Simulator ? protocolName(c.protocol)
                                                           : QStringLiteral("%1  %2:%3").arg(protocolName(c.protocol), c.host).arg(c.port);
        detail += measured ? L("  · calibrated", "  ・校正済み") : L("  · not calibrated", "  ・速さ未測定");
        auto *item = new QListWidgetItem(lampIcon(online), QStringLiteral("%1\n%2").arg(c.name, detail), m_cameraList);
        item->setData(Qt::UserRole, c.id);
        item->setForeground(online ? colors::text() : colors::dimText());
        if (c.id == cur) m_cameraList->setCurrentItem(item);
    }
    updateConnectButton();
    m_cameraCount->setText(L("%1", "%1 台").arg(m_project.cameras.size()));
}

void MainWindow::addCamera()
{
    CameraConfig c = makeDefaultCamera(Protocol::ViscaUdp);
    c.name = L("Camera %1", "カメラ %1").arg(m_project.cameras.size() + 1);
    CameraDialog dlg(c, this);
    if (dlg.exec() != QDialog::Accepted) return;
    c = dlg.result();
    if (c.protocol == Protocol::Simulator) {
        // Simulator defaults (the camera dialog kept the VISCA defaults otherwise).
        const QString id = c.id, name = c.name;
        c = makeDefaultCamera(Protocol::Simulator);
        c.id = id;
        c.name = name;
    }
    m_project.cameras.push_back(c);
    createDriver(c);
    rebuildCameraList();
    m_cameraList->setCurrentRow(m_project.cameras.size() - 1);
    setDirty();
}

void MainWindow::editCamera()
{
    CameraConfig *c = m_project.camera(selectedCameraId());
    if (!c || m_showMode) return;
    CameraDialog dlg(*c, this);
    if (dlg.exec() != QDialog::Accepted) return;
    const CameraConfig n = dlg.result();
    const bool reconnect = n.protocol != c->protocol || n.host != c->host || n.port != c->port || n.address != c->address;
    *c = n;
    if (reconnect) {
        m_exec->stop();
        destroyDriver(c->id);
        createDriver(*c);
    } else if (auto *d = m_drivers.value(c->id)) {
        d->setConfig(*c);
    }
    rebuildCameraList();
    m_timeline->update();
    onSelectionChanged();
    setDirty();
}

void MainWindow::removeCamera()
{
    const QString id = selectedCameraId();
    const CameraConfig *c = m_project.camera(id);
    if (!c) return;
    if (QMessageBox::question(this, L("Delete camera", "カメラの削除"),
                              L("Delete \"%1\"? Its moves in every preset are removed as well.", "「%1」を削除します。プリセットに入っているこのカメラの動きも消えます。").arg(c->name))
        != QMessageBox::Yes)
        return;
    m_exec->stop();
    destroyDriver(id);
    m_project.cameras.erase(std::remove_if(m_project.cameras.begin(), m_project.cameras.end(), [&](const CameraConfig &x) { return x.id == id; }),
                            m_project.cameras.end());
    for (auto &s : m_project.shots)
        s.tracks.erase(std::remove_if(s.tracks.begin(), s.tracks.end(), [&](const CameraTrack &t) { return t.cameraId == id; }), s.tracks.end());
    rebuildCameraList();
    selectShot(m_shotIndex);
    setDirty();
}

void MainWindow::toggleConnection()
{
    const QString id = selectedCameraId();
    CameraDriver *d = m_drivers.value(id);
    if (!d) return;
    if (d->isOnline()) {
        m_exec->stop();
        d->close();
    } else {
        d->open();
        log(L("Connecting to %1…", "%1 に接続しています…").arg(d->config().name));
    }
    rebuildCameraList();
}

void MainWindow::calibrateCamera()
{
    const QString id = selectedCameraId();
    CameraDriver *d = m_drivers.value(id);
    if (!d) {
        QMessageBox::information(this, L("Calibrate", "速さを測る"), L("Choose a camera in the list on the left", "左の一覧でカメラを選んでください"));
        return;
    }
    if (!d->isOnline()) {
        QMessageBox::warning(this, L("Calibrate", "速さを測る"), L("%1 is not connected", "%1 につながっていません").arg(d->config().name));
        return;
    }
    if (QMessageBox::question(this, L("Calibrate", "速さを測る（校正）"),
                              L("This moves the pan, tilt, zoom and focus of %1 at every speed step and measures them.\nThe camera makes large moves in all directions, and zoom and focus run from end to end.\nMake sure the camera is not on air and that no people or objects are in its way.\n\nIt takes a few minutes. Start now?", "%1 のパン・チルト・ズーム・フォーカスを、すべての速さの段で少しずつ動かして測ります。\n"
                                             "カメラは左右上下に大きく動き、ズームとフォーカスは端から端まで動きます。\n"
                                             "本番の映像に出ていないこと、まわりに人や物がないことを確かめてください。\n\n"
                                             "数分かかります。始めますか？")
                                  .arg(d->config().name))
        != QMessageBox::Yes)
        return;
    m_exec->stop();
    m_live->setManualEnabled(false);
    m_calibrating = true;
    updateUndo();
    auto *cal = new Calibrator(d, this);
    auto *dlg = new QProgressDialog(L("Preparing…", "準備中…"), L("Cancel", "中止"), 0, 1000, this);
    dlg->setWindowTitle(L("Calibrating", "速さを測っています"));
    dlg->setWindowModality(Qt::WindowModal);
    dlg->setMinimumDuration(0);
    dlg->setAutoClose(false);
    dlg->setAutoReset(false);
    // Not QProgressDialog::setValue(): it runs the event loop inside the calibration step.
    auto *bar = new QProgressBar(dlg);
    bar->setRange(0, 1000);
    dlg->setBar(bar);
    dlg->show();
    connect(cal, &Calibrator::progress, dlg, [dlg, bar](const QString &t, double f) {
        dlg->setLabelText(t);
        bar->setValue(int(f * 1000));
    });
    connect(dlg, &QProgressDialog::canceled, cal, &Calibrator::cancel);
    connect(cal, &Calibrator::finished, this, [this, cal, dlg, id](bool ok, const QString &summary) {
        m_calibrating = false;
        updateUndo();
        dlg->close();
        dlg->deleteLater();
        cal->deleteLater();
        m_live->setManualEnabled(true);
        if (ok) {
            if (CameraConfig *c = m_project.camera(id)) {
                const CameraConfig r = cal->result();
                c->cal = r.cal;
                c->rangeMin = r.rangeMin;
                c->rangeMax = r.rangeMax;
                if (auto *d2 = m_drivers.value(id)) d2->setConfig(*c);
            }
            setDirty();
            rebuildCameraList();
            m_timeline->update();
            m_curve->refresh();
            log(L("Calibration finished. It is kept in the project: save the project to use it next time\n%1", "速さを測りました。値はプロジェクトに入るので、次回も使うにはプロジェクトを保存してください\n%1").arg(summary));
            QMessageBox::information(this, L("Calibration finished", "速さを測りました"), summary);
        } else {
            log(L("Calibration failed: %1", "速さを測れませんでした：%1").arg(summary));
            QMessageBox::warning(this, L("Calibration failed", "速さを測れませんでした"), summary);
        }
    });
    cal->start({Pan, Tilt, Zoom, Focus});
}

// ------------------------------------------------------------------------- shots

Shot *MainWindow::currentShot()
{
    return m_shotIndex >= 0 && m_shotIndex < m_project.shots.size() ? &m_project.shots[m_shotIndex] : nullptr;
}

void MainWindow::rebuildShotList()
{
    const QSignalBlocker b(m_shotList);
    m_shotList->clear();
    for (const auto &s : m_project.shots) {
        auto *item = new QListWidgetItem(L("%1\nCameras: %2 · %3 s", "%1\n%2 台・%3 秒").arg(s.name).arg(s.tracks.size()).arg(s.duration(), 0, 'f', 1), m_shotList);
        item->setData(Qt::UserRole, s.id);
    }
    if (m_shotIndex >= 0) m_shotList->setCurrentRow(m_shotIndex);
    m_shotCount->setText(L("%1", "%1 件").arg(m_project.shots.size()));
    updateClock();
}

void MainWindow::selectShot(int index)
{
    if (m_exec->state() != Executor::State::Idle && index != m_shotIndex) m_exec->stop();
    m_shotIndex = (index >= 0 && index < m_project.shots.size()) ? index : -1;
    m_timeline->setShot(&m_project, m_shotIndex);
    m_timeline->setPlayhead(0);
    onSelectionChanged();
    if (m_showMode) standby();
}

void MainWindow::addShot()
{
    Shot s;
    s.id = newId();
    s.name = L("Preset %1", "プリセット %1").arg(m_project.shots.size() + 1);
    // Start with the camera selected in the list, if any.
    const QString cam = selectedCameraId();
    if (!cam.isEmpty()) {
        CameraTrack t;
        t.cameraId = cam;
        s.tracks.push_back(t);
    }
    m_project.shots.push_back(s);
    m_shotIndex = m_project.shots.size() - 1;
    rebuildShotList();
    selectShot(m_shotIndex);
    setDirty();
}

void MainWindow::duplicateShot()
{
    Shot *cur = currentShot();
    if (!cur) return;
    Shot s = *cur;
    s.id = newId();
    s.name = L("%1 (copy)", "%1 のコピー").arg(cur->name);
    m_project.shots.insert(m_shotIndex + 1, s);
    m_shotIndex += 1;
    rebuildShotList();
    selectShot(m_shotIndex);
    setDirty();
}

void MainWindow::removeShot()
{
    Shot *cur = currentShot();
    if (!cur) return;
    if (QMessageBox::question(this, L("Delete preset", "プリセットの削除"), L("Delete \"%1\"?", "「%1」を削除しますか？").arg(cur->name)) != QMessageBox::Yes)
        return;
    m_exec->stop();
    m_project.shots.removeAt(m_shotIndex);
    m_shotIndex = std::min<int>(m_shotIndex, m_project.shots.size() - 1);
    rebuildShotList();
    selectShot(m_shotIndex);
    setDirty();
}

// ------------------------------------------------------------------------- timeline

void MainWindow::onSelectionChanged()
{
    Shot *s = currentShot();
    const int ti = m_timeline->selectedTrack();
    CameraTrack *tr = (s && ti >= 0 && ti < s->tracks.size()) ? &s->tracks[ti] : nullptr;
    m_curve->setSegment(m_shotIndex, ti, m_timeline->selectedSegment());
    if (tr && (m_exec->state() == Executor::State::Idle || m_recording)) m_live->setDriver(m_drivers.value(tr->cameraId));
    m_live->setPointButtonsEnabled(s && m_live->driver() && !m_showMode, tr && m_timeline->selectedKey() >= 0 && !m_showMode);
    updateTarget();
}

void MainWindow::updateClock()
{
    const Shot *s = currentShot();
    const double total = s ? s->duration() : 0.0;
    const double t = std::clamp(m_timeline->playhead(), 0.0, total);
    const bool live = m_exec->state() == Executor::State::Running;
    m_shotTitle->setText(s ? s->name : L("No preset selected", "プリセットが選ばれていません"));
    m_elapsed->setText(clockText(t));
    m_remain->setText(clockText(total - t));
    m_total->setText(clockText(total));
    m_position->setValue(total > 0 ? int(std::lround(t / total * 1000)) : 0);
    setStyleProperty(m_elapsed, "live", live);
    setStyleProperty(m_position, "live", live);
    setStyleProperty(m_remain, "endingSoon", live && total - t <= 3.0);
}

void MainWindow::updateTarget()
{
    updateClock();
    // The move of the camera on the right: its points, the one it is heading for, and (unless it
    // is running) where it should be at the playhead.
    Shot *s = currentShot();
    const CameraTrack *tr = s && m_live->driver() ? s->trackFor(m_drivers.key(m_live->driver())) : nullptr;
    FramingView::Path path;
    if (!tr || tr->keys.isEmpty()) {
        m_live->setTarget({}, false);
        m_live->framing()->setPath(path);
        return;
    }
    using State = Executor::State;
    const State st = m_exec->state();
    const double t = st == State::Running ? m_exec->time() : m_timeline->playhead();
    const int n = int(tr->keys.size());
    path.moved = tr->enabled;
    for (const auto &k : tr->keys) path.points << k.v;
    for (int i = 0; n > 1 && i <= 60; ++i) path.way << tr->valuesAt(tr->startTime() + (tr->endTime() - tr->startTime()) * i / 60.0);
    if (st == State::Cueing) {
        path.next = 0;
    } else if (st == State::Ready) {
        path.next = std::min(1, n - 1);
    } else if (st == State::Settling) {
        path.next = n - 1;
    } else if (st == State::Running || m_previewTimer->isActive()) {
        path.next = 0;
        while (path.next < n && tr->keys[path.next].t <= t) ++path.next;  // n: this camera has arrived
    }
    m_live->framing()->setPath(path);
    m_live->setTarget(tr->valuesAt(t), st == State::Idle || st == State::Following);
}

void MainWindow::addTrack()
{
    Shot *s = currentShot();
    if (!s) return;
    QMenu menu(this);
    for (const auto &c : m_project.cameras) {
        bool already = false;
        for (const auto &t : s->tracks) already = already || t.cameraId == c.id;
        QAction *a = menu.addAction(c.name);
        a->setEnabled(!already);
        a->setData(c.id);
    }
    if (menu.isEmpty()) {
        QMessageBox::information(this, L("Add camera", "カメラを追加"), L("Add a camera under CAMERAS on the left first", "先に左の「カメラ」でカメラを登録してください"));
        return;
    }
    QAction *chosen = menu.exec(QCursor::pos());
    if (!chosen) return;
    CameraTrack t;
    t.cameraId = chosen->data().toString();
    s->tracks.push_back(t);
    m_timeline->refresh();
    m_timeline->select(s->tracks.size() - 1, -1, -1);
    setDirty();
}

void MainWindow::alignCameras()
{
    Shot *s = currentShot();
    const int ref = m_timeline->selectedTrack();
    if (!s || !canEdit() || ref < 0 || ref >= s->tracks.size()) return;
    const CameraConfig *c = std::as_const(m_project).camera(s->tracks[ref].cameraId);
    const double before = s->duration();
    const Shot::Alignment r = s->alignTo(ref, m_project);
    if (r.matched + r.scaled == 0) {
        log(L("There is no other camera with two or more points to align", "そろえる相手（点が 2 つ以上あるほかのカメラ）がありません"));
        return;
    }
    log(L("Aligned with %1: %2 cameras", "%1 にそろえました：%2 台").arg(c ? c->name : QString()).arg(r.matched + r.scaled));
    if (r.scaled > 0)
        log(L("%1 of them have another number of points: only start and end match. Use the same number of points to match the curves as well", "そのうち %1 台は点の数が違うので、スタートとエンドの時刻だけをそろえました。カーブもそろえるには、点の数を同じにしてください").arg(r.scaled));
    if (r.stretched)
        log(L("Not every camera is fast enough: the preset was made longer for all of them, %1 s → %2 s", "速さが足りないカメラがあるので、全カメラの時間をそろえて延ばしました（%1 秒 → %2 秒）").arg(before, 0, 'f', 1).arg(s->duration(), 0, 'f', 1));
    m_timeline->refresh();
    m_timeline->update();
    m_curve->refresh();
    setDirty();
}

void MainWindow::removeTrack(int track)
{
    Shot *s = currentShot();
    if (!s || track < 0 || track >= s->tracks.size()) return;
    const CameraConfig *c = m_project.camera(s->tracks[track].cameraId);
    if (QMessageBox::question(this, L("Remove camera", "カメラを外す"),
                              L("Remove the moves of \"%1\" from this preset?", "このプリセットから「%1」の動きを外しますか？").arg(c ? c->name : QString()))
        != QMessageBox::Yes)
        return;
    s->tracks.removeAt(track);
    m_timeline->refresh();
    m_timeline->select(std::min<int>(track, s->tracks.size() - 1), -1, -1);
    setDirty();
}

bool MainWindow::readCamera(const QString &cameraId, ChValues *out)
{
    CameraDriver *d = m_drivers.value(cameraId);
    const CameraConfig *c = m_project.camera(cameraId);
    if (!d || !d->isOnline()) {
        QMessageBox::warning(this, L("Cannot read the position", "位置を読めません"),
                             L("%1 is not connected, so its current position cannot be read", "%1 につながっていないので、今の位置を読めません").arg(c ? c->name : QString()));
        return false;
    }
    bool all = true;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        (*out)[ch] = d->value(ch);
        if (isLookChannel(ch)) {
            if (!d->hasValue(ch)) (*out)[ch] = std::numeric_limits<double>::quiet_NaN();
            continue;
        }
        all = all && d->hasValue(ch);
    }
    if (!all) {
        // Iris or focus may not answer on some cameras: fill what is missing with 0 and say so.
        QStringList missing;
        for (int ch = 0; ch < kChannelCount; ++ch)
            if (!isLookChannel(ch) && !d->hasValue(ch)) missing << channelName(ch);
        log(L("%1: no value received yet for %2", "%1：%2 の値がまだ届いていません").arg(c ? c->name : QString(), missing.join(L(", ", "・"))));
        if (!d->hasValue(Pan)) return false;
    }
    return true;
}

void MainWindow::fillUnknownLook(int track)
{
    Shot *s = currentShot();
    if (!s || track < 0 || track >= s->tracks.size()) return;
    CameraTrack &tr = s->tracks[track];
    ChValues cur;
    cur.fill(std::numeric_limits<double>::quiet_NaN());
    if (const CameraDriver *d = m_drivers.value(tr.cameraId))
        for (int ch = ColorTemp; ch < kChannelCount; ++ch)
            if (d->hasValue(ch)) cur[ch] = d->value(ch);
    if (tr.fillUnknown(cur)) tr.applySmoothKeys();
}

void MainWindow::addKey(int track, double t)
{
    Shot *s = currentShot();
    if (!s || track < 0 || track >= s->tracks.size()) return;
    CameraTrack &tr = s->tracks[track];
    // A point already at this time: update it instead of adding a second one.
    for (int k = 0; k < tr.keys.size(); ++k) {
        if (std::abs(tr.keys[k].t - t) < 0.05) {
            updateKey(track, k);
            return;
        }
    }
    Keyframe k;
    k.t = t;
    if (!readCamera(tr.cameraId, &k.v)) return;
    const int idx = tr.insertKey(k);
    fillUnknownLook(track);
    tr.applySmoothKeys();
    m_timeline->refresh();
    m_timeline->select(track, idx, -1);
    setDirty();
}

void MainWindow::addKeyFromLive()
{
    Shot *s = currentShot();
    CameraDriver *d = m_live->driver();
    if (!s || !d) return;
    const QString camId = m_drivers.key(d);
    int track = -1;
    for (int i = 0; i < s->tracks.size(); ++i)
        if (s->tracks[i].cameraId == camId) track = i;
    if (track < 0) {
        CameraTrack t;
        t.cameraId = camId;
        s->tracks.push_back(t);
        track = s->tracks.size() - 1;
        m_timeline->refresh();
    }
    double t = m_timeline->playhead();
    const CameraTrack &tr = s->tracks[track];
    // With the playhead on an existing point or at 0 of a non-empty track, append 3 s after the last point.
    if (!tr.keys.isEmpty() && t <= tr.keys.last().t + 0.05 && std::abs(t - tr.keys.last().t) < 0.05)
        t = tr.keys.last().t + 3.0;
    else if (!tr.keys.isEmpty() && t < 0.05)
        t = tr.keys.last().t + 3.0;
    addKey(track, t);
    m_timeline->setPlayhead(t);
}

void MainWindow::updateKey(int track, int key)
{
    Shot *s = currentShot();
    if (!s || track < 0 || track >= s->tracks.size()) return;
    CameraTrack &tr = s->tracks[track];
    if (key < 0 || key >= tr.keys.size()) return;
    ChValues v;
    if (!readCamera(tr.cameraId, &v)) return;
    tr.keys[key].v = v;
    fillUnknownLook(track);
    tr.applySmoothKeys();
    m_timeline->refresh();
    m_curve->refresh();
    setDirty();
}

void MainWindow::gotoKey(int track, int key)
{
    Shot *s = currentShot();
    if (!s || track < 0 || track >= s->tracks.size()) return;
    const CameraTrack &tr = s->tracks[track];
    if (key < 0 || key >= tr.keys.size()) return;
    CameraDriver *d = m_drivers.value(tr.cameraId);
    if (!d || !d->isOnline()) return;
    const ChValues &v = tr.keys[key].v;
    const auto &cal = d->config().cal;
    d->gotoPanTilt(v[Pan], v[Tilt], std::max(1, int(cal[Pan].speeds.size() / 2)), std::max(1, int(cal[Tilt].speeds.size() / 2)));
    d->gotoZoom(v[Zoom]);
    d->prepareModes(tr.enabled);
    if (tr.enabled[Focus]) d->gotoFocus(v[Focus]);
    for (int ch = Iris; ch < kChannelCount; ++ch)
        if (tr.enabled[ch] && std::isfinite(v[ch])) d->setPoint(ch, v[ch]);
    m_timeline->setPlayhead(tr.keys[key].t);
}

void MainWindow::deleteKey(int track, int key)
{
    Shot *s = currentShot();
    if (!s || track < 0 || track >= s->tracks.size()) return;
    CameraTrack &tr = s->tracks[track];
    if (key < 0 || key >= tr.keys.size()) return;
    tr.removeKey(key);
    tr.applySmoothKeys();
    m_timeline->refresh();
    m_timeline->select(track, -1, -1);
    setDirty();
}

// ------------------------------------------------------------------------- running

void MainWindow::cue()
{
    Shot *s = currentShot();
    if (!s) return;
    if (m_previewTimer->isActive()) togglePreview();
    if (m_showEnd) {  // run mode: the last preset once more
        m_showEnd = false;
        updateShowInfo();
    }
    log(L("Moving to the start of \"%1\"", "「%1」のスタート位置へ動かします").arg(s->name));
    m_exec->cue(*s);
}

void MainWindow::take()
{
    if (m_showMode) go();
    else runShot();
}

void MainWindow::runShot()
{
    Shot *s = currentShot();
    if (!s) return;
    if (m_previewTimer->isActive()) togglePreview();
    for (const auto &t : s->tracks) {
        if (t.keys.size() < 2) {
            const CameraConfig *c = m_project.camera(t.cameraId);
            log(L("%1 has fewer than 2 points, so it will not move", "%1 は点が 2 つ未満なので動きません").arg(c ? c->name : QString()));
        }
    }
    if (m_recArmed && s->duration() <= 0.0) {
        QMessageBox::information(this, L("Record automation", "オートメーションの記録"),
                                 L("Add two or more points first: they set the length of the recording. For a still camera, use two points at the same position.",
                                   "先に点を 2 つ以上作ってください。記録する長さは点の時刻で決まります。カメラを動かさない場合は、同じ位置で 2 つ作ります。"));
        return;
    }
    log(L("Running \"%1\"", "「%1」を実行します").arg(s->name));
    m_exec->take(*s);
}

void MainWindow::stopAll()
{
    if (m_previewTimer->isActive()) togglePreview();
    m_timeline->cancelDrag();  // the cameras stay stopped although the mouse button is still down
    m_exec->stop();
    // Also stop cameras moved by hand or by "go to point".
    for (auto *d : m_drivers)
        if (d->isOnline()) d->stopAll();
    log(L("Stopped", "停止しました"));
}

// --- touch mode and run mode

void MainWindow::setTouchMode(bool on)
{
    m_touchMode = on && !m_showMode;
    if (!m_touchMode) m_exec->followEnd();
    updateModes();
}

void MainWindow::jumpToKey(int dir)
{
    const auto st = m_exec->state();
    if (st != Executor::State::Idle && st != Executor::State::Ready && st != Executor::State::Following) return;
    if (m_previewTimer->isActive()) togglePreview();
    m_timeline->jumpToKey(dir);
}

void MainWindow::setShowMode(bool on)
{
    const auto st = m_exec->state();
    if (on && !m_showMode) {
        const int first = m_shotIndex >= 0 ? m_shotIndex : nextShot(0);
        if (first < 0 || (st != Executor::State::Idle && st != Executor::State::Ready)) {
            log(first < 0 ? L("There is no preset to run", "実行できるプリセットがありません")
                          : L("Run mode can be entered once the cameras have stopped", "カメラが止まってから、プリセット実行モードに入ってください"));
            updateModes();  // the button changed by itself
            return;
        }
        if (m_previewTimer->isActive()) togglePreview();
        setRecordArm(false);
        m_touchMode = false;
        m_showMode = true;
        m_showEnd = false;
        updateModes();
        m_shotList->setFocus();  // the arrow keys choose a preset
        log(L("Run mode: Enter goes to the start, Enter again runs the preset", "プリセット実行モード：Enter でスタート位置へ、もう一度 Enter で実行します"));
        if (first != m_shotIndex) goShot(first);
        else standby();
    } else if (!on && m_showMode) {
        m_showMode = false;
        m_showEnd = false;
        updateModes();
    } else {
        updateModes();
    }
    onSelectionChanged();
}

void MainWindow::updateModes()
{
    if (!m_actGo) return;  // the window is being built
    const auto st = m_exec->state();
    const bool still = st == Executor::State::Idle || st == Executor::State::Ready;
    m_btnTouch->setChecked(m_touchMode);
    m_actTouch->setChecked(m_touchMode);
    m_btnTouch->setEnabled(!m_showMode);
    m_actTouch->setEnabled(!m_showMode);
    m_btnShow->setChecked(m_showMode);
    m_actShow->setChecked(m_showMode);
    m_actGo->setEnabled(m_showMode);
    m_autoNext->setVisible(m_showMode);
    m_showBar->setVisible(m_showMode);
    m_btnRec->setEnabled(!m_showMode);
    m_btnPreview->setEnabled(st == Executor::State::Idle && !m_showMode);
    for (auto *b : m_editButtons) b->setEnabled(!m_showMode);
    m_curve->setEnabled(!m_showMode);
    m_timeline->setEditable(still && !m_showMode);
    m_timeline->setTouchMode(m_touchMode, still || st == Executor::State::Following);

    // On the way to the start another preset can still be chosen.
    const bool choose = still || (m_showMode && st == Executor::State::Cueing && !m_exec->startsWhenReady());
    if (!choose && m_shotList->isEnabled()) {
        m_listHadFocus = m_shotList->hasFocus();
        if (m_listHadFocus) m_timeline->setFocus();  // not on to the next button
    }
    const bool back = choose && !m_shotList->isEnabled() && m_listHadFocus && m_timeline->hasFocus();
    m_shotList->setEnabled(choose);
    if (back) m_shotList->setFocus();
    updateShowInfo();
    updateUndo();
}

void MainWindow::updateShowInfo()
{
    const Shot *s = currentShot();
    if (!m_showMode || !s) return;
    const int next = nextShot(m_shotIndex + 1);
    const bool automatic = m_autoNext->isChecked();
    if (m_showEnd) {
        if (!automatic) {
            m_showNow->setText(L("Finished: %1", "終了：%1").arg(s->name));
            m_showNext->setText(L("Choose the next preset in the list", "次のプリセットを一覧で選んでください"));
        } else {
            m_showNow->setText(L("All presets have been run", "最後のプリセットまで終わりました"));
            m_showNext->setText(L("Enter: back to the first preset", "Enter：最初のプリセットに戻る"));
        }
        return;
    }
    QString now;
    switch (m_exec->state()) {
    case Executor::State::Cueing: now = L("Moving to the start: %1", "スタート位置へ移動中：%1"); break;
    case Executor::State::Ready: now = L("Enter: run %1", "Enter で実行：%1"); break;
    case Executor::State::Running:
    case Executor::State::Settling: now = L("Running: %1", "実行中：%1"); break;
    default: now = L("Enter: go to the start of %1", "Enter でスタート位置へ：%1"); break;
    }
    m_showNow->setText(now.arg(s->name));
    m_showNext->setText(!automatic ? L("Next: your choice", "次：自分で選ぶ")
                        : next >= 0 ? L("Next: %1", "次：%1").arg(m_project.shots[next].name) : L("Next: none (last preset)", "次：なし（最後のプリセット）"));
}

int MainWindow::nextShot(int from) const
{
    for (int i = std::max(0, from); i < m_project.shots.size(); ++i)
        for (const auto &t : m_project.shots[i].tracks)
            if (!t.keys.isEmpty()) return i;
    return -1;
}

void MainWindow::goShot(int index)
{
    {
        const QSignalBlocker b(m_shotList);
        m_shotList->setCurrentRow(index);
    }
    selectShot(index);
}

void MainWindow::standby()
{
    m_showEnd = false;
    updateShowInfo();
}

void MainWindow::presetDone()
{
    if (m_autoNext->isChecked()) {
        advance();
        return;
    }
    m_showEnd = true;
    updateShowInfo();
}

bool MainWindow::advance()
{
    const int next = nextShot(m_shotIndex + 1);
    if (next < 0) {
        m_showEnd = true;
        updateShowInfo();
        log(L("That was the last preset", "最後のプリセットまで終わりました"));
        return false;
    }
    goShot(next);
    log(L("Next: \"%1\". Press Enter to go to its start", "次は「%1」です。Enter でスタート位置へ動きます").arg(currentShot()->name));
    return true;
}

void MainWindow::go()
{
    if (!m_showMode) return;
    using State = Executor::State;
    const State st = m_exec->state();
    if (st == State::Running || st == State::Cueing) return;  // one step at a time
    if (m_showEnd) {
        const int first = m_autoNext->isChecked() ? nextShot(0) : -1;
        if (first >= 0) goShot(first);
        else log(L("Choose the next preset in the list", "次のプリセットを一覧で選んでください"));
        return;
    }
    if (st == State::Ready) {
        runShot();
        return;
    }
    // Still correcting the last bit at the end: go on to the next preset.
    if (st == State::Settling && (!m_autoNext->isChecked() || !advance())) return;
    cue();
}

void MainWindow::setRecordArm(bool on)
{
    const auto st = m_exec->state();
    if ((st != Executor::State::Idle && st != Executor::State::Ready) || (on && m_showMode)) return;
    m_recArmed = on;
    setStyleProperty(m_btnRec, "live", on);
    if (on) {
        m_live->showPicturePage();
        log(L("Ready to record. Choose the white balance mode, then press Run and change the values on the right", "記録の準備ができました。ホワイトバランスの種類を選んでから「実行」を押し、右で値を操作してください"));
    }
}

void MainWindow::finishRecording()
{
    m_recording = false;
    m_live->setRecording(false);
    Shot *s = currentShot();
    QStringList names;
    for (auto it = m_rec.cbegin(); s && it != m_rec.cend(); ++it) {
        CameraTrack *tr = s->trackFor(it.key());
        if (!tr) continue;
        for (int ch = Iris; ch < kChannelCount; ++ch) {
            if (it.value()[ch].isEmpty()) continue;
            tr->writeAutomation(ch, it.value()[ch], s->duration(), m_recBefore.value(it.key())[ch]);
            names << channelName(ch);
        }
        fillUnknownLook(int(tr - s->tracks.data()));
    }
    m_rec.clear();
    m_recArmed = false;
    setStyleProperty(m_btnRec, "live", false);
    if (names.isEmpty()) {
        log(L("Nothing was changed, so nothing was recorded", "操作がなかったので、何も記録していません"));
        return;
    }
    log(L("Recorded: %1. Run the preset to repeat it", "記録しました：%1。「実行」で同じように変わります").arg(names.join(L(", ", "・"))));
    m_timeline->refresh();
    m_curve->refresh();
    setDirty();
}

void MainWindow::onExecutorState(Executor::State st)
{
    if (st == Executor::State::Running && m_recArmed) {
        m_rec.clear();
        m_recBefore.clear();
        for (auto it = m_drivers.cbegin(); it != m_drivers.cend(); ++it) {
            ChValues v;
            for (int ch = 0; ch < kChannelCount; ++ch)
                v[ch] = it.value()->hasValue(ch) ? it.value()->value(ch) : std::numeric_limits<double>::quiet_NaN();
            m_recBefore.insert(it.key(), v);
        }
        m_recording = true;
        m_live->setRecording(true);
    } else if (m_recording && (st == Executor::State::Settling || st == Executor::State::Idle)) {
        finishRecording();
    }
    const bool busy = st != Executor::State::Idle && st != Executor::State::Ready;
    m_live->setManualEnabled(!busy);
    m_cameraList->setEnabled(!busy);
    updateModes();
    QString text, tone;
    switch (st) {
    case Executor::State::Idle: text = L("Standby", "待機中"); break;
    case Executor::State::Cueing: text = L("Moving to start", "スタート位置へ移動中"); tone = QStringLiteral("busy"); break;
    case Executor::State::Ready: text = L("Ready at start", "スタート位置で準備完了"); tone = QStringLiteral("ready"); break;
    case Executor::State::Running: text = m_recording ? L("● Recording", "● 記録中") : L("Running", "実行中"); tone = QStringLiteral("live"); break;
    case Executor::State::Settling: text = L("Settling at end", "エンド位置の仕上げ中"); tone = QStringLiteral("busy"); break;
    case Executor::State::Following: text = L("Following the timeline", "タイムラインに合わせて移動中"); tone = QStringLiteral("busy"); break;
    }
    m_stateLabel->setText(text);
    setStyleProperty(m_stateLabel, "tone", tone);
    const bool live = st == Executor::State::Running;
    setStyleProperty(m_runTag, "live", live);
    setStyleProperty(m_btnTake, "live", live);
    setStyleProperty(m_btnCue, "active", st == Executor::State::Cueing || st == Executor::State::Ready);
    updateTarget();
}

void MainWindow::togglePreview()
{
    if (m_previewTimer->isActive()) {
        m_previewTimer->stop();
        updateTarget();
        m_actPreview->setText(L("Preview (cameras do not move)", "プレビュー（カメラは動かさない）"));
        setStyleProperty(m_btnPreview, "active", false);
        return;
    }
    if (!currentShot() || m_showMode || m_exec->state() != Executor::State::Idle) return;
    m_previewStart = nowSec();
    m_previewTimer->start();
    m_actPreview->setText(L("Stop preview", "プレビューを止める"));
    setStyleProperty(m_btnPreview, "active", true);
}

} // namespace fh
