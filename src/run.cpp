#include "run.h"
#include <sstream>

namespace dedup {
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

std::system_error file_error(int code, const std::string& path, const char* operation) {
    return std::system_error(code, std::generic_category(), escape(path) + " (" + operation + ")");
}

void Run::report_pair(const File& first, const File& other, bool cloned) {
    ++duplicates;
    if (cloned) ++this->cloned;
    std::ostringstream report;
    report << (cloned ? "cloned" : "duplicate") << '\t'
              << escape(first.path) << '\t' << escape(other.path) << '\n';
    log << report.str();
    std::cout << report.str();
}
} // namespace dedup
