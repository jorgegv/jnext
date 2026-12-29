#include "core/program_archive.h"

#include "core/esxdos_hostfs.h"
#include "core/host_path.h"
#include "core/sdcard_provisioner.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <unordered_set>

namespace fs = std::filesystem;

namespace program_archive {

namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string ext_of(const std::string& path) {
    const auto dot = path.rfind('.');
    return dot == std::string::npos ? std::string() : lower(path.substr(dot));
}

/// Last component, splitting on both separators.
std::string base_of(const std::string& name) {
    const auto p = name.find_last_of("/\\");
    return p == std::string::npos ? name : name.substr(p + 1);
}

std::string stem_of(const std::string& name) {
    const std::string b = base_of(name);
    const auto dot = b.rfind('.');
    return lower(dot == std::string::npos ? b : b.substr(0, dot));
}

/// APPNOTE 4.4.17: no drive, no leading slash, no `..`; both separators.
bool unsafe_name(const std::string& n) {
    if (n.empty() || n[0] == '/' || n[0] == '\\') return true;
    if (n.size() >= 2 && n[1] == ':' &&
        std::isalpha(static_cast<unsigned char>(n[0]))) return true;
    size_t start = 0;
    while (start <= n.size()) {
        size_t end = n.find_first_of("/\\", start);
        if (end == std::string::npos) end = n.size();
        if (n.compare(start, end - start, "..") == 0) return true;
        start = end + 1;
    }
    return false;
}

std::string join_names(const std::vector<std::string>& v) {
    std::string s;
    for (size_t i = 0; i < v.size() && i < 20; ++i) s += (i ? ", " : "") + display_name(v[i]);
    if (v.size() > 20) s += " and " + std::to_string(v.size() - 20) + " more";
    return s;
}

/// Path components, splitting on both separators; empty and `.` dropped.
std::vector<std::string> components_of(const std::string& name) {
    std::vector<std::string> v;
    size_t start = 0;
    while (start <= name.size()) {
        size_t end = name.find_first_of("/\\", start);
        if (end == std::string::npos) end = name.size();
        const std::string c = name.substr(start, end - start);
        if (!c.empty() && c != ".") v.push_back(c);
        start = end + 1;
    }
    return v;
}

/// Not loadable content: macOS resource forks.
bool is_junk(const std::string& name) {
    return name.rfind("__MACOSX/", 0) == 0 || base_of(name).rfind("._", 0) == 0;
}

/// True when `c` begins with every component of `dir` and has more (`strict`: at
/// least one more directory level too). Components compare ignoring ASCII case:
/// a folder spelled in two cases in an archive is one folder (see extract_program()).
bool below(const std::vector<std::string>& c, const std::vector<std::string>& dir, bool strict) {
    if (c.size() <= dir.size() + (strict ? 1 : 0)) return false;
    return std::equal(dir.begin(), dir.end(), c.begin(),
                      [](const std::string& a, const std::string& b) { return lower(a) == lower(b); });
}

/// The route that works for a NextBASIC program or a tape that reads its data
/// files: NextZXOS, from the SD card. JNEXT never copies anything onto the card
/// by itself, so this only POINTS at the two ways the user can.
const char* const kSdRoute = "(File > SD Card File Manager, or --sdcard-file-add)";

/// At most 3 names (display_name()), then "and N more": one pass, no search.
std::string few_names(const std::vector<std::string>& v) {
    std::string s;
    for (size_t i = 0; i < v.size() && i < 3; ++i) s += (i ? ", " : "") + display_name(v[i]);
    if (v.size() > 3) s += " and " + std::to_string(v.size() - 3) + " more";
    return s;
}

}  // namespace

bool is_nextbasic_ext(const std::string& path) { return ext_of(path) == ".bas"; }

std::string nextbasic_refusal(const std::string& name) {
    return display_name(name) + " is a NextBASIC program, which only NextZXOS can start; copy its "
           "folder onto the SD card " + kSdRoute + ", then start it from the NextZXOS Browser";
}

