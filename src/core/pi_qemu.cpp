#include "core/pi_qemu.h"

#include "audio/pi_audio.h"
#include "core/emulator_config.h"
#include "core/log.h"
#include "peripheral/joy_uart_link.h"
#include "esp01/esp_socket.h"
#include "esp01/esp_socket_platform.h"

#include <chrono>
#include <filesystem>
#include <system_error>

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace fs = std::filesystem;

namespace {

/// The kernel command line run-nextpi has always used. `dwc_otg.*` turns off
/// the Pi USB driver's FIQ path, which hangs device enumeration under QEMU;
/// `snd_usb_audio.index=0` makes QEMU's USB sound card ALSA's default, which on
/// a real Pi is the I2S DAC — so NextPi's `nextpi-play_*` work unchanged.
/// The `console=` speed must equal `PiUartDevice::kConsoleBaud` (row PI-73).
constexpr const char* KERNEL_APPEND =
    "console=ttyAMA0,115200 earlyprintk root=/dev/mmcblk0p2 rootfstype=ext4 rootwait "
    "fsck.repair=yes dwc_otg.fiq_enable=0 dwc_otg.fiq_fsm_enable=0 dwc_otg.nak_holdoff=0 "
    "snd_usb_audio.index=0";

/// QEMU option values are comma-separated, and a literal comma is written
/// twice. A path is the only free text that lands inside one.
std::string qemu_escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        out += c;
        if (c == ',') out += ',';
    }
    return out;
}

} // namespace

bool PiQemu::uses_mixer(const Spec& spec) {
    return spec.audio.empty();
}

std::string PiQemu::audio_pipe_base(unsigned long pid, unsigned n) {
    return "\\\\.\\pipe\\jnext-pi-" + std::to_string(pid) + "-" + std::to_string(n);
}

std::string PiQemu::audiodev_arg(const std::string& audio) {
    if (audio.rfind("wav:", 0) == 0)
        return "wav,id=snd0,path=" + qemu_escape(audio.substr(4));
    // "host" is not a QEMU driver name; it stands for this platform's default
    // host output, so it is safe to reserve.
    std::string driver = audio;
    if (driver == "host") {
#ifdef __APPLE__
        driver = "coreaudio";
#elif defined(_WIN32)
        driver = "dsound";     // QEMU's Windows back-end; there is no PulseAudio
#else
        driver = "pa";
#endif
    }
    // The emulated USB card delivers audio unevenly, and CoreAudio clicks
    // whenever its buffer runs dry; large host buffers absorb it.
    if (driver == "coreaudio")
        return "coreaudio,id=snd0,out.buffer-count=16,out.buffer-length=90000";
    return driver + ",id=snd0";
}

std::string PiQemu::mixer_audiodev_arg(const std::string& pipe_base) {
    // The Pi's sound into jnext's mixer: QEMU's `wav` back-end writing a WAV
    // stream into the FIFO PiAudio reads, at the mixer's own rate and format.
    return "wav,id=snd0,path=" + qemu_escape(pipe_base + ".audio") +
           ",out.frequency=" + std::to_string(PiAudio::kRate) + ",out.channels=2,out.format=s16";
}

std::vector<std::string> PiQemu::build_args(const Spec& spec, const std::string& pipe_base) {
    return build_args_with_chardev(spec, "pipe,id=pi,path=" + qemu_escape(pipe_base), pipe_base);
}

std::vector<std::string> PiQemu::build_args(const Spec& spec, std::uint16_t port,
                                            const std::string& audio_base) {
    return build_args_with_chardev(
        spec, "socket,id=pi,host=127.0.0.1,port=" + std::to_string(port) +
                  ",server=on,wait=off,nodelay=on", audio_base);
}

