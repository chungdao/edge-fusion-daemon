#pragma once

#include <chrono>
#include <string>

namespace edge {

// Minimal, dependency-free implementation of the systemd notify protocol
// (see sd_notify(3)). Sends `state` (e.g. "READY=1", "WATCHDOG=1",
// "STATUS=...") as one datagram to the AF_UNIX socket named in $NOTIFY_SOCKET.
// Supports filesystem paths and abstract sockets ('@' prefix).
// Returns false if $NOTIFY_SOCKET is unset (not running under systemd) or the
// send fails; callers can ignore the result.
bool sd_notify(const std::string& state);

// Watchdog timeout requested by systemd via $WATCHDOG_USEC (WatchdogSec= in the
// unit), honoring $WATCHDOG_PID. Returns zero if the watchdog is not enabled for
// this process. Pings should be sent at least every half of this interval.
std::chrono::microseconds sd_watchdog_timeout();

}  // namespace edge
