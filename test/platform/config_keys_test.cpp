// config_keys test (GH #417): the one table of jnext.conf keys
// (src/platform/config_keys.h) and its setter parse_assignment(), plus
// dbgkeys::apply_overrides(), the debugger-key half of `--set`.
//
// No VHDL oracle: a host configuration file, not emulated hardware. The
// contract is jnext.conf as AppConfig::load()/save() read and write it
// (app_config_test AC-94..96 hold the table to that, on the real file) and the
// existing parsers a key's value already goes through (EspHostPolicy::add,
// normalize_joy_device_id, dbgkeys::parse_combo, ...).
//
// Standalone runner, no GoogleTest, no Qt: the table is Qt-free so the SDL-only
// and headless builds can use it.

#include "platform/config_keys.h"

#include "core/cli_options.h"
#include "core/emulator_config.h"
#include "core/float_parse.h"
#include "debug/debug_keymap.h"
#include "debug/source_search.h"
#include "input/joy_source.h"

#include <cstdio>
#include <locale>
#include <set>
#include <string>
#include <vector>
#include "../row_id.h"

namespace {

int g_pass = 0, g_fail = 0, g_total = 0;

void check(const char* id, const char* desc, bool cond, const std::string& detail = {}) {
    report_row_id(id);
    ++g_total;
    if (cond) { ++g_pass; std::printf("PASS %-8s %s\n", id, desc); }
    else {
        ++g_fail;
        std::printf("FAIL %-8s %s", id, desc);
        if (!detail.empty()) std::printf(" [%s]", detail.c_str());
        std::printf("\n");
    }
}

using config_keys::KEYS;
using config_keys::Key;
using config_keys::KeyId;
using config_keys::Type;

std::string full_name(const Key& k) { return std::string(k.section) + "." + k.name; }
bool is_family(const Key& k) { return k.id == KeyId::DebuggerKey; }

bool matches_ident(const std::string& s) {
    if (s.empty() || !(s[0] >= 'a' && s[0] <= 'z')) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

// Parse `arg`; on success return the canonical text, else "<refused>" and `why`.
std::string canon(const std::string& arg, std::string* why_out = nullptr) {
    config_keys::Assignment a;
    std::string why;
    const bool ok = config_keys::parse_assignment(arg.c_str(), a, why);
    if (why_out) *why_out = why;
    return ok ? a.text : std::string("<refused>");
}

std::string upper(std::string s) {
    for (char& c : s) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    return s;
}

const Key* key_of(KeyId id) { return &config_keys::info(id); }

} // namespace

int main() {
    // SETK-01
    {
        std::set<std::string> seen;
        bool dup = false, bad_name = false;
        for (const Key& k : KEYS) {
            if (!seen.insert(full_name(k)).second) dup = true;
            if (!matches_ident(k.section)) bad_name = true;
            if (!is_family(k) && !matches_ident(k.name)) bad_name = true;
        }
        check("SETK-01", "no duplicate (section, name); every section and key matches [a-z][a-z0-9_]*",
              !dup && !bad_name && seen.size() == config_keys::KEY_COUNT);
    }

    // SETK-02
    {
        std::string bad;
        for (const Key& k : KEYS) {
            if (k.not_setting) {
                if (!*k.not_setting || k.flag) bad += full_name(k) + " (not-setting needs a reason and no flag) ";
            } else {
                if (!k.help || !*k.help || !k.values || !*k.values || k.frontends == 0)
                    bad += full_name(k) + " (help, values and frontends needed) ";
            }
        }
        check("SETK-02", "a settable key has help, a values metavar and frontends; a not-setting key has a reason and no flag",
              bad.empty(), bad);
    }

    // SETK-03
    {
        std::set<std::string> got;
        for (const Key& k : KEYS) if (k.not_setting) got.insert(full_name(k));
        const std::set<std::string> want = {"config.version", "recent.files", "input.joy1_device_name",
                                            "input.joy2_device_name", "debugger.size", "debugger.position",
                                            "debugger.layout"};
        check("SETK-03", "exactly seven keys are not settings: config.version, recent.files, the two controller names, debugger.size, debugger.position and debugger.layout",
              got == want);
    }

    // SETK-04
    {
        std::string bad;
        for (const Key& k : KEYS) {
            if (!k.flag) continue;
            bool documented = false;
            for (const cli::Option& o : cli::OPTIONS)
                if (std::string(o.name) == k.flag && o.doc == cli::Doc::Documented) documented = true;
            if (!documented) bad += std::string(k.flag) + " ";
        }
        check("SETK-04", "every dedicated flag a key names is a Documented spelling in cli::OPTIONS", bad.empty(), bad);
    }

    // SETK-05
    {
        std::string bad;
        for (const Key& k : KEYS) {
            if (is_family(k)) continue;
            if (config_keys::find(k.section, k.name) != &k) bad += full_name(k) + " ";
        }
        const int n = jnext::dbgkeys::ACTION_COUNT;
        for (int i = 0; i < n; ++i) {
            const char* id = jnext::dbgkeys::action_table()[i].id;
            if (config_keys::find("debugger_keys", id) != key_of(KeyId::DebuggerKey)) bad += std::string("debugger_keys.") + id + " ";
        }
        if (config_keys::find("debugger_keys", "nope") != nullptr) bad += "debugger_keys.nope ";
        if (config_keys::find("debugger_keys", "ACTION") != nullptr) bad += "debugger_keys.ACTION ";
        if (config_keys::find("startup", "nope") != nullptr) bad += "startup.nope ";
        if (config_keys::find("nope", "enabled") != nullptr) bad += "nope.enabled ";
        check("SETK-05", "find() resolves every table key and the 21 debugger action ids, and nothing else",
              bad.empty() && n == 21, bad);
    }

    // SETK-06
    {
        const char* refused[] = {"foo", "=1", ".x=1", "startup=1", "nope.x=1", "startup.nope=1",
                                 "debugger.size=1, 1", "recent.files=a", "debugger_keys.nope=F5"};
        std::string bad;
        for (const char* arg : refused) {
            config_keys::Assignment out;
            out.text = "sentinel";
            std::string why;
            const bool ok = config_keys::parse_assignment(arg, out, why);
            if (ok || why.find(arg) == std::string::npos || out.text != "sentinel" || out.id != KeyId::Count)
                bad += std::string(arg) + " ";
        }
        config_keys::Assignment out;
        std::string why;
        if (config_keys::parse_assignment(nullptr, out, why)) bad += "(null) ";
        check("SETK-06", "malformed, unknown and not-setting assignments are refused, the reason names what was typed, the output is untouched",
              bad.empty(), bad);
    }

    // SETK-07
    {
        std::string bad;
        if (canon("startup.silent=true") != "true") bad += "true ";
        if (canon("startup.silent=false") != "false") bad += "false ";
        if (canon("startup.silent=TRUE") != "true") bad += "TRUE ";
        for (const char* v : {"", "1", "0", "yes", "maybe"})
            if (canon(std::string("startup.silent=") + v) != "<refused>") bad += std::string("accepts '") + v + "' ";
        check("SETK-07", "a Bool is true or false in any case (canonical lower case); 1, 0, yes, maybe and empty are refused",
              bad.empty(), bad);
    }

    // SETK-08
    {
        std::string bad;
        int n = 0;
        for (const Key& k : KEYS) {
            if (k.type != Type::Int || k.not_setting) continue;
            ++n;
            const long lo = static_cast<long>(k.lo), hi = static_cast<long>(k.hi);
            const std::string f = full_name(k) + "=";
            if (canon(f + std::to_string(lo)) != std::to_string(lo)) bad += f + "lo ";
            if (canon(f + std::to_string(hi)) != std::to_string(hi)) bad += f + "hi ";
            if (canon(f + std::to_string(lo - 1)) != "<refused>") bad += f + "lo-1 ";
            if (canon(f + std::to_string(hi + 1)) != "<refused>") bad += f + "hi+1 ";
            for (const char* v : {"x", "1,5", ""})
                if (canon(f + v) != "<refused>") bad += f + "'" + v + "' ";
        }
        check("SETK-08", "for every Int key its own lo and hi are accepted, lo-1, hi+1, x, 1,5 and empty are refused",
              bad.empty() && n == 8, bad + " keys=" + std::to_string(n));
    }

    // SETK-09
    {
        std::string bad;
        if (canon("audio.gain_db=-24") != "-24") bad += "-24 ";
        if (canon("audio.gain_db=24") != "24") bad += "24 ";
        if (canon("audio.gain_db=-1.5") != "-1.5") bad += "-1.5 ";
        // The vocabulary of --audio-gain-db and of the file reader: a leading '+', leading blanks.
        if (canon("audio.gain_db=+3") != "3") bad += "+3 ";
        if (canon("audio.gain_db= 3") != "3") bad += "' 3' ";
        if (canon("audio.gain_db=-0") != "0") bad += "-0 ";
        if (canon("audio.gain_db=+0") != "0") bad += "+0 ";
        for (const char* v : {"+-3", "++3", "+", "3 ", "- 3"})
            if (canon(std::string("audio.gain_db=") + v) != "<refused>") bad += std::string("accepts '") + v + "' ";
        for (const char* v : {"-24.1", "25", "nan", "inf", "x", ""})
            if (canon(std::string("audio.gain_dac_db=") + v) != "<refused>") bad += std::string("accepts '") + v + "' ";
        check("SETK-09", "a Float is a finite number in -24..24 in the text AppConfig writes; out of range, nan, inf and junk are refused",
              bad.empty(), bad);
    }

    // SETK-10
    {
        std::string bad;
        int n = 0;
        for (const Key& k : KEYS) {
            if ((k.type != Type::Word && k.type != Type::Machine) || k.not_setting) continue;
            ++n;
            const std::string f = full_name(k) + "=";
            for (int i = 0;; ++i) {
                const std::string w(config_keys::word_at(k.values, i));
                if (w.empty()) break;
                if (canon(f + upper(w)) != w) bad += f + w + " ";
            }
            if (canon(f + "nonsense") != "<refused>") bad += f + "nonsense ";
        }
        // word_index() is case-insensitive on its own too: AppConfig::load() calls it directly.
        if (config_keys::word_index("audio|video", "VIDEO") != 1 || config_keys::word_index("audio|video", "Audio") != 0 ||
            config_keys::word_index("audio|video", "vide") != -1 || config_keys::word_index("audio|video", "") != -1)
            bad += "word_index ";
        check("SETK-10", "for every Word and Machine key each listed word is accepted in upper case and canonicalises to itself; nonsense is refused",
              bad.empty() && n == 9, bad + " keys=" + std::to_string(n));
    }

    // SETK-11
    {
        std::string bad;
        if (canon("paths.last_load_dir= /a b, c ") != " /a b, c ") bad += "path ";
        if (canon("paths.last_load_dir=") != "") bad += "empty path ";
        if (canon("screenshot.quick_dir=a,b") != "a,b") bad += "comma path ";
        if (canon("nextpi.dir=  /x y  ") != "/x y") bad += "trimmed ";
        if (canon("nextpi.qemu_args=\t-a  ") != "-a") bad += "trimmed args ";
        check("SETK-11", "Text and Path keys are verbatim (spaces, commas, empty kept); TrimmedText keys are trimmed",
              bad.empty(), bad);
    }

    // SETK-12
    {
        std::string bad;
        if (canon("esp.allowed_hosts=A.example,b.example,a.example") != "A.example,b.example") bad += "dedupe ";
        if (canon("esp.allowed_hosts=") != "") bad += "empty ";
        for (const char* v : {"a,,b", ",a", "a,", " "})
            if (canon(std::string("esp.allowed_hosts=") + v) != "<refused>") bad += std::string("accepts '") + v + "' ";
        check("SETK-12", "a HostList goes through EspHostPolicy::add (case-insensitive de-duplication, spelling kept); empty is the empty list; a blank entry is refused",
              bad.empty(), bad);
    }

    // SETK-13
    {
        const std::string raw = "0123456789ABCDEF0123456789abcdef#2";
        std::string want;
        const bool norm = normalize_joy_device_id(raw, want);
        std::string bad;
        if (!norm || want != "0123456789abcdef0123456789abcdef#2") bad += "oracle ";
        if (canon("input.joy1_device=" + raw) != want) bad += "id ";
        if (canon("input.joy2_device=0123456789abcdef0123456789abcdef#1") != "0123456789abcdef0123456789abcdef") bad += "#1 ";
        if (canon("input.joy1_device=") != "") bad += "automatic ";
        if (canon("input.joy1_device=xyz") != "<refused>") bad += "xyz ";
        check("SETK-13", "a DeviceId is normalised as normalize_joy_device_id does; empty is Automatic; junk is refused",
              bad.empty(), bad);
    }

    // SETK-14
    {
        std::string bad;
        if (canon("snapshot.quick_keep=unlimited") != "unlimited") bad += "unlimited ";
        if (canon("snapshot.quick_keep=1") != "1") bad += "1 ";
        if (canon("snapshot.quick_keep=1000000") != "1000000") bad += "max ";
        for (const char* v : {"0", "-1", "1000001", "x", ""})
            if (canon(std::string("snapshot.quick_keep=") + v) != "<refused>") bad += std::string("accepts '") + v + "' ";
        check("SETK-14", "Keep accepts unlimited and 1..1000000; 0, -1, 1000001 and junk are refused",
              bad.empty(), bad);
    }

    // SETK-15
    {
        std::string bad;
        if (canon("debugger_keys.run=ctrl+f10") != "Ctrl+F10") bad += "ctrl+f10 ";
        if (canon("debugger_keys.pause=none") != "none") bad += "none ";
        if (canon("debugger_keys.run=Ctrl+") != "<refused>") bad += "Ctrl+ ";
        config_keys::Assignment a;
        std::string why;
        if (!config_keys::parse_assignment("debugger_keys.step_out=F8", a, why) ||
            a.id != KeyId::DebuggerKey || a.family_name != "step_out")
            bad += "family_name ";
        check("SETK-15", "a Combo parses through dbgkeys::parse_combo (ctrl+f10 -> Ctrl+F10, none -> none); Ctrl+ is refused; the action id is kept",
              bad.empty(), bad);
    }

    // SETK-17 (GH #420)
    {
        const Key& k = config_keys::info(KeyId::PathsSourceDirs);
        check("SETK-17", "paths.source_dirs is a PathList row: dedicated flag --source-dir, Qt window only, debugger builds only, settable with --set",
              std::string(k.section) == "paths" && std::string(k.name) == "source_dirs" &&
                  k.type == Type::PathList && std::string(k.flag) == "--source-dir" &&
                  k.frontends == config_keys::QT && k.needs_debugger && !k.not_setting &&
                  config_keys::find("paths", "source_dirs") == &k);
    }

    // SETK-18 (GH #420)
    {
        const std::string sep(1, source_search::kListSeparator);
        std::string bad, why;
        if (canon("paths.source_dirs=") != "") bad += "empty ";
        if (canon("paths.source_dirs=a" + sep + "b c") != "a" + sep + "b c") bad += "list ";
        if (canon("paths.source_dirs=/x,y") != "/x,y") bad += "comma ";
        for (const std::string& v : {sep + "a", "a" + sep, "a" + sep + sep + "b", sep}) {
            if (canon("paths.source_dirs=" + v, &why) != "<refused>") bad += "accepts '" + v + "' ";
            else if (why.find("\"" + v + "\"") == std::string::npos ||
                     why.find("paths.source_dirs") == std::string::npos) bad += "why(" + why + ") ";
        }
        check("SETK-18", "a PathList is empty or directories joined by the platform separator, kept verbatim; a leading, trailing or doubled separator is refused, naming the typed value",
              bad.empty(), bad);
    }

    // SETK-19 (GH #420)
    {
        const std::string sep(1, source_search::kListSeparator);
        std::string bad, why, list;
        if (!config_keys::append_list_entry(list, "a", why) || list != "a") bad += "first ";
        if (!config_keys::append_list_entry(list, "b c", why) || list != "a" + sep + "b c") bad += "second ";
        const std::string before = list;
        if (config_keys::append_list_entry(list, "", why) || list != before ||
            why.find("--source-dir") == std::string::npos) bad += "empty(" + why + ") ";
        why.clear();
        if (config_keys::append_list_entry(list, ("x" + sep + "y").c_str(), why) || list != before ||
            why.find("--source-dir") == std::string::npos) bad += "separator(" + why + ") ";
        check("SETK-19", "append_list_entry appends in order; an empty directory or one holding the separator is refused, naming --source-dir, and the list is unchanged",
              bad.empty(), bad);
    }

    // SETK-20 (GH #422 stage 2)
    {
        std::string bad, why;
        const Key* k = config_keys::find("source", "colour_scheme");
        if (!k) bad += "missing ";
        else {
            if (k->type != Type::Word || std::string(k->values) != "auto|light|dark|borland") bad += "type/words ";
            if (k->frontends != config_keys::QT || !k->needs_debugger || k->owner != config_keys::Owner::AppConfig) bad += "scope ";
            if (k->flag != nullptr || k->not_setting != nullptr) bad += "flag/setting ";
        }
        if (canon("source.colour_scheme=Borland") != "borland") bad += "canon ";
        if (canon("source.colour_scheme=solarized", &why) != "<refused>") bad += "accepts solarized ";
        for (const char* w : {"auto", "light", "dark", "borland"})
            if (why.find(w) == std::string::npos) bad += std::string("why lacks ") + w + " ";
        check("SETK-20", "source.colour_scheme is a settable Word key (auto|light|dark|borland) of the Qt debugger, "
                         "owned by AppConfig with no dedicated flag; Borland canonicalises to borland and solarized "
                         "is refused naming the four words",
              bad.empty(), bad + " " + why);
    }

    // SETK-16
    {
        std::string bad;
        if (canon("nextpi.qemu_args=-a=b c") != "-a=b c") bad += "first = ";
        if (canon("paths.last_load_dir=a=b=c") != "a=b=c") bad += "path = ";
        check("SETK-16", "the assignment splits at the FIRST '=': the value keeps every later one", bad.empty(), bad);
    }

    // ---- apply_overrides -------------------------------------------------
    using jnext::dbgkeys::Action;
    using jnext::dbgkeys::Combo;
    using jnext::dbgkeys::Key;
    using jnext::dbgkeys::Keymap;
    using jnext::dbgkeys::MOD_NONE;
    using Pairs = std::vector<std::pair<std::string, std::string>>;
    const auto bare = [](jnext::dbgkeys::Key k) { return Combo{MOD_NONE, k}; };

    // DK-80
    {
        std::string bad, why;
        Keymap m;
        if (!jnext::dbgkeys::apply_overrides(m, Pairs{{"run", "F10"}, {"pause", "none"}}, why)) bad += "apply:" + why + " ";
        if (m.combo(Action::Run) != bare(Key::F10)) bad += "run ";
        if (m.combo(Action::Pause).bound()) bad += "pause ";
        if (m.combo(Action::StepOver) != Keymap().combo(Action::StepOver)) bad += "step_over moved ";
        Keymap before;
        Keymap m2 = before;
        if (jnext::dbgkeys::apply_overrides(m2, Pairs{{"run", "F10"}, {"nope", "F11"}}, why) || m2 != before) bad += "unknown ";
        check("DK-80", "apply_overrides: a CLI combo replaces the binding, none unbinds it, an unknown action is refused and leaves the map alone",
              bad.empty(), bad);
    }

    // DK-81
    {
        std::string bad, why;
        for (const char* v : {"A", "Alt+1"}) {
            Keymap m;
            if (jnext::dbgkeys::apply_overrides(m, Pairs{{"run", v}}, why) || why.empty()) bad += std::string(v) + " ";
        }
        {
            Keymap m;
            jnext::dbgkeys::apply_overrides(m, Pairs{{"run", "Alt+1"}}, why);
            if (why.find("script host keys") == std::string::npos) bad += "reason(" + why + ") ";
        }
        Keymap a, b;
        if (!jnext::dbgkeys::apply_overrides(a, Pairs{{"run", "Ctrl+1"}}, why, false)) bad += "Ctrl+1 refused with Alt host ";
        if (jnext::dbgkeys::apply_overrides(b, Pairs{{"run", "Ctrl+1"}}, why, true)) bad += "Ctrl+1 accepted with Ctrl host ";
        Keymap c;
        if (!jnext::dbgkeys::apply_overrides(c, Pairs{{"run", "Alt+1"}}, why, true)) bad += "Alt+1 refused with Ctrl host ";
        check("DK-81", "apply_overrides: an illegal combo (bare A, the host script keys) is refused with validate_combo's reason, for either host modifier",
              bad.empty(), bad);
    }

    // DK-82
    {
        std::string bad, why;
        Keymap m;
        if (jnext::dbgkeys::apply_overrides(m, Pairs{{"run", "F7"}}, why)) bad += "default clash accepted ";
        if (why.find("'run'") == std::string::npos || why.find("'step_over'") == std::string::npos) bad += "names(" + why + ") ";
        if (m != Keymap()) bad += "map changed ";
        std::vector<jnext::dbgkeys::LoadIssue> issues;
        Keymap saved = jnext::dbgkeys::build_keymap(Pairs{{"trace_toggle", "F11"}}, issues);
        if (jnext::dbgkeys::apply_overrides(saved, Pairs{{"step_out", "F11"}}, why)) bad += "saved clash accepted ";
        if (why.find("'step_out'") == std::string::npos || why.find("'trace_toggle'") == std::string::npos) bad += "names2(" + why + ") ";
        check("DK-82", "apply_overrides: a combo held by another action's default, or by a saved redefinition, is refused naming both actions",
              bad.empty(), bad);
    }

    // SETK-21 .. SETK-23: the locale-independent text -> double behind the Float type
    // (src/core/float_parse.h). The header has two arms: std::from_chars, compiled only on libstdc++
    // (Linux, MinGW), and a classic-locale stream, used on libc++ (every Apple build) and compiled
    // everywhere, so both arms are tested here.
    using ParseFn = bool (*)(const char*, const char*, double&);
    struct Case { const char* text; bool ok; double value; };
    static const Case CASES[] = {
        {"0", true, 0}, {"-0", true, 0}, {"3", true, 3}, {"-2.75", true, -2.75}, {".5", true, 0.5}, {"5.", true, 5},
        {"1e2", true, 100}, {"1E-2", true, 0.01}, {"2.5e+1", true, 25}, {"-24", true, -24},
        {"+3", false, 0}, {" 3", false, 0}, {"3 ", false, 0}, {"", false, 0}, {"-", false, 0}, {".", false, 0},
        {"1e", false, 0}, {"1e+", false, 0}, {"0x10", false, 0}, {"6.25x", false, 0}, {"6,25", false, 0},
        {"inf", false, 0}, {"nan", false, 0}, {"--3", false, 0}, {"1e999", false, 0}, {"1e-999", false, 0},
        {"0.1e-999", false, 0}, {".5e-400", false, 0}, {"0.0e-999", true, 0},
        {"1e-310", false, 0}, {"2.5e-308", true, 2.5e-308},
    };
    auto run_cases = [&](ParseFn fn) {
        std::string bad;
        for (const Case& c : CASES) {
            double d = 7;
            const std::string t = c.text;
            const bool ok = fn(t.data(), t.data() + t.size(), d);
            if (ok != c.ok || (ok && d != c.value)) bad += "'" + t + "' ";
        }
        return bad;
    };

    // SETK-21
    {
        const std::string bad = run_cases(float_parse::parse_double_stream);
        check("SETK-21", "the stream arm of float_parse accepts a plain decimal and refuses +, blanks, junk, hex, inf, nan and out-of-range text",
              bad.empty(), bad);
    }

    // SETK-22
    {
#ifdef JNEXT_HAVE_FLOAT_FROM_CHARS
        const std::string bad = run_cases(float_parse::parse_double_chars);
        check("SETK-22", "the from_chars arm of float_parse (this library has it) gives the same answers as the stream arm, subnormals refused in both", bad.empty(), bad);
#else
        const std::string bad = run_cases(float_parse::parse_double);
        check("SETK-22", "float_parse::parse_double (this library has no floating from_chars: the stream arm) gives the table's answers", bad.empty(), bad);
#endif
    }

    // SETK-23
    {
        // A global locale whose decimal point is a comma, as a Spanish host's: the parse must not follow it.
        struct Comma : std::numpunct<char> { char do_decimal_point() const override { return ','; } };
        const std::locale before = std::locale::global(std::locale(std::locale::classic(), new Comma));
        std::string bad;
        double d = 0;
        const std::string a = "6.25", b = "6,25";
        if (!float_parse::parse_double_stream(a.data(), a.data() + a.size(), d) || d != 6.25) bad += "stream-6.25 ";
        if (float_parse::parse_double_stream(b.data(), b.data() + b.size(), d)) bad += "stream-6,25 ";
        if (!float_parse::parse_double(a.data(), a.data() + a.size(), d) || d != 6.25) bad += "dispatch-6.25 ";
        if (canon("audio.gain_db=6.25") != "6.25") bad += "setter-6.25 ";
        std::locale::global(before);
        check("SETK-23", "float_parse and the Float setter read 6.25 as 6.25 under a comma-decimal global locale", bad.empty(), bad);
    }

    // DK-83
    {
        std::string bad, why;
        Keymap m;
        if (jnext::dbgkeys::apply_overrides(m, Pairs{{"run", "F10"}, {"pause", "F10"}}, why)) bad += "accepted ";
        if (why.find("'run'") == std::string::npos || why.find("'pause'") == std::string::npos) bad += "names(" + why + ") ";
        check("DK-83", "apply_overrides: two CLI entries for one combo are refused", bad.empty(), bad);
    }

    // DK-84
    {
        std::string bad, why;
        Keymap a, b;
        if (!jnext::dbgkeys::apply_overrides(a, Pairs{{"run", "F7"}, {"step_over", "none"}}, why)) bad += "order1:" + why + " ";
        if (!jnext::dbgkeys::apply_overrides(b, Pairs{{"step_over", "none"}, {"run", "F7"}}, why)) bad += "order2:" + why + " ";
        for (const Keymap* m : {&a, &b})
            if (m->combo(Action::Run) != bare(Key::F7) || m->combo(Action::StepOver).bound()) bad += "result ";
        check("DK-84", "apply_overrides: freeing a combo in the same list works in either order (only the final map is checked)",
              bad.empty(), bad);
    }

    // SETK-24 (GH #459): the browser build refuses --set of exactly the keys whose
    // dedicated flag it refuses (cli::browser_refusal): the eight esp.* / nextpi.* ones and,
    // since GH #505 (owner decision 2026-11-19: refuse), paths.sd_card2_path (--sdcard2).
    {
        const std::set<std::string> want = {
            "esp.enabled", "esp.allowed_hosts", "nextpi.enabled", "nextpi.dir",
            "nextpi.release", "nextpi.qemu_binary", "nextpi.audio", "nextpi.qemu_args",
            "paths.sd_card2_path",
            "floppy.attached", "floppy.disk_a", "floppy.disk_b", "floppy.disk_a_readonly",
            "floppy.disk_b_readonly", "floppy.save_on_exit",
        };
        std::set<std::string> got;
        std::string bad;
        for (const config_keys::Key& k : config_keys::KEYS) {
            const bool refused = config_keys::browser_refusal(k) != nullptr;
            if (refused) got.insert(full_name(k));
            const std::string sec = k.section;
            if ((sec == "esp" || sec == "nextpi") && !refused) bad += full_name(k) + " not refused ";
        }
        if (got != want) bad += "refused set differs";
        check("SETK-24", "the keys refused by the browser build are exactly the 8 esp.* and nextpi.* ones "
                         "plus paths.sd_card2_path and the six floppy.* ones, and every key of those two sections is among them", bad.empty(), bad);
    }

    // SDSLOT-53 (GH #505, owner decision 2026-11-19): the browser build refuses the second card's
    // path through --set exactly as it refuses --sdcard2, naming the browser build; the first
    // card's path (--sdcard, which a page does give) is not refused.
    {
        const config_keys::Key* sd2 = config_keys::find("paths", "sd_card2_path");
        const config_keys::Key* sd1 = config_keys::find("paths", "sd_card_path");
        const char* why = sd2 ? config_keys::browser_refusal(*sd2) : nullptr;
        check("SDSLOT-53",
              "--set paths.sd_card2_path is refused by the browser build, with a reason naming it, and "
              "paths.sd_card_path is not",
              sd2 && sd1 && why && std::string(why).find("browser build") != std::string::npos &&
                  config_keys::browser_refusal(*sd1) == nullptr,
              why ? why : "not refused");
    }

    // SETK-CRT-01: the browser build runs the CRT effect, so exactly the three startup.crt_*
    // keys carry the WEB frontend bit, together with the Qt one. They do NOT carry the SDL bit:
    // the native SDL-only frontend does not run the effect and must keep warning that the keys
    // have no effect there.
    {
        const std::set<std::string> want = { "startup.crt_filter", "startup.crt_shader", "startup.crt_shader_style" };
        std::set<std::string> got;
        std::string bad;
        for (const config_keys::Key& k : config_keys::KEYS) {
            if (!(k.frontends & config_keys::WEB)) continue;
            got.insert(full_name(k));
            if (k.frontends != (config_keys::QT | config_keys::WEB)) bad += full_name(k) + " not QT|WEB ";
        }
        if (got != want) bad += "WEB set differs";
        check("SETK-CRT-01", "exactly startup.crt_filter, crt_shader and crt_shader_style have the WEB bit, each as QT|WEB (no SDL)",
              bad.empty(), bad);
    }

    // SETK-25 (GH #517): the five remote.* rows, as the plan's table gives them.
    {
        struct Want { KeyId id; const char* name; Type type; double lo, hi; };
        const Want want[] = {
            { KeyId::RemoteHost, "host", Type::Host, 0, 0 },
            { KeyId::RemotePort, "port", Type::Int, 1, 65535 },
            { KeyId::RemoteConnectTimeoutMs, "connect_timeout_ms", Type::Int, 100, 60000 },
            { KeyId::RemoteResponseTimeoutMs, "response_timeout_ms", Type::Int, 100, 60000 },
            { KeyId::RemoteProgram, "program", Type::Path, 0, 0 },
        };
        std::string bad;
        int in_section = 0;
        for (const config_keys::Key& k : config_keys::KEYS) if (std::string(k.section) == "remote") ++in_section;
        for (const Want& w : want) {
            const config_keys::Key& k = config_keys::info(w.id);
            const std::string n = std::string("remote.") + w.name + " ";
            if (std::string(k.section) != "remote" || std::string(k.name) != w.name) bad += n + "name ";
            if (k.type != w.type || k.lo != w.lo || k.hi != w.hi) bad += n + "type/bounds ";
            if (k.frontends != config_keys::QT || !k.needs_debugger) bad += n + "frontend ";
            if (k.owner != config_keys::Owner::AppConfig || k.flag != nullptr || k.not_setting) bad += n + "owner/flag/setting ";
            if (!k.help || !*k.help || !k.values || !*k.values) bad += n + "help ";
        }
        check("SETK-25", "the five remote.* rows (host, port, connect_timeout_ms, response_timeout_ms, program) have the planned "
                         "types and bounds, the Qt debugger only, AppConfig-owned, settable, no dedicated flag, with help",
              bad.empty() && in_section == 5, bad + " in_section=" + std::to_string(in_section));
    }

    // SETK-26 (GH #517): the Host type is trimmed and held to remote::valid_link_host.
    {
        std::string bad;
        if (canon("remote.host= my-next.local ") != "my-next.local") bad += "trim ";
        if (canon("remote.host=::1") != "::1") bad += "ipv6 ";
        if (canon("remote.host=127.0.0.1") != "127.0.0.1") bad += "ipv4 ";
        const std::string h254 = std::string(63, 'a') + "." + std::string(63, 'b') + "." +
                                 std::string(63, 'c') + "." + std::string(62, 'd');
        for (const std::string& v : { std::string(""), std::string("a b"), std::string("[::1]"), h254,
                                      std::string("e\xC3\xA9.example"), std::string("   ") }) {
            std::string why;
            const std::string r = canon("remote.host=" + v, &why);
            if (r != "<refused>" || why.find("remote.host") == std::string::npos ||
                why.find("\"" + v + "\"") == std::string::npos)
                bad += "accepts/naming '" + v.substr(0, 8) + "' ";
        }
        check("SETK-26", "a Host key trims blanks and keeps a name, an IPv4 or an IPv6 literal; empty, a blank, brackets, "
                         "254 characters and a non-ASCII host are refused, the reason naming the key and what was typed",
              bad.empty(), bad);
    }

    // SETK-27 (GH #626): input.gamepad_mappings is a Path key (verbatim, spaces and backslashes kept,
    // empty allowed) with the dedicated flag --gamepad-mappings, for the Qt and SDL-only frontends
    // only (inert under --headless), and the browser build does not refuse it.
    {
        std::string bad;
        const config_keys::Key& k = config_keys::info(KeyId::InputGamepadMappings);
        if (canon("input.gamepad_mappings=C:\\a b\\m.txt") != "C:\\a b\\m.txt") bad += "verbatim ";
        if (canon("input.gamepad_mappings=") != "") bad += "empty ";
        if (!k.flag || std::string(k.flag) != "--gamepad-mappings") bad += "flag ";
        if (k.type != Type::Path) bad += "type ";
        if (k.frontends != (config_keys::QT | config_keys::SDL)) bad += "frontends ";
        if (config_keys::browser_refusal(k) != nullptr) bad += "browser ";
        check("SETK-27", "input.gamepad_mappings is a Path key parsed verbatim (blanks and backslashes kept, empty allowed), "
                         "flag --gamepad-mappings, frontends Qt and SDL only, not refused by the browser build",
              bad.empty(), bad);
    }

    // FPB-20 / FPB-21 (GH #656): startup.board and parse_board(). Oracle: the three board keys and their
    // Kickstarter synonyms; a whole-string match, ASCII case folded, surrounding blanks ignored.
    {
        std::string bad;
        const struct { const char* in; const char* key; Board b; } good[] = {
            {"issue2", "issue2", Board::Issue2}, {"issue4", "issue4", Board::Issue4},
            {"issue5", "issue5", Board::Issue5}, {"ks1", "issue2", Board::Issue2},
            {"ks2", "issue4", Board::Issue4},    {"ks3", "issue5", Board::Issue5},
            {"  IsSuE4 ", "issue4", Board::Issue4}, {"\tKS3\t", "issue5", Board::Issue5},
        };
        for (const auto& g : good) {
            Board out = Board::Issue2;
            if (!parse_board(g.in, out) || out != g.b) bad += std::string("parse '") + g.in + "' ";
            if (canon(std::string("startup.board=") + g.in) != g.key) bad += std::string("canon '") + g.in + "' ";
        }
        const config_keys::Key& k = config_keys::info(KeyId::StartupBoard);
        if (!k.flag || std::string(k.flag) != "--board") bad += "flag ";
        if (k.frontends != (config_keys::QT | config_keys::SDL | config_keys::HEADLESS)) bad += "frontends ";
        check("FPB-20", "startup.board: every key and ks synonym, mixed case and padded, gives the canonical key; "
                        "flag --board, Qt, SDL and headless",
              bad.empty(), bad);
    }
    {
        const std::string words[] = {
            "", "   ", "issue3", "issue", "issue22", "issue2x", "2", "ks", "ks4", "xks1", "issue 2",
            std::string("issue2\0", 7), std::string("ks1\0junk", 8), std::string(64 * 1024, 'i'),
            "issue\xD9\xA2", "\xD1\x96ssue2", "\xEF\xBC\xAB\xEF\xBC\xB3" "1",
        };
        std::string bad;
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
            Board out = Board::Issue4;
            if (parse_board(words[i], out) || out != Board::Issue4) bad += std::to_string(i) + " ";
            if (words[i].find('\0') == std::string::npos && canon("startup.board=" + words[i]) != "<refused>")
                bad += "set" + std::to_string(i) + " ";
        }
        check("FPB-21", "a board name that is not one of the six (empty, issue3, a prefix or suffix, an embedded NUL, "
                        "64 KB, non-ASCII) is refused and the output is left alone",
              bad.empty(), bad);
    }

    std::printf("Total: %4d  Passed: %4d  Failed: %4d  Skipped:    0\n", g_total, g_pass, g_fail);
    return g_fail > 0 ? 1 : 0;
}
