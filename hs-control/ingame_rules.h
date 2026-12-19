#pragma once

// The in-game Server Management window served by hs-control (docs/server/hailstone-native.md "Server Management",
// slice N8c): the pure parts of hs-control/ingame.h, unit tested (tests/server_management_test.h).

#include "common/hailstone/server_management.h"
#include "common/hs_audit.h"
#include "common/json/json.hpp"
#include "hs-control/auth/store.h"

#include <optional>
#include <string>

namespace hs::control::ingame {

// Who sent it, as world forwards it (op ingame.policy).
struct Caller {
	uint32_t    account_id   = 0;
	std::string account;        // the game account's name, when world knew it
	uint32_t    character_id = 0;
	std::string character;
	int         status       = 0; // the account status the zone holds
	std::string zone;
};
bool CallerFromJson(const nlohmann::json& body, Caller& out, std::string& error);

// What an admin account linked to the game account may do: an enabled account's role (auth::AccountPermissions):
// read with content.read, edit with changes.edit and changes.submit, publish with changes.publish. A disabled or
// missing account is not linked.
hs::management::Linked LinkedOf(const std::optional<auth::Account>& account);

// The name change sets and audit rows carry: "<admin> (<character>)", or "<account> (<character>)" when no admin
// account is linked; at most 64 bytes.
std::string ActorName(const hs::management::Linked& linked, const Caller& caller);

// A change set answer (HTTP status and code) as the window's status: 409 busy Busy, 409 otherwise Conflict, 400 and
// 422 Invalid, 403 Denied, anything else Unavailable.
hs::management::Status StatusOf(int http_status, const std::string& code);

// The audit row of one window request that did not go through a change set (denied, refused) or the summary of one
// that did: action "ingame.policy.open" or "ingame.policy.save", source ingame, target hs_client_policy.
hs::audit::Entry AuditEntry(
	const hs::management::Linked&  linked,
	const Caller&                  caller,
	hs::management::Action         action,
	const std::string&             result,  // ok, denied, failed
	const std::string&             message,
	std::optional<uint64_t>        changeset = std::nullopt
);

} // namespace hs::control::ingame
