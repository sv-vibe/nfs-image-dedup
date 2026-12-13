#include "dedup.h"
#include "open_file.h"
#include <cstring>
#include <map>
#include <sstream>
#include <utility>

namespace {
using namespace dedup;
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

} // namespace

int deduplicate(const std::vector<std::string>& roots, unsigned jobs, bool apply, bool progress, const std::string& log_path) {
    using namespace dedup;
    Run run(jobs, apply, progress, log_path);
    run.log << (apply ? "apply" : "dry-run");
    for (const auto& root : roots) run.log << '\t' << escape(root);
    run.log << '\n';
    const auto start = std::chrono::steady_clock::now();
    const auto files = scan(roots, run);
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
