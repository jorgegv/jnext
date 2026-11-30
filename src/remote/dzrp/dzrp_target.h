#pragma once

// ---------------------------------------------------------------------------
// DzrpTarget: a `jnext::dbg::Target` for a REMOTE JNEXT or a dezogif_ng STUB reached over DZRP (GH #515
// and #522, epic #486; R2.1, R2.2, R2.3, R2.7, R4.1 and R4.2 of doc/design/DEBUGGER-REMOTE-REAL-NEXT-PLAN.md).
//
// The dezogif_ng profile (everything marked `dz` below) is the same class over a very different peer: a
// stub on a real Next that answers nothing but CMD_PAUSE while the program runs, has no watchpoints and
// no 40/41 breakpoints, and whose "breakpoints" are RST 0 bytes the CLIENT patches in around every run
// (CMD 13 / 14). This class owns that patch list (`patches_`): it puts the bytes in before CMD_CONTINUE
// and takes every one out again at every stop, so memory read at a stop never shows a breakpoint.
//
// A `Debugger` built over one of these (`Debugger(Target&)`) is the same facade the
// local debugger is, over a machine in another process: registers, memory, the slots,
// NextREGs, ports, sprites, run and pause, execute breakpoints and watchpoints. The
// facade owns the semantics (conditions, handlers, `once`, the subscription table);
// this class owns the wire.
//
// ── WHAT THE OWNER DOES ─────────────────────────────────────────────────────
//   * builds a `DzrpClient` (the asynchronous connect is GH #517's), waits for `Ready`,
//     and hands it over: this class never connects;
//   * installs the client's wait hook (the LOCAL facade's `pump()`, so that this
//     process's own servers keep being served while a request waits, D17);
//   * registers the target as a service of the remote facade (`remote.add_service()`),
//     which makes `pump()` call `service_once()`;
//   * destroys the remote `Debugger` (and so removes the service) BEFORE the target.
//     Destroying the target ends the session: the client writes CMD_CLOSE.
//
// ── CHEAP READS ─────────────────────────────────────────────────────────────
// `info()`, `capabilities()`, `why_unavailable()`, `register_validity()`, `run_state()`
// and `take_stop()` answer from members: NO I/O, whatever the link is doing.
//
// ── THE CACHE (D3) ──────────────────────────────────────────────────────────
// A request is a round trip, so reads are served from a cache that is dropped when the
// answer can have changed: at every resume, at every `service_once()` while the target
// runs (so a read while running is fetched at most once per remote pump), and after any
// write that can move memory (a NextREG or port access). The first machine read after a
// stop sends, pipelined in one round trip, the registers and the memory around the stop
// (the PC, the SP): conditions read those. A miss fetches every missing line of the
// request in one burst. A memory WRITE is pipelined with the re-read of the lines it touched, so the next read shows what the remote holds (ROM-dropped
// bytes) rather than what was sent, and it drops the cached lines of every other view that could alias them.
//
// ── FAILURE ─────────────────────────────────────────────────────────────────
// A timeout, a lost link or a protocol error (a reply of the wrong length, a duplicate
// breakpoint id) ends the session: the target is LOST. Capabilities empty with the reason,
// every verb `Unsupported` (never `RefusedUnavailable`: the capability is gone, and the
// facade logs a MUTATE for a short `poke(Page)` under that status), a direct-value query
// its zero value. `connected()` and `lost_reason()` are for GH #517's lost-link banner.
// ---------------------------------------------------------------------------

#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "debug/debugger.h"
#include "debug/target.h"
#include "remote/dzrp/dzrp_client.h"

namespace jnext {
namespace remote {
namespace dzrp {

/// 8K pages dezogif_ng owns (D9 of the remote-target plan): 91 (CMD_LOOPBACK's scratch), 92 and 93
/// (its TMP pair, wiped at every stub entry), 94 (the stub itself; a write to it resets the session).
/// One source for every consumer that decides what may be written to such a remote.
constexpr bool dezogif_reserved_page(std::uint8_t page) { return page >= 91 && page <= 94; }

class DzrpTarget final : public jnext::dbg::Target, public jnext::dbg::Service {
public:
    /// `client` must be `Ready`; anything else makes the target lost at once.
    explicit DzrpTarget(std::unique_ptr<DzrpClient> client);
    ~DzrpTarget() override;
    DzrpTarget(const DzrpTarget&)            = delete;
    DzrpTarget& operator=(const DzrpTarget&) = delete;

