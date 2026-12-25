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
// The changesets and quests sections (docs/server/management.md "Endpoints", slice M4b). Every request runs on a
// worker's content connection (hs-control/changesets.cpp); the review rule decides who may do what beyond the
// route's own permission (common/content_changes.h, Decide).

#include "hs-control/api/common.h"
#include "hs-control/changesets.h"
#include "hs-control/content.h"
#include "hs-control/delivery.h"
#include "hs-control/jobs.h"
#include "hs-control/quest_data.h"
#include "hs-control/quests/git.h"
#include "hs-control/quests/source.h"
#include <charconv>
#include <chrono>
#include "hs-control/quests/test_runner.h"
#include "hs-control/ws_hub.h"

#include "common/eqemu_logsys.h"

#include "common/strings.h"

#include <memory>
#include <optional>
#include <string_view>

namespace hs::control::api {

namespace {

namespace cs = hs::control::changesets;
namespace cc = hs::content::changes;
using http::Reply;
using http::Request;
using http::Response;

cs::Actor ActorOf(const Request& req)
{
	const auto& c = *req.caller;
	cs::Actor   a;
	a.id              = c.admin_id;
	a.name            = c.name;
	a.role            = auth::RoleName(c.role);
	a.source          = c.AuditSource();
	a.request_id      = req.request_id;
	a.who.id          = c.admin_id;
	a.who.edit        = c.perms & auth::kChangesEdit;
	a.who.submit      = c.perms & auth::kChangesSubmit;
	a.who.publish     = c.perms & auth::kChangesPublish;
	a.who.approve     = c.perms & auth::kChangesApprove;
	a.who.quests_edit = c.perms & auth::kQuestsEdit;
	return a;
}

Response ToResponse(const cs::Answer& a)
{
	if (a.ok()) {
		return Ok(a.body, a.status);
	}
	json err{{"code", a.code}, {"message", a.message}};
	if (!a.details.empty()) {
		err["details"] = a.details;
	}
	auto r       = Response::Json(a.status, Dump(json{{"error", err}}));
	r.error_code = a.code;
	return r;
}

// Faction ID retirement also requires a read from the worker's Player connection.
// Keep both references within the worker callback.
void OnChangeWorker(Services& s, Reply reply, std::function<cs::Answer(Database&, Database&)> work, std::function<void(const cs::Answer&)> after = nullptr)
{
	s.workers.Then<cs::Answer>(
		s.loop,
		[work = std::move(work)](WorkerContext& ctx) {
			if (!ctx.ContentReady()) {
				return cs::Answer::Error(503, "db_unavailable", "hs-control has no content database connection");
			}
			return work(ctx.Content(), ctx.db);
		},
		[reply, after = std::move(after)](cs::Answer a) {
			if (after) {
				after(a);
			}
			reply(ToResponse(a));
		}
	);
}

void OnWorker(Services& s, Reply reply, std::function<cs::Answer(Database&)> work, std::function<void(const cs::Answer&)> after = nullptr)
{
	OnChangeWorker(s, std::move(reply), [work = std::move(work)](Database& content, Database&) {
		return work(content);
	}, std::move(after));
}

// The "changesets" topic's event for a change made: {"action", "id", "state"} (slice M7).
std::function<void(const cs::Answer&)> Notify(Services& s, std::string action, uint64_t id = 0)
{
	return [&s, action = std::move(action), id](const cs::Answer& a) {
		if (!a.ok()) {
			return;
		}
		uint64_t set = id;
		if (!set && a.body.is_object()) {
			const auto it = a.body.contains("changeset") ? a.body.find("changeset") : a.body.find("id");
			if (it != a.body.end() && it->is_number_unsigned()) {
				set = it->get<uint64_t>();
			}
		}
		PublishEvent(s, "changesets", json{
			{"action", action}, {"id", set}, {"state", a.body.is_object() ? a.body.value("state", std::string()) : ""},
		});
	};
}

std::optional<uint64_t> IdOf(const Request& req, const Reply& reply)
{
	const auto it = req.params.find("id");
	if (it == req.params.end() || it->second.empty() || it->second.size() > 19 ||
		it->second.find_first_not_of("0123456789") != std::string::npos) {
		reply(Response::Error(400, "invalid", "the change set id is a whole number"));
		return std::nullopt;
	}
	return std::stoull(it->second);
}

std::optional<json> OptionalBody(const Request& req, const Reply& reply)
{
	if (req.body.find_first_not_of(" \t\r\n") == std::string::npos) {
		return json::object();
	}
	return BodyObject(req, reply);
}

uint32_t LimitOf(const Request& req)
{
	const auto v = req.QueryParam("limit");
	return v ? static_cast<uint32_t>(Strings::ToUnsignedInt(*v)) : 0;
}

void AddTransition(http::Router& router, Services& s, const char* name, auth::Permissions need, cc::Action action)
{
	router.AddSession("POST", std::string("changesets/{id}/") + name, need, [&s, action](Request& req, Reply reply) {
		auto id = IdOf(req, reply);
		if (!id) {
			return;
		}
		auto body = OptionalBody(req, reply);
		if (!body) {
			return;
		}
		auto note = StringField(*body, "note");
		if (!note) {
			reply(Response::Error(400, "invalid", "note is text"));
			return;
		}
		OnChangeWorker(s, reply, [id = *id, a = ActorOf(req), action, note = *note](Database& db, Database& player) {
			return cs::Transition(db, id, a, action, note, &player);
		}, Notify(s, cc::ActionName(action), *id));
	});
}

} // namespace

void RegisterChangeSets(http::Router& router, Services& s)
{
	router.AddSession("GET", "changesets", auth::kChangesRead, [&s](Request& req, Reply reply) {
		const auto state = req.QueryParam("state").value_or("");
		const auto after = req.QueryParam("after").value_or("0");
		OnWorker(s, reply, [state, limit = LimitOf(req), after = Strings::ToUnsignedBigInt(after)](Database& db) {
			return cs::List(db, state, limit, after);
		});
	});

	router.AddSession("POST", "changesets", auth::kChangesEdit, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto title = StringField(*body, "title");
		auto desc  = StringField(*body, "description");
		if (!title || !desc || desc->size() > 65535) {
			reply(Response::Error(400, "invalid", "title and description are text"));
			return;
		}
		OnWorker(s, reply, [a = ActorOf(req), title = *title, desc = *desc](Database& db) {
			auto ans = cs::Create(db, a, title, desc);
			if (ans.ok()) {
				ans.status = 201;
			}
			return ans;
		}, Notify(s, "create"));
	});