std::vector<std::string> PiQemu::build_args_with_chardev(const Spec& spec,
                                                         const std::string& chardev,
                                                         const std::string& base) {
    const fs::path dir(spec.dir);
    // `port=1` plugs the sound card straight into the Pi's only USB port. Without it QEMU
    // inserts its own 8-port hub there and the guest services the hub's interrupt endpoint
    // without pause: QEMU's idle CPU at the NextPi prompt is 6-8x higher with the hub
    // (measured, GH #489). A device in the extras (possibly USB) needs the hub's free ports (QEMU
    // refuses to start otherwise), so then the card is left without `port=`.
    const std::string sound_card =
        extra_args_may_add_device(spec.extra_args)
            ? "usb-audio,audiodev=snd0,buffer=16384"
            : "usb-audio,audiodev=snd0,buffer=16384,port=1";
    std::vector<std::string> args{
        "-M", "raspi0",
        "-kernel", (dir / "boot" / "kernel.img").string(),
        "-dtb", (dir / "boot" / "bcm2708-rpi-zero.dtb").string(),
        "-drive", "file=" + qemu_escape((dir / "overlay.qcow2").string()) + ",if=sd,format=qcow2",
        "-append", KERNEL_APPEND,
        "-audiodev", uses_mixer(spec) ? mixer_audiodev_arg(base) : audiodev_arg(spec.audio),
        "-device", sound_card,
        "-chardev", chardev,
        "-serial", "chardev:pi",
#ifdef _WIN32
        "-qmp", "stdio",       // QMP `quit` on stdin is the graceful stop; the Pi's speed is read here
#else
        "-qmp", "pipe:" + qemu_escape(base + ".qmp"),   // QEMU opens <base>.qmp.in / .out
#endif
        "-monitor", "none",
        "-display", "none",
    };
    // The user's extras go LAST: a `-serial` of theirs is then the Pi's second UART and
    // the console stays on the first (GH #407).
    args.insert(args.end(), spec.extra_args.begin(), spec.extra_args.end());
    return args;
}

bool PiQemu::extra_args_may_add_device(const std::vector<std::string>& extra) {
    // Deliberately coarse: QEMU's `-device` grammar (driver= anywhere, JSON, escaped commas,
    // non-"usb-" USB names such as u2f-passthru) is not parsed. A wrong "yes" costs only CPU
    // (the hub, as before); a wrong "no" stops QEMU from starting ("no free ports").
    for (const std::string& a : extra)
        if (a == "-device" || a == "--device" || a == "-usbdevice" || a == "--usbdevice" ||
            a == "-readconfig" || a == "--readconfig")
            return true;
    return false;
}

bool PiQemu::split_extra_args(const std::string& text, std::vector<std::string>& out,
                              std::string& error) {
    out.clear();
    error.clear();
    std::vector<std::string> res;
    std::string cur;
    bool in_arg = false;   // an argument is open (also true after a lone '' or "")
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (in_arg) { res.push_back(cur); cur.clear(); in_arg = false; }
        } else if (c == '\'' || c == '"') {
            const std::size_t close = text.find(c, i + 1);
            if (close == std::string::npos) {
                error = std::string("unterminated ") + c + " quote (it opens at character " +
                        std::to_string(i + 1) + ")";
                return false;
            }
            cur.append(text, i + 1, close - i - 1);
            in_arg = true;
            i = close;
        } else {
            cur += c;
            in_arg = true;
        }
    }
    if (in_arg) res.push_back(cur);
    out = std::move(res);
    return true;
}

bool PiQemu::check_dir(const std::string& dir, std::string& error) {
    const char* needed[] = {"nextpi.img", "boot/kernel.img", "boot/bcm2708-rpi-zero.dtb"};
    for (const char* rel : needed) {
        std::error_code ec;
        if (!fs::exists(fs::path(dir) / rel, ec)) {
            error = (fs::path(dir) / rel).string() + " missing - the NextPi directory is "
                    "incomplete; remove it and jnext downloads NextPi again";
            return false;
        }
    }
    return true;
}

std::vector<std::string> PiQemu::child_environment(const char* const* env) {
    std::vector<std::string> out;
    for (const char* const* e = env; e && *e; ++e) {
        const std::string var(*e);
        if (var.rfind("LANG=", 0) == 0 || var.rfind("LC_ALL=", 0) == 0) continue;
        out.push_back(var);
    }
    out.push_back("LANG=C");
    out.push_back("LC_ALL=C");
    return out;
}

void PiQemu::link_config(EmulatorConfig& cfg) const {
    cfg.pi_uart_fifo_rx  = rx_path_;
    cfg.pi_uart_fifo_tx  = tx_path_;
    cfg.pi_uart_tcp_port = tcp_port_;
    cfg.pi_audio         = audio_.get();
    cfg.pi_monitor       = monitor_.get();
}

std::string PiQemu::runtime_base() const {
    return runtime_dir_.empty() ? std::string() : (fs::path(runtime_dir_) / "uart").string();
}