bool is_windows_reserved_name(const std::string& base) {
    // A DOS device name is reserved with any extension, any case, and trailing
    // dots or spaces on the stem: CON, PRN, AUX, NUL, COM1-9, LPT1-9.
    std::string stem = base.substr(0, base.find('.'));
    while (!stem.empty() && (stem.back() == ' ')) stem.pop_back();
    stem = lower(stem);
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") return true;
    return stem.size() == 4 && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) &&
           stem[3] >= '1' && stem[3] <= '9';
}

/// One path component made a name this host can hold (see extraction_name()).
static std::string sanitise_component(std::string b) {
    for (auto& c : b) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 || u > 0x7E || std::string("<>:\"|?*").find(c) != std::string::npos) c = '_';
    }
    // Windows 10 refuses to create CON.TAP (the name is the device): the file is
    // ours, so it gets a name it can have, on every OS alike.
    if (is_windows_reserved_name(b)) b = "_" + b;
    return b;
}

std::string extraction_name(const std::string& name) {
    return sanitise_component(base_of(name));
}

std::string display_name(const std::string& name) {
    std::string out;
    auto esc = [&out](unsigned char c) {
        static const char* d = "0123456789ABCDEF";
        out += "\\x";
        out += d[c >> 4];
        out += d[c & 15];
    };
    for (size_t i = 0; i < name.size();) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (c < 0x20 || c == 0x7F) { esc(c); ++i; continue; }
        if (c < 0x80) { out += static_cast<char>(c); ++i; continue; }
        // RFC 3629 well-formed sequence?
        size_t n = (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
        bool ok = n && i + n <= name.size();
        for (size_t k = 1; ok && k < n; ++k) ok = (static_cast<unsigned char>(name[i + k]) & 0xC0) == 0x80;
        if (ok) {
            const unsigned char c1 = static_cast<unsigned char>(name[i + 1]);
            if (c == 0xE0 && c1 < 0xA0) ok = false;                 // overlong
            if (c == 0xED && c1 >= 0xA0) ok = false;               // surrogate
            if (c == 0xF0 && c1 < 0x90) ok = false;                // overlong
            if (c == 0xF4 && c1 >= 0x90) ok = false;               // above U+10FFFF
        }
        if (ok && c == 0xC2 && static_cast<unsigned char>(name[i + 1]) < 0xA0) ok = false;   // C1 control
        if (!ok) { esc(c); ++i; continue; }
        out.append(name, i, n);
        i += n;
    }
    return out;
}

bool is_program_ext(const std::string& path) {
    const std::string e = ext_of(path);
    return e == ".nex" || e == ".jns" || e == ".sna" || e == ".szx" || e == ".z80" ||
           e == ".tap" || e == ".tzx" || e == ".wav" || e == ".rzx" || e == ".dsk";
}

bool is_archive_path(const std::string& path) {
    if (is_program_ext(path) || ext_of(path) == ".pok") return false;
    if (ext_of(path) == ".zip") return true;
    std::ifstream f(path, std::ios::binary);
    unsigned char m[4] = {};
    if (!f.read(reinterpret_cast<char*>(m), 4)) return false;
    return m[0] == 'P' && m[1] == 'K' &&
           ((m[2] == 3 && m[3] == 4) || (m[2] == 5 && m[3] == 6));
}

// ---------------------------------------------------------------- ScratchDir

ScratchDir::~ScratchDir() {
    if (proc_.empty()) return;
    std::error_code ec;
    fs::remove_all(proc_, ec);
}

std::string ScratchDir::new_slot(std::string& why) {
    std::error_code ec;
    if (proc_.empty()) {
        fs::create_directories(root_, ec);
        if (ec) { why = "cannot create " + root_ + ": " + ec.message(); return {}; }
        // Leftovers of a crash or SIGKILL. 7 days, not 1: another instance's
        // long session must never be swept.
        const auto cutoff = fs::file_time_type::clock::now() - age_;
        for (fs::directory_iterator it(root_, ec), endit; !ec && it != endit; it.increment(ec)) {
            std::error_code e2;
            if (it->is_directory(e2) && fs::last_write_time(it->path(), e2) < cutoff && !e2)
                fs::remove_all(it->path(), e2);
        }
        ec.clear();
        std::random_device rd;
        std::mt19937_64 g((static_cast<uint64_t>(rd()) << 32) ^ rd());
        char hex[17];
        snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(g()));
        const std::string dir = root_ + "/" + hex;
        fs::create_directories(dir, ec);
        if (ec) { why = "cannot create " + dir + ": " + ec.message(); return {}; }
        proc_ = dir;
    }
    const std::string slot = proc_ + "/" + std::to_string(next_++);
    fs::create_directories(slot, ec);
    if (ec) { why = "cannot create " + slot + ": " + ec.message(); return {}; }
    return slot;
}

