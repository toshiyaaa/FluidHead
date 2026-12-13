#include "ui/QuickPanel.h"

#include "core/Lang.h"
#include "drivers/CameraDriver.h"
#include "ui/Theme.h"

#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace fh {

int QuickPanel::speed() { return std::clamp(QSettings().value(QStringLiteral("quickSpeed"), 1).toInt(), 0, 2); }

bool isAt(const QuickPosition &q, const CameraDriver &d)
{
    return d.hasValue(Pan) && d.hasValue(Tilt) && d.hasValue(Zoom) && std::abs(d.value(Pan) - q.pan) <= 4 && std::abs(d.value(Tilt) - q.tilt) <= 4 &&
           std::abs(d.value(Zoom) - q.zoom) <= 40;
}

QuickPanel::QuickPanel(int count, int columns, bool large, QWidget *parent)
    : QWidget(parent), m_large(large), m_used(count, false)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(4);
    auto *top = new QHBoxLayout;
    top->setSpacing(4);
    if (!large) top->addWidget(makeSection(L("Quick positions", "クイックポジション"), this), 1);
    m_store = new QPushButton(L("Store", "記憶"), this);
    m_store->setToolTip(L("Press, then a number: remembers where the camera is now under that number. Press again to cancel", "押してから番号を押すと、カメラの今の位置をその番号に記憶します。もう一度押すと取り消します"));
    m_store->setFocusPolicy(Qt::NoFocus);
    m_store->setProperty("kind", QStringLiteral("store"));
    connect(m_store, &QPushButton::clicked, this, [this] { setArmed(!m_armed); });
    top->addWidget(m_store);
    m_speed = new QComboBox(this);
    m_speed->addItems({L("Slow", "ゆっくり"), L("Mid", "ふつう"), L("Fast", "速く")});
    m_speed->setCurrentIndex(speed());
    m_speed->setToolTip(L("How fast the camera pans and tilts to the position. The camera decides the speed of the zoom", "パンとチルトの速さ。ズームの速さはカメラが決めます"));
    m_speed->setFocusPolicy(Qt::ClickFocus);
    connect(m_speed, &QComboBox::activated, this, [](int i) { QSettings().setValue(QStringLiteral("quickSpeed"), i); });
    m_speed->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_speed->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    // Always in sight, so that nobody moves the wrong camera.
    m_target = new QLabel(this);
    m_target->setObjectName(QStringLiteral("quickTarget"));
    m_target->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_target->setTextFormat(Qt::PlainText);
    m_target->setMinimumHeight(large ? 36 : 26);
    auto *second = new QHBoxLayout;
    second->setSpacing(4);
    if (large) {
        top->insertWidget(0, m_target, 1);
        top->addWidget(m_speed);
    } else {
        second->addWidget(m_target, 1);
        second->addWidget(m_speed);
    }
    if (!large) {
        auto *more = new QPushButton(L("More", "一覧"), this);
        more->setToolTip(L("Opens a window with more positions (F2)", "もっと多くの番号があるウィンドウを開きます（F2）"));
        more->setFocusPolicy(Qt::NoFocus);
        connect(more, &QPushButton::clicked, this, &QuickPanel::windowRequested);
        top->addWidget(more);
    }
    lay->addLayout(top);
    if (!large) lay->addLayout(second);
    auto *grid = new QGridLayout;
    grid->setSpacing(large ? 6 : 4);
    for (int i = 0; i < count; ++i) {
        auto *b = new QPushButton(QString::number(i + 1), this);
        b->setProperty("kind", QStringLiteral("quick"));
        b->setFocusPolicy(Qt::NoFocus);   // Space must not move the camera by accident
        b->setSizePolicy(QSizePolicy::Ignored, large ? QSizePolicy::Expanding : QSizePolicy::Fixed);
        b->setMinimumSize(large ? 72 : 30, large ? 44 : 28);
        b->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(b, &QPushButton::clicked, this, [this, i] { press(i + 1); });
        connect(b, &QWidget::customContextMenuRequested, this, [this, b, i](const QPoint &at) {
            QMenu menu(this);
            menu.addAction(L("Store the current position here", "今の位置をここに記憶"), this, [this, i] { emit storeRequested(i + 1); })->setEnabled(m_enabled);
            menu.addAction(L("Name…", "名前…"), this, [this, i] { emit renameRequested(i + 1); })->setEnabled(m_used[i]);
            menu.addAction(L("Clear", "消去"), this, [this, i] { emit clearRequested(i + 1); })->setEnabled(m_used[i]);
            menu.exec(b->mapToGlobal(at));
        });
        grid->addWidget(b, i / columns, i % columns);
        grid->setColumnStretch(i % columns, 1);
        m_buttons << b;
    }
    lay->addLayout(grid, 1);
    m_disarm = new QTimer(this);
    m_disarm->setSingleShot(true);
    m_disarm->setInterval(8000);
    connect(m_disarm, &QTimer::timeout, this, [this] { setArmed(false); });
}

