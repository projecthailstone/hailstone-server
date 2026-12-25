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
// The WebSocket's gate and timers (docs/server/management.md "WebSocket", slice M7). The hub itself is
// hs-control/ws_hub.cpp.

#include "hs-control/api/common.h"
#include "hs-control/live_hosts.h"
#include "hs-control/host_links.h"
#include "hs-control/ws_hub.h"

#include "common/event/timer.h"
#include "common/hs_audit.h"
#include "common/hs_host_protocol.h"

#include "fmt/format.h"

#include <atomic>
#include <chrono>
#include <map>
#include <set>

namespace hs::control::api {

void PublishEvent(Services& s, const std::string& topic, const json& data)
{
	auto alive = s.hub_alive;
	if (!alive || !alive->load()) return;
	auto* hub = s.hub;
	s.loop.Post([hub, alive = std::move(alive), topic, data] {
		if (alive->load() && hub) hub->Publish(topic, data);
	});
}

struct WebSocketGate::Impl {
	struct LiveCache {
		uint32_t seq = 0;
		std::set<uint64_t> subscribers;
		std::map<uint32_t, json> rows;
	};

	Services&                  s;
	ws::Hub&                   hub;
	std::shared_ptr<std::atomic_bool> alive = std::make_shared<std::atomic_bool>(true);
	std::unique_ptr<EQ::Timer> pump, recheck, audit, live_positions;
	std::map<std::string, LiveCache> live_cache;
	std::set<std::string> live_pending;
	std::set<std::string> live_capacity;
	std::map<std::string, std::string> live_failed;
	std::map<std::string, std::chrono::steady_clock::time_point> live_play_next;
	std::set<std::string> live_play_pending;
	std::set<std::string> live_play_failed;
	std::set<std::string> live_play_capacity;
	std::map<uint64_t, std::chrono::steady_clock::time_point> live_play_verified;
	bool                       rechecking     = false;
	bool                       audit_running  = false;
	uint64_t                   audit_latest   = 0;
	bool                       audit_known    = false;

	Impl(Services& services, ws::Hub& h) : s(services), hub(h) {}

	void PublishLiveFailure(const std::string& topic, const char* status)
	{
		live_cache.erase(topic);
		auto it = live_failed.find(topic);
		if (it != live_failed.end() && it->second == status) return;
		live_failed[topic] = status;
		hub.Publish(topic, json{{"status", status}});
	}

