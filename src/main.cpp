#include "dedup.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include <linux/fs.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {
class ProbeFile {
public:
    explicit ProbeFile(const std::string& directory) {
        const std::string pattern = directory + "/.nfs-image-dedup-XXXXXX";
        name_.assign(pattern.begin(), pattern.end());
        name_.push_back('\0');
        fd_ = mkstemp(name_.data());
    }

    ProbeFile(const ProbeFile&) = delete;
    ProbeFile& operator=(const ProbeFile&) = delete;

    ~ProbeFile() {
        if (fd_ >= 0) {
            close(fd_);
            if (unlink(name_.data()) < 0)
                std::cerr << "Could not remove " << name_.data() << ": " << std::strerror(errno) << '\n';
        }
    }

    int fd() const { return fd_; }

private:
    int fd_;
    std::vector<char> name_;
};

int fail(const char* operation) {
    const int error = errno;
    std::cerr << operation << ": " << std::strerror(error) << '\n';
    return 1;
}

int probe(const std::string& directory) {
    ProbeFile source(directory);
    if (source.fd() < 0) return fail("Create probe source");
    ProbeFile target(directory);
    if (target.fd() < 0) return fail("Create probe destination");

    const char marker = 'A';
    if (write(source.fd(), &marker, 1) < 0) return fail("Write probe source");
    if (ioctl(target.fd(), FICLONE, source.fd()) < 0) return fail("FICLONE");

    char cloned = 0;
    const ssize_t count = pread(target.fd(), &cloned, 1, 0);
    if (count < 0) return fail("Read cloned file");
    if (count != 1 || cloned != marker) {
        std::cerr << "Cloned data differs from the source\n";
        return 1;
    }
    std::cout << "Whole-file reflink succeeded in " << directory << '\n';
    return 0;
}
}

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--probe") == 0 && argv[2][0] != '\0')
        return probe(argv[2]);
    const char* usage =
        "Usage: nfs-image-dedup [--dry-run | --apply] [--jobs N] [--log-file PATH] [--progress | --no-progress] [--] DIR...\n"
        "       nfs-image-dedup --probe DIR\n"
        "Default: report exact duplicates with 16 workers. Progress is shown on terminal stderr.\n"
        "On a quiescent tree, --apply grants owning-group access and reflinks exact duplicates.\n"
        "Group permissions: rw on images, rx on image directories, x on ancestors above roots.\n";
    if (argc == 2 && std::strcmp(argv[1], "--help") == 0) {
        std::cout << usage;
        return 0;
    }
    std::string log_path = "nfs-image-dedup.log";
    unsigned jobs = 16;
    std::vector<std::string> roots;
    bool apply = false, dry_run = false, options = true;
    bool progress = isatty(STDERR_FILENO);
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (options && arg == "--") options = false;
        else if (options && arg == "--apply") apply = true;
        else if (options && arg == "--dry-run") dry_run = true;
        else if (options && arg == "--log-file" && i + 1 < argc) log_path = argv[++i];
        else if (options && arg == "--progress") progress = true;
        else if (options && arg == "--no-progress") progress = false;
        else if (options && arg == "--jobs" && i + 1 < argc) {
            char* end;
            const long n = std::strtol(argv[++i], &end, 10);
            if (*end || n < 1 || n > 128) { std::cerr << "--jobs requires 1..128\n"; return 2; }
            jobs = static_cast<unsigned>(n);
        } else if (arg.empty() || (options && arg[0] == '-')) {
            std::cerr << usage;
            return 2;
        } else roots.push_back(arg);
    }
    if (roots.empty() || (apply && dry_run)) { std::cerr << usage; return 2; }
    try {
        return deduplicate(roots, jobs, apply, progress, log_path);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
