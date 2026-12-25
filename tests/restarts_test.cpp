// Offline simulated clock, storage and node link. No server config or database.
#include "hs-control/restarts.h"
#include "common/hs_installation.h"

#include <iostream>
#include <stdexcept>
#include <vector>

using namespace hs::control::restarts;

namespace {

int checks = 0;
void Check(bool ok, const char* description)
{
	if (!ok) throw std::runtime_error(description);
	++checks;
}

constexpr int64_t Due = 1800000000;
json Once()
{
	return {{"id", 0}, {"name", "Maintenance"}, {"node", "node-a"}, {"process", "zones"},
		{"warning_minutes", 2}, {"enabled", true}, {"once_at", Due}, {"timezone", "UTC"}, {"time", ""}, {"days", json::array()}};
}

struct Fixture {
	json disk, sent, installation;
	int64_t world_since = 0;
	bool busy = false, writable = true, linked = true;
	int pid = 42, commands = 0, writes = 0;
	std::vector<int> warnings;
	std::vector<json> events;
	IO Hooks()
	{
		return {
			[this](const json& s) {
				if (!writable) return false;
				disk = json::parse(s.dump()); // include the signed/unsigned round trip
				++writes;
				return true;
			},
			[this] {
				json targets = json::array();
				if (linked) targets.push_back({{"node", "node-a"}, {"name", "zones"}, {"pid", pid}, {"started_at", Due - 600}});
				if (linked && installation.is_array()) {
					targets.push_back({{"node", "node-a"}, {"name", hs::node::InstallationTarget},
						{"pid", 90}, {"started_at", Due - 600}, {"members", installation}, {"world_since", world_since}});
				}
				return targets;
			},
			[this] { return busy; },
			[this](int minutes) { warnings.push_back(minutes); },
			[this](const json& run) {
				Check(disk.at("active") == run && run.at("status") == "restarting", "claim must precede restart");
				sent = run;
				++commands;
			},
			[this](const json& event) { events.push_back(event); }
		};
	}
	Scheduler scheduler{Hooks()};
	Result Save(json s, int64_t now = Due - 300)
	{
		return scheduler.Change({{"revision", scheduler.View(now).at("revision")}, {"action", "save"}, {"schedule", s}}, now);
	}
	void Add() { Check(Save(Once()).status == 200, "save"); }
};

void Validate()
{
	Fixture f;
	for (auto bad : {json{{"days", {1}}}, json{{"warning_minutes", 61}}, json{{"warning_minutes", -1}},
		json{{"timezone", "No/Zone"}}, json{{"once_at", Due - 400}}, json{{"id", -1}},
		json{{"next_run", Due}}, json{{"name", " "}}, json{{"enabled", 1}}, json{{"process", nullptr}}}) {
		auto s = Once();
		s.update(bad);
		Check(f.Save(s).status == 400, "invalid schedule");
	}
	f.linked = false;
	Check(f.Save(Once()).status == 409 && !f.writes, "unlinked target");
	auto paused = Once();
	paused["enabled"] = false;
	Check(f.Save(paused).status == 200, "save disabled");
	f.scheduler.Tick(Due);
	Check(f.writes == 1 && f.warnings.empty() && !f.commands, "paused schedule idle");
	const auto remove = json{{"action", "delete"}, {"revision", 0}, {"id", 1}};
	Check(f.scheduler.Change(remove, Due).status == 409, "stale edit");
	Check(f.scheduler.Change({{"action","delete"},{"revision",1},{"id",1}}, Due).status == 200, "delete");
	Check(f.disk.at("schedules").empty(), "removed");
}

void Countdown()
{
	Fixture f;
	f.Add();
	f.scheduler.Tick(Due - 121);
	Check(!f.scheduler.Active() && f.writes == 1, "no premature warning");
	f.scheduler.Tick(Due - 120);
	f.scheduler.Tick(Due - 119);
	f.scheduler.Tick(Due - 60);
	Check(f.warnings == std::vector<int>({2, 1}) && f.writes == 2, "one warning per minute, no idle writes");
	Check(f.disk["schedules"][0]["enabled"] == false && f.scheduler.Active(), "consumed one-time with active countdown");
	auto s = Once();
	s["id"] = 1;
	Check(f.Save(s).status == 409, "cannot edit active");
	const auto cancel = json{{"revision", 2}, {"action", "cancel"}, {"id", 2}};
	Check(f.scheduler.Change(cancel, Due - 20).status == 200 && f.warnings.back() == 0, "cancel countdown");
	Check(f.scheduler.Change(cancel, Due - 19).status == 409, "stale cancellation");
	f.scheduler.Tick(Due);
	Check(!f.commands && f.disk["history"][0]["status"] == "cancelled", "cancelled stays cancelled");
}

void UnicodeName()
{
	auto ascii = Once();
	ascii["name"] = std::string(80, 'a');
	Fixture ascii_allowed;
	Check(ascii_allowed.Save(ascii).status == 200, "accept 80 one-byte code points");
	ascii["name"] = std::string(81, 'a');
	Fixture ascii_long;
	Check(ascii_long.Save(ascii).status == 400, "reject 81 one-byte code points");

	std::string name;
	for (int i = 0; i < 80; ++i) name += "\xc3\xa9";
	auto accepted = Once();
	accepted["name"] = name;
	Fixture allowed;
	Check(allowed.Save(accepted).status == 200, "accept 80 UTF-8 code points");

	auto rejected = Once();
	rejected["name"] = name + "\xc3\xa9";
	Fixture too_long;
	Check(too_long.Save(rejected).status == 400, "reject 81 UTF-8 code points");

	std::string three_byte_name;
	for (int i = 0; i < 80; ++i) three_byte_name += "\xe4\xb8\x96";
	auto three_byte = Once();
	three_byte["name"] = three_byte_name;
	Fixture three_byte_allowed;
	Check(three_byte_allowed.Save(three_byte).status == 200, "accept 80 three-byte code points");
	three_byte["name"] = three_byte_name + "\xe4\xb8\x96";
	Fixture three_byte_long;
	Check(three_byte_long.Save(three_byte).status == 400, "reject 81 three-byte code points");

	std::string emoji_name;
	for (int i = 0; i < 80; ++i) emoji_name += "\xf0\x9f\x98\x80";
	auto emoji = Once();
	emoji["name"] = emoji_name;
	Fixture emoji_allowed;
	Check(emoji_allowed.Save(emoji).status == 200, "accept 80 four-byte code points");
	auto highest_scalar = Once();
	highest_scalar["name"] = "\xf4\x8f\xbf\xbf";
	Fixture highest_valid;
	Check(highest_valid.Save(highest_scalar).status == 200, "accept highest Unicode scalar value");

	std::string invalid;
	invalid.push_back('A');
	invalid.push_back(static_cast<char>(0xc0));
	invalid.push_back(static_cast<char>(0x80));
	invalid.push_back('B');
	auto malformed = Once();
	malformed["name"] = invalid;
	Fixture invalid_name;
	Check(invalid_name.Save(malformed).status == 400, "reject malformed UTF-8 schedule name");
	auto above_unicode = Once();
	above_unicode["name"] = "\xf4\x90\x80\x80";
	Fixture invalid_scalar;
	Check(invalid_scalar.Save(above_unicode).status == 400, "reject code point above Unicode range");

	auto spaced = Once();
	spaced["name"] = "\xc2\xa0" + std::string("Maintenance") + "\xe3\x80\x80";
	Fixture normalized;
	Check(normalized.Save(spaced).status == 200 && normalized.disk["schedules"][0]["name"] == "Maintenance",
		"trim Unicode schedule-name whitespace on save");
	auto whitespace_only = Once();
	whitespace_only["name"] = "\xc2\xa0\xe3\x80\x80";
	Fixture blank;
	Check(blank.Save(whitespace_only).status == 400, "reject Unicode whitespace-only schedule name");

	Fixture legacy;
	legacy.Add();
	auto old_state = legacy.disk;
	old_state["schedules"][0]["name"] = "  Legacy schedule  ";
	Scheduler restored(legacy.Hooks());
	Check(restored.Restore(old_state, Due - 300) && legacy.disk["schedules"][0]["name"] == "Legacy schedule",
		"normalize stored schedule name on recovery");
}

void Recovery()
{
	Fixture f;
	f.Add();
	f.scheduler.Tick(Due - 100);
	const auto checkpoint = f.disk;
	Scheduler resumed(f.Hooks());
	Check(resumed.Restore(checkpoint, Due - 30), "restore future countdown");
	resumed.Tick(Due - 29);
	resumed.Tick(Due);
	resumed.Tick(Due + 1);
	Check(f.commands == 1 && f.sent.at("pid") == 42, "dispatch once");
	Check(resumed.Change({{"revision", 3}, {"action", "cancel"}, {"id", 2}}, Due).status == 409, "no late cancel");
	Scheduler recovered(f.Hooks());
	Check(recovered.Restore(f.disk, Due + 2), "restore claimed run");
	recovered.Tick(Due + 3);
	Check(f.commands == 1 && !recovered.Active() && f.disk["history"][0]["status"] == "interrupted", "do not repeat interrupted restart");
	Scheduler offline(f.Hooks());
	Check(offline.Restore(checkpoint, Due) && f.disk["history"][0]["status"] == "skipped", "skip deadline passed offline");
	auto invalid = checkpoint;
	invalid["active"]["pid"] = -1;
	Check(!offline.Restore(invalid, Due - 10) && !offline.Healthy(), "corrupt state disables scheduling");
	offline.Tick(Due);
	Check(f.commands == 1, "corrupt state did not dispatch");
}

void Refusals()
{
	for (int mode = 0; mode < 5; ++mode) {
		Fixture f;
		f.Add();
		f.scheduler.Tick(Due - 90);
		if (mode == 0) f.busy = true;
		if (mode == 1) f.pid++;
		if (mode == 2) f.linked = false;
		if (mode == 3) f.writable = false;
		f.scheduler.Tick(Due + (mode == 4 ? 31 : 0));
		Check(!f.commands, "refused automatic restart");
		if (mode == 3) Check(!f.scheduler.Healthy(), "storage failure suspends scheduler");
		else Check(f.disk.at("history").at(0).at("status") == "skipped", "skip recorded");
	}
}

void RuleChange()
{
	Fixture f;
	auto s = Once();
	s.update(json{{"once_at", nullptr}, {"days", {4}}, {"time", "00:00"}});
	Check(f.Save(s, 1).status == 200, "weekly schedule");
	f.scheduler.Tick(604700);
	auto saved = f.disk;
	saved["schedules"][0]["next_run"] = 1209601; // old zone rules no longer agree
	Scheduler resumed(f.Hooks());
	Check(resumed.Restore(saved, 604750), "changed time rules with a live countdown");
	Check(f.disk["schedules"][0]["next_run"] == 1209600, "recalculation advances past active occurrence");
	resumed.Tick(604800);
	Check(f.commands == 1 && resumed.Reserved(), "reservation held through dispatch");
	resumed.Complete(f.sent.at("id"), "succeeded", "ok");
	Check(!resumed.Reserved(), "release reservation after completion");
}

void Recurring()
{
	Fixture f;
	auto s = Once();
	s.update(json{{"once_at", nullptr}, {"days", {4}}, {"time", "00:00"}, {"warning_minutes", 0}});
	Check(f.Save(s, 1).status == 200 && f.Save(s, 1).status == 200, "two equal weekly deadlines");
	f.scheduler.Tick(604800);
	Check(f.commands == 1 && f.warnings.empty(), "one command without warning");
	Check(f.disk["history"][0]["status"] == "skipped", "skip overlap");
	f.scheduler.Complete(99, "failed", "late");
	Check(f.scheduler.Active(), "ignore stale reply");
	f.scheduler.Complete(f.sent.at("id"), "succeeded", "ok");
	Check(!f.scheduler.Active() && f.disk["history"][0]["status"] == "succeeded", "complete");
	for (const auto& row : f.disk["schedules"]) Check(row.at("next_run") == 1209600, "advance weekly");
	f.busy = true;
	for (int i = 2; i <= 55; ++i) f.scheduler.Tick(604800LL * i);
	Check(f.commands == 1 && f.disk["history"].size() == 100, "bounded history, no busy restarts");
}

void WholeServer()
{
	auto proc = [](const char* name, const char* bin, int pid) -> json {
		return {{"name", name}, {"bin", bin}, {"pid", pid}, {"started_at", Due - 600},
			{"kind", ""}, {"state", "running"}, {"ready", true}};
	};
	json table = json::array({proc("primary", "/bin/world", 90), proc("secondary", "world", 91),
		proc("zones", "zonehost", 42), proc("spare", "zonehost", 0), proc("aux", "spire", 93)});
	table[2]["kind"] = "zonehost";
	table[3]["state"] = "stopped";
	using hs::node::InstallationMembers;
	Check(InstallationMembers(table).is_null(), "zone must be linked");
	table[2]["host_ready"] = true;
	const auto members = InstallationMembers(table);
	Check(members.size() == 3 && members[1]["name"] == "secondary", "include standby world, exclude spare and helpers");
	for (auto state : {"waiting", "backoff", "failed", "stopping"}) {
		auto changing = table;
		changing[1]["state"] = state;
		Check(InstallationMembers(changing).is_null(), "reject transitional or failed service");
	}
	auto s = Once();
	s["process"] = hs::node::InstallationTarget;
	Fixture f;
	Check(f.Save(s).status == 409, "unavailable installation refused");
	f.installation = members;
	Check(f.Save(s).status == 200, "save installation");
	Check(f.scheduler.View(Due - 300)["targets"][1]["members"] == json::array({"primary", "secondary", "zones"}),
		"preview names in start order");
	f.scheduler.Tick(Due - 120);
	Check(f.disk["active"]["members"] == members, "countdown pins every process");
	auto saved = f.disk;
	auto broken = saved;
	broken["active"].erase("members");
	Scheduler recovered(f.Hooks());
	Check(!recovered.Restore(broken, Due - 60), "reject incomplete installation claim");
	Check(recovered.Restore(saved, Due - 60), "restore installation countdown");
	f.installation[1]["started_at"] = Due - 10;
	recovered.Tick(Due);
	Check(!f.commands && f.disk["history"][0]["status"] == "skipped", "changed secondary prevents dispatch");
	f.installation = members;
	Check(recovered.Restore(saved, Due - 60), "restore pinned members");
	recovered.Tick(Due);
	Check(f.commands == 1 && f.sent["members"] == members, "dispatch entire claim once");
	recovered.AwaitReadiness(f.sent.at("id"), Due + 2);
	recovered.Tick(Due + 3);
	Check(recovered.Reserved(), "stale metrics cannot confirm startup");
	for (auto& m : f.installation) {
		m["pid"] = m["pid"].get<int>() + 100;
		m["started_at"] = Due + 1;
	}
	recovered.Tick(Due + 4);
	Check(recovered.Reserved(), "world hello required");
	f.world_since = Due + 1;
	recovered.Tick(Due + 5);
	Check(!recovered.Reserved() && f.disk["history"][0]["status"] == "succeeded", "all services reconnected");
	Check(!f.disk["history"][0].contains("members"), "compact history");
	f.installation = members;
	Check(recovered.Restore(saved, Due - 60), "restore before timeout");
	recovered.Tick(Due);
	recovered.AwaitReadiness(f.sent.at("id"), Due + 1);
	recovered.Tick(Due + 121);
	Check(!recovered.Reserved() && f.disk["history"][0]["status"] == "failed", "readiness timeout");
}

} // namespace

int main() try
{
	Validate();
	UnicodeName();
	Countdown();
	Recovery();
	Refusals();
	RuleChange();
	Recurring();
	WholeServer();
	std::cout << checks << " restart checks passed\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << "FAIL " << error.what() << '\n';
	return 1;
}
