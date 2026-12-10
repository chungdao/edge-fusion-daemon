#include "sys_monitor.hpp"

#include <fstream>
#include <unistd.h>

namespace edge {

std::size_t read_process_rss_kb() {
    std::ifstream statm("/proc/self/statm");
    if (!statm.is_open()) {
        return 0;
    }
    std::size_t total_pages = 0;
    std::size_t rss_pages = 0;
    if (!(statm >> total_pages >> rss_pages)) {
        return 0;
    }
    const long page_size_bytes = ::sysconf(_SC_PAGESIZE);
    if (page_size_bytes <= 0) {
        return 0;
    }
    return (rss_pages * static_cast<std::size_t>(page_size_bytes)) / 1024;
}

}  // namespace edge