	void PollLivePositions()
	{
		if (!s.hosts) return;
		const auto now = std::chrono::steady_clock::now();
		std::map<std::string, std::pair<ws::LivePositionsKey, std::set<uint64_t>>> active;
		std::map<std::string, std::pair<ws::LivePlayKey, std::set<uint64_t>>> active_play;
		for (const auto& [id, caller] : hub.Callers()) {
			const auto topics = hub.TopicsOf(id);
			for (const auto& topic : topics) {
				if (auto key = ws::ParseLivePositionsTopic(topic)) {
					auto it = active.try_emplace(topic, std::move(*key), std::set<uint64_t>{}).first;
					it->second.second.insert(id);
				}
				else if (auto key = ws::ParseLivePlayTopic(topic)) {
					const auto verified = live_play_verified.find(id);
					if (verified != live_play_verified.end() && now - verified->second < std::chrono::seconds(10) &&
					    ws::HasMatchingLivePositionTopic(topics, *key)) {
						auto it = active_play.try_emplace(topic, std::move(*key), std::set<uint64_t>{}).first;
						it->second.second.insert(id);
					}
				}
			}
		}
		for (auto it = live_play_next.begin(); it != live_play_next.end();) {
			if (!active_play.count(it->first) && !live_play_pending.count(it->first)) {
				live_play_failed.erase(it->first);
				it = live_play_next.erase(it);
			} else ++it;
		}
		for (auto it = live_play_failed.begin(); it != live_play_failed.end();) {
			if (!active_play.count(*it) && !live_play_pending.count(*it)) it = live_play_failed.erase(it);
			else ++it;
		}
		std::set<std::string> play_capacity;
		size_t play_admitted = 0;
		for (const auto& [topic, entry] : active_play) {
			const auto& key = entry.first;
			if (!LiveHostAllowed(s.live_position_hosts, key.host)) continue;
			if (play_admitted >= 64) {
				play_capacity.insert(topic);
				if (!live_play_capacity.count(topic)) hub.Publish(topic, json{{"status", "capacity"}});
				continue;
			}
			++play_admitted;
			if (live_play_failed.count(topic) || live_play_pending.count(topic)) continue;
			auto next = live_play_next.find(topic);
			if (next != live_play_next.end() && now < next->second) continue;
			live_play_next[topic] = now + std::chrono::seconds(10);
			live_play_pending.insert(topic);
			s.hosts->Request(key.host, hs::hosts::op::kZoneControlPlay,
				json{{"zone", key.zone}, {"instance_id", 0}, {"token", key.token}},
				[this, alive = alive, loop = &s.loop, topic](protocol::PendingRequests::Result result) mutable {
					if (!alive->load()) return;
					loop->Post([this, alive, topic, result = std::move(result)]() mutable {
						if (!alive->load()) return;
						live_play_pending.erase(topic);
						if (!hub.HasSubscribers(topic)) {
							live_play_next.erase(topic);
							live_play_failed.erase(topic);
							return;
						}
						const json* data = nullptr;
						if (result.body.is_object()) {
							const auto it = result.body.find("data");
							if (it != result.body.end() && it->is_object()) data = &*it;
						}
					const bool valid_data = data && data->contains("status") && data->at("status").is_string() &&
						data->at("status") == "active" && data->contains("retained") && data->at("retained").is_boolean() &&
						data->at("retained").get<bool>() && data->contains("remaining_ms") && data->at("remaining_ms").is_number_unsigned() &&
						data->at("remaining_ms").get<uint32_t>() > 0 && data->at("remaining_ms").get<uint32_t>() <= 13'000;
						const bool ok = result.answered && result.status == protocol::Status::Ok && valid_data;
						if (!ok) {
							std::string reason;
							if (result.body.is_object()) {
								const auto it = result.body.find("reason");
								if (it != result.body.end() && it->is_string()) reason = it->get<std::string>();
							}
							const bool terminal = result.answered && result.status == protocol::Status::Refused &&
								(reason == "stale" || reason == "inactive" || reason == "static" ||
								 reason == "unknown_zone" || reason == "bad_request" || reason == "unsupported");
							if (terminal) {
								live_play_failed.insert(topic);
								live_play_next.erase(topic);
								hub.Publish(topic, json{{"status", "stale"}});
							} else {
								live_play_next[topic] = std::chrono::steady_clock::now() + std::chrono::seconds(10);
								hub.Publish(topic, json{{"status", "unknown"}});
							}
						return;
						}
						const auto remaining = data->at("remaining_ms").get<uint32_t>();
						hub.Publish(topic, json{{"status", "active"}, {"remaining_ms", remaining}});
					});
				}, 10000);
		}
		live_play_capacity = std::move(play_capacity);
		for (auto it = live_cache.begin(); it != live_cache.end();) {
			if (!active.count(it->first) && !live_pending.count(it->first)) it = live_cache.erase(it);
			else ++it;
		}
		for (auto it = live_failed.begin(); it != live_failed.end();) {
			if (!active.count(it->first) && !live_pending.count(it->first)) it = live_failed.erase(it);
			else ++it;
		}
		std::set<std::string> capacity;
		size_t admitted = 0;
		for (const auto& [topic, entry] : active) {
			const auto& [key, subscribers] = entry;
			if (!LiveHostAllowed(s.live_position_hosts, key.host)) {
				PublishLiveFailure(topic, "disabled");
				continue;
			}
			if (admitted >= 64) {
				capacity.insert(topic);
				if (!live_capacity.count(topic)) hub.Publish(topic, json{{"status", "capacity"}});
				continue;
			}
			++admitted;
			if (live_pending.count(topic)) continue;
			auto& cache = live_cache[topic];
			if (ws::HasNewLivePositionsSubscriber(cache.subscribers, subscribers)) {
				// A new socket needs a baseline even when the shared feed has not changed.
				cache.seq = 0;
				cache.rows.clear();
				live_failed.erase(topic);
			}
			cache.subscribers = subscribers;
			live_pending.insert(topic);
			s.hosts->Request(key.host, hs::hosts::op::kZoneLivePositions,
				json{{"zone", key.zone}, {"instance_id", key.instance_id}, {"combat", true}, {"health", true}, {"since", cache.seq}},
				[this, alive = alive, loop = &s.loop, topic](protocol::PendingRequests::Result result) mutable {
					if (!alive->load()) return;
					loop->Post([this, alive, topic, result = std::move(result)]() mutable {
						if (!alive->load()) return;
						live_pending.erase(topic);
						if (!hub.HasSubscribers(topic)) {
							live_cache.erase(topic);
							return;
						}
						if (!result.answered || result.status != protocol::Status::Ok) {
							const auto reason = result.body.find("reason");
							const bool disabled = result.answered && reason != result.body.end() && reason->is_string() &&
								reason->get<std::string>() == "disabled";
							const bool too_large = result.answered && reason != result.body.end() && reason->is_string() &&
								reason->get<std::string>() == "too_large";
							PublishLiveFailure(topic, disabled ? "disabled" : too_large ? "too_large" : "stale");
							return;
						}
						const auto data = result.body.find("data");
						if (data == result.body.end() || !data->is_object()) {
							PublishLiveFailure(topic, "stale");
							return;
						}
						const auto status = data->find("status");
						if (status == data->end() || !status->is_string() || status->get<std::string>() != "ok") {
							PublishLiveFailure(topic, "stale");
							return;
						}
						const auto rows = data->find("rows");
						std::set<uint64_t> current_subscribers;
						for (const auto& entry : hub.Callers()) {
							const auto id = entry.first;
							if (hub.TopicsOf(id).count(topic)) current_subscribers.insert(id);
						}
						if (current_subscribers.empty()) {
							live_cache.erase(topic);
							return;
						}
						auto& cache = live_cache[topic];
						if (ws::HasNewLivePositionsSubscriber(cache.subscribers, current_subscribers)) {
							cache.seq = 0;
							cache.rows.clear();
							live_failed.erase(topic);
						}
						cache.subscribers = std::move(current_subscribers);
						bool full = false;
						uint32_t seq = 0;
						json changes = json::array(), removed = json::array();
						auto next = cache.rows;
						if (rows != data->end()) {
							// A pre-cursor zone host returns complete rows; turn that legacy reply into a local full/delta.
							auto legacy = ws::ParseLivePositionRows(*rows);
							if (!legacy) {
								PublishLiveFailure(topic, "stale");
								return;
							}
							next = std::move(*legacy);
							full = cache.seq == 0 || cache.seq == UINT32_MAX;
							for (const auto& [id, row] : next) {
								auto old = cache.rows.find(id);
								if (full || old == cache.rows.end() || old->second != row) changes.push_back(row);
							}
							if (!full) {
								for (const auto& [id, row] : cache.rows) if (!next.count(id)) removed.push_back(id);
								if (changes.empty() && removed.empty()) return;
							}
							seq = full ? 1 : cache.seq + 1;
						}
						else {
							auto parsed_frame = ws::ParseLivePositionFrame(*data);
							if (!parsed_frame || (parsed_frame->full && !parsed_frame->removed.empty())) {
								PublishLiveFailure(topic, "stale");
								return;
							}
							full = parsed_frame->full;
							seq = parsed_frame->seq;
							changes = json::array();
							for (const auto& [id, row] : parsed_frame->changes) changes.push_back(row);
							for (auto id : parsed_frame->removed) removed.push_back(id);
							if (full) next = std::move(parsed_frame->changes);
							else {
								const bool has_changes = !parsed_frame->changes.empty() || !parsed_frame->removed.empty();
								const bool sequence_ok = cache.seq != 0 &&
									(has_changes ? (cache.seq != UINT32_MAX && seq == cache.seq + 1) : seq == cache.seq);
								if (!sequence_ok) {
									PublishLiveFailure(topic, "stale");
									return;
								}
								for (auto id : parsed_frame->removed) {
									if (!next.erase(id)) {
										PublishLiveFailure(topic, "stale");
										return;
									}
								}
								for (const auto& [id, row] : parsed_frame->changes) next[id] = row;
								if (next.size() > 6000) {
									PublishLiveFailure(topic, "stale");
									return;
								}
								if (!has_changes) {
									cache.seq = seq;
									return;
								}
							}
						}
						live_failed.erase(topic);
						json frame{{"status", "ok"}, {"seq", seq}, {"full", full}, {"changes", changes}, {"removed", removed}};
						if (frame.dump().size() > 1024u * 1024u && !full) {
							full = true;
							seq = 1;
							changes = json::array();
							for (const auto& [id, row] : next) changes.push_back(row);
							removed = json::array();
							frame = json{{"status", "ok"}, {"seq", seq}, {"full", true}, {"changes", changes}, {"removed", removed}};
						}
						if (frame.dump().size() > 1024u * 1024u) {
							PublishLiveFailure(topic, "too_large");
							return;
						}
						cache.seq = seq;
						cache.rows = std::move(next);
						hub.Publish(topic, frame);
					});
				}, 10000);
		}
		live_capacity = std::move(capacity);
	}