	router.AddSession("GET", "changesets/{id}", auth::kChangesRead, [&s](Request& req, Reply reply) {
		auto id = IdOf(req, reply);
		if (!id) {
			return;
		}
		OnWorker(s, reply, [id = *id](Database& db) { return cs::Show(db, id); });
	});

	router.AddSession("PUT", "changesets/{id}/rows", auth::kChangesEdit, [&s](Request& req, Reply reply) {
		auto id = IdOf(req, reply);
		if (!id) {
			return;
		}
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		cs::PutRequest put;
		std::string    error;
		auto           table = StringField(*body, "table");
		auto           op    = StringField(*body, "op");
		auto           base  = body->contains("base_hash") && (*body)["base_hash"].is_string()
		                         ? std::optional<std::string>((*body)["base_hash"].get<std::string>())
		                         : std::nullopt;
		if (!table || table->empty() || !op) {
			reply(Response::Error(400, "invalid", "table is text; op is insert, update or delete"));
			return;
		}
		put.table = *table;
		if (!op->empty()) {
			put.op = cc::ParseOp(*op);
			if (!put.op) {
				reply(Response::Error(400, "invalid", "op is insert, update or delete"));
				return;
			}
		}
		put.base_hash = base;
		if (body->contains("partial")) {
			if (!(*body)["partial"].is_boolean()) {
				reply(Response::Error(400, "invalid", "partial is true or false"));
				return;
			}
			put.partial = (*body)["partial"].get<bool>();
		}
		if (body->contains("rebase")) {
			if (!(*body)["rebase"].is_boolean()) {
				reply(Response::Error(400, "invalid", "rebase is true or false"));
				return;
			}
			put.rebase = (*body)["rebase"].get<bool>();
		}
		if (!body->contains("key") || !cs::RowValuesFrom((*body)["key"], put.key, error)) {
			reply(Response::Error(400, "invalid", error.empty() ? "key is an object" : error));
			return;
		}
		if (body->contains("row") && !(*body)["row"].is_null() && !cs::RowValuesFrom((*body)["row"], put.row, error)) {
			reply(Response::Error(400, "invalid", error));
			return;
		}
		OnChangeWorker(s, reply, [id = *id, a = ActorOf(req), put = std::move(put)](Database& db, Database& player) {
			return cs::PutRow(db, id, a, put, &player);
		}, Notify(s, "row", *id));
	});

