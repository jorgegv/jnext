// ---------------------------------------------------------------------------
// B0's compile gate (GH #276, design §10.1: "compiled and reviewed with no
// bodies behind them").
//
// Headers on their own are compiled by nothing. `src/debug/CMakeLists.txt`
// globs `*.cpp` with `CONFIGURE_DEPENDS`, so THIS translation unit is picked up
// automatically and builds in every one of the four configurations
// `make build-matrix` covers — which is what makes the four published headers
// actually compile rather than merely parse in someone's editor.
//
// IT IS NOT A BEHAVIOUR TEST. B5's `debugger_backend_test` is that, and it is a
// later package. Everything here is a `static_assert` on a property the design
// RELIES ON, and each one names what breaks if it fails:
//
//   * the mirrored enums cannot drift from what they mirror,
//   * the value types a protocol or a latch copies stay trivially copyable,
//   * the sizes and widths the design quotes agree with the code they came from.
//
// Unlike the headers, this file MAY include the internal and the heavy headers
// — it lives inside `jnext_debug`, where `debug_state.h`, `video/palette.h` and
// `video/renderer.h` are all in scope. That asymmetry is the point: the mirror
// is checked HERE so the published headers never have to include the thing they
// mirror.
// ---------------------------------------------------------------------------

#include "debug/debugger.h"
#include "debug/events.h"
#include "debug/inspect.h"
#include "debug/result.h"
#include "debug/target.h"

#include <cstddef>
#include <tuple>
#include <type_traits>

// The things the published types mirror. None of these may ever be included by
// the four headers above.
#include "debug/debug_state.h"   // ::StepMode
#include "video/palette.h"       // ::PaletteId
#include "video/renderer.h"      // Renderer::LAYER_*
#include "video/sprites.h"       // SpriteEngine::NUM_SPRITES / PATTERN_RAM_SZ
#include "input/keyboard.h"      // Keyboard::MAX_AUTO_TYPE_KEYS
#include "core/emulator_config.h" // MachineTiming — the two clock domains

