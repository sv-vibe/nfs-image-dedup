#pragma once

#include <string>
#include <sys/stat.h>

bool same_snapshot(const struct stat& a, const struct stat& b);

// A supplied snapshot identifies an image. Without one, require a directory.
struct stat grant_group_access(const std::string& path, mode_t bits, const struct stat* image);
