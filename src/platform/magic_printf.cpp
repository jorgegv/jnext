#include "platform/magic_printf.h"

#include "core/log.h"
#include "debug/debugger.h"
#include "script/expr_compiler.h"

#include <cerrno>
#include <cstring>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

bool MagicPrintfOutput::open(const std::string& path, bool append, std::string& why) {
    close();
    path_ = path;
    if (path.empty()) {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);   // a "\n" must stay one byte
#endif
        f_ = stdout;
        owned_ = false;
        return true;
    }
    f_ = std::fopen(path.c_str(), append ? "ab" : "wb");
    if (!f_) {
        why = "cannot open '" + path + "': " + std::strerror(errno);
        return false;
    }
    owned_ = true;
    return true;
}

bool MagicPrintfOutput::write(const std::string& bytes, std::string& why) {
    if (!f_) { why = "no output is open"; return false; }
    if (!bytes.empty() && std::fwrite(bytes.data(), 1, bytes.size(), f_) != bytes.size()) {
        why = (path_.empty() ? std::string("cannot write to standard output")
                             : "cannot write to '" + path_ + "'") + ": " + std::strerror(errno);
        return false;
    }
    if (std::fflush(f_) != 0) {
        why = (path_.empty() ? std::string("cannot flush standard output")
                             : "cannot write to '" + path_ + "'") + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

void MagicPrintfOutput::close() {
    if (f_ && owned_) std::fclose(f_);
    f_ = nullptr;
    owned_ = false;
}

void install_magic_printf(Emulator& emu, const jnext::dbg::Debugger& dbg, MagicPrintfOutput& out) {
    emu.on_magic_printf = [&dbg, &out](const MagicScript::Result& r, std::string& error) {
        std::vector<int32_t> values;
        values.reserve(r.args.size());
        for (size_t i = 0; i < r.args.size(); ++i) {
            const auto ev = jnext::script::eval_expr(r.args[i], dbg);
            if (!ev.ok) {
                error = "printf argument " + std::to_string(i + 1) + " '" + r.args[i] + "': " +
                        (ev.errors.empty() ? std::string("cannot evaluate") : ev.errors.front().message);
                return false;
            }
            values.push_back(ev.value);
        }
        auto peek = [&dbg](uint16_t a) {
            uint8_t b = 0;
            dbg.peek(jnext::dbg::MemSpace::cpu(), a, 1, &b);
            return b;
        };
        std::string bytes;
        bool capped = false;
        if (!MagicScript::render(r, values, peek, bytes, error, &capped)) return false;
        if (capped)
            Log::emulator()->warn("magic script port: printf %s read {} bytes without a NUL: \"{}\"",
                                  MagicScript::kMaxString, r.line);
        return out.write(bytes, error);
    };
}
