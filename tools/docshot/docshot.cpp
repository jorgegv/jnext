// docshot — regenerate the user guide's Qt screenshots from the running
// product, headlessly.
// ===========================================================================
//
// WHY THIS EXISTS
//
// Every picture of a Qt widget in src/doc/user-guide/img — the debugger
// panels, the main emulator window, the Preferences dialog. Until this tool
// they were hand-captured, and nothing compared them against the UI they claim
// to show: `make docs-check` proves the rendered HTML matches the
// markdown, and it cannot see inside a PNG. So a screenshot could contradict
// the prose directly beneath it with every gate green — which has now happened
// four times. GH #225 added an Enabled column and a master switch to the
// Breakpoints panel and left the picture above the description showing neither
// (caught in review); GH #22 replaced the Video panel's one-line HC/VC header
// with four labelled raster counters, a Region readout, a ULA-fetch readout
// and a frame diagram, and left debugger-video.png showing the old header (not
// caught at all — it was still stale two issues later). The other two are the
// main window and the Preferences dialog; see THE TWO NON-DEBUGGER QT WIDGETS
// below.
//
// This tool is the answer to "re-capture it in the same change": one command,
// no display, no mouse, deterministic content.
//
// WHAT IT DOES
//
//   1. Boots a real ZX Next from the SD image — nextboot.rom -> TBBLUE.FW ->
//      NextZXOS — for exactly kBootFrames frames with the RTC pinned, which is
//      the same state the regression suite's `boot-nextzxos-welcome` row
//      captures. That is what puts real ROM code under the disassembly panel,
//      a real stack under the Stack panel, and a real screen in the Video
//      panel's composite view.
//   2. Brings up the REAL DebuggerWindow through the production path
//      (DebuggerManager::set_enabled(true), then on_pause() — what Alt+D
//      followed by F9 does), so every panel is filled by the same code the
//      user's panels are filled by. Nothing here reimplements a panel.
//   3. Renders the window once per shot and CROPS each panel out of that
//      render, using the panel's own geometry (mapTo + size). No panel is
//      reparented or resized, so no image can show a layout the window does
//      not actually have, and the panel crops line up with debugger-window.png
//      by construction.
//
// THE SOURCE-DEBUGGING SHOTS (GH #426)
//
// Group 4, last, loads a committed z88dk fixture (test/fixtures/z88dk, the
// program the user guide's source-debugging section is written on) through the
// production load and sidecar path, runs it to a `file:line` breakpoint and
// captures the Source tab, the Breakpoints tab, the coverage tint, the Borland
// scheme and a banked stop. See load_and_stop().
//
// THE CONTENT FIXTURE, AND WHY IT IS HONEST
//
// NextZXOS at its welcome screen drives no sprites, no Copper program and no
// AY register. Those three panels would therefore be pictures of an empty
// table, which teaches a reader nothing about the columns the guide describes
// beside them — the old hand-captured sprites/copper images came from a demo
// program for exactly this reason. So after the boot-state shots are taken,
// this tool writes a small fixture THROUGH THE REAL HARDWARE WRITE PATHS
// (SpriteEngine::write_slot_select/write_attribute, NR 0x61/0x62/0x60 for the
// Copper, TurboSound::reg_addr/reg_write for the AY chips), runs two more
// frames so the Copper is genuinely executing and the sprites are genuinely
// composited, and only then captures those three panels. The panels decode
// real machine state produced by the real write paths; nothing is drawn by
// hand. The order matters and is fixed: every boot-state shot is taken BEFORE
// the fixture is applied.
//
// DETERMINISM
//
//   * The QPA platform is `offscreen`, with a screen described big enough
//     (3000x2200) that the debugger window opens at the size asked for rather
//     than clamped to it — the same configfile idiom as
//     test/debugger/window_grow_test.cpp.
//   * JNEXT_CONFIG_DIR is redirected to a throwaway directory, so a developer's
//     saved Debugger.conf geometry cannot change the shot (and this run cannot
//     change their geometry). It is set AFTER the SD image is resolved, since
//     the default SD location is derived from the same variable.
//   * The Qt style is forced to Fusion, so the images do not carry whichever
//     desktop theme the developer happens to run.
//   * The RTC is pinned, so the NextZXOS clock is the same every run.
//
// SD CARD
//
// A NextZXOS image is required; there is no useful screenshot of a machine
// with no ROMs. Resolution order is the project's existing one:
// --sdcard PATH, then $JNEXT_TEST_SD_IMAGE, then the location jnext itself
// falls back to (sdcard::default_sdcard_image_path()). jnext opens an image
// read-write and NextZXOS writes to it, so `make docs-screenshots` hands this
// tool a reflink clone rather than the master — see the Makefile target.
//
// THE TWO NON-DEBUGGER QT WIDGETS (GH #275)
//
// The guide has two more pictures of a Qt widget: the main emulator window and
// the Preferences dialog. Both were hand-captured, and both went stale exactly
// the way the debugger ones did — gui-main-window.png predates the Soft Reset
// toolbar button (GH #45, 2026-07-24; the image was committed 2026-07-20) and
// shows three toolbar icons where the product builds four, and
// preferences-startup.png sat through two tab additions showing four tabs under
// prose that said six. So they are captured here too, which is what makes the
// guide's Qt screenshots ONE regenerable set rather than a mixed one.
//
// The two reasons the header used to give for leaving them out were both
// wrong, and are recorded here so they are not re-derived:
//
//   "MainWindow needs an SDL audio device"  — it does not. The audio path
//     belongs to QtApp, not to MainWindow; test/gui/main_window_accel_test.cpp
//     already builds the real MainWindow under the offscreen QPA platform with
//     no audio device at all.
//   "Preferences would publish the developer's own jnext.conf"  — it cannot,
//     for the same reason the debugger geometry cannot leak: JNEXT_CONFIG_DIR
//     is redirected to a throwaway directory below, and the dialog is handed a
//     default-constructed AppConfigData anyway.
//
// WHAT IT STILL DOES NOT COVER — stated rather than silently skipped:
//
//   every non-debugger, non-widget image   boot-splash, machine-*, layers-*,
//                              nextzxos-*, nxtel-online, first-boot,
//                              07-screenshot-diff — these are pictures of
//                              emulator OUTPUT, not of a Qt widget, and jnext
//                              already renders them itself via
//                              --delayed-screenshot.
//
// Run: ./build/docshot --out src/doc/user-guide/img [name ...]

#include "audio/turbosound.h"
#include "core/emulator.h"
#include "core/emulator_config.h"
#include "core/fat32_image.h"
#include "core/sdcard_provisioner.h"
#include "debug/breakpoints.h"
#include "debug/debug_state.h"
#include "debug/debugger.h"
#include "debug/raster_state.h"
#include "debugger/breakpoint_model.h"
#include "debugger/breakpoint_panel.h"
#include "debugger/cpu_panel.h"
#include "debugger/debugger_manager.h"
#include "debugger/debugger_window.h"
#include "debugger/remote_target_dialog.h"
#include "debugger/disasm_panel.h"
#include "debugger/script_panel.h"
#include "debugger/source_panel.h"
#include "debugger/stack_panel.h"
#include "debugger/video_panel.h"
#include "debugger/watch_panel.h"
#include "gui/app_config.h"
#include "gui/emulator_widget.h"
#include "gui/main_window.h"
#include "gui/desktop_color_scheme.h"
#include "gui/preferences_dialog.h"
#include "gui/sdcard_manager_dialog.h"
#include "gui/tape_browser_dialog.h"
#include "platform/emulator_boot.h"
#include "platform/sdcard_manager.h"
#include "platform/source_scheme.h"
#include "port/nextreg.h"
#include "script/script_host.h"
#include "video/sprites.h"
#include "video/timing.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QAction>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QMainWindow>
#include <QScrollArea>
#include <QScrollBar>
#include <QStatusBar>
#include <QStyleFactory>
#include <QTableView>
#include <QTableWidget>
#include <QDockWidget>
#include <QMainWindow>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QWidget>

#include <cstdarg>
#ifndef _WIN32
#include <signal.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace {

// ── Fixture constants ─────────────────────────────────────────────────

// Frames to the NextZXOS welcome screen. Same value as the
// `boot-nextzxos-welcome` row of test/00regression/regression_tests.conf, and
// for the same reason: it is where the boot has finished and nothing is
// animating, so the picture is stable.
// GH #369: 577, not 400: on the 26.11 card the firmware commits the machine type
// at frame 472 and the welcome screen is up at 577 (the row's @bf:577, which
// e04296c75 rebased from 400 on the 24.11 card). At 400 the capture is the
// TBBLUE firmware menu.
constexpr int kBootFrames = 577;
// Same pinned clock as that row, so the NextZXOS date is identical every run.
constexpr const char* kRtc = "2026-07-10T08:55:00";
// Rewind depth. Non-zero so the rewind toolbar is populated and appears in the
// window shot (it is hidden when the buffer is empty), and so the guide's
// picture of the window shows the same control bar a user with rewind on sees.
constexpr int kRewindFrames = 300;
// Window WIDTH for every capture — the width the committed debugger-window.png
// has, so the three top-area columns keep the proportions the guide's pages
// were written around. The height is NOT pinned; see the sizing block in
// main() for why.
constexpr int kWindowW = 1400;

// ── Small helpers ─────────────────────────────────────────────────────

int g_saved  = 0;
int g_failed = 0;

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void note(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stdout, fmt, ap);
    va_end(ap);
    std::fflush(stdout);
}

/// Let Qt apply pending layout/resize/paint work. A widget rendered in the
/// same turn as the resize that sized it renders at the OLD size.
void settle(int ms = 60) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

