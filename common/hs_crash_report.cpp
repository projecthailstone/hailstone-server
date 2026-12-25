#include "common/hs_crash_report.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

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
constexpr std::size_t kMaxBytes = 1024 * 1024;

bool ValidId(std::string_view id) noexcept
{
	return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos;
}

#ifdef _WIN32
bool FinalHandlePath(HANDLE handle, std::wstring& path)
{
	const DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
	const DWORD needed = GetFinalPathNameByHandleW(handle, nullptr, 0, flags);
	if (!needed) return false;
	path.resize(needed);
	const DWORD written = GetFinalPathNameByHandleW(handle, path.data(), needed, flags);
	if (!written || written >= needed) {
		path.clear();
		return false;
	}
	path.resize(written);
	return true;
}

bool HandleIsDirectChild(HANDLE child, HANDLE directory, std::wstring_view filename)
{
	std::wstring child_path;
	std::wstring directory_path;
	if (!FinalHandlePath(child, child_path) || !FinalHandlePath(directory, directory_path)) return false;
	if (!directory_path.empty() && directory_path.back() != L'\\' && directory_path.back() != L'/')
		directory_path.push_back(L'\\');
	directory_path.append(filename);
	return CompareStringOrdinal(child_path.c_str(), -1, directory_path.c_str(), -1, TRUE) == CSTR_EQUAL;
}
#endif

} // namespace

bool ReadCrashReport(std::string_view server_dir, std::string_view id, std::string& text, bool& truncated) noexcept
{
	text.clear();
	truncated = false;
	if (server_dir.empty() || server_dir.find('\0') != server_dir.npos || !ValidId(id)) return false;
	try {
		const std::string filename = "crash-" + std::string(id) + ".log";
#ifdef _WIN32
		const auto root = std::filesystem::path(std::string(server_dir));
		const auto logs = root / "logs";
		const auto crashes = logs / "crashes";
		const DWORD directory_sharing = FILE_SHARE_READ | FILE_SHARE_WRITE;
		const DWORD file_sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
		HANDLE root_dir = CreateFileW(root.c_str(), FILE_READ_ATTRIBUTES, directory_sharing, nullptr, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS, nullptr);
		if (root_dir == INVALID_HANDLE_VALUE) return false;
		HANDLE logs_dir = CreateFileW(logs.c_str(), FILE_READ_ATTRIBUTES, directory_sharing, nullptr, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (logs_dir == INVALID_HANDLE_VALUE) { CloseHandle(root_dir); return false; }
		BY_HANDLE_FILE_INFORMATION dir_info{};
		const bool logs_safe = GetFileType(logs_dir) == FILE_TYPE_DISK && GetFileInformationByHandle(logs_dir, &dir_info) &&
			(dir_info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(dir_info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
			HandleIsDirectChild(logs_dir, root_dir, L"logs");
		if (!logs_safe) { CloseHandle(logs_dir); CloseHandle(root_dir); return false; }
		HANDLE crashes_dir = CreateFileW(crashes.c_str(), FILE_READ_ATTRIBUTES, directory_sharing, nullptr, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (crashes_dir == INVALID_HANDLE_VALUE) { CloseHandle(logs_dir); CloseHandle(root_dir); return false; }
		const bool crashes_safe = GetFileType(crashes_dir) == FILE_TYPE_DISK && GetFileInformationByHandle(crashes_dir, &dir_info) &&
			(dir_info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(dir_info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
			HandleIsDirectChild(crashes_dir, logs_dir, L"crashes");
		if (!crashes_safe) { CloseHandle(crashes_dir); CloseHandle(logs_dir); CloseHandle(root_dir); return false; }
		const auto path = crashes / filename;
		HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, file_sharing, nullptr, OPEN_EXISTING,
			FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (file == INVALID_HANDLE_VALUE) {
			CloseHandle(crashes_dir);
			CloseHandle(logs_dir);
			CloseHandle(root_dir);
			return false;
		}
		BY_HANDLE_FILE_INFORMATION info{};
		const bool safe = GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
			!(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
			info.nNumberOfLinks == 1 && HandleIsDirectChild(file, crashes_dir, std::filesystem::path(filename).wstring());
		CloseHandle(crashes_dir);
		CloseHandle(logs_dir);
		CloseHandle(root_dir);
		if (!safe) {
			CloseHandle(file);
			return false;
		}
		std::array<char, 65536> buffer{};
		for (;;) {
			DWORD got = 0;
			const auto room = kMaxBytes + 1 - text.size();
			if (!room) { truncated = true; break; }
			if (!ReadFile(file, buffer.data(), static_cast<DWORD>(std::min(room, buffer.size())), &got, nullptr)) {
				CloseHandle(file);
				text.clear();
				return false;
			}
			if (!got) break;
			text.append(buffer.data(), got);
			if (text.size() > kMaxBytes) { text.resize(kMaxBytes); truncated = true; break; }
		}
		CloseHandle(file);
#else
		const std::string root(server_dir);
		const int root_fd = ::open(root.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY);
		if (root_fd < 0) return false;
		const int logs_fd = ::openat(root_fd, "logs", O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
		::close(root_fd);
		if (logs_fd < 0) return false;
		const int dir = ::openat(logs_fd, "crashes", O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
		::close(logs_fd);
		if (dir < 0) return false;
		const int file = ::openat(dir, filename.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
		::close(dir);
		if (file < 0) return false;
		struct stat info{};
		if (::fstat(file, &info) != 0 || !S_ISREG(info.st_mode) || info.st_nlink != 1) {
			::close(file);
			return false;
		}
		std::array<char, 65536> buffer{};
		for (;;) {
			const auto room = kMaxBytes + 1 - text.size();
			if (!room) { truncated = true; break; }
			const auto got = ::read(file, buffer.data(), std::min(room, buffer.size()));
			if (got == 0) break;
			if (got < 0) {
				if (errno == EINTR) continue;
				::close(file);
				text.clear();
				return false;
			}
			text.append(buffer.data(), static_cast<std::size_t>(got));
			if (text.size() > kMaxBytes) { text.resize(kMaxBytes); truncated = true; break; }
		}
		::close(file);
#endif
		return true;
	} catch (...) {
		text.clear();
		truncated = false;
		return false;
	}
}

} // namespace hs::crash
