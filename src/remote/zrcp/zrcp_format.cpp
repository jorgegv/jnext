#include "remote/zrcp/zrcp_format.h"

#include <cstdio>

namespace jnext {
namespace remote {
namespace zrcp {

std::string flags_string(std::uint8_t f) {
    static const char kNames[] = "SZ5H3PNC";
    std::string out(8, '-');
    for (int i = 0; i < 8; ++i)
        if (f & (0x80 >> i)) out[static_cast<std::size_t>(i)] = kNames[i];
    return out;
}

std::uint16_t mmu_value(const jnext::dbg::SlotInfo& slot, int index) {
    if (!slot.is_rom) return slot.effective_page;
    // A ROM slot's `effective_page` is the un-shifted ROM page (0..7 on the
    // Next: image k is pages 2k and 2k+1), so the image is the page >> 1.
    const unsigned rom_bank = static_cast<unsigned>(slot.effective_page) >> 1;
    return static_cast<std::uint16_t>(0x8000u | ((rom_bank & 1u) << 1) |
                                      (static_cast<unsigned>(index) & 1u));
}

/// 16 K segment `seg` (0..3) of a legacy machine as ZEsarUX's mem128.c records
/// it: ROM image or RAM bank, from the segment's first 8 K slot.
static std::uint16_t legacy_segment(const std::array<jnext::dbg::SlotInfo, 8>& slots, int seg) {
    const auto& s = slots[static_cast<std::size_t>(seg * 2)];
    const unsigned v = static_cast<unsigned>(s.effective_page) >> 1;
    return static_cast<std::uint16_t>(s.is_rom ? 0x8000u + v : v);
}

std::string mmu_field_legacy(const std::array<jnext::dbg::SlotInfo, 8>& slots) {
    char buf[8];
    std::string out;
    for (int seg = 0; seg < 4; ++seg) {
        std::snprintf(buf, sizeof(buf), "%04x", legacy_segment(slots, seg));
        out += buf;
    }
    return out + "0000000000000000";
}

std::uint16_t mapped_page(const std::array<jnext::dbg::SlotInfo, 8>& slots, int i,
                          MachineType type) {
    if (i < 0 || i > 7) return 0;
    if (type == MachineType::ZXN_ISSUE2) return mmu_value(slots[static_cast<std::size_t>(i)], i);
    return i < 4 ? legacy_segment(slots, i) : 0;
}

std::string register_line(const Z80Registers& r,
                          const std::array<jnext::dbg::SlotInfo, 8>& slots, MachineType type) {
    // ZEsarUX's print_registers() format string (debug.c), field for field.
    char buf[320];
    std::snprintf(buf, sizeof(buf),
                  "PC=%04x SP=%04x AF=%04x BC=%04x HL=%04x DE=%04x IX=%04x IY=%04x "
                  "AF'=%04x BC'=%04x HL'=%04x DE'=%04x I=%02x R=%02x  "
                  "F=%s F'=%s MEMPTR=%04x IM%u IFF%c%c VPS: 0 MMU=",
                  r.PC, r.SP, r.AF, r.BC, r.HL, r.DE, r.IX, r.IY, r.AF2, r.BC2, r.HL2, r.DE2,
                  r.I, r.R, flags_string(static_cast<std::uint8_t>(r.AF & 0xFF)).c_str(),
                  flags_string(static_cast<std::uint8_t>(r.AF2 & 0xFF)).c_str(), r.MEMPTR,
                  static_cast<unsigned>(r.IM), r.IFF1 ? '1' : '-', r.IFF2 ? '2' : '-');
    std::string out = buf;
    if (type != MachineType::ZXN_ISSUE2) return out + mmu_field_legacy(slots);
    for (int i = 0; i < 8; ++i) {
        std::snprintf(buf, sizeof(buf), "%04x", mmu_value(slots[static_cast<std::size_t>(i)], i));
        out += buf;
    }
    return out;
}

std::string history_line(const ::TraceEntry& e, const std::array<std::uint16_t, 8>& mmu) {
    char buf[320];
    std::snprintf(buf, sizeof(buf),
                  "PC=%04x SP=%04x AF=%04x BC=%04x HL=%04x DE=%04x IX=%04x IY=%04x "
                  "AF'=%04x BC'=%04x HL'=%04x DE'=%04x I=%02x R=%02x IM%u IFF%c%c "
                  "(PC)=%02x%02x%02x%02x (SP)=%04x "
                  "MMU=%04x%04x%04x%04x%04x%04x%04x%04x ",
                  e.pc, e.sp, e.af, e.bc, e.hl, e.de, e.ix, e.iy, e.af2, e.bc2, e.hl2, e.de2,
                  e.i, e.r, static_cast<unsigned>(e.im), e.iff1 ? '1' : '-', e.iff2 ? '2' : '-',
                  e.opcode_bytes[0], e.opcode_bytes[1], e.opcode_bytes[2], e.opcode_bytes[3],
                  e.sp_word, mmu[0], mmu[1], mmu[2], mmu[3], mmu[4], mmu[5], mmu[6], mmu[7]);
    return buf;
}

std::vector<std::string> split_quoted_args(const std::string& text) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t start = at;
        bool in_quotes = false, quoted = false, escaped = false;
        while (at < text.size() && (text[at] != ' ' || in_quotes)) {
            if (text[at] == '"' && !escaped) {
                in_quotes = !in_quotes;
                quoted    = true;
            }
            escaped = text[at] == '\\';
            ++at;
        }
        std::string arg = text.substr(start, at - start);
        if (quoted && !arg.empty()) {
            arg.erase(0, 1);
            if (!arg.empty()) arg.pop_back();
        }
        out.push_back(arg);
        if (at < text.size()) ++at;  // the separating space
    }
    return out;
}

std::string strip_dollar(const std::string& mnemonic) {
    std::string out;
    out.reserve(mnemonic.size());
    for (char c : mnemonic)
        if (c != '$') out.push_back(c);
    return out;
}

std::string disasm_line(std::uint16_t addr, const std::string& mnemonic) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "  %04X ", addr);
    return buf + strip_dollar(mnemonic);
}

