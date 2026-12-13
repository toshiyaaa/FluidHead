#include "drivers/PanasonicPtzDriver.h"

#include "core/Lang.h"

#include <QTimer>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace fh {
namespace {

constexpr double kPoll = 1.0;
constexpr double kPollLeast = 0.5, kCalm = 0.5;
constexpr int kFailures = 3;
constexpr int kAwbMs = 4000;
// 29.7 seconds of arc per unit, and 1 degree = kUnitsPerDegree here.
constexpr double kHeadUnit = 3600.0 / 29.7 / kUnitsPerDegree;
constexpr int kHeadCentre = 0x8000, kPanFirst = 0x2D09, kPanLast = 0xD2F5, kTiltTop = 0x1C71, kTiltBottom = 0x8E38;
// Zoom, focus and iris go from 555h to FFFh. The zoom counts in steps of 6: 0 - 16380, about as the
// VISCA cameras do, whose tolerances are used everywhere.
constexpr int kLensFirst = 0x555, kLensLast = 0xFFF;
constexpr double kZoomUnit = 1.0 / 6.0;

// "Shutter" of the older models; 0 = off.
constexpr int kOldShutter[] = {0x0, 0x3, 0x5, 0x6, 0x7, 0x8, 0x9, 0xA};
// Steps of AW-UE30 to UE160 that all picture formats have: 1/60, 1/100, 1/120, 1/250 ... 1/10000.
constexpr int kShutter[] = {60, 100, 120, 250, 500, 1000, 2000, 4000, 8000, 10000};

// AW-HE130 / HR140, command OSD:B1: the color temperatures of the values 000h - 077h.
constexpr int kOldKelvin[] = {
    2000, 2010, 2020, 2040, 2050, 2070, 2080, 2090, 2110, 2120, 2140, 2150, 2170, 2180, 2200, 2210,   // 00
    2240, 2260, 2280, 2300, 2310, 2330, 2340, 2360, 2380, 2400, 2420, 2440, 2460, 2480, 2500, 2520,   // 10
    2540, 2560, 2600, 2620, 2640, 2680, 2700, 2720, 2740, 2780, 2800, 2820, 2850, 2870, 2920, 2950,   // 20
    2970, 3000, 3020, 3070, 3100, 3120, 3150, 3200, 3250, 3270, 3330, 3360, 3420, 3450, 3510, 3570,   // 30
    3600, 3660, 3720, 3780, 3840, 3870, 3930, 3990, 4050, 4110, 4170, 4240, 4320, 4360, 4440, 4520,   // 40
    4600, 4680, 4760, 4840, 4920, 5000, 5100, 5200, 5300, 5400, 5500, 5600, 5750, 5850, 6000, 6150,   // 50
    6300, 6450, 6650, 6800, 7000, 7150, 7400, 7600, 7800, 8100, 8300, 8600, 8900, 9200, 9600, 10000,  // 60
    10500, 11000, 11500, 12000, 12500, 13000, 14000, 15000};                                          // 70
static_assert(std::size(kOldKelvin) == 0x78);

int lensRaw(double v, double unit)
{
    return std::clamp(kLensFirst + int(std::lround(v * unit)), kLensFirst, kLensLast);
}

} // namespace

PanasonicPtzDriver::PanasonicPtzDriver(const CameraConfig &cfg, QObject *parent)
    : CameraDriver(cfg, parent)
{
    m_irisMax = 100;
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    m_timer->setInterval(5);
    connect(m_timer, &QTimer::timeout, this, &PanasonicPtzDriver::pump);
    m_http = new PanasonicHttp(this);
    connect(m_http, &PanasonicHttp::done, this, &PanasonicPtzDriver::finished);
}

void PanasonicPtzDriver::open()
{
    if (m_open) return;
    m_open = true;
    m_http->setAddress(m_cfg.host, m_cfg.port);
    m_failures = 0;
    m_nextPoll = m_notBefore = 0.0;
    m_toldAuth = m_toldStandby = m_toldSlow = false;
    m_speedGoto = true;
    m_jobs.clear();
    std::fill(std::begin(m_driven), std::end(m_driven), 0);
    m_timer->start();
}

