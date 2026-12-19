/*
	Fellowship vitality for the RoF2 client: the stored pool and RoF2's 0x2cc6.

	What the client establishes (Hailstone src/net/fellowship_packets.cpp:167, docs/protocol/rof2-packets.md
	"Fellowships: vitality and chat"; RoF2 Handle_Opcode_0x2cc6 @0x4b7110): 28 bytes, u64 experience
	vitality, u64 its cap, u32 AA vitality, u32 unused, u32 its cap. The client keeps the two values on
	the character and the caps on the inventory window's gauges, and does no vitality arithmetic.

	What it does not establish: how vitality is earned or spent. So nothing here moves it on its own;
	scripts set or add to it (Client::SetFellowshipVitality / AddFellowshipVitality), the caps are rules,
	and the whole thing is off unless Fellowship:VitalityEnabled.
*/
#include "common/eq_packet.h"
#include "common/rulesys.h"
#include "zone/client.h"
#include "zone/fellowship.h"
#include "zone/zonedb.h"

#include <fmt/format.h>

#include <algorithm>
#include <cstring>
#include <memory>

namespace {

constexpr uint32 kVitalitySize = 28;

struct Vitality {
	uint64 normal = 0;
	uint32 aa     = 0;
};

Vitality LoadVitality(uint32 character_id)
{
	Vitality v;
	auto results = database.QueryDatabase(fmt::format(
		"SELECT `normal`, `aa` FROM `character_fellowship_vitality` WHERE `character_id` = {} LIMIT 1", character_id));
	if (results.Success() && results.RowCount() > 0) {
		auto row = results.begin();
		v.normal = row[0] ? std::stoull(row[0]) : 0;
		v.aa     = row[1] ? static_cast<uint32>(std::stoul(row[1])) : 0;
	}
	return v;
}

uint64 NormalCap()
{
	return static_cast<uint64>(std::max(0, RuleI(Fellowship, VitalityCap)));
}

uint32 AACap()
{
	return static_cast<uint32>(std::max(0, RuleI(Fellowship, VitalityAACap)));
}

} // namespace

uint64 Client::GetFellowshipVitality()
{
	return LoadVitality(CharacterID()).normal;
}

uint32 Client::GetFellowshipAAVitality()
{
	return LoadVitality(CharacterID()).aa;
}

void Client::SetFellowshipVitality(uint64 normal, uint32 aa)
{
	if (const uint64 cap = NormalCap(); cap > 0) {
		normal = std::min(normal, cap);
	}
	if (const uint32 cap = AACap(); cap > 0) {
		aa = std::min(aa, cap);
	}
	database.QueryDatabase(fmt::format(
		"REPLACE INTO `character_fellowship_vitality` (`character_id`, `normal`, `aa`) VALUES ({}, {}, {})",
		CharacterID(), normal, aa));
	SendFellowshipVitality();
}

void Client::AddFellowshipVitality(int64 normal, int64 aa)
{
	const Vitality v = LoadVitality(CharacterID());
	auto add = [](uint64 base, int64 delta, uint64 max) -> uint64 {
		if (delta < 0) {
			const uint64 down = static_cast<uint64>(-(delta + 1)) + 1;
			return down >= base ? 0 : base - down;
		}
		const uint64 up = static_cast<uint64>(delta);
		return up > max - base ? max : base + up;
	};
	SetFellowshipVitality(add(v.normal, normal, UINT64_MAX), static_cast<uint32>(add(v.aa, aa, UINT32_MAX)));
}

// Hailstone src/net/fellowship_packets.cpp:167 decode_fellowship_vitality: {u64 normal, u64 normal cap,
// u32 AA, u32 unused, u32 AA cap}. Sent only to RoF2 clients and only with Fellowship:VitalityEnabled.
void Client::SendFellowshipVitality()
{
	if (!RuleB(Fellowship, VitalityEnabled)) {
		return;
	}
	const Vitality v      = LoadVitality(CharacterID());
	const uint64   cap    = NormalCap();
	const uint32   aa_cap = AACap();

	auto outapp = std::make_unique<EQApplicationPacket>(OP_FellowshipVitality, kVitalitySize);
	memset(outapp->pBuffer, 0, kVitalitySize);
	memcpy(outapp->pBuffer, &v.normal, sizeof(v.normal));
	memcpy(outapp->pBuffer + 8, &cap, sizeof(cap));
	memcpy(outapp->pBuffer + 16, &v.aa, sizeof(v.aa));
	memcpy(outapp->pBuffer + 24, &aa_cap, sizeof(aa_cap));
	QueuePacket(outapp.get());
}
