#include "open_file.h"
#include "run.h"
#include <cstring>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <utility>

namespace dedup {
namespace {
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
                run.report_pair(*groups[p.group].front(), *p.other, p.match == Match::cloned);
            }
        }
        groups.clear();
        for (auto& group : remaining)
            if (group.size() > 1) groups.push_back(std::move(group));
    }
}
} // namespace dedup
