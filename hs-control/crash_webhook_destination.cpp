#include "hs-control/crash_webhook_destination.h"
#include "hs-control/auth/crypto.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <mutex>
#include <string>

#ifndef _WIN32
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace hs::control {
namespace {

constexpr std::string_view kPrefix = "https://discord.com/api/webhooks/";
constexpr std::string_view kTempPrefix = ".hs-crash-webhook-";
constexpr std::size_t kMaxUrlBytes = 512;
std::atomic<unsigned> g_temp_sequence{0};
std::mutex g_destination_mutex;

#ifndef _WIN32
constexpr mode_t kFileMode = 0600;
#if defined(O_PATH)
constexpr int kDirectoryTraverse = O_PATH;
#elif defined(O_SEARCH)
constexpr int kDirectoryTraverse = O_SEARCH;
#else
constexpr int kDirectoryTraverse = O_RDONLY;
#endif
bool WriteAll(int fd, std::string_view data) noexcept
{
	std::size_t offset = 0;
	while (offset < data.size()) {
		const ssize_t written = ::write(fd, data.data() + offset, data.size() - offset);
		if (written < 0 && errno == EINTR) continue;
		if (written <= 0) return false;
		offset += static_cast<std::size_t>(written);
	}
	return true;
}

bool SafeDestination(const struct stat& info) noexcept
{
	return S_ISREG(info.st_mode) && info.st_uid == ::geteuid() && info.st_nlink == 1 &&
	       (info.st_mode & 07777) == kFileMode;
}

bool ReservedDestinationBasename(std::string_view name) noexcept
{
	if (name.size() < kTempPrefix.size()) return false;
	for (std::size_t i = 0; i < kTempPrefix.size(); ++i) {
		char c = name[i];
		if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
		if (c != kTempPrefix[i]) return false;
	}
	return true;
}

bool SplitPath(std::string_view path, std::string& parent, std::string& base)
{
	if (path.empty() || path.front() != '/' || path.find('\0') != path.npos ||
	    (path.size() > 1 && path.back() == '/')) return false;
	while (path.size() > 1 && path.back() == '/') path.remove_suffix(1);
	const auto slash = path.find_last_of('/');
	if (slash == path.npos) return false;
	base.assign(path.substr(slash + 1));
	if (base.empty() || base == "." || base == ".." || base.find('/') != base.npos ||
	    ReservedDestinationBasename(base)) return false;
	parent.assign(slash == 0 ? "/" : path.substr(0, slash));
	return true;
}

// Walk from / so no component of the configured parent can redirect through a symlink.
int OpenPrivateParent(const std::string& path) noexcept
{
	int current = ::open("/", kDirectoryTraverse | O_DIRECTORY | O_CLOEXEC);
	if (current < 0) return -1;
	try {
	std::size_t begin = 1;
	while (begin < path.size()) {
		const auto end = path.find('/', begin);
		const auto length = (end == std::string::npos ? path.size() : end) - begin;
		if (length == 0) {
			begin = end == std::string::npos ? path.size() : end + 1;
			continue;
		}
		const std::string component = path.substr(begin, length);
		if (component == "." || component == "..") { ::close(current); return -1; }
		const int next = ::openat(current, component.c_str(), kDirectoryTraverse | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		::close(current);
		if (next < 0) return -1;
		current = next;
		begin = end == std::string::npos ? path.size() : end + 1;
	}
	} catch (...) {
		::close(current);
		return -1;
	}
	const int readable = ::openat(current, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	::close(current);
	if (readable < 0) return -1;
	current = readable;
	struct stat info{};
	if (::fstat(current, &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != ::geteuid() ||
	    (info.st_mode & 0077) || (info.st_mode & (S_IWUSR | S_IXUSR)) != (S_IWUSR | S_IXUSR)) {
		::close(current);
		return -1;
	}
	return current;
}

bool ExistingDestination(int parent_fd, const std::string& base, bool& exists) noexcept
{
	struct stat info{};
	if (::fstatat(parent_fd, base.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
		exists = false;
		return errno == ENOENT;
	}
	exists = true;
	return SafeDestination(info);
}

bool CleanupStaleTemporaryDestinations(int parent_fd) noexcept
{
	const int scan_fd = ::dup(parent_fd);
	if (scan_fd < 0) return false;
	DIR* directory = ::fdopendir(scan_fd);
	if (!directory) { ::close(scan_fd); return false; }
	constexpr std::string_view prefix = ".hs-crash-webhook-";
	bool removed = false;
	bool ok = true;
	while (true) {
		errno = 0;
		auto* item = ::readdir(directory);
		if (!item) {
			if (errno != 0) ok = false;
			break;
		}
		const std::string_view name(item->d_name);
		if (name.size() <= prefix.size() || name.substr(0, prefix.size()) != prefix) continue;
		struct stat info{};
		if (::fstatat(parent_fd, item->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
			if (errno == ENOENT) continue;
			ok = false;
			break;
		}
		if (!SafeDestination(info) || ::unlinkat(parent_fd, item->d_name, 0) != 0) {
			ok = false;
			break;
		}
		removed = true;
	}
	if (::closedir(directory) != 0) ok = false;
	if (ok && removed && ::fsync(parent_fd) != 0) ok = false;
	return ok;
}

bool ReadDestination(int parent_fd, const std::string& base, std::string& url) noexcept
{
	const int fd = ::openat(parent_fd, base.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) return false;
	struct stat info{};
	bool ok = ::fstat(fd, &info) == 0 && SafeDestination(info);
	url.clear();
	char bytes[128];
	while (ok) {
		const ssize_t count = ::read(fd, bytes, sizeof(bytes));
		if (count < 0 && errno == EINTR) continue;
		if (count < 0) { ok = false; break; }
		if (count == 0) break;
		if (url.size() + static_cast<std::size_t>(count) > kMaxUrlBytes + 1) { ok = false; break; }
		try {
			url.append(bytes, static_cast<std::size_t>(count));
		} catch (...) {
			ok = false;
		}
	}
	if (::close(fd) != 0) ok = false;
	if (ok && !url.empty() && url.back() == '\n') url.pop_back();
	return ok;
}
#endif

} // namespace

bool IsValidDiscordCrashWebhookUrl(std::string_view url) noexcept
{
	if (url.empty() || url.size() > kMaxUrlBytes || url.find('\0') != url.npos ||
	    url.size() <= kPrefix.size() || url.compare(0, kPrefix.size(), kPrefix) != 0) return false;
	std::size_t i = kPrefix.size();
	std::size_t digits = 0;
	while (i < url.size() && url[i] >= '0' && url[i] <= '9') { ++i; ++digits; }
	if (digits == 0 || digits > 24 || i == url.size() || url[i++] != '/') return false;
	const auto token_begin = i;
	for (; i < url.size(); ++i) {
		const unsigned char c = static_cast<unsigned char>(url[i]);
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      c == '_' || c == '.' || c == '-')) return false;
	}
	return i - token_begin >= 16 && i - token_begin <= 256;
}

DestinationWriteResult SetDiscordCrashWebhookDestination(const std::string& absolute_path, std::string_view url) noexcept
{
#ifdef _WIN32
	(void) absolute_path; (void) url;
	return DestinationWriteResult::Unchanged;
#else
	try {
		std::lock_guard lock(g_destination_mutex);
		if (!IsValidDiscordCrashWebhookUrl(url)) return DestinationWriteResult::Unchanged;
		std::string contents(url);
		contents.push_back('\n');
		std::string parent, base;
		if (!SplitPath(absolute_path, parent, base)) return DestinationWriteResult::Unchanged;
		const int parent_fd = OpenPrivateParent(parent);
		if (parent_fd < 0) return DestinationWriteResult::Unchanged;
		if (!CleanupStaleTemporaryDestinations(parent_fd)) { ::close(parent_fd); return DestinationWriteResult::Unchanged; }
		bool exists = false;
		if (!ExistingDestination(parent_fd, base, exists)) { ::close(parent_fd); return DestinationWriteResult::Unchanged; }
		int fd = -1;
		std::string temp;
		for (unsigned attempt = 0; attempt < 8 && fd < 0; ++attempt) {
			const auto sequence = g_temp_sequence.fetch_add(1, std::memory_order_relaxed);
			char name[64];
			std::snprintf(name, sizeof(name), ".hs-crash-webhook-%ld-%u", static_cast<long>(::getpid()), sequence);
			temp = name;
			fd = ::openat(parent_fd, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, kFileMode);
			if (fd < 0 && errno != EEXIST) break;
		}
		if (fd < 0) { ::close(parent_fd); return DestinationWriteResult::Unchanged; }
		struct stat info{};
		bool ok = ::fchmod(fd, kFileMode) == 0 && WriteAll(fd, contents) && ::fsync(fd) == 0 &&
		          ::fstat(fd, &info) == 0 && SafeDestination(info);
		if (::close(fd) != 0) ok = false;
		if (!ok || ::renameat(parent_fd, temp.c_str(), parent_fd, base.c_str()) != 0) {
			::unlinkat(parent_fd, temp.c_str(), 0);
			::close(parent_fd);
			return DestinationWriteResult::Unchanged;
		}
		ok = ::fsync(parent_fd) == 0;
		::close(parent_fd);
		return ok ? DestinationWriteResult::Applied : DestinationWriteResult::Uncertain;
	} catch (...) { return DestinationWriteResult::Unchanged; }
#endif
}

DestinationWriteResult ClearDiscordCrashWebhookDestination(const std::string& absolute_path) noexcept
{
#ifdef _WIN32
	(void) absolute_path;
	return DestinationWriteResult::Unchanged;
#else
	try {
		std::lock_guard lock(g_destination_mutex);
		std::string parent, base;
		if (!SplitPath(absolute_path, parent, base)) return DestinationWriteResult::Unchanged;
		const int parent_fd = OpenPrivateParent(parent);
		if (parent_fd < 0) return DestinationWriteResult::Unchanged;
		if (!CleanupStaleTemporaryDestinations(parent_fd)) { ::close(parent_fd); return DestinationWriteResult::Unchanged; }
		bool exists = false;
		if (!ExistingDestination(parent_fd, base, exists)) { ::close(parent_fd); return DestinationWriteResult::Unchanged; }
		if (!exists) {
			const bool synced = ::fsync(parent_fd) == 0;
			::close(parent_fd);
			return synced ? DestinationWriteResult::Applied : DestinationWriteResult::Uncertain;
		}
		const bool removed = ::unlinkat(parent_fd, base.c_str(), 0) == 0;
		const bool synced = removed && ::fsync(parent_fd) == 0;
		::close(parent_fd);
		return synced ? DestinationWriteResult::Applied
		              : (removed ? DestinationWriteResult::Uncertain : DestinationWriteResult::Unchanged);
	} catch (...) { return DestinationWriteResult::Unchanged; }
#endif
}

bool HasDiscordCrashWebhookDestination(const std::string& absolute_path) noexcept
{
#ifdef _WIN32
	(void) absolute_path;
	return false;
#else
	try {
		std::lock_guard lock(g_destination_mutex);
		std::string parent, base, contents;
		if (!SplitPath(absolute_path, parent, base)) return false;
		const int parent_fd = OpenPrivateParent(parent);
		if (parent_fd < 0) return false;
		const bool read = ReadDestination(parent_fd, base, contents);
		::close(parent_fd);
		return read && IsValidDiscordCrashWebhookUrl(contents);
	} catch (...) { return false; }
#endif
}

bool IsDiscordCrashWebhookDestinationPathUsable(const std::string& absolute_path) noexcept
{
#ifdef _WIN32
	(void) absolute_path;
	return false;
#else
	try {
		std::lock_guard lock(g_destination_mutex);
		std::string parent, base;
		if (!SplitPath(absolute_path, parent, base)) return false;
		const int parent_fd = OpenPrivateParent(parent);
		if (parent_fd < 0) return false;
		bool exists = false;
		const bool safe = ExistingDestination(parent_fd, base, exists);
		::close(parent_fd);
		return safe;
	} catch (...) { return false; }
#endif
}

bool CleanupDiscordCrashWebhookTemporaryFiles(const std::string& absolute_path) noexcept
{
#ifdef _WIN32
	(void) absolute_path;
	return false;
#else
	try {
		std::lock_guard lock(g_destination_mutex);
		std::string parent, base;
		if (!SplitPath(absolute_path, parent, base)) return false;
		const int parent_fd = OpenPrivateParent(parent);
		if (parent_fd < 0) return false;
		const bool cleaned = CleanupStaleTemporaryDestinations(parent_fd);
		::close(parent_fd);
		return cleaned;
	} catch (...) { return false; }
#endif
}

std::optional<std::string> DiscordCrashWebhookDestinationFingerprint(const std::string& absolute_path) noexcept
{
#ifdef _WIN32
	(void) absolute_path;
	return std::nullopt;
#else
	try {
		std::lock_guard lock(g_destination_mutex);
		std::string parent, base;
		if (!SplitPath(absolute_path, parent, base)) return std::nullopt;
		const int parent_fd = OpenPrivateParent(parent);
		if (parent_fd < 0) return std::nullopt;
		bool exists = false;
		if (!ExistingDestination(parent_fd, base, exists)) { ::close(parent_fd); return std::nullopt; }
		if (!exists) { ::close(parent_fd); return std::string{}; }
		std::string url;
		const bool read = ReadDestination(parent_fd, base, url);
		::close(parent_fd);
		if (!read || !IsValidDiscordCrashWebhookUrl(url)) return std::nullopt;
		return DiscordCrashWebhookUrlFingerprint(url);
	} catch (...) { return std::nullopt; }
#endif
}

std::string DiscordCrashWebhookUrlFingerprint(std::string_view url) noexcept
{
	try {
		if (!IsValidDiscordCrashWebhookUrl(url)) return {};
		const auto digest = auth::Sha256(url);
		static constexpr char hex[] = "0123456789abcdef";
		std::string fingerprint;
		fingerprint.reserve(digest.size() * 2);
		for (const unsigned char byte : digest) {
			fingerprint.push_back(hex[byte >> 4]);
			fingerprint.push_back(hex[byte & 0x0f]);
		}
		return fingerprint;
	} catch (...) { return {}; }
}

} // namespace hs::control