ScratchDir& process_scratch() {
    static ScratchDir s(sdcard::default_state_dir() + "/archive-load");
    return s;
}

// ------------------------------------------------------------- ProgramArchive

namespace {

struct Provenance { std::string archive, member; };
std::mutex                         g_prov_mutex;
std::map<std::string, Provenance>& provenance() {
    static std::map<std::string, Provenance> m;   // function-local: destroyed after use
    return m;
}

struct DataSlot { std::string slot, archive; };
std::vector<DataSlot>& data_slots() {
    static std::vector<DataSlot> v;
    return v;
}

}  // namespace

bool in_archive_directory(const std::string& path, std::string& archive) {
    const fs::path p = fs::u8path(jnext::absolute_host_path(path));
    std::lock_guard<std::mutex> lock(g_prov_mutex);
    for (const auto& d : data_slots()) {
        const fs::path rel = p.lexically_relative(fs::u8path(d.slot));
        if (rel.empty() || rel == "." || *rel.begin() == "..") continue;
        archive = d.archive;
        return true;
    }
    return false;
}

bool extracted_from(const std::string& path, std::string& archive, std::string& member) {
    const std::string key = jnext::absolute_host_path(path);
    std::lock_guard<std::mutex> lock(g_prov_mutex);
    const auto it = provenance().find(key);
    if (it == provenance().end()) return false;
    archive = it->second.archive;
    member = it->second.member;
    return true;
}

bool ProgramArchive::open(const std::string& path, std::string& why, uint64_t max_archive) {
    programs_.clear();
    basic_.clear();
    data_.clear();
    path_.clear();
    std::error_code ec;
    const uintmax_t sz = fs::file_size(path, ec);
    if (ec) { why = "cannot be read (" + ec.message() + ")"; return false; }
    if (sz > max_archive) {
        why = "is " + std::to_string(sz) + " bytes, over the " +
              std::to_string(max_archive) + "-byte limit";
        return false;
    }
    std::ifstream f(path, std::ios::binary);
    data_.resize(static_cast<size_t>(sz));
    if (!f.read(reinterpret_cast<char*>(data_.data()), static_cast<std::streamsize>(sz)) && sz) {
        data_.clear();
        why = "cannot be read";
        return false;
    }
    if (!reader_.open(data_.data(), data_.size(), why)) { data_.clear(); return false; }
    path_ = jnext::absolute_host_path(path);

    std::unordered_set<std::string> seen;   // linear, not a find() per member
    for (const auto& e : reader_.entries()) {
        if (e.is_directory()) continue;
        const std::string b = base_of(e.name);
        if (e.name.rfind("__MACOSX/", 0) == 0 || b.rfind("._", 0) == 0) continue;
        if (is_nextbasic_ext(b)) basic_.push_back(e.name);
        if (!is_program_ext(b)) continue;
        if (!seen.insert(e.name).second) {
            why = "holds two members named " + display_name(e.name);
            programs_.clear();
            data_.clear();
            return false;
        }
        programs_.push_back(e.name);
    }
    return true;
}

std::vector<std::string> ProgramArchive::member_names() const {
    std::vector<std::string> v;
    for (const auto& e : reader_.entries())
        if (!e.is_directory()) v.push_back(e.name);
    return v;
}

std::string ProgramArchive::no_program_why() const {
    if (!basic_.empty()) {
        const bool one = basic_.size() == 1;
        return std::string("holds ") +
               (one ? "the NextBASIC program " : std::to_string(basic_.size()) + " NextBASIC programs: ") +
               few_names(basic_) + ", which only NextZXOS can start; copy " +
               (one ? "its" : "their") + " folder" + (one ? "" : "s") + " onto the SD card " + kSdRoute +
               ", then start " + (one ? "it" : "one") + " from the NextZXOS Browser";
    }
    const auto n = member_names();
    return "holds no program JNEXT loads (.nex, .jns, .sna, .szx, .z80, .tap, .tzx, .wav, .rzx); it holds: " +
           (n.empty() ? std::string("nothing") : join_names(n));
}