/// Stop the machine on the LAST PAPER SCANLINE of a frame, mid-line.
///
/// Where the machine stops decides what half the debugger shows. Left at the
/// frame boundary the boot loop ends on, every video view is blank — the
/// panels draw rows the raster has not reached yet as the dark "unrendered"
/// placeholder (the convention the guide's Video page describes), and at raw
/// VC 0 that is all of them. The last paper line is the position that shows
/// the most: the whole 256x192 screen has been drawn, the GH #22 header reads
/// `Region: Paper` with a real `ULA fetch` rather than `Border`/`Idle`, and
/// the dark bottom-border strip still demonstrates the convention itself.
///
/// The target cycle is DebuggerManager::on_run_to_eof()'s arithmetic with the
/// row as a parameter (frame start + row*line + half a line, rolled into the
/// next frame if that instant has passed), armed through the same
/// DebugState::run_to_cycle() primitive both Run-to-EOF and Run-to-EOSL use.
/// The row itself is not hard-coded: it is found by asking raster_state_at()
/// — the panel's own classifier — which is the last line it calls Paper, so
/// this follows the machine type rather than a table copied beside one.
bool run_to_last_paper_line(Emulator& emu, const jnext::dbg::Debugger& backend, DebuggerManager* mgr) {
    const VideoTiming& vt = emu.video_timing();
    const auto& t = emu.timing();
    const int hc_mid = static_cast<int>((t.master_cycles_per_line / 2) / 4);

    int raw_vc = -1;
    for (int v = vt.vc_max(); v >= 0; --v) {
        const RasterState rs = raster_state_at(vt, hc_mid, v,
                                               emu.ula().get_screen_mode_reg(),
                                               emu.ula().get_shadow_screen_en());
        if (rs.in_paper()) { raw_vc = v; break; }
    }
    if (raw_vc < 0) {
        std::fprintf(stderr, "docshot: no paper scanline found in the frame\n");
        return false;
    }

    const uint64_t frame_start = emu.current_frame_cycle();
    uint64_t target = frame_start
                    + static_cast<uint64_t>(raw_vc) * t.master_cycles_per_line
                    + t.master_cycles_per_line / 2;
    if (emu.clock().get() >= target)
        target += t.master_cycles_per_frame;

    emu.debug_state().run_to_cycle(target);
    for (int i = 0; i < 4 && !emu.debug_state().paused(); ++i)
        emu.run_frame();
    if (!emu.debug_state().paused()) {
        std::fprintf(stderr, "docshot: the run to raw VC %d never stopped\n", raw_vc);
        return false;
    }
    // on_pause() is what flips the four paused-only panels back on and runs
    // the follow-PC the disassembly needs. The refresh that follows is
    // DebuggerManager's, NOT DebuggerWindow's: only the manager's version
    // calls Emulator::snapshot_raster() first, and without that the Video
    // panel's whole GH #22 raster block reads a stale paused_hc/paused_vc
    // pair. In the running program the frame tick calls it every frame, so a
    // tool that refreshes any other way is not looking at what a user sees.
    mgr->on_pause();
    mgr->refresh_panels();

    const RasterState got = video_panel_raster_state(backend);
    if (!got.in_paper()) {
        std::fprintf(stderr,
            "docshot: stopped at raw hc %d vc %d, which is not paper — the video\n"
            "  views would be a picture of an unfinished frame.\n",
            got.raw_hc, got.raw_vc);
        return false;
    }
    note("docshot: stopped on the last paper line (raw hc %d vc %d)\n",
         got.raw_hc, got.raw_vc);
    return true;
}

/// GH #377: the debugger's panels are docks, not pages of tab widgets. The dock whose title is `title`.
QDockWidget* dock_by_title(QWidget* root, const char* title) {
    for (QDockWidget* d : root->findChildren<QDockWidget*>())
        if (d->windowTitle() == QString::fromLatin1(title)) return d;
    return nullptr;
}

/// Save the part of `window` that holds `docks` and the tab bar of each one's group (so a picture of a tab
/// group carries its tabs, which is how the guide's pages refer to them).
bool save_docks_crop(QWidget* window, const QList<QDockWidget*>& docks, const QString& path) {
    if (!window || docks.isEmpty() || docks.contains(nullptr)) {
        note("  FAIL %s: dock not found\n", qPrintable(QFileInfo(path).fileName()));
        ++g_failed;
        return false;
    }
    QRect rect;
    for (QDockWidget* d : docks) {
        rect |= QRect(d->mapTo(window, QPoint(0, 0)), d->size());
        if (auto* host = qobject_cast<QMainWindow*>(d->parentWidget()))
            for (QTabBar* bar : host->findChildren<QTabBar*>(QString(), Qt::FindDirectChildrenOnly))
                for (int i = 0; i < bar->count(); ++i)
                    if (bar->tabText(i) == d->windowTitle() && bar->isVisible())
                        rect |= QRect(bar->mapTo(window, QPoint(0, 0)), bar->size());
    }
    QImage shot(window->size(), QImage::Format_RGB32);
    shot.fill(Qt::white);
    window->render(&shot);
    rect &= QRect(QPoint(0, 0), window->size());
    if (rect.isEmpty()) {
        note("  FAIL %s: the docks are outside the rendered window\n", qPrintable(QFileInfo(path).fileName()));
        ++g_failed;
        return false;
    }
    const QImage out = shot.copy(rect);
    if (!out.save(path, "PNG")) {
        note("  FAIL %s: could not write the file\n", qPrintable(QFileInfo(path).fileName()));
        ++g_failed;
        return false;
    }
    note("  %-28s %4dx%-4d\n", qPrintable(QFileInfo(path).fileName()), out.width(), out.height());
    ++g_saved;
    return true;
}

/// Type `text` into a panel's address box and press Return, the way a user
/// does. Both the Memory and the Disassembly panel navigate from one, and
/// neither exposes a public "go to address" method — which is fine, because
/// driving the real widget proves the box still works rather than only that a
/// private method does.
bool type_into_address_box(QWidget* panel, const QString& text) {
    auto* box = panel ? panel->findChild<QLineEdit*>() : nullptr;
    if (!box) return false;
    box->setText(text);
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(box, &press);
    return true;
}

/// Render `window` and write the sub-rectangle occupied by `part` to `path`.
/// `part == window` writes the whole window.
///
/// The crop rectangle comes from the live layout (mapTo + size), never from a
/// hand-measured constant: a panel that moves or changes size produces a
/// correct image at the new geometry instead of a picture with somebody else's
/// pixels along its edge.
bool save_crop(QWidget* window, QWidget* part, const QString& path) {
    if (!window || !part) {
        note("  FAIL %s: widget not found\n", qPrintable(QFileInfo(path).fileName()));
        ++g_failed;
        return false;
    }
    QImage shot(window->size(), QImage::Format_RGB32);
    shot.fill(Qt::white);
    window->render(&shot);

    QRect rect(QPoint(0, 0), window->size());
    if (part != window) {
        rect = QRect(part->mapTo(window, QPoint(0, 0)), part->size());
        if (!rect.intersects(QRect(QPoint(0, 0), window->size()))) {
            note("  FAIL %s: panel is outside the rendered window (%d,%d %dx%d)\n",
                 qPrintable(QFileInfo(path).fileName()),
                 rect.x(), rect.y(), rect.width(), rect.height());
            ++g_failed;
            return false;
        }
        rect &= QRect(QPoint(0, 0), window->size());
    }

    const QImage out = shot.copy(rect);
    if (!out.save(path, "PNG")) {
        note("  FAIL %s: could not write the file\n",
             qPrintable(QFileInfo(path).fileName()));
        ++g_failed;
        return false;
    }
    note("  %-28s %4dx%-4d\n", qPrintable(QFileInfo(path).fileName()),
         out.width(), out.height());
    ++g_saved;
    return true;
}

// ── The demo fixture (sprites / Copper / AY) ──────────────────────────

/// Fill the sprite attribute table through the port-0x303B/0x57 upload path —
/// byte for byte what a program uploading sprites does.
///
/// The spread is deliberate and deterministic: the guide's Sprites page lists
/// nine columns (X, Y, pattern, palette offset, visible, mirror, rotate, X and
/// Y scale) and a table in which every one of them holds the same value shows
/// the reader nothing about any of them. Every column therefore varies down the
/// table, from a fixed integer recurrence so two runs produce the same table.
void apply_sprite_fixture(Emulator& emu) {
    SpriteEngine& spr = emu.sprites();
    uint32_t seed = 0x5EED1234u;
    auto next = [&seed]() { seed = seed * 1664525u + 1013904223u; return (seed >> 16) & 0xFFFF; };

    for (int i = 0; i < SpriteEngine::NUM_SPRITES; ++i) {
        // X is 9-bit (the MSB rides in byte 2), Y 9-bit (byte 4). Both are
        // kept inside the visible area so the table reads like a real scene.
        const int x = 32 + static_cast<int>(next() % 448);
        const int y = 16 + static_cast<int>(next() % 208);
        const uint8_t pal   = static_cast<uint8_t>(i % 16);
        const uint8_t pat   = static_cast<uint8_t>(i % 24);
        const bool xmir     = (i % 5) == 1;
        const bool ymir     = (i % 7) == 2;
        const bool rot      = (i % 11) == 3;
        const uint8_t xscale = static_cast<uint8_t>((i / 8) % 4);
        const uint8_t yscale = static_cast<uint8_t>((i / 4) % 4);

        // byte2: palette(7:4) xmirror(3) ymirror(2) rotate(1) x_msb(0)
        const uint8_t b2 = static_cast<uint8_t>((pal << 4) | (xmir ? 0x08 : 0) |
                                                (ymir ? 0x04 : 0) | (rot ? 0x02 : 0) |
                                                ((x >> 8) & 1));
        // byte3: visible(7) extended(6) pattern(5:0). Extended, so byte 4 is
        // read and the scale fields mean something.
        const uint8_t b3 = static_cast<uint8_t>(0x80 | 0x40 | (pat & 0x3F));
        // byte4: 4bit(7) N6(6) anchor-type(5) xscale(4:3) yscale(2:1) y_msb(0).
        // Bits 7:6 = 00 keeps every sprite an 8-bit ANCHOR sprite: 01 there
        // would make it relative to the previous one, which is a different
        // feature and not what this table is illustrating.
        const uint8_t b4 = static_cast<uint8_t>((xscale << 3) | (yscale << 1) |
                                                ((y >> 8) & 1));

        spr.write_slot_select(static_cast<uint8_t>(i));
        spr.write_attribute(static_cast<uint8_t>(x & 0xFF));
        spr.write_attribute(static_cast<uint8_t>(y & 0xFF));
        spr.write_attribute(b2);
        spr.write_attribute(b3);
        spr.write_attribute(b4);
    }
    // NR 0x15 bit 0 — global sprite visibility. peek(), not read(): read()
    // runs the register's read handler, and this is a read-modify-write of a
    // cached value, not an observation of the bus.
    emu.nextreg().write(0x15, static_cast<uint8_t>(emu.nextreg().peek(0x15) | 0x01));
}