std::string hexdump(std::uint16_t addr, const std::uint8_t* bytes, std::size_t n) {
    // remote_hexdump() (remote.c): the address as ZEsarUX's memory-zone printer
    // spells a 64 KB zone (six columns, four digits), then the bytes, a short
    // last line padded to the ASCII column, and the printable ASCII.
    std::string out;
    char        buf[16];
    for (std::size_t off = 0; off < n; off += 16) {
        std::snprintf(buf, sizeof(buf), "  %04XH ", static_cast<unsigned>((addr + off) & 0xFFFF));
        out += buf;
        const std::size_t len = n - off < 16 ? n - off : 16;
        for (std::size_t i = 0; i < len; ++i) {
            std::snprintf(buf, sizeof(buf), "%02X ", bytes[off + i]);
            out += buf;
        }
        for (std::size_t i = len; i < 16; ++i) out += "   ";
        out += " |";
        for (std::size_t i = 0; i < len; ++i) {
            const unsigned char c = bytes[off + i];
            out.push_back(c < 32 || c > 126 ? '.' : static_cast<char>(c));
        }
        out += "|\n";
    }
    return out;
}

std::uint32_t crc32_ieee(const std::uint8_t* bytes, std::size_t n) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= bytes[i];
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}

namespace {

/// ZEsarUX's name for what a Next slot's CPU reads now (GH #360, debug.c:7114-7130,
/// :7240-7256, :7915-7946; machines/tbblue.c:3171-3179). The values come from the
/// slot's identity (`SlotInfo::now`), the spellings from ZEsarUX: `O<n>` is the 8 KB
/// ROM page 2*image + half, `A<n>` a RAM page, `SR<n>` config mode's SRAM bank (the
/// full NR 0x04, not ZEsarUX's `& 31`), `RO` the boot ROM, `DIV` DivMMC (also over a
/// RAM-mapped slot, as the VHDL has it). The overlays ZEsarUX has no spelling for
/// (Multiface, Layer 2, alt ROM, floating) print what the slot's own mapping is.
struct SlotName { std::string shortname, longname; };

SlotName next_slot_name(const jnext::dbg::SlotInfo& s, int slot) {
    using K = jnext::dbg::MemSpace::Kind;
    auto rom_page = [](unsigned n) {
        return SlotName{"O" + std::to_string(n), "ROM " + std::to_string(n)};
    };
    auto ram_page = [](unsigned n) {
        return SlotName{"A" + std::to_string(n), "RAM " + std::to_string(n)};
    };
    switch (s.now.kind) {
        case K::BootRom:   return {"RO", "ROM"};
        case K::Rom:       return rom_page(2u * s.now.index + (static_cast<unsigned>(slot) & 1u));
        case K::Config:    return {"SR" + std::to_string(s.now.index),
                                   "SRAM " + std::to_string(s.now.index)};
        case K::DivMmcRom:
        case K::DivMmcRam: return {"DIV", "Diviface"};
        case K::Page:      return ram_page(s.now.index);
        case K::Cpu:
        case K::MultifaceRom:
        case K::MultifaceRam:
        case K::Layer2:
        case K::AltRom:
        case K::Floating:
        case K::Sram:      break;   // never a slot identity
    }
    // The slot's own mapping: a ROM image, or the page NR 0x50+slot names.
    if (s.is_rom) return rom_page(s.effective_page);
    return ram_page(s.space.kind == K::Page ? s.nr_page : s.effective_page);
}

}  // namespace

