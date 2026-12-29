#pragma once
// The +3 floppy interface on the expansion bus of a KS3 (issue 5) board, GH #657: the uPD765A of
// src/upd765, its two drives and the disks in them. It knows no NextREG and no Emulator: the caller
// decides when the bus strobes (zxnext.vhd:1693-1695) and passes the 28 MHz master cycle of each
// access. The controller runs at 4 MHz = 28 MHz / 7, so its clock is the master cycle divided by 7
// (absolute, so no remainder is lost) and nothing runs between accesses.
//
// A disk lives in memory. Nothing here writes a host file except save() / save_as().
// An FM disk image reads here though a real +3 cannot read FM (src/upd765/README.md, Limits).

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "upd765/controller.h"
#include "upd765/drive.h"
#include "upd765/image.h"
#include "upd765/medium.h"

class StateWriter;
class StateReader;

/// Where the disk in a drive came from. `path` is empty for a disk that no file holds.
struct FloppyMedium {
    std::string path;       ///< the host file, absolute (UTF-8)
    std::string archive;    ///< the .zip it was taken from ("" = a plain file)
    std::string member;     ///< the member inside `archive`
    std::string sha256;     ///< of the file bytes as last read or written
    bool read_only = false; ///< the user's write protect
};

class Plus3Floppy {
public:
    static constexpr int kDrives = 2;
    static constexpr uint64_t kMasterPerClock = 7;

    Plus3Floppy() = default;
    Plus3Floppy(const Plus3Floppy&) = delete;
    Plus3Floppy& operator=(const Plus3Floppy&) = delete;

    static upd765::Clock clock_of(uint64_t master) { return master / kMasterPerClock; }

    // ── The bus ─────────────────────────────────────────────────────────
    uint8_t read_status(uint64_t master) { return fdc_.read_status(clock_of(master)); }
    uint8_t read_data(uint64_t master) { return fdc_.read_data(clock_of(master)); }
    void write_data(uint8_t v, uint64_t master) { fdc_.write_data(v, clock_of(master)); }
    /// The RESET pin of the bus (the controller only: the motor line is the caller's).
    void reset(uint64_t master) { fdc_.reset(clock_of(master)); }
    /// The one motor line of the +3 interface, both drives.
    void set_motor(bool on, uint64_t master);
    /// The caller restarted its master clock: what was `old_master` is now `new_master`.
    void rebase(uint64_t old_master, uint64_t new_master);

    // ── The disks ───────────────────────────────────────────────────────
    /// The bytes of a disk image file, for insert_image(). False with `why`: no such file, not a
    /// file, or over the 16 MiB the image reader takes.
    static bool read_image_file(const std::string& path, std::vector<uint8_t>& out, std::string& why);
    /// Decode a DSK/EDSK into drive `d`. False with `why` on any refusal; the drive keeps its disk
    /// then. `notes` receives one line per thing the image reader reports.
    bool insert_image(int d, const std::vector<uint8_t>& bytes, const FloppyMedium& medium,
                      uint64_t master, std::string& why, std::vector<std::string>& notes);
    /// Do two paths name the same host file (a symlink included)?
    bool holds_file(int d, const std::string& path) const;
    /// Put an already decoded disk in (a .jns restore, a cold boot).
    void insert_disk(int d, upd765::Disk disk, const FloppyMedium& medium, uint64_t master);
    void eject(int d, uint64_t master);
    void set_write_protect(int d, bool on);

    bool present(int d) const { return drive(d).disk() != nullptr; }
    bool modified(int d) const { return present(d) && drive(d).disk()->modified(); }
    bool write_protected(int d) const { return present(d) && drive(d).disk()->write_protected; }
    const upd765::Disk* disk(int d) const { return drive(d).disk(); }
    const FloppyMedium& medium(int d) const { return media_[d]; }

    /// Write the disk back to the file it came from (a temporary file in the same directory, then a
    /// rename). A disk from a .zip is refused: save_as() it. `format_note` says when the file had to
    /// change format; `written` receives the file's bytes.
    bool save(int d, std::string& why, std::string* format_note, std::vector<uint8_t>* written);
    bool save_as(int d, const std::string& path, std::string& why, std::string* format_note,
                 std::vector<uint8_t>* written);
    void set_sha256(int d, const std::string& sha) { media_[d].sha256 = sha; }

    // ── State ───────────────────────────────────────────────────────────
    /// The fixed-size block of the controller and the drive mechanics (never the disks).
    static constexpr std::size_t kStateSize =
        1 + upd765::Controller::kStateSize + 2 * upd765::Drive::kStateSize;
    void save_state(StateWriter& w) const;
    /// The block of an interface that is not attached: the same size, all zero.
    static void save_detached_state(StateWriter& w);
    /// Consume a block. False when it holds no controller (written detached) or a refused one:
    /// the chip then keeps its state and the caller decides.
    bool load_state(StateReader& r);

    std::array<uint8_t, upd765::Controller::kStateSize> controller_state() const;
    std::array<uint8_t, upd765::Drive::kStateSize> drive_state(int d) const;
    bool load_controller_state(const uint8_t* data, std::size_t size) { return fdc_.load(data, size); }
    bool load_drive_state(int d, const uint8_t* data, std::size_t size) { return drive(d).load(data, size); }
    upd765::Controller::View view() const { return fdc_.view(); }
    unsigned cylinder(int d) const { return drive(d).cylinder(); }
    bool motor() const { return drives_[0].motor(); }

private:
    void log_drop(int d) const;
    upd765::Drive& drive(int d) { return drives_[d]; }
    const upd765::Drive& drive(int d) const { return drives_[d]; }
    bool write_file(int d, const std::string& path, std::string& why, std::string* format_note,
                    std::vector<uint8_t>* written);

    std::array<upd765::Drive, kDrives> drives_;
    // The +3 wires only US0, so units 2 and 3 mirror 0 and 1.
    upd765::DriveSet set_{{&drives_[0], &drives_[1], &drives_[0], &drives_[1]}};
    upd765::Controller fdc_{set_};
    std::array<FloppyMedium, kDrives> media_{};
};