/// Upload 24 simple 8-bit sprite patterns (0..23) through the port-0x303B/0x5B path, so the
/// Graphics tab's Patterns view has pictures to show. Six shapes (outline, disc, diagonal stripes,
/// checker, cross, diamond) in four colour groups, drawn from the integer geometry below; every
/// other pixel is the transparent index (NR 0x4B default 0xE3). Deterministic.
void apply_pattern_fixture(Emulator& emu) {
    SpriteEngine& spr = emu.sprites();
    for (int p = 0; p < 24; ++p) {
        spr.write_slot_select(static_cast<uint8_t>(p));
        const int shape = p % 6;
        const uint8_t colour = static_cast<uint8_t>(0x20 + (p / 6) * 0x40 + shape * 5);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                const int dx = 2 * x - 15, dy = 2 * y - 15;   // -15..15, centre between the middle pixels
                bool on = false;
                switch (shape) {
                    case 0: on = x == 0 || y == 0 || x == 15 || y == 15; break;
                    case 1: on = dx * dx + dy * dy <= 15 * 15; break;
                    case 2: on = ((x + y) / 2) % 2 == 0; break;
                    case 3: on = ((x / 4) + (y / 4)) % 2 == 0; break;
                    case 4: on = (x >= 6 && x <= 9) || (y >= 6 && y <= 9); break;
                    default: on = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy) <= 15; break;
                }
                // Vary the colour a little across the shape so the cell is not a flat fill.
                spr.write_pattern(on ? static_cast<uint8_t>(colour + ((x + y) % 4)) : 0xE3);
            }
        }
    }
}

/// Upload and start a Copper program, through NR 0x61/0x62/0x60 — the register
/// sequence a program uses.
///
/// The program is a per-band NR 0x4A (fallback colour) ramp: WAIT for a line,
/// MOVE a colour, repeat. That shape is chosen because it is what the guide's
/// Copper page describes row by row — a WAIT with a v/h position and a MOVE
/// written `NR 4A = yy` — so the picture and the prose show the same thing.
void apply_copper_fixture(Emulator& emu) {
    NextReg& nr = emu.nextreg();

    // Write address = 0, mode 00 (stopped) while the program is uploaded.
    nr.write(0x61, 0x00);
    nr.write(0x62, 0x00);

    // 32 WAIT/MOVE pairs = 64 words, which is exactly the window the Copper
    // panel shows around the PC.
    for (int band = 0; band < 32; ++band) {
        const uint8_t line   = static_cast<uint8_t>(band * 8);
        const uint8_t colour = static_cast<uint8_t>(band * 8);   // 00..F8, monotonic
        // WAIT: [15] = 1, [14:9] = hpos (6 bits, in units of 8 pixel
        // clocks), [8:0] = vpos (9 bits) — src/peripheral/copper.cpp:10-42.
        // hpos 0 means "as soon as this line starts". Written MSB first
        // through NR 0x60, the 8-bit auto-incrementing data port.
        const uint16_t wait_word = static_cast<uint16_t>(0x8000 | line);
        nr.write(0x60, static_cast<uint8_t>(wait_word >> 8));
        nr.write(0x60, static_cast<uint8_t>(wait_word & 0xFF));
        // MOVE: bit15 = 0, [14:8] = register, [7:0] = value.
        const uint16_t move_word = static_cast<uint16_t>((0x4A << 8) | colour);
        nr.write(0x60, static_cast<uint8_t>(move_word >> 8));
        nr.write(0x60, static_cast<uint8_t>(move_word & 0xFF));
    }

    // Mode 11 — start, and reset the PC at every frame.
    nr.write(0x62, 0xC0);
}

/// Load the three AY chips with a chord, through the register-select /
/// register-data pair (ports 0xFFFD / 0xBFFD).
///
/// A table of sixteen zeroes per chip is a legal AY state and a useless
/// picture: the guide names every register beside it, so every register should
/// hold something a reader can match to its name.
void apply_audio_fixture(Emulator& emu) {
    TurboSound& ts = emu.turbosound();

    struct ChipRegs { uint8_t v[16]; };
    // Three chips, three voices each, mixer letting tone through on all three
    // channels, a noise period, volumes, and an envelope so R11-R13 are not
    // blank either.
    static const ChipRegs kChips[3] = {
        {{0xFD, 0x00, 0x54, 0x01, 0xA9, 0x01, 0x0F, 0x38, 0x0D, 0x0B, 0x09, 0x00, 0x20, 0x0E, 0x00, 0x00}},
        {{0x7E, 0x00, 0xAA, 0x00, 0x54, 0x01, 0x07, 0x3C, 0x0C, 0x0A, 0x08, 0x80, 0x10, 0x08, 0x00, 0x00}},
        {{0xBF, 0x01, 0xFD, 0x00, 0x7E, 0x00, 0x1F, 0x38, 0x0A, 0x0F, 0x0B, 0x40, 0x08, 0x0A, 0x00, 0x00}},
    };

    // NR 0x08 bit 1 — TurboSound enable (src/core/emulator.cpp:5689). Without
    // it TurboSound::reg_addr ignores the chip-select bytes below, every write
    // lands on AY#0, and the second and third columns stay at their reset
    // values.
    emu.nextreg().write(0x08, static_cast<uint8_t>(emu.nextreg().peek(0x08) | 0x02));

    for (int chip = 0; chip < 3; ++chip) {
        // 0xFFFD value 0xFF..0xFD selects which of the three chips the
        // following register writes address (turbosound.vhd): 0xFF = AY#0,
        // 0xFE = AY#1, 0xFD = AY#2.
        ts.reg_addr(static_cast<uint8_t>(0xFF - chip));
        for (int r = 0; r < 16; ++r) {
            ts.reg_addr(static_cast<uint8_t>(r));
            ts.reg_write(kChips[chip].v[r]);
        }
    }
}

/// Watches, breakpoints and watchpoints — the state those two panels exist to
/// show. Both panels are pictures of a LIST, so an empty one is a picture of
/// nothing; and the Breakpoints page describes an On checkbox and a master
/// switch, so the table needs at least one row with the box cleared for the
/// difference to be visible at all (GH #225: the picture it replaced showed
/// neither control).
///
/// The breakpoints go in through the GUI's own BreakpointModel, the way the
/// panel's Add button and the disassembly gutter create them. Since GH #278
/// WP4c the Breakpoints panel and the gutter list the backend's subscriptions,
/// not the raw BreakpointSet underneath it, so entries written straight into
/// that set are drawn nowhere: the fixture did exactly that and rendered an
/// empty Breakpoints table and a gutter with no breakpoint dot. Returns false,
/// and the run fails, if the panel does not then list all four rows — an empty
/// picture of a list must not be written quietly again.
bool apply_debug_fixture(DebuggerManager* mgr, DebuggerWindow* dbg, uint16_t halt_pc) {
    BreakpointModel* bpm = &mgr->breakpoints();
    // The ROM HALT the boot sits on: the PC at capture time, not a literal (the address moves with
    // the SD card's ROM: $0C8F on the 24.11 card, $0CB5 on 26.11).
    bpm->add(BreakpointModel::Execute,   halt_pc);
    bpm->add(BreakpointModel::Execute,   0x8000);
    bpm->add(BreakpointModel::Write,     0x5C78);   // FRAMES, the 48K frame counter
    bpm->add(BreakpointModel::ReadWrite, 0x5C3B);   // FLAGS
    bpm->set_enabled(BreakpointModel::Execute, 0x8000, false);   // one row with On cleared

    if (auto* wp = dbg->watch_panel()) {
        wp->add_watch(0x5C78, "FRAMES", 1);   // word — the counter is 24-bit LE
        wp->add_watch(0x5C3B, "FLAGS",  0);   // byte
        wp->add_watch(0x4000, "SCREEN", 2);   // long
    }

    const QTableWidget* table = dbg->breakpoint_panel()
        ? dbg->breakpoint_panel()->findChild<QTableWidget*>() : nullptr;
    const int listed = table ? table->rowCount() : -1;
    if (listed != 4) {
        note("  FAIL: the Breakpoints panel lists %d row(s) after the fixture, want 4\n",
             listed);
        return false;
    }
    return true;
}

// ── main ──────────────────────────────────────────────────────────────

struct Options {
    QString out_dir = QStringLiteral("src/doc/user-guide/img");
    QString sdcard;
    QString fixtures = QStringLiteral("test/fixtures/z88dk");   // GH #426: the z88dk fixtures of Group 4
    std::vector<std::string> only;   // empty = every image
    QString remote;                  // "tcp:HOST:PORT": Group 5 (a real Next, emulated), instead of every other group
    long remote_pid = 0;             // the emulated Next's process, which Group 5 stops to show a lost link
};

bool wanted(const Options& o, const char* name) {
    if (o.only.empty()) return true;
    for (const auto& s : o.only)
        if (s == name) return true;
    return false;
}

// ── The two non-debugger Qt widgets (GH #275) ─────────────────────────

