// common/hs_stack_key.cpp
#include "common/hs_stack_key.h"
#include "common/hs_release.h"

#include <cstddef>
#include <cstdint>

namespace hs::crash {
namespace {
using View = std::string_view;
constexpr auto npos = View::npos;

bool Digit(char c) { return c >= '0' && c <= '9'; }
bool Alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

bool Digits(View s) {
    for (char c : s) if (!Digit(c)) return false;
    return !s.empty();
}

std::uint32_t LineNumber(View s) {  // 0 means invalid
    if (!Digits(s)) return 0;
    std::uint32_t value = 0;
    for (char c : s) {
        const std::uint32_t d = c - '0';
        if (value > (999999999u - d) / 10) return 0;
        value = value * 10 + d;
    }
    return value;
}

bool Append(View path, View number, std::string& out) {
    const auto slash = path.find_last_of("/\\");
    const View name = path.substr(slash == npos ? 0 : slash + 1);
    const std::uint32_t line = LineNumber(number);
    if (!line || name.empty() || name.size() > 120) return false;
    for (char c : name)
        if (!Alpha(c) && !Digit(c) && c != '_' && c != '.' && c != '+' && c != '-')
            return false;
    const auto dot = name.rfind('.');
    if (dot == npos || dot == 0) return false;
    const View ext = name.substr(dot);
    for (View ok : {".cpp", ".cc", ".c", ".hpp", ".h", ".hxx", ".cxx", ".hh", ".inl"}) {
        if (ext != ok) continue;
        out.append(name).append(1, ':').append(std::to_string(line)).append(1, '\n');
        return true;
    }
    return false;
}

bool Gdb(View s, std::string& out) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.remove_suffix(1);
    if (s.empty() || s[0] != '#') return false;
    std::size_t i = 1;
    while (i < s.size() && Digit(s[i])) ++i;
    if (i == 1 || i == s.size() || s[i] != ' ') return false;
    const auto at = s.rfind(" at ");
    if (at == npos || at < i ||
        s.substr(i, at - i).find_first_not_of(" \t") == npos) return false;
    View path = s.substr(at + 4);
    auto colon = path.rfind(':');
    if (colon == npos) return false;
    View number = path.substr(colon + 1);
    if (!Digits(number)) return false;
    path = path.substr(0, colon);
    colon = path.rfind(':');
    if (colon != npos && Digits(path.substr(colon + 1))) {
        number = path.substr(colon + 1);
        path = path.substr(0, colon);
    }
    if (path.find_first_not_of(" \t") == npos) return false;
    return Append(path, number, out);
}

bool Windows(View s, std::string& out) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.remove_suffix(1);
    if (s.size() < 3 || !Alpha(s[0]) || s[1] != ':' || (s[2] != '\\' && s[2] != '/'))
        return false;
    for (auto end = s.find("): "); end != npos; end = s.find("): ", end + 1)) {
        auto begin = end;
        while (begin > 0 && Digit(s[begin - 1])) --begin;
        if (begin == end || begin < 2 || s[begin - 1] != '(' || s[begin - 2] != ' ')
            continue;
        const View symbol = s.substr(end + 3);
        if (symbol.find_first_not_of(" \t") == npos ||
            symbol == "(function-name not available)") return false;
        return Append(s.substr(0, begin - 2), s.substr(begin, end - begin), out);
    }
    return false;
}
}  // namespace

std::string StackKey(View report) noexcept {
    try {
        if (report.size() > 1048576 || report.find('\0') != npos) return {};
        std::string frames;
        std::size_t lines = 0, count = 0;
        for (std::size_t pos = 0; pos < report.size();) {
            const auto nl = report.find('\n', pos);
            const auto end = nl == npos ? report.size() : nl;
            View line = report.substr(pos, end - pos);
            pos = nl == npos ? report.size() : nl + 1;
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (++lines > 10000 || line.size() > 8192) return {};
            if ((Gdb(line, frames) || Windows(line, frames)) && ++count > 256) return {};
        }
        if (!count) return {};
        return hs::release::Sha256Hex(frames);
    } catch (...) {
        return {};
    }
}
}  // namespace hs::crash
