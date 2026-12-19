/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "common/hs_tick_page.h"

#include "fmt/format.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <sstream>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#else
#include <windows.h>
#endif

namespace hs::tickpage {

namespace {

template <typename T>
T Load(const unsigned char* p)
{
	T v{};
	std::memcpy(&v, p, sizeof(T)); // little-endian hosts only (x86-64, arm64), as every Hailstorm build
	return v;
}

template <typename T>
void StoreAtomic(unsigned char* p, T v)
{
	std::atomic_ref<T>(*reinterpret_cast<T*>(p)).store(v, std::memory_order_relaxed);
}

std::string FixedString(const unsigned char* p, size_t n)
{
	size_t len = 0;
	while (len < n && p[len]) {
		++len;
	}
	return std::string(reinterpret_cast<const char*>(p), len);
}

void PutFixed(unsigned char* p, size_t n, std::string_view s)
{
	std::memset(p, 0, n);
	std::memcpy(p, s.data(), std::min(n - 1, s.size()));
}

} // namespace

const char* PhaseName(uint32_t phase)
{
	switch (static_cast<TickPhase>(phase)) {
		case TickPhase::Idle:     return "idle";
		case TickPhase::Boundary: return "boundary";
		case TickPhase::Game:     return "game";
		case TickPhase::Lua:      return "lua";
		case TickPhase::Db:       return "db";
	}
	return "unknown";
}

uint64_t MonotonicMs()
{
#ifndef _WIN32
	timespec ts{};
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return static_cast<uint64_t>(ts.tv_sec) * 1000 + static_cast<uint64_t>(ts.tv_nsec) / 1000000;
#else
	return GetTickCount64();
#endif
}

std::optional<Page> Parse(std::string_view bytes, std::string* error)
{
	auto fail = [&](std::string why) -> std::optional<Page> {
		if (error) {
			*error = std::move(why);
		}
		return std::nullopt;
	};
	if (bytes.size() < kHeaderSize) {
		return fail(fmt::format("{} bytes is shorter than the header", bytes.size()));
	}
	const auto* b = reinterpret_cast<const unsigned char*>(bytes.data());
	if (Load<uint32_t>(b) != kMagic) {
		return fail("not a tick page (magic)");
	}
	if (Load<uint16_t>(b + 4) != kFormat) {
		return fail(fmt::format("tick page format {} is not {}", Load<uint16_t>(b + 4), kFormat));
	}
	if (Load<uint16_t>(b + 6) != kSlotSize) {
		return fail(fmt::format("slot size {} is not {}", Load<uint16_t>(b + 6), kSlotSize));
	}
	Page page;
	page.slot_count = Load<uint32_t>(b + 8);
	if (page.slot_count > kMaxSlots || bytes.size() != kHeaderSize + size_t(page.slot_count) * kSlotSize) {
		return fail(fmt::format("{} bytes do not hold {} slots", bytes.size(), page.slot_count));
	}
	page.pid        = Load<uint32_t>(b + 12);
	page.created_ms = Load<uint64_t>(b + 16);
	page.host       = FixedString(b + 24, 32);
	for (uint32_t i = 0; i < page.slot_count; ++i) {
		const auto* s = b + kHeaderSize + size_t(i) * kSlotSize;
		if (Load<uint32_t>(s) != 1) {
			continue;
		}
		Slot slot;
		slot.index       = i;
		slot.phase       = Load<uint32_t>(s + 4);
		slot.tick_start  = Load<uint64_t>(s + 8);
		slot.tick_end    = Load<uint64_t>(s + 16);
		slot.zone_id     = Load<uint32_t>(s + 24);
		slot.instance_id = Load<uint32_t>(s + 28);
		slot.short_name  = FixedString(s + 32, 32);
		page.slots.push_back(std::move(slot));
	}
	return page;
}

std::optional<Page> ReadFile(const std::string& path, std::string* error)
{
	std::ifstream f(path, std::ios::binary);
	if (!f) {
		if (error) {
			*error = fmt::format("cannot open {}", path);
		}
		return std::nullopt;
	}
	std::stringstream ss;
	ss << f.rdbuf();
	return Parse(ss.str(), error);
}

std::optional<Slot> FindStuck(const Page& page, uint64_t now_ms, uint64_t stuck_ms)
{
	std::optional<Slot> best;
	for (const auto& s : page.slots) {
		if (!s.InTick() || s.tick_start > now_ms || now_ms - s.tick_start < stuck_ms) {
			continue;
		}
		if (!best || s.tick_start < best->tick_start) {
			best = s;
		}
	}
	return best;
}

std::string PagePath(const std::string& state_dir, const std::string& host, uint32_t pid)
{
	return (std::filesystem::path(state_dir) / "tick" / fmt::format("{}-{}.page", host, pid)).string();
}

std::string StateDir()
{
	const char* env = std::getenv("HS_NODE_STATE");
	return env && *env ? std::string(env) : std::string("state");
}

Writer::~Writer()
{
	Close();
}

bool Writer::Open(const std::string& path, const std::string& host, uint32_t slot_count, std::string* error)
{
	Close();
	if (slot_count == 0 || slot_count > kMaxSlots) {
		if (error) {
			*error = fmt::format("{} slots: 1 to {}", slot_count, kMaxSlots);
		}
		return false;
	}
	const size_t size = kHeaderSize + size_t(slot_count) * kSlotSize;
	const auto   tmp  = path + ".tmp";
#ifdef _WIN32
	const auto file = CreateFileA(tmp.c_str(), GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		if (error) *error = fmt::format("cannot create {}: Windows error {}", tmp, GetLastError());
		return false;
	}
	const auto mapping = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(size), nullptr);
	auto* base = mapping ? MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, size) : nullptr;
	const auto code = GetLastError();
	if (mapping) CloseHandle(mapping);
	CloseHandle(file);
	if (!base) {
		if (error) *error = fmt::format("cannot map {}: Windows error {}", tmp, code);
		DeleteFileA(tmp.c_str());
		return false;
	}
	const uint32_t pid = GetCurrentProcessId();
