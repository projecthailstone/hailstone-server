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
#pragma once

// The tick page (zone-state.md 9.1, zone-hosts.md 4.7, step5-plan.md 1.5 "Tick page, format 1"): a small file in the
// state folder that a zone host maps shared, one slot per zone, holding each zone's last tick start and end and its
// phase marker. It outlives the host: after a SIGKILL no crash handler ran, and hs-node (D5-4a, the reader) reads the
// page to name the zone whose tick started and never ended. H5-4c is the writer; D5-4a defines format 1 here so both
// sides share one layout.
//
// File: <state>/tick/<host>-<pid>.page (the state folder is $HS_NODE_STATE, set by hs-node for its children, else
// "state" under the server folder). Little-endian, fixed size: a 64-byte header, then slot_count 64-byte slots.
//
//   header  0 u32 magic 0x50545348 ("HSTP")   4 u16 format 1   6 u16 slot_size 64   8 u32 slot_count
//          12 u32 pid   16 u64 created_ms   24 char host[32] (NUL-padded)   56 u64 reserved
//   slot    0 u32 used (0 free, 1 in use)   4 u32 phase (TickPhase)   8 u64 tick_start_ms   16 u64 tick_end_ms
//          24 u32 zone_id   28 u32 instance_id   32 char short_name[32] (NUL-padded)
//
// Times are CLOCK_MONOTONIC milliseconds (one clock for every process on the machine; MonotonicMs()). A tick is in
// progress when tick_start_ms > tick_end_ms. The writer stores each field with a relaxed atomic store; the reader
// after the writer's death reads plain bytes.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hs::tickpage {

constexpr uint32_t kMagic      = 0x50545348; // "HSTP"
constexpr uint16_t kFormat     = 1;
constexpr size_t   kHeaderSize = 64;
constexpr size_t   kSlotSize   = 64;
constexpr uint32_t kMaxSlots   = 1024;

// The phase marker (zone-hosts.md 4.7).
enum class TickPhase : uint32_t {
	Idle     = 0,
	Boundary = 1,
	Game     = 2,
	Lua      = 3,
	Db       = 4,
};
const char* PhaseName(uint32_t phase); // "idle", "boundary", "game", "lua", "db", "unknown"

struct Slot {
	uint32_t    index       = 0;
	uint32_t    phase       = 0;
	uint64_t    tick_start  = 0;
	uint64_t    tick_end    = 0;
	uint32_t    zone_id     = 0;
	uint32_t    instance_id = 0;
	std::string short_name;

	bool InTick() const { return tick_start > tick_end; }
};

struct Page {
	uint32_t          pid        = 0;
	uint64_t          created_ms = 0;
	std::string       host;
	uint32_t          slot_count = 0;
	std::vector<Slot> slots; // the used ones
};

// CLOCK_MONOTONIC in milliseconds.
uint64_t MonotonicMs();

// The page's bytes, checked (magic, format, slot size, a size that matches the slot count). nullopt with `error` set.
std::optional<Page> Parse(std::string_view bytes, std::string* error = nullptr);
std::optional<Page> ReadFile(const std::string& path, std::string* error = nullptr);

// The zone that hung its host, as zone-state.md 9.1 names it: of the slots whose tick started and did not end, the one
// that started first, if it started at least `stuck_ms` before `now_ms`. nullopt: the hang counts against the host.
std::optional<Slot> FindStuck(const Page& page, uint64_t now_ms, uint64_t stuck_ms);

// The page's path for a host: <state>/tick/<host>-<pid>.page.
std::string PagePath(const std::string& state_dir, const std::string& host, uint32_t pid);
// The state folder a child of hs-node uses: $HS_NODE_STATE, else "state" (relative to the server folder).
std::string StateDir();

// The writer (H5-4c's host; the unit tests and hs-node's self-test use it too). The file is made (or replaced) at
// Open and mapped shared; slots are claimed by zone and freed when the zone ends. Not thread-safe for Claim/Free
// (the host thread does those); Begin/End/SetPhase are called by each zone thread on its own slot.
class Writer {
public:
	Writer() = default;
	~Writer();
	Writer(const Writer&)            = delete;
	Writer& operator=(const Writer&) = delete;

	bool Open(const std::string& path, const std::string& host, uint32_t slot_count, std::string* error = nullptr);
	void Close(bool remove_file = false);
	bool IsOpen() const { return m_base != nullptr; }

	// A free slot for the zone, or -1 when the page is full.
	int  Claim(uint32_t zone_id, uint32_t instance_id, std::string_view short_name);
	void Free(int slot);
	void Begin(int slot, uint64_t now_ms);
	void End(int slot, uint64_t now_ms);
	void SetPhase(int slot, TickPhase phase);

private:
	unsigned char* SlotPtr(int slot) const;

	unsigned char* m_base  = nullptr;
	size_t         m_size  = 0;
	uint32_t       m_slots = 0;
	std::string    m_path;
};

} // namespace hs::tickpage