    /// A breakpoint patch a lost session may have left in a dezogif_ng stub's memory (kept only while jnext runs,
    /// per endpoint). `known` false: the CMD 13 that made it never answered, so its original byte was not read.
    struct LeftPatch { std::uint16_t addr; std::uint8_t bank; std::uint8_t orig; bool known; };
    /// How many patches an earlier session of this endpoint left. The owner of the UI asks the user, then calls
    /// exactly one of the two below: this class never writes to the stub unasked.
    /// True for a dezogif_ng stub: the only peer whose memory a lost session can leave patches in.
    bool is_stub() const { return dz(); }
    std::size_t leftover_count() const;
    /// "0x8003 (page 4), ..." for a question or a log line.
    std::string leftover_text() const;
    /// Put each original back where the byte still reads 0xC7 (a changed one, an unknown original and a bank no slot
    /// maps are skipped and logged), then forget the list. Returns the bytes restored.
    int  restore_leftover();
    /// Forget the list, writing nothing.
    void discard_leftover();
    static void        seed_leftover_for_test(const std::string& endpoint, const std::vector<LeftPatch>& list);
    static std::size_t leftover_for_test(const std::string& endpoint);

    bool               connected() const;
    const std::string& lost_reason() const { return lost_reason_; }
    DzrpClient&        client() { return *cl_; }

    // ---- jnext::dbg::Target ------------------------------------------------
    jnext::dbg::TargetInfo       info() const override { return info_; }
    jnext::dbg::CapabilitySet    capabilities() const override { return caps_; }
    std::string                  why_unavailable(jnext::dbg::Capability c) const override;
    jnext::dbg::RegisterValidity register_validity() const override { return validity_; }

    jnext::dbg::RunState run_state() const override;
    jnext::dbg::Result   step_instruction() override { return jnext::dbg::Result::Unsupported; }

    Z80Registers registers() const override;
    jnext::dbg::Result       set_register(jnext::dbg::RegId reg, uint16_t value) override;

    jnext::dbg::Expected<size_t> read(jnext::dbg::MemSpace space, uint32_t addr, size_t n,
                                      uint8_t* buf) const override;
    jnext::dbg::Expected<size_t> write(jnext::dbg::MemSpace space, uint32_t addr, size_t n,
                                       const uint8_t* buf) override;

    std::array<jnext::dbg::SlotInfo, 8> mmu_slots() const override;
    jnext::dbg::Result                  set_mmu_slot(int slot, uint8_t page) override;
    jnext::dbg::MemSpace                rom_select() const override { return jnext::dbg::MemSpace::cpu(); }

    uint8_t                         nextreg_read(uint8_t reg) const override;
    jnext::dbg::Result              nextreg_write(uint8_t reg, uint8_t value) override;
    jnext::dbg::Expected<uint8_t>   port_in(uint16_t port) override;
    jnext::dbg::Result              port_out(uint16_t port, uint8_t value) override;

    std::vector<jnext::dbg::SpriteInfo> sprites() const override;
    jnext::dbg::Expected<std::array<uint8_t, jnext::dbg::SPRITE_ATTR_BYTES>>
                                  sprite_attr_raw(uint8_t idx) const override;
    jnext::dbg::Result            set_sprite_attr_raw(uint8_t, const uint8_t*, size_t) override {
        return jnext::dbg::Result::Unsupported;
    }
    jnext::dbg::ConstBytes        pattern_ram() const override;
    jnext::dbg::Result            write_pattern_ram(uint16_t, const uint8_t*, size_t) override {
        return jnext::dbg::Result::Unsupported;
    }
    jnext::dbg::Expected<uint16_t> sprite_palette_rgb333(int bank, uint8_t index) const override;
    jnext::dbg::ClipWindow         sprite_clip() const override;

    jnext::dbg::Result resume(const jnext::dbg::Temporaries& t) override;
    jnext::dbg::Result pause() override;
    bool               take_stop(jnext::dbg::TargetStop& out) override;
    bool               wait_stop() override;
    jnext::dbg::Expected<uint32_t> add_breakpoint(uint16_t addr, uint16_t page) override;
    jnext::dbg::Result             remove_breakpoint(uint32_t handle) override;
    jnext::dbg::Expected<uint32_t> add_watchpoint(uint16_t lo, uint16_t hi, uint16_t page,
                                                  jnext::dbg::Access access) override;
    jnext::dbg::Result             remove_watchpoint(uint32_t handle) override;
    void prefetch_cpu(const std::vector<std::pair<uint16_t, uint16_t>>& ranges) const override;
    bool resumes_on_detach() const override { return !dz(); }
    /// An uploader's run of register and slot writes on dezogif_ng: each is one command and the registers are read once afterwards
    /// (the next read), instead of after every write. Everything else behaves as before.
    void begin_register_batch();
    void end_register_batch() { batch_ = false; }
    bool can_break_at(uint16_t addr) const override;

