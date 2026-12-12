#include "ui/LookPanel.h"

#include "core/Lang.h"
#include "ui/Style.h"
#include "ui/Theme.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

namespace fh {
namespace {

constexpr WhiteBalance kModes[4] = {WhiteBalance::Auto, WhiteBalance::OnePush, WhiteBalance::Temperature, WhiteBalance::Manual};

// After a change by the user, reports on their way still carry the old value.
constexpr double kHoldAfterChange = 1.5;

constexpr int kGlideMs = 30;
// Part of the remaining way per step, and the most per step as a part of the whole range.
constexpr double kGlide = 0.18, kGlideMax = 0.04;

} // namespace

LookPanel::LookPanel(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(8);

    lay->addWidget(makeLabel(L("White balance", "ホワイトバランス"), "muted", this));
    auto *wb = new QHBoxLayout;
    wb->setSpacing(4);
    const QString names[4] = {L("Auto", "オート"), L("One push", "ワンプッシュ"), L("Temp", "色温度"), L("Manual", "手動")};
    const QString tips[4] = {
        L("The camera adjusts the white balance by itself", "カメラが自動でホワイトバランスを合わせます"),
        L("Show a white object to the camera, then press: the camera measures once and keeps the result", "カメラに白いものを映してから押すと、一度だけ測って固定します"),
        L("Fixed color temperature (2400-7100 K). Can be changed during a move", "色温度で固定します（2400〜7100 K）。動きの中で変えられます"),
        L("Set with R gain and B gain. Can be changed during a move", "R ゲインと B ゲインで合わせます。動きの中で変えられます")};
    for (int i = 0; i < 4; ++i) {
        m_wb[i] = new QPushButton(names[i], this);
        m_wb[i]->setToolTip(tips[i]);
        m_wb[i]->setProperty("kind", QStringLiteral("compact"));
        connect(m_wb[i], &QPushButton::clicked, this, [this, i] {
            if (!m_drv) return;
            m_drv->setWhiteBalance(kModes[i]);
            refresh(true, true);
        });
        wb->addWidget(m_wb[i], 1);
    }
    lay->addLayout(wb);

    auto *grid = new QGridLayout;
    grid->setVerticalSpacing(6);
    for (int ch = ColorTemp; ch < kChannelCount; ++ch) {
        Row &r = m_rows[ch];
        const int step = int(channelStep(ch));
        r.name = new QLabel(channelName(ch), this);
        r.name->setStyleSheet(QStringLiteral("color: %1").arg(channelColor(ch).name()));
        r.slider = new QSlider(Qt::Horizontal, this);  // counts steps
        r.slider->setRange(int(lookMin(ch)) / step, int(lookMax(ch)) / step);
        r.slider->setPageStep(1);
        r.spin = new QSpinBox(this);
        r.spin->setRange(int(lookMin(ch)), int(lookMax(ch)));
        r.spin->setSingleStep(step);
        r.spin->setSuffix(channelUnit(ch));
        r.spin->setKeyboardTracking(false);
        r.spin->setFixedWidth(96);
        connect(r.slider, &QSlider::valueChanged, this, [this, ch, step](int v) { change(ch, v * step); });
        connect(r.spin, &QSpinBox::valueChanged, this, [this, ch](int v) { change(ch, v); });
        const int row = ch - ColorTemp;
        grid->addWidget(r.name, row, 0);
        grid->addWidget(r.slider, row, 1);
        grid->addWidget(r.spin, row, 2);
        show(ch, lookDefault(ch));
    }
    grid->setColumnStretch(1, 1);
    lay->addLayout(grid);
    lay->addStretch();

    // The camera glides to the control's value instead of jumping.
    m_send = new QTimer(this);
    m_send->setTimerType(Qt::PreciseTimer);
    m_send->setInterval(kGlideMs);
    connect(m_send, &QTimer::timeout, this, &LookPanel::flush);
}

void LookPanel::setDriver(CameraDriver *driver)
{
    m_drv = driver;
    for (Row &r : m_rows) {
        r.gliding = false;
        r.touched = -10.0;
    }
}

void LookPanel::show(int ch, double v)
{
    Row &r = m_rows[ch];
    const QSignalBlocker a(r.slider), b(r.spin);
    r.slider->setValue(int(std::lround(v / channelStep(ch))));
    r.spin->setValue(int(std::lround(v)));
}

void LookPanel::change(int ch, double v)
{
    Row &r = m_rows[ch];
    v = channelSnap(ch, v);
    show(ch, v);
    r.target = v;
    if (!r.gliding) r.sent = m_drv && m_drv->hasValue(ch) ? m_drv->value(ch) : v;
    r.gliding = true;
    r.touched = nowSec();
    if (!m_send->isActive()) {
        flush();
        m_send->start();
    }
}

void LookPanel::flush()
{
    bool any = false;
    for (int ch = ColorTemp; ch < kChannelCount; ++ch) {
        Row &r = m_rows[ch];
        if (!r.gliding) continue;
        any = true;
        const double last = channelSnap(ch, r.sent), most = kGlideMax * (lookMax(ch) - lookMin(ch));
        r.sent += std::clamp((r.target - r.sent) * kGlide, -most, most);
        if (std::abs(r.target - r.sent) < 0.6 * channelStep(ch)) {
            r.sent = r.target;
            r.gliding = false;
        }
        r.touched = nowSec();
        const double v = channelSnap(ch, r.sent);
        if (v == last && r.gliding) continue;
        if (m_drv) m_drv->setLook(ch, v);
        emit touched(ch, v);
    }
    if (!any) m_send->stop();
}

void LookPanel::refresh(bool enabled, bool modes)
{
    const WhiteBalance mode = m_drv ? m_drv->whiteBalance() : WhiteBalance::Unknown;
    for (int i = 0; i < 4; ++i) {
        m_wb[i]->setEnabled(enabled && modes);
        setStyleProperty(m_wb[i], "active", enabled && mode == kModes[i]);
    }
    const double now = nowSec();
    for (int ch = ColorTemp; ch < kChannelCount; ++ch) {
        Row &r = m_rows[ch];
        // A camera that does not report its mode keeps every control usable.
        bool usable = enabled;
        if (ch == ColorTemp) usable = usable && (mode == WhiteBalance::Temperature || mode == WhiteBalance::Unknown);
        if (ch == RGain || ch == BGain) usable = usable && (mode == WhiteBalance::Manual || mode == WhiteBalance::Unknown);
        r.slider->setEnabled(usable);
        r.spin->setEnabled(usable);
        const bool editing = r.slider->isSliderDown() || r.gliding || now - r.touched < kHoldAfterChange;
        if (m_drv && m_drv->hasValue(ch) && !editing) show(ch, m_drv->value(ch));
    }
}

} // namespace fh
