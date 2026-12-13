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
constexpr Exposure kExposures[4] = {Exposure::Auto, Exposure::IrisPriority, Exposure::ShutterPriority, Exposure::Manual};

// After a change by the user, reports on their way still carry the old value.
constexpr double kHoldAfterChange = 1.5;

// An armed button must not stay a trap; a camera can miss to finish.
constexpr int kArmedMs = 5000, kMeasuringMs = 5000;

constexpr int kGlideMs = 30;
// Part of the remaining way per step, and the most per step as a part of the whole range.
constexpr double kGlide = 0.18, kGlideMax = 0.04;

} // namespace

LookPanel::LookPanel(Page page, QWidget *parent)
    : QWidget(parent), m_page(page)
{
    const bool exposure = page == Page::Exposure;
    if (exposure) m_channels = {Iris, Gain, Shutter, GainLimit, Wdr};
    else m_channels = {ColorTemp, RGain, BGain, Saturation, Hue, Brightness, Contrast, Sharpness};
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(4);

    lay->addWidget(makeLabel(exposure ? L("Exposure", "露出") : L("White balance", "ホワイトバランス"), "muted", this));
    auto *wb = new QHBoxLayout;
    wb->setSpacing(4);
    const QString exposureNames[4] = {L("Auto", "オート"), L("Iris pri", "アイリス優先"), L("Shutter pri", "シャッター優先"), L("Manual", "手動")};
    const QString exposureTips[4] = {
        L("The camera sets iris, shutter and gain by itself", "アイリス・シャッター・ゲインをカメラが自動で決めます"),
        L("You set the iris, the camera the rest. Needed to include the iris in a move", "アイリスを自分で決め、残りはカメラが合わせます。アイリスを動きに入れるときに使います"),
        L("You set the shutter, the camera the rest", "シャッターを自分で決め、残りはカメラが合わせます"),
        L("You set iris, shutter and gain. Needed to include gain or shutter in a move", "アイリス・シャッター・ゲインをすべて自分で決めます。ゲインやシャッターを動きに入れるときに使います")};
    const QString wbNames[4] = {L("Auto", "オート"), L("One push", "ワンプッシュ"), L("Temp", "色温度"), L("Manual", "手動")};
    const QString wbTips[4] = {
        L("The camera adjusts the white balance by itself", "カメラが自動でホワイトバランスを合わせます"),
        L("Show a white object to the camera, then click twice: the first click turns the button red, the second one measures. The camera keeps the result.\nWithout a second click within 5 seconds nothing happens", "カメラに白いものを映してから 2 回クリックします。1 回目でボタンが赤くなり、2 回目で測って固定します。\n5 秒以内に 2 回目を押さなければ、何もせず元に戻ります"),
        L("Fixed color temperature. Can be changed during a move", "色温度で固定します。動きの中で変えられます"),
        L("Set with R gain and B gain. Can be changed during a move", "R ゲインと B ゲインで合わせます。動きの中で変えられます")};
    for (int i = 0; i < 4; ++i) {
        m_mode[i] = new QPushButton(exposure ? exposureNames[i] : wbNames[i], this);
        m_mode[i]->setToolTip(exposure ? exposureTips[i] : wbTips[i]);
        m_mode[i]->setProperty("kind", QStringLiteral("compact"));
        connect(m_mode[i], &QPushButton::clicked, this, [this, i] {
            if (!m_drv) return;
            if (m_page == Page::Exposure) {
                m_drv->setExposure(kExposures[i]);
            } else if (kModes[i] == WhiteBalance::OnePush && m_onePush != OnePush::Armed) {
                if (m_onePush == OnePush::Idle) setOnePush(OnePush::Armed);
                return;
            } else {
                setOnePush(kModes[i] == WhiteBalance::OnePush ? OnePush::Measuring : OnePush::Idle);
                m_drv->setWhiteBalance(kModes[i]);
            }
            refresh(true, true);
            emit modeChosen(m_page == Page::Exposure);
        });
        wb->addWidget(m_mode[i], exposure && (i == 1 || i == 2) ? 2 : 1);
    }
    lay->addLayout(wb);

    auto *grid = new QGridLayout;
    grid->setVerticalSpacing(1);
    for (int ch : m_channels) {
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
        const int row = grid->rowCount();
        grid->addWidget(r.name, row, 0);
        grid->addWidget(r.slider, row, 1);
        grid->addWidget(r.spin, row, 2);
        show(ch, lookDefault(ch));
    }
    grid->setColumnStretch(1, 1);
    lay->addLayout(grid);
    lay->addStretch();

    m_onePushTimer = new QTimer(this);
    m_onePushTimer->setSingleShot(true);
    connect(m_onePushTimer, &QTimer::timeout, this, [this] { setOnePush(OnePush::Idle); });

    // The camera glides to the control's value instead of jumping.
    m_send = new QTimer(this);
    m_send->setTimerType(Qt::PreciseTimer);
    m_send->setInterval(kGlideMs);
    connect(m_send, &QTimer::timeout, this, &LookPanel::flush);
}

void LookPanel::setDriver(CameraDriver *driver)
{
    if (m_drv) disconnect(m_drv, nullptr, this, nullptr);
    m_drv = driver;
    if (m_page == Page::Picture) {
        setOnePush(OnePush::Idle);
        if (m_drv)
            connect(m_drv, &CameraDriver::onePushFinished, this, [this] {
                if (m_onePush == OnePush::Measuring) setOnePush(OnePush::Idle);
            });
    }
    for (Row &r : m_rows) {
        r.gliding = false;
        r.touched = -10.0;
    }
}