void PanasonicPtzDriver::close()
{
    if (!m_open) return;
    m_open = false;
    m_timer->stop();
    m_http->drop();
    m_now = {Kind::None, {}};
    m_jobs.clear();
    if (m_driven[Pan] || m_driven[Tilt]) m_http->getNow(PanasonicHttp::ptz("PTS5050"));
    if (m_driven[Zoom]) m_http->getNow(PanasonicHttp::ptz("Z50"));
    if (m_driven[Focus]) m_http->getNow(PanasonicHttp::ptz("F50"));
    std::fill(std::begin(m_driven), std::end(m_driven), 0);
    setOnline(false);
}

// ---------------------------------------------------------------- one after the other

void PanasonicPtzDriver::add(Kind kind, const QByteArray &command, bool first)
{
    if (!m_open || !isOnline()) return;
    for (int i = 0; i < m_jobs.size(); ++i) {
        if (m_jobs[i].kind != kind) continue;
        if (!first) {  // keeps its turn
            m_jobs[i].command = command;
            return pump();
        }
        m_jobs.removeAt(i--);
    }
    if (first) m_jobs.prepend({kind, command});
    else m_jobs.append({kind, command});
    pump();
}

void PanasonicPtzDriver::addValue(const QByteArray &command)
{
    if (!m_open || !isOnline()) return;
    // Of one setting only the latest value counts.
    const QByteArray key = command.left(command.lastIndexOf(':') + 1);
    if (!key.isEmpty()) m_jobs.removeIf([&](const Job &j) { return j.kind == Kind::Value && j.command.startsWith(key); });
    m_jobs.append({Kind::Value, command});
    pump();
}

void PanasonicPtzDriver::pump()
{
    if (!m_open || m_http->busy()) return;
    const double now = nowSec();
    if (now < m_notBefore) return;
    // The list of settings is long: while the camera moves it would hold up the next command.
    const bool moves = m_driven[Pan] || m_driven[Tilt] || m_driven[Zoom] || m_driven[Focus] || now - m_lastMotion < kCalm;
    if (now >= m_nextPoll && (!isOnline() || (m_jobs.isEmpty() && !moves))) {
        m_nextPoll = now + kPoll;
        m_lastPoll = now;
        m_now = {Kind::Poll, {}};
    } else if (!m_jobs.isEmpty()) {
        m_now = m_jobs.takeFirst();
    } else {
        return;
    }
    if (m_now.kind == Kind::Head || m_now.kind == Kind::Zoom || m_now.kind == Kind::Focus) m_lastMotion = now;
    m_sentAt = now;
    m_notBefore = now + (m_now.kind == Kind::Poll ? 0.0 : m_gap);
    m_http->get(m_now.kind == Kind::Poll    ? QByteArray(PanasonicHttp::kState)
                : m_now.kind == Kind::Value ? PanasonicHttp::cam(m_now.command)
                                            : PanasonicHttp::ptz(m_now.command));
}

