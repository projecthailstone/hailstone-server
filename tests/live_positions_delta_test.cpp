#include "common/hs_live_positions.h"
#include "hs-control/live_hosts.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>

using json = nlohmann::json;
using hs::live_positions::SnapshotCursor;

namespace {
void Require(bool value, const char* message)
{
	if (!value) throw std::runtime_error(message);
}

json Actor(uint32_t id, int x)
{
	return json::array({id, 1, x, 2.0, 3.0, 4.0, "actor", 7, 8, 9, 1, 0, 6.0, 0.0, 10, 0, 0});
}
}

int main() try
{
	using hs::control::LiveHostAllowed;
	const std::set<std::string> allowed{"Zonehost-1", "a-very-long-zonehost-name"};
	Require(LiveHostAllowed(allowed, "Zonehost-1") && !LiveHostAllowed(allowed, "zonehost-1"), "configured names stay exact");
	Require(LiveHostAllowed(allowed, "zonehost-1-abc1234") && LiveHostAllowed(allowed, "a-very-long-zone-abc1234"),
	        "a rolled successor keeps its base name's access");
	Require(!LiveHostAllowed(allowed, "zonehost-2-abc1234") && !LiveHostAllowed(allowed, "zonehost-1-abc123") &&
	        !LiveHostAllowed(allowed, "zonehost-1-ABC1234") && !LiveHostAllowed({}, "zonehost-1"), "other names are refused");

	SnapshotCursor cursor;
	SnapshotCursor::Rows initial{{1, Actor(1, 1)}, {2, Actor(2, 2)}};
	auto frame = cursor.Update(0, false, false, initial);
	Require(frame["full"] == true && frame["seq"] == 1 && frame["changes"].size() == 2 &&
	        frame["removed"].empty(), "initial request must return a full baseline");

	frame = cursor.Update(1, false, false, initial);
	Require(frame["full"] == false && frame["seq"] == 1 && frame["changes"].empty() &&
	        frame["removed"].empty(), "unchanged snapshot must return an empty delta");

	SnapshotCursor::Rows changed{{1, Actor(1, 9)}, {3, Actor(3, 3)}};
	frame = cursor.Update(1, false, false, changed);
	Require(frame["full"] == false && frame["seq"] == 2 && frame["changes"].size() == 2 &&
	        frame["removed"] == json::array({2}), "changed and removed actors must form one delta");

	frame = cursor.Update(1, false, false, changed);
	Require(frame["full"] == true && frame["seq"] == 2 && frame["changes"].size() == 2 &&
	        frame["removed"].empty(), "stale cursor must receive a full baseline");

	frame = cursor.Update(2, true, false, changed);
	Require(frame["full"] == true && frame["seq"] == 3 && frame["changes"].size() == 2,
	        "row schema change must receive a full baseline");

	frame = cursor.Update(UINT32_MAX, true, false, changed);
	Require(frame["full"] == true && frame["seq"] == 3,
	        "a cursor ahead of the current sequence must receive a full baseline");

	SnapshotCursor wrap_cursor(UINT32_MAX);
	frame = wrap_cursor.Update(UINT32_MAX, false, false, {{1, Actor(1, 1)}});
	Require(frame["full"] == true && frame["seq"] == 1,
	        "sequence wrap must produce a new full baseline at sequence one");

	cursor.Reset();
	frame = cursor.Update(0, true, false, changed);
	Require(frame["full"] == true && frame["seq"] == 1, "zone restart must reset the cursor");
	frame = cursor.Update(1, true, true, changed);
	Require(frame["full"] == true && frame["seq"] == 2,
	        "health extension changes must force a full baseline");
	SnapshotCursor bounded;
	frame = bounded.Update(0, false, false, initial);
	Require(frame["seq"] == 1, "bounded cursor baseline must start at sequence one");
	frame = bounded.Update(1, true, true, changed, 1);
	Require(frame["status"] == "too_large", "oversized live frame must be rejected");
	frame = bounded.Update(1, false, false, initial);
	Require(frame["full"] == false && frame["seq"] == 1 && frame["changes"].empty(),
	        "rejected oversized frame must not advance the cursor");

	SnapshotCursor utf8_cursor;
	auto invalid_utf8 = Actor(9, 1);
	std::string invalid_name = "npc";
	invalid_name.push_back(static_cast<char>(0xff));
	invalid_utf8[6] = invalid_name;
	frame = utf8_cursor.Update(0, false, false, {{9, invalid_utf8}}, 1024);
	const auto safe_wire = hs::live_positions::Serialize(frame);
	const auto safe_frame = json::parse(safe_wire);
	Require(safe_frame["status"] == "ok" && safe_frame["changes"][0][6] == std::string("npc\xef\xbf\xbd"),
	        "invalid actor name bytes must be replaced in bounded live frames");
	Require(hs::live_positions::SafeText(invalid_name) == std::string("npc\xef\xbf\xbd") &&
	        hs::live_positions::SameWireText(invalid_name, std::string("npc\xef\xbf\xbd")),
	        "wire-normalized actor name must still match its raw zone name");
	const std::string raw_43_invalid_bytes(43, static_cast<char>(0xff));
	const auto expanded_name = hs::live_positions::SafeText(raw_43_invalid_bytes);
	Require(expanded_name.size() == 129 && hs::live_positions::SameWireText(raw_43_invalid_bytes, expanded_name),
	        "replacement expansion must remain comparable beyond the old 128-byte cap");

	std::cout << "PASS zone live-position baseline, delta, removal, schema and reset behavior\n";
	return 0;
}
catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
