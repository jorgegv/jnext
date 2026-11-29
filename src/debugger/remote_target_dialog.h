#pragma once

// GH #517 (epic #486 R2.5): Debug > Remote Target... - connect the debugger to ANOTHER jnext over DZRP.
// Modeless, one instance per DebuggerManager. Host, port and the two timeouts are the `remote.*` settings
// (the same keys, ranges and host grammar as Preferences and --set); TCP is the only link. A connect
// that succeeds is remembered by MainWindow; a failure shows its reason here, in the status bar and in the log.

#include <QDialog>

#include <functional>

class DebuggerManager;
class QWidget;
namespace jnext { namespace remote { namespace dzrp { class DzrpTarget; } } }
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

class RemoteTargetDialog : public QDialog {
    Q_OBJECT
public:
    RemoteTargetDialog(DebuggerManager* manager, QWidget* parent);

protected:
    void showEvent(QShowEvent* e) override;

private slots:
    void on_connect();
    void sync_status();

private:
    void seed_from_manager();
    DebuggerManager* mgr_;
    QLineEdit*   host_edit_;
    QSpinBox*    port_spin_;
    QSpinBox*    connect_timeout_spin_;
    QSpinBox*    response_timeout_spin_;
    QLabel*      status_label_;
    QPushButton* connect_button_;
    QPushButton* disconnect_button_;
    QPushButton* close_button_;
};

/// GH #522: a dezogif_ng stub may hold patches a lost session left. After a connect: ask once whether to restore them
/// (never writes unasked); with no parent window only say what is left.
void offer_leftover(QWidget* parent, jnext::remote::dzrp::DzrpTarget& target,
                    const std::function<bool()>& still_current = {});
