#include "debugger/remote_target_dialog.h"

#include "debugger/capability_gate.h"
#include "debugger/debugger_manager.h"
#include "platform/config_keys.h"
#include "remote/client_link.h"

#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace {
QSpinBox* make_spin(QWidget* parent, const char* key_object, config_keys::KeyId id, const QString& suffix) {
    auto* box = new QSpinBox(parent);
    box->setObjectName(QString::fromLatin1(key_object));
    box->setRange(static_cast<int>(config_keys::info(id).lo), static_cast<int>(config_keys::info(id).hi));
    if (!suffix.isEmpty()) box->setSuffix(suffix);
    return box;
}
}  // namespace

// Every input widget is named for the one `remote.*` key it edits, so "every dialog field is reachable from
// the command line" is a check on object names (RTD-10).
RemoteTargetDialog::RemoteTargetDialog(DebuggerManager* manager, QWidget* parent)
    : QDialog(parent), mgr_(manager) {
    setObjectName(QStringLiteral("RemoteTargetDialog"));
    setWindowTitle(tr("Remote Target"));
    setModal(false);

    auto* form = new QFormLayout;
    host_edit_ = new QLineEdit(this);
    host_edit_->setObjectName(QStringLiteral("remote.host"));
    host_edit_->setToolTip(tr("The remote JNEXT's address: a name, an IPv4 address or an IPv6 address."));
    form->addRow(tr("Host:"), host_edit_);
    port_spin_ = make_spin(this, "remote.port", config_keys::KeyId::RemotePort, QString());
    port_spin_->setToolTip(tr("The remote JNEXT's DZRP port (its --dzrp-port)."));
    form->addRow(tr("Port:"), port_spin_);
    connect_timeout_spin_ = make_spin(this, "remote.connect_timeout_ms", config_keys::KeyId::RemoteConnectTimeoutMs,
                                      tr(" ms"));
    form->addRow(tr("Connect timeout:"), connect_timeout_spin_);
    response_timeout_spin_ = make_spin(this, "remote.response_timeout_ms",
                                       config_keys::KeyId::RemoteResponseTimeoutMs, tr(" ms"));
    form->addRow(tr("Reply timeout:"), response_timeout_spin_);

    status_label_ = new QLabel(this);
    status_label_->setObjectName(QStringLiteral("remoteStatusLabel"));
    status_label_->setTextFormat(Qt::PlainText);
    status_label_->setWordWrap(true);

    connect_button_ = new QPushButton(tr("Connect"), this);
    connect_button_->setObjectName(QStringLiteral("remoteConnectButton"));
    disconnect_button_ = new QPushButton(tr("Disconnect"), this);
    disconnect_button_->setObjectName(QStringLiteral("remoteDisconnectButton"));
    close_button_ = new QPushButton(tr("Close"), this);
    close_button_->setObjectName(QStringLiteral("remoteCloseButton"));
    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    buttons->addWidget(connect_button_);
    buttons->addWidget(disconnect_button_);
    buttons->addWidget(close_button_);

    auto* top = new QVBoxLayout(this);
    top->addLayout(form);
    top->addWidget(status_label_);
    top->addLayout(buttons);

    connect(connect_button_, &QPushButton::clicked, this, &RemoteTargetDialog::on_connect);
    connect(disconnect_button_, &QPushButton::clicked, mgr_, &DebuggerManager::disconnect_remote);
    connect(close_button_, &QPushButton::clicked, this, &QDialog::close);
    connect(mgr_, &DebuggerManager::remote_status_changed, this, &RemoteTargetDialog::sync_status);
    seed_from_manager();
    sync_status();
}

void RemoteTargetDialog::seed_from_manager() {
    const auto& s = mgr_->remote_settings();
    host_edit_->setText(QString::fromStdString(s.spec.host));
    port_spin_->setValue(s.spec.port);
    connect_timeout_spin_->setValue(static_cast<int>(s.connect_timeout.count()));
    response_timeout_spin_->setValue(static_cast<int>(s.response_timeout.count()));
}

void RemoteTargetDialog::showEvent(QShowEvent* e) {
    // Seeded from the session settings whenever shown with no session of any kind.
    if (!mgr_->remote_busy()) seed_from_manager();
    QDialog::showEvent(e);
    sync_status();
}

void RemoteTargetDialog::sync_status() {
    status_label_->setText(mgr_->remote_status().text);
    const bool session = mgr_->remote_busy();
    connect_button_->setEnabled(!session);
    disconnect_button_->setEnabled(session);
    for (QWidget* w : {static_cast<QWidget*>(host_edit_), static_cast<QWidget*>(port_spin_),
                       static_cast<QWidget*>(connect_timeout_spin_), static_cast<QWidget*>(response_timeout_spin_)})
        w->setEnabled(!session);
}

void RemoteTargetDialog::on_connect() {
    const std::string host = host_edit_->text().trimmed().toStdString();
    std::string why;
    if (!jnext::remote::valid_link_host(host, why)) {
        // Refused where it is typed; nothing starts.
        status_label_->setText(tr("Invalid host: %1").arg(jnext::dbggate::display_text(why, jnext::dbggate::kReasonChars)));
        return;
    }
    jnext::remote::dzrp::RemoteSettings s;
    s.spec.host = host;
    s.spec.port = static_cast<std::uint16_t>(port_spin_->value());
    s.connect_timeout = std::chrono::milliseconds(connect_timeout_spin_->value());
    s.response_timeout = std::chrono::milliseconds(response_timeout_spin_->value());
    mgr_->connect_remote(s, /*remember=*/true);
}