void PanasonicPtzDriver::finished(int status, const QByteArray &raw)
{
    const Job job = m_now;
    m_now = {Kind::None, {}};
    const double now = nowSec();
    // The pause counts from when the command went out, not from when the connection was asked for.
    if (status == 200 && job.kind != Kind::Poll) m_notBefore = std::max(m_notBefore, m_http->writtenAt() + m_gap);
    if (status != 200) {
        ++m_failures;
        if (status == 401 && !m_toldAuth) {
            m_toldAuth = true;
            emit message(L("%1 asks for a user name and password. Switch the user authentication of the camera off to use it here", "%1 がユーザー名とパスワードを求めています。ここで使うには、カメラのユーザー認証をオフにしてください").arg(m_cfg.name));
        }
        if (m_failures >= kFailures) {
            m_jobs.clear();
            std::fill(std::begin(m_driven), std::end(m_driven), 0);
            setOnline(false);
        } else if (job.kind == Kind::Head || job.kind == Kind::Zoom || job.kind == Kind::Focus) {
            // Whether it arrived is not known. Again, unless there is a newer one.
            if (std::none_of(m_jobs.cbegin(), m_jobs.cend(), [&](const Job &j) { return j.kind == job.kind; })) m_jobs.prepend(job);
        }
        m_notBefore = now + m_gap;
        m_nextPoll = now + (m_failures >= kFailures ? 2.0 : 0.2);
        return;
    }
    m_failures = 0;
    m_rtt = now - m_sentAt;
    const double at = now - m_rtt * 0.5;
    const QByteArray text = raw.trimmed();
    if (job.kind == Kind::Poll) {
        if (!isOnline()) {
            takeModel(raw);
            takeState(raw);
            setOnline(true);
            emit identified();
        } else {
            takeState(raw);
        }
        return pump();
    }
    if (text.left(2).toUpper() == "ER") {
        const bool unknown = text.mid(2, 1) == "1";
        if (job.kind == Kind::AskAll && unknown) {
            m_askAll = false;  // an older model: one after the other
            add(Kind::AskHead, "APC");
            add(Kind::AskLens, "LPI");
        } else if (job.kind == Kind::AskLens && unknown) {
            m_askLens = false;
            emit message(L("%1 does not tell the position of its lens", "%1 は、ズームやフォーカスの位置を知らせません").arg(m_cfg.name));
        } else if (job.kind == Kind::Head && unknown && job.command.startsWith("APS")) {
            m_speedGoto = false;
            add(Kind::Head, "APC" + job.command.mid(3, 8));
        } else if (job.kind == Kind::Value || job.kind == Kind::Iris || job.kind == Kind::FocusMode) {
            emit message(L("%1 does not take this setting in its present mode (%2)", "%1 は、今のモードではこの設定を受け付けません（%2）").arg(m_cfg.name, QString::fromLatin1(text)));
            m_nextPoll = 0.0;
        }
        return pump();
    }
    const auto head = [&](qsizetype i) {
        bool a = false, b = false;
        const int pan = text.mid(i, 4).toInt(&a, 16), tilt = text.mid(i + 4, 4).toInt(&b, 16);
        if (!a || !b) return;
        reportPosition(Pan, (pan - kHeadCentre) / kHeadUnit, at);
        reportPosition(Tilt, (kHeadCentre - tilt) / kHeadUnit, at);  // the camera counts downward
    };
    const auto lens = [&](qsizetype i) {
        const auto part = [&](int k, const auto &then) {
            bool ok = false;
            const int v = text.mid(i + 3 * k, 3).toInt(&ok, 16);  // "---" in standby
            if (ok) then(std::clamp(v, kLensFirst, kLensLast) - kLensFirst);
        };
        part(0, [&](int v) { reportPosition(Zoom, v / kZoomUnit, at); });
        part(1, [&](int v) { reportPosition(Focus, v, at); });
        part(2, [&](int v) {
            if (!(hasValue(Iris) && valueTime(Iris) > m_sentAt)) reportPosition(Iris, std::round(v * 100.0 / (kLensLast - kLensFirst)), at);
        });
    };
    if (job.kind == Kind::AskAll && text.startsWith("pTV")) {
        head(3);
        lens(11);
    } else if (job.kind == Kind::AskHead && text.startsWith("aPC")) {
        head(3);
    } else if (job.kind == Kind::AskLens && text.startsWith("lPI")) {
        lens(3);
    }
    pump();
}

// ---------------------------------------------------------------- movement

// 01 - 49 one way, 50 = stop, 51 - 99 the other way; the levels spread evenly over them.
QByteArray PanasonicPtzDriver::speed(int level, int levels)
{
    const int k = std::clamp(std::abs(level), 0, std::max(1, levels));
    const int v = k == 0 ? 0 : levels < 2 ? 49 : 1 + int(std::lround(48.0 * (k - 1) / (levels - 1)));
    return QByteArray::number(level < 0 ? 50 - v : 50 + v).rightJustified(2, '0');
}

void PanasonicPtzDriver::drivePanTilt(int pan, int tilt)
{
    const bool stops = (!pan && m_driven[Pan]) || (!tilt && m_driven[Tilt]) || (!pan && !tilt);
    m_driven[Pan] = direction(Pan, pan) * std::abs(pan);
    m_driven[Tilt] = direction(Tilt, tilt) * std::abs(tilt);
    add(Kind::Head, "PTS" + speed(m_driven[Pan], int(m_cfg.cal[Pan].speeds.size())) + speed(m_driven[Tilt], int(m_cfg.cal[Tilt].speeds.size())), stops);
}