	router.AddSession("DELETE", "changesets/{id}/rows", auth::kChangesEdit, [&s](Request& req, Reply reply) {
		auto id = IdOf(req, reply);
		if (!id) {
			return;
		}
		const auto table = req.QueryParam("table");
		const auto key   = req.QueryParam("key");
		cc::RowValues values;
		std::string   error;
		const auto    j = json::parse(key.value_or(""), nullptr, false);
		if (!table || !key || j.is_discarded() || !cs::RowValuesFrom(j, values, error)) {
			reply(Response::Error(400, "invalid", "table and key (a JSON object) are needed"));
			return;
		}
		OnWorker(s, reply, [id = *id, a = ActorOf(req), table = *table, values](Database& db) {
			return cs::DeleteRow(db, id, a, table, values);
		}, Notify(s, "row", *id));
	});

	// changes.edit, not changes.read: a validation takes the publish lock and runs the publish in a transaction it
	// rolls back
	router.AddSession("POST", "changesets/{id}/validate", auth::kChangesEdit, [&s](Request& req, Reply reply) {
		auto id = IdOf(req, reply);
		if (!id) {
			return;
		}
		cs::PublishOptions o;
		o.validate_only = true;
		OnChangeWorker(s, reply, [id = *id, a = ActorOf(req), o](Database& db, Database& player) { return cs::Publish(db, id, a, o, &player); });
	});

	router.AddSession("POST", "changesets/{id}/publish", auth::kChangesSubmit, [&s](Request& req, Reply reply) {
		auto id = IdOf(req, reply);
		if (!id) {
			return;
		}
		auto body = OptionalBody(req, reply);
		if (!body) {
			return;
		}
		cs::PublishOptions o;
		const auto         spawns = StringField(*body, "spawns", "next_boot");
		if (!spawns || (*spawns != "next_boot" && *spawns != "repop")) {
			reply(Response::Error(400, "invalid", "spawns is next_boot or repop"));
			return;
		}
		o.offline_maintenance = s.offline_maintenance;
		o.repop = *spawns == "repop"; // the publish refuses it when the change set has no spawn rows
		if (body->contains("reset_quest_timers")) {
			if (!(*body)["reset_quest_timers"].is_boolean()) {
				reply(Response::Error(400, "invalid", "reset_quest_timers is true or false"));
				return;
			}
			o.reset_quest_timers = (*body)["reset_quest_timers"].get<bool>();
		}
		OnChangeWorker(
			s, reply, [id = *id, a = ActorOf(req), o](Database& db, Database& player) { return cs::Publish(db, id, a, o, &player); },
			[&s, id = *id](const cs::Answer& a) {
				Notify(s, a.status == 202 ? "submit" : "publish", id)(a);
				if (a.status == 200) {
					PublishEvent(s, "content.version", json{{"version", a.body.value("version", 0u)}, {"changeset", id}, {"by", "control"}});
				}
				if (a.status == 200 && s.delivery) {
					s.delivery->Kick(); // tell world now (merged with anything still pending)
				}
				if (a.status == 200 && a.body.value("scripts", false)) {
					KickGitExport(s); // and commit the scripts to the quests repository (slice M4c)
				}
			}
		);
	});

	AddTransition(router, s, "submit", auth::kChangesSubmit, cc::Action::Submit);
	AddTransition(router, s, "approve", auth::kChangesApprove, cc::Action::Approve);
	AddTransition(router, s, "reject", auth::kChangesApprove, cc::Action::Reject);
	AddTransition(router, s, "abandon", auth::kChangesEdit, cc::Action::Abandon);

	router.AddSession("POST", "changesets/{id}/revert", auth::kChangesEdit, [&s](Request& req, Reply reply) {
		auto id = IdOf(req, reply);
		if (!id) {
			return;
		}
		OnWorker(s, reply, [id = *id, a = ActorOf(req)](Database& db) {
			auto ans = cs::Revert(db, id, a);
			if (ans.ok()) {
				ans.status = 201;
			}
			return ans;
		}, Notify(s, "revert"));
	});
}

