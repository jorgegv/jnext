#pragma once

// What the operating system says for a refused connect, and a loopback port nothing listens on (GH #486, the
// connect-failure wording rows). The text is computed in the test process the way the transport computes it
// (strerror / FormatMessageA), so the rows hold in any locale and on every OS.

#include <cstdint>
#include <string>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <windows.h>
#else
#  include <arpa/inet.h>
#  include <cerrno>
#  include <cstring>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

namespace refused {

inline std::string text() {
#ifdef _WIN32
    char*       msg = nullptr;
    const DWORD n   = ::FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                                       static_cast<DWORD>(WSAECONNREFUSED), 0, reinterpret_cast<char*>(&msg), 0, nullptr);
    std::string out;
    if (n && msg) {
        out.assign(msg, n);
        while (!out.empty() && (out.back() == '\r' || out.back() == '\n')) out.pop_back();
    }
    if (msg) ::LocalFree(msg);
    return out;
#else
    return std::strerror(ECONNREFUSED);
#endif
}

/// A 127.0.0.1 port that was bound a moment ago and is closed again (0: none could be had).
inline std::uint16_t dead_port() {
#ifdef _WIN32
    static WSADATA wsa;
    static const int rc = ::WSAStartup(MAKEWORD(2, 2), &wsa);
    (void)rc;
    const SOCKET s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) return 0;
#else
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
#endif
    sockaddr_in a{};
    a.sin_family      = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port        = 0;
    std::uint16_t port = 0;
    socklen_t     len  = sizeof(a);
    if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 && ::getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) == 0)
        port = ntohs(a.sin_port);
#ifdef _WIN32
    ::closesocket(s);
#else
    ::close(s);
#endif
    return port;
}

}  // namespace refused