    // ---- program upload (GH #523; the sequence is nex_upload.h's) ------------------------
    /// Why an upload cannot start now, "" when it can. NO I/O.
    std::string upload_unavailable() const;
    /// Write the 8 KB `data8k` to 8K page `page` (CMD_WRITE_BANK_MEM, jnext profile). `why` is set on a
    /// refusal. Drops the cached lines of that page and of the CPU view.
    jnext::dbg::Result write_bank(std::uint8_t page, const std::uint8_t* data8k, std::string& why);
    /// CMD_INTERRUPT_ON_OFF: IFF1 = IFF2 = `on`.
    jnext::dbg::Result set_interrupts(bool on);

    // ---- jnext::dbg::Service -----------------------------------------------
    jnext::dbg::ServiceStep service_once(int wait_ms) override;
    void                    flush_notifications() override {}
    bool                    peer_connected() const override { return connected(); }

private:
    using Bytes = std::vector<std::uint8_t>;
    using Line  = std::array<std::uint8_t, 256>;

    bool usable() const;
    // ---- dezogif_ng (dz) ----
    /// One byte of the program the client holds an RST 0 in. `kind`: why it is there (a user breakpoint, a
    /// temporary of the step or run to cursor, or the one-shot that steps off a breakpoint).
    static constexpr std::uint8_t kUser = 1, kTemp = 2, kStepOff = 4;
    struct Patch { std::uint8_t bank; std::uint16_t off; std::uint16_t addr; std::uint8_t orig; std::uint8_t kind; };
    enum class Phase : std::uint8_t { None, StepOff, Final };
    struct Ubp   { std::uint16_t addr; std::uint16_t page; };
    bool dz() const { return cl_->profile() == Profile::DezogifNg; }
public:
    /// dezogif_ng: fetch a cache line as CMD_READ_MEM pieces of at most 240 bytes, never a second reply chunk.
    void set_split_reads(bool on) { split_reads_ = on; }
    /// dezogif_ng: while a source step runs its legs a stop primes the registers and the code under the PC only (not the stack window).
    void set_lean_stops(bool on) override { lean_stops_ = on; }
private:
    /// The program runs, or has just stopped and its NTF_PAUSE is read but not serviced: patches are still in it.
    bool dz_running() const { return dz() && (cl_->running() || (!servicing_ && cl_->pause_pending())); }
    /// Every patch a run with these temporaries wants: the user breakpoints on RAM pages, then the temporaries.
    std::vector<Patch> dz_collect(const jnext::dbg::Temporaries& t, bool warn);
    /// Where the instruction at the PC can go, never the PC itself: the step-off's one-shot addresses.
    bool dz_step_off(std::vector<std::uint16_t>& out);
    bool dz_send_patches(std::vector<Patch> list);
    /// Take the given patches out of the program (verify, then CMD 14, newest first). False = lost.
    bool dz_restore(const std::vector<Patch>& which, int hit_bank = -1, int hit_off = -1);
    jnext::dbg::Result dz_continue();
    jnext::dbg::Result dz_resume(const jnext::dbg::Temporaries& t);
    jnext::dbg::Result dz_pause();
    void dz_on_pause(const PauseNotification& n);
    void dz_edit_running(bool add, const Ubp& b);
    void dz_stop_for_cleanup();
    void dz_check_debuggee();
    /// A reply that is not `Ok` ends the session when the client says so; `Reentrant` and
    /// the gate's refusals leave it standing. Returns true for `Ok`.
    bool good(const Reply& r) const;
    void lose(const std::string& why) const;
    /// Every patch that may be in the program now (recorded ones, and a CMD 13 in flight), kept for the next connect.
    std::vector<LeftPatch> leftover_now() const;
    void remember_leftover() const;
    /// A reply of a fixed length is a protocol error when it is any other.
    bool length_is(const Reply& r, std::size_t n) const;
    void compute_capabilities() const;
    void drop_cache() const;
    void drop_cpu_lines() const;
    /// dezogif_ng: the candidate ranges a stack walk asks for, read as exact short runs into `spots_` (not whole lines).
    void prefetch_spots(const std::vector<std::pair<uint16_t, uint16_t>>& ranges) const;
    /// The CPU bytes [addr, addr+n) when every one is in a cached line or a spot; false otherwise (`buf` is then partly written: the caller overwrites it all).
    bool read_cached(uint32_t addr, size_t n, uint8_t* buf) const;