std::string ProgramArchive::several_why() const {
    return "holds " + std::to_string(programs_.size()) + " programs: " +
           join_names(programs_) + "; unzip it and load the one you want";
}

const jnext::zip::InterchangeEntry* ProgramArchive::find(const std::string& member) const {
    for (const auto& e : reader_.entries())
        if (e.name == member && !e.is_directory()) return &e;
    return nullptr;
}

bool ProgramArchive::read_member(const std::string& member, std::vector<uint8_t>& out,
                                 std::string& why) const {
    out.clear();
    if (unsafe_name(member)) {
        why = display_name(member) + " has an unsafe path (absolute or with ..)";
        return false;
    }
    const auto* e = find(member);
    if (!e) { why = display_name(member) + " is not in the archive"; return false; }
    std::string r;
    if (!reader_.read(*e, out, r)) { why = display_name(member) + " " + r; return false; }
    return true;
}

uint64_t ProgramArchive::member_size(const std::string& member) const {
    const auto* e = find(member);
    return e ? e->uncomp_size : 0;
}

bool ProgramArchive::extract(const std::string& member, ScratchDir& scratch,
                             std::string& out_path, std::string& why) const {
    out_path.clear();
    std::vector<uint8_t> bytes;
    if (!read_member(member, bytes, why)) return false;
    const std::string slot = scratch.new_slot(why);
    if (slot.empty()) return false;
    const std::string dest = slot + "/" + extraction_name(member);
    const std::string part = slot + "/.part";
    {
        std::ofstream o(part, std::ios::binary | std::ios::trunc);
        if (!o.write(reinterpret_cast<const char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size())) && !bytes.empty()) {
            why = display_name(member) + " could not be written to " + slot;
            return false;
        }
    }
    std::error_code ec;
    fs::rename(part, dest, ec);
    if (ec) { why = display_name(member) + " could not be written to " + slot + ": " + ec.message(); return false; }
    out_path = fs::absolute(dest, ec).string();
    if (!path_.empty()) {
        std::lock_guard<std::mutex> lock(g_prov_mutex);
        provenance()[jnext::absolute_host_path(out_path)] = {path_, member};
    }
    return true;
}

bool ProgramArchive::choose(std::string& member, std::string& why) const {
    member.clear();
    if (programs_.empty()) { why = no_program_why(); return false; }
    if (programs_.size() == 1) { member = programs_[0]; return true; }
    const std::string* nex = nullptr;
    for (const auto& p : programs_) {
        if (ext_of(base_of(p)) != ".nex") continue;
        if (nex) { nex = nullptr; break; }   // two NEX: ambiguous
        nex = &p;
    }
    if (nex) {
        auto dir = components_of(*nex);
        dir.pop_back();
        bool data_only = true;
        for (const auto& p : programs_)
            if (&p != nex && !below(components_of(p), dir, true)) data_only = false;
        if (data_only) { member = *nex; return true; }
    }
    why = several_why();
    return false;
}

bool ProgramArchive::has_data_files(const std::string& member) const {
    if (ext_of(base_of(member)) != ".nex") return false;
    auto dir = components_of(member);
    if (dir.empty()) return false;
    dir.pop_back();
    for (const auto& e : reader_.entries()) {
        if (e.is_directory() || is_junk(e.name) || e.name == member) continue;
        if (below(components_of(e.name), dir, false)) return true;
    }
    return false;
}