void PanasonicPtzDriver::driveZoom(int level)
{
    m_driven[Zoom] = direction(Zoom, level) * std::abs(level);
    add(Kind::Zoom, "Z" + speed(m_driven[Zoom], int(m_cfg.cal[Zoom].speeds.size())), level == 0);
}

void PanasonicPtzDriver::driveFocus(int level)
{
    m_driven[Focus] = direction(Focus, level) * std::abs(level);
    add(Kind::Focus, "F" + speed(m_driven[Focus], int(m_cfg.cal[Focus].speeds.size())), level == 0);
}

void PanasonicPtzDriver::stopAll()
{
    if (m_driven[Focus]) driveFocus(0);  // refused while it is in auto focus
    driveZoom(0);
    drivePanTilt(0, 0);
}

void PanasonicPtzDriver::gotoPanTilt(double pan, double tilt, int panLevel, int tiltLevel)
{
    m_driven[Pan] = m_driven[Tilt] = 0;
    const int p = std::clamp(kHeadCentre + int(std::lround(pan * kHeadUnit)), kPanFirst, kPanLast);
    const int t = std::clamp(kHeadCentre - int(std::lround(tilt * kHeadUnit)), kTiltTop, kTiltBottom);
    const QByteArray place = panasonicHex(p, 4) + panasonicHex(t, 4);
    // One speed for both, 0 - 1Dh.
    const auto part = [this](int ch, int level) { return double(level) / std::max(1, int(m_cfg.cal[ch].speeds.size())); };
    const int v = std::clamp(int(std::lround(std::max(part(Pan, panLevel), part(Tilt, tiltLevel)) * 0x1D)), 0, 0x1D);
    add(Kind::Head, m_speedGoto ? "APS" + place + panasonicHex(v, 2) + "2" : "APC" + place);
}

void PanasonicPtzDriver::gotoHome()
{
    m_driven[Pan] = m_driven[Tilt] = 0;
    add(Kind::Head, "APC80008000");
}

void PanasonicPtzDriver::gotoZoom(double value)
{
    m_driven[Zoom] = 0;
    add(Kind::Zoom, "AXZ" + panasonicHex(lensRaw(value, kZoomUnit), 3));
}

void PanasonicPtzDriver::gotoFocus(double value)
{
    m_driven[Focus] = 0;
    add(Kind::Focus, "AXF" + panasonicHex(lensRaw(value, 1.0), 3));
}

void PanasonicPtzDriver::setFocusManual(bool manual)
{
    m_focusManual = manual;
    add(Kind::FocusMode, manual ? "D10" : "D11");
}

void PanasonicPtzDriver::requestExposure()
{
    m_nextPoll = std::min(m_nextPoll, m_lastPoll + kPollLeast);
}

void PanasonicPtzDriver::requestPosition(int ch)
{
    if (ch < 0 || ch >= kChannelCount || m_cfg.unsupported[ch] || !isOnline()) return;
    if (ch > Iris) {
        requestExposure();  // all settings come together
        return;
    }
    if (m_askAll) add(Kind::AskAll, "PTV");
    else if (ch <= Tilt) add(Kind::AskHead, "APC");
    else if (m_askLens) add(Kind::AskLens, "LPI");
}

void PanasonicPtzDriver::probe(int ch)
{
    // The list of settings says it; the lens and the head have to tell their place.
    if (ch > Iris || lacks(ch)) {
        QTimer::singleShot(0, this, [this, ch] { emit probed(ch, !lacks(ch)); });
        return;
    }
    const double asked = nowSec();
    requestPosition(ch);
    QTimer::singleShot(900, this, [this, ch, asked] { emit probed(ch, hasValue(ch) && valueTime(ch) > asked); });
}

// ---------------------------------------------------------------- settings

