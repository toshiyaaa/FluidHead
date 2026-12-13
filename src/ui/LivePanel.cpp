#include "ui/LivePanel.h"
#include "core/Lang.h"

#include "drivers/CameraDriver.h"
#include "ui/FramingView.h"
#include "ui/LookPanel.h"
#include "ui/PadWidget.h"
#include "ui/QuickPanel.h"
#include "ui/Style.h"
#include "ui/Theme.h"

#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QButtonGroup>
#include <QPushButton>
#include <QStackedWidget>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

namespace fh {
namespace {

// Stick position (0..1) to a level index: gentle near the centre for fine framing.
int levelFor(double m, int levels)
{
    if (m < 0.04 || levels <= 0) return 0;
    return std::clamp(int(std::ceil(m * m * levels)), 1, levels);
}

QSlider *springSlider(QWidget *parent)
{
    auto *s = new QSlider(Qt::Horizontal, parent);
    s->setRange(-100, 100);
    s->setValue(0);
    QObject::connect(s, &QSlider::sliderReleased, s, [s] { s->setValue(0); });
    return s;
}

} // namespace

LivePanel::LivePanel(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(4);

    auto *head = new QHBoxLayout;
    head->addWidget(makeLabel(L("CONTROL", "カメラ操作"), "deckTag", this));
    m_title = makeLabel(L("No camera selected", "カメラが選ばれていません"), "heading", this);
    m_state = makeLabel(QString(), "state", this);
    head->addSpacing(4);
    head->addWidget(m_title, 1);
    head->addWidget(m_state);
    lay->addLayout(head);

    m_framing = new FramingView(this);
    m_framing->setFixedHeight(96);
    lay->addWidget(m_framing);

    // Current values like a meter strip: head and lens above, picture below.
    lay->addWidget(makeSection(L("Current values", "今の値"), this));
    auto *vals = makePanel(this, "inset");
    auto *vl = new QGridLayout(vals);
    vl->setContentsMargins(6, 5, 6, 5);
    vl->setHorizontalSpacing(4);
    vl->setVerticalSpacing(1);
    auto *lookGrid = new QGridLayout;
    lookGrid->setHorizontalSpacing(2);
    lookGrid->setVerticalSpacing(0);
    lookGrid->setContentsMargins(0, 4, 0, 0);
    for (int ch = 0; ch < kChannelCount; ++ch) {
        const bool look = isLookChannel(ch);
        m_values[ch] = makeLabel(QStringLiteral("—"), look ? "valueSmall" : "value", vals);
        m_values[ch]->setAlignment(Qt::AlignCenter);
        auto *name = new QLabel(look ? channelShort(ch) : channelName(ch), vals);
        name->setToolTip(channelName(ch));
        m_values[ch]->setToolTip(channelName(ch));
        name->setAlignment(Qt::AlignCenter);
        name->setStyleSheet(QStringLiteral("color: %1; font-size: 11px").arg(channelColor(ch).name()));
        QGridLayout *g = look ? lookGrid : vl;
        const int col = look ? (ch - ColorTemp) % 6 : ch, line = look ? (ch - ColorTemp) / 6 * 2 : 0;
        g->addWidget(name, line, col);
        g->addWidget(m_values[ch], line + 1, col);
        g->setColumnStretch(col, 1);
    }
    vl->addLayout(lookGrid, 2, 0, 1, 5);
    lay->addWidget(vals);

    lay->addWidget(makeSection(L("Manual control", "手動で操作"), this));
    // Three pages: head and lens, picture, exposure.
    auto *tabs = new QHBoxLayout;
    auto *tabGroup = new QButtonGroup(this);
    auto *pages = new QStackedWidget(this);
    const auto addTab = [&](const QString &text, int page) {
        auto *b = new QPushButton(text, this);
        b->setProperty("kind", QStringLiteral("tab"));
        b->setCheckable(true);
        b->setChecked(page == 0);
        tabGroup->addButton(b);
        tabs->addWidget(b, 1);
        connect(b, &QPushButton::clicked, pages, [pages, page] { pages->setCurrentIndex(page); });
        return b;
    };
    addTab(L("PTZ / lens", "PTZ・レンズ"), 0);
    m_pictureTab = addTab(L("Picture", "色・画質"), 1);
    m_exposureTab = addTab(L("Exposure", "露出"), 2);
    lay->addLayout(tabs);
    auto *ctl = new QWidget(pages);
    m_look = new LookPanel(LookPanel::Page::Picture, pages);
    m_expo = new LookPanel(LookPanel::Page::Exposure, pages);
    pages->addWidget(ctl);
    pages->addWidget(m_look);
    pages->addWidget(m_expo);
    connect(m_look, &LookPanel::touched, this, &LivePanel::valueTouched);
    connect(m_expo, &LookPanel::touched, this, &LivePanel::valueTouched);
    connect(m_look, &LookPanel::modeChosen, this, &LivePanel::modeChosen);
    connect(m_expo, &LookPanel::modeChosen, this, &LivePanel::modeChosen);
    auto *cl = new QVBoxLayout(ctl);
    cl->setContentsMargins(0, 0, 0, 0);
    m_pad = new PadWidget(ctl);
    m_pad->setFixedHeight(120);
    cl->addWidget(m_pad);
    connect(m_pad, &PadWidget::moved, this, &LivePanel::onPad);
    m_home = new QPushButton(L("Home position", "ホームに戻る"), ctl);
    m_home->setToolTip(L("Turns the camera back to its home position (pan and tilt). Some cameras, like the FMK20SDI, zoom out as well. Esc stops it", "カメラをホームポジション（パン・チルトの正面）へ戻します。FMK20SDI のように、ズームも広角に戻る機種があります。Esc で止まります"));
    m_home->setFocusPolicy(Qt::NoFocus);  // Space must not move the camera by accident
    connect(m_home, &QPushButton::clicked, this, [this] { if (m_drv && m_manual) m_drv->gotoHome(); });
    cl->addWidget(m_home);

    auto *form = new QFormLayout;
    m_zoom = springSlider(ctl);
    m_zoom->setToolTip(L("Left for wide, right for tele. Stops when released", "左でワイド、右でテレ。離すと止まります"));
    connect(m_zoom, &QSlider::valueChanged, this, &LivePanel::onZoom);
    form->addRow(L("Zoom", "ズーム"), m_zoom);
    m_focus = springSlider(ctl);
    m_focus->setToolTip(L("Left for near, right for far (in manual focus). Stops when released", "左で近く、右で遠く（マニュアルフォーカスのとき）。離すと止まります"));
    connect(m_focus, &QSlider::valueChanged, this, &LivePanel::onFocus);
    form->addRow(L("Focus", "フォーカス"), m_focus);
    auto *fm = new QHBoxLayout;
    m_af = new QPushButton(QStringLiteral("AF"), ctl);
    m_mf = new QPushButton(QStringLiteral("MF"), ctl);
    m_af->setToolTip(L("Switch to auto focus", "オートフォーカスにする"));
    m_mf->setToolTip(L("Switch to manual focus (needed to include focus in a move)", "マニュアルフォーカスにする（フォーカスを動きに入れるときはこちら）"));
    connect(m_af, &QPushButton::clicked, this, [this] { if (m_drv) m_drv->setFocusManual(false); });
    connect(m_mf, &QPushButton::clicked, this, [this] { if (m_drv) m_drv->setFocusManual(true); });
    fm->addWidget(m_af);
    fm->addWidget(m_mf);
    fm->addStretch();
    form->addRow(QString(), fm);
    cl->addLayout(form);
    lay->addWidget(pages);

    lay->addWidget(makeSection(L("Points", "点にする"), this));
    auto *pts = new QWidget(this);
    auto *pl = new QVBoxLayout(pts);
    pl->setContentsMargins(0, 0, 0, 0);
    pl->setSpacing(4);
    m_add = new QPushButton(L("Add current position as a point", "今の位置を点として追加"), pts);
    m_add->setToolTip(L("Creates a point at the playhead with this camera's current position (the first point is the start, the last is the end)", "再生ヘッドの時刻に、このカメラの今の位置で点を作ります（最初の点がスタート、最後の点がエンド）"));
    m_update = new QPushButton(L("Update point", "点を今の位置に"), pts);
    m_update->setToolTip(L("Gives the selected point the current position of the camera", "選んだ点を、カメラの今の位置に変えます"));
    m_goto = new QPushButton(L("Go to point", "点へ動かす"), pts);
    m_goto->setToolTip(L("Moves the camera to the selected point", "選んだ点へカメラを動かします"));
    connect(m_add, &QPushButton::clicked, this, &LivePanel::addPointRequested);
    connect(m_update, &QPushButton::clicked, this, &LivePanel::updatePointRequested);
    connect(m_goto, &QPushButton::clicked, this, &LivePanel::gotoPointRequested);
    pl->addWidget(m_add);
    auto *selected = new QHBoxLayout;
    selected->addWidget(m_update, 1);
    selected->addWidget(m_goto, 1);
    pl->addLayout(selected);
    lay->addWidget(pts);
    m_quick = new QuickPanel(10, 5, false, this);
    lay->addWidget(m_quick);
    lay->addStretch();

    m_poll = new QTimer(this);
    m_poll->setInterval(150);
    connect(m_poll, &QTimer::timeout, this, [this] {
        if (m_drv && m_drv->isOnline()) {
            for (int ch = 0; ch < ColorTemp; ++ch) m_drv->requestPosition(ch);
            // Picture values change rarely: two per round, and none during a move, where the
            // position reports matter more.
            if (m_manual) {
                for (int i = 0; i < 2; ++i) {
                    if (m_lookPoll < kChannelCount) m_drv->requestPosition(m_lookPoll);
                    else m_drv->requestExposure();
                    m_lookPoll = m_lookPoll < kChannelCount ? m_lookPoll + 1 : int(ColorTemp);
                }
            }
        }
        refresh();
    });
    m_poll->start();
    setDriver(nullptr);
}

void LivePanel::setDriver(CameraDriver *driver)
{
    if (m_drv == driver) return;
    if (m_drv) {
        if (m_sentPan || m_sentTilt) m_drv->drivePanTilt(0, 0);
        disconnect(m_drv, nullptr, this, nullptr);
    }
    m_drv = driver;
    m_look->setDriver(driver);
    m_expo->setDriver(driver);
    m_sentPan = m_sentTilt = 0;
    if (m_drv) {
        connect(m_drv, &CameraDriver::onlineChanged, this, &LivePanel::refresh);
    }
    refresh();
}

void LivePanel::setManualEnabled(bool on)
{
    m_manual = on;
    refresh();
}

void LivePanel::setRecording(bool on)
{
    m_recording = on;
    refresh();
}

void LivePanel::finishValues()
{
    m_look->finish();
    m_expo->finish();
}

void LivePanel::showPicturePage()
{
    m_pictureTab->click();
}

void LivePanel::showExposurePage()
{
    m_exposureTab->click();
}

void LivePanel::setPointButtonsEnabled(bool add, bool selected)
{
    m_add->setEnabled(add);
    m_update->setEnabled(selected);
    m_goto->setEnabled(selected);
}

void LivePanel::setTarget(const ChValues &v, bool show)
{
    m_framing->setTarget(v, show);
}

bool LivePanel::currentValues(ChValues *out) const
{
    if (!m_drv) return false;
    bool all = true;
    for (int ch = 0; ch < kChannelCount; ++ch) {
        (*out)[ch] = m_drv->value(ch);
        all = all && m_drv->hasValue(ch);
    }
    return all;
}

void LivePanel::refresh()
{
    const bool online = m_drv && m_drv->isOnline();
    if (m_drv) {
        m_framing->setCamera(m_drv->config());
    }
    m_title->setText(m_drv ? m_drv->config().name : L("No camera selected", "カメラが選ばれていません"));
    m_state->setText(!m_drv ? QString() : online ? L("Online", "接続中") : L("Offline", "未接続"));
    m_state->setVisible(m_drv != nullptr);
    setStyleProperty(m_state, "tone", online ? QStringLiteral("ready") : QString());
    const bool manual = online && m_manual;
    for (QWidget *w : {static_cast<QWidget *>(m_pad), static_cast<QWidget *>(m_zoom), static_cast<QWidget *>(m_focus),
                       static_cast<QWidget *>(m_home), static_cast<QWidget *>(m_af), static_cast<QWidget *>(m_mf)})
        w->setEnabled(manual);
    const auto missing = [this](int ch) { return m_drv && m_drv->config().unsupported[ch]; };
    if (missing(Zoom)) m_zoom->setEnabled(false);
    if (missing(Focus))
        for (QWidget *w : {static_cast<QWidget *>(m_focus), static_cast<QWidget *>(m_af), static_cast<QWidget *>(m_mf)}) w->setEnabled(false);
    const bool values = online && (m_manual || m_recording);

    ChValues v{};
    ChFlags known{};
    for (int ch = 0; ch < kChannelCount; ++ch) {
        known[ch] = m_drv && m_drv->hasValue(ch) && !missing(ch);
        v[ch] = known[ch] ? m_drv->value(ch) : 0.0;
        m_values[ch]->setText(known[ch] ? QString::number(std::lround(v[ch])) : QStringLiteral("—"));
    }
    m_look->refresh(values, manual);
    m_expo->refresh(values, manual);
    m_framing->setCurrent(v, known);
}

void LivePanel::onPad(double x, double y)
{
    if (!m_drv || !m_manual) return;
    const auto &cal = m_drv->config().cal;
    // The stick means right / up, not "value increases": undo the calibrated inversion.
    if (m_drv->config().reversePan != cal[Pan].inverted) x = -x;
    if (m_drv->config().reverseTilt != cal[Tilt].inverted) y = -y;
    const int p = (x >= 0 ? 1 : -1) * levelFor(std::abs(x), int(cal[Pan].speeds.size()));
    const int t = (y >= 0 ? 1 : -1) * levelFor(std::abs(y), int(cal[Tilt].speeds.size()));
    if (p == m_sentPan && t == m_sentTilt) return;
    m_sentPan = p;
    m_sentTilt = t;
    m_drv->drivePanTilt(p, t);
}

void LivePanel::onZoom(int v)
{
    if (!m_drv || !m_manual) return;
    if (m_drv->config().reverseZoom != m_drv->config().cal[Zoom].inverted) v = -v;
    const int n = m_drv->config().cal[Zoom].speeds.size();
    m_drv->driveZoom((v >= 0 ? 1 : -1) * levelFor(std::abs(v) / 100.0, n));
}

void LivePanel::onFocus(int v)
{
    if (!m_drv || !m_manual) return;
    if (m_drv->config().cal[Focus].inverted) v = -v;
    const int n = m_drv->config().cal[Focus].speeds.size();
    m_drv->driveFocus((v >= 0 ? 1 : -1) * levelFor(std::abs(v) / 100.0, n));
}

} // namespace fh
