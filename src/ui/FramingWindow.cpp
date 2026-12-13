#include "ui/FramingWindow.h"

#include "core/Lang.h"
#include "ui/FramingView.h"
#include "drivers/CameraDriver.h"
#include "ui/Style.h"

#include <QEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QShortcut>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace fh {

constexpr int kGap = 8;
constexpr int kLensRow = 42, kLookRow = 34;  // pan to iris; picture and exposure
constexpr int kWide = 560;                   // from here on one row holds all picture values

int ValueStrip::heightFor(int width) { return 6 + kLensRow + kLookRow * (width >= kWide ? 1 : 2); }

void ValueStrip::setValues(const CameraValues &c)
{
    for (int ch = 0; ch < kChannelCount; ++ch)
        if (c.known[ch] && m_c.known[ch] && std::lround(c.v[ch]) != std::lround(m_c.v[ch])) m_changed[ch] = nowSec();
    m_c = c;
    update();
}

void ValueStrip::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(colors::panel());
    p.drawRoundedRect(rect(), 4, 4);
    const double now = nowSec();
    const int perRow = width() >= kWide ? kChannelCount - ColorTemp : (kChannelCount - ColorTemp + 1) / 2;
    QFont nameFont = font(), lens = font(), small = font();
    nameFont.setPixelSize(11);
    lens.setPixelSize(17);
    lens.setBold(true);
    small.setPixelSize(13);
    small.setBold(true);
    for (int ch = 0; ch < kChannelCount; ++ch) {
        const bool look = isLookChannel(ch);
        const int n = look ? perRow : ColorTemp, col = look ? (ch - ColorTemp) % perRow : ch, row = look ? (ch - ColorTemp) / perRow : 0;
        const double w = (width() - 8.0) / n, h = look ? kLookRow : kLensRow;
        const QRectF cell(4 + col * w, 3 + (look ? kLensRow + row * kLookRow : 0), w, h);
        const bool known = m_c.known[ch] && !m_c.missing[ch], dim = !known || m_c.idle[ch];
        QColor color = channelColor(ch);
        if (dim) color.setAlpha(90);
        p.setFont(nameFont);
        p.setPen(color);
        p.drawText(QRectF(cell.left(), cell.top(), w, 14), Qt::AlignCenter, look ? channelShort(ch) : channelName(ch));
        const bool moving = known && m_changed[ch] > 0 && now - m_changed[ch] < 0.6;
        p.setFont(look ? small : lens);
        p.setPen(moving ? channelColor(ch) : dim ? colors::dimText() : colors::text());
        p.drawText(QRectF(cell.left(), cell.top() + 13, w, h - 20), Qt::AlignCenter, known ? QString::number(std::lround(m_c.v[ch])) : QStringLiteral("—"));
        const QRectF bar(cell.left() + 4, cell.bottom() - 6, w - 8, 3);
        p.setPen(Qt::NoPen);
        p.setBrush(colors::grid());
        p.drawRoundedRect(bar, 1.5, 1.5);
        const double range = m_c.hi[ch] - m_c.lo[ch];
        if (!known || range <= 0) continue;
        const double f = std::clamp((m_c.v[ch] - m_c.lo[ch]) / range, 0.0, 1.0);
        p.setBrush(color);
        if (ch == Pan || ch == Tilt) p.drawRoundedRect(QRectF(bar.left() + f * (bar.width() - 5), bar.top() - 1, 5, 5), 2, 2);  // a place, not an amount
        else p.drawRoundedRect(QRectF(bar.left(), bar.top(), f * bar.width(), bar.height()), 1.5, 1.5);
    }
}

FramingWindow::FramingWindow(const QString &name, const QString &title, Cameras cameras, Feed feed, Values values, QWidget *parent)
    : QWidget(parent, Qt::Window), m_name(name), m_cameras(std::move(cameras)), m_feed(std::move(feed)), m_values(std::move(values))
{
    setWindowTitle(title);
    setMinimumSize(240, 150);
    resize(760, 430);
    restoreGeometry(QSettings().value(QStringLiteral("framingWindow/") + m_name).toByteArray());
    auto *full = new QShortcut(Qt::Key_F11, this);
    connect(full, &QShortcut::activated, this, &FramingWindow::toggleFullScreen);
    m_timer = new QTimer(this);
    m_timer->setInterval(50);
    connect(m_timer, &QTimer::timeout, this, &FramingWindow::refresh);
}

void FramingWindow::toggleFullScreen()
{
    if (isFullScreen()) showNormal();
    else showFullScreen();
}

