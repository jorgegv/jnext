#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

/// Host files made without writing their zeros (GH #640).
///
/// A card image is mostly empty. Giving a file its length WITHOUT writing the bytes leaves a hole
/// on every filesystem that has them, so a 2 GiB card with 100 MiB of files on it uses about
/// 100 MiB of disk. The two helpers here are the only places that decide how.

/// Give the EXISTING file at `path` the length `size` without writing its bytes. POSIX: truncate(2),
/// which leaves the range unallocated where the filesystem supports holes. Windows: the file is
/// first marked sparse (FSCTL_SET_SPARSE; best effort, a filesystem without sparse files such as
/// FAT32 or exFAT refuses and the file is simply not sparse), then the end of file is moved with
/// SetFilePointerEx + SetEndOfFile on a handle opened OPEN_EXISTING (the UTF-8 path widened through
/// fs::u8path); std::filesystem::resize_file is not used there because MinGW implements it with
/// _chsize_s, which may write the zeros. Returns false and sets `err` on failure; the caller
/// removes the file.
///
/// Every later open of the file must keep it (r+b, fstream in|out): a CREATE_ALWAYS open ("wb",
/// ofstream trunc) clears the Windows sparse attribute.
bool set_sparse_length(const std::string& path, uint64_t size, std::string& err);

/// Create `path` for writing, EXCLUSIVELY: any existing entry (a file, a directory, a dangling
/// symlink) is refused with EEXIST, with no race between a check and the create. C11 "x" does it
/// where the C library has it; MinGW's msvcrt ignores the "x" and would truncate the file
/// (GH #458), so Windows asks _open for O_EXCL. Returns nullptr and sets errno on failure.
std::FILE* create_exclusive(const std::string& path);