/// Capture gui-main-window.png, preferences-startup.png and preferences-user-interface.png.
///
/// CALLED BEFORE the debugger host is built, and the MainWindow is destroyed
/// again on the way out. Both halves matter.
///
///   * Before, because the main window's picture is of a machine that has just
///     finished booting, and the debugger flow deliberately moves the machine
///     on: it stops mid-line, arms breakpoints, and later uploads a sprite /
///     Copper / AY fixture. A capture taken after any of that would be a
///     picture of the NextZXOS welcome screen with somebody's demo sprites
///     composited over it.
///   * Destroyed again, because MainWindow::set_emulator() builds its OWN
///     DebuggerManager — that is where the toolbar's Debug button comes from —
///     and two managers on one Emulator is a state no product build has. The
///     manager owns nothing of the emulator and installs no timer, so the
///     teardown leaves the machine as the boot left it; the check that this is
///     true is that the twelve debugger images come out byte-identical with
///     this block present and with it removed.
///
/// DELIBERATELY NOT CALLED: MainWindow::apply_startup_config(). It is part of
/// the real startup path, but it WRITES NR 0x07 from the config — so a default
/// config would reset the booted machine's CPU speed to 3.5 MHz, and the status
/// bar in this one picture would then disagree with the machine every other
/// image here is taken from. The only thing it would otherwise set that shows
/// in the picture, the window scale, is already MainWindow's own default (1x).
void capture_gui_shots(Emulator& emu, jnext::dbg::Debugger& backend, const Options& opt) {
    const auto path = [&](const char* name) {
        return opt.out_dir + QStringLiteral("/") + QString::fromLatin1(name) +
               QStringLiteral(".png");
    };

    if (wanted(opt, "gui-main-window")) {
        MainWindow win;
        // set_emulator() is what the frontend calls, and it is what creates the
        // DebuggerManager (hence the Debug toolbar button) and syncs the
        // machine name into the status bar — over the backend QtApp hands it
        // first (set_debugger()).
        win.set_debugger(&backend);
        win.set_emulator(&emu);
        win.show();
        settle();

        // The frame, pushed the way QtApp::TickEffects::present() pushes it —
        // the emulator's own framebuffer, not a re-render.
        win.emulator_widget()->update_frame(emu.get_framebuffer(),
                                            emu.get_framebuffer_width(),
                                            emu.get_framebuffer_height());

        // EVERY TOOLBAR BUTTON DRAWS ITS ICON. The icons are the monochrome SVG
        // set (src/gui/icons/, doc/design/ICONSET-DESIGN.md), compiled into the
        // binary and rendered by jnext itself in the palette's WindowText, so
        // the capture depends on no desktop icon theme and comes out the same
        // on every host. (Before the set, the Screenshot button took its icon
        // from a desktop theme that the offscreen platform does not have, and
        // the picture showed the word "Screenshot".)

        // The status bar. Its numbers are the one fixture in this picture, and
        // they are DERIVED rather than typed: a headless capture does no
        // wall-clock pacing, so there is no measured frame rate to show, and
        // the honest stand-in for "a host keeping up perfectly" is the
        // machine's own refresh rate. Every other cell is read from the
        // machine — the CPU-speed cell from NR 0x07 exactly as QtApp reads it,
        // the tape and ESP cells by update_status() itself.
        const double period_ms = emu.frame_period_ms();
        const double fps = period_ms > 0.0 ? 1000.0 / period_ms : 50.0;
        win.update_status(fps, fps,
                          emu.nextreg().cached(0x07) & 0x03,
                          /*emu_speed=*/1.0, period_ms, /*measured_fps=*/fps);
        settle();

        save_crop(&win, &win, path("gui-main-window"));
    }

    // A Preferences page by NAME: the file name says which page it shows, so the page is asserted rather than assumed,
    // and a renamed or reordered tab set fails loudly here instead of quietly producing a picture of another tab.
    const auto capture_preferences = [&](const char* image, const char* tab) {
        // A DEFAULT-CONSTRUCTED config, not the one on disk. Two reasons: the
        // picture must be the same on every machine, and a capture must never
        // publish the paths out of a developer's own jnext.conf. (JNEXT_CONFIG_DIR
        // is redirected too, so even the dialog's own reads are isolated.)
        const AppConfigData defaults;
        PreferencesDialog dlg(defaults);
        dlg.show();
        settle();
        auto* tabs = dlg.findChild<QTabWidget*>();
        int idx = -1;
        if (tabs) {
            for (int i = 0; i < tabs->count(); ++i)
                if (tabs->tabText(i) == QString::fromLatin1(tab)) { idx = i; break; }
        }
        if (idx < 0) {
            note("  FAIL %s.png: no '%s' tab (the tab set changed)\n", image, tab);
            ++g_failed;
        } else {
            tabs->setCurrentIndex(idx);
            settle();
            save_crop(&dlg, &dlg, path(image));
        }
    };
    if (wanted(opt, "preferences-startup")) capture_preferences("preferences-startup", "Startup");
    if (wanted(opt, "preferences-user-interface")) capture_preferences("preferences-user-interface", "User Interface");
}

/// sdcard-manager.png and sdcard-manager-single.png (GH #558, GH #586; `name` is the image, `style` the layout): the SD card file manager on a FIXTURE card and a FIXTURE host folder. Neither is the
/// NextZXOS card the other images boot: that card's contents are not ours to publish, so this window gets a small FAT32
/// card made here (generic names, deterministic bytes) in a machine of its own, and a host folder with a few made-up
/// files. Both live in a temporary directory that is removed on the way out.
void capture_sdcard_manager(const Options& opt, const char* name, sdmanager::Style style) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        note("  FAIL %s.png: no scratch directory\n", name);
        ++g_failed;
        return;
    }
    const auto bytes = [](size_t n, unsigned seed) {
        std::vector<uint8_t> v(n);
        uint32_t x = seed * 2654435761u + 1u;
        for (auto& b : v) { x = x * 1103515245u + 12345u; b = static_cast<uint8_t>(x >> 16); }
        return v;
    };
    const auto file = [&](const char* name, size_t n, unsigned seed) {
        Fat32Node f;
        f.name = name;
        f.data = bytes(n, seed);
        return f;
    };
    const auto dir = [](const char* name, std::vector<Fat32Node> kids) {
        Fat32Node d;
        d.name = name;
        d.is_dir = true;
        d.children = std::move(kids);
        return d;
    };
    Fat32Tree tree;
    tree.root = {dir("GAMES", {file("platformer.nex", 12000, 1), file("puzzle.nex", 6500, 2), dir("saves", {})}),
                 dir("DEMOS", {file("plasma.nex", 3100, 3), file("scroller.nex", 4700, 4)}),
                 dir("TOOLS", {file("viewer.bin", 1800, 5)}),
                 file("readme.txt", 420, 6), file("notes.txt", 1300, 7)};
    const QString card = tmp.filePath(QStringLiteral("fixture-card.img"));
    constexpr uint32_t kLba = 2048, kSectors = 68000;   // 512-byte clusters: just over FAT32's 65525-cluster minimum
    {
        std::ofstream c(card.toStdString(), std::ios::binary | std::ios::trunc);
        std::vector<char> mbr(512, 0);
        mbr[446 + 4] = 0x0C;
        for (int i = 0; i < 4; ++i) {
            mbr[static_cast<size_t>(446 + 8 + i)] = static_cast<char>(kLba >> (8 * i));
            mbr[static_cast<size_t>(446 + 12 + i)] = static_cast<char>(kSectors >> (8 * i));
        }
        mbr[510] = static_cast<char>(0x55);
        mbr[511] = static_cast<char>(0xAA);
        c.write(mbr.data(), 512);
        c.seekp(static_cast<std::streamoff>(static_cast<uint64_t>(kLba + kSectors) * 512 - 1));
        c.put('\0');
    }
    std::string err;
    Fat32WriteOptions wo;
    wo.au_size = 512;
    if (!fat32_format_and_populate(card.toStdString(), kLba, kSectors, tree, err, wo)) {
        note("  FAIL %s.png: cannot make the fixture card: %s\n", name, err.c_str());
        ++g_failed;
        return;
    }
    // A FIXED, short host path: the picture shows it, and a random temporary name would differ in every capture.
    const QString host_root = QDir::tempPath() + QStringLiteral("/jnext-docs");
    const QString host = host_root + QStringLiteral("/my-files");
    QDir(host_root).removeRecursively();
    QDir().mkpath(host + QStringLiteral("/screenshots"));
    for (const char* n : {"my-game.nex", "notes.txt", "tape-image.tap", "level-editor.zip"}) {
        QFile f(host + QStringLiteral("/") + QString::fromLatin1(n));
        if (f.open(QIODevice::WriteOnly)) f.write(QByteArray(2000, 'x'));
    }

    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    if (!emu.init(cfg) || !emu.sd_card().mount(card.toStdString(), false)) {
        note("  FAIL %s.png: the fixture machine did not come up\n", name);
        ++g_failed;
        return;
    }
    sdmanager::Remembered rem;
    rem.card_image = card.toStdString();
    rem.card_dir = "/GAMES";   // a subfolder, so the up row shows
    rem.host_dir = host.toStdString();
    SdManagerDialog dlg(emu, rem, host, nullptr, style);
    dlg.show();
    settle(400);   // the host folder is read on a worker thread
    save_crop(&dlg, &dlg, opt.out_dir + QStringLiteral("/") + QString::fromLatin1(name) + QStringLiteral(".png"));
    dlg.close();
    QDir(host_root).removeRecursively();
}

/// tape-browser.png (GH #617): Tape > Browse Tape... on a FIXTURE tape. No third-party tape image is published: this
/// one is built here from generic made-up names (an archive title and three games of a loader, a code block each,
/// each game in a group), in a 48K machine of its own, attached in the fast mode a user starts with. The deck is
/// put at the second game's loader and that row is selected, as after choosing it.
void capture_tape_browser(const Options& opt) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        note("  FAIL tape-browser.png: no scratch directory\n");
        ++g_failed;
        return;
    }
    using Bytes = std::vector<uint8_t>;
    const auto cat = [](std::initializer_list<Bytes> parts) {
        Bytes out;
        for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
        return out;
    };
    const auto le16 = [](uint32_t v) { return Bytes{static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)}; };
    const auto pstr = [](const char* t) {
        Bytes out = {static_cast<uint8_t>(std::strlen(t))};
        out.insert(out.end(), t, t + std::strlen(t));
        return out;
    };
    // A standard block ($10): flag, payload, XOR checksum, 1 s pause.
    const auto std_block = [&](uint8_t flag, const Bytes& payload) {
        uint8_t sum = flag;
        for (uint8_t b : payload) sum ^= b;
        Bytes body = {flag};
        body.insert(body.end(), payload.begin(), payload.end());
        body.push_back(sum);
        return cat({{0x10}, le16(1000), le16(static_cast<uint32_t>(body.size())), body});
    };
    // A ROM header block: type, a 10-character name, length, two parameters.
    const auto header = [&](uint8_t type, const char* name, uint32_t length) {
        Bytes p = {type};
        Bytes n(name, name + std::strlen(name));
        n.resize(10, ' ');
        p.insert(p.end(), n.begin(), n.end());
        const Bytes l = le16(length);
        p.insert(p.end(), l.begin(), l.end());
        p.insert(p.end(), size_t(4), uint8_t(0));
        return std_block(0x00, p);
    };
    Bytes tzx = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1A, 1, 20};
    const auto add = [&](const Bytes& b) { tzx.insert(tzx.end(), b.begin(), b.end()); };
    add(cat({{0x32}, le16(14), {1}, {0x00}, pstr("Three Games")}));
    for (const char* g : {"Game 1", "Game 2", "Game 3"}) {
        add(cat({{0x21}, pstr(g)}));
        add(header(0, "LOADER", 2048));
        add(std_block(0xFF, Bytes(2048, 0)));
        add(header(3, "GAME", 24000));
        add(std_block(0xFF, Bytes(24000, 0)));
        add(Bytes{0x22});
    }
    const QString path = tmp.filePath(QStringLiteral("three-games.tzx"));
    {
        std::ofstream f(path.toStdString(), std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(tzx.data()), static_cast<std::streamsize>(tzx.size()));
    }
    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    if (!emu.init(cfg) || !emu.load_tzx(path.toStdString(), true) || !emu.tape_select_block(8)) {
        note("  FAIL tape-browser.png: the fixture machine or tape did not come up\n");
        ++g_failed;
        return;
    }
    TapeBrowserDialog dlg;
    dlg.resize(620, 480);
    dlg.set_emulator(&emu);
    dlg.show();
    settle(300);
    if (auto* table = dlg.findChild<QTableView*>(QStringLiteral("tape_browser_table"))) table->selectRow(8);
    dlg.refresh();
    settle(200);
    save_crop(&dlg, &dlg, opt.out_dir + QStringLiteral("/tape-browser.png"));
    dlg.close();
}