void RegisterContent(http::Router& router, Services& s)
{
	namespace hc = hs::control::content;
	const auto npc_query = [&s](auto work) {
		return [&s, work](Request& req, Reply reply) {
			json input = json::object();
			std::string_view query = req.query;
			while (!query.empty()) {
				const auto split = query.find('&');
				const auto param = query.substr(0, split);
				const auto eq = param.find('=');
				const auto key = http::PercentDecode(param.substr(0, eq), true);
				const auto value = http::PercentDecode(eq == param.npos ? "" : param.substr(eq + 1), true);
				if (!key || !value || key->empty() || input.contains(*key))
					return reply(Response::Error(400, "invalid", "Invalid or repeated search parameter."));
				input[*key] = *value;
				if (split == query.npos) break;
				query.remove_prefix(split + 1);
			}
			OnWorker(s, reply, [input = std::move(input), work](Database& db) { return work(db, input); });
		};
	};
	router.AddSession("GET", "npc-search", auth::kContentRead, npc_query(hc::NpcSearch));
	router.AddSession("GET", "npc-loot", auth::kContentRead, npc_query(hc::NpcLoot));
	router.AddSession("GET", "recipes", auth::kContentRead, npc_query(hc::Recipes));
	router.AddSession("GET", "recipe", auth::kContentRead, npc_query(hc::Recipe));
	router.AddSession("GET", "tasks", auth::kContentRead, npc_query(hc::TaskList));
	router.AddSession("GET", "task", auth::kContentRead, npc_query(hc::TaskDetail));
	router.AddSession("GET", "task-choices", auth::kContentRead, npc_query(hc::TaskChoices));
	router.AddSession("GET", "factions", auth::kContentRead, npc_query(hc::Factions));
	router.AddSession("GET", "faction", auth::kContentRead, npc_query(hc::Faction));
	router.AddSession("GET", "loot-tables", auth::kContentRead, npc_query(hc::LootTables));
	router.AddSession("GET", "loot-table", auth::kContentRead, npc_query(hc::LootTable));
	router.AddSession("GET", "loot-choices", auth::kContentRead, npc_query(hc::LootChoices));
	router.AddSession("GET", "npc-choices", auth::kContentRead, npc_query(hc::NpcChoices));
	router.AddSession("GET", "merchants", auth::kContentRead, npc_query(hc::Merchants));
	router.AddSession("GET", "merchant", auth::kContentRead, npc_query(hc::Merchant));
	router.AddSession("GET", "spawn-npcs", auth::kContentRead, npc_query(hc::SpawnNpcs));
	router.AddSession("GET", "spawn-groups", auth::kContentRead, npc_query(hc::SpawnGroups));
	router.AddSession("GET", "aura-directory", auth::kContentRead, npc_query(hc::AuraDirectory));
	router.AddSession("GET", "bot-spell-lists", auth::kContentRead, npc_query(hc::BotSpellLists));
	router.AddSession("GET", "npc-spell-lists", auth::kContentRead, npc_query(hc::NpcSpellLists));
	router.AddSession("GET", "npc-spell-users", auth::kContentRead, npc_query(hc::NpcSpellUsers));
	router.AddSession("GET", "emote-ids", auth::kContentRead, [&s](Request&, Reply reply) {
		OnWorker(s, reply, hc::EmoteIds);
	});
	router.AddSession("GET", "emote-groups", auth::kContentRead, [&s](Request& req, Reply reply) {
		OnWorker(s, reply, [group = req.QueryParam("group").value_or(""),
		                     offset = req.QueryParam("offset").value_or("")](Database& db) {
			return hc::EmoteGroups(db, group, offset);
		});
	});
	router.AddSession("GET", "evolution-options", auth::kContentRead, [&s](Request& req, Reply reply) {
		const auto kind = req.QueryParam("kind").value_or("");
		OnWorker(s, reply, [kind](Database& db) { return hc::EvolutionOptions(db, kind); });
	});
	router.AddSession("GET", "next-string-id", auth::kContentRead, [&s](Request& req, Reply reply) {
		const auto type = req.QueryParam("type").value_or("");
		OnWorker(s, reply, [type](Database& db) { return hc::NextStringId(db, type); });
	});
	router.AddSession("GET", "expansion-stats", auth::kContentRead, [&s](Request&, Reply reply) {
		OnWorker(s, reply, hc::ExpansionStats);
	});
	// before content/{table}: the first route that matches answers
	router.AddSession("GET", "content/tables", auth::kContentRead, [&s](Request&, Reply reply) {
		OnWorker(s, reply, [](Database&) { return hc::TablesJson(); });
	});

	router.AddSession("GET", "content/{table}", auth::kContentRead, [&s](Request& req, Reply reply) {
		hc::SearchRequest search;
		search.table = req.params["table"];
		search.q     = req.QueryParam("q").value_or("");
		search.zone  = req.QueryParam("zone").value_or("");
		search.limit = LimitOf(req);
		search.after = Strings::ToUnsignedBigInt(req.QueryParam("after").value_or("0"));
		const auto* t = cc::FindTable(search.table);
		if (t) {
			// column filters: ?<column>=<value>, descriptor columns only
			for (const auto& c : t->columns) {
				if (c == "q" || c == "zone" || c == "limit" || c == "after") {
					continue;
				}
				if (auto v = req.QueryParam(c)) {
					search.filters[c] = *v;
				}
			}
		}
		OnWorker(s, reply, [search = std::move(search)](Database& db) { return hc::Search(db, search); });
	});

	const auto by_key = [&s](std::function<cs::Answer(Database&, const std::string&, const json&)> work) {
		return [&s, work = std::move(work)](Request& req, Reply reply) {
			const auto key = req.QueryParam("key");
			const auto j   = json::parse(key.value_or(""), nullptr, false);
			if (!key || j.is_discarded() || !j.is_object()) {
				reply(Response::Error(400, "invalid", "key is a JSON object of the key columns (?key={\"id\":1})"));
				return;
			}
			OnWorker(s, reply, [work, table = req.params["table"], j](Database& db) { return work(db, table, j); });
		};
	};
	router.AddSession("GET", "content/{table}/row", auth::kContentRead, by_key(hc::Row));
	router.AddSession("GET", "content/{table}/refs", auth::kContentRead, by_key(hc::Refs));

	// the client policy before and after a draft (slice M6b); edits are hs_client_policy change set rows
	router.AddSession("GET", "policy", auth::kContentRead, [&s](Request& req, Reply reply) {
		std::optional<uint64_t> changeset;
		if (const auto v = req.QueryParam("changeset")) {
			if (v->empty() || v->size() > 19 || v->find_first_not_of("0123456789") != std::string::npos) {
				reply(Response::Error(400, "invalid", "changeset is a change set id"));
				return;
			}
			changeset = std::stoull(*v);
		}
		OnWorker(s, reply, [changeset](Database& db) { return cs::Policy(db, changeset); });
	});
}

