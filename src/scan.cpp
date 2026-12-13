#include "permissions.h"
#include "run.h"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <memory>
#include <set>
#include <unistd.h>
#include <unordered_set>
#include <utility>

namespace dedup {
namespace {
using Identity = std::pair<dev_t, ino_t>;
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

}

std::vector<File> scan(const std::vector<std::string>& roots, Run& run) {
    return Scanner(run).scan(roots);
}
} // namespace dedup
