#include "ui/CameraDialog.h"
#include "core/Lang.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>
#include <QVBoxLayout>

namespace fh {

CameraDialog::CameraDialog(const CameraConfig &cfg, QWidget *parent)
    : QDialog(parent), m_cfg(cfg)
{
    setWindowTitle(L("Camera settings", "カメラの設定"));
    auto *lay = new QVBoxLayout(this);
    auto *form = new QFormLayout;
    m_name = new QLineEdit(cfg.name, this);
    form->addRow(L("Name", "名前"), m_name);
    m_protocol = new QComboBox(this);
    for (Protocol p : {Protocol::ViscaUdp, Protocol::ViscaTcp, Protocol::Simulator})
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
    lay->addLayout(form);

    auto *note = new QLabel(L("FoMaKo FMK20SDI: port 52381 for VISCA over IP (UDP), port 5678 for IP VISCA (TCP).\nThe simulator is a virtual camera on screen, for trying moves without hardware.", "FoMaKo FMK20SDI：VISCA over IP（UDP）はポート 52381、IP VISCA（TCP）はポート 5678。\n"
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
    // Switch the port to the protocol's default unless the user typed another one.
    if (net && (m_port->value() == 52381 || m_port->value() == 5678)) m_port->setValue(defaultPort(p));
}

CameraConfig CameraDialog::result() const
{
    CameraConfig c = m_cfg;
    c.name = m_name->text().trimmed().isEmpty() ? L("Camera", "カメラ") : m_name->text().trimmed();
    c.protocol = Protocol(m_protocol->currentData().toInt());
    c.host = c.protocol == Protocol::Simulator ? QStringLiteral("sim") : m_host->text().trimmed();
    c.port = c.protocol == Protocol::Simulator ? 0 : m_port->value();
    c.address = m_address->value();
    c.reversePan = m_revPan->isChecked();
    c.reverseTilt = m_revTilt->isChecked();
    c.reverseZoom = m_revZoom->isChecked();
    return c;
}

} // namespace fh