std::uint16_t PiQemu::free_loopback_port(std::string& error) {
    std::string err, warning;
    if (!esp::net::init(err)) {
        error = "network init: " + err;
        return 0;
    }
    std::uint16_t port = 0;
    const esp::net::NativeSocket s =
        esp::net::open_listener(esp::ipv4(127, 0, 0, 1), 0, port, warning, err);
    if (s == esp::net::kInvalidSocket) {
        error = "no free loopback TCP port: " + err;
        return 0;
    }
    esp::net::close(s);
    return port;
}

long PiQemu::fd_walk_limit(long open_max) {
    constexpr long kCap = 65536;
    return (open_max <= 0 || open_max > kCap) ? kCap : open_max;
}

bool PiQemu::wait_exited(int ms, int step_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!exited_ && std::chrono::steady_clock::now() < deadline) {
        if (poll_sleep_) poll_sleep_(step_ms);
        else std::this_thread::sleep_for(std::chrono::milliseconds(step_ms));
    }
    return exited_;
}

#ifndef _WIN32   // POSIX; the Windows twin is pi_qemu_win.cpp


namespace {

std::vector<char*> c_strings(std::vector<std::string>& v) {
    std::vector<char*> out;
    for (std::string& s : v) out.push_back(s.data());
    out.push_back(nullptr);
    return out;
}

const std::string kInstallHint =
    " not found - install QEMU (macOS: brew install qemu; Fedora: dnf install "
    "qemu-system-arm qemu-img; Debian/Ubuntu: apt install qemu-system-arm qemu-utils)";

/// `name` as an executable path: itself when it contains a '/', else the
/// first match on $PATH. "" when there is none. Resolved here rather than by
/// posix_spawnp because QEMU is started through /bin/sh (the watchdog below),
/// where a missing program would only show as an exit status.
std::string find_program(const std::string& name) {
    std::error_code ec;
    if (name.find('/') != std::string::npos)
        return (::access(name.c_str(), X_OK) == 0 && !fs::is_directory(name, ec)) ? name : "";
    const char* env = std::getenv("PATH");
    const std::string path = (env && *env) ? env : "/usr/bin:/bin";
    std::size_t start = 0;
    for (;;) {
        const std::size_t end = path.find(':', start);
        std::string dir = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (dir.empty()) dir = ".";
        const std::string candidate = dir + "/" + name;
        if (::access(candidate.c_str(), X_OK) == 0 && !fs::is_directory(candidate, ec)) return candidate;
        if (end == std::string::npos) return "";
        start = end + 1;
    }
}

/// THE WATCHDOG. QEMU runs under this /bin/sh script, whose fd 3 is the read
/// end of a pipe only jnext holds the write end of. When jnext goes away —
/// however it goes, SIGKILL included — the kernel closes that end, `read` sees
/// EOF, and QEMU is sent SIGTERM; without this a killed jnext would leave QEMU
/// running and holding the overlay's lock, and the next start would fail.
/// QEMU itself gets fd 3 closed. The script waits for QEMU and exits with its
/// status, so the reaper still learns when QEMU dies on its own.
constexpr const char* kWatchdog =
    "\"$@\" 3<&- &\n"
    "q=$!\n"
    "( read _ <&3; kill -TERM \"$q\" 2>/dev/null ) &\n"
    "w=$!\n"
    "exec 3<&-\n"
    "wait \"$q\"; s=$?\n"
    "kill \"$w\" 2>/dev/null\n"
    "exit \"$s\"\n";

/// Spawn the executable at `path` with `args`: stdin from /dev/null, stdout +
/// stderr appended to `log_path`, `watchdog_fd` (when >= 0) as its fd 3, and
/// NOTHING ELSE of jnext's — not the SD image, not the FIFOs, not a socket.
/// `own_group` puts it in a process group of its own, so a SIGKILL can reach
/// everything it started. Returns the pid, or -1 with `error`.
int spawn(const std::string& path, const std::vector<std::string>& args, const std::string& log_path,
          int watchdog_fd, bool own_group, std::string& error) {
    std::vector<std::string> argv_s{path};
    argv_s.insert(argv_s.end(), args.begin(), args.end());
    std::vector<std::string> env_s = PiQemu::child_environment(environ);
    std::vector<char*> argv = c_strings(argv_s);
    std::vector<char*> envp = c_strings(env_s);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 1, log_path.c_str(),
                                     O_WRONLY | O_CREAT | O_APPEND, 0644);
    posix_spawn_file_actions_adddup2(&actions, 1, 2);
    if (watchdog_fd >= 0) posix_spawn_file_actions_adddup2(&actions, watchdog_fd, 3);

    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    short flags = 0;
    if (own_group) {
        flags |= POSIX_SPAWN_SETPGROUP;
        posix_spawnattr_setpgroup(&attr, 0);
    }
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
    // macOS: only the descriptors the file actions above set up survive.
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#elif defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
    // glibc 2.34+: close everything past the ones set up above.
    posix_spawn_file_actions_addclosefrom_np(&actions, watchdog_fd >= 0 ? 4 : 3);
#else
    // Elsewhere: mark every other descriptor close-on-exec in the parent. That
    // only affects exec, which jnext does nowhere else that needs them.
    PiQemu::mark_close_on_exec_except(watchdog_fd);
#endif
    posix_spawnattr_setflags(&attr, flags);

    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, path.c_str(), &actions, &attr, argv.data(), envp.data());
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    if (rc != 0) {
        error = path + ": " + std::strerror(rc);
        return -1;
    }
    return pid;
}