    /// The first machine read after a stop or the connect: registers + the memory around it.
    void prime() const;
    bool ensure_registers() const;
    bool fetch(bool want_regs, const std::vector<int>& cpu_lines) const;
    std::vector<std::pair<std::uint16_t, std::uint16_t>> pieces_of(const std::pair<int, int>& run) const;
    bool store_registers(const Bytes& p) const;
    bool fetch_page_lines(uint8_t page, const std::vector<int>& lines) const;
    bool fetch_nr_line(unsigned line) const;
    bool fetch_sprites() const;
    bool fetch_patterns() const;
    bool fetch_palette(int bank) const;
    bool fetch_clip() const;
    /// Requests that read `lines` of the CPU view, one burst (CMD_READ_MEM_BLOCKS, or a
    /// CMD_READ_MEM per run when the remote has no 28).
    std::vector<std::pair<std::uint8_t, Bytes>> mem_requests(const std::vector<int>& lines) const;
    bool store_mem_replies(const std::vector<int>& lines, const std::vector<Reply>& replies,
                           std::size_t first) const;
    std::vector<int> missing_cpu_lines(uint32_t addr, size_t n) const;
    Reply              call(std::uint8_t id, Bytes payload = {}) const;
    std::vector<Reply> call_all(std::vector<std::pair<std::uint8_t, Bytes>> burst) const;
    jnext::dbg::Result submit_ack(std::uint8_t id, Bytes payload);
    void on_pause_notification(const PauseNotification& n);
    /// Move every queued NTF_PAUSE into the pending stop; true when there was one.
    bool take_pauses();

    std::unique_ptr<DzrpClient> cl_;

    // identity: members, set at construction and on loss
    jnext::dbg::TargetInfo                info_;
    mutable jnext::dbg::CapabilitySet     caps_;
    mutable jnext::dbg::RegisterValidity  validity_;
    mutable std::array<std::string, jnext::dbg::CAPABILITY_COUNT> why_;
    mutable bool        lost_ = false;
    mutable std::string lost_reason_;

    // run control
    int                                    owed_ = 0;   ///< NTF_PAUSE the remote owes this client
    std::optional<jnext::dbg::TargetStop>  stop_;
    mutable bool                           burst_pending_ = true;
    bool                                   have_hint_ = false;   ///< the last stop named the PC
    mutable bool                           sp_known_ = false;
    mutable uint16_t                       pc_hint_ = 0;
    mutable uint16_t                       sp_hint_ = 0;

    // dezogif_ng: the debuggee, the pause and the patch list
    bool                                  servicing_ = false;   ///< inside dz_on_pause: the stop may be fetched
    bool                                  no_debuggee_ = false;
    bool                                  set_sp_ = false, set_pc_ = false;
    std::uint8_t                          slots_set_ = 0;   ///< bit s: slot s written since CMD_INIT
    bool                                  pause_sent_ = false, pause_dead_ = false, user_pause_ = false;
    std::chrono::steady_clock::time_point pause_at_{};
    std::uint32_t                         pause_ticket_ = 0;   ///< the CMD_PAUSE this target sent; 0 = none
    std::map<uint32_t, Ubp>               ubps_;
    uint32_t                              next_ubp_ = 1;
    std::vector<Patch>                    patches_;
    std::vector<Patch>                    inflight_;   ///< the CMD 13 being sent, until its reply is read
    Phase                                 phase_ = Phase::None;   ///< StepOff: the one-shot step off a breakpoint is out
    jnext::dbg::Temporaries               step_temps_{};          ///< the temporaries of the run in flight

    // breakpoints and watchpoints
    std::map<uint16_t, std::pair<uint16_t, std::uint8_t>> bps_;   ///< id -> (addr, bank+1)
    struct Watch { uint16_t addr; std::uint8_t bank1; uint16_t size; std::uint8_t access; };
    std::map<uint32_t, Watch> wps_;
    uint32_t                  next_wp_ = 1;

    // the cache
    bool                                  batch_ = false;
    mutable bool                          regs_valid_ = false;
    mutable Z80Registers      regs_{};
    mutable std::array<std::uint8_t, 8>   slot_bytes_{};
    mutable std::map<uint32_t, Line>      lines_;   ///< cpu: line; page: 0x10000 + page*32 + line
    mutable std::map<uint32_t, std::uint8_t> spots_;   ///< dezogif_ng only: single CPU bytes read exactly (address -> byte); dropped wherever a CPU line is
    bool                                  split_reads_ = false;
    bool                                  lean_stops_  = false;
    mutable std::array<bool, 16>          nr_valid_{};
    mutable std::array<std::uint8_t, 256> nr_{};
    mutable bool                          spr_valid_ = false;
    mutable Bytes                         spr_;
    mutable bool                          pat_valid_ = false;
    mutable Bytes                         pat_;
    mutable std::array<bool, 2>           pal_valid_{};
    mutable std::array<std::array<uint16_t, 256>, 2> pal_{};
    mutable bool                          clip_valid_ = false;
    mutable jnext::dbg::ClipWindow        clip_{};
};

}  // namespace dzrp
}  // namespace remote
}  // namespace jnext