struct QuestSourceState {
	uint64_t last_ticket = 0;
	uint64_t ticket = 0;  // 0: slot is free
	bool running = false;
	std::string owner;
	std::string payload;  // empty after completion means failure
	std::chrono::steady_clock::time_point completed_at{};

	static bool SafeText(const std::string& v, size_t max) {
		if (v.empty() || v.size() > max || v.front() == '/' || v.front() == '-' ||
			v.find("..") != std::string::npos) {
			return false;
		}
		for (const char c : v) {
			if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
				  c == '/' || c == '_' || c == '.' || c == '-')) {
				return false;
			}
		}
		return true;
	}

	static bool ValidRepo(const std::string& v) {
		if (!SafeText(v, 200)) {
			return false;
		}
		const auto slash = v.find('/');
		return slash != std::string::npos && slash + 1 < v.size() && v.find('/', slash + 1) == std::string::npos;
	}

	static bool ValidRef(const std::string& v) {
		return SafeText(v, 256) && ((v.starts_with("refs/heads/") && v.size() > 11) ||
									(v.starts_with("refs/tags/") && v.size() > 10));
	}

	void Clear() {
		ticket = 0;
		running = false;
		owner.clear();
		payload.clear();
	}

	void Expire() {
		if (ticket != 0 && !running && std::chrono::steady_clock::now() - completed_at >= std::chrono::seconds(45)) {
			Clear();
		}
	}
};

