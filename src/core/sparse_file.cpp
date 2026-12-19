#include "core/sparse_file.h"

#include <cerrno>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#include <filesystem>
#else
#include <unistd.h>
#endif

#ifdef _WIN32
bool set_sparse_length(const std::string& path, uint64_t size, std::string& err) {
    const std::wstring wpath = std::filesystem::u8path(path).wstring();
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "cannot open " + path + " (Windows error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    DWORD returned = 0;
    DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);   // best effort
    LARGE_INTEGER pos;
    pos.QuadPart = static_cast<LONGLONG>(size);
    const bool ok = SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) && SetEndOfFile(h);
    const DWORD why = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (!ok) {
        err = "cannot set the length of " + path + " (Windows error " + std::to_string(why) + ")";
        return false;
    }
    return true;
}

std::FILE* create_exclusive(const std::string& path) {
    const int fd = _open(path.c_str(), _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY, _S_IREAD | _S_IWRITE);
    if (fd < 0) return nullptr;
    std::FILE* f = _fdopen(fd, "wb");
    if (!f) _close(fd);
    return f;
}
#else
bool set_sparse_length(const std::string& path, uint64_t size, std::string& err) {
    if (::truncate(path.c_str(), static_cast<off_t>(size)) != 0) {
        err = "cannot set the length of " + path + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

std::FILE* create_exclusive(const std::string& path) {
    return std::fopen(path.c_str(), "wbx");
}
#endif
