#include "ui/CameraDialog.h"
#include "core/Lang.h"
#include "drivers/CameraDriver.h"
#include "drivers/CameraInfo.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace fh {

CameraDialog::CameraDialog(const CameraConfig &cfg, const Project &project, CameraDriver *driver, QWidget *parent)
    : QDialog(parent), m_cfg(cfg), m_project(project), m_driver(driver)
{
    setWindowTitle(L("Camera settings", "カメラの設定"));
    auto *lay = new QVBoxLayout(this);
    auto *form = new QFormLayout;
    m_name = new QLineEdit(cfg.name, this);
    form->addRow(L("Name", "名前"), m_name);
    m_protocol = new QComboBox(this);
    for (Protocol p : {Protocol::ViscaUdp, Protocol::ViscaTcp, Protocol::PanasonicPtz, Protocol::Panasonic, Protocol::Simulator})
        m_protocol->addItem(protocolName(p), int(p));
    m_protocol->setCurrentIndex(m_protocol->findData(int(cfg.protocol)));
    form->addRow(L("Protocol", "通信方式"), m_protocol);
    m_host = new QLineEdit(cfg.host, this);
    m_host->setPlaceholderText(L("e.g. 192.168.1.100", "例：192.168.1.100"));
    form->addRow(L("IP address", "IP アドレス"), m_host);
    m_port = new QSpinBox(this);
    m_port->setRange(1, 65535);
    m_port->setValue(cfg.port > 0 ? cfg.port : 52381);
    form->addRow(L("Port", "ポート"), m_port);
    m_address = new QSpinBox(this);
    m_address->setRange(1, 7);
    m_address->setValue(cfg.address);
    m_address->setToolTip(L("Camera address for IP VISCA (TCP). Usually 1", "IP VISCA（TCP）で使うカメラのアドレス。ふつうは 1"));
    form->addRow(L("VISCA address", "VISCA アドレス"), m_address);
    auto *rev = new QHBoxLayout;
    const auto box = [&](const QString &text, bool on) {
        auto *b = new QCheckBox(text, this);
        b->setChecked(on);
        b->setToolTip(L("Turns the manual control the other way round. Presets are not affected", "手動操作の向きを逆にします。プリセットの動きは変わりません"));
        rev->addWidget(b);
        return b;
    };
    m_revPan = box(L("Pan", "パン（左右）"), cfg.reversePan);
    m_revTilt = box(L("Tilt", "チルト（上下）"), cfg.reverseTilt);
    m_revZoom = box(L("Zoom", "ズーム"), cfg.reverseZoom);
    rev->addStretch();
    form->addRow(L("Reverse controls", "操作を反転"), rev);
    auto *info = new QVBoxLayout;
    m_info = new QLabel(this);
    m_info->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_info->setWordWrap(true);
    info->addWidget(m_info);
    m_read = new QPushButton(L("Read camera information again", "カメラの情報を再取得"), this);
    m_read->setAutoDefault(false);
    m_read->setToolTip(L("Asks the device at the address above who it is. Use it after changing the IP address or replacing the camera. OK keeps the result", "上のアドレスにいるカメラに、MAC アドレスと機種を聞き直します。IP アドレスを変えたときや、カメラを入れ替えたときに使います。OK で保存します"));
    connect(m_read, &QPushButton::clicked, this, &CameraDialog::readInfo);
    info->addWidget(m_read, 0, Qt::AlignLeft);
    form->addRow(L("Camera", "カメラの情報"), info);
    lay->addLayout(form);
    showInfo();

    auto *note = new QLabel(L("FoMaKo FMK20SDI: port 52381 for VISCA over IP (UDP), port 5678 for IP VISCA (TCP).\nSony BRC / SRG / ILME-FR7: VISCA over IP (UDP), port 52381. Switch VISCA over IP on in the camera.\nPanasonic AW-HE / AW-UE: \"Panasonic HTTP (PTZ)\", port 80. AW-UE4: \"Panasonic HTTP (AW-UE4)\"; it cuts its picture out of a wide one and has three fixed speeds.\nTried on a camera: FMK20SDI and AW-UE4. The others follow the makers' command lists.\nThe simulator is a virtual camera on screen, for trying moves without hardware.", "FoMaKo FMK20SDI：VISCA over IP（UDP）はポート 52381、IP VISCA（TCP）はポート 5678。\n"
                                           "Sony BRC／SRG／ILME-FR7：VISCA over IP（UDP）、ポート 52381。カメラ側で VISCA over IP をオンにします。\n"
                                           "Panasonic AW-HE／AW-UE：Panasonic HTTP（首振り）、ポート 80。AW-UE4 だけは専用の通信方式を選びます（広い画から切り出す方式で、速さは 3 段階）。\n"
                                           "実機で確かめたのは FMK20SDI と AW-UE4 です。ほかはメーカーの命令表どおりに作ったもので、実機では未確認です。\n"
                                           "シミュレーターは画面の中だけの仮想カメラです（実機なしで動きを試せます）。"), this);
    note->setWordWrap(true);
    note->setProperty("role", QStringLiteral("note"));
    lay->addWidget(note);

    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(bb);
    connect(m_protocol, &QComboBox::currentIndexChanged, this, &CameraDialog::onProtocol);
    onProtocol();
    resize(460, sizeHint().height());
}