std::string memory_pages(const std::array<jnext::dbg::SlotInfo, 8>& slots, bool verbose,
                         MachineType type) {
    std::string out;
    char        buf[160];
    if (type != MachineType::ZXN_ISSUE2) {
        // ZEsarUX's 48K default is two fixed segments; 128K / +3 are four 16 K
        // ones named from mem128.c's map (debug.c, the RO%X / RA%X branch).
        struct Seg { std::string shortname, longname; unsigned start, end; };
        std::vector<Seg> segs;
        if (type == MachineType::ZX48K) {
            segs.push_back({"ROM", "System ROM", 0x0000, 0x3FFF});
            segs.push_back({"RAM", "System RAM", 0x4000, 0xFFFF});
        } else {
            for (int seg = 0; seg < 4; ++seg) {
                const std::uint16_t v = legacy_segment(slots, seg);
                char sn[16], ln[32];
                std::snprintf(sn, sizeof(sn), (v & 0x8000) ? "RO%X" : "RA%X", v & 0x7FFFu);
                std::snprintf(ln, sizeof(ln), (v & 0x8000) ? "ROM %X" : "RAM %X", v & 0x7FFFu);
                segs.push_back({sn, ln, seg * 0x4000u, seg * 0x4000u + 0x3FFF});
            }
        }
        // DivMMC paged in: segment 0 is "Diviface" (debug.c:7932-7936; a non-TBBlue machine
        // pages the whole 16 K).
        using K = jnext::dbg::MemSpace::Kind;
        const K nk = slots[0].now.kind;
        if (nk == K::DivMmcRom || nk == K::DivMmcRam) {
            segs[0].shortname = "DIV";
            segs[0].longname  = "Diviface";
        }
        for (std::size_t i = 0; i < segs.size(); ++i) {
            if (!verbose) {
                out += segs[i].shortname + " ";
                continue;
            }
            std::snprintf(buf, sizeof(buf),
                          "Segment %d\nLong name: %s\nShort name: %s\nStart: %XH\nEnd: %XH\n\n",
                          static_cast<int>(i) + 1, segs[i].longname.c_str(),
                          segs[i].shortname.c_str(), segs[i].start, segs[i].end);
            out += buf;
        }
        return out;
    }
    for (int i = 0; i < 8; ++i) {
        const auto& s = slots[static_cast<std::size_t>(i)];
        const SlotName    name      = next_slot_name(s, i);
        const std::string shortname = name.shortname;
        if (!verbose) {
            out += shortname + " ";
            continue;
        }
        const std::string longname = name.longname;
        std::snprintf(buf, sizeof(buf),
                      "Segment %d\nLong name: %s\nShort name: %s\nStart: %XH\nEnd: %XH\n\n",
                      i + 1, longname.c_str(), shortname.c_str(), i * 0x2000,
                      i * 0x2000 + 0x1FFF);
        out += buf;
    }
    return out;
}

std::string machine_name(MachineType type) {
    switch (type) {
        case MachineType::ZXN_ISSUE2: return "ZX Spectrum Next";
        case MachineType::ZX48K:      return "ZX Spectrum 48k";
        case MachineType::ZX128K:     return "ZX Spectrum 128k";
        case MachineType::ZX_PLUS3:   return "ZX Spectrum +3";
        case MachineType::PENTAGON:   return "Pentagon";
    }
    return "ZX Spectrum Next";
}

bool parse_number(const std::string& tok, std::uint32_t& out) {
    if (tok.empty()) return false;
    const char last = tok.back();
    const bool hex  = last == 'H' || last == 'h';
    const std::size_t digits = hex ? tok.size() - 1 : tok.size();
    if (digits == 0) return false;
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < digits; ++i) {
        const char c = tok[i];
        unsigned   d;
        if (c >= '0' && c <= '9')
            d = static_cast<unsigned>(c - '0');
        else if (hex && c >= 'a' && c <= 'f')
            d = static_cast<unsigned>(c - 'a' + 10);
        else if (hex && c >= 'A' && c <= 'F')
            d = static_cast<unsigned>(c - 'A' + 10);
        else
            return false;
        v = v * (hex ? 16u : 10u) + d;
        if (v > 0xFFFFFFFFull) return false;
    }
    out = static_cast<std::uint32_t>(v);
    return true;
}

namespace {
std::string pct(const std::string& raw, bool (*escape)(unsigned char)) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (char ch : raw) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (escape(c)) {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        } else {
            out.push_back(ch);
        }
    }
    return out;
}
}  // namespace

std::string encode_arg(const std::string& raw) {
    return pct(raw, [](unsigned char c) { return c < 0x21 || c == 0x7F || c == '%'; });
}

std::string encode_text(const std::string& raw) {
    return pct(raw, [](unsigned char c) { return c < 0x20 || c == 0x7F || c == '%'; });
}

bool decode_arg(const std::string& enc, std::string& out) {
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string r;
    for (std::size_t i = 0; i < enc.size(); ++i) {
        if (enc[i] != '%') { r.push_back(enc[i]); continue; }
        if (i + 2 >= enc.size()) return false;
        const int hi = nib(enc[i + 1]), lo = nib(enc[i + 2]);
        if (hi < 0 || lo < 0) return false;
        r.push_back(static_cast<char>(hi * 16 + lo));
        i += 2;
    }
    out = std::move(r);
    return true;
}

std::string help_summary(const std::string& help) {
    std::size_t end = 0;
    while ((end = help.find('.', end)) != std::string::npos && end + 1 < help.size() && help[end + 1] != ' ') ++end;
    return help.substr(0, end);   // npos: the whole text
}

std::vector<std::string> split_args(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        if (c == ' ' || c == '\t') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

}  // namespace zrcp
}  // namespace remote
}  // namespace jnext
