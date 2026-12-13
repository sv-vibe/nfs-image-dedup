#pragma once
#include "run.h"
#include "permissions.h"
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace dedup {
class OpenFile {
public:
    const File& file;
    int fd;
    OpenFile(const File& input, int flags) : file(input),
        fd(open(input.path.c_str(), flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)) {
        if (fd < 0) throw file_error(errno, file.path, "open");
        try { check(); } catch (...) { close(fd); throw; }
    }
    OpenFile(const OpenFile&) = delete;
    OpenFile& operator=(const OpenFile&) = delete;
    ~OpenFile() { close(fd); }

    void check() const {
        struct stat st;
        if (fstat(fd, &st) < 0) throw file_error(errno, file.path, "fstat");
        const auto& old = file.snapshot;
        if (!S_ISREG(st.st_mode) || !same_snapshot(st, old))
            throw file_error(ESTALE, file.path, "changed since scan");
    }

    void read_at(char* buf, size_t len, off_t offset, Run& run) const {
        while (len) {
            ssize_t n = pread(fd, buf, len, offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw file_error(n == 0 ? ESTALE : errno, file.path, "pread");
            buf += n; len -= n; offset += n;
            run.bytes.fetch_add(n, std::memory_order_relaxed);
        }
    }
};

constexpr size_t block = 128 * 1024;
} // namespace dedup
