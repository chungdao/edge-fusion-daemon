#include "sd_notify.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace edge {

bool sd_notify(const std::string& state) {
    const char* path = std::getenv("NOTIFY_SOCKET");
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    const std::size_t path_len = std::strlen(path);
    if ((path[0] != '/' && path[0] != '@') || path_len >= sizeof(sockaddr_un::sun_path)) {
        return false;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path, path_len);
    if (addr.sun_path[0] == '@') {
        addr.sun_path[0] = '\0';  // abstract namespace
    }
    // Abstract addresses are length-delimited, not NUL-terminated.
    const auto addr_len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + path_len);

    const int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return false;
    }
    ssize_t sent;
    do {
        sent = ::sendto(fd, state.data(), state.size(), MSG_NOSIGNAL,
                        reinterpret_cast<const sockaddr*>(&addr), addr_len);
    } while (sent < 0 && errno == EINTR);
    ::close(fd);
    return sent == static_cast<ssize_t>(state.size());
}

std::chrono::microseconds sd_watchdog_timeout() {
    const char* usec = std::getenv("WATCHDOG_USEC");
    if (usec == nullptr || usec[0] == '\0') {
        return std::chrono::microseconds{0};
    }
    // If WATCHDOG_PID is set, the watchdog is meant for that process only.
    if (const char* pid = std::getenv("WATCHDOG_PID"); pid != nullptr && pid[0] != '\0') {
        char* end = nullptr;
        const long long parsed = std::strtoll(pid, &end, 10);
        if (*end != '\0' || parsed != static_cast<long long>(::getpid())) {
            return std::chrono::microseconds{0};
        }
    }
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(usec, &end, 10);
    if (*end != '\0' || parsed == 0) {
        return std::chrono::microseconds{0};
    }
    return std::chrono::microseconds{static_cast<long long>(parsed)};
}

}  // namespace edge