// ── Group 4: a z88dk program under the Source tab (GH #426) ───────────

/// Copy the files of a committed z88dk fixture (the build's outputs) and the sources it was built from into
/// `into` (prog.nex, prog.map, the listings and the named sources): the half of load_and_stop() that Group 5 shares.
bool copy_fixture(const QString& fixtures, const char* fixture, const QStringList& sources, QTemporaryDir& into) {
    const QDir fx(fixtures + QStringLiteral("/") + QString::fromLatin1(fixture));
    const QDir src(fixtures + QStringLiteral("/src"));
    if (!into.isValid() || !fx.exists("prog.nex") || !src.exists()) {
        note("  FAIL %s: fixture %s not found under %s (run from the repository root, or give --fixtures)\n",
             fixture, fixture, qPrintable(fixtures));
        return false;
    }
    for (const QString& f : fx.entryList(QDir::Files)) {
        if (f == QLatin1String("build.log")) continue;
        QFile::copy(fx.filePath(f), into.filePath(f));
    }
    for (const QString& f : sources) {
        if (!QFile::copy(src.filePath(f), into.filePath(f))) {
            note("  FAIL %s: cannot copy the source %s\n", fixture, qPrintable(f));
            return false;
        }
    }
    return true;
}

/// Copy the fixture into `into` (copy_fixture()), load the program the way a user does
/// and run it to a breakpoint on `bp` (a `file:line`).
///
/// The load is the production one: the format dispatch every frontend shares
/// (emulator_apply_load), then Debugger::load_program_sidecars(), which is what
/// attaches `prog.map`, checks its identity against the section binaries and
/// reads the listings; DebuggerManager::report_sidecars() is what QtApp calls
/// next. The breakpoint goes through BreakpointModel::add_source_line(), the
/// call the Add dialog makes for a `file:line`. The run is the F5 Continue
/// (DebuggerManager::on_run). Nothing is drawn by hand: the Source tab shows what
/// its own refresh puts there, and the label text is checked against `expect`
/// so a toolchain or UI change that moves the stop fails the run instead of
/// writing a picture of another place.
bool load_and_stop(Emulator& emu, jnext::dbg::Debugger& backend, DebuggerManager* mgr,
                   DebuggerWindow* dbg, const QString& fixtures, const char* fixture,
                   const QStringList& sources, const QString& bp, const QString& expect,
                   bool coverage, QTemporaryDir& into) {
    if (!copy_fixture(fixtures, fixture, sources, into)) return false;
    const std::string nex = into.filePath(QStringLiteral("prog.nex")).toStdString();

    mgr->breakpoints().clear_all();
    mgr->on_pause();
    if (!emulator_apply_load(emu, nex, false)) {
        note("  FAIL %s: the load of prog.nex failed\n", fixture);
        return false;
    }
    const auto sidecars = backend.load_program_sidecars(nex);
    mgr->report_sidecars(sidecars);
    if (sidecars.sources <= 0 || !sidecars.problem.empty() || sidecars.sources_pending) {
        note("  FAIL %s: the source map did not attach verified (sources %d, pending %d, problem '%s')\n",
             fixture, sidecars.sources, sidecars.sources_pending ? 1 : 0, sidecars.problem.c_str());
        return false;
    }
    note("docshot: %s: %d source lines, %d symbols\n", fixture, sidecars.sources, sidecars.symbols);
    if (coverage && backend.mem_coverage_enable(true) != jnext::dbg::Result::Ok) {
        note("  FAIL %s: memory coverage did not switch on\n", fixture);
        return false;
    }
    if (mgr->breakpoints().add_source_line(bp) == jnext::dbg::GROUP_NONE) {
        note("  FAIL %s: no breakpoint on %s\n", fixture, qPrintable(bp));
        return false;
    }
    mgr->on_run();
    for (int i = 0; i < 600 && !backend.state().paused; ++i) {
        emu.run_frame();
        backend.pump(jnext::dbg::PumpBudget{});
    }
    if (!backend.state().paused) {
        note("  FAIL %s: the program never stopped on %s\n", fixture, qPrintable(bp));
        return false;
    }
    mgr->on_pause();
    mgr->refresh_panels();
    settle();
    const QString where = dbg->source_panel() ? dbg->source_panel()->location_text() : QString();
    if (!where.startsWith(expect)) {
        note("  FAIL %s: the Source tab reads '%s', want it to start '%s'\n", fixture,
             qPrintable(where), qPrintable(expect));
        return false;
    }
    note("docshot: stopped: %s\n", qPrintable(where.left(where.indexOf(QLatin1Char('\n')))));
    return true;
}

// ── Group 5: a real Next, emulated (the user guide's "Setting up a real Next") ──

#ifndef _WIN32
/// Run the UI the way QtApp's frame tick does for a remote session (the backend pump, then
/// DebuggerManager::check_breakpoint_hit(), whose Primary arm is tick_remote_()) until `pred` holds or `ms` pass.
/// There is no emulated frame to run: the machine under test is the one on the other end of the socket.
bool pump_until(DebuggerManager* mgr, jnext::dbg::Debugger& backend, const std::function<bool()>& pred, int ms) {
    QElapsedTimer t;
    t.start();
    for (;;) {
        backend.pump(jnext::dbg::PumpBudget{});
        mgr->check_breakpoint_hit();
        QApplication::processEvents();
        if (pred()) return true;
        if (t.elapsed() >= ms) return false;
        settle(10);
    }
}

/// The DebuggerWindow sizing of main(), for a window opened later: let the opening fit end, pin the width, grow
/// until the panel area stops scrolling. False when it still scrolls.
bool fit_window(DebuggerWindow* dbg) {
    settle(1500);
    dbg->resize(kWindowW, dbg->height());
    settle();
    auto* scroll = qobject_cast<QScrollArea*>(dbg->centralWidget());
    for (int pass = 0; scroll && pass < 4; ++pass) {
        const int hx = scroll->horizontalScrollBar()->maximum();
        const int vx = scroll->verticalScrollBar()->maximum();
        if (hx == 0 && vx == 0) break;
        dbg->resize(dbg->width() + hx, dbg->height() + vx);
        settle();
    }
    return !scroll || (scroll->horizontalScrollBar()->maximum() == 0 && scroll->verticalScrollBar()->maximum() == 0);
}

QAction* action_named(QWidget* w, const char* text) {
    for (QAction* a : w->findChildren<QAction*>())
        if (QString(a->text()).remove(QLatin1Char('&')) == QString::fromLatin1(text)) return a;
    return nullptr;
}

