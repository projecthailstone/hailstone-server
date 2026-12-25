#include "common/hs_stack_key.h"
#include <sodium.h>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace hs::crash {
namespace {

bool IsHex(std::string_view s, size_t n) noexcept {
    return s.size() == n && s.find_first_not_of("0123456789abcdef") == s.npos;
}

bool IsAbsolute(std::string_view p) noexcept {
    if (p.empty() || p.find('\0') != p.npos) return false;
#ifdef _WIN32
    if (p.starts_with("\\\\.\\") || p.starts_with("\\\\?\\")) return false;
    if (p.starts_with("\\\\")) return true;
    return p.size() >= 3 && p[1] == ':' && (p[2] == '\\' || p[2] == '/') &&
           ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z'));
#else
    return p[0] == '/';
#endif
}

bool IsStackPath(std::string_view p) noexcept {
    if (!IsAbsolute(p)) return false;
#ifdef _WIN32
    const auto pos = p.find_last_of("/\\");
#else
    const auto pos = p.find_last_of('/');
#endif
    const auto b = p.substr(pos + 1);
    return b.size() == 42 && b.starts_with("stack-") && b.ends_with(".key") &&
           IsHex(b.substr(6, 32), 32);
}

#ifdef _WIN32
std::wstring Widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                                      static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n > 0 ? n : 0, L'\0');
    if (n > 0)
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                            static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool MarkDelete(HANDLE h) noexcept {
    FILE_DISPOSITION_INFO d{TRUE};
    return SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof(d)) != 0;
}
#endif

}  // namespace

std::string NewStackPath(const std::string& state_dir) noexcept {
    try {
        if (!IsAbsolute(state_dir) || sodium_init() < 0) return {};
        unsigned char rnd[16];
        char hex[33];
        randombytes_buf(rnd, sizeof(rnd));
        sodium_bin2hex(hex, sizeof(hex), rnd, sizeof(rnd));
        std::string p = state_dir;
#ifdef _WIN32
        if (p.back() != '\\' && p.back() != '/') p += '\\';
#else
        if (p.back() != '/') p += '/';
#endif
        p += "stack-";
        p += hex;
        p += ".key";
        return p;
    } catch (...) {
        return {};
    }
}

std::string StackIdFromPath(const std::string& path) noexcept {
    try {
        if (!IsStackPath(path)) return {};
#ifdef _WIN32
        const auto pos = path.find_last_of("/\\");
#else
        const auto pos = path.find_last_of('/');
#endif
        return path.substr(pos + 7, 32);
    } catch (...) {
        return {};
    }
}

bool StackPathMatchesState(const std::string& state_dir, const std::string& path, const std::string& id) noexcept {
    try {
        if (!IsAbsolute(state_dir) || !IsHex(id, 32) || StackIdFromPath(path) != id) return false;
        return std::filesystem::path(path).parent_path().lexically_normal() ==
               std::filesystem::path(state_dir).lexically_normal();
    } catch (...) {
        return false;
    }
}

void WriteStackKey(const std::string& path, std::string_view key) noexcept {
    try {
        if (!IsStackPath(path) || !IsHex(key, 64)) return;
#ifdef _WIN32
        const std::wstring w = Widen(path);
        if (w.empty()) return;
        HANDLE h = CreateFileW(w.c_str(), GENERIC_WRITE | DELETE, 0, nullptr,
                               CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        DWORD n = 0;
        if (!WriteFile(h, key.data(), 64, &n, nullptr) || n != 64) MarkDelete(h);
        CloseHandle(h);
#else
        const int fd = ::open(path.c_str(),
            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) return;
        bool ok = ::fchmod(fd, 0600) == 0;
        size_t done = 0;
        while (ok && done < key.size()) {
            const ssize_t n = ::write(fd, key.data() + done, key.size() - done);
            if (n > 0) done += static_cast<size_t>(n);
            else if (!(n < 0 && errno == EINTR)) ok = false;
        }
        if (::close(fd) != 0) ok = false;
        if (!ok) ::unlink(path.c_str());
#endif
    } catch (...) {
    }
}

std::string TakeStackKey(const std::string& path) noexcept {
    try {
        if (!IsStackPath(path)) return {};
        char buf[65];  // one extra byte detects oversize content
        size_t len = 0;
        bool ok = true;
#ifdef _WIN32
        const std::wstring w = Widen(path);
        if (w.empty()) return {};
        // Share mode 0: one taker. Directories fail to open without BACKUP_SEMANTICS.
        HANDLE h = CreateFileW(w.c_str(), GENERIC_READ | DELETE, 0, nullptr,
                               OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE) return {};
        BY_HANDLE_FILE_INFORMATION info{};
        if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &info) ||
            (info.dwFileAttributes &
             (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
            !MarkDelete(h)) {
            CloseHandle(h);
            return {};
        }
        while (ok && len < sizeof(buf)) {
            DWORD n = 0;
            ok = ReadFile(h, buf + len, static_cast<DWORD>(sizeof(buf) - len), &n, nullptr) != 0;
            if (n == 0) break;
            len += n;
        }
        CloseHandle(h);
#else
        const int fd = ::open(path.c_str(),
            O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
        if (fd < 0) return {};
        struct stat st;
        // Only the caller whose unlink succeeds may consume the key.
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || ::unlink(path.c_str()) != 0) {
            ::close(fd);
            return {};
        }
        while (len < sizeof(buf)) {
            const ssize_t n = ::read(fd, buf + len, sizeof(buf) - len);
            if (n > 0) len += static_cast<size_t>(n);
            else if (n == 0) break;
            else if (errno != EINTR) { ok = false; break; }
        }
        ::close(fd);
#endif
        if (!ok || !IsHex({buf, len}, 64)) return {};
        return std::string(buf, len);
    } catch (...) {
        return {};
    }
}

#ifdef _WIN32
namespace {

std::string GetNodeStackPath() {
    wchar_t buf[MAX_PATH] = {};
    const DWORD n = ::GetEnvironmentVariableW(L"HS_NODE_STACK_PATH", buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    const int len = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, buf,
        static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string result(static_cast<std::size_t>(len), '\0');
    if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, buf, static_cast<int>(n),
            result.data(), len, nullptr, nullptr) != len) return {};
    return result;
}

} // namespace
#endif

void SaveStackKey(std::string_view report) noexcept {
    try {
#ifdef _WIN32
        const auto path = GetNodeStackPath();
        if (path.empty()) return;
#else
        const char* path = std::getenv("HS_NODE_STACK_PATH");
        if (!path || !*path) return;
#endif
        const auto key = StackKey(report);
        if (!key.empty()) WriteStackKey(path, key);
    } catch (...) {}
}

}  // namespace hs::crash