void PanasonicPtzDriver::takeModel(const QByteArray &text)
{
    m_model.clear();
    m_keys.clear();
    for (const QByteArray &raw : text.split('\n')) {
        const QByteArray line = raw.trimmed();
        if (line.startsWith("OID:")) m_model = QString::fromLatin1(line.mid(4));
        const qsizetype colon = line.lastIndexOf(':');
        if (line.startsWith("OSI:20:")) m_keys.insert("OSI:20");
        else if (colon > 0) m_keys.insert(line.left(colon));
    }
    // "Leave a gap of at least 130 ms" is in the specification of the models up to AW-HE130; AW-UE150
    // takes a command every 40 ms.
    m_gap = modern() ? 0.045 : 0.135;  // a little more, for the way to the camera
    m_askAll = modern();
    m_askLens = true;
    m_shutterMode = -1;
    m_gainMax = int(pointMax(Gain));
    if (is("AW-UE4") && m_model.size() == 6)
        emit message(L("%1 is an AW-UE4, which cuts out its picture. Choose \"Panasonic HTTP (AW-UE4)\" in the camera settings", "%1 は切り出し式の AW-UE4 です。カメラの設定で、通信方式を「Panasonic HTTP（AW-UE4）」にしてください").arg(m_cfg.name));
}

bool PanasonicPtzDriver::lacks(int ch) const
{
    if (m_keys.isEmpty()) return false;  // not known yet
    switch (ch) {
    case Zoom:
    case Focus: return !m_askAll && !m_askLens;
    case ColorTemp: return is("HE50") || is("HE60");
    case RGain:
    case BGain: return !has("OSG:39") && !has("ORI");
    case Saturation: return !has("OSD:B0") && !has("OCG");
    case Brightness: return !has("OSD:48");
    case Contrast: return !small() || !has("OSD:50");
    case Gain: return !has("OGU");
    case Shutter: return !has("OSJ:06") && !has("OSH");
    case GainLimit: return !has("OSD:69");
    case Hue: return !has("OSJ:0B");
    case Sharpness: return !has("ODT");
    case Wdr: return !has("OSE:33");
    default: return false;
    }
}

// The gains are shown as 0 - 255 around 128, as on the other cameras: so many steps of the camera each way.
double PanasonicPtzDriver::gainSpan() const
{
    return !has("OSG:39") ? 150.0 : small() ? 30.0 : 200.0;
}

double PanasonicPtzDriver::pointMin(int ch) const
{
    switch (ch) {
    case ColorTemp: return has("OSI:20") ? 2000.0 : !has("OSD:B1") ? 3200.0 : he130() ? 2000.0 : 2400.0;
    case Saturation: return modern() || small() || he130() ? 50.0 : 70.0;
    case GainLimit: return small() ? 4.0 : 1.0;
    default: return CameraDriver::pointMin(ch);
    }
}

double PanasonicPtzDriver::pointMax(int ch) const
{
    switch (ch) {
    case ColorTemp: return has("OSI:20") || (has("OSD:B1") && he130()) ? 15000.0 : has("OSD:B1") ? 9900.0 : 5600.0;
    case Saturation: return small() ? 150.0 : is("UE160") || he130() ? 140.0 : modern() ? 190.0 : 130.0;
    case Brightness: return small() ? 8.0 : 100.0;
    case Contrast: return 4.0;
    case Gain: return modern() || small() ? 42.0 : he130() ? 36.0 : has("OSD:B1") ? 48.0 : 18.0;  // dB
    case Shutter: return modern() || small() ? 9.0 : double(std::size(kOldShutter) - 1);
    case GainLimit: return small() ? 7.0 : modern() ? 6.0 : has("OSD:B1") && !he130() ? 8.0 : 3.0;
    case Hue: return 62.0;
    case Sharpness: return small() ? 3.0 : 2.0;
    case Wdr: return small() ? 1.0 : 3.0;
    default: return CameraDriver::pointMax(ch);
    }
}

void PanasonicPtzDriver::shutterStep(int v)
{
    if (!has("OSJ:06")) {
        addValue("OSH:" + panasonicHex(kOldShutter[std::clamp(v, 0, int(std::size(kOldShutter)) - 1)], 1));
        m_shutterMode = v > 0;
        return;
    }
    if (m_shutterMode != 1 && has("OSJ:03")) addValue("OSJ:03:1");
    m_shutterMode = 1;
    addValue("OSJ:06:" + (small() ? panasonicShutters(m_hz50).value(std::clamp(v, 0, 9)) : panasonicHex(kShutter[std::clamp(v, 0, 9)], 4)));
}

