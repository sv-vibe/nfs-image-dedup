#include "dedup.h"
#include "permissions.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <thread>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <future>
#include <fstream>
#include <sstream>
#include <iostream>
#include <linux/fs.h>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <system_error>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>
#include <utility>

namespace {
using Identity = std::pair<dev_t, ino_t>;
struct File {
    std::string path;
    struct stat snapshot;
};
using Group = std::vector<const File*>;
using Groups = std::vector<Group>;

std::string escape(const std::string& path) {
    std::string out;
    for (unsigned char c : path) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 32 || c == 127) {
            static const char hex[] = "0123456789abcdef";
            out += "\\x"; out += hex[c / 16]; out += hex[c % 16];
        } else out += static_cast<char>(c);
    }
    return out;
}

struct Run {
    std::ofstream log;
    unsigned jobs;
    bool apply;
    std::atomic<uint64_t> bytes{0};
    size_t errors = 0, duplicates = 0, cloned = 0;
    std::mutex output;
    const bool show_progress;
    std::atomic<size_t> completed{0}, scanned_images{0};
    const char* phase = nullptr;
    size_t total = 0;
    std::condition_variable wake;
    bool stopping = false;
    std::thread display;

    Run(unsigned threads, bool write, bool progress, const std::string& log_path)
        : log(log_path, std::ios::app), jobs(threads), apply(write), show_progress(progress) {
        if (!log) throw std::runtime_error("Cannot open log file: " + log_path);
        if (show_progress) display = std::thread([this] {
            std::unique_lock<std::mutex> lock(output);
            while (!wake.wait_for(lock, std::chrono::milliseconds(200), [this] { return stopping; }))
                if (phase) draw();
        });
    }

    ~Run() {
        if (!display.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(output);
            stopping = true;
        }
        wake.notify_one();
        display.join();
    }

    void draw() const { // Called with output locked.
        const size_t n = completed.load(std::memory_order_relaxed);
        std::string bar(20, '-');
        if (total) std::fill_n(bar.begin(), bar.size() * n / total, '#');
        else bar[n % bar.size()] = '>';
        std::cerr << '\r' << phase << " [" << bar << "] " << n;
        if (total) std::cerr << "/" << total;
        else std::cerr << " dirs, " << scanned_images.load(std::memory_order_relaxed) << " images";
        std::cerr << "  " << bytes.load(std::memory_order_relaxed) << " B read" << std::flush;
    }

    void begin(const char* name, size_t count = 0) {
        if (!show_progress) return;
        std::lock_guard<std::mutex> lock(output);
        phase = name;
        total = count;
        completed.store(0, std::memory_order_relaxed);
        draw();
    }

    void tick() {
        if (show_progress) completed.fetch_add(1, std::memory_order_relaxed);
    }

    void finish() {
        if (!show_progress) return;
        std::lock_guard<std::mutex> lock(output);
        if (phase) { draw(); std::cerr << '\n'; phase = nullptr; }
    }

    void error(const std::string& detail) {
        std::lock_guard<std::mutex> lock(output);
        ++errors;
        log << detail << '\n';
    }
};

template<class Work>
void parallel(size_t count, unsigned limit, Work work) {
    if (!count) return;
    const size_t workers = std::min<size_t>(count, limit);
    std::atomic<size_t> next{0};
    auto consume = [&] {
        for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < count;)
            work(i);
    };
    std::vector<std::future<void>> threads;
    for (size_t i = 1; i < workers; ++i)
        threads.push_back(std::async(std::launch::async, consume));
    consume();
    for (auto& thread : threads) thread.get();
}

std::system_error file_error(int code, const std::string& path, const char* operation) {
    return std::system_error(code, std::generic_category(), escape(path) + " (" + operation + ")");
}

