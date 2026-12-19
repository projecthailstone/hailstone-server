#include "hs-control/ingame_rules.h"

#include "hs-control/auth/roles.h"

#include "fmt/format.h"

#include <algorithm>

namespace hs::control::ingame {

namespace hm = hs::management;

bool CallerFromJson(const nlohmann::json& body, Caller& out, std::string& error)
{
	out = Caller{};
	const auto whole = [&](const char* name, uint64_t max, uint64_t& v) {
		if (!body.contains(name) || !body[name].is_number_integer() || body[name].get<int64_t>() < 0 ||
			body[name].get<uint64_t>() > max) {
			error = fmt::format("{} is a whole number", name);
			return false;
		}
		v = body[name].get<uint64_t>();
		return true;
	};
	uint64_t account_id = 0, character_id = 0;
	if (!body.is_object() || !whole("account_id", 0xFFFFFFFFull, account_id) || !whole("character_id", 0xFFFFFFFFull, character_id)) {
		if (error.empty()) {
			error = "the body is an object";
		}
		return false;
	}
	if (account_id == 0 || character_id == 0) {
		error = "account_id and character_id are not 0";
		return false;
	}
	if (!body.contains("status") || !body["status"].is_number_integer()) {
		error = "status is a whole number";
		return false;
	}
	const auto status = body["status"].get<int64_t>();
	out.account_id    = static_cast<uint32_t>(account_id);
	out.character_id  = static_cast<uint32_t>(character_id);
	out.status        = static_cast<int>(std::max<int64_t>(-32768, std::min<int64_t>(32767, status)));
	const auto text = [&](const char* name, size_t max) {
		return body.contains(name) && body[name].is_string() ? body[name].get<std::string>().substr(0, max) : std::string();
	};
	out.account   = text("account", 64);
	out.character = text("character", 64);
	out.zone      = text("zone", 32);
	if (out.character.empty()) {
		error = "character is a name";
		return false;
	}
	return true;
}

hm::Linked LinkedOf(const std::optional<auth::Account>& account)
{
	hm::Linked l;
	if (!account || account->disabled) {
		return l;
	}
	const auto p = auth::AccountPermissions(account->role, account->grants);
	l.quests_edit = (p & auth::kQuestsEdit) != 0;
	l.found      = true;
	l.id         = account->id;
	l.name       = account->name;
	l.role       = auth::RoleName(account->role);
	l.read       = (p & auth::kContentRead) != 0;
	l.edit       = (p & auth::kChangesEdit) && (p & auth::kChangesSubmit);
	l.publish    = (p & auth::kChangesPublish) != 0;
	l.approve    = (p & auth::kChangesApprove) != 0;
	return l;
}

std::string ActorName(const hm::Linked& linked, const Caller& caller)
{
	const std::string who = linked.found ? linked.name : caller.account.empty() ? fmt::format("account {}", caller.account_id) : caller.account;
	return fmt::format("{} ({})", who, caller.character).substr(0, 64);
}

hm::Status StatusOf(int http_status, const std::string& code)
{
	if (http_status == 409) {
		return code == "busy" ? hm::Status::Busy : hm::Status::Conflict;
	}
	if (http_status == 400 || http_status == 422) {
		return hm::Status::Invalid;
	}
	if (http_status == 403) {
		return hm::Status::Denied;
	}
	return hm::Status::Unavailable;
}

hs::audit::Entry AuditEntry(
	const hm::Linked&       linked,
	const Caller&           caller,
	hm::Action              action,
	const std::string&      result,
	const std::string&      message,
	std::optional<uint64_t> changeset
)
{
	hs::audit::Entry e;
	e.source = "ingame";
	if (linked.found) {
		e.admin_id = linked.id;
		e.role     = linked.role;
	}
	e.admin_name   = ActorName(linked, caller);
	e.action       = fmt::format("ingame.policy.{}", hm::ActionName(action));
	e.result       = result;
	e.target_type  = "hs_client_policy";
	e.target_key   = "{}";
	e.changeset_id = changeset;
	e.message      = fmt::format(
		"{} (game account {} [{}], character {} [{}], status {}, zone {})", message, caller.account, caller.account_id,
		caller.character, caller.character_id, caller.status, caller.zone.empty() ? "?" : caller.zone
	);
	return e;
}

} // namespace hs::control::ingame