void PanasonicPtzDriver::setIris(int value)
{
    const int v = std::clamp(value, 0, m_irisMax);
    add(Kind::Iris, "AXI" + panasonicHex(lensRaw(v, (kLensLast - kLensFirst) / 100.0), 3));
    reportPosition(Iris, v, nowSec());
}

void PanasonicPtzDriver::setLook(int ch, double value)
{
    if (!isOnline() || lacks(ch)) return;
    int v = int(std::lround(value));
    switch (ch) {
    case ColorTemp: {
        QByteArray mode = "OAW:9", temperature;
        if (has("OSI:20")) {
            temperature = "OSI:20:" + panasonicHex(v, 5);
        } else if (has("OSD:B1") && he130()) {
            const auto *best = std::min_element(std::begin(kOldKelvin), std::end(kOldKelvin), [v](int a, int b) { return std::abs(a - v) < std::abs(b - v); });
            temperature = "OSD:B1:" + panasonicHex(int(best - std::begin(kOldKelvin)), 3);
            v = *best;
        } else if (has("OSD:B1")) {
            const int i = int(std::lround((v - 2400) / 100.0));
            temperature = "OSD:B1:" + panasonicHex(i, 3);
            v = 2400 + 100 * i;
        } else {
            mode = v >= 4400 ? "OAW:5" : "OAW:4";  // these two are all it has
            v = v >= 4400 ? 5600 : 3200;
            if (whiteBalance() == WhiteBalance::Temperature && hasValue(ColorTemp) && this->value(ColorTemp) == v) return;
        }
        if (whiteBalance() != WhiteBalance::Temperature || temperature.isEmpty()) addValue(mode);
        if (!temperature.isEmpty()) addValue(temperature);
        setWhiteBalanceState(WhiteBalance::Temperature);
        break;
    }
    case RGain:
    case BGain: {
        const int step = int(std::lround((v - 128) * gainSpan() / (v < 128 ? 128.0 : 127.0)));
        if (has("OSG:39")) addValue((ch == RGain ? "OSG:39:" : "OSG:3A:") + panasonicHex(0x800 + step, 3));
        else addValue((ch == RGain ? "ORI:" : "OBI:") + panasonicHex(0x96 + step, 3));
        break;
    }
    case Saturation:
        if (small()) addValue("OCG:" + panasonicHex(8 + (v - 100) / 10, 2));
        else if (modern() || he130()) addValue("OSD:B0:" + panasonicHex(0x80 + v - 100, 2));
        else addValue("OSD:B0:" + panasonicHex(3 + (v - 100) / 10, 2));  // -3 ... +3
        break;
    case Brightness: addValue("OSD:48:" + panasonicHex(small() ? 0x2E + v : v, 2)); break;
    case Contrast: addValue("OSD:50:" + QByteArray::number(v)); break;
    case Gain:
        if (!modern() && !he130() && !is("HE120")) v = (v + 1) / 3 * 3;  // in steps of 3 dB
        m_gain = v;
        m_autoGain = false;
        addValue("OGU:" + panasonicHex(8 + v, 2));
        break;
    case Shutter: shutterStep(v); break;
    case GainLimit: addValue("OSD:69:" + panasonicHex(v, 2)); break;
    case Hue: addValue("OSJ:0B:" + panasonicHex(0x61 + v, 2)); break;
    case Sharpness: addValue("ODT:" + QByteArray::number(v)); break;
    case Wdr: addValue("OSE:33:" + QByteArray::number(v)); break;
    default: return;
    }
    reportPosition(ch, v, nowSec());
}