	void Recheck()
	{
		if (rechecking || hub.Count() == 0) {
			return;
		}
		rechecking   = true;
		auto callers = hub.Callers();
		struct Result { bool connected = false; std::vector<std::pair<uint64_t, std::optional<auth::Caller>>> callers; };
		s.workers.Then<Result>(
			s.loop,
			[&auth = s.auth, callers](WorkerContext& ctx) {
				Result out;
				if (!ctx.connected) {
					return out;
				}
				out.connected = true;
				for (const auto& [id, caller] : callers) {
					out.callers.emplace_back(id, auth.Revalidate(*ctx.store, caller));
				}
				return out;
			},
			[this, alive = alive](Result r) {
				if (!alive->load()) {
					return;
				}
				rechecking = false;
				if (!r.connected) {
					live_play_verified.clear();
					for (const auto& [id, caller] : hub.Callers()) hub.DropLivePlayTopics(id);
					return;
				}
				for (const auto& [id, caller] : r.callers) {
					if (caller) live_play_verified[id] = std::chrono::steady_clock::now();
					else live_play_verified.erase(id);
					hub.UpdateCaller(id, caller);
				}
				std::set<uint64_t> connected;
				for (const auto& [id, caller] : hub.Callers()) connected.insert(id);
				for (auto it = live_play_verified.begin(); it != live_play_verified.end();) {
					if (!connected.count(it->first)) it = live_play_verified.erase(it);
					else ++it;
				}
			}
		);
	}

