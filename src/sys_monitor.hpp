#pragma once

#include <cstddef>

namespace edge {

// Reads Resident Set Size (RSS) in KiB from Linux /proc/self/statm (0 if unavailable).
std::size_t read_process_rss_kb();

}  // namespace edge
