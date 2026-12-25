#include "hs-control/restarts.h"
#include "hs-control/restart_calendar.h"

#include "common/hs_installation.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <utility>

namespace hs::control::restarts {
namespace {

constexpr int64_t MaxId = 9007199254740991LL;
constexpr int64_t MaxTime = 253402300799LL;

bool Number(const json& n, int64_t lo, int64_t hi)
{
	return n.is_number_integer() && n >= lo && n <= hi;
}

bool Text(const json& s, size_t limit)
{
	if (!s.is_string()) return false;
	const auto& v = s.get_ref<const std::string&>();
	return v.size() <= limit && v.find_first_not_of(' ') != std::string::npos &&
		std::none_of(v.begin(), v.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool DecodeUtf8(std::string_view value, size_t i, uint32_t& code_point, size_t& length)
{
	if (i >= value.size()) return false;
	const auto first = static_cast<unsigned char>(value[i]);
	if (first <= 0x7f) { length = 1; code_point = first; }
	else if (first >= 0xc2 && first <= 0xdf) { length = 2; code_point = first & 0x1f; }
	else if (first >= 0xe0 && first <= 0xef) { length = 3; code_point = first & 0x0f; }
	else if (first >= 0xf0 && first <= 0xf4) { length = 4; code_point = first & 0x07; }
	else return false;
	if (i + length > value.size()) return false;
	for (size_t j = 1; j < length; ++j) {
		const auto continuation = static_cast<unsigned char>(value[i + j]);
		if ((continuation & 0xc0) != 0x80) return false;
		code_point = (code_point << 6) | (continuation & 0x3f);
	}
	if ((length == 3 && ((first == 0xe0 && static_cast<unsigned char>(value[i + 1]) < 0xa0) ||
		(first == 0xed && static_cast<unsigned char>(value[i + 1]) >= 0xa0))) ||
		(length == 4 && ((first == 0xf0 && static_cast<unsigned char>(value[i + 1]) < 0x90) ||
		(first == 0xf4 && static_cast<unsigned char>(value[i + 1]) >= 0x90)))) return false;
	return true;
}

std::optional<size_t> Utf8CodePoints(std::string_view value)
{
	size_t count = 0;
	for (size_t i = 0; i < value.size(); ++count) {
		uint32_t code_point = 0;
		size_t length = 0;
		if (!DecodeUtf8(value, i, code_point, length)) return std::nullopt;
		i += length;
	}
	return count;
}

bool UnicodeSpace(uint32_t code_point)
{
	return (code_point >= 0x09 && code_point <= 0x0d) || code_point == 0x20 || code_point == 0x85 ||
		code_point == 0xa0 || code_point == 0x1680 || (code_point >= 0x2000 && code_point <= 0x200a) ||
		code_point == 0x2028 || code_point == 0x2029 || code_point == 0x202f || code_point == 0x205f ||
		code_point == 0x3000;
}

std::optional<std::string> TrimUnicodeSpace(std::string_view value)
{
	size_t begin = std::string_view::npos;
	size_t end = 0;
	for (size_t i = 0; i < value.size();) {
		uint32_t code_point = 0;
		size_t length = 0;
		if (!DecodeUtf8(value, i, code_point, length)) return std::nullopt;
		if (!UnicodeSpace(code_point)) {
			if (begin == std::string_view::npos) begin = i;
			end = i + length;
		}
		i += length;
	}
	return begin == std::string_view::npos ? std::string{} : std::string(value.substr(begin, end - begin));
}

bool ScheduleName(const json& s)
{
	// The beta limit is 80 Unicode code points, not 80 UTF-8 bytes.
	if (!Text(s, 80 * 4)) return false;
	const auto& value = s.get_ref<const std::string&>();
	const auto trimmed = TrimUnicodeSpace(value);
	const auto code_points = Utf8CodePoints(value);
	return trimmed && *trimmed == value && code_points && *code_points <= 80;
}

bool NormalizeName(json& item)
{
	if (!item.is_object() || !item.contains("name") || !item.at("name").is_string()) return true;
	const auto trimmed = TrimUnicodeSpace(item.at("name").get_ref<const std::string&>());
	if (!trimmed) return false;
	if (item.at("name") != *trimmed) item["name"] = *trimmed;
	return true;
}

bool Identity(const json& s)
{
	return ScheduleName(s.at("name")) && Text(s.at("node"), 128) && Text(s.at("process"), 64);
}

std::optional<int64_t> Next(const json& s, int64_t after)
{
	if (!s.at("once_at").is_null()) return s.at("once_at").get<int64_t>();
	return NextOccurrence(s.at("timezone"), s.at("time"), s.at("days").get<std::vector<int>>(), after);
}

// Both API input and recovered disk state pass through the same checks.
bool Valid(const json& s, bool saved, int64_t now)
{
	if (!s.is_object() || s.size() != (saved ? 11 : 10) || !Number(s.at("id"), saved ? 1 : 0, MaxId) ||
	    !Identity(s) || !s.at("enabled").is_boolean() || !Number(s.at("warning_minutes"), 0, 60) ||
	    !Text(s.at("timezone"), 100) || !ValidZone(s.at("timezone")) ||
	    !s.at("days").is_array() || !s.at("time").is_string()) return false;
	if (s.at("once_at").is_null()) {
		if (s.at("days").size() > 7) return false;
		for (const auto& d : s.at("days")) if (!Number(d, 0, 6)) return false;
		if (!Next(s, now)) return false;
	} else if (!Number(s.at("once_at"), 1, MaxTime) || !s.at("days").empty() || s.at("time") != "") {
		return false;
	}
	if (!saved) return !s.at("enabled").get<bool>() || *Next(s, now) > now;
	const auto& due = s.at("next_run");
	return s.at("enabled").get<bool>() ? Number(due, 1, MaxTime) &&
		(s.at("once_at").is_null() || s.at("once_at") == due) : due.is_null();
}

json Target(const json& s, const json& targets)
{
	for (const auto& t : targets) {
		if (s.at("node") == t.at("node") && s.at("process") == t.at("name")) return t;
	}
	return nullptr;
}

void Record(json& state, json run, const std::string& outcome, const std::string& message)
{
	run.erase("members"); // Bound history independently of installation size.
	run["status"] = outcome;
	run["message"] = message;
	auto& history = state["history"];
	history.insert(history.begin(), run);
	if (history.size() > 100) history.erase(history.end() - 1);
}

} // namespace

Scheduler::Scheduler(IO hooks) : io(std::move(hooks)), state({
	{"version", 1}, {"revision", 0}, {"sequence", 0}, {"schedules", json::array()},
	{"active", nullptr}, {"history", json::array()}
}) {}

bool Scheduler::Commit(json next)
{
	if (!healthy) return false;
	next["revision"] = state.at("revision").get<int64_t>() + 1;
	if (!io.save(next)) {
		healthy = false;
		return false;
	}
	state = std::move(next);
	return true;
}

bool Scheduler::Restore(const json& saved, int64_t now)
{
	last_warning = -1;
	boot = now;
	healthy = false;
	try {
		if (!saved.is_object() || saved.size() != 6 || saved.at("version") != 1 ||
		    !Number(saved.at("revision"), 0, MaxId) || !Number(saved.at("sequence"), 0, MaxId) ||
		    !saved.at("schedules").is_array() || saved.at("schedules").size() > 32 ||
		    !saved.at("history").is_array() || saved.at("history").size() > 100) return false;
		auto next = saved;
		auto& active = next["active"];
		std::set<int64_t> ids;
		bool changed = false;
		for (auto& s : next["schedules"]) {
			const auto original = s;
			if (!NormalizeName(s)) return false;
			if (s != original) changed = true;
			if (!Valid(s, true, now) || s.at("id") > saved.at("sequence") || !ids.insert(s.at("id").get<int64_t>()).second) return false;
			if (s.at("enabled") == true && s.at("once_at").is_null()) {
				const auto due = s.at("next_run").get<int64_t>();
				if (Next(s, due - 1) != due) {
					// Keep the current claim separate if local time rules changed.
					auto after = now;
					if (!active.is_null() && active.at("schedule_id") == s.at("id")) {
						if (!Number(active.at("restart_at"), 1, MaxTime)) return false;
						after = std::max(after, active.at("restart_at").get<int64_t>());
					}
					const auto future = Next(s, after);
					if (!future) return false;
					s["next_run"] = *future;
					changed = true;
				}
			}
		}
		if (!NormalizeName(active)) return false;
		if (active != saved.at("active")) changed = true;
		for (size_t i = 0; i < next["history"].size(); ++i) {
			if (!NormalizeName(next["history"][i])) return false;
			if (next["history"][i] != saved.at("history").at(i)) changed = true;
		}
		const auto valid_run = [&](const json& r) {
			return Identity(r) && Number(r.at("id"), 1, saved.at("sequence")) &&
				Number(r.at("schedule_id"), 1, saved.at("sequence")) && Number(r.at("restart_at"), 1, MaxTime) &&
				Text(r.at("status"), 32) && r.at("message").is_string();
		};
		for (const auto& r : next.at("history")) if (!valid_run(r)) return false;
		if (!active.is_null()) {
			if (!valid_run(active) || (active.at("status") != "countdown" && active.at("status") != "restarting") ||
			    !Number(active.at("pid"), 1, INT32_MAX) || !Number(active.at("started_at"), 1, MaxTime)) return false;
			if (active.at("process") == node::InstallationTarget) {
				const auto& members = active.at("members");
				if (!members.is_array() || members.empty() || members.size() > 128) return false;
				for (const auto& m : members) {
					if (m.size() != 4 || !Text(m.at("name"), 64) || !Text(m.at("role"), 16) ||
					    !Number(m.at("pid"), 1, INT32_MAX) || !Number(m.at("started_at"), 1, MaxTime)) return false;
				}
			} else if (active.contains("members")) return false;
			const auto& entries = next["schedules"];
			const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto& s) { return s.at("id") == active.at("schedule_id"); });
			if (it == entries.end() || it->at("node") != active.at("node") || it->at("process") != active.at("process") ||
			    (!it->at("next_run").is_null() && it->at("next_run") <= active.at("restart_at"))) return false;
		}
		state = saved;
		healthy = true;
		if (changed && !Commit(std::move(next))) return false;
		const auto& restored_active = state.at("active");
		if (!restored_active.is_null()) {
			if (restored_active.at("status") == "restarting") End("interrupted", "Control restarted after dispatch was claimed. Verify the affected processes.");
			else if (restored_active.at("restart_at") <= now) End("skipped", "Deadline passed while control was offline");
		}
		return healthy;
	} catch (const json::exception&) {
		healthy = false;
		return false;
	}
}

json Scheduler::View(int64_t now) const
{
	auto out = state;
	out.erase("sequence");
	out.erase("version");
	out["now"] = now;
	out["targets"] = json::array();
	for (const auto& t : io.targets()) {
		json entry{{"node", t.at("node")}, {"name", t.at("name")}};
		if (t.contains("members")) {
			for (const auto& m : t.at("members")) entry["members"].push_back(m.at("name"));
		}
		out["targets"].push_back(std::move(entry));
	}
	return out;
}

Result Scheduler::Change(const json& body, int64_t now)
{
	const Result invalid{400, "Invalid schedule, time, days or warning interval"};
	const Result unavailable{503, "Schedule storage unavailable. Check the state file before restarting HS Control."};
	if (!healthy) return unavailable;
	try {
		if (body.size() != 3 || !Number(body.at("revision"), 0, MaxId)) return invalid;
		if (body.at("revision") != state.at("revision")) return {409, "Schedule state changed. Refresh and review before retrying."};
		const auto& action = body.at("action");
		const auto& active = state.at("active");
		if (action == "cancel") {
			if (!Number(body.at("id"), 1, MaxId)) return invalid;
			if (!Active() || active.at("id") != body.at("id") || active.at("status") != "countdown")
				return {409, "This countdown is no longer cancellable"};
			End("cancelled", "Cancelled by operator");
			if (healthy) io.warn(0);
			return healthy ? Result{200, ""} : unavailable;
		}
		if (action != "save" && action != "delete") return invalid;
		auto next = state;
		auto& entries = next["schedules"];
		const auto& id = action == "save" ? body.at("schedule").at("id") : body.at("id");
		if (!Number(id, 0, MaxId)) return invalid;
		if (Active() && active.at("schedule_id") == id) return {409, "Cancel the countdown or wait for completion"};
		auto it = std::find_if(entries.begin(), entries.end(), [&](const auto& s) { return s.at("id") == id; });
		if (it == entries.end() && (id != 0 || action == "delete")) return {404, "Schedule not found"};
		if (action == "delete") {
			entries.erase(it);
		} else {
			auto s = body.at("schedule");
			if (s.is_object() && s.contains("name") && s.at("name").is_string()) {
				const auto trimmed = TrimUnicodeSpace(s.at("name").get_ref<const std::string&>());
				if (!trimmed) return invalid;
				s["name"] = *trimmed;
			}
			if (!Valid(s, false, now)) return invalid;
			if (s.at("enabled") == true && Target(s, io.targets()).is_null()) return {409, "Choose an available restart target"};
			s["next_run"] = s.at("enabled") == true ? json(*Next(s, now)) : json(nullptr);
			if (it == entries.end()) {
				if (entries.size() >= 32) return {409, "At most 32 schedules"};
				next["sequence"] = next["sequence"].get<int64_t>() + 1;
				s["id"] = next["sequence"];
				entries.push_back(std::move(s));
			} else {
				*it = std::move(s);
			}
		}
		return Commit(std::move(next)) ? Result{200, ""} : unavailable;
	} catch (const json::exception&) {
		return invalid;
	}
}

void Scheduler::End(const std::string& outcome, const std::string& message)
{
	auto next = state;
	Record(next, next.at("active"), outcome, message);
	next["active"] = nullptr;
	if (Commit(std::move(next))) io.audit(state.at("history").at(0));
}

void Scheduler::AwaitReadiness(int64_t run, int64_t now)
{
	if (!in_flight || !Active() || state.at("active").at("id") != run || readiness_deadline) return;
	if (!healthy) { in_flight = false; return; }
	readiness_deadline = now + 120;
}

void Scheduler::Complete(int64_t run, const std::string& outcome, const std::string& message)
{
	if (!in_flight || !Active() || state.at("active").at("id") != run) return;
	in_flight = false;
	readiness_deadline = 0;
	if (healthy) End(outcome, message);
}

void Scheduler::Tick(int64_t now)
{
	if (!healthy) {
		if (readiness_deadline && now >= readiness_deadline) in_flight = false;
		return;
	}
	if (readiness_deadline) {
		const auto& run = state.at("active");
		const auto target = Target(run, io.targets());
		const auto& before = run.at("members");
		bool ready = !target.is_null() && target.contains("members") && target.at("members").size() == before.size() &&
			target.value("world_since", int64_t{0}) >= run.at("restart_at");
		for (size_t i = 0; ready && i < before.size(); ++i) {
			const auto& after = target.at("members").at(i);
			ready = after.at("name") == before[i].at("name") && after.at("role") == before[i].at("role") &&
				after.at("pid") != before[i].at("pid") && after.at("started_at") >= run.at("restart_at");
		}
		if (ready) Complete(run.at("id"), "succeeded", "Game processes restarted. World and zone hosts reconnected.");
		else if (now >= readiness_deadline) Complete(run.at("id"), "failed", "Readiness timed out. Verify world and zone hosts.");
		if (!healthy) return;
	}
	const auto& current = state.at("schedules");
	const bool pending = std::any_of(current.begin(), current.end(), [now](const json& s) {
		return !s.at("next_run").is_null() && now >= s.at("next_run").get<int64_t>() - 60 * s.at("warning_minutes").get<int>();
	});
	if (!pending && !Active()) return;
	// Consume the occurrence when the countdown starts. A one-time schedule
	// can be disabled and still have a cancellable active run.
	auto next = state;
	auto& entries = next["schedules"];
	std::stable_sort(entries.begin(), entries.end(), [](const json& a, const json& b) {
		return !a.at("next_run").is_null() && (b.at("next_run").is_null() || a.at("next_run") < b.at("next_run"));
	});
	bool changed = false;
	json events = json::array();
	for (auto& s : entries) {
		if (s.at("next_run").is_null()) continue;
		const auto due = s.at("next_run").get<int64_t>();
		if (now < due - 60 * s.at("warning_minutes").get<int>()) continue;
		changed = true;
		if (s.at("once_at").is_null()) {
			const auto future = Next(s, std::max(now, due));
			if (!future) { healthy = false; return; }
			s["next_run"] = *future;
		} else {
			s["enabled"] = false;
			s["next_run"] = nullptr;
		}
		const auto id = next["sequence"].get<int64_t>() + 1;
		next["sequence"] = id;
		json run{{"id", id}, {"schedule_id", s.at("id")}, {"name", s.at("name")}, {"node", s.at("node")},
			{"process", s.at("process")}, {"restart_at", due}, {"status", "countdown"}, {"message", ""}};
		const auto target = Target(s, io.targets());
		std::string why;
		if (due <= boot || now - due > 30) why = "Missed deadline";
		else if (!next.at("active").is_null() || io.busy()) why = "Another cluster operation is active";
		else if (target.is_null()) why = "Restart target is stopped or unavailable";
		if (!why.empty()) {
			Record(next, run, "skipped", why);
			events.push_back(next["history"].front());
			continue;
		}
		if (target.contains("members")) run["members"] = target.at("members");
		run["pid"] = target.at("pid");
		run["started_at"] = target.at("started_at");
		next["active"] = run;
		last_warning = -1;
		events.push_back(run);
	}
	if (changed) {
		if (!Commit(std::move(next))) return;
		for (const auto& event : events) io.audit(event);
	}
	if (!Active()) return;
	const auto run = state.at("active");
	if (run.at("status") != "countdown") return;
	const auto remaining = run.at("restart_at").get<int64_t>() - now;
	if (remaining > 0) {
		const auto minutes = static_cast<int>((remaining + 59) / 60);
		if (minutes != last_warning && minutes <= 60) {
			last_warning = minutes;
			io.warn(minutes);
		}
		return;
	}
	const auto target = Target(run, io.targets());
	if (remaining < -30 || io.busy() || target.is_null() || target.at("pid") != run.at("pid") ||
	    target.at("started_at") != run.at("started_at") ||
	    (run.at("process") == node::InstallationTarget && (!target.contains("members") || target.at("members") != run.at("members")))) {
		End("skipped", "Missed deadline, busy cluster or changed target");
		if (healthy && last_warning > 0) io.warn(0);
		return;
	}
	auto claimed = state;
	claimed["active"]["status"] = "restarting";
	if (!Commit(std::move(claimed))) return;
	const auto dispatch = state.at("active");
	io.audit(dispatch);
	in_flight = true;
	io.restart(dispatch); // may complete synchronously
}

} // namespace hs::control::restarts