void QuickPanel::setArmed(bool on)
{
    m_armed = on && m_enabled;
    if (m_armed) m_disarm->start();
    else m_disarm->stop();
    setStyleProperty(m_store, "live", m_armed);
    for (auto *b : std::as_const(m_buttons)) setStyleProperty(b, "armed", m_armed);
}

void QuickPanel::press(int number)
{
    if (m_armed) {
        setArmed(false);
        emit storeRequested(number);
    } else if (m_used[number - 1]) {
        emit goRequested(number);
    }
}

void QuickPanel::refresh(const CameraConfig *camera, int index, const CameraDriver *driver, bool enabled)
{
    m_enabled = enabled && camera && driver && driver->isOnline();
    // "Store" was meant for the camera chosen at that time.
    const QString id = camera ? camera->id : QString();
    if (m_armed && (!m_enabled || id != m_camera)) setArmed(false);
    m_camera = id;
    m_store->setEnabled(m_enabled);
    static const char *const kBands[] = {"#1F6FB2", "#B2541F", "#2E7D4F", "#7A4BB0", "#A33A63", "#7A6A1C"};
    const bool online = driver && driver->isOnline();
    const QString look = QStringLiteral("background: %1; color: %2; border-radius: 4px; padding: 0 8px; font-weight: 700; font-size: %3px;")
                             .arg(camera && online ? QLatin1String(kBands[std::max(0, index) % std::size(kBands)]) : QLatin1String("#3A3F46"),
                                  camera && online ? QLatin1String("#FFFFFF") : QLatin1String("#B8BEC6")).arg(m_large ? 18 : 14);
    if (m_target->styleSheet() != look) m_target->setStyleSheet(look);
    const QString full = !camera ? L("No camera chosen", "カメラが選ばれていません")
                       : online ? camera->name : L("%1 (not connected)", "%1（未接続）").arg(camera->name);
    const QString shown = m_target->fontMetrics().elidedText(full, Qt::ElideRight, std::max(20, m_target->width() - 18));
    if (m_target->text() != shown) m_target->setText(shown);
    const QString hint = L("The buttons below move this camera: %1", "下のボタンで動くカメラ：%1").arg(full);
    if (m_target->toolTip() != hint) m_target->setToolTip(hint);
    if (m_speed->currentIndex() != speed()) m_speed->setCurrentIndex(speed());  // changed in the other panel
    for (int i = 0; i < m_buttons.size(); ++i) {
        const QuickPosition *q = camera ? camera->quickPosition(i + 1) : nullptr;
        m_used[i] = q != nullptr;
        QPushButton *b = m_buttons[i];
        const QString name = q ? q->name : QString();
        QString text = QString::number(i + 1);
        if (m_large && !name.isEmpty()) text += QLatin1Char('\n') + b->fontMetrics().elidedText(name, Qt::ElideRight, b->width() - 12);
        text.replace(QLatin1Char('&'), QLatin1String("&&"));
        if (b->text() != text) b->setText(text);
        const QString tip = !q ? L("%1: empty. \"Store\", then this button, remembers the current position", "%1：空き。「記憶」を押してからここを押すと、今の位置を記憶します").arg(i + 1)
                               : L("%1 %2\nClick to go there. Right-click to store, name or clear", "%1 %2\nクリックでその位置へ動きます。右クリックで記憶し直し・名前・消去").arg(i + 1).arg(name);
        if (b->toolTip() != tip) b->setToolTip(tip);
        b->setEnabled(m_enabled || q);
        setStyleProperty(b, "used", q != nullptr);
        setStyleProperty(b, "there", q && driver && driver->isOnline() && isAt(*q, *driver));
    }
}

} // namespace fh