void PanasonicPtzDriver::setExposure(Exposure mode)
{
    if (!isOnline() || mode == Exposure::Unknown || mode == Exposure::Other) return;
    // These cameras have no mode for all: the iris and the gain are automatic each by itself.
    m_autoIris = mode == Exposure::Auto || mode == Exposure::ShutterPriority;
    m_autoGain = mode != Exposure::Manual;
    addValue(m_autoIris ? "ORS:1" : "ORS:0");
    addValue(m_autoGain ? QByteArray("OGU:80") : "OGU:" + panasonicHex(8 + m_gain, 2));
    if (mode == Exposure::ShutterPriority) {
        const int v = hasValue(Shutter) ? int(value(Shutter)) : 1;
        shutterStep(has("OSJ:06") ? v : std::max(1, v));
        reportPosition(Shutter, has("OSJ:06") ? v : std::max(1, v), nowSec());
    } else if (mode == Exposure::Auto ? m_shutterMode != 0 : m_shutterMode == 3) {
        m_shutterMode = 0;  // off: as long as a picture
        addValue(has("OSJ:03") ? "OSJ:03:0" : "OSH:0");
    }
    if (!m_autoGain) reportPosition(Gain, m_gain, nowSec());
    setExposureState(mode);
}

void PanasonicPtzDriver::setWhiteBalance(WhiteBalance mode)
{
    if (!isOnline()) return;
    switch (mode) {
    case WhiteBalance::Auto: addValue("OAW:0"); break;
    case WhiteBalance::OnePush:
        addValue("OAW:1");
        addValue("OWS");
        QTimer::singleShot(kAwbMs, this, &CameraDriver::onePushFinished);
        break;
    case WhiteBalance::Manual: addValue("OAW:1"); break;  // the gains act on the memory
    case WhiteBalance::Temperature: setLook(ColorTemp, hasValue(ColorTemp) ? value(ColorTemp) : pointDefault(ColorTemp)); return;
    case WhiteBalance::Unknown: return;
    }
    m_onePush = mode == WhiteBalance::OnePush;
    setWhiteBalanceState(mode);
}