bool image_name(const char* name) {
    const char* dot = std::strrchr(name, '.');
    if (!dot) return false;
    static const std::unordered_set<std::string> extensions{
        "avif","bmp","cr2","cr3","dng","gif","heic","heif","ico","jpe","jpeg","jpg",
        "jxl","nef","orf","pbm","pgm","png","pnm","ppm","raf","raw","rw2","arw",
        "svg","tif","tiff","webp"};
    std::string ext(dot + 1);
    for (char& c : ext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return extensions.count(ext) != 0;
}

struct Entries {
    std::vector<std::string> directories;
    std::vector<File> files;
};

class Scanner {
public:
    explicit Scanner(Run& run) : run_(run) {}

    std::vector<File> scan(const std::vector<std::string>& roots) {
        auto dirs = roots;
        std::set<std::string> image_dirs;
        std::map<Identity, File> files;
        run_.begin("Scan");
        bool scanning_roots = true;
        while (!dirs.empty()) {
            std::vector<Entries> batches(dirs.size());
            parallel(dirs.size(), run_.jobs, [&](size_t i) {
                try { list(dirs[i], batches[i], scanning_roots); }
                catch (const std::system_error& e) { run_.error(e.what()); }
                run_.tick();
            });
            if (run_.apply) {
                for (size_t i = 0; i < dirs.size(); ++i)
                    if (!batches[i].files.empty()) image_dirs.insert(dirs[i]);
            }
            scanning_roots = false;
            dirs.clear();
            for (auto& batch : batches) {
                for (auto& dir : batch.directories) dirs.push_back(std::move(dir));
                for (auto& file : batch.files) {
                    const auto& st = file.snapshot;
                    auto& saved = files[{st.st_dev, st.st_ino}];
                    if (saved.path.empty() || file.path < saved.path) saved = std::move(file);
                }
            }
        }
        run_.finish();
        std::vector<File> result;
        result.reserve(files.size());
        for (auto& entry : files) result.push_back(std::move(entry.second));
        if (run_.apply && !result.empty()) {
            repair_directories(image_dirs, roots);
            run_.begin("Image access", result.size());
            parallel(result.size(), run_.jobs, [&](size_t i) {
                auto& file = result[i];
                try { file.snapshot = grant_group_access(file.path, S_IRGRP | S_IWGRP, &file.snapshot); }
                catch (const std::system_error& e) { run_.error(escape(file.path) + ": " + e.what()); }
                run_.tick();
            });
            run_.finish();
            result.erase(std::remove_if(result.begin(), result.end(),
                [](const File& file) { return !file.snapshot.st_size; }), result.end());
        }
        return result;
    }

private:
    Run& run_;
    std::set<Identity> visited_;
    std::mutex mutex_;

    static std::string parent(const std::string& path) {
        const auto i = path.rfind('/');
        if (i == std::string::npos) return ".";
        return i == 0 ? "/" : path.substr(0, i);
    }

    void repair_directories(const std::set<std::string>& leaves, const std::vector<std::string>& roots) {
        std::map<std::string, std::string> input_names;
        std::set<std::string> boundaries;
        for (auto root : roots) {
            while (root.size() > 1 && root.back() == '/') root.pop_back();
            struct stat st;
            if (lstat(root.c_str(), &st) < 0 || !S_ISDIR(st.st_mode)) continue;
            std::unique_ptr<char, decltype(&free)> resolved(realpath(root.c_str(), nullptr), free);
            if (resolved) {
                input_names.emplace(root, resolved.get());
                boundaries.insert(resolved.get());
            }
        }
        // Include directories traversed by user-supplied paths containing ".."
        // or intermediate symlinks, as well as the resolved path's ancestors.
        std::set<std::string> spellings;
        std::map<std::string, bool> paths;
        auto add_spelling = [&](std::string path) {
            while (spellings.insert(path).second) {
                std::unique_ptr<char, decltype(&free)> resolved(realpath(path.c_str(), nullptr), free);
                if (resolved) {
                    std::string dir(resolved.get());
                    while (paths.emplace(dir, false).second && dir != "/") dir = parent(dir);
                } else {
                    const int err = errno;
                    run_.error(file_error(err, path, "resolve image directory").what());
                }
                if (path == "/" || path == ".") break;
                path = parent(path);
            }
        };
        for (const auto& path : leaves) add_spelling(path);
        for (const auto& input : input_names)
            if (paths.count(input.second)) add_spelling(input.first);
        run_.begin("Directory access", paths.size());
        // Absolute paths sort parent first. Outside the roots, only traversal
        // is requested; listing or modifying those directories is unnecessary.
        for (auto& entry : paths) {
            const auto& path = entry.first;
            entry.second = boundaries.count(path) || (path != "/" && paths.at(parent(path)));
            const mode_t bits = S_IXGRP | (entry.second ? S_IRGRP : 0);
            try { grant_group_access(path, bits, nullptr); }
            catch (const std::system_error& e) { run_.error(escape(path) + ": " + e.what()); }
            run_.tick();
        }
        run_.finish();
    }

    void list(std::string path, Entries& out, bool resolve_root) {
        while (path.size() > 1 && path.back() == '/') path.pop_back();
        const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
        if (fd < 0) throw file_error(errno, path, "open directory");
        DIR* stream = fdopendir(fd);
        if (!stream) {
            const int err = errno;
            close(fd);
            throw file_error(err, path, "fdopendir");
        }
        struct Closer { void operator()(DIR* d) const { closedir(d); } };
        std::unique_ptr<DIR, Closer> dir(stream);
        struct stat st;
        if (fstat(fd, &st) < 0) throw file_error(errno, path, "fstat");
        if (resolve_root) {
            std::unique_ptr<char, decltype(&free)> resolved(realpath(path.c_str(), nullptr), free);
            if (!resolved) throw file_error(errno, path, "resolve root");
            path = resolved.get();
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!visited_.emplace(st.st_dev, st.st_ino).second) return;
        }
        const std::string prefix = path.back() == '/' ? path : path + "/";
        for (;;) {
            errno = 0;
            const dirent* item = readdir(stream);
            if (!item) {
                if (errno) throw file_error(errno, path, "readdir");
                break;
            }
            const char* name = item->d_name;
            if (!std::strcmp(name, ".") || !std::strcmp(name, "..")) continue;
            if (item->d_type == DT_DIR) { out.directories.push_back(prefix + name); continue; }
            if (item->d_type != DT_UNKNOWN && (item->d_type != DT_REG || !image_name(name))) continue;
            if (fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW) < 0) {
                const int err = errno;
                run_.error(file_error(err, prefix + name, "fstatat").what());
                continue;
            }
            if (S_ISDIR(st.st_mode)) out.directories.push_back(prefix + name);
            else if (S_ISREG(st.st_mode) && (st.st_size > 0 || run_.apply) && image_name(name)) {
                out.files.push_back({prefix + name, st});
                if (run_.show_progress) run_.scanned_images.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
};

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
constexpr size_t sample = 4096;

uint64_t mix(uint64_t hash, const char* data, size_t length) {
    // Fingerprints only partition candidates. Every match gets a byte comparison.
    const uint64_t prime = 1099511628211ULL;
    while (length >= sizeof(uint64_t)) {
        uint64_t word;
        std::memcpy(&word, data, sizeof(word));
        hash = (hash ^ word) * prime;
        data += sizeof(word);
        length -= sizeof(word);
    }
    while (length--) hash = (hash ^ static_cast<unsigned char>(*data++)) * prime;
    return hash;
}

uint64_t fingerprint(const File& file, bool full, Run& run) {
    OpenFile input(file, O_RDONLY);
    thread_local std::vector<char> buffer(block);
    uint64_t hash = 14695981039346656037ULL;
    const off_t end = file.snapshot.st_size;
    // Sparse probes on a cold NFS mount should not pull intervening pages into cache.
    if (!full && end > 2 * off_t(sample))
        posix_fadvise(input.fd, 0, 0, POSIX_FADV_RANDOM);
    for (off_t pos = 0; pos < end;) {
        size_t length = std::min<off_t>(full ? block : sample, end - pos);
        input.read_at(buffer.data(), length, pos, run);
        hash = mix(hash, buffer.data(), length);
        pos += length;
        if (!full) pos = std::max<off_t>(pos, end - static_cast<off_t>(sample));
    }
    input.check();
    return hash;
}

Groups refine(const Groups& groups, bool full, Run& run) {
    struct Task { size_t group; const File* file; uint64_t hash; };
    std::vector<Task> tasks;
    Groups result;
    for (size_t i = 0; i < groups.size(); ++i) {
        const auto& group = groups[i];
        // Small buckets cost less to compare directly. Small files are already fully sampled.
        if (full && (group.size() < 8 || group.front()->snapshot.st_size <= 2 * off_t(sample))) {
            result.push_back(group);
            continue;
        }
        for (auto file : group) tasks.push_back({i, file, 0});
    }
    if (!tasks.empty()) run.begin(full ? "Hash" : "Sample", tasks.size());
    parallel(tasks.size(), run.jobs, [&](size_t i) {
        auto& task = tasks[i];
        try { task.hash = fingerprint(*task.file, full, run); }
        catch (const std::system_error& e) { run.error(e.what()); task.file = nullptr; }
        run.tick();
    });
    run.finish();
    std::map<std::pair<size_t, uint64_t>, Group> buckets;
    for (auto& task : tasks)
        if (task.file) buckets[{task.group, task.hash}].push_back(task.file);
    for (auto& bucket : buckets)
        if (bucket.second.size() > 1) result.push_back(std::move(bucket.second));
    return result;
}

enum class Match { different, duplicate, cloned, error };

Match compare(const File& first, const File& other, Run& run) {
    OpenFile source(first, O_RDONLY), candidate(other, O_RDONLY);
    thread_local std::vector<char> left(block), right(block);
    const off_t end = first.snapshot.st_size;
    for (off_t pos = 0; pos < end;) {
        size_t length = std::min<off_t>(block, end - pos);
        source.read_at(left.data(), length, pos, run);
        candidate.read_at(right.data(), length, pos, run);
        if (std::memcmp(left.data(), right.data(), length)) return Match::different;
        pos += length;
    }
    candidate.check();
    source.check();
    if (!run.apply) return Match::duplicate;
    OpenFile dest(other, O_WRONLY);
    if (ioctl(dest.fd, FICLONE, source.fd) < 0) {
        const int err = errno;
        run.error(file_error(err, other.path, "FICLONE").what());
        return Match::duplicate;
    }
    return Match::cloned;
}

void verify(Groups groups, Run& run) {
    for (auto& group : groups)
        std::sort(group.begin(), group.end(), [](const File* a, const File* b) { return a->path < b->path; });

    // Compare each bucket against one representative in parallel. Distinct contents
    // sharing a fingerprint form a smaller bucket for the next pass.
    while (!groups.empty()) {
        struct Pair { size_t group; const File* other; Match match; };
        std::vector<Pair> pairs;
        for (size_t g = 0; g < groups.size(); ++g)
            for (size_t i = 1; i < groups[g].size(); ++i)
                pairs.push_back({g, groups[g][i], Match::error});
        run.begin("Verify", pairs.size());
        parallel(pairs.size(), run.jobs, [&](size_t i) {
            Pair& p = pairs[i];
            try { p.match = compare(*groups[p.group].front(), *p.other, run); }
            catch (const std::system_error& e) { run.error(e.what()); }
            run.tick();
        });
        run.finish();
        Groups remaining(groups.size());
        for (auto& p : pairs) {
            if (p.match == Match::different) remaining[p.group].push_back(p.other);
            if (p.match == Match::duplicate || p.match == Match::cloned) {
                ++run.duplicates;
                const bool cloned = p.match == Match::cloned;
                if (cloned) ++run.cloned;
                std::ostringstream report;
                report << (cloned ? "cloned" : "duplicate") << '\t'
                          << escape(groups[p.group].front()->path) << '\t' << escape(p.other->path) << '\n';
                run.log << report.str();
                std::cout << report.str();
            }
        }
        groups.clear();
        for (auto& group : remaining)
            if (group.size() > 1) groups.push_back(std::move(group));
    }
}
} // namespace

int deduplicate(const std::vector<std::string>& roots, unsigned jobs, bool apply, bool progress, const std::string& log_path) {
    Run run(jobs, apply, progress, log_path);
    run.log << (apply ? "apply" : "dry-run");
    for (const auto& root : roots) run.log << '\t' << escape(root);
    run.log << '\n';
    const auto start = std::chrono::steady_clock::now();
    const auto files = Scanner(run).scan(roots);
    Groups groups;
    {
        std::map<std::pair<dev_t, off_t>, Group> sizes;
        for (const auto& file : files)
            sizes[{file.snapshot.st_dev, file.snapshot.st_size}].push_back(&file);
        for (auto& entry : sizes)
            if (entry.second.size() > 1) groups.push_back(std::move(entry.second));
    }
    groups = refine(groups, false, run);
    groups = refine(groups, true, run);
    verify(std::move(groups), run);
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::ostringstream summary;
    summary << "images=" << files.size() << " duplicates=" << run.duplicates << " cloned=" << run.cloned
              << " bytes_read=" << run.bytes.load() << " seconds=" << elapsed << " errors=" << run.errors << '\n';
    run.log << summary.str();
    run.log.close();
    std::cerr << summary.str();
    if (!run.log) throw std::runtime_error("Cannot write log file: " + log_path);
    return run.errors ? 1 : 0;
}