void RegisterQuests(http::Router& router, Services& s)
{
	auto source = std::make_shared<QuestSourceState>();

	router.AddSession("POST", "quests/source", auth::kQuestsRead, [&s, source](Request& req, Reply reply) {
		if (s.quest_source_helper.empty()) {
			reply(Response::Error(503, "unavailable", "quest source is not configured"));
			return;
		}
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		const auto kind = StringField(*body, "kind");
		const auto repo = StringField(*body, "repo");
		const auto ref = StringField(*body, "ref");
		const auto legacy_it = body->find("legacy");
		if (!kind || (*kind != "definitions" && *kind != "examples") || !repo ||
			!QuestSourceState::ValidRepo(*repo) || !ref || !QuestSourceState::ValidRef(*ref) ||
			legacy_it == body->end() || !legacy_it->is_boolean() ||
			(legacy_it->get<bool>() && *kind != "examples")) {
			reply(Response::Error(400, "invalid", "invalid kind, repo, ref or legacy"));
			return;
		}
		source->Expire();
		if (source->ticket != 0) {
			reply(Response::Error(409, "conflict", "a source job is running or uncollected"));
			return;
		}
		const uint64_t ticket = ++source->last_ticket;
		source->ticket = ticket;
		source->running = true;
		source->owner = req.caller->Key();

		s.workers.Then<std::string>(
			s.loop,
			[helper = s.quest_source_helper, kind = *kind, repo = *repo, ref = *ref,
			 legacy = legacy_it->get<bool>()](WorkerContext&) -> std::string {
				try {
					return quests::RunSource(helper, kind, repo, ref, legacy);
				} catch (...) {
					return {};
				}
			},
			[source](std::string result) {
				source->payload = std::move(result);
				source->running = false;
				source->completed_at = std::chrono::steady_clock::now();
			}
		);
		reply(Ok(json{{"ticket", ticket}}, 202));
	});

	router.AddSession("GET", "quests/source", auth::kQuestsRead, [source](Request& req, Reply reply) {
		const auto text = req.QueryParam("ticket");
		uint64_t ticket = 0;
		if (text) {
			const char* end = text->data() + text->size();
			const auto [ptr, error] = std::from_chars(text->data(), end, ticket);
			if (error != std::errc{} || ptr != end) {
				ticket = 0;
			}
		}
		if (ticket == 0) {
			reply(Response::Error(400, "invalid", "a numeric ticket is needed (?ticket=)"));
			return;
		}
		source->Expire();
		if (source->ticket != ticket || source->owner != req.caller->Key()) {
			reply(Response::Error(404, "not_found", "unknown ticket"));
			return;
		}
		if (source->running) {
			reply(Ok(json{{"ticket", ticket}}, 202));
			return;
		}
		if (source->payload.empty()) {
			source->Clear();
			reply(Response::Error(502, "bad_gateway", "quest source failed"));
			return;
		}
		auto response = Response::Json(200, std::move(source->payload));
		source->Clear();
		reply(std::move(response));
	});

	router.AddSession("GET", "quests", auth::kQuestsRead, [&s](Request& req, Reply reply) {
		OnWorker(
			s, reply,
			[q = req.QueryParam("q").value_or(""), prefix = req.QueryParam("prefix").value_or(""),
			 after = req.QueryParam("after").value_or(""), limit = LimitOf(req)](Database& db) {
				return cs::QuestList(db, q, prefix, limit, after);
			}
		);
	});

	router.AddSession("GET", "quests/file", auth::kQuestsRead, [&s](Request& req, Reply reply) {
		const auto path = req.QueryParam("path");
		if (!path || path->empty()) {
			reply(Response::Error(400, "invalid", "path is needed (?path=)"));
			return;
		}
		OnWorker(s, reply, [path = *path](Database& db) { return cs::QuestFile(db, path); });
	});

	router.AddSession("POST", "quests/check", auth::kQuestsRead, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto path = StringField(*body, "path");
		auto text = StringField(*body, "body");
		if (!path || path->empty() || !text) {
			reply(Response::Error(400, "invalid", "path and body are text"));
			return;
		}
		OnWorker(s, reply, [path = *path, text = *text](Database& db) { return cs::QuestCheck(db, path, text); });
	});

	// ---- History (slice M4c) ----

	router.AddSession("GET", "quests/history", auth::kQuestsRead, [&s](Request& req, Reply reply) {
		const auto path = req.QueryParam("path");
		if (!path || !hs::control::quests::git::ValidPath(*path)) {
			reply(Response::Error(400, "invalid", "?path= (a script path) is needed"));
			return;
		}
		if (!s.git) {
			reply(Ok(json{{"items", json::array()}, {"repository", false}, {"reason", "hs-control has no quests repository"}}));
			return;
		}
		OnWorker(s, reply, [repo = s.git, path = *path, limit = LimitOf(req)](Database&) {
			const auto h = repo->HistoryOf(path, limit);
			cs::Answer a;
			json       items = json::array();
			for (const auto& e : h.entries) {
				items.push_back(json{
					{"sha", e.sha}, {"author", e.author}, {"date", e.date}, {"subject", e.subject},
					{"changeset", e.changeset ? json(e.changeset) : json(nullptr)},
				});
			}
			a.body = json{{"path", path}, {"items", items}, {"repository", h.repository}};
			if (!h.reason.empty()) {
				a.body["reason"] = h.reason;
			}
			return a;
		});
	});

	router.AddSession("GET", "quests/history/{sha}", auth::kQuestsRead, [&s](Request& req, Reply reply) {
		const auto path = req.QueryParam("path");
		const auto sha  = req.params.count("sha") ? req.params.at("sha") : std::string();
		namespace g     = hs::control::quests::git;
		if (!path || !g::ValidPath(*path) || !g::ValidSha(sha)) {
			reply(Response::Error(400, "invalid", "a commit id (hex) and ?path= (a script path) are needed"));
			return;
		}
		if (!s.git) {
			reply(Response::Error(404, "not_found", "hs-control has no quests repository"));
			return;
		}
		OnWorker(s, reply, [repo = s.git, path = *path, sha](Database&) {
			const auto v = repo->At(sha, path);
			if (!v.found) {
				return cs::Answer::Error(404, "not_found", v.error);
			}
			if (!v.error.empty()) {
				return cs::Answer::Error(500, "git_failed", v.error);
			}
			cs::Answer a;
			a.body = json{
				{"path", path},
				{"sha", v.entry.sha},
				{"author", v.entry.author},
				{"date", v.entry.date},
				{"subject", v.entry.subject},
				{"changeset", v.entry.changeset ? json(v.entry.changeset) : json(nullptr)},
				{"body", v.body ? json(*v.body) : json(nullptr)},
				{"diff", v.diff},
			};
			return a;
		});
	});

	// "Restore this version": a draft holding the script as it was in a commit. The review rule applies when it
	// is published (content developers cannot hold scripts until step 5 anyway).
	router.AddSession("POST", "quests/restore", auth::kChangesEdit, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto path = StringField(*body, "path");
		auto sha  = StringField(*body, "sha");
		std::optional<uint64_t> changeset;
		if (body->contains("changeset") && !(*body)["changeset"].is_null()) {
			if (!(*body)["changeset"].is_number_unsigned()) {
				reply(Response::Error(400, "invalid", "changeset is a change set id"));
				return;
			}
			changeset = (*body)["changeset"].get<uint64_t>();
		}
		if (!path || !sha || path->empty() || sha->empty()) {
			reply(Response::Error(400, "invalid", "path and sha are text"));
			return;
		}
		if (!s.git) {
			reply(Response::Error(404, "not_found", "hs-control has no quests repository"));
			return;
		}
		OnWorker(s, reply, [repo = s.git, a = ActorOf(req), path = *path, sha = *sha, changeset](Database& db) {
			return cs::QuestRestore(db, *repo, a, path, sha, changeset);
		}, Notify(s, "row"));
	});
}