std::string ProgramArchive::companion_notice(const std::string& member) const {
    const std::string e = ext_of(base_of(member));
    if (e != ".tap" && e != ".tzx" && e != ".wav") return {};
    auto dir = components_of(member);
    if (dir.empty()) return {};
    dir.pop_back();
    std::vector<std::string> others;
    size_t count = 0;
    for (const auto& en : reader_.entries()) {
        if (en.is_directory() || is_junk(en.name) || en.name == member) continue;
        if (!dir.empty() && !below(components_of(en.name), dir, false)) continue;
        ++count;
        if (others.size() < 3) others.push_back(en.name);   // names the first 3, counts the rest
    }
    if (!count) return {};
    std::string names;
    for (size_t i = 0; i < others.size(); ++i) names += (i ? ", " : "") + display_name(others[i]);
    if (count > others.size()) names += " and " + std::to_string(count - others.size()) + " more";
    return "loaded " + display_name(member) + " alone; the archive holds " + std::to_string(count) +
           " other file" + (count == 1 ? "" : "s") + " beside it (" + names +
           "). If the program reads them, copy its folder onto the SD card " + kSdRoute +
           " and start the tape from the NextZXOS Browser";
}

bool ProgramArchive::extract_program(const std::string& member, ScratchDir& scratch,
                                     std::string& out_path, std::string& why,
                                     uint64_t max_total) const {
    out_path.clear();
    if (!has_data_files(member)) return extract(member, scratch, out_path, why);

    // Every name of the whole archive: one unsafe member refuses the load
    // before anything is written.
    for (const auto& e : reader_.entries())
        if (unsafe_name(e.name)) {
            why = display_name(e.name) + " has an unsafe path (absolute or with ..)";
            return false;
        }

    auto dir = components_of(member);
    dir.pop_back();
    struct Item { const jnext::zip::InterchangeEntry* e; std::string rel; };
    std::vector<Item> files;
    std::vector<std::string> dirs;                              // relative, '/'-joined
    std::map<std::string, std::string> file_by_lower, dir_origin_by_lower;
    uint64_t total = 0;
    auto lower_rel = [](const std::string& r) { return lower(r); };
    // A directory spelled in two cases is ONE directory, written under the spelling seen first, so the
    // same archive extracts alike on a case-sensitive and a case-insensitive host. Registers every
    // prefix of `dpath` and returns it with each component in its first-seen spelling.
    std::map<std::string, std::string> canon_of;                // lower path -> first-seen path
    auto canon_dir = [&](const std::string& dpath, const std::string& origin) {
        std::string cur, curl;
        size_t i = 0;
        while (!dpath.empty() && i <= dpath.size()) {
            size_t j = dpath.find('/', i);
            if (j == std::string::npos) j = dpath.size();
            const std::string c = dpath.substr(i, j - i);
            curl += "/" + lower(c);
            const auto it = canon_of.find(curl);
            if (it != canon_of.end()) {
                cur = it->second;
            } else {
                cur += (cur.empty() ? "" : "/") + c;
                canon_of[curl] = cur;
                dir_origin_by_lower.emplace(lower(cur), origin);
                dirs.push_back(cur);
            }
            i = j + 1;
        }
        return cur;
    };
    for (const auto& e : reader_.entries()) {
        if (is_junk(e.name)) continue;
        const auto comps = components_of(e.name);
        if (!below(comps, dir, false)) continue;                 // outside, or the directory itself
        std::string rel;
        for (size_t i = dir.size(); i < comps.size(); ++i) {
            const std::string& c = comps[i];
            if (c.back() == '.' || c.back() == ' ') {
                why = display_name(e.name) + " has a name ending in a dot or a space";
                return false;
            }
            rel += (rel.empty() ? "" : "/") + sanitise_component(c);
        }
        if (rel.size() > EsxdosHostFs::kMaxPath) {
            why = display_name(e.name) + " has a path of " + std::to_string(rel.size()) +
                  " bytes, over the " + std::to_string(EsxdosHostFs::kMaxPath) + "-byte limit";
            return false;
        }
        // Parent directories of this member (first-seen spelling), then the member itself.
        const size_t last = e.is_directory() ? std::string::npos : rel.rfind('/');
        const std::string dpath = e.is_directory() ? rel : (last == std::string::npos ? "" : rel.substr(0, last));
        const std::string cdir = canon_dir(dpath, e.name);
        if (!e.is_directory()) rel = (cdir.empty() ? "" : cdir + "/") + rel.substr(last == std::string::npos ? 0 : last + 1);
        if (e.is_directory()) continue;
        const auto ins = file_by_lower.emplace(lower_rel(rel), e.name);
        if (!ins.second) {
            why = display_name(ins.first->second) + " and " + display_name(e.name) +
                  " have the same path ignoring case";
            return false;
        }
        total += e.uncomp_size;
        files.push_back({&e, rel});
    }
    for (const auto& f : files) {
        const auto it = dir_origin_by_lower.find(lower_rel(f.rel));
        if (it != dir_origin_by_lower.end()) {
            why = display_name(file_by_lower[lower_rel(f.rel)]) + " is a file and " +
                  display_name(it->second) + " is inside a directory of that name";
            return false;
        }
    }
    if (total > max_total) {
        std::string d;
        for (const auto& c : dir) d += (d.empty() ? "" : "/") + c;
        why = "the files of " + (d.empty() ? std::string("the archive's top level") : display_name(d)) +
              " are " + std::to_string(total) + " bytes, over the " +
              std::to_string(max_total) + "-byte limit";
        return false;
    }

    const std::string slot = scratch.new_slot(why);
    if (slot.empty()) return false;
    auto fail = [&](std::string w) {
        std::error_code ec;
        fs::remove_all(fs::u8path(slot), ec);
        why = std::move(w);
        return false;
    };
    std::error_code ec;
    for (const auto& d : dirs) {
        fs::create_directories(fs::u8path(slot + "/" + d), ec);
        if (ec) return fail(display_name(member) + " could not be extracted to " + slot + ": " + ec.message());
    }
    for (const auto& f : files) {
        std::vector<uint8_t> bytes;
        std::string r;
        if (!reader_.read(*f.e, bytes, r)) return fail(display_name(f.e->name) + " " + r);
        const std::string dest = slot + "/" + f.rel;
        std::ofstream o(fs::u8path(dest), std::ios::binary | std::ios::trunc);
        if (!o.write(reinterpret_cast<const char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size())) && !bytes.empty())
            return fail(display_name(f.e->name) + " could not be written to " + slot);
        o.close();
        if (!o) return fail(display_name(f.e->name) + " could not be written to " + slot);
    }
    out_path = fs::absolute(fs::u8path(slot + "/" + extraction_name(member)), ec).string();
    if (!path_.empty()) {
        std::lock_guard<std::mutex> lock(g_prov_mutex);
        provenance()[jnext::absolute_host_path(out_path)] = {path_, member};
        data_slots().push_back({jnext::absolute_host_path(slot), path_});
    }
    return true;
}