/// QMP's FIFO pair as the monitor's byte stream.
class EndpointTransport : public PiMonitor::Transport {
public:
    explicit EndpointTransport(std::unique_ptr<JoyUartEndpoint> e) : e_(std::move(e)) {}
    std::size_t read(uint8_t* buf, std::size_t cap) override { return e_->read(buf, cap); }
    std::size_t write(const uint8_t* buf, std::size_t len) override { return e_->write(buf, len); }
private:
    std::unique_ptr<JoyUartEndpoint> e_;
};

std::string describe_status(int status) {
    if (WIFEXITED(status)) return "exit status " + std::to_string(WEXITSTATUS(status));
    if (WIFSIGNALED(status)) return "signal " + std::to_string(WTERMSIG(status));
    return "status " + std::to_string(status);
}

} // namespace

std::string PiQemu::mark_close_on_exec_except(int keep, const std::vector<std::string>& lists) {
    auto mark = [keep](int fd) {
        if (fd < 3 || fd == keep) return;
        const int f = ::fcntl(fd, F_GETFD);
        if (f >= 0) ::fcntl(fd, F_SETFD, f | FD_CLOEXEC);
    };
    // The descriptors that are open, from the kernel's own list.
    for (const std::string& list : lists) {
        std::vector<int> fds;
        if (!open_descriptors(list, fds)) continue;
        for (int fd : fds) mark(fd);
        return list;
    }
    // Neither list exists: walk the numbers, but never past a bound a large
    // `ulimit -n` cannot turn into a billion system calls.
    const long limit = fd_walk_limit(::sysconf(_SC_OPEN_MAX));
    for (int fd = 3; fd < limit; ++fd) mark(fd);
    return {};
}

bool PiQemu::open_descriptors(const std::string& list, std::vector<int>& fds) {
    fds.clear();
    DIR* d = ::opendir(list.c_str());
    if (!d) return false;
    // The listing includes the directory's own descriptor, open only while it
    // is being read: it is left out here, not acted on after closedir().
    const int own = ::dirfd(d);
    while (const dirent* e = ::readdir(d)) {
        char* end = nullptr;
        const long fd = std::strtol(e->d_name, &end, 10);
        if (end != e->d_name && *end == '\0' && fd != own) fds.push_back(static_cast<int>(fd));
    }
    ::closedir(d);
    return true;
}

PiQemu::~PiQemu() { stop(); }

bool PiQemu::find_programs(const Spec& spec, std::string& qemu, std::string& qemu_img,
                           std::string& error) {
    qemu_img.clear();
    qemu = find_program(spec.qemu_binary);
    if (qemu.empty()) {
        error = spec.qemu_binary + kInstallHint;
        return false;
    }
    std::error_code ec;
    if (!fs::exists(fs::path(spec.dir) / "overlay.qcow2", ec)) {
        qemu_img = (fs::path(qemu).parent_path() / "qemu-img").string();
        if (::access(qemu_img.c_str(), X_OK) != 0) qemu_img = find_program("qemu-img");
        if (qemu_img.empty()) {
            error = "qemu-img" + kInstallHint;
            return false;
        }
    }
    return true;
}