namespace jnext {
namespace dbg {
namespace {

// ---------------------------------------------------------------------------
// result.h — the refusal vocabulary
// ---------------------------------------------------------------------------

// `Ok` is zero, so `Result{}` and a zeroed struct mean success. Several
// adapters will map a `Result` onto a protocol error code by index.
static_assert(static_cast<int>(Result::Ok) == 0, "Result::Ok must be 0");
static_assert(ok(Result::Ok), "ok() must accept Ok");
static_assert(!ok(Result::Unsupported), "ok() must reject every refusal");

// EVERY value pinned, not just the two ends. `result.h` says the set is closed
// "in that order" and an adapter may map a `Result` onto a wire error code by
// index, so nine free values in the middle is nine ways for a green build to
// change what a remote reports. Pinning `Ok == 0` and `Unsupported == 10` alone
// let `RefusedRunning` and `RefusedPaused` swap silently.
static_assert(static_cast<int>(Result::Ok)                 ==  0, "");
static_assert(static_cast<int>(Result::RefusedRunning)     ==  1, "Result::RefusedRunning moved off 1 - the set is ordered and adapters map it by index");
static_assert(static_cast<int>(Result::RefusedPaused)      ==  2, "Result::RefusedPaused moved off 2 - the set is ordered and adapters map it by index");
static_assert(static_cast<int>(Result::RefusedCorrupt)     ==  3, "Result::RefusedCorrupt moved off 3 - the set is ordered and adapters map it by index");
static_assert(static_cast<int>(Result::RefusedRzx)         ==  4, "Result::RefusedRzx moved off 4 - the set is ordered and adapters map it by index");
static_assert(static_cast<int>(Result::RefusedUnavailable) ==  5, "Result::RefusedUnavailable moved off 5 - the set is ordered and adapters map it by index");
static_assert(static_cast<int>(Result::RefusedReadOnly)    ==  6, "Result::RefusedReadOnly moved off 6 - the set is ordered and adapters map it by index");
static_assert(static_cast<int>(Result::InvalidPage)        ==  7, "Result::InvalidPage moved off 7 - the set is ordered and adapters map it by index");
static_assert(static_cast<int>(Result::NotAtFrameBoundary) ==  8, "Result::NotAtFrameBoundary moved off 8 - the set is ordered and adapters map it by index");
static_assert(static_cast<int>(Result::NoFrame)            ==  9, "Result::NoFrame moved off 9 - the set is ordered and adapters map it by index");
// The §4 preamble's set is exactly eleven values. A twelfth is a change to the
// design document, and this row is where it gets noticed.
static_assert(static_cast<int>(Result::Unsupported) == 10,
              "Result has grown or shrunk: section 4's set is 11 values, Ok..Unsupported");

// `Expected<T>` must not cost more than the pair it is, for the scalar cases
// that go through it per byte-range peek.
static_assert(std::is_trivially_copyable<Expected<size_t>>::value,
              "Expected<scalar> is copied per peek/poke; keep it trivial");
static_assert(std::is_trivially_copyable<Expected<uint8_t>>::value, "");

// ---------------------------------------------------------------------------
// events.h — Event is copied, a lot
// ---------------------------------------------------------------------------

// Every delivery copies an `Event`; `matched[]` and `events_fired_since()` copy
// it again, out of the delivery and into a vector that outlives it. It is a flat
// aggregate precisely so that is free and needs no lifetime rule (which is why
// `host_name` is a buffer and not a pointer).
static_assert(std::is_trivially_copyable<Event>::value,
              "Event must stay trivially copyable: matched[] and "
              "events_fired_since() copy it out of the delivery");
static_assert(std::is_standard_layout<Event>::value, "");

// A bound, not a measurement: if `Event` ever needs to be big, that is a design
// question (a variant, or a per-kind payload table), not a silent regression.
static_assert(sizeof(Event) <= 128, "Event grew past its copy budget");

// `Hit` goes into `PausedInfo::matched` for every subscription that matched.
static_assert(std::is_trivially_copyable<Hit>::value, "");

// 15 kinds, and this now catches an APPEND. `EVENT_KIND_COUNT` is derived from
// the trailing `EventKind::Count` sentinel; deriving it from the last real
// enumerator (`Dma + 1`) was blind to exactly the change it claimed to catch —
// a fifteenth kind added after `Dma` left the count at 14 and every assert here
// kept passing. `EventKindMask` is `uint32_t`, so the mask must also have room
// for every kind.
static_assert(EVENT_KIND_COUNT == 15, "section 4.3's table is 15 event kinds");
static_assert(EVENT_KIND_COUNT <= sizeof(EventKindMask) * 8,
              "EventKindMask cannot hold one bit per EventKind");
static_assert(kind_bit(EventKind::Execute) == 0x1u, "");
static_assert(kind_bit(EventKind::Dma) == (1u << 13), "");
static_assert(kind_bit(EventKind::AudioWrite) == (1u << 14), "");
// The sentinel is last, so it is not itself a usable kind and no mask bit is
// reserved for it.
static_assert(static_cast<size_t>(EventKind::AudioWrite) + 1 == EVENT_KIND_COUNT,
              "EventKind::Count must sit immediately after the last real kind");

// `Access` doubles as a payload value and a subscription mask, so the bit
// arithmetic has to be right in both directions.
static_assert((Access::Read | Access::Write) == Access::ReadWrite, "");
static_assert(has_read(Access::ReadWrite) && has_write(Access::ReadWrite), "");
static_assert(has_read(Access::Read) && !has_write(Access::Read), "");
static_assert(!has_read(Access::None) && !has_write(Access::None), "");

// `PAGE_ANY` must not collide with a real NR 0x50-0x57 page number (0..223).
static_assert(PAGE_ANY > 223, "PAGE_ANY collides with a real page number");

// ---------------------------------------------------------------------------
// inspect.h — the three mirrors
// ---------------------------------------------------------------------------

// MIRROR 1: `dbg::StepMode` against the internal `::StepMode`
// (`debug/debug_state.h`), which §3.1 keeps unpublished. Value by value, so a
// reordering of either is a build failure rather than a frontend that reports
// "Step Over" while the machine is stepping out.
static_assert(static_cast<int>(StepMode::None) == static_cast<int>(::StepMode::NONE), "");
static_assert(static_cast<int>(StepMode::Into) == static_cast<int>(::StepMode::INTO), "");
static_assert(static_cast<int>(StepMode::Over) == static_cast<int>(::StepMode::OVER), "");
static_assert(static_cast<int>(StepMode::Out) == static_cast<int>(::StepMode::OUT), "");
static_assert(static_cast<int>(StepMode::RunToCycle) ==
              static_cast<int>(::StepMode::RUN_TO_CYCLE), "");
static_assert(static_cast<int>(StepMode::StepBack) ==
              static_cast<int>(::StepMode::STEP_BACK), "");
static_assert(static_cast<int>(StepMode::RunBackToCycle) ==
              static_cast<int>(::StepMode::RUN_BACK_TO_CYCLE), "");

// MIRROR 2: `dbg::PaletteId` 0..7 against `::PaletteId` (`video/palette.h`).
// INS-15 needs a ninth value (`UlaActive`) the hardware enum cannot express, so
// this is a SUPERSET — and the eight it shares must share their numbering, or a
// `set_palette()` writes the wrong bank.
static_assert(static_cast<int>(PaletteId::UlaFirst) ==
              static_cast<int>(::PaletteId::ULA_FIRST), "");
static_assert(static_cast<int>(PaletteId::Layer2First) ==
              static_cast<int>(::PaletteId::LAYER2_FIRST), "");
static_assert(static_cast<int>(PaletteId::SpriteFirst) ==
              static_cast<int>(::PaletteId::SPRITE_FIRST), "");
static_assert(static_cast<int>(PaletteId::TilemapFirst) ==
              static_cast<int>(::PaletteId::TILEMAP_FIRST), "");
static_assert(static_cast<int>(PaletteId::UlaSecond) ==
              static_cast<int>(::PaletteId::ULA_SECOND), "");
static_assert(static_cast<int>(PaletteId::Layer2Second) ==
              static_cast<int>(::PaletteId::LAYER2_SECOND), "");
static_assert(static_cast<int>(PaletteId::SpriteSecond) ==
              static_cast<int>(::PaletteId::SPRITE_SECOND), "");
static_assert(static_cast<int>(PaletteId::TilemapSecond) ==
              static_cast<int>(::PaletteId::TILEMAP_SECOND), "");
static_assert(static_cast<int>(PaletteId::UlaActive) == 8,
              "UlaActive must sit past the eight hardware banks");

// MIRROR 3: the screenshot layer mask against `Renderer::LAYER_*`. CAP-01's
// `layer_mask` is passed straight through to `Renderer::set_layer_mask()`, so
// one wrong bit silently captures the wrong layer.
static_assert(LAYER_MASK_ULA == Renderer::LAYER_ULA, "");
static_assert(LAYER_MASK_LAYER2 == Renderer::LAYER_LAYER2, "");
static_assert(LAYER_MASK_SPRITES == Renderer::LAYER_SPRITES, "");
static_assert(LAYER_MASK_TILES == Renderer::LAYER_TILES, "");
static_assert(LAYER_MASK_ALL == Renderer::LAYER_ALL, "");
static_assert((LAYER_MASK_ULA | LAYER_MASK_LAYER2 | LAYER_MASK_SPRITES |
               LAYER_MASK_TILES) == LAYER_MASK_ALL,
              "the four layer bits must cover LAYER_MASK_ALL");

// `Layer` (INS-14) has no counterpart to mirror: it IS the one definition of the
// eight views (the Qt panel's `VideoLayerView::Layer` is an alias of it since
// GH #278 WP4d, which moved the render into `debugger_render.cpp`). The count is
// the whole signal, so it is derived from `Layer::Count` and catches an append.
static_assert(LAYER_COUNT == 8, "section 4 INS-14 / the video panel have eight views");
static_assert(static_cast<size_t>(Layer::Background) + 1 == LAYER_COUNT,
              "Layer::Count must sit immediately after the last real view");

// The four clip windows of NR 0x18-0x1C are a DIFFERENT set from the eight
// render views, which is why `ClipLayer` exists at all. Also from a trailing
// sentinel: `static_cast<int>(ClipLayer::Tilemap) == 3` passed for an appended
// fifth window.
static_assert(CLIP_LAYER_COUNT == 4, "four clip windows (NR 0x18-0x1C)");

// ---------------------------------------------------------------------------
// `ResetKind` — pinned VALUE BY VALUE, and this pin is new (F8).
//
// It did not exist before the owner's F8 decision added `Any`, so adding that
// value tripped nothing: ResetKind has no trailing `Count` sentinel and nothing
// asserted its numbering. Recorded here rather than left as it was, because the
// value IS load-bearing now — `Any` is a filter-only value that B2's matcher
// tests for, an adapter maps a `Reset` payload to a wire byte, and a reorder
// would change both silently.
//
// No `Count` sentinel is added with it, and the asserts below do NOT catch an
// append — they pin the values 0/1/2 and say nothing about a value 3. What
// catches it is `Debugger::reset()`, which switches over `ResetKind` with no
// `default` arm in a library compiled with `-Werror=switch`
// (`src/debug/CMakeLists.txt`, the mechanism issue #43 uses for `cli::OptId`):
// an appended kind is a compile error there.
//
// That switch is the WHOLE guard, and it was written to be one. The first
// version of this comment claimed `-Wswitch` "on the switches over it" —
// there were none, in the whole tree, so an appended value tripped nothing.
// A comment is not a gate; the switch and the compile flag are.
static_assert(static_cast<uint8_t>(ResetKind::Soft) == 0, "F8: Soft stays 0");
static_assert(static_cast<uint8_t>(ResetKind::Hard) == 1, "F8: Hard stays 1");
static_assert(static_cast<uint8_t>(ResetKind::Any)  == 2,
              "F8: Any is the filter-only value, past the two real kinds");
static_assert(static_cast<size_t>(ClipLayer::Tilemap) + 1 == CLIP_LAYER_COUNT,
              "ClipLayer::Count must sit immediately after Tilemap");

// ---------------------------------------------------------------------------
// inspect.h — widths and counts taken from the code
// ---------------------------------------------------------------------------

static_assert(SPRITE_COUNT == static_cast<size_t>(SpriteEngine::NUM_SPRITES), "");
static_assert(PATTERN_RAM_BYTES == static_cast<size_t>(SpriteEngine::PATTERN_RAM_SZ),
              "INS-08's '16 KB' must be the engine's actual pattern RAM");
// The oracle that matters: the framebuffer these pixels are written into.
static_assert(RENDER_WIDTH == static_cast<size_t>(Renderer::FB_WIDTH),
              "INS-14's 'width 640' must be the renderer's framebuffer width");
// Secondary, and only a cross-check: the sprite engine's own full pixel width
// is the same number for an unrelated reason.
static_assert(RENDER_WIDTH == static_cast<size_t>(SpriteEngine::DISPLAY_WIDTH), "");
static_assert(SPRITE_ATTR_BYTES == 5, "a sprite is 5 attribute bytes");

// IN-01's overflow contract is stated against this cap, so the two must be the
// same number: `press_key` returns `RefusedUnavailable` plus the count queued
// when an append would cross it.
static_assert(Keyboard::MAX_AUTO_TYPE_KEYS == 16,
              "IN-01's APPEND overflow contract is written against 16");

// INS-10's mute mask is AudioMute's, not a second copy of the bit assignment.
static_assert(AudioMute::AY_ALL == (AudioMute::AY0 | AudioMute::AY1 | AudioMute::AY2), "");
static_assert(AudioMute::ALL == (AudioMute::AY_ALL | AudioMute::DAC | AudioMute::BEEPER), "");
static_assert(AudioMute::NONE == 0, "");

// The per-channel mask: 9 AY bits (3 per chip) then the four DAC channels.
static_assert(AudioChannelMute::AY_ALL == 0x1FF, "");
static_assert(AudioChannelMute::DAC_ALL == 0x1E00, "");
static_assert(AudioChannelMute::ALL == (AudioChannelMute::AY_ALL | AudioChannelMute::DAC_ALL), "");
static_assert(AudioChannelMute::DAC_A == (1 << 9) && AudioChannelMute::DAC_D == (1 << 12), "");
static_assert(AudioChannelMute::DAC_ALL == (AudioChannelMute::DAC_A | AudioChannelMute::DAC_B |
                                            AudioChannelMute::DAC_C | AudioChannelMute::DAC_D), "");
static_assert(AudioChannelMute::ay_bit(0, 0) == 1 && AudioChannelMute::ay_bit(2, 2) == 0x100, "");
static_assert(AudioChannelMute::NONE == 0, "");

// INS-22: the audio view is three chips of three channels and a four-channel DAC,
// the TurboSound stack and the Soundrive DAC the machine really has.
static_assert(AY_CHANNELS_PER_CHIP == 3, "an AY/YM chip has three channels");
static_assert(DAC_CHANNEL_COUNT == 4, "the Soundrive DAC has four channels");
static_assert(std::tuple_size<decltype(AudioState::chips)>::value == AY_CHIP_COUNT, "");
static_assert(static_cast<int>(EnvelopeMotion::Holding) == 2, "Falling, Rising, Holding");

// INS-25 (GH #537): the CTC has four channels (zxnext.vhd:4581 NUM_CTC => 4).
static_assert(CTC_CHANNEL_COUNT == 4, "the CTC has four channels");
static_assert(std::tuple_size<decltype(std::declval<const Debugger&>().ctc_state())>::value == CTC_CHANNEL_COUNT, "");

// GH #530: the dropped-write reasons are the eight of DEBUGGER-MUSIC-SOUND-PLAN.md
// §3.5 plus the unused slot 0; the panel rows and the counters index by them.
static_assert(AUDIO_DROP_REASON_COUNT == 9, "None + eight reasons");
static_assert(static_cast<uint8_t>(AudioDropReason::AyPortDisabled) == 1, "");
static_assert(static_cast<uint8_t>(AudioDropReason::DacMirrorDisabled) == 8, "");
static_assert(std::tuple_size<decltype(AudioState::drops)>::value == AUDIO_DROP_REASON_COUNT, "");
// GH #531 (INS-23): the write log's enums and constants.
static_assert(static_cast<uint8_t>(AudioTarget::AyRegister) == 0 &&
              static_cast<uint8_t>(AudioTarget::Count) == 5, "five targets, AyRegister first");
static_assert(static_cast<uint8_t>(AudioMarker::Rewind) == 3, "None, Reset, StateLoad, Rewind");
static_assert(AudioFlag::EnvelopeRestart == 1 && AudioFlag::Dropped == 2, "");
static_assert(AUDIO_LOG_DEFAULT_ENTRIES == 65536, "");
static_assert(AUDIO_LOG_MAX_ENTRIES == (size_t(1) << 22), "");
static_assert(std::is_trivially_copyable<AudioLogEntry>::value, "the tap copies it by value");
// GH #532: the AudioWrite event's target mask.
static_assert(audio_target_bit(AudioTarget::Beeper) == 0x10 && sizeof(AudioTargetMask) == 1 &&
              AUDIO_TARGETS_ANY == 0xFF, "one bit per AudioTarget in a byte");

// GH #536 INS-24: nine AY channels, four DAC channels, the beeper and the two mix sides.
static_assert(AUDIO_SOURCE_COUNT == 16, "9 AY + 4 DAC + beeper + MixLeft + MixRight");
static_assert(size_t(AudioSource::DacA) == 9, "the DAC follows the 3 x 3 AY channels");
static_assert(size_t(AudioSource::MixRight) == 15, "MixRight is the last source");
static_assert(std::tuple_size<decltype(AudioScopeBlock::samples)>::value == AUDIO_SOURCE_COUNT, "");

// INS-01 enumerates 12 pairs, 20 eight-bit halves and 5 singletons. From
// `RegId::Count`, so an appended register fires it.
static_assert(REG_ID_COUNT == 37, "INS-01: 12 pairs + 20 halves + I/R/IFF1/IFF2/IM");
static_assert(static_cast<size_t>(RegId::IM) + 1 == REG_ID_COUNT,
              "RegId::Count must sit immediately after IM");

// The two page numbers the VHDL uses as a ROM sentinel, which `MemSpace::page()`
// refuses.
static_assert(PAGE_SENTINEL_ROM_LO == 0xFE && PAGE_SENTINEL_ROM_HI == 0xFF, "");

// INS-20's bit set is one bit per 16-bit PC — 8 KB, which is why `coverage()`
// hands out a const reference instead of a value.
static_assert(CoverageBits{}.size() == 65536, "");

// ---------------------------------------------------------------------------
// inspect.h — MemSpace is a complete address, and comparable
// ---------------------------------------------------------------------------

static_assert(std::is_trivially_copyable<MemSpace>::value, "");
static_assert(MemSpace::cpu().kind == MemSpace::Kind::Cpu, "");
static_assert(MemSpace::page(0x0E).kind == MemSpace::Kind::Page, "");
static_assert(MemSpace::page(0x0E).index == 0x0E, "");
static_assert(MemSpace::rom(3).kind == MemSpace::Kind::Rom, "");
static_assert(MemSpace::rom(3).index == 3, "");
static_assert(MemSpace::page(5) == MemSpace::page(5), "");
static_assert(MemSpace::page(5) != MemSpace::page(6), "");
// A ROM image and a physical page with the same number are NOT the same store —
// this is exactly the confusion REQ-qt-31 caught in review.
static_assert(MemSpace::rom(1) != MemSpace::page(1), "");
// `Cpu` ignores the index, so two default-constructed CPU spaces are equal.
static_assert(MemSpace::cpu() == MemSpace{}, "");
// GH #339 -- the kinds the read arbiter names. Every one fits 4 bits (and an
// arbiter index 8), so a (kind, index) pair packs into 12 bits; Cpu, Page and Rom
// keep the values they have always had.
static_assert(static_cast<unsigned>(MemSpace::Kind::Cpu) == 0 &&
              static_cast<unsigned>(MemSpace::Kind::Page) == 1 &&
              static_cast<unsigned>(MemSpace::Kind::Rom) == 2, "");
static_assert(static_cast<unsigned>(MemSpace::Kind::Floating) <= 15,
              "an arbiter kind must fit the 4 bits of the 12-bit packing");
static_assert(MemSpace::boot_rom().kind == MemSpace::Kind::BootRom, "");
static_assert(MemSpace::divmmc_ram(5).kind == MemSpace::Kind::DivMmcRam &&
              MemSpace::divmmc_ram(5).index == 5, "");
static_assert(MemSpace::floating().kind == MemSpace::Kind::Floating, "");
static_assert(MemSpace::sram().kind == MemSpace::Kind::Sram, "");
static_assert(static_cast<unsigned>(MemSpace::Kind::Sram) <= 15,
              "MemSpace::Kind must fit the 4 bits the route packing gives it");
// Equality is by decode path: the same number under another kind is another
// space, and so is the same kind under another number.
static_assert(MemSpace::divmmc_ram(5) != MemSpace::page(5), "");
static_assert(MemSpace::layer2(0x10) != MemSpace::page(0x10), "");
static_assert(MemSpace::config(3) != MemSpace::rom(3), "");
static_assert(MemSpace::alt_rom(0) != MemSpace::alt_rom(1), "");
static_assert(MemSpace::multiface_rom() != MemSpace::multiface_ram(), "");
static_assert(MemSpace::divmmc_ram(5) == MemSpace::divmmc_ram(5), "");
// `FetchSource` is the role, not a second type.
static_assert(std::is_same<FetchSource, MemSpace>::value, "");
// One width for every page number that crosses between these types, so no hop
// narrows: MemSpace::index, Event::phys_page and EventFilter::page agree.
static_assert(std::is_same<decltype(MemSpace::index), decltype(Event::phys_page)>::value,
              "a page number must not narrow between MemSpace and an Event");
static_assert(std::is_same<decltype(MemSpace::index), decltype(EventFilter::page)>::value,
              "a page number must not narrow between MemSpace and a filter");
static_assert(std::is_same<decltype(MemSpace::index),
                           EventFilter::PageSet::value_type>::value,
              "a page number must not narrow between MemSpace and a page set");
// The ROM sentinels are compared against a MemSpace::index, so they share its
// width — not the width of the 8-bit value they happen to hold.
static_assert(std::is_same<decltype(PAGE_SENTINEL_ROM_LO), decltype(MemSpace::index)>::value
              || std::is_same<const uint16_t, decltype(PAGE_SENTINEL_ROM_LO)>::value, "");
static_assert(sizeof(PAGE_SENTINEL_ROM_LO) == sizeof(MemSpace{}.index),
              "a page sentinel must be the width of the index it is compared against");

// PAGE_ANY must stay outside the representable page range it guards.
static_assert(PAGE_ANY != PAGE_SENTINEL_ROM_LO && PAGE_ANY != PAGE_SENTINEL_ROM_HI, "");

// ---------------------------------------------------------------------------
// The value types that cross a protocol or sit in a snapshot
// ---------------------------------------------------------------------------

static_assert(std::is_trivially_copyable<SlotInfo>::value,
              "mmu_slots() returns eight of these by value every refresh");
static_assert(std::is_trivially_copyable<Time>::value, "");
static_assert(std::is_trivially_copyable<MachineInfo>::value, "");
static_assert(std::is_trivially_copyable<PagingPorts>::value, "");
static_assert(std::is_trivially_copyable<ClipWindow>::value, "");
static_assert(std::is_trivially_copyable<UlaScreenRegs>::value, "");
static_assert(std::is_trivially_copyable<RewindRange>::value, "");
static_assert(std::is_trivially_copyable<MatrixKey>::value, "");
static_assert(std::is_trivially_copyable<InputState>::value,
              "INS-16 is sampled once per frame by the #20 recorder");
static_assert(std::is_trivially_copyable<SpriteInfo>::value, "");
static_assert(std::is_trivially_copyable<ServiceHint>::value, "");
static_assert(std::is_trivially_copyable<PumpBudget>::value, "");

// `Z80Registers` is reused as-is (INS-01) and the register file is copied by
// value on every refresh and every trace entry.
static_assert(std::is_trivially_copyable<Z80Registers>::value, "");

// INS-13's `TraceEntry` is reused as-is and lives in a ring buffer the design
// sizes in bytes per entry.
static_assert(std::is_trivially_copyable<TraceEntry>::value, "");
// GH #340 (E23-08): the fetch identity took two bytes of the old `int
// opcode_len` and nothing else moved: the entry is still 56 bytes and the
// fields published after it keep their offsets (INS-13-15).
static_assert(sizeof(TraceEntry) == 56, "TraceEntry stays 56 bytes (INS-13-15)");
static_assert(offsetof(TraceEntry, sp_word) == 40, "sp_word keeps its offset");
static_assert(offsetof(TraceEntry, rom_slots) == 55, "rom_slots keeps its offset");

// `RunState` and `PauseReason` deliberately are NOT trivially copyable:
// `PauseReason::Script` carries the script's message as a `std::string`, which
// is what lets a regression row tell a script verdict from a harness fault.
static_assert(!std::is_trivially_copyable<PauseReason>::value,
              "EXPECTED NOT TO BE TRIVIAL (this is not a failure of triviality): "
              "PauseReason carries the Script reason's text as a std::string, "
              "which is what lets a regression row tell a script verdict from a "
              "harness fault. If this fires, the string was removed.");

// ---------------------------------------------------------------------------
// debugger.h — the interfaces have no bodies to inherit by accident
// ---------------------------------------------------------------------------

static_assert(std::is_abstract<Listener>::value,
              "Listener must be pure virtual: a silently ignored notification "
              "is the failure mode a default override invites");
static_assert(std::is_abstract<Service>::value, "");

// PER-METHOD, not per-class. `is_abstract<Listener>` above is necessary and far
// from sufficient: give any ONE of the seven methods a default empty body and
// the class is still abstract because the other six are still pure, so that
// assert keeps passing while the header's claim — "adding a notification later
// is meant to break every implementer" — quietly stops holding for that one.
//
// So: seven stubs, each overriding SIX of the seven and omitting a different
// one, each asserted STILL ABSTRACT. Together they say every method is pure.
// Nothing is ever instantiated; these are type queries only.
#define DBG_ON_PAUSED void on_paused(const PausedInfo&) override {}
#define DBG_ON_RESUMED void on_resumed(ClientId) override {}
#define DBG_ON_RESET void on_reset(ResetKind) override {}
#define DBG_ON_FRAME void on_frame_ended(uint32_t) override {}
#define DBG_ON_SUBS void on_subscriptions_changed(EventKindMask) override {}
#define DBG_ON_EXIT void on_exit_requested(int) override {}
#define DBG_ON_LOG void on_log(LogLevel, const std::string&) override {}

struct OmitPaused  : Listener {                DBG_ON_RESUMED DBG_ON_RESET DBG_ON_FRAME DBG_ON_SUBS DBG_ON_EXIT DBG_ON_LOG };
struct OmitResumed : Listener { DBG_ON_PAUSED                 DBG_ON_RESET DBG_ON_FRAME DBG_ON_SUBS DBG_ON_EXIT DBG_ON_LOG };
struct OmitReset   : Listener { DBG_ON_PAUSED DBG_ON_RESUMED               DBG_ON_FRAME DBG_ON_SUBS DBG_ON_EXIT DBG_ON_LOG };
struct OmitFrame   : Listener { DBG_ON_PAUSED DBG_ON_RESUMED DBG_ON_RESET               DBG_ON_SUBS DBG_ON_EXIT DBG_ON_LOG };
struct OmitSubs    : Listener { DBG_ON_PAUSED DBG_ON_RESUMED DBG_ON_RESET DBG_ON_FRAME              DBG_ON_EXIT DBG_ON_LOG };
struct OmitExit    : Listener { DBG_ON_PAUSED DBG_ON_RESUMED DBG_ON_RESET DBG_ON_FRAME DBG_ON_SUBS              DBG_ON_LOG };
struct OmitLog     : Listener { DBG_ON_PAUSED DBG_ON_RESUMED DBG_ON_RESET DBG_ON_FRAME DBG_ON_SUBS DBG_ON_EXIT             };

static_assert(std::is_abstract<OmitPaused>::value,  "Listener::on_paused is not pure");
static_assert(std::is_abstract<OmitResumed>::value, "Listener::on_resumed is not pure");
static_assert(std::is_abstract<OmitReset>::value,   "Listener::on_reset is not pure");
static_assert(std::is_abstract<OmitFrame>::value,   "Listener::on_frame_ended is not pure");
static_assert(std::is_abstract<OmitSubs>::value,    "Listener::on_subscriptions_changed is not pure");
static_assert(std::is_abstract<OmitExit>::value,    "Listener::on_exit_requested is not pure");
static_assert(std::is_abstract<OmitLog>::value,     "Listener::on_log is not pure");

// The other direction, so the seven above cannot pass for a trivial reason (a
// typo'd signature would make a stub override nothing and stay abstract for the
// WRONG reason): all seven together are concrete.
struct AllSeven : Listener {
    DBG_ON_PAUSED DBG_ON_RESUMED DBG_ON_RESET DBG_ON_FRAME DBG_ON_SUBS DBG_ON_EXIT DBG_ON_LOG
};
static_assert(!std::is_abstract<AllSeven>::value,
              "a stub overriding all seven must be concrete - if this fires, one "
              "of the seven signatures above does not match the interface and the "
              "OmitX asserts are passing for the wrong reason");
static_assert(std::is_base_of<Listener, AllSeven>::value, "");

#undef DBG_ON_PAUSED
#undef DBG_ON_RESUMED
#undef DBG_ON_RESET
#undef DBG_ON_FRAME
#undef DBG_ON_SUBS
#undef DBG_ON_EXIT
#undef DBG_ON_LOG

// ---------------------------------------------------------------------------
// inspect.h — MachineInfo's two clock domains (B4)
// ---------------------------------------------------------------------------

// The backend fills MachineInfo from MachineTiming (`core/emulator_config.h`),
// so the field NAMES and TYPES are pinned against it: a rename on either side
// is a build failure, and the names are the whole defence against confusing
// 3.5 MHz T-states with 28 MHz master cycles (4x apart, both once called
// "cycles" in this struct).
static_assert(std::is_same<decltype(MachineInfo::tstates_per_line),
                           decltype(MachineTiming::tstates_per_line)>::value, "");
static_assert(std::is_same<decltype(MachineInfo::tstates_per_frame),
                           decltype(MachineTiming::tstates_per_frame)>::value, "");
static_assert(std::is_same<decltype(MachineInfo::master_cycles_per_line),
                           decltype(MachineTiming::master_cycles_per_line)>::value, "");
static_assert(std::is_same<decltype(MachineInfo::master_cycles_per_frame),
                           decltype(MachineTiming::master_cycles_per_frame)>::value, "");
// `lines` is §4 INS-19's spelling of `MachineTiming::lines_per_frame`; the names
// differ deliberately, so only the type is pinned.
static_assert(std::is_same<decltype(MachineInfo::lines),
                           decltype(MachineTiming::lines_per_frame)>::value, "");

// And the RELATION between the two domains, which is what a reader gets wrong:
// one T-state at 3.5 MHz is eight 28 MHz master cycles. Checked on a real
// machine's constants rather than asserted in prose.
namespace {
constexpr MachineTiming t48 = machine_timing(MachineType::ZX48K);
constexpr MachineTiming tnx = machine_timing(MachineType::ZXN_ISSUE2);
}  // namespace
static_assert(t48.master_cycles_per_line == static_cast<uint64_t>(t48.tstates_per_line) * 8,
              "a T-state is 8 master cycles");
static_assert(tnx.master_cycles_per_line == static_cast<uint64_t>(tnx.tstates_per_line) * 8, "");
static_assert(t48.master_cycles_per_frame == static_cast<uint64_t>(t48.tstates_per_frame) * 8, "");
static_assert(tnx.master_cycles_per_frame == static_cast<uint64_t>(tnx.tstates_per_frame) * 8, "");
// Same domain as Time's two fields, which is the point of the naming.
static_assert(std::is_same<decltype(MachineInfo::master_cycles_per_line),
                           decltype(Time::master_cycle)>::value, "");
static_assert(std::has_virtual_destructor<Listener>::value, "");
static_assert(std::has_virtual_destructor<Service>::value, "");

// The facade is a fixed collaborator of one `Emulator`, held for the process
// lifetime across a CTL-12 `Hard` reconstruct. Copying or moving it would
// duplicate the client table and the subscriptions.
static_assert(!std::is_copy_constructible<Debugger>::value, "");
static_assert(!std::is_move_constructible<Debugger>::value, "");

// `Condition` observes and `Handler` may mutate — the §4.2a / §4.3 split, in the
// signatures rather than only in the prose.
static_assert(std::is_same<Condition,
                           std::function<bool(const Event&, const Debugger&)>>::value,
              "a Condition observes: const Debugger&");
static_assert(std::is_same<Handler,
                           std::function<Action(const Event&, Debugger&)>>::value,
              "a Handler may mutate and returns a verdict that overrides the "
              "static action");

// CLIENT_NONE / EVENT_NONE are the "no such thing" values every default member
// initializer uses, so they must be zero.
static_assert(CLIENT_NONE == 0 && EVENT_NONE == 0, "");

// ---------------------------------------------------------------------------
// target.h -- the target seam (epic #486 R0.1, TGT-01..TGT-04)
// ---------------------------------------------------------------------------

// The capability enum has two groups (what a remote may serve, then what is
// local-only), each in an explicit order that is pinned value by value below, so
// a reorder or an insertion is a deliberate act. 36 of them: adding or removing one without updating this pin (and the
// inventory in the plan, section 15) is a deliberate act. The set is one
// `uint64_t`, so it has room for 64.
static_assert(CAPABILITY_COUNT == 36, "the capability list changed: update plan sections 11 and 15");
static_assert(CAPABILITY_COUNT <= 64, "CapabilitySet is one uint64_t");
static_assert(static_cast<size_t>(Capability::Run) == 0,
              "Capability order is the section 11 order, Run first");
static_assert(static_cast<size_t>(Capability::Memory) == 8 &&
              static_cast<size_t>(Capability::SpritePaletteClip) == 15 &&
              static_cast<size_t>(Capability::CycleExact) == 16 &&
              static_cast<size_t>(Capability::PagingLatches) == 35,
              "the remote-may-serve group is the first 16, the local-only group follows");

constexpr bool capability_order_pinned() {
    constexpr Capability order[] = {
        Capability::Run, Capability::Pause, Capability::InstructionStep,
        Capability::RunToCursor, Capability::ExecuteBreakpoints, Capability::Watchpoints,
        Capability::CommandsWhileRunning, Capability::RegisterWrite, Capability::Memory,
        Capability::MemoryWhileRunning, Capability::PhysicalMemory, Capability::MmuSlots,
        Capability::NextRegs, Capability::Ports, Capability::SpriteData,
        Capability::SpritePaletteClip,
        Capability::CycleExact, Capability::Rewind, Capability::FetchOverlays,
        Capability::MachineEvents, Capability::Copper, Capability::Video, Capability::Audio,
        Capability::CtcDma, Capability::Trace, Capability::Coverage,
        Capability::CallStackTracked, Capability::Scripts, Capability::MagicBreakpoint,
        Capability::Load, Capability::Reset, Capability::MachineTime, Capability::Input,
        Capability::Capture, Capability::MachineState, Capability::PagingLatches,
    };
    static_assert(sizeof(order) / sizeof(order[0]) == CAPABILITY_COUNT, "");
    for (size_t i = 0; i < CAPABILITY_COUNT; ++i)
        if (static_cast<size_t>(order[i]) != i) return false;
    return true;
}
static_assert(capability_order_pinned(), "the Capability order changed: update plan section 11's note and section 15");

constexpr unsigned popcount64(uint64_t v) {
    unsigned n = 0;
    for (; v != 0; v &= v - 1) ++n;
    return n;
}
// `all()` is exactly the capabilities: no bit at or above `Count`.
static_assert(popcount64(CapabilitySet::all().bits()) == CAPABILITY_COUNT, "");
static_assert(CapabilitySet::all().has(Capability::PagingLatches) &&
              !CapabilitySet::all().has(Capability::Count), "");
static_assert(CapabilitySet{}.bits() == 0, "");
static_assert((CapabilitySet().set(Capability::Run).set(Capability::Pause) &
               CapabilitySet().set(Capability::Pause).set(Capability::Memory))
                  == CapabilitySet().set(Capability::Pause), "");
// `set(Count)` cannot smuggle a bit in.
static_assert(CapabilitySet().set(Capability::Count) == CapabilitySet{}, "");
// `set(c, false)` clears; `==` and `!=` discriminate (every `==` assert above
// depends on `==` being able to say "different").
static_assert(!CapabilitySet::all().set(Capability::Run, false).has(Capability::Run) &&
              CapabilitySet::all().set(Capability::Run, false).has(Capability::Pause), "");
static_assert(CapabilitySet().set(Capability::Run) != CapabilitySet{}, "");
static_assert(!(CapabilitySet().set(Capability::Run) == CapabilitySet{}), "");
static_assert(!(CapabilitySet().set(Capability::Run) != CapabilitySet().set(Capability::Run)), "");
static_assert(CapabilitySet().set(Capability::Run) == CapabilitySet().set(Capability::Run), "");

// Eight register fields, all valid in `all()`, none above `Count`.
static_assert(static_cast<unsigned>(RegisterValidity::Field::Count) == 8,
              "the register validity fields changed: update plan section 11");
static_assert(popcount64(RegisterValidity::all().bits) == 8, "");
static_assert(RegisterValidity::all().valid(RegisterValidity::Field::IncDecZ) &&
              !RegisterValidity::all().valid(RegisterValidity::Field::Count), "");
static_assert(RegisterValidity().bits == 0 &&
              !RegisterValidity().valid(RegisterValidity::Field::Core), "");
static_assert(RegisterValidity().set(RegisterValidity::Field::Count).bits == 0, "");
// `set(f, false)` clears; `bits` is public, so `valid()` must itself refuse the
// field `Count` and anything above it when a hostile `bits` has those bits set.
static_assert(!RegisterValidity::all().set(RegisterValidity::Field::Core, false)
                   .valid(RegisterValidity::Field::Core) &&
              RegisterValidity::all().set(RegisterValidity::Field::Core, false)
                  .valid(RegisterValidity::Field::IFF1), "");
constexpr bool hostile_validity_refused() {
    RegisterValidity v;
    v.bits = 0xFFFFFFFFu;
    return !v.valid(RegisterValidity::Field::Count) && v.valid(RegisterValidity::Field::IncDecZ);
}
static_assert(hostile_validity_refused(), "");

// `Target` is an interface: a `LocalTarget` or a remote derives from it, a facade
// never instantiates one. The value types are copied across the facade's
// untrusted-answer boundary.
static_assert(std::is_abstract<Target>::value, "Target is an interface");
static_assert(std::has_virtual_destructor<Target>::value, "");
static_assert(std::is_trivially_copyable<CapabilitySet>::value &&
              std::is_trivially_copyable<RegisterValidity>::value, "");

// TGT-05: the stop kinds a target reports are ordered (a remote maps its NTF_PAUSE
// reasons onto them by name, and the facade switches on them).
static_assert(static_cast<int>(TargetStop::Why::Manual)     == 0 &&
              static_cast<int>(TargetStop::Why::Breakpoint) == 1 &&
              static_cast<int>(TargetStop::Why::WatchRead)  == 2 &&
              static_cast<int>(TargetStop::Why::WatchWrite) == 3 &&
              static_cast<int>(TargetStop::Why::Other)      == 4 &&
              static_cast<int>(TargetStop::Why::Temporary)  == 5,
              "TargetStop::Why moved: the set is ordered");

// The two constructors are explicit and distinct: a facade is local or it is not,
// and neither converts implicitly from its machine.
static_assert(std::is_constructible<Debugger, Emulator&>::value &&
              std::is_constructible<Debugger, Target&>::value, "");
static_assert(!std::is_convertible<Emulator&, Debugger>::value &&
              !std::is_convertible<Target&, Debugger>::value, "");

}  // namespace
}  // namespace dbg
}  // namespace jnext