void RegisterQuestData(http::Router& router, Services& s)
{
	namespace qd = hs::control::questdata;
	router.AddSession("GET", "quest-data", auth::kContentRead, [&s](Request& req, Reply reply) {
		OnWorker(s, reply, [q = req.QueryParam("q").value_or(""), limit = LimitOf(req),
			after = Strings::ToUnsignedBigInt(req.QueryParam("after").value_or("0"))](Database& db) {
			return qd::List(db, q, limit, after);
		});
	});

	router.AddSession("GET", "quest-data/schema", auth::kContentRead, [](Request&, Reply reply) {
		reply(ToResponse(qd::Schema()));
	});

	router.AddSession("POST", "quest-data/check", auth::kContentRead, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		auto document = StringField(*body, "document");
		if (!document || document->empty()) {
			reply(Response::Error(400, "invalid", "document is the quest's JSON, as text"));
			return;
		}
		OnWorker(s, reply, [document = *document](Database& db) { return qd::Check(db, document); });
	});
}

void RegisterQuestTests(http::Router& router, Services& s)
{
	namespace qt = hs::control::quests::tests;

	router.AddSession("POST", "quests/tests", auth::kQuestsTest, [&s](Request& req, Reply reply) {
		auto body = BodyObject(req, reply);
		if (!body) {
			return;
		}
		std::vector<std::string> paths;
		if (body->contains("paths") && !(*body)["paths"].is_null()) {
			const auto& list = (*body)["paths"];
			if (!list.is_array() || list.size() > qt::kMaxPaths) {
				reply(Response::Error(400, "invalid", fmt::format("paths is a list of at most {} script paths", qt::kMaxPaths)));
				return;
			}
			for (const auto& p : list) {
				if (!p.is_string() || !qt::TestablePath(p.get<std::string>())) {
					reply(Response::Error(400, "invalid", "each path is a .lua script path"));
					return;
				}
				paths.push_back(p.get<std::string>());
			}
		}
		std::optional<uint64_t> changeset;
		if (body->contains("changeset") && !(*body)["changeset"].is_null()) {
			if (!(*body)["changeset"].is_number_unsigned()) {
				reply(Response::Error(400, "invalid", "changeset is a change set id"));
				return;
			}
			changeset = (*body)["changeset"].get<uint64_t>();
		}
		if (paths.empty() && !changeset) {
			reply(Response::Error(400, "invalid", "name the scripts to test (paths), a change set, or both"));
			return;
		}
		if (!s.tests || !s.jobs) {
			reply(Response::Error(503, "runner_unavailable", "hs-control has no quest test runner"));
			return;
		}
		if (auto missing = s.tests->Missing(); !missing.empty()) {
			reply(Response::Error(503, "runner_unavailable", missing));
			return;
		}
		struct Prepared {
			cs::Answer      answer;
			cs::TestScripts scripts;
		};
		s.workers.Then<Prepared>(
			s.loop,
			[a = ActorOf(req), changeset, paths](WorkerContext& ctx) {
				Prepared p;
				if (!ctx.ContentReady()) {
					p.answer = cs::Answer::Error(503, "db_unavailable", "hs-control has no content database connection");
					return p;
				}
				p.answer = cs::PrepareTest(ctx.Content(), a, changeset, paths, p.scripts);
				return p;
			},
			[&s, reply, changeset, paths, a = ActorOf(req), caller = *req.caller](Prepared p) {
				if (!p.answer.ok()) {
					reply(ToResponse(p.answer));
					return;
				}
				qt::Input in;
				in.changeset = changeset;
				in.paths     = paths;
				in.draft     = std::move(p.scripts.draft);
				in.published = std::move(p.scripts.published);
				in.data      = std::move(p.scripts.data);
				if (qt::PlanRun(in, nullptr).smoke.empty()) {
					reply(Response::Error(400, "invalid", "nothing to test: the change set holds no Lua script to run, "
						"or deletes every one named"));
					return;
				}
				// a place in the queue first: a refused request (429) writes no audit row
				if (!s.tests->Reserve()) {
					reply(Response::Error(429, "busy", "too many quest tests are waiting: try again when one finishes"));
					return;
				}
				json request{{"paths", paths}, {"changeset", changeset ? json(*changeset) : json(nullptr)}};
				in.job = s.jobs->Create("quests.test", caller.admin_id, caller.name, request);
				const auto id     = in.job;
				const auto drafts = in.draft.size();
				auto       held   = std::make_shared<qt::Input>(std::move(in));
				// the audit row (with the job id), then the job: an audit that cannot be written starts nothing
				s.workers.Then<cs::Answer>(
					s.loop,
					[a, changeset, paths, drafts, id](WorkerContext& ctx) {
						if (!ctx.ContentReady()) {
							return cs::Answer::Error(503, "db_unavailable", "hs-control has no content database connection");
						}
						return cs::AuditTest(ctx.Content(), a, changeset, paths, drafts, id);
					},
					[&s, reply, held, id](cs::Answer audited) {
						if (!audited.ok()) {
							s.tests->Release();
							s.jobs->Drop(id);
							reply(ToResponse(audited));
							return;
						}
						if (!s.tests->Submit(std::move(*held), true)) {
							s.jobs->Drop(id);
							reply(Response::Error(503, "runner_unavailable", "the quest test runner is stopping"));
							return;
						}
						reply(Ok(json{{"job", id}, {"state", "queued"}}, 202));
					}
				);
			}
		);
	});

	router.AddSession("GET", "jobs/{id}", 0, [&s](Request& req, Reply reply) {
		const auto it = req.params.find("id");
		if (it == req.params.end() || it->second.empty() || it->second.size() > 19 ||
			it->second.find_first_not_of("0123456789") != std::string::npos) {
			reply(Response::Error(400, "invalid", "the job id is a whole number"));
			return;
		}
		const auto after = Strings::ToUnsignedBigInt(req.QueryParam("after").value_or("0"));
		const auto job   = s.jobs ? s.jobs->Get(std::stoull(it->second), static_cast<size_t>(after)) : std::nullopt;
		// someone else's job is not shown, not even that it exists
		if (!job || !Jobs::MayRead(*job, req.caller->admin_id, req.caller->perms & auth::kAuditRead)) {
			reply(Response::Error(404, "not_found", "no such job"));
			return;
		}
		reply(Ok(job->Json()));
	});
}

void KickGitExport(Services& s)
{
	if (!s.git || !s.git->Disabled().empty()) {
		return;
	}
	// the job holds the repository, not `s`: the repository outlives the workers (hs-control/main.cpp)
	s.workers.Run([repo = s.git](WorkerContext& ctx) {
		if (!ctx.ContentReady()) {
			LogWarning("Quests git export: no content database connection; retried at the next publish");
			return;
		}
		const auto o = hs::control::quests::git::ExportWaiting(ctx.Content(), *repo);
		if (o.ok) {
			LogInfo("Quests git export to [{}]: {}", repo->Dir(), o.message);
		}
		else if (o.skipped) {
			LogInfo("Quests git export: {}", o.message);
		}
		else {
			LogWarning("Quests git export to [{}] failed, retried at the next publish: {}", repo->Dir(), o.message);
		}
	});
}

} // namespace hs::control::api
