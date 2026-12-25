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
// GET status, POST content/apply, POST quests/reload (docs/server/management.md "Endpoints" and "Talking to
// world", slice M3); POST content/published (slice M4a).
//
// Audit: a content apply that writes a version is audited by world, in its journal transaction, as this admin (the
// registry's audit sink, common/content_audit.h); world's answer says so with `written`. Every other outcome of POST
// content/apply (nothing to apply, a catch-up to a journal ahead of world, refused, failed, world down) gets its row
// here, so each answered request leaves exactly one. A request world did not answer in time gets a `failed` row
// whose message says the outcome is unknown: if world still finishes and writes a version, its row with the same
// request_id follows (the one case with two rows). quests/reload is audited here.

#include "hs-control/api/common.h"
#include "hs-control/world_link.h"

#include "common/eqemu_logsys.h"
#include "common/hs_audit.h"
#include "common/hs_control_protocol.h"

#include "fmt/format.h"

#include <filesystem>
#include <fstream>

namespace hs::control::api {

namespace {

namespace proto = hs::control::protocol;
using http::Reply;
using http::Request;
using http::Response;

// Spire still runs beside hs-control in step 4 (management.md "hs-control in step 4 and step 5"): a process whose
// name is "spire". Linux only; elsewhere false.
bool SpireRunning()
{
	std::error_code ec;
	for (const auto& entry : std::filesystem::directory_iterator("/proc", ec)) {
		const auto name = entry.path().filename().string();
		if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos) {
			continue;
		}
		std::ifstream comm(entry.path() / "comm");
		std::string   line;
		if (comm && std::getline(comm, line) && line == "spire") {
			return true;
		}
	}
	return false;
}

hs::audit::Entry EntryFor(const auth::Caller& c, const Request& req, const std::string& action)
{
	hs::audit::Entry e;
	e.source     = c.AuditSource();
	e.admin_id   = c.admin_id;
	e.admin_name = c.name;
	e.role       = auth::RoleName(c.role);
	e.request_id = req.request_id;
	e.action     = action;
	return e;
}

void WriteAudit(Services& s, hs::audit::Entry entry)
{
	s.workers.Run([entry = std::move(entry)](WorkerContext& ctx) {
		if (!ctx.connected || !ctx.store || !ctx.store->WriteAudit(entry)) {
			LogError("Audit row [{}] by [{}] not written", entry.action, entry.admin_name);
		}
	});
}

json ActorFor(const auth::Caller& c, const Request& req)
{
	proto::Actor a;
	a.source     = c.AuditSource();
	a.admin_id   = c.admin_id;
	a.name       = c.name;
	a.role       = auth::RoleName(c.role);
	a.request_id = req.request_id;
	return proto::ActorJson(a);
}

json WorldJson(const WorldLink& link)
{
	const auto& st = link.GetState();
	return json{
		{"connected", st.connected},
		{"since", TimeOrNull(st.since)},
		{"build", st.build},
	};
}

// An optional JSON object body: empty is {}.
std::optional<json> OptionalBody(const Request& req, const Reply& reply)
{
	if (req.body.find_first_not_of(" \t\r\n") == std::string::npos) {
		return json::object();
	}
	return BodyObject(req, reply);
}

Response NotConnected()
{
	return Response::Error(503, "world_not_connected", "world is not connected to hs-control");
}

} // namespace

json WorldEventData(const WorldLink& link)
{
	auto j     = WorldJson(link);
	j["zones"] = link.GetState().zones.size();
	return j;
}

