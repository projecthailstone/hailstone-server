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
#include "hs-control/ws_hub.h"
#include "hs-control/live_hosts.h"

#include "hs-control/jobs.h"

#include <charconv>
#include <cmath>

namespace hs::control::ws {

using json = nlohmann::json;

namespace {

std::string Dump(const json& j)
{
	return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::string ErrorText(const std::string& message)
{
	return Dump(json{{"type", "error"}, {"message", message}});
}

bool ReadUnsigned(const json& value, uint64_t& out)
{
	if (!value.is_number_integer()) return false;
	if (value.is_number_unsigned()) {
		out = value.get<uint64_t>();
		return true;
	}
	const auto signed_value = value.get<int64_t>();
	if (signed_value < 0) return false;
	out = static_cast<uint64_t>(signed_value);
	return true;
}

std::optional<LivePositionsKey> ParseLivePositionsTopicImpl(std::string_view topic)
{
	constexpr std::string_view prefix = "live/positions/";
	if (topic.substr(0, prefix.size()) != prefix || topic.size() > prefix.size() + 64 + 1 + 32 + 1 + 10) {
		return std::nullopt;
	}
	topic.remove_prefix(prefix.size());
	const auto a = topic.find('/');
	if (a == std::string_view::npos || a == 0 || a > 64) return std::nullopt;
	const auto host = topic.substr(0, a);
	if (host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != std::string_view::npos) {
		return std::nullopt;
	}
	topic.remove_prefix(a + 1);
	const auto b = topic.find('/');
	if (b == std::string_view::npos || b == 0 || b > 32) return std::nullopt;
	const auto zone = topic.substr(0, b);
	if (zone.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string_view::npos) return std::nullopt;
	topic.remove_prefix(b + 1);
	uint32_t instance = 0;
	if (topic.empty() || topic.size() > 10 || topic.find_first_not_of("0123456789") != std::string_view::npos) return std::nullopt;
	const auto [end, error] = std::from_chars(topic.data(), topic.data() + topic.size(), instance);
	if (error != std::errc{} || end != topic.data() + topic.size() ||
		(topic.size() > 1 && topic.front() == '0')) return std::nullopt;
	return LivePositionsKey{std::string(host), std::string(zone), instance};
}

std::optional<LivePlayKey> ParseLivePlayTopicImpl(std::string_view topic)
{
	constexpr std::string_view prefix = "live/play/";
	if (topic.substr(0, prefix.size()) != prefix || topic.size() > kMaxTopicBytes) return std::nullopt;
	topic.remove_prefix(prefix.size());
	const auto a = topic.find('/');
	if (a == std::string_view::npos || a == 0 || a > 64) return std::nullopt;
	const auto host = topic.substr(0, a);
	if (host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != std::string_view::npos) return std::nullopt;
	topic.remove_prefix(a + 1);
	const auto b = topic.find('/');
	if (b == std::string_view::npos || b == 0 || b > 32) return std::nullopt;
	const auto zone = topic.substr(0, b);
	if (zone.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string_view::npos) return std::nullopt;
	topic.remove_prefix(b + 1);
	if (topic.size() != 36 || topic[8] != '-' || topic[13] != '-' || topic[18] != '-' || topic[23] != '-') return std::nullopt;
	bool nonzero = false;
	for (size_t i = 0; i < topic.size(); ++i) {
		if (i == 8 || i == 13 || i == 18 || i == 23) continue;
		const char c = topic[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return std::nullopt;
		nonzero = nonzero || c != '0';
	}
	if (!nonzero) return std::nullopt;
	return LivePlayKey{std::string(host), std::string(zone), std::string(topic)};
}

} // namespace

std::optional<LivePositionsKey> ParseLivePositionsTopic(std::string_view topic)
{
	return ParseLivePositionsTopicImpl(topic);
}

std::optional<LivePlayKey> ParseLivePlayTopic(std::string_view topic)
{
	return ParseLivePlayTopicImpl(topic);
}

bool HasMatchingLivePositionTopic(const std::set<std::string>& topics, const LivePlayKey& play)
{
	return topics.count("live/positions/" + play.host + "/" + play.zone + "/0") != 0;
}

bool HasNewLivePositionsSubscriber(const std::set<uint64_t>& previous, const std::set<uint64_t>& current)
{
	for (const auto id : current) {
		if (!previous.count(id)) return true;
	}
	return false;
}

std::optional<std::map<uint32_t, nlohmann::json>> ParseLivePositionRows(const nlohmann::json& rows)
{
	constexpr size_t kMaxRows = 6000;
	if (!rows.is_array() || rows.size() > kMaxRows) return std::nullopt;
	std::map<uint32_t, nlohmann::json> out;
	const auto uint_field = [](const nlohmann::json& value, uint64_t max) {
		if (!value.is_number_integer()) return false;
		if (value.is_number_unsigned()) return value.get<uint64_t>() <= max;
		const auto signed_value = value.get<int64_t>();
		return signed_value >= 0 && static_cast<uint64_t>(signed_value) <= max;
	};
	const auto valid_health = [&uint_field](const nlohmann::json& health, const nlohmann::json& kind) {
		constexpr uint64_t kMaxSafeInteger = 9007199254740991ULL;
		if (health.is_null()) return true;
		return (kind == 1 || kind == 2) && health.is_object() && health.size() == 2 &&
			health.contains("current") && health.contains("maximum") &&
			uint_field(health["current"], kMaxSafeInteger) && uint_field(health["maximum"], kMaxSafeInteger) &&
			health["current"].get<uint64_t>() <= health["maximum"].get<uint64_t>();
	};
	for (const auto& row : rows) {
		uint64_t raw = 0;
		if (!row.is_array() || row.size() < 17 || row.size() > 19 || !ReadUnsigned(row[0], raw)) return std::nullopt;
		if (raw == 0 || raw > UINT32_MAX) return std::nullopt;
		if (!uint_field(row[1], 4) || !row[6].is_string() || row[6].get_ref<const std::string&>().size() > 256 ||
			!uint_field(row[14], 255) || !uint_field(row[15], UINT32_MAX) || row[16] != 0) return std::nullopt;
		const auto kind = row[1].get<uint64_t>();
		if (row[15] != 0 && kind != 1 && kind != 2 && kind != 3) return std::nullopt;
		for (size_t i : {2u, 3u, 4u, 5u, 12u, 13u}) {
			if (!row[i].is_number() || !std::isfinite(row[i].get<double>())) return std::nullopt;
		}
		for (size_t i : {7u, 8u, 9u, 10u, 11u}) {
			if (!uint_field(row[i], UINT32_MAX)) return std::nullopt;
		}
		if (row.size() == 18 && !(uint_field(row[17], 1) || valid_health(row[17], row[1]))) return std::nullopt;
		if (row.size() == 19 && (!uint_field(row[17], 1) || !valid_health(row[18], row[1]))) return std::nullopt;
		if (!out.emplace(static_cast<uint32_t>(raw), row).second) return std::nullopt;
	}
	return out;
}

bool LivePositionRowsMatchRequest(const std::map<uint32_t, nlohmann::json>& rows, bool combat, bool health)
{
	std::optional<bool> extension_present;
	for (const auto& entry : rows) {
		const auto& row = entry.second;
		size_t requested_width = 17;
		if (combat) {
			if (row.size() <= requested_width || !row[requested_width].is_number_integer()) return false;
			const auto& field = row[requested_width];
			if ((field.is_number_unsigned() && field.get<uint64_t>() > 1) ||
			    (field.is_number_integer() && !field.is_number_unsigned() &&
			     (field.get<int64_t>() < 0 || field.get<int64_t>() > 1))) return false;
			++requested_width;
		}
		const bool has_extension = row.size() == requested_width + 1;
		if (row.size() != requested_width && !has_extension) return false;
		if (has_extension && (!health || (!row.back().is_null() && !row.back().is_object()))) return false;
		if (extension_present && *extension_present != has_extension) return false;
		extension_present = has_extension;
	}
	return true;
}

std::optional<LivePositionFrame> ParseLivePositionFrame(const nlohmann::json& value)
{
	if (!value.is_object()) return std::nullopt;
	const auto seq = value.find("seq");
	const auto full = value.find("full");
	const auto changes = value.find("changes");
	const auto removed = value.find("removed");
	uint64_t raw_seq = 0;
	if (seq == value.end() || !ReadUnsigned(*seq, raw_seq) || raw_seq == 0 || raw_seq > UINT32_MAX ||
		full == value.end() || !full->is_boolean() ||
		changes == value.end() || removed == value.end() || !removed->is_array()) return std::nullopt;
	auto parsed_changes = ParseLivePositionRows(*changes);
	if (!parsed_changes) return std::nullopt;
	LivePositionFrame frame;
	frame.seq = static_cast<uint32_t>(raw_seq);
	frame.full = full->get<bool>();
	frame.changes = std::move(*parsed_changes);
	if (frame.full && !removed->empty()) return std::nullopt;
	for (const auto& id : *removed) {
		uint64_t raw_id = 0;
		if (!ReadUnsigned(id, raw_id) || raw_id == 0 || raw_id > UINT32_MAX ||
			!frame.removed.insert(static_cast<uint32_t>(raw_id)).second) return std::nullopt;
	}
	return frame;
}

std::optional<ClientMessage> ParseClientMessage(std::string_view text, std::string& error)
{
	if (text.size() > kMaxMessageBytes) {
		error = "message too long";
		return std::nullopt;
	}
	const auto j = json::parse(text.begin(), text.end(), nullptr, false);
	if (j.is_discarded() || !j.is_object() || !j.contains("type") || !j["type"].is_string()) {
		error = "a message is a JSON object with a type";
		return std::nullopt;
	}
	ClientMessage m;
	m.type = j["type"].get<std::string>();
	if (m.type == "ping") {
		return m;
	}
	if (m.type != "subscribe" && m.type != "unsubscribe") {
		error = "type is subscribe, unsubscribe or ping";
		return std::nullopt;
	}
	if (!j.contains("topics") || !j["topics"].is_array() || j["topics"].size() > kMaxTopics) {
		error = "topics is a list of at most 64 topic names";
		return std::nullopt;
	}
	for (const auto& t : j["topics"]) {
		if (!t.is_string() || t.get<std::string>().empty() || t.get<std::string>().size() > kMaxTopicBytes) {
			error = "a topic is a name of 1 to 192 characters";
			return std::nullopt;
		}
		m.topics.push_back(t.get<std::string>());
	}
	if (j.contains("from")) {
		if (m.type != "subscribe" || !j["from"].is_object()) {
			error = "from is an object of job topics and byte offsets, on a subscribe";
			return std::nullopt;
		}
		for (auto it = j["from"].begin(); it != j["from"].end(); ++it) {
			if (!JobTopicId(it.key()) || !it.value().is_number_unsigned()) {
				error = "from maps a job topic (jobs/<id>) to a byte offset";
				return std::nullopt;
			}
			m.from[it.key()] = it.value().get<uint64_t>();
		}
	}
	return m;
}

std::string EventText(const std::string& topic, const json& data)
{
	return Dump(json{{"type", "event"}, {"topic", topic}, {"data", data}});
}

std::optional<uint64_t> JobTopicId(std::string_view topic)
{
	constexpr std::string_view prefix = "jobs/";
	if (topic.substr(0, prefix.size()) != prefix) {
		return std::nullopt;
	}
	const auto digits = topic.substr(prefix.size());
	if (digits.empty() || digits.size() > 19 || digits.find_first_not_of("0123456789") != std::string_view::npos ||
		(digits.size() > 1 && digits.front() == '0')) {
		return std::nullopt;
	}
	return std::stoull(std::string(digits));
}

std::string TopicRefusal(const std::string& topic, const auth::Caller& caller, const Jobs* jobs,
	const std::set<std::string>* live_position_hosts)
{
	const auto need = [&](auth::Permissions p, const char* name) {
		return (caller.perms & p) == p ? std::string() : std::string("needs ") + name;
	};
	if (topic == "world" || topic == "content.version") {
		return need(auth::kStatusRead, "status.read");
	}
	if (topic == "changesets") {
		return need(auth::kChangesRead, "changes.read");
	}
	if (topic == "audit") {
		return need(auth::kAuditRead, "audit.read");
	}
	if (topic == "processes") { // slice D5-4a: hs-node process exits and node links
		return need(auth::kClusterRead, "cluster.read");
	}
	if (topic == "cluster") { // slice H5-7: hosts, drains, placement and isolation changes
		return need(auth::kClusterRead, "cluster.read");
	}
	if (const auto key = ParseLivePositionsTopic(topic)) {
		const auto permission = need(auth::kLivePositionsRead, "live.positions.read");
		if (!permission.empty()) return permission;
		if (!live_position_hosts || !LiveHostAllowed(*live_position_hosts, key->host)) return "live-position host is not configured";
		return {};
	}
	if (const auto key = ParseLivePlayTopic(topic)) {
		const auto permission = need(auth::kLivePositionsRead | auth::kClusterManage, "live.positions.read and cluster.manage");
		if (!permission.empty()) return permission;
		if (!live_position_hosts || !LiveHostAllowed(*live_position_hosts, key->host)) return "live-position host is not configured";
		return {};
	}
	// slice D5-6a: a deploy's steps as they are recorded (hot-patch-ops.md 13.4), deploy/<id>
	if (topic.size() > 7 && topic.compare(0, 7, "deploy/") == 0 &&
		topic.size() <= 7 + 20 && topic.find_first_not_of("0123456789", 7) == std::string::npos) {
		return need(auth::kDeployRead, "deploy.read");
	}
	if (const auto id = JobTopicId(topic)) {
		const auto job = jobs ? jobs->Get(*id, SIZE_MAX) : std::nullopt;
		// someone else's job is not shown, not even that it exists (as GET jobs/{id})
		if (!job || !Jobs::MayRead(*job, caller.admin_id, caller.perms & auth::kAuditRead)) {
			return "no such job";
		}
		return "";
	}
	return "unknown topic";
}

std::optional<json> NextJobEvent(const Jobs& jobs, JobCursor& c, size_t max_chunk)
{
	if (c.done) {
		return std::nullopt;
	}
	const auto view = jobs.Get(c.job, c.offset);
	if (!view) {
		c.done = true;
		return json{{"state", "gone"}, {"finished", true}, {"offset", c.offset}, {"output", ""}, {"next", c.offset},
			{"truncated", false}, {"result", nullptr}};
	}
	// an offset past the end (a client that asked for more than there is) starts at the end
	const size_t start = std::min(c.offset, view->next);
	std::string  out   = view->output;
	if (out.size() > max_chunk) {
		// cut on a character boundary (a chunk smaller than one character still moves on)
		const auto cut = Utf8Cut(out, max_chunk);
		out.resize(cut ? cut : max_chunk);
	}
	const size_t next     = start + out.size();
	const bool   all_sent = next >= view->next;
	const bool   finished = JobFinished(view->state) && all_sent;
	const auto   state    = finished || !JobFinished(view->state) ? std::string(JobStateName(view->state)) : std::string("running");
	if (out.empty() && state == c.state && !finished) {
		return std::nullopt;
	}
	json e{
		{"state", state},
		{"finished", finished},
		{"offset", start},
		{"output", out},
		{"next", next},
		{"truncated", view->truncated},
	};
	if (finished) {
		e["result"] = view->result;
		c.done      = true;
	}
	c.offset = next;
	c.state  = state;
	return e;
}

uint64_t Hub::Add(auth::Caller caller, SendFn send, CloseFn close)
{
	const auto id = m_next++;
	m_conns.emplace(id, Conn{std::move(caller), std::move(send), std::move(close), {}, {}});
	return id;
}

void Hub::Remove(uint64_t id)
{
	m_conns.erase(id);
}

void Hub::Send(Conn& c, const std::string& text)
{
	if (c.send) {
		c.send(text);
	}
}

void Hub::Close(uint64_t id, uint16_t code, const std::string& reason)
{
	auto it = m_conns.find(id);
	if (it == m_conns.end()) {
		return;
	}
	auto close = std::move(it->second.close);
	m_conns.erase(it); // gone from the hub at once; the transport's own close callback finds nothing
	if (close) {
		close(code, reason);
	}
}

void Hub::OnText(uint64_t id, std::string_view text)
{
	auto it = m_conns.find(id);
	if (it == m_conns.end()) {
		return;
	}
	if (text.size() > kMaxMessageBytes) {
		Close(id, kClosePolicy, "message too long");
		return;
	}
	std::string error;
	const auto  m = ParseClientMessage(text, error);
	if (!m) {
		Send(it->second, ErrorText(error));
		return;
	}
	if (m->type == "ping") {
		Send(it->second, Dump(json{{"type", "pong"}}));
		return;
	}
	if (m->type == "unsubscribe") {
		for (const auto& t : m->topics) {
			it->second.topics.erase(t);
			it->second.jobs.erase(t);
		}
		Send(it->second, Dump(json{{"type", "unsubscribed"}, {"topics", m->topics}}));
		return;
	}
	Subscribe(it->second, *m);
}

void Hub::Subscribe(Conn& c, const ClientMessage& m)
{
	json ok      = json::array();
	json refused = json::array();
	for (const auto& t : m.topics) {
		auto why = TopicRefusal(t, c.caller, m_jobs, &m_live_position_hosts);
		if (why.empty() && !c.topics.count(t) && c.topics.size() >= kMaxTopics) {
			why = "too many topics on one socket";
		}
		if (!why.empty()) {
			refused.push_back(json{{"topic", t}, {"why", why}});
			continue;
		}
		c.topics.insert(t);
		if (const auto job = JobTopicId(t)) {
			// a subscribe again (a reconnect) restarts the stream where the client says it is
			JobCursor cur;
			cur.job          = *job;
			const auto from  = m.from.find(t);
			cur.offset       = from == m.from.end() ? 0 : static_cast<size_t>(from->second);
			c.jobs[t]        = cur;
		}
		ok.push_back(t);
	}
	Send(c, Dump(json{{"type", "subscribed"}, {"topics", ok}, {"refused", refused}}));
}

void Hub::Publish(const std::string& topic, const json& data)
{
	const auto text = EventText(topic, data);
	std::vector<uint64_t> ids;
	for (const auto& [id, c] : m_conns) {
		if (c.topics.count(topic)) {
			ids.push_back(id);
		}
	}
	for (const auto id : ids) {
		auto it = m_conns.find(id); // a send may close a socket
		if (it != m_conns.end()) {
			Send(it->second, text);
		}
	}
}

void Hub::PumpJobs()
{
	if (!m_jobs) {
		return;
	}
	std::vector<uint64_t> ids;
	for (const auto& [id, c] : m_conns) {
		if (!c.jobs.empty()) {
			ids.push_back(id);
		}
	}
	for (const auto id : ids) {
		auto it = m_conns.find(id);
		if (it == m_conns.end()) {
			continue;
		}
		std::vector<std::string> texts;
		for (auto& [topic, cursor] : it->second.jobs) {
			if (auto e = NextJobEvent(*m_jobs, cursor)) {
				texts.push_back(EventText(topic, *e));
			}
		}
		// a finished stream is over: the topic goes too (a subscribe again starts it again)
		for (auto j = it->second.jobs.begin(); j != it->second.jobs.end();) {
			if (j->second.done) {
				it->second.topics.erase(j->first);
				j = it->second.jobs.erase(j);
			}
			else {
				++j;
			}
		}
		for (const auto& t : texts) {
			auto again = m_conns.find(id);
			if (again == m_conns.end()) {
				break;
			}
			Send(again->second, t);
		}
	}
}

void Hub::CloseKey(const std::string& key, uint16_t code, const std::string& reason)
{
	std::vector<uint64_t> ids;
	for (const auto& [id, c] : m_conns) {
		if (c.caller.Key() == key) {
			ids.push_back(id);
		}
	}
	for (const auto id : ids) {
		Close(id, code, reason);
	}
}

void Hub::UpdateCaller(uint64_t id, const std::optional<auth::Caller>& caller)
{
	auto it = m_conns.find(id);
	if (it == m_conns.end()) {
		return;
	}
	if (!caller) {
		Close(id, kCloseSessionEnded, "session ended");
		return;
	}
	it->second.caller = *caller;
	std::vector<std::string> lost;
	for (const auto& t : it->second.topics) {
		if (!TopicRefusal(t, *caller, m_jobs, &m_live_position_hosts).empty()) {
			lost.push_back(t);
		}
	}
	for (const auto& t : lost) {
		it->second.topics.erase(t);
		it->second.jobs.erase(t);
	}
	if (!lost.empty()) {
		Send(it->second, Dump(json{{"type", "unsubscribed"}, {"topics", lost}, {"why", "permissions changed"}}));
	}
}

void Hub::DropLivePlayTopics(uint64_t id)
{
	auto it = m_conns.find(id);
	if (it == m_conns.end()) return;
	std::vector<std::string> lost;
	for (const auto& topic : it->second.topics) {
		if (ParseLivePlayTopic(topic)) lost.push_back(topic);
	}
	for (const auto& topic : lost) it->second.topics.erase(topic);
	if (!lost.empty()) Send(it->second, Dump(json{{"type", "unsubscribed"}, {"topics", lost}, {"why", "authorization unavailable"}}));
}

void Hub::RetireLivePlayTopic(const std::string& topic)
{
	if (!ParseLivePlayTopic(topic)) return;
	const auto event = EventText(topic, json{{"status", "stale"}});
	std::vector<uint64_t> ids;
	for (const auto& [id, conn] : m_conns) {
		if (conn.topics.count(topic)) ids.push_back(id);
	}
	for (const auto id : ids) {
		auto it = m_conns.find(id);
		if (it == m_conns.end() || !it->second.topics.count(topic)) continue;
		Send(it->second, event);
		it = m_conns.find(id); // SendFn may synchronously remove its connection.
		if (it != m_conns.end()) it->second.topics.erase(topic);
	}
}

std::vector<std::pair<uint64_t, auth::Caller>> Hub::Callers() const
{
	std::vector<std::pair<uint64_t, auth::Caller>> out;
	for (const auto& [id, c] : m_conns) {
		out.emplace_back(id, c.caller);
	}
	return out;
}

bool Hub::HasSubscribers(const std::string& topic) const
{
	for (const auto& [id, c] : m_conns) {
		if (c.topics.count(topic)) {
			return true;
		}
	}
	return false;
}

std::set<std::string> Hub::TopicsOf(uint64_t id) const
{
	auto it = m_conns.find(id);
	return it == m_conns.end() ? std::set<std::string>() : it->second.topics;
}

} // namespace hs::control::ws