bool PiQemu::start(const Spec& spec, std::string& error) {
    if (running()) {
        error = "already running";
        return false;
    }
    if (!check_dir(spec.dir, error)) return false;
    std::string qemu, qemu_img;
    if (!find_programs(spec, qemu, qemu_img, error)) return false;
    stop_grace_ms_ = spec.stop_grace_ms;
    poll_sleep_    = spec.poll_sleep;

    const fs::path dir(spec.dir);
    const std::string log_path = (dir / "qemu.log").string();
    std::error_code ec;
    fs::remove(log_path, ec);   // a fresh log per run, so it describes this run only

    // Anything this call creates and then fails after is undone, except the
    // log: the error message points the user at it.
    const fs::path overlay = dir / "overlay.qcow2";
    bool created_overlay = false;
    auto fail = [&](const std::string& why) {
        error = why;
        stopping_ = true;
        stop();
        if (created_overlay) fs::remove(overlay, ec);
        return false;
    };

    // The overlay: all of NextPi's writes go here, never to the release image.
    // The backing path is relative to the overlay, so the directory can move.
    if (!fs::exists(overlay, ec)) {
        if (qemu_img.empty()) return fail("qemu-img" + kInstallHint);   // overlay vanished since find_programs
        std::string spawn_error;
        const int img_pid = spawn(qemu_img,
                                  {"create", "-q", "-f", "qcow2", "-b", "nextpi.img", "-F", "raw",
                                   overlay.string(), "16G"},
                                  log_path, -1, false, spawn_error);
        if (img_pid < 0) return fail(spawn_error);
        int status = 0;
        while (::waitpid(img_pid, &status, 0) < 0 && errno == EINTR) {}
        created_overlay = fs::exists(overlay, ec);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
            return fail(qemu_img + " could not create " + overlay.string() + " (" +
                        describe_status(status) + "); see " + log_path);
    }

    // The console UART's host side. FIFO transport: the FIFOs live in a private
    // directory of their own — QEMU's `pipe` chardev opens `<base>.in` (it
    // reads: Next → Pi) and `<base>.out` (it writes). Socket transport (GH
    // #316): a loopback port for QEMU's `socket` chardev to listen on; nothing
    // on disk.
    // The error_code overload: with $TMPDIR naming no directory the other
    // one throws, and nothing above main() would catch it.
    // The Pi's audio FIFO (the Next's mixer) needs the directory too, so the
    // socket transport makes it when the sound goes to the mixer.
    std::string base;
    tcp_port_ = 0;
    if (spec.transport == Transport::Socket) {
        std::string port_error;
        tcp_port_ = free_loopback_port(port_error);
        if (tcp_port_ == 0) return fail(port_error);
    }
    {   // always: QMP's FIFO pair lives here too, whichever the console transport
        const fs::path tmp = fs::temp_directory_path(ec);
        if (ec) return fail("no temporary directory for the NextPi FIFOs: " + ec.message() +
                            " (check $TMPDIR)");
        std::string tmpl = (tmp / "jnext-pi-XXXXXX").string();
        if (::mkdtemp(tmpl.data()) == nullptr) return fail(std::string("mkdtemp: ") + std::strerror(errno));
        runtime_dir_ = tmpl;
        base = (fs::path(runtime_dir_) / "uart").string();
    }
    if (spec.transport == Transport::Fifo) {
        tx_path_ = base + ".in";
        rx_path_ = base + ".out";
        if (::mkfifo(tx_path_.c_str(), 0600) != 0 || ::mkfifo(rx_path_.c_str(), 0600) != 0)
            return fail(std::string("mkfifo: ") + std::strerror(errno));
    }
    // The watchdog pipe. Both ends close-on-exec in jnext, so no other child
    // (ffmpeg, a second QEMU) can hold the write end open and defeat it; the
    // read end is moved above fd 3 so the dup2 onto 3 always clears that flag.
    // pipe2 sets the flag atomically, so a child spawned by another thread in
    // between cannot inherit an end; macOS has no pipe2, and the window that
    // leaves is the two fcntl calls below.
    int fds[2];
#if defined(__linux__) || defined(__FreeBSD__)
    if (::pipe2(fds, O_CLOEXEC) != 0) return fail(std::string("pipe2: ") + std::strerror(errno));
#else
    if (::pipe(fds) != 0) return fail(std::string("pipe: ") + std::strerror(errno));
    ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
#endif
    const int rd = ::fcntl(fds[0], F_DUPFD_CLOEXEC, 10);
    ::close(fds[0]);
    watchdog_fd_ = fds[1];
    if (rd < 0) return fail(std::string("fcntl: ") + std::strerror(errno));

    // The Pi's sound into the Next's mixer (the default): open the reader of
    // QEMU's audio FIFO now, before QEMU, whose open of its end blocks until a
    // reader exists.
    if (uses_mixer(spec)) {
        audio_ = std::make_unique<PiAudio>();
        std::string audio_error;
        if (!audio_->open(base + ".audio", audio_error)) return fail(audio_error);
    }

    // QMP, to read the Pi's speed: QEMU's `-qmp pipe:<base>.qmp` reads `.qmp.in`
    // and writes `.qmp.out`. The directory is private (0700, mkdtemp) and the
    // FIFOs 0600, so nothing but this user can talk to it.
    const std::string qmp_in  = base + ".qmp.in";
    const std::string qmp_out = base + ".qmp.out";
    if (::mkfifo(qmp_in.c_str(), 0600) != 0 || ::mkfifo(qmp_out.c_str(), 0600) != 0)
        return fail(std::string("mkfifo: ") + std::strerror(errno));

    std::vector<std::string> sh_args{"-c", kWatchdog, "jnext-nextpi", qemu};
    const std::vector<std::string> qemu_args =
        spec.transport == Transport::Socket ? build_args(spec, tcp_port_, base) : build_args(spec, base);
    sh_args.insert(sh_args.end(), qemu_args.begin(), qemu_args.end());
    std::string spawn_error;
    pid_ = spawn("/bin/sh", sh_args, log_path, rd, true, spawn_error);
    ::close(rd);
    if (pid_ < 0) return fail(spawn_error);

    // The reader of QMP's replies; jnext writes `.qmp.in` (lazily opened, queued
    // until QEMU has it open) and reads `.qmp.out`. Without it the Pi stays at
    // the console's 115200 8N1.
    {
        std::string qmp_error;
        std::unique_ptr<JoyUartEndpoint> qmp = JoyUartEndpoint::open_fifo_paths(qmp_out, qmp_in, qmp_error);
        if (qmp)
            monitor_ = std::make_unique<PiMonitor>(std::make_unique<EndpointTransport>(std::move(qmp)));
        else
            Log::uart()->warn("NextPi: cannot open QEMU's monitor ({}); the Pi's serial speed "
                              "stays at 115200", qmp_error);
    }

    exited_      = false;
    stopping_    = false;
    exit_status_ = -1;
    reaper_ = std::thread([this, pid = pid_, log_path] {
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        exit_status_ = status;
        exited_ = true;
        if (!stopping_) {
            Log::uart()->error(
                "NextPi: QEMU (pid {}) exited on its own ({}); the Pi on UART 1 is gone. "
                "See {}",
                pid, describe_status(status), log_path);
        }
    });

    // A QEMU that rejects its arguments or the image dies at once; report that
    // here, as a startup failure, rather than as a Pi that never answers.
    wait_exited(300, 50);
    if (exited_) return fail(spec.qemu_binary + " exited at once; see " + log_path);

    holds_.clear();
    holds_.emplace_back(overlay.string());   // all of NextPi's writes go here
    holds_.emplace_back(runtime_dir_);
    Log::uart()->info("NextPi: QEMU raspi0 started (pid {}) from {}; log {}", pid_, spec.dir,
                      log_path);
    return true;
}

void PiQemu::stop() {
    holds_.clear();
    stopping_ = true;
    monitor_.reset();   // every Emulator that held it is gone (main.cpp's order)
    // Closing the watchdog pipe IS the stop request: the watchdog sends QEMU
    // SIGTERM, exactly as when jnext dies.
    if (watchdog_fd_ >= 0) {
        ::close(watchdog_fd_);
        watchdog_fd_ = -1;
    }
    if (pid_ > 0) {
        wait_exited(stop_grace_ms_, 10);
        // A QEMU that ignores SIGTERM: kill its whole process group — QEMU, the
        // watchdog shell and its subshell together.
        if (!exited_) ::kill(-pid_, SIGKILL);
        if (reaper_.joinable()) reaper_.join();
        pid_ = -1;
    }
    if (audio_) {
        audio_->close();
        audio_.reset();
    }
    if (!runtime_dir_.empty()) {
        std::error_code ec;
        fs::remove_all(runtime_dir_, ec);
        runtime_dir_.clear();
    }
}

#endif  // _WIN32