/// real-next-remote-dialog, real-next-connected, real-next-source, real-next-link-lost: the debugger connected, through
/// Debug > Remote Target..., to a dezogif_ng WiFi stub running in an emulated Next that tools/docshot/real-next-shots.sh
/// has started (`remote` = tcp:HOST:PORT, `pid` its process). Production paths only: the dialog's own Connect button, the
/// handler behind Debug > Upload Program..., the Run action and a Step Over on a target that stops answering. Every
/// image is written only after its content check passed, so a UI or stub change that moves a thing the guide's page
/// quotes fails the run instead of writing a wrong picture.
bool capture_real_next(const Options& opt) {
    const auto fail = [](const QString& why) {
        note("  FAIL real-next: %s\n", qPrintable(why));
        ++g_failed;
        return false;
    };
    const QStringList parts = opt.remote.split(QLatin1Char(':'));
    bool port_ok = false;
    const int port = parts.size() == 3 ? parts[2].toInt(&port_ok) : 0;
    if (parts.size() != 3 || parts[0] != QLatin1String("tcp") || !port_ok || port < 1 || port > 65535 || opt.remote_pid <= 0)
        return fail(QStringLiteral("--remote wants tcp:HOST:PORT and --remote-pid PID (the emulated Next's process)"));
    const QString host_text = parts[1];
    const auto path = [&](const char* name) {
        return opt.out_dir + QStringLiteral("/") + QString::fromLatin1(name) + QStringLiteral(".png");
    };

    // The local machine is the one a user has open while connecting; it stays idle (never run, never opened).
    Emulator emu;
    EmulatorConfig cfg;
    cfg.type = MachineType::ZX48K;
    if (!emu.init(cfg)) return fail(QStringLiteral("the local machine did not come up"));
    jnext::dbg::Debugger backend(emu);
    QMainWindow host;
    auto* mgr = new DebuggerManager(&host, backend, &host);
    jnext::remote::dzrp::RemoteSettings st;
    st.spec.host = host_text.toStdString();
    st.spec.port = static_cast<std::uint16_t>(port);
    st.connect_timeout = std::chrono::milliseconds(5000);
    st.response_timeout = std::chrono::milliseconds(2000);
    mgr->set_remote_settings(st);

    // 1. Debug > Remote Target...: the dialog seeds itself from the settings (production seed_from_manager()); Connect.
    mgr->show_remote_target_dialog();
    auto* dlg = host.findChild<RemoteTargetDialog*>();
    auto* connect_btn = dlg ? dlg->findChild<QPushButton*>(QStringLiteral("remoteConnectButton")) : nullptr;
    auto* status = dlg ? dlg->findChild<QLabel*>(QStringLiteral("remoteStatusLabel")) : nullptr;
    auto* host_edit = dlg ? dlg->findChild<QLineEdit*>(QStringLiteral("remote.host")) : nullptr;
    if (!dlg || !connect_btn || !status || !host_edit) return fail(QStringLiteral("the Remote Target dialog has no Connect button, status label or host field"));
    if (host_edit->text() != host_text) return fail(QStringLiteral("the dialog's Host field reads '%1', want '%2'").arg(host_edit->text(), host_text));
    settle();
    connect_btn->click();
    if (!pump_until(mgr, backend, [&] { return mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Connected ||
                                                 mgr->remote_status().kind == DebuggerManager::RemoteStatus::Kind::Failed; }, 20000) ||
        mgr->remote_status().kind != DebuggerManager::RemoteStatus::Kind::Connected)
        return fail(QStringLiteral("no connection: the dialog reads '%1'").arg(status->text()));
    DebuggerManager* rm = mgr->remote_manager();
    DebuggerWindow* rw = rm ? rm->debugger_window_ptr() : nullptr;
    if (!rw) return fail(QStringLiteral("connected, but no remote debugger window"));
    settle();
    if (!status->text().startsWith(QLatin1String("Connected to ")) || !status->text().contains(QLatin1String("dezogif v2.2.1")) ||
        !status->text().contains(QStringLiteral("tcp:%1:%2").arg(host_text).arg(port)))
        return fail(QStringLiteral("the dialog's status reads '%1'").arg(status->text()));
    if (wanted(opt, "real-next-remote-dialog")) save_crop(dlg, dlg, path("real-next-remote-dialog"));

    // 2. The window on the Next before any upload.
    if (!fit_window(rw)) return fail(QStringLiteral("the remote window's panel area still scrolls"));
    mgr->check_breakpoint_hit();
    rm->refresh_panels();
    settle();
    auto* target = rw->findChild<QLabel*>(QStringLiteral("target_label"));
    if (!target || !target->text().startsWith(QLatin1String("Remote: dezogif v2.2.1")) ||
        !target->text().endsWith(QStringLiteral("at tcp:%1:%2").arg(host_text).arg(port)))
        return fail(QStringLiteral("the status bar's remote label reads '%1'").arg(target ? target->text() : QString()));
    QAction* run = action_named(rw, "Run / Continue");
    if (!run || run->isEnabled() || !run->toolTip().contains(QLatin1String("no program loaded: upload one")))
        return fail(QStringLiteral("Run is not greyed with 'no program loaded: upload one' (tooltip '%1')").arg(run ? run->toolTip() : QString()));
    if (wanted(opt, "real-next-connected")) save_crop(rw, rw, path("real-next-connected"));

    // 3. Upload Program... (the handler behind the menu item, without the file dialog), run to main.c:19.
    QTemporaryDir dir;
    const QStringList sources = {QStringLiteral("main.c"), QStringLiteral("util.c"), QStringLiteral("util.h"),
                                 QStringLiteral("asmfn.asm")};
    if (!copy_fixture(opt.fixtures, "v2.4/sccz80-debug", sources, dir)) { ++g_failed; return false; }
    if (!mgr->upload_remote_program(dir.filePath(QStringLiteral("prog.nex"))))
        return fail(QStringLiteral("Upload Program failed: %1").arg(rw->statusBar()->currentMessage()));
    if (!pump_until(mgr, backend, [&] { return rm->backend().state().paused; }, 60000))
        return fail(QStringLiteral("the uploaded program did not stop at its entry point"));
    if (rm->breakpoints().add_source_line(QStringLiteral("main.c:19")) == jnext::dbg::GROUP_NONE)
        return fail(QStringLiteral("no breakpoint on main.c:19 (the upload attached no source map?)"));
    rm->on_run();
    SourcePanel* sp = rw->source_panel();
    const QString want_at = QStringLiteral("main.c:19");
    if (!sp || !pump_until(mgr, backend, [&] { return rm->backend().state().paused && sp->location_text().startsWith(want_at); }, 30000))
        return fail(QStringLiteral("the Source tab reads '%1', want it to start '%2'").arg(sp ? sp->location_text() : QString(), want_at));
    if (QDockWidget* d = dock_by_title(rw, "Source")) d->raise();
    rm->refresh_panels();
    settle();
    if (!target->text().contains(QStringLiteral("tcp:%1:%2").arg(host_text).arg(port)))
        return fail(QStringLiteral("the status bar no longer names the remote: '%1'").arg(target->text()));
    note("docshot: stopped: %s\n", qPrintable(sp->location_text().left(sp->location_text().indexOf(QLatin1Char('\n')))));
    if (wanted(opt, "real-next-source")) save_crop(rw, rw, path("real-next-source"));

    // 4. The Next stops answering (SIGSTOP of the emulated one), and the next command finds it out.
    if (kill(static_cast<pid_t>(opt.remote_pid), SIGSTOP) != 0) return fail(QStringLiteral("cannot stop the emulated Next (pid %1)").arg(opt.remote_pid));
    rm->on_step_over();
    const auto lost_button = [&] { auto* b = rw->findChild<QPushButton*>(QStringLiteral("lost_reconnect")); return b && b->isVisible(); };
    const bool lost = pump_until(mgr, backend, lost_button, 15000);
    kill(static_cast<pid_t>(opt.remote_pid), SIGCONT);
    auto* lost_disconnect = rw->findChild<QPushButton*>(QStringLiteral("lost_disconnect"));
    if (!lost || !lost_disconnect || !lost_disconnect->isVisible())
        return fail(QStringLiteral("no link-lost notice with Reconnect and Disconnect (status '%1')").arg(mgr->remote_status().text));
    auto* notice = rw->findChild<QLabel*>(QStringLiteral("lost_label"));
    if (!notice || !notice->text().contains(QStringLiteral("tcp:%1:%2").arg(host_text).arg(port)) || !notice->text().contains(QLatin1String("lost")))
        return fail(QStringLiteral("the notice reads '%1'").arg(notice ? notice->text() : QString()));
    settle();
    if (wanted(opt, "real-next-link-lost")) save_crop(rw, rw, path("real-next-link-lost"));

    mgr->disconnect_remote();
    settle();
    return g_failed == 0;
}
#endif

void usage() {
    std::printf(
        "docshot — regenerate the user guide's Qt screenshots\n"
        "\n"
        "Usage: docshot [--out DIR] [--sdcard IMAGE] [--fixtures DIR] [NAME ...]\n"
        "       docshot --remote tcp:HOST:PORT --remote-pid PID [--out DIR] [--fixtures DIR] [NAME ...]\n"
        "\n"
        "  --out DIR       where to write the PNGs (default src/doc/user-guide/img)\n"
        "  --sdcard IMAGE  NextZXOS SD image to boot; defaults to $JNEXT_TEST_SD_IMAGE,\n"
        "                  then the location jnext itself falls back to\n"
        "  --fixtures DIR  the z88dk fixtures the source-debugging shots load\n"
        "                  (default test/fixtures/z88dk, relative to the working directory)\n"
        "  --remote tcp:HOST:PORT\n"
        "                  capture Group 5 only (the real-Next set-up pictures): connect the debugger to a\n"
        "                  dezogif_ng stub running in an emulated Next at that address; no SD image is\n"
        "                  needed. `make docs-screenshots-real-next` starts that Next\n"
        "  --remote-pid PID the emulated Next's process (Group 5 stops it to show a lost link; POSIX only)\n"
        "  NAME ...        capture only these images (bare names, no .png)\n"
        "\n"
        "Images: debugger-window debugger-cpu-mmu debugger-disassembly\n"
        "        debugger-video debugger-nextreg debugger-memory debugger-stack\n"
        "        debugger-watches debugger-breakpoints\n"
        "        debugger-sprites debugger-graphics debugger-copper debugger-audio debugger-script\n"
        "        gui-main-window preferences-startup preferences-user-interface\n"
        "        sdcard-manager sdcard-manager-single tape-browser\n"
        "        debugger-source debugger-source-breakpoints debugger-source-coverage\n"
        "        debugger-source-borland debugger-source-banked\n"
        "Images with --remote only: real-next-remote-dialog real-next-connected real-next-source\n"
        "        real-next-link-lost\n");
}

} // namespace

