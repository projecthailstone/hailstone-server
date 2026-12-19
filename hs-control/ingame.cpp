#include "hs-control/ingame.h"
#include "common/hs_live_ops.h"

#include "hs-control/api/api.h"
#include "hs-control/changesets.h"
#include "hs-control/delivery.h"
#include "hs-control/workers.h"

#include "common/database.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/client_policy_changes.h"
#include "common/hailstone/client_policy_store.h"

#include "fmt/format.h"

#include <algorithm>
#include <random>

namespace hs::control::ingame {

namespace {

namespace hm = hs::management;
namespace cs = hs::control::changesets;
namespace cc = hs::content::changes;
using nlohmann::json;

struct Outcome {
	hm::Reply reply;
	bool      published = false;
};

std::string RequestId()
{
	static thread_local std::mt19937_64 rng{std::random_device{}()};
	return fmt::format("{:016x}", rng());
}

// The enabled admin account linked to this game account, if any (the lowest id when several are).
std::optional<auth::Account> LinkedAccount(WorkerContext& ctx, uint32_t game_account_id, bool& ok)
{
	ok     = false;
	auto r = ctx.db.QueryDatabase(fmt::format(
		"SELECT `id` FROM `hs_admin_accounts` WHERE `game_account_id` = {} AND `disabled` = 0 ORDER BY `id` LIMIT 1",
		game_account_id
	));
	if (!r.Success()) {
		return std::nullopt;
	}
	ok = true;
	if (r.RowCount() == 0 || !ctx.store) {
		return std::nullopt;
	}
	auto row = r.begin();
	return ctx.store->AccountById(static_cast<uint32_t>(std::stoul(row[0])));
}

void Audit(Database& db, const hs::audit::Entry& e)
{
	std::string error;
	if (!hs::audit::Write(db, e, &error)) {
		LogError("Server Management: audit row [{}] not written: {}", e.action, error);
	}
}

std::string Describe(const std::vector<hs::policy::Entry>& changed)
{
	std::string keys;
	for (const auto& e : changed) {
		if (!keys.empty()) {
			keys += ", ";
		}
		keys += e.section + "." + e.name;
	}
	return keys;
}

// A change set answer as the window's reply (its message, or the first validation problem when it has one).
hm::Reply Refusal(const hm::Request& r, const cs::Answer& a)
{
	hm::Reply out{r.action, r.id, StatusOf(a.status, a.code), 0, a.message};
	if (out.status == hm::Status::Busy) {
		out.text = hm::kBusyMessage;
	}
	for (const auto& d : a.details) {
		if (d.is_object() && d.value("error", false) && d.contains("message") && d["message"].is_string()) {
			out.text = fmt::format("{}: {}", a.message, d["message"].get<std::string>());
			break;
		}
	}
	return out;
}

Outcome Run(WorkerContext& ctx, const Caller& caller, const hm::Request& r)
{
	Outcome o;
	o.reply = hm::Reply{r.action, r.id, hm::Status::Unavailable, 0, ""};
	if (!ctx.connected || !ctx.ContentReady()) {
		o.reply.text = "Server Management is unavailable: hs-control has no database connection.";
		return o;
	}
	Database& db = ctx.Content();

	std::vector<hs::policy::Entry> table;
	std::string                    error;
	bool                           missing = false;
	if (!hs::policy::ReadTable(db, table, error, &missing) || missing) {
		LogError("Server Management: hs_client_policy could not be read: {}", missing ? "it is missing" : error);
		o.reply.text = "Could not read the server policy.";
		return o;
	}
	bool linked_ok = false;
	const auto linked = LinkedOf(LinkedAccount(ctx, caller.account_id, linked_ok));
	if (!linked_ok) {
		o.reply.text = "Could not read the admin accounts.";
		return o;
	}

	std::string message;
	const auto  route = hm::Authorize(r.action, caller.status, hm::MinStatus(table), linked, message);
	if (route == hm::Route::Denied) {
		Audit(db, AuditEntry(linked, caller, r.action, "denied", message));
		o.reply.status = hm::Status::Denied;
		o.reply.text   = message;
		return o;
	}
	if (route == hm::Route::Read) {
		o.reply.status   = hm::Status::Ok;
		o.reply.revision = hm::Revision(table);
		o.reply.text     = hs::policy::RenderAll(table);
		return o;
	}

	// a save
	const auto refuse = [&](hm::Status status, const std::string& why) {
		Audit(db, AuditEntry(linked, caller, r.action, status == hm::Status::Denied ? "denied" : "failed", why));
		o.reply.status = status;
		o.reply.text   = why;
		return o;
	};
	if (r.revision != hm::Revision(table)) {
		return refuse(hm::Status::Conflict, hm::kConflictMessage);
	}
	if (!cs::EnsureAll(db, error)) {
		LogError("Server Management: the change set tables: {}", error);
		return refuse(hm::Status::Unavailable, "Could not save the server policy.");
	}

	cs::Actor a;
	a.id               = linked.id;
	a.name             = ActorName(linked, caller);
	a.role             = linked.role;
	a.source           = "ingame";
	a.request_id       = RequestId();
	a.who.id           = linked.id;
	a.who.edit         = linked.edit;
	a.who.submit       = linked.edit;
	a.who.publish      = linked.publish;
	a.who.approve      = linked.approve;
	if (r.action == hm::Action::Draft) {
		// A single exact replacement against a current row. Keep the base hash
		// through PutRow so concurrent edits still conflict at web review.
		const auto& fields = r.edits;
		if (fields.size() != 3 || fields[0].name != "target" || fields[1].name != "before" ||
			fields[2].name != "after" || fields[0].section != fields[1].section ||
			fields[0].section != fields[2].section || fields[1].value.empty() ||
			fields[2].value.empty() || fields[1].value == fields[2].value)
			return refuse(hm::Status::Invalid, "Expected one target, original text and replacement.");
		const bool quest = fields[0].section == "draft_quest";
		if (!quest && fields[0].section != "draft_npc")
			return refuse(hm::Status::Invalid, "Unsupported draft type.");
		a.who.quests_edit = linked.quests_edit;
		a.who.publish = a.who.approve = false;
		if (quest && !a.who.quests_edit) return refuse(hm::Status::Denied, "Quest editing requires quests.edit.");
		const auto& target = fields[0].value;
		uint32_t npc = 0;
		if (quest ? (target.size() > 200 || !target.ends_with(".lua") || target.find("..") != std::string::npos ||
				target.front() == '/' || target.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./-") != std::string::npos)
			: (!hs::live::Number(target, npc) || !npc || fields[2].value.size() > 60))
			return refuse(hm::Status::Invalid, "Check the quest path or NPC type ID and replacement.");
		cs::PutRequest put;
		put.table = quest ? "quest_scripts" : "npc_types";
		put.key[quest ? "path" : "id"] = quest ? target : std::to_string(npc);
		const auto* desc = cc::FindTable(put.table);
		bool read = false;
		if (!desc || !desc->loaded) return refuse(hm::Status::Unavailable, "Table unavailable.");
		const auto cur = cc::ReadCurrent(db, *desc, put.key, false, read, error);
		if (!read || !cur.row || !cur.hash) return refuse(hm::Status::Invalid, "Target unavailable.");
		const std::string column = quest ? "body" : "name";
		const auto found = cur.row->find(column);
		if (found == cur.row->end() || !found->second) return refuse(hm::Status::Invalid, "No editable value.");
		auto value = *found->second;
		if (!hm::ReplaceOnce(value, fields[1].value, fields[2].value, quest))
			return refuse(hm::Status::Conflict, "Original text must match once, or match the entire current NPC name.");
		put.row[column] = value;
		put.partial = !quest;
		put.base_hash = cc::HexOf(*cur.hash);
		put.op = cc::Op::Update;
		auto made = cs::Create(db, a, ("Review " + put.table + " " + target).substr(0, 180), "Submitted in game");
		if (!made.ok()) return refuse(StatusOf(made.status, made.code), made.message);
		const auto id = made.body.at("id").get<uint64_t>();
		auto saved = cs::PutRow(db, id, a, put);
		if (saved.ok()) saved = cs::Transition(db, id, a, cc::Action::Submit, "");
		if (!saved.ok()) {
			cs::Transition(db, id, a, cc::Action::Abandon, "Draft could not be submitted");
			return refuse(StatusOf(saved.status, saved.code), saved.message);
		}
		o.reply.status = hm::Status::Ok;
		o.reply.revision = r.revision;
		o.reply.text = fmt::format("Change set #{} submitted for web review. No live change.", id);
		Audit(db, AuditEntry(linked, caller, r.action, "ok", o.reply.text, id));
		return o;
	}

	std::vector<hs::policy::Entry> edits, changed;
	if (!hm::PrepareEdits(r.edits, edits, error)) {
		return refuse(hm::Status::Invalid, error);
	}
	const auto after = hm::ApplyEdits(table, edits, changed);
	if (changed.empty()) {
		o.reply.status   = hm::Status::Ok; // nothing to change: the policy as it is
		o.reply.revision = hm::Revision(table);
		o.reply.text     = hs::policy::RenderAll(table);
		return o;
	}
	const auto judged = hs::policy::Judge(after);
	if (!judged.report.errors.empty()) {
		return refuse(hm::Status::Invalid, "Invalid setting: " + judged.report.errors.front());
	}
	if (judged.client.size() > hs::policy::kMaxClientBytes || hs::policy::RenderAll(after).size() > hm::kMaxText) {
		return refuse(hm::Status::Invalid, "The resulting policy is larger than 16 KiB.");
	}
	const auto keys    = Describe(changed);
	auto created       = cs::Create(
        db, a, fmt::format("In game: {}", keys).substr(0, 200),
		fmt::format(
			"Server Management window: {} (game account {}, status {}) in {}", caller.character,
			caller.account.empty() ? std::to_string(caller.account_id) : caller.account, caller.status,
			caller.zone.empty() ? "?" : caller.zone
		)
	);
	if (!created.ok() || !created.body.contains("id")) {
		return refuse(StatusOf(created.status, created.code), "Could not save the server policy: " + created.message);
	}
	const uint64_t id      = created.body["id"].get<uint64_t>();
	const auto     abandon = [&] {
		auto t = cs::Transition(db, id, a, cc::Action::Abandon, "the in-game save did not go through");
		if (!t.ok()) {
			LogWarning("Server Management: change set [{}] left as it is: {}", id, t.message);
		}
	};
	// Each row is drafted on the row the window's revision was checked against: an existing key with that row's hash
	// as its base, a new key as an insert. A change by anyone else after the check is then a conflict (here, at the
	// put, or at publish), never drafted over.
	const auto* policy_table = cc::FindTable(hs::policy::kPolicyTable);
	for (const auto& e : changed) {
		cs::PutRequest put;
		put.table   = hs::policy::kPolicyTable;
		put.key     = {{"section", e.section}, {"name", e.name}};
		put.row     = {{"value", e.value}};
		put.partial = true;
		const auto seen = std::find_if(table.begin(), table.end(), [&](const hs::policy::Entry& t) {
			return t.section == e.section && t.name == e.name;
		});
		bool        read_ok = policy_table != nullptr;
		std::string read_error;
		const auto  cur = policy_table ? cc::ReadCurrent(db, *policy_table, put.key, false, read_ok, read_error) : cc::Current{};
		if (!read_ok) {
			LogError("Server Management: hs_client_policy could not be read: {}", read_error.empty() ? "no table info" : read_error);
			abandon();
			return refuse(hm::Status::Unavailable, "Could not save the server policy.");
		}
		std::optional<std::string> now;
		if (cur.row) {
			const auto v = cur.row->find("value");
			now          = v != cur.row->end() && v->second ? *v->second : std::string();
		}
		if (!hm::SameAsSeen(seen == table.end() ? std::nullopt : std::optional<std::string>(seen->value), now)) {
			abandon();
			return refuse(hm::Status::Conflict, hm::kConflictMessage);
		}
		if (seen == table.end()) {
			put.op = cc::Op::Insert;
		}
		else if (cur.hash) {
			put.base_hash = cc::HexOf(*cur.hash);
		}
		auto p = cs::PutRow(db, id, a, put);
		if (!p.ok()) {
			abandon();
			auto reply = Refusal(r, p);
			return refuse(reply.status, reply.text);
		}
	}
	auto published = cs::Publish(db, id, a, cs::PublishOptions{});
	if (published.status == 202) {
		const auto text = hm::SubmittedMessage(id);
		Audit(db, AuditEntry(linked, caller, r.action, "ok", fmt::format("submitted change set #{} ({})", id, keys), id));
		o.reply.status = hm::Status::Conflict; // the window reloads: the live policy is unchanged until approved
		o.reply.text   = text;
		return o;
	}
	if (!published.ok()) {
		abandon();
		auto reply = Refusal(r, published);
		Audit(db, AuditEntry(linked, caller, r.action, "failed", reply.text, id));
		o.reply = reply;
		return o;
	}
	Audit(db, AuditEntry(linked, caller, r.action, "ok", fmt::format("published change set #{} ({})", id, keys), id));
	o.published = true;
	table.clear();
	if (!hs::policy::ReadTable(db, table, error)) {
		table = after;
	}
	o.reply.status   = hm::Status::Ok;
	o.reply.revision = hm::Revision(table);
	o.reply.text     = hs::policy::RenderAll(table);
	return o;
}

} // namespace

void ServeDeploy(api::Services& services, const json& body, Replier reply)
{
	Caller caller;
	std::string error;
	auto answer = [reply](const std::string& message) {
		reply(protocol::Status::Ok, json{{"op", protocol::op::kDeployRequest}, {"message", message.substr(0, 400)}});
	};
	if (!CallerFromJson(body, caller, error) || !body.contains("request") || !body["request"].is_object()) {
		answer("Invalid deployment request.");
		return;
	}
	const auto& r = body["request"];
	if (!r.contains("deploy") || !r["deploy"].is_string() || !r.contains("zones_only") || !r["zones_only"].is_boolean()) {
		answer("Expected a deployment command.");
		return;
	}
	const auto command = r["deploy"].get<std::string>();
	const bool zones = r["zones_only"].get<bool>();
	const bool action = command == "pause" || command == "resume" || command == "status" ||
		command == "rollback" || command == "commit";
	if ((action && zones) || (!action && (command.size() < 7 || command.size() > 64 ||
	    command.find_first_not_of("0123456789abcdef") != std::string::npos))) {
		answer("Use a release SHA or status, pause, resume, rollback or commit.");
		return;
	}
	struct Check {
		http::Request req;
		std::string denied;
	};
	services.workers.Then<Check>(services.loop, [caller, command](WorkerContext& ctx) {
		Check out;
		if (!ctx.connected || !ctx.store) {
			out.denied = "Admin database unavailable.";
			return out;
		}
		bool ok = false;
		const auto admin = LinkedAccount(ctx, caller.account_id, ok);
		const auto linked = LinkedOf(admin);
		out.req.request_id = RequestId();
		if (!ok || !linked.found) {
			out.denied = ok ? "No enabled admin account linked." : "Admin lookup failed.";
		} else {
			auto& c = out.req.caller.emplace();
			c.kind = "ingame";
			c.admin_id = admin->id;
			c.name = admin->name;
			c.role = admin->role;
			c.perms = auth::AccountPermissions(c.role, admin->grants);
			if (!(c.perms & auth::kDeployRun)) {
				out.denied = "Linked admin needs deploy.run.";
			} else if (command == "rollback" && !(c.perms & auth::kDeployRollback)) {
				out.denied = "Linked admin needs deploy.rollback.";
			}
		}
		auto e = AuditEntry(linked, caller, hm::Action::Open, out.denied.empty() ? "ok" : "denied",
			out.denied.empty() ? "Authorized #hotpatch" : out.denied);
		e.request_id = out.req.request_id;
		e.action = "deploy.request";
		e.target_type = "deploy";
		e.target_key = command;
		Audit(ctx.db, e);
		return out;
	}, [&services, command, zones, answer](Check check) {
		if (!check.denied.empty()) {
			answer(check.denied);
			return;
		}
		api::IngameDeploy(services, std::move(check.req), command, zones, [answer](http::Response response) {
			const auto j = json::parse(response.body, nullptr, false);
			if (!j.is_object()) {
				answer("No deployment response.");
			} else if (response.status >= 400) {
				answer(j.contains("error") && j["error"].is_object() ?
					j["error"].value("message", "Deployment refused.") : "Deployment refused.");
			} else if (j.contains("message")) {
				answer(j.value("message", "Request accepted."));
			} else {
				answer(fmt::format("deploy {} {}", j.value("id", uint64_t(0)), j.value("state", "accepted")));
			}
		});
	});
}

void Serve(api::Services& services, const json& body, Replier reply)
{
	Caller      caller;
	hm::Request request;
	std::string error;
	if (!CallerFromJson(body, caller, error) || !body.contains("request") ||
		!hm::RequestFromJson(body["request"], request, error)) {
		LogWarning("Server Management: an ingame.policy request was refused: {}", error.empty() ? "no request" : error);
		reply(protocol::Status::Refused, json{{"op", protocol::op::kIngamePolicy}, {"message", error}});
		return;
	}
	services.workers.Then<Outcome>(
		services.loop,
		[caller, request](WorkerContext& ctx) {
			auto out = Run(ctx, caller, request);
			constexpr std::string_view marker = "\n; hailstorm-drafts-v1\n";
			if (request.action != hm::Action::Draft && out.reply.status == hm::Status::Ok &&
				out.reply.text.size() + marker.size() <= hm::kMaxText)
				out.reply.text.append(marker);
			return out;
		},
		[&services, reply, caller](Outcome o) {
			LogInfo(
				"Server Management: {} by [{}] (account [{}]): status [{}] {}", hm::ActionName(o.reply.action), caller.character,
				caller.account_id, static_cast<int>(o.reply.status), o.reply.status == hm::Status::Ok ? "" : o.reply.text
			);
			if (o.published && services.delivery) {
				services.delivery->Kick(); // tell world now (merged with anything still pending)
			}
			reply(protocol::Status::Ok, json{{"op", protocol::op::kIngamePolicy}, {"reply", hm::ReplyJson(o.reply)}});
		}
	);
}

} // namespace hs::control::ingame
