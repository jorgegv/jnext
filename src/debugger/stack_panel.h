#pragma once

#include <QWidget>
#include <QTableWidget>

#include "debug/long_address.h"
#include "debugger/capability_gate.h"

namespace jnext { namespace dbg { class Debugger; } }

/// Debugger panel showing the Z80 stack contents as 16-bit values.
/// Displays from SP upward: address, 16-bit word, hi byte, lo byte.
class QLabel;

class StackPanel : public QWidget {
    Q_OBJECT
public:
    /// @param dbg  the debugger backend every read goes through (GH #278 WP4a);
    ///             null shows nothing.
    explicit StackPanel(const jnext::dbg::Debugger* dbg, QWidget* parent = nullptr);

    void refresh();
    void set_paused(bool paused);

    /// The target's register validity: with the Core group invalid there is no SP, so no row is listed (the reason shows).
    void set_capabilities(const jnext::dbggate::CapabilityView& view);

    /// GH #360 - Friendly or Physical in the Memory column.
    void set_address_style(jnext::dbg::AddressStyle st) { style_ = st; }

    QSize sizeHint() const override { return QSize(400, 300); }

private:
    void create_ui();

    const jnext::dbg::Debugger* dbg_;
    bool paused_ = false;
    jnext::dbg::AddressStyle style_ = jnext::dbg::AddressStyle::Friendly;
    QTableWidget* table_ = nullptr;
    QLabel* reason_ = nullptr;
    jnext::dbggate::CapabilityView caps_;

    static constexpr int STACK_ROWS = 24;  // show 24 stack entries
};