int main(int argc, char** argv)
{
    Options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h") { usage(); return 0; }
        else if (a == "--out" && i + 1 < argc)    opt.out_dir = QString::fromLocal8Bit(argv[++i]);
        else if (a == "--sdcard" && i + 1 < argc) opt.sdcard  = QString::fromLocal8Bit(argv[++i]);
        else if (a == "--fixtures" && i + 1 < argc) opt.fixtures = QString::fromLocal8Bit(argv[++i]);
#ifndef _WIN32
        else if (a == "--remote" && i + 1 < argc) opt.remote = QString::fromLocal8Bit(argv[++i]);
        else if (a == "--remote-pid" && i + 1 < argc) opt.remote_pid = std::strtol(argv[++i], nullptr, 10);
#endif
        else if (!a.empty() && a[0] == '-')       { usage(); return 2; }
        else                                      opt.only.push_back(a);
    }

    // Group 5's names belong to --remote, and --remote runs nothing else (the local shots never depend on a remote).
    {
        static const char* const kGroup5[] = {"real-next-remote-dialog", "real-next-connected", "real-next-source",
                                              "real-next-link-lost"};
        for (const std::string& n : opt.only) {
            bool g5 = false;
            for (const char* g : kGroup5) g5 = g5 || n == g;
            if (g5 != !opt.remote.isEmpty()) {
                std::fprintf(stderr, g5 ? "docshot: %s is a --remote picture: give --remote tcp:HOST:PORT --remote-pid PID\n"
                                        : "docshot: %s is not a --remote picture: --remote captures only the real-next-* images\n",
                             n.c_str());
                return 2;
            }
        }
        if (!opt.remote.isEmpty() && opt.remote_pid <= 0) {
            std::fprintf(stderr, "docshot: --remote needs --remote-pid PID\n");
            return 2;
        }
    }

    // ── SD image: resolve BEFORE JNEXT_CONFIG_DIR is redirected below, since
    // the default location is derived from that very variable.
    QString sd = opt.sdcard;
    if (sd.isEmpty() && opt.remote.isEmpty()) {
        if (const char* env = std::getenv("JNEXT_TEST_SD_IMAGE"))
            sd = QString::fromLocal8Bit(env);
    }
    if (sd.isEmpty() && opt.remote.isEmpty())
        sd = QString::fromStdString(sdcard::default_sdcard_image_path());
    if (opt.remote.isEmpty() && !QFileInfo::exists(sd)) {
        std::fprintf(stderr,
            "docshot: no NextZXOS SD image at %s\n"
            "  The debugger screenshots are pictures of a booted machine; there is no\n"
            "  useful picture of one with no ROMs. Provision the default image with\n"
            "    ./build/jnext --headless --sdcard-download-confirm\n"
            "  or point --sdcard / $JNEXT_TEST_SD_IMAGE at an existing one.\n",
            qPrintable(sd));
        return 1;
    }

    // ── A screen with room, so the debugger window opens at the size asked
    // for rather than clamped to an 800x800 default offscreen screen.
    QTemporaryDir scratch;
    if (!scratch.isValid()) {
        std::fprintf(stderr, "docshot: could not create a temporary directory\n");
        return 1;
    }
    const QString qpa_config = scratch.path() + QStringLiteral("/offscreen-screen.json");
    {
        QFile f(qpa_config);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            std::fprintf(stderr, "docshot: could not write the QPA screen config\n");
            return 1;
        }
        f.write("{\n"
                "  \"screens\": [\n"
                "    { \"name\": \"docshot\", \"x\": 0, \"y\": 0,\n"
                "      \"width\": 3000, \"height\": 2200,\n"
                "      \"logicalDpi\": 96, \"logicalBaseDpi\": 96, \"dpr\": 1 }\n"
                "  ]\n"
                "}\n");
    }
    qputenv("QT_QPA_PLATFORM",
            QStringLiteral("offscreen:configfile=%1").arg(qpa_config).toUtf8());
    // Isolate the debugger's own config: a saved window geometry from the
    // developer's last real session would otherwise decide the size of every
    // image, and this run would overwrite it in passing.
    qputenv("JNEXT_CONFIG_DIR", scratch.path().toUtf8());

    QApplication app(argc, argv);
    // Pin the widget style. Without this the images carry whichever desktop
    // theme the machine that ran the target happens to use, which is the one
    // way two correct runs can still disagree byte for byte.
    if (QStyle* fusion = QStyleFactory::create(QStringLiteral("Fusion")))
        QApplication::setStyle(fusion);
    // GH #363 — JNEXT_COLOR_SCHEME=dark previews every image in the dark
    // scheme (the committed images are the light one: leave it unset). Only
    // the explicit override: the desktop's own preference must not leak in.
    if (color_scheme::from_override(std::getenv("JNEXT_COLOR_SCHEME")))
        DesktopColorScheme::install();

    QDir().mkpath(opt.out_dir);

#ifndef _WIN32
    if (!opt.remote.isEmpty()) {
        note("capturing (a real Next, emulated, at %s):\n", qPrintable(opt.remote));
        const bool ok = capture_real_next(opt);
        note("\n%d image%s written to %s", g_saved, g_saved == 1 ? "" : "s", qPrintable(opt.out_dir));
        if (g_failed || !ok) note(", FAILED");
        note("\n");
        return (g_failed || !ok || (opt.only.empty() ? g_saved != 4 : g_saved != static_cast<int>(opt.only.size()))) ? 1 : 0;
    }
#else
    if (!opt.remote.isEmpty()) return 2;
