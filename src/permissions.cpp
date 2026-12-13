#include "permissions.h"

#include <cerrno>
#include <endian.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <system_error>
#include <sys/xattr.h>
#include <unistd.h>

namespace {
void fail(int code, const char* operation) {
    throw std::system_error(code, std::generic_category(), operation);
}

bool same_time(timespec a, timespec b) {
    return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

struct Descriptor {
    int fd;
    ~Descriptor() { close(fd); }
};

// chmod changes the mask on extended POSIX ACLs. Grant the owning group its
// requested bits without enabling previously masked rights on named entries.
bool handle_acl(const char* pinned, unsigned needed) {
    static const char name[] = "system.posix_acl_access";
    thread_local struct {
        posix_acl_xattr_header header;
        posix_acl_xattr_entry entries[(XATTR_SIZE_MAX - sizeof(header)) / sizeof(posix_acl_xattr_entry)];
    } acl;
    const ssize_t size = getxattr(pinned, name, &acl, sizeof(acl));
    if (size < 0) {
        if (errno == ENODATA || errno == EOPNOTSUPP) return false;
        fail(errno, "get access ACL");
    }
    if (size < static_cast<ssize_t>(sizeof(acl.header)) ||
        (size - sizeof(acl.header)) % sizeof(acl.entries[0]) ||
        le32toh(acl.header.a_version) != POSIX_ACL_XATTR_VERSION)
        fail(EINVAL, "invalid access ACL");
    const size_t count = (size - sizeof(acl.header)) / sizeof(acl.entries[0]);
    posix_acl_xattr_entry* group = nullptr;
    posix_acl_xattr_entry* mask = nullptr;
    for (size_t i = 0; i < count; ++i) {
        auto& entry = acl.entries[i];
        if (le16toh(entry.e_tag) == ACL_GROUP_OBJ) group = &entry;
        if (le16toh(entry.e_tag) == ACL_MASK) mask = &entry;
    }
    if (!group) fail(EINVAL, "missing owning group in ACL");
    const unsigned old_mask = mask ? le16toh(mask->e_perm) : 7;
    const unsigned old_group = le16toh(group->e_perm);
    if ((old_group & old_mask & needed) == needed) return true;
    const unsigned newly_enabled = needed & ~old_mask;
    for (size_t i = 0; i < count && newly_enabled; ++i) {
        auto& entry = acl.entries[i];
        const unsigned tag = le16toh(entry.e_tag);
        if (tag == ACL_USER || tag == ACL_GROUP)
            entry.e_perm = htole16(le16toh(entry.e_perm) & ~newly_enabled);
    }
    group->e_perm = htole16(old_group | needed);
    if (mask) mask->e_perm = htole16(old_mask | needed);
    if (setxattr(pinned, name, &acl, size, XATTR_REPLACE) < 0) fail(errno, "set access ACL");
    return true;
}
}

bool same_snapshot(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           same_time(a.st_mtim, b.st_mtim) && same_time(a.st_ctim, b.st_ctim);
}

struct stat grant_group_access(const std::string& path, mode_t bits, const struct stat* image) {
    // O_PATH pins even a mode-000 inode. chmod and xattrs through procfs act on
    // that descriptor on older Debian kernels without following a replacement.
    Descriptor item{open(path.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC)};
    if (item.fd < 0) fail(errno, "open for group access");
    struct stat st;
    if (fstat(item.fd, &st) < 0) fail(errno, "fstat");
    if (image ? (!S_ISREG(st.st_mode) || !same_snapshot(st, *image)) : !S_ISDIR(st.st_mode))
        fail(ESTALE, "path changed before permission repair");
    const auto pinned = "/proc/self/fd/" + std::to_string(item.fd);
    if (!handle_acl(pinned.c_str(), bits >> 3)) {
        if ((st.st_mode & bits) == bits) return st;
        if (chmod(pinned.c_str(), (st.st_mode & 07777) | bits) < 0) fail(errno, "chmod");
    }
    if (fstat(item.fd, &st) < 0) fail(errno, "fstat after permission repair");
    return st;
}
