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

#include "hs-control/jobs.h"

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

} // namespace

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
		if (!t.is_string() || t.get<std::string>().empty() || t.get<std::string>().size() > 64) {
			error = "a topic is a name of 1 to 64 characters";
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

std::string TopicRefusal(const std::string& topic, const auth::Caller& caller, const Jobs* jobs)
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
		auto why = TopicRefusal(t, c.caller, m_jobs);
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
		if (!TopicRefusal(t, *caller, m_jobs).empty()) {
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
