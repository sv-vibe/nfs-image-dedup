#pragma once

#include <string>
#include <vector>

int deduplicate(const std::vector<std::string>& roots, unsigned jobs, bool apply, bool progress, const std::string& log_path);