#else
	const uint32_t pid = static_cast<uint32_t>(::getpid());
	int          fd   = ::open(tmp.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) {
		if (error) {
			*error = fmt::format("cannot create {}: {}", tmp, std::strerror(errno));
		}
		return false;
	}
	if (::ftruncate(fd, static_cast<off_t>(size)) != 0) {
		if (error) {
			*error = fmt::format("cannot size {}: {}", tmp, std::strerror(errno));
		}
		::close(fd);
		::unlink(tmp.c_str());
		return false;
	}
	void* base = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	::close(fd);
	if (base == MAP_FAILED) {
		if (error) {
			*error = fmt::format("cannot map {}: {}", tmp, std::strerror(errno));
		}
		::unlink(tmp.c_str());
		return false;
	}
#endif
	auto* b = static_cast<unsigned char*>(base);
	std::memset(b, 0, size);
	const uint16_t format = kFormat, slot_size = kSlotSize;
	const uint32_t magic = kMagic;
	const uint64_t created = MonotonicMs();
	std::memcpy(b + 4, &format, 2);
	std::memcpy(b + 6, &slot_size, 2);
	std::memcpy(b + 8, &slot_count, 4);
	std::memcpy(b + 12, &pid, 4);
	std::memcpy(b + 16, &created, 8);
	PutFixed(b + 24, 32, host);
	std::memcpy(b, &magic, 4); // last: a reader never sees a magic over a half-written header
#ifdef _WIN32
	if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
		if (error) *error = fmt::format("cannot publish {}: Windows error {}", path, GetLastError());
		UnmapViewOfFile(base);
		DeleteFileA(tmp.c_str());
		return false;
	}
#else
	if (::rename(tmp.c_str(), path.c_str()) != 0) {
		if (error) {
			*error = fmt::format("cannot rename {} to {}: {}", tmp, path, std::strerror(errno));
		}
		::munmap(base, size);
		::unlink(tmp.c_str());
		return false;
	}
#endif
	m_base  = b;
	m_size  = size;
	m_slots = slot_count;
	m_path  = path;
	return true;

}

void Writer::Close(bool remove_file)
{
#ifdef _WIN32
	if (m_base) {
		UnmapViewOfFile(m_base);
		if (remove_file) DeleteFileA(m_path.c_str());
	}
#else
	if (m_base) {
		::munmap(m_base, m_size);
		if (remove_file) {
			::unlink(m_path.c_str());
		}
	}
#endif
	m_base  = nullptr;
	m_size  = 0;
	m_slots = 0;
}

unsigned char* Writer::SlotPtr(int slot) const
{
	if (!m_base || slot < 0 || static_cast<uint32_t>(slot) >= m_slots) {
		return nullptr;
	}
	return m_base + kHeaderSize + size_t(slot) * kSlotSize;
}

int Writer::Claim(uint32_t zone_id, uint32_t instance_id, std::string_view short_name)
{
	for (uint32_t i = 0; i < m_slots; ++i) {
		auto* s = SlotPtr(static_cast<int>(i));
		if (Load<uint32_t>(s) != 0) {
			continue;
		}
		StoreAtomic<uint32_t>(s + 4, static_cast<uint32_t>(TickPhase::Idle));
		StoreAtomic<uint64_t>(s + 8, 0);
		StoreAtomic<uint64_t>(s + 16, 0);
		StoreAtomic<uint32_t>(s + 24, zone_id);
		StoreAtomic<uint32_t>(s + 28, instance_id);
		PutFixed(s + 32, 32, short_name);
		StoreAtomic<uint32_t>(s, 1);
		return static_cast<int>(i);
	}
	return -1;
}

void Writer::Free(int slot)
{
	if (auto* s = SlotPtr(slot)) {
		StoreAtomic<uint32_t>(s, 0);
	}
}

void Writer::Begin(int slot, uint64_t now_ms)
{
	if (auto* s = SlotPtr(slot)) {
		StoreAtomic<uint64_t>(s + 8, now_ms);
	}
}

void Writer::End(int slot, uint64_t now_ms)
{
	if (auto* s = SlotPtr(slot)) {
		StoreAtomic<uint64_t>(s + 16, now_ms);
	}
}

void Writer::SetPhase(int slot, TickPhase phase)
{
	if (auto* s = SlotPtr(slot)) {
		StoreAtomic<uint32_t>(s + 4, static_cast<uint32_t>(phase));
	}
}

} // namespace hs::tickpage
