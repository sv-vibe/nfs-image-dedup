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
    const bool help = argc == 2 && std::strcmp(argv[1], "--help") == 0;
    (help ? std::cout : std::cerr) << "Usage: nfs-image-dedup --probe DIR\n"
        << "Test whole-file reflink support using two temporary files in DIR.\n";
    return help ? 0 : 2;
}