	// One socket just opened: its ticket carried the caller as it was up to 30 s ago, so check it now rather than at
	// the next 10 s round (a session that ended meanwhile closes the socket with 4401).
	void RecheckOne(uint64_t id, const auth::Caller& caller)
	{
		s.workers.Then<std::optional<std::optional<auth::Caller>>>(
			s.loop,
			[&auth = s.auth, caller](WorkerContext& ctx) -> std::optional<std::optional<auth::Caller>> {
				if (!ctx.connected) {
					return std::nullopt; // no database: the next round checks
				}
				return auth.Revalidate(*ctx.store, caller);
			},
			[this, alive = alive, id](std::optional<std::optional<auth::Caller>> r) {
				if (!alive->load()) {
					return;
				}
				if (!r) {
					live_play_verified.erase(id);
					hub.DropLivePlayTopics(id);
					return;
				}
				if (*r) live_play_verified[id] = std::chrono::steady_clock::now();
				else live_play_verified.erase(id);
				hub.UpdateCaller(id, *r);
			}
		);
	}

	// The audit topic: {"latest": id} when rows newer than the last one seen were written (by anyone, world too).
	void PollAudit()
	{
		if (audit_running || !hub.HasSubscribers("audit")) {
			return;
		}
		audit_running = true;
		s.workers.Then<std::optional<uint64_t>>(
			s.loop,
			[](WorkerContext& ctx) -> std::optional<uint64_t> {
				if (!ctx.connected) {
					return std::nullopt;
				}
				auto r = ctx.db.QueryDatabase(fmt::format("SELECT COALESCE(MAX(`id`), 0) FROM `{}`", hs::audit::kTable), false);
				if (!r.Success() || r.RowCount() != 1) {
					return std::nullopt;
				}
				auto row = r.begin();
				return row[0] ? std::strtoull(row[0], nullptr, 10) : 0;
			},
			[this, alive = alive](std::optional<uint64_t> latest) {
				if (!alive->load()) {
					return;
				}
				audit_running = false;
				if (!latest) {
					return;
				}
				if (audit_known && *latest > audit_latest) {
					hub.Publish("audit", json{{"latest", *latest}});
				}
				audit_known  = true;
				audit_latest = *latest;
			}
		);
	}
};

WebSocketGate::WebSocketGate(Services& services, ws::Hub& hub) : m_impl(std::make_unique<Impl>(services, hub))
{
	auto* impl  = m_impl.get();
	impl->pump    = std::make_unique<EQ::Timer>(250, true, [impl](EQ::Timer*) { impl->hub.PumpJobs(); });
	impl->recheck = std::make_unique<EQ::Timer>(10000, true, [impl](EQ::Timer*) { impl->Recheck(); });
	impl->audit   = std::make_unique<EQ::Timer>(5000, true, [impl](EQ::Timer*) { impl->PollAudit(); });
	impl->live_positions = std::make_unique<EQ::Timer>(200, true, [impl](EQ::Timer*) { impl->PollLivePositions(); });
}

WebSocketGate::~WebSocketGate()
{
	m_impl->alive->store(false);
}

uint64_t WebSocketGate::Accept(const http::Request& request, Peer peer, int& status, std::string& error_code)
{
	const auto ticket = request.QueryParam("ticket");
	auto       caller = ticket && !ticket->empty() && ticket->size() <= 64 ? m_impl->s.auth.UseWsTicket(*ticket)
	                                                                       : std::nullopt;
	if (!caller) {
		status     = 401;
		error_code = "not_logged_in";
		return 0;
	}
	if (caller->must_change_password) {
		status     = 403;
		error_code = "password_change_required";
		return 0;
	}
	const auto id = m_impl->hub.Add(*caller, std::move(peer.send), std::move(peer.close));
	m_impl->RecheckOne(id, *caller);
	return id;
}

void WebSocketGate::OnText(uint64_t id, const std::string& text)
{
	m_impl->hub.OnText(id, text);
}

void WebSocketGate::OnClosed(uint64_t id)
{
	m_impl->hub.Remove(id);
}

} // namespace hs::control::api