void PanasonicPtzDriver::takeState(const QByteArray &text)
{
    const double at = m_sentAt;
    const auto waits = [this](const QByteArray &key) {  // a newer value is on its way to the camera
        return std::any_of(m_jobs.cbegin(), m_jobs.cend(), [&](const Job &j) { return j.kind == Kind::Value && j.command.startsWith(key); });
    };
    const auto take = [&](int ch, double v) {
        if (!lacks(ch) && !(hasValue(ch) && valueTime(ch) > at)) reportPosition(ch, v, at);
    };
    int wb = -1;
    double kelvin = -1.0;
    const bool settling = waits("ORS") || waits("OGU") || waits("OSJ:03") || waits("OSH");
    for (const QByteArray &raw : text.split('\n')) {
        QByteArray line = raw.trimmed();
        if (line == "p0" && !m_toldStandby) {
            m_toldStandby = true;
            emit message(L("%1 is in standby. Switch it on to use it", "%1 は待機（スタンバイ）状態です。使うには電源を入れてください").arg(m_cfg.name));
        } else if (line == "sWZ1" && !m_toldSlow) {
            m_toldSlow = true;
            emit message(L("%1: \"Speed With Zoom Pos.\" is on. It makes pan and tilt slower the further the camera zooms in, and the moves do not come out as planned. Switch it off in the menu of the camera",
                           "%1：カメラの「Speed With Zoom Pos.」がオンです。ズームするほど首振りが遅くなり、動きが計画どおりになりません。カメラのメニューでオフにしてください").arg(m_cfg.name));
        }
        if (line.startsWith("OSI:20:") && line.indexOf(':', 7) > 0) line = line.left(line.indexOf(':', 7));  // without its state (valid, under, over)
        const qsizetype colon = line.lastIndexOf(':');
        if (colon < 0) continue;
        const QByteArray key = line.left(colon);
        QByteArray data = line.mid(colon + 1);
        if (data.startsWith("0x")) data = data.mid(2);
        bool ok = false;
        const int v = data.toInt(&ok, 16);
        if (!ok || waits(key + ':')) continue;
        if (key == "OSE:77") {
            m_hz50 = v == 1;
        } else if (key == "ORS") {
            if (!settling) m_autoIris = v == 1;
        } else if (key == "OGU") {
            if (!settling) m_autoGain = v == 0x80;
            if (v == 0x80) continue;
            m_gain = std::clamp(v - 8, 0, int(pointMax(Gain)));
            take(Gain, m_gain);
        } else if (key == "OSJ:03") {
            if (!settling) m_shutterMode = v;
        } else if (key == "OSH") {
            if (has("OSJ:06")) continue;
            if (!settling) m_shutterMode = v == 0 ? 0 : v == 0xB ? 2 : v == 0xC ? 3 : 1;
            const auto *i = std::find(std::begin(kOldShutter), std::end(kOldShutter), v == 4 || v == 2 ? 3 : v);
            if (i != std::end(kOldShutter)) take(Shutter, double(i - std::begin(kOldShutter)));
        } else if (key == "OSJ:06") {
            qsizetype i = -1;
            if (small()) {
                i = std::max(panasonicShutters(false).indexOf(panasonicHex(v, 4)), panasonicShutters(true).indexOf(panasonicHex(v, 4)));
            } else {  // slower than 1/60 counts as that
                for (int s : kShutter) i += v >= s;
                i = std::max<qsizetype>(i, 0);
            }
            if (i >= 0) take(Shutter, double(i));
        } else if (key == "OAW") {
            wb = v;
        } else if (key == "OSI:20") {
            kelvin = v;
        } else if (key == "OSD:B1") {
            if (!has("OSI:20")) kelvin = he130() ? kOldKelvin[std::clamp(v, 0, int(std::size(kOldKelvin)) - 1)] : 2400 + 100 * v;
        } else if (key == "OSG:39" || key == "OSG:3A" || ((key == "ORI" || key == "OBI") && !has("OSG:39"))) {
            const double step = v - (key.startsWith("OSG") ? 0x800 : 0x96);
            take(key == "OSG:39" || key == "ORI" ? RGain : BGain, std::clamp(std::round(128 + step * (step < 0 ? 128.0 : 127.0) / gainSpan()), 0.0, 255.0));
        } else if (key == "OCG") {
            if (small()) take(Saturation, 100 + 10 * (std::clamp(v, 3, 13) - 8));
        } else if (key == "OSD:B0") {
            take(Saturation, modern() || he130() ? std::clamp(100.0 + v - 0x80, pointMin(Saturation), pointMax(Saturation)) : 70.0 + 10 * std::clamp(v, 0, 6));
        } else if (key == "OSD:48") {
            take(Brightness, small() ? std::clamp(v - 0x2E, 0, 8) : std::clamp(v, 0, 100));
        } else if (key == "OSD:50") {
            take(Contrast, std::clamp(v, 0, 4));
        } else if (key == "OSD:69") {
            take(GainLimit, std::clamp(double(v), pointMin(GainLimit), pointMax(GainLimit)));
        } else if (key == "OSJ:0B") {
            take(Hue, std::clamp(v - 0x61, 0, 62));
        } else if (key == "ODT") {
            take(Sharpness, std::clamp(double(v), 0.0, pointMax(Sharpness)));
        } else if (key == "OSE:33") {
            take(Wdr, std::clamp(double(v), 0.0, pointMax(Wdr)));
        }
    }
    if (!settling && has("ORS") && has("OGU")) {
        const bool fixed = m_shutterMode == 1 || m_shutterMode == 2;
        setExposureState(m_autoIris && m_autoGain   ? (fixed ? Exposure::ShutterPriority : Exposure::Auto)
                         : !m_autoIris && m_autoGain ? Exposure::IrisPriority
                         : !m_autoIris               ? Exposure::Manual
                                                     : Exposure::Other);
    }
    if (wb >= 0) {
        // 3 is another ATW on the AW-HE40 class, whose memories are 1 and 2; elsewhere they are 2 and 3.
        const bool memory = wb == 1 || wb == 2 || (wb == 3 && !is("HE40") && !is("UE70") && !is("HE42"));
        if (!memory) m_onePush = false;
        const WhiteBalance mode = memory ? (m_onePush ? WhiteBalance::OnePush : WhiteBalance::Manual) : wb == 4 || wb == 5 || wb == 9 ? WhiteBalance::Temperature : WhiteBalance::Auto;
        if (mode != whiteBalance()) setWhiteBalanceState(mode);
        if (mode == WhiteBalance::Temperature && !waits("OSI:20:") && !waits("OSD:B1:")) {
            if (wb == 4 || wb == 5) take(ColorTemp, wb == 4 ? 3200.0 : 5600.0);
            else if (kelvin > 0.0) take(ColorTemp, kelvin);
        }
    }
}

} // namespace fh