#endif

    // ── Boot ──────────────────────────────────────────────────────────
    note("docshot: booting NextZXOS (%d frames) from %s\n", kBootFrames, qPrintable(sd));
    Emulator emu;
    EmulatorConfig cfg;
    cfg.type                 = MachineType::ZXN_ISSUE2;
    cfg.sd_card_image        = sd.toStdString();
    cfg.rewind_buffer_frames = kRewindFrames;
    cfg.rtc_fixed            = parse_rtc_datetime(kRtc, cfg.rtc_fixed_tm);
    if (!emu.init(cfg)) {
        std::fprintf(stderr, "docshot: emulator init failed (bad SD image?)\n");
        return 1;
    }
    // GH #278 WP2 — the backend QtApp hosts right after init() (QtApp::debugger()),
    // which both the main window's and the debugger host's DebuggerManager adapt.
    jnext::dbg::Debugger backend(emu);
    for (int i = 0; i < kBootFrames; ++i) emu.run_frame();

    // ── The two non-debugger Qt widgets (GH #275) ─────────────────────
    //
    // Strictly here: after the boot, before anything below touches the
    // machine. See capture_gui_shots() for why both halves of that matter.
    if (wanted(opt, "gui-main-window") || wanted(opt, "preferences-startup") || wanted(opt, "preferences-user-interface")) {
        note("capturing (main window / Preferences):\n");
        capture_gui_shots(emu, backend, opt);
    }

    if (wanted(opt, "sdcard-manager")) {
        note("capturing (SD card file manager):\n");
        capture_sdcard_manager(opt, "sdcard-manager", sdmanager::Style::Dual);
    }
    if (wanted(opt, "sdcard-manager-single")) {
        note("capturing (SD card file manager, single pane):\n");
        capture_sdcard_manager(opt, "sdcard-manager-single", sdmanager::Style::Single);
    }

    if (wanted(opt, "tape-browser")) {
        note("capturing (Tape Browser):\n");
        capture_tape_browser(opt);
    }

    // ── Debugger, through the production path ─────────────────────────
    QMainWindow host;
    auto* mgr = new DebuggerManager(&host, backend, &host);
    mgr->set_enabled(true);                 // == Alt+D
    DebuggerWindow* dbg = mgr->debugger_window_ptr();
    if (!dbg) {
        std::fprintf(stderr, "docshot: the debugger window did not come up\n");
        return 1;
    }
    // Size the window. The WIDTH is pinned (it is what fixes the proportions
    // between the three top-area columns, and so the width of every panel
    // crop). The HEIGHT is not: DebuggerWindow::grow_default_size_to_natural()
    // measures how much panel area the scroll area is hiding and grows into
    // it, and the answer depends on the font metrics of the machine doing the
    // capture. Forcing a height would either fight that measurement or leave
    // the panel area SCROLLED — and a scrolled panel area silently invalidates
    // every crop below, because mapTo() reports a position the render does not
    // show. So: pin the width, let the window find its own height, then grow
    // it until nothing scrolls, and refuse to capture if anything still does.
    // Let the opening fit run to its END (its grace window is 1 s): a resize while it still runs ends it at
    // whatever pass it has reached, and the widths of the left and right columns then depend on the host's load.
    settle(1500);
    dbg->resize(kWindowW, dbg->height());
    settle();

    auto* scroll = qobject_cast<QScrollArea*>(dbg->centralWidget());
    for (int pass = 0; scroll && pass < 4; ++pass) {
        const int hx = scroll->horizontalScrollBar()->maximum();
        const int vx = scroll->verticalScrollBar()->maximum();
        if (hx == 0 && vx == 0) break;
        dbg->resize(dbg->width() + hx, dbg->height() + vx);
        settle();
    }
    if (scroll && (scroll->horizontalScrollBar()->maximum() != 0 ||
                   scroll->verticalScrollBar()->maximum() != 0)) {
        std::fprintf(stderr,
            "docshot: the panel area still scrolls at %dx%d (h max %d, v max %d);\n"
            "  panel crops would be taken at the wrong offsets.\n",
            dbg->width(), dbg->height(),
            scroll->horizontalScrollBar()->maximum(),
            scroll->verticalScrollBar()->maximum());
        return 1;
    }
    if (dbg->width() != kWindowW)
        note("docshot: window widened to %d so the panel area stops scrolling\n",
             dbg->width());
    note("docshot: debugger window %dx%d\n", dbg->width(), dbg->height());

    mgr->on_pause();                        // == F9
    if (!run_to_last_paper_line(emu, backend, mgr)) return 1;
    settle();

    // Breakpoints and watches go in AFTER the positioning above, not before:
    // one of them sits on the ROM loop the boot is in, so an armed set would
    // stop the run above on its first instruction and the frame would never
    // be drawn.
    if (!emu.cpu().is_halted()) {
        std::fprintf(stderr,
            "docshot: the CPU is not on a HALT at capture time (PC %04X); the fixture's execute\n"
            "  breakpoint is meant for the ROM HALT the boot sits on, refusing to capture.\n",
            emu.cpu().get_registers().PC);
        return 1;
    }
    if (!apply_debug_fixture(mgr, dbg, emu.cpu().get_registers().PC)) return 1;
    mgr->refresh_panels();   // the MANAGER's — see run_to_last_paper_line()
    settle();

    const auto path = [&](const char* name) {
        return opt.out_dir + QStringLiteral("/") + QString::fromLatin1(name) + QStringLiteral(".png");
    };

    // ── Group 1: the booted machine ───────────────────────────────────
    note("capturing (booted machine):\n");

    if (wanted(opt, "debugger-window"))
        save_crop(dbg, dbg, path("debugger-window"));

    // CPU Registers + MMU: the two docks of the right column (GH #377).
    if (wanted(opt, "debugger-cpu-mmu"))
        save_docks_crop(dbg, {dock_by_title(dbg, "CPU Registers"), dock_by_title(dbg, "MMU")},
                        path("debugger-cpu-mmu"));

    // Disassembly: the panel's own QGroupBox, so the crop carries its title.
    QWidget* disasm_box = dbg->disasm_panel() ? dbg->disasm_panel()->parentWidget() : nullptr;
    if (wanted(opt, "debugger-disassembly"))
        save_crop(dbg, disasm_box, path("debugger-disassembly"));

    // The left group of tabbed docks (Video / Sprites / Copper / NextREG / Audio ...) and the two bottom
    // ones. Each image is that whole group with a different tab shown, so the tab bar is part of the
    // picture, which is how the guide's pages refer to them (GH #377: the groups are tabbed docks).
    // The Video dock is found by title, so the Video panel's OWN sub-tabs (All layers / ULA / Layer2 / ...)
    // never come into it.
    auto shoot_tab = [&](const char* label, const char* name) {
        if (!wanted(opt, name)) return;
        QDockWidget* d = dock_by_title(dbg, label);
        if (!d) { note("  FAIL %s: no '%s' dock (the panel set changed)\n", name, label); ++g_failed; return; }
        d->raise();
        mgr->refresh_panels();       // only the visible tab renders itself
        settle(40);
        save_docks_crop(dbg, {d}, path(name));
    };

    // Point the Memory panel at $5800 — the boundary between pixel VRAM and
    // the attribute block, and the address its own guide page uses as the
    // example. In CPU View the panel colour-codes VRAM cyan and attributes
    // yellow, so this is the one address at which the picture shows the
    // colour coding the page describes. Where it opens ($0000, the ROM) shows
    // none of it.
    if (QDockWidget* mem_dock = dock_by_title(dbg, "Memory")) {
        // Make the tab shown and let the layout settle FIRST. The panel
        // centres the address over visible_rows(), which it measures from
        // its own height — navigate while the page is still unlaid and the
        // address lands at the bottom edge instead of the middle.
        mem_dock->raise();
        settle(40);
        if (!type_into_address_box(mem_dock->widget(), QStringLiteral("5800")))
            note("  WARNING: the Memory panel has no address box any more;\n"
                 "           its image will show wherever the panel opened.\n");
        settle(20);
    }

    shoot_tab("Video",       "debugger-video");
    shoot_tab("NextREG",     "debugger-nextreg");
    shoot_tab("Memory",      "debugger-memory");
    shoot_tab("Stack",       "debugger-stack");
    shoot_tab("Watches",     "debugger-watches");
    shoot_tab("Breakpoints", "debugger-breakpoints");

    // ── Group 2: with the sprite / Copper / AY fixture applied ────────
    //
    // Strictly after every shot above: this changes what the machine is doing.
    if (wanted(opt, "debugger-sprites") || wanted(opt, "debugger-copper") ||
        wanted(opt, "debugger-audio") || wanted(opt, "debugger-graphics")) {
        note("capturing (with the sprite / Copper / AY fixture):\n");
        apply_sprite_fixture(emu);
        apply_pattern_fixture(emu);
        apply_copper_fixture(emu);
        apply_audio_fixture(emu);
        // One more full frame, so the Copper is genuinely EXECUTING — its PC
        // has advanced into the program and the panel's "Copper Running" state
        // is the machine's, not a claim — and the sprites have been composited
        // at least once.
        //
        // The master switch goes off across that frame and straight back on:
        // the breakpoints installed above sit in the ROM loop the machine is
        // in, so an armed set would stop this frame on its first instruction.
        // Turning them off wholesale (rather than deleting and re-adding them)
        // is exactly what the Breakpoints panel's own master switch is for,
        // and it leaves each row's individual On state untouched — which is
        // what the picture captured above has to keep showing.
        // Through the GUI's model, i.e. the backend's switch: it suspends the
        // backend subscriptions the fixture created as well as the legacy set.
        BreakpointModel* bpm = &mgr->breakpoints();
        const bool master_was = bpm->master_enabled();
        bpm->set_master_enabled(false);
        const bool ok = run_to_last_paper_line(emu, backend, mgr);
        bpm->set_master_enabled(master_was);
        if (!ok) return 1;
        settle();

        shoot_tab("Sprites", "debugger-sprites");
        shoot_tab("Graphics", "debugger-graphics");
        shoot_tab("Copper",  "debugger-copper");
        shoot_tab("Audio",   "debugger-audio");
    }

    // ── Group 3: the Script tab, with a script loaded (GH #26 WP9) ────
    //
    // Last, because it adds a backend client and runs frames. The host is
    // started as QtApp starts it (exits off: a GUI never exits from a script)
    // and handed to the manager the way QtApp hands it over; the script is
    // loaded through the panel's own Load path, and runs for three frames of
    // the booted machine, with host key 2 pressed in between — so the table,
    // the verdict line and the log all show real rule states and real output.
    if (wanted(opt, "debugger-script")) {
        note("capturing (with a script loaded):\n");
        jnext::script::ScriptHost scripts;
        jnext::script::ScriptHostOptions so;
        so.exits = false;
        QTemporaryDir sdir;
        const QString jds = sdir.path() + QStringLiteral("/guards.jds");
        {
            QFile f(jds);
            if (!sdir.isValid() || !f.open(QIODevice::WriteOnly)) {
                note("  FAIL debugger-script: cannot write the script\n");
                return 1;
            }
            f.write("# guards.jds - a code guard Alt+1 arms; Alt+2 marks the log\n"
                    "disabled code_guard: on write 0x8000..0xBFFF do\n"
                    "    stop \"write into code at ${ADDR:x4} from ${PC:x4}\"\n"
                    "end\n"
                    "on hostkey 1 do enable code_guard log \"code guard armed\" end\n"
                    "on hostkey 2 do log \"mark at FRAME ${FRAME}\" end\n"
                    "on interrupt do\n"
                    "    log indent 2 \"interrupt at ${PC:x4}, SP=${SP:x4}\"\n"
                    "end\n"
                    "on nextreg 0x50..0x57 do\n"
                    "    log \"MMU NR ${REG:x2} = ${VALUE:x2}\"\n"
                    "end\n"
                    "on frame once do log \"first frame seen: FRAME ${FRAME}\" end\n"
                    "on frame 100000 do exit 0 end\n");
        }
        if (!scripts.start(backend, so)) {
            note("  FAIL debugger-script: the script host did not start\n");
            return 1;
        }
        mgr->set_script_host(&scripts);
        QString why;
        ScriptPanel* sp = dbg->script_panel();
        // Loaded by a RELATIVE name from inside the scratch directory, so the
        // log line in the picture does not carry a random temporary path.
        const QString cwd = QDir::currentPath();
        QDir::setCurrent(sdir.path());
        const bool loaded = sp && sp->load_path(QStringLiteral("guards.jds"), &why);
        QDir::setCurrent(cwd);
        if (!loaded) {
            note("  FAIL debugger-script: %s\n", qPrintable(why));
            return 1;
        }
        // NOT the master switch here: it suspends every client's
        // subscriptions, the script's rules included, and the picture would
        // show a script that never fired. Only the GUI's own breakpoints (its
        // observer client) sit in the way, so only they are switched off.
        const jnext::dbg::ClientId gui_bp = mgr->breakpoints().client();
        const bool gui_bp_was = backend.client_enabled(gui_bp);
        (void)backend.set_client_enabled(gui_bp, false);
        bool ok = run_to_last_paper_line(emu, backend, mgr);
        backend.pump(jnext::dbg::PumpBudget{});
        (void)backend.raise_host_event(jnext::dbg::CLIENT_NONE, "script2");
        for (int k = 0; ok && k < 2; ++k) {
            ok = run_to_last_paper_line(emu, backend, mgr);
            backend.pump(jnext::dbg::PumpBudget{});
        }
        (void)backend.set_client_enabled(gui_bp, gui_bp_was);
        if (!ok) return 1;
        settle();
        shoot_tab("Script", "debugger-script");
        mgr->set_script_host(nullptr);
    }

    // ── Group 4: a z88dk program under the Source tab (GH #426) ───────
    //
    // Last of all, and for the reason Group 3 is: it replaces the machine's
    // program, so every earlier shot has to be taken first (the header's
    // byte-identity check: the twelve other debugger images come out the same
    // with this block present and removed). The program is the committed z88dk
    // fixture the guide's walkthrough is written on (test/fixtures/z88dk), so
    // the picture, the text and the tests are one program. The GUI's own
    // breakpoints and watches are cleared first: they belong to the NextZXOS
    // shots above and one of them sits at $8000.
    if (wanted(opt, "debugger-source") || wanted(opt, "debugger-source-breakpoints") ||
        wanted(opt, "debugger-source-coverage") || wanted(opt, "debugger-source-borland") ||
        wanted(opt, "debugger-source-banked")) {
        note("capturing (a z88dk program under the Source tab):\n");
        const QStringList main_sources = {QStringLiteral("main.c"), QStringLiteral("util.c"),
                                          QStringLiteral("util.h"), QStringLiteral("asmfn.asm")};
        BreakpointModel* bpm = &mgr->breakpoints();

        if (wanted(opt, "debugger-source") || wanted(opt, "debugger-source-breakpoints")) {
            QTemporaryDir dir;
            if (!load_and_stop(emu, backend, mgr, dbg, opt.fixtures, "v2.4/sccz80-debug",
                               main_sources, QStringLiteral("main.c:19"),
                               QStringLiteral("main.c:19  $8CB5  P04"), false, dir))
                return 1;
            shoot_tab("Source", "debugger-source");
            if (wanted(opt, "debugger-source-breakpoints")) {
                // A Write watchpoint on `counter`, by its C name: the symbol is
                // resolved the way the Add dialog resolves the text.
                const auto key = backend.symbols().resolve_key("counter");
                if (!key) {
                    note("  FAIL debugger-source-breakpoints: the map has no 'counter'\n");
                    return 1;
                }
                bpm->add(BreakpointModel::Write, key->addr);
                mgr->refresh_panels();
                settle();
                shoot_tab("Breakpoints", "debugger-source-breakpoints");
            }
        }

        if (wanted(opt, "debugger-source-coverage") || wanted(opt, "debugger-source-borland")) {
            QTemporaryDir dir;
            if (!load_and_stop(emu, backend, mgr, dbg, opt.fixtures, "v2.4/sccz80-debug",
                               main_sources, QStringLiteral("main.c:26"),
                               QStringLiteral("main.c:26"), true, dir))
                return 1;
            shoot_tab("Source", "debugger-source-coverage");
            if (wanted(opt, "debugger-source-borland")) {
                mgr->set_source_scheme(SourceScheme::Borland);
                mgr->refresh_panels();
                settle();
                shoot_tab("Source", "debugger-source-borland");
                mgr->set_source_scheme(SourceScheme::Auto);
            }
            (void)backend.mem_coverage_enable(false);
        }

        if (wanted(opt, "debugger-source-banked")) {
            QTemporaryDir dir;
            if (!load_and_stop(emu, backend, mgr, dbg, opt.fixtures, "v2.4/sccz80-banked-run",
                               {QStringLiteral("bmain.c"), QStringLiteral("banked.c"),
                                QStringLiteral("banked.h"), QStringLiteral("bankin.asm")},
                               QStringLiteral("banked.c:9"),
                               QStringLiteral("banked.c:9  $C"), false, dir))
                return 1;
            shoot_tab("Source", "debugger-source-banked");
        }
        bpm->clear_all();
    }

    // Leave the machine running, the way closing the debugger does, so nothing
    // downstream inherits a paused emulator.
    mgr->set_enabled(false, /*prompt_on_corrupt=*/false);

    note("\n%d image%s written to %s", g_saved, g_saved == 1 ? "" : "s",
         qPrintable(opt.out_dir));
    if (g_failed) note(", %d FAILED", g_failed);
    note("\n");
    return g_failed ? 1 : 0;
}