void RegisterWorld(http::Router& router, Services& s)
{
	router.AddSession("GET", "status", auth::kStatusRead, [&s](Request&, Reply reply) {
		json out{
			{"build", s.build},
			{"spire_running", SpireRunning()},
		};
		if (!s.world) {
			out["world"] = json{{"connected", false}};
			reply(Ok(out));
			return;
		}
		const auto& st = s.world->GetState();
		out["world"]   = WorldJson(*s.world);
		out["zones"]   = st.zones;
		out["feed"]    = json{
			{"set", st.feed_set},
			{"version", st.feed_version},
			{"on", st.feed_on},
			{"last_by", st.feed_by},
			{"current", false}, // as world last said it; true once content.status answered just now
		};
		if (!st.connected) {
			reply(Ok(out));
			return;
		}
		s.world->Request(
			proto::op::kContentStatus, json::object(),
			[reply, out](WorldLink::Result r) mutable {
				if (r.answered && r.status == proto::Status::Ok) {
					// Optional in older world replies. Never use the cached zones
					// to estimate clients at character select or in transit.
					for (const auto* key : {"online_clients", "world_uptime_s"}) {
						const auto field = r.body.find(key);
						if (field != r.body.end() && field->is_number_integer() && *field >= 0 &&
						    *field <= 9007199254740991LL) out[key] = *field;
					}
					out["feed"] = json{
						{"set", r.body.value("set", std::string())},
						{"version", r.body.value("version", 0u)},
						{"on", r.body.value("on", false)},
						{"loaded", r.body.value("loaded", false)},
						{"applying", r.body.value("applying", false)},
						{"text", r.body.value("text", std::string())},
						{"last_by", out["feed"]["last_by"]},
						{"current", true},
					};
				}
				else {
					out["feed"]["error"] = r.answered ? r.body.value("message", std::string("refused")) : r.error;
				}
				reply(Ok(out));
			},
			5000
		);
	});

	router.AddSession("POST", "content/apply", auth::kContentApply, [&s](Request& req, Reply reply) {
		auto body = OptionalBody(req, reply);
		if (!body) {
			return;
		}
		auto note = StringField(*body, "note");
		if (!note || note->size() > 200) {
			reply(Response::Error(400, "invalid", "note is text of at most 200 bytes"));
			return;
		}
		auto entry        = EntryFor(*req.caller, req, "content.apply");
		entry.target_type = "content";
		if (!s.world || !s.world->Connected()) {
			entry.result  = "failed";
			entry.message = "world is not connected";
			WriteAudit(s, std::move(entry));
			reply(NotConnected());
			return;
		}
		auto fields    = ActorFor(*req.caller, req);
		fields["note"] = *note;
		s.world->Request(proto::op::kContentApply, fields, [&s, reply, entry, note = *note](WorldLink::Result r) mutable {
			const auto message = r.answered ? r.body.value("message", std::string()) : r.error;
			const bool changed = r.answered && r.body.value("changed", false);
			const bool written = r.answered && r.body.value("written", false);
			if (!written) {
				// world wrote the row only for a version it wrote: this request's row is ours
				entry.result  = r.answered && r.status == proto::Status::Ok ? "ok" : "failed";
				entry.message = r.answered
					? message
					: fmt::format(
						"outcome unknown: no answer from world ({}); if the apply still wrote a version, world's "
						"content.apply row with this request id follows",
						message
					);
				if (!note.empty()) {
					entry.message += " (note: " + note + ")";
				}
				if (r.answered && r.body.contains("version") && r.body["version"].is_number_unsigned()) {
					entry.content_version = r.body["version"].get<uint32_t>();
				}
				WriteAudit(s, std::move(entry));
			}
			if (!r.answered) {
				reply(Response::Error(504, "world_timeout", message));
				return;
			}
			json out{
				{"ok", r.body.value("ok", false)},
				{"changed", changed},
				{"written", written},
				{"busy", r.body.value("busy", false)},
				{"set", r.body.value("set", std::string())},
				{"version", r.body.value("version", 0u)},
				{"message", message},
			};
			switch (r.status) {
			case proto::Status::Ok:
				reply(Ok(out));
				return;
			case proto::Status::Refused:
				reply(Response::Error(409, "busy", message));
				return;
			default:
				reply(Response::Error(422, "apply_failed", message));
				return;
			}
		});
	});

	// Tells world about publishes already committed (slice M4a): world adopts the journal, invalidates every zone and
	// tells the GMs. M4b's change sets send this themselves (merged, persisted until world confirms); until then, and
	// afterwards to re-deliver by hand, it is this route. Body: the content.published fields
	// (common/hs_control_protocol.h). Audited here (content.published).
	router.AddSession("POST", "content/published", auth::kContentApply, [&s](Request& req, Reply reply) {
		auto body = OptionalBody(req, reply);
		if (!body) {
			return;
		}
		proto::Published published;
		std::string      error;
		if (!proto::ParsePublished(*body, published, error)) {
			reply(Response::Error(400, "invalid", error));
			return;
		}
		auto entry            = EntryFor(*req.caller, req, "content.published");
		entry.target_type     = "content";
		entry.content_version = published.version ? std::optional<uint32_t>(published.version) : std::nullopt;
		entry.after           = proto::Dump(proto::PublishedJson(published));
		if (!s.world || !s.world->Connected()) {
			entry.result  = "failed";
			entry.message = "world is not connected";
			WriteAudit(s, std::move(entry));
			reply(NotConnected());
			return;
		}
		auto fields = proto::PublishedJson(published);
		fields.update(ActorFor(*req.caller, req));
		s.world->Request(proto::op::kContentPublished, fields, [&s, reply, entry](WorldLink::Result r) mutable {
			const bool ok   = r.answered && r.status == proto::Status::Ok;
			entry.result    = ok ? "ok" : "failed";
			entry.message   = r.answered ? r.body.value("message", std::string()) : "no answer from world: " + r.error;
			if (r.answered && r.body.contains("version") && r.body["version"].is_number_unsigned()) {
				entry.content_version = r.body["version"].get<uint32_t>();
			}
			WriteAudit(s, entry);
			if (!r.answered) {
				reply(Response::Error(504, "world_timeout", r.error));
				return;
			}
			if (r.status == proto::Status::Refused) {
				reply(Response::Error(400, "invalid", entry.message));
				return;
			}
			if (!ok) {
				reply(Response::Error(422, "not_live", entry.message));
				return;
			}
			reply(Ok(json{
				{"ok", true},
				{"changed", r.body.value("changed", false)},
				{"set", r.body.value("set", std::string())},
				{"version", r.body.value("version", 0u)},
				{"message", entry.message},
				{"sent", r.body.value("sent", 0u)},
				{"repopped", r.body.value("repopped", 0u)},
				{"not_running", r.body.contains("not_running") ? r.body["not_running"] : json::array()},
			}));
		});
	});

	router.AddSession("POST", "quests/reload", auth::kQuestsReload, [&s](Request& req, Reply reply) {
		auto body = OptionalBody(req, reply);
		if (!body) {
			return;
		}
		if (!body->contains("zones")) {
			(*body)["zones"] = "*";
		}
		proto::QuestReload parsed;
		std::string        error;
		if (!proto::ParseQuestReload(*body, parsed, error)) {
			reply(Response::Error(400, "invalid", error));
			return;
		}
		auto entry        = EntryFor(*req.caller, req, "quests.reload");
		entry.target_type = "zones";
		entry.target_key  = proto::Dump(parsed.all ? json("*") : json(parsed.zones)).substr(0, 512);
		if (!s.world || !s.world->Connected()) {
			entry.result  = "failed";
			entry.message = "world is not connected";
			WriteAudit(s, std::move(entry));
			reply(NotConnected());
			return;
		}
		json fields{
			{"zones", parsed.all ? json("*") : json(parsed.zones)},
			{"reset_timers", parsed.reset_timers},
		};
		fields.update(ActorFor(*req.caller, req));
		s.world->Request(proto::op::kQuestsReload, fields, [&s, reply, entry, parsed](WorldLink::Result r) mutable {
			const bool ok = r.answered && r.status == proto::Status::Ok;
			entry.result  = ok ? "ok" : "failed";
			if (ok) {
				entry.message = fmt::format(
					"quests reloaded{} in {} zone servers{}", parsed.reset_timers ? " (timers reset)" : "",
					r.body.value("sent", 0u),
					r.body.contains("not_running") && !r.body["not_running"].empty()
						? "; not running: " + proto::Dump(r.body["not_running"])
						: std::string()
				);
			}
			else {
				entry.message = r.answered ? r.body.value("message", std::string("refused")) : r.error;
			}
			WriteAudit(s, entry);
			if (!r.answered) {
				reply(Response::Error(504, "world_timeout", r.error));
				return;
			}
			if (!ok) {
				reply(Response::Error(422, "refused", entry.message));
				return;
			}
			reply(Ok(json{
				{"sent", r.body.value("sent", 0u)},
				{"zones", r.body.contains("zones") ? r.body["zones"] : json(nullptr)},
				{"not_running", r.body.contains("not_running") ? r.body["not_running"] : json::array()},
				{"reset_timers", parsed.reset_timers},
			}));
		});
	});
}

} // namespace hs::control::api