std::string ProgramArchive::matching_pok(const std::string& program) const {
    std::vector<std::string> poks;
    for (const auto& n : member_names())
        if (ext_of(base_of(n)) == ".pok") poks.push_back(n);
    const std::string st = stem_of(program);
    for (const auto& n : poks)
        if (stem_of(n) == st) return n;
    return poks.size() == 1 ? poks[0] : std::string();
}

bool extract_single_program(const std::string& archive, std::string& out_path,
                            std::string& why, std::string* member, std::string* notice) {
    ProgramArchive a;
    if (!a.open(archive, why)) return false;
    std::string chosen;
    if (!a.choose(chosen, why)) return false;
    if (member) *member = chosen;
    if (notice) *notice = a.companion_notice(chosen);
    return a.extract_program(chosen, out_path, why);
}

bool extract_single_sd_image(const std::string& archive, std::string& out_path,
                             std::string& why, std::string* member) {
    ProgramArchive a;
    if (!a.open(archive, why)) return false;
    std::vector<std::string> imgs;
    for (const auto& n : a.member_names()) {
        const std::string b = base_of(n);
        if (n.rfind("__MACOSX/", 0) == 0 || b.rfind("._", 0) == 0) continue;
        if (sdcard::has_image_extension(b)) imgs.push_back(n);
    }
    if (imgs.empty()) {
        const auto n = a.member_names();
        why = "holds no SD card image (.img or .mmc); it holds: " +
              (n.empty() ? std::string("nothing") : join_names(n));
        return false;
    }
    if (imgs.size() > 1) {
        why = "holds " + std::to_string(imgs.size()) + " SD card images: " +
              join_names(imgs);
        return false;
    }
    if (member) *member = imgs[0];
    return a.extract(imgs[0], out_path, why);
}

}  // namespace program_archive