void FramingWindow::refresh()
{
    const QStringList ids = m_cameras();
    if (ids.size() != m_views.size()) {
        while (m_views.size() > ids.size()) {
            delete m_views.takeLast();
            if (!m_strips.isEmpty()) delete m_strips.takeLast();
        }
        while (m_views.size() < ids.size()) {
            auto *v = new FramingView(this);
            v->setMinimumHeight(0);
            v->installEventFilter(this);
            v->show();
            m_views << v;
            if (!m_values) continue;
            auto *s = new ValueStrip(this);
            s->installEventFilter(this);
            QStringList names;
            for (int ch = ColorTemp; ch < kChannelCount; ++ch) names << QStringLiteral("%1 = %2").arg(channelShort(ch), channelName(ch));
            s->setToolTip(L("What the camera tells now. A value that changes lights up in its color; a dim one is not used in the camera's exposure or white balance mode\n%1",
                            "カメラの今の値です。変わっている値は、その項目の色で光ります。暗い値は、今の露出やホワイトバランスのモードでは使われていません\n%1").arg(names.join(QStringLiteral("、"))));
            s->show();
            m_strips << s;
        }
        arrange();
    }
    m_ids = ids;
    for (int i = 0; i < m_views.size(); ++i) {
        m_feed(m_views[i], m_ids[i]);
        if (i < m_strips.size()) m_strips[i]->setValues(m_values(m_ids[i]));
    }
    update();
}

// As many columns as give the largest pictures.
void FramingWindow::arrange()
{
    const int n = int(m_views.size());
    if (n == 0) return;
    const QRect area = rect().adjusted(kGap, kGap, -kGap, -kGap);
    int columns = 1;
    double best = 0.0;
    for (int c = 1; c <= n; ++c) {
        const int rows = (n + c - 1) / c;
        const double w = double(area.width() - (c - 1) * kGap) / c, h = double(area.height() - (rows - 1) * kGap) / rows;
        const double size = std::min(w, (h - (m_values ? ValueStrip::heightFor(int(w)) : 0)) * 16.0 / 9.0);
        if (size > best + 0.5) {
            best = size;
            columns = c;
        }
    }
    const int rows = (n + columns - 1) / columns;
    for (int i = 0; i < n; ++i) {
        const int c = i % columns, r = i / columns;
        const int x0 = area.left() + (area.width() + kGap) * c / columns, x1 = area.left() + (area.width() + kGap) * (c + 1) / columns - kGap;
        const int y0 = area.top() + (area.height() + kGap) * r / rows, y1 = area.top() + (area.height() + kGap) * (r + 1) / rows - kGap;
        const int strip = i < m_strips.size() ? ValueStrip::heightFor(x1 - x0) + 2 : 0;
        const bool room = y1 - y0 >= strip + 50;  // a very small window keeps the pictures
        m_views[i]->setGeometry(x0, y0, std::max(1, x1 - x0), std::max(1, y1 - y0 - (room ? strip : 0)));
        if (!strip) continue;
        m_strips[i]->setVisible(room);
        m_strips[i]->setGeometry(x0, y1 - strip + 2, std::max(1, x1 - x0), strip - 2);
    }
}

void FramingWindow::showEvent(QShowEvent *e)
{
    QWidget::showEvent(e);
    refresh();
    m_timer->start();
    emit visibleChanged(true);
}

void FramingWindow::hideEvent(QHideEvent *e)
{
    QWidget::hideEvent(e);
    m_timer->stop();
    QSettings().setValue(QStringLiteral("framingWindow/") + m_name, saveGeometry());
    if (!isMinimized()) emit visibleChanged(false);
}

void FramingWindow::resizeEvent(QResizeEvent *e)
{
    QWidget::resizeEvent(e);
    arrange();
}

void FramingWindow::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), colors::background());
    if (!m_views.isEmpty()) return;
    p.setPen(colors::dimText());
    p.drawText(rect(), Qt::AlignCenter, L("No camera", "カメラがありません"));
}

void FramingWindow::mouseDoubleClickEvent(QMouseEvent *) { toggleFullScreen(); }

bool FramingWindow::eventFilter(QObject *o, QEvent *e)
{
    if (e->type() == QEvent::MouseButtonPress && static_cast<QMouseEvent *>(e)->button() == Qt::LeftButton) {
        for (int i = 0; i < m_views.size() && i < m_ids.size(); ++i)
            if (m_views[i] == o || (i < m_strips.size() && m_strips[i] == o)) emit cameraClicked(m_ids[i]);
    }
    return QWidget::eventFilter(o, e);
}

} // namespace fh