void CameraDialog::onProtocol()
{
    const auto p = Protocol(m_protocol->currentData().toInt());
    const bool net = p != Protocol::Simulator;
    m_host->setEnabled(net);
    m_port->setEnabled(net);
    m_address->setEnabled(p == Protocol::ViscaTcp);
    m_read->setEnabled(net && !m_reading);
    // Switch the port to the protocol's default unless the user typed another one.
    if (net && (m_port->value() == 52381 || m_port->value() == 5678 || m_port->value() == 80)) m_port->setValue(defaultPort(p));
}

void CameraDialog::showInfo(const QString &problem)
{
    QStringList lines;
    if (!problem.isEmpty()) lines << problem;
    if (!m_cfg.mac.isEmpty()) lines << L("MAC address: %1", "MAC アドレス：%1").arg(m_cfg.mac);
    if (!m_cfg.model.isEmpty()) lines << L("Model: %1 (version %2)", "機種：%1（バージョン %2）").arg(m_cfg.model, m_cfg.firmware);
    for (const auto &o : m_project.cameras)
        if (o.id != m_cfg.id && !o.mac.isEmpty() && o.mac == m_cfg.mac)
            lines << L("Caution: \"%1\" is registered with the same MAC address. Is it the same camera?", "注意：「%1」と同じ MAC アドレスです。同じカメラではありませんか").arg(o.name);
    if (lines.isEmpty()) lines << L("Not read yet", "まだ取得していません");
    m_info->setText(lines.join(QLatin1Char('\n')));
}

void CameraDialog::readInfo()
{
    const CameraConfig c = result();
    if (c.host.isEmpty()) {
        showInfo(L("Enter the IP address first", "先に IP アドレスを入れてください"));
        return;
    }
    // The connected camera has told its model already; only another address is asked over VISCA.
    const bool known = m_driver && m_driver->isOnline() && !m_driver->versionAnswer().isEmpty() && m_driver->config().host == c.host &&
                       m_driver->config().port == c.port && m_driver->config().protocol == c.protocol;
    const QByteArray version = known ? m_driver->versionAnswer() : QByteArray();
    m_reading = true;
    m_read->setEnabled(false);
    m_info->setText(L("Reading…", "取得しています…"));
    auto *reader = new CameraInfoReader(c, known, this);
    connect(reader, &CameraInfoReader::done, this, [this, version, host = c.host](CameraInfo i) {
        m_reading = false;
        onProtocol();
        if (!version.isEmpty()) parseVersion(version, &i);
        if (i.mac.isEmpty() && !i.answered) {
            showInfo(L("No answer from %1. Nothing was changed", "%1 から応答がありません。情報は元のままです").arg(host));
            return;
        }
        m_cfg.mac = i.mac;
        m_cfg.model = i.model;
        m_cfg.firmware = i.firmware;
        // The two kinds of Panasonic cameras need different commands: choose by the model.
        if (i.answered && m_cfg.panasonic()) {
            const Protocol right = i.model == QStringLiteral("AW-UE4") ? Protocol::Panasonic : Protocol::PanasonicPtz;
            m_protocol->setCurrentIndex(m_protocol->findData(int(right)));
        }
        showInfo(i.answered ? QString() : L("The device is there, but does not answer. Check protocol and port", "機器はありますが、カメラとしての応答がありません。通信方式とポートを確かめてください"));
    });
}

void CameraDialog::accept()
{
    const CameraConfig c = result();
    for (const auto &o : m_project.cameras) {
        if (o.id == c.id) continue;
        QString problem;
        if (o.name == c.name)
            problem = L("There is already a camera named \"%1\". Give this one another name, so that they can be told apart", "「%1」という名前のカメラがすでにあります。見分けられるように、別の名前にしてください").arg(c.name);
        else if (c.protocol != Protocol::Simulator && o.protocol != Protocol::Simulator && !c.host.isEmpty() && o.host == c.host &&
                 (c.protocol != Protocol::ViscaTcp || o.protocol != Protocol::ViscaTcp || (o.address == c.address && o.port == c.port)))
            problem = L("\"%1\" already uses the address %2. With the same address both would be the same camera", "「%1」がすでに %2 を使っています。同じアドレスでは、2 つとも同じカメラになってしまいます").arg(o.name, c.host);
        if (problem.isEmpty()) continue;
        QMessageBox::warning(this, windowTitle(), problem);
        return;
    }
    QDialog::accept();
}

CameraConfig CameraDialog::result() const
{
    CameraConfig c = m_cfg;
    c.name = m_name->text().trimmed().isEmpty() ? L("Camera", "カメラ") : m_name->text().trimmed();
    c.changeProtocol(Protocol(m_protocol->currentData().toInt()));
    c.host = c.protocol == Protocol::Simulator ? QStringLiteral("sim") : m_host->text().trimmed();
    c.port = c.protocol == Protocol::Simulator ? 0 : m_port->value();
    c.address = m_address->value();
    c.reversePan = m_revPan->isChecked();
    c.reverseTilt = m_revTilt->isChecked();
    c.reverseZoom = m_revZoom->isChecked();
    return c;
}

} // namespace fh
