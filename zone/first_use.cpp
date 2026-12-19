/*
	First-use hints for RoF2 clients (Hailstone parity, group find-misc).

	  0x42c4 FirstUseCatalog (Z->C, at zone entry): the hints from the first_use_alerts table
	  0x05a8 FirstUseDisplay (Z->C): u32 the hint to show, from quest scripts
	                         (Lua client:SendFirstUseHint(id), Perl $client->SendFirstUseHint(id))

	Data-driven: with no rows (the default) nothing is sent. Which events showed which hint on live is
	not established, so the server only shows a hint when a script asks.
*/
#include "common/eq_packet.h"
#include "common/rulesys.h"
#include "common/serialize_buffer.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/zonedb.h"

#include <fmt/format.h>

#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

// Client limits (src/net/notice_packets.cpp:283): at most 2048 rows, a key of 199 and a text of 201.
constexpr size_t kMaxAlerts = 2048;
constexpr size_t kMaxKey    = 199;
constexpr size_t kMaxText   = 201;

struct FirstUseCache {
	bool                       loaded = false;
	std::vector<unsigned char> packet;
	std::set<uint32>           ids;
};
thread_local FirstUseCache s_first_use;

void LoadFirstUse()
{
	if (s_first_use.loaded) {
		return;
	}
	s_first_use.loaded = true;

	auto results = content_db.QueryDatabase(
		fmt::format(
			"SELECT `id`, `key_name`, `text`, `string_id` FROM `first_use_alerts` ORDER BY `id` LIMIT {}",
			kMaxAlerts
		)
	);
	if (!results.Success() || results.RowCount() == 0) {
		return;
	}

	// {u32 id, NUL key, five u32 and two bytes, NUL text, u32, u8, two u32, i32 eqstr id in category 33
	// or -1} (client src/net/notice_packets.cpp:293-300, docs/protocol/rof2-packets.md:2101). The
	// fields the client skips are zero; the optional relationship index is left out.
	SerializeBuffer buf(1024);
	buf.WriteUInt32(0); // count, set below
	uint32 count = 0;
	for (auto row : results) {
		const uint32 id = Strings::ToUnsignedInt(row[0]);
		if (!s_first_use.ids.insert(id).second) {
			continue;
		}
		std::string key  = row[1] ? row[1] : "";
		std::string text = row[2] ? row[2] : "";
		buf.WriteUInt32(id);
		buf.WriteString(key.substr(0, kMaxKey));
		for (int i = 0; i < 5; ++i) {
			buf.WriteUInt32(0);
		}
		buf.WriteUInt8(0);
		buf.WriteUInt8(0);
		buf.WriteString(text.substr(0, kMaxText));
		buf.WriteUInt32(0);
		buf.WriteUInt8(0);
		buf.WriteUInt32(0);
		buf.WriteUInt32(0);
		buf.WriteInt32(row[3] ? Strings::ToInt(row[3], -1) : -1);
		++count;
	}

	s_first_use.packet.assign(buf.buffer(), buf.buffer() + buf.size());
	memcpy(s_first_use.packet.data(), &count, sizeof(count));

	LogInfo("Loaded [{}] first-use hints", count);
}

} // namespace

// 0x42c4 FirstUseCatalog (client src/net/game_connection_player.cpp:121).
void Client::SendFirstUseCatalog()
{
	if (!RuleB(Character, FirstUseHintsEnabled)) {
		return;
	}

	LoadFirstUse();
	if (s_first_use.packet.empty()) {
		return;
	}

	EQApplicationPacket outapp(OP_FirstUseCatalog, static_cast<uint32>(s_first_use.packet.size()));
	memcpy(outapp.pBuffer, s_first_use.packet.data(), s_first_use.packet.size());
	QueuePacket(&outapp);
}

// 0x05a8 FirstUseDisplay (client src/net/game_connection_player.cpp:130): u32 a catalog id.
bool Client::SendFirstUseHint(uint32 id)
{
	if (!RuleB(Character, FirstUseHintsEnabled)) {
		return false;
	}

	LoadFirstUse();
	if (!s_first_use.ids.contains(id)) {
		return false;
	}

	EQApplicationPacket outapp(OP_FirstUseDisplay, sizeof(uint32));
	memcpy(outapp.pBuffer, &id, sizeof(id));
	QueuePacket(&outapp);
	return true;
}