void LookPanel::setOnePush(OnePush state)
{
    m_onePush = state;
    if (state == OnePush::Idle) m_onePushTimer->stop();
    else m_onePushTimer->start(state == OnePush::Armed ? kArmedMs : kMeasuringMs);
    for (int i = 0; i < 4; ++i)
        if (m_page == Page::Picture && kModes[i] == WhiteBalance::OnePush) setStyleProperty(m_mode[i], "live", state != OnePush::Idle);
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
    for (int ch : m_channels) {
        Row &r = m_rows[ch];
        if (!r.gliding) continue;
        any = true;
        const double last = channelSnap(ch, r.sent), most = kGlideMax * (r.spin->maximum() - r.spin->minimum());
        r.sent += std::clamp((r.target - r.sent) * kGlide, -most, most);
        if (std::abs(r.target - r.sent) < 0.6 * channelStep(ch)) {
            r.sent = r.target;
            r.gliding = false;
        }
        r.touched = nowSec();
        const double v = channelSnap(ch, r.sent);
        if (v == last && r.gliding) continue;
        if (m_drv) m_drv->setPoint(ch, v);
        emit touched(ch, v);
    }
    if (!any) m_send->stop();
}

// Whether the mode of the camera lets the value act. A camera that does not report its mode keeps
// every control usable.
bool LookPanel::usable(int ch) const
{
    return m_drv && !m_drv->config().unsupported[ch] && modeAllows(ch, m_drv->exposure(), m_drv->whiteBalance());
}

void LookPanel::finish()
{
    for (int ch : m_channels) {
        Row &r = m_rows[ch];
        if (!r.gliding) continue;
        r.sent = r.target;
        r.gliding = false;
        r.touched = nowSec();
        const double v = channelSnap(ch, r.sent);
        if (m_drv) m_drv->setPoint(ch, v);
        emit touched(ch, v);
    }
}

void LookPanel::refresh(bool enabled, bool modes)
{
    if (m_onePush != OnePush::Idle && !(enabled && modes)) setOnePush(OnePush::Idle);
    for (int i = 0; i < 4; ++i) {
        const bool active = m_drv && (m_page == Page::Exposure ? m_drv->exposure() == kExposures[i] : m_drv->whiteBalance() == kModes[i]);
        const int needs = m_page == Page::Exposure ? (kExposures[i] == Exposure::IrisPriority ? int(Iris) : -1)
                                                   : (kModes[i] == WhiteBalance::Manual ? int(RGain) : -1);
        m_mode[i]->setEnabled(enabled && modes && !(m_drv && needs >= 0 && m_drv->config().unsupported[needs]));
        setStyleProperty(m_mode[i], "active", enabled && active);
    }
    const double now = nowSec();
    for (int ch : m_channels) {
        Row &r = m_rows[ch];
        const bool missing = m_drv && m_drv->config().unsupported[ch];
        const bool on = enabled && usable(ch);
        r.name->setEnabled(!missing);
        r.name->setStyleSheet(QStringLiteral("color: %1").arg((missing ? colors::grid() : channelColor(ch)).name()));
        r.slider->setEnabled(on);
        r.spin->setEnabled(on);
        QString tip;
        if (missing) tip = m_drv->config().crops() ? L("This camera does not have it", "このカメラにはない機能です")
                                                   : L("This camera does not support it", "このカメラでは使えません（機種の仕様、または校正で確かめた結果です）");
        else if (ch == ColorTemp && m_drv && m_drv->config().crops()) tip = L("This camera has two steps: 3200 K and 5600 K", "このカメラは 3200 K と 5600 K の 2 段階です");
        else if (ch == Gain && m_drv && m_drv->config().crops()) tip = L("Works in manual exposure. One step is 3 dB", "露出が「手動」のときに効きます。1 段は 3 dB です");
        else if (ch == Gain) tip = L("Works in manual exposure. If the camera does not tell its gain, this is the value last set here", "露出が「手動」のときに効きます。ゲインの値を知らせないカメラでは、最後にここで設定した値を表示します");
        else if (ch == Shutter) tip = L("Number of the shutter step of the camera: larger is faster and darker", "カメラのシャッターの段の番号です。大きいほど速く、暗くなります");
        else if (ch == GainLimit) tip = L("How far the automatic exposure may raise the gain", "自動露出がゲインをどこまで上げてよいかの上限です");
        else if (ch == Wdr) tip = L("Wide dynamic range: lifts the dark parts", "ワイドダイナミックレンジ：暗い部分を持ち上げます");
        for (QWidget *w : {static_cast<QWidget *>(r.name), static_cast<QWidget *>(r.slider), static_cast<QWidget *>(r.spin)})
            if (w->toolTip() != tip) w->setToolTip(tip);
        if (m_drv && (r.spin->maximum() != int(m_drv->pointMax(ch)) || r.spin->minimum() != int(m_drv->pointMin(ch)))) {
            const QSignalBlocker a(r.slider), b(r.spin);
            r.spin->setRange(int(m_drv->pointMin(ch)), int(m_drv->pointMax(ch)));
            r.slider->setRange(int(m_drv->pointMin(ch) / channelStep(ch)), int(m_drv->pointMax(ch) / channelStep(ch)));
        }
        const bool editing = r.slider->isSliderDown() || r.gliding || now - r.touched < kHoldAfterChange;
        if (m_drv && m_drv->hasValue(ch) && !editing) show(ch, m_drv->value(ch));
    }
}

} // namespace fh
