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
#include "hs-control/auth/roles.h"

namespace hs::control::auth {

namespace {

constexpr Permissions kEveryone = kStatusRead | kQuestsRead | kContentRead | kChangesRead;

constexpr const char* kPermNames[] = {
	"status.read",    "quests.read",     "content.read",    "changes.read", "quests.test",
	"quests.reload",  "changes.edit",    "changes.submit",  "changes.publish", "changes.approve",
	"quests.edit",    "content.apply",   "audit.read",      "audit.verify", "admins.manage",
	"cluster.read",   "cluster.manage",  "deploy.read",     "deploy.run",   "deploy.rollback",
	"backups.read",   "backups.run",
	"players.read", "players.manage", "rules.read", "logs.read", "accounts.read", "accounts.manage",
	"live.positions.read", "live.actions.manage", "players.inspect", "live.inspect.read",
};
static_assert(sizeof(kPermNames) / sizeof(kPermNames[0]) == kPermissionCount);

bool Subset(Permissions a, Permissions b)
{
	return (a & ~b) == 0;
}

} // namespace

const char* RoleName(Role role)
{
	switch (role) {
		case Role::Owner: return "owner";
		case Role::Admin: return "admin";
		case Role::Gm: return "gm";
		case Role::ContentDeveloper: return "content_developer";
		case Role::ReadOnly: return "read_only";
	}
	return "read_only";
}

std::optional<Role> ParseRole(std::string_view name)
{
	for (auto r : {Role::Owner, Role::Admin, Role::Gm, Role::ContentDeveloper, Role::ReadOnly}) {
		if (name == RoleName(r)) {
			return r;
		}
	}
	return std::nullopt;
}

const char* PermissionName(Perm p)
{
	for (int i = 0; i < kPermissionCount; ++i) {
		if (p == (1u << i)) {
			return kPermNames[i];
		}
	}
	return "";
}

std::vector<std::string> PermissionNames(Permissions p)
{
	std::vector<std::string> out;
	for (int i = 0; i < kPermissionCount; ++i) {
		if (p & (1u << i)) {
			out.emplace_back(kPermNames[i]);
		}
	}
	return out;
}

std::string GrantsText(uint32_t grants)
{
	return (grants & kGrantQuestsEdit) ? "quests.edit" : "";
}

uint32_t ParseGrants(std::string_view text)
{
	uint32_t out   = 0;
	size_t   start = 0;
	while (start <= text.size()) {
		auto comma = text.find(',', start);
		auto item  = text.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start);
		if (item == "quests.edit") {
			out |= kGrantQuestsEdit;
		}
		if (comma == std::string_view::npos) {
			break;
		}
		start = comma + 1;
	}
	return out;
}

Permissions RolePermissions(Role role)
{
	switch (role) {
		case Role::Owner:
			return kAllPermissions;
		case Role::Admin:
			return kAllPermissions & ~kAuditVerify;
		case Role::Gm:
			return kEveryone | kQuestsTest | kQuestsReload | kAuditRead | kClusterRead | kDeployRead | kPlayersRead | kPlayersInspect |
			       kLivePositionsRead | kLiveActionsManage | kLiveInspectRead;
		case Role::ContentDeveloper:
			return kEveryone | kQuestsTest | kQuestsReload | kChangesEdit | kChangesSubmit | kDeployRead;
		case Role::ReadOnly:
			return kEveryone | kDeployRead;
	}
	return 0;
}

// step4-plan.md section 5, answer 34: until the Lua sandbox (step 5) quests.edit is owner and admin only, so no
// grant can be given and a stored one (the column stays for step 5) adds nothing.
bool GrantAllowed(Role, uint32_t grants)
{
	return grants == 0;
}

Permissions AccountPermissions(Role role, uint32_t)
{
	return RolePermissions(role);
}

bool CanManage(Role actor, Role target)
{
	if (actor == Role::Owner) {
		return true;
	}
	if (actor == Role::Admin) {
		return target == Role::Gm || target == Role::ContentDeveloper || target == Role::ReadOnly;
	}
	return false;
}

bool CanAssign(Role actor, Role new_role)
{
	return CanManage(actor, new_role);
}

bool CanGrant(Role actor)
{
	return actor == Role::Owner;
}

bool TokenRoleAllowed(Role admin_role, Role token_role)
{
	return Subset(RolePermissions(token_role), RolePermissions(admin_role));
}

Role LowerRole(Role a, Role b)
{
	if (Subset(RolePermissions(a), RolePermissions(b))) {
		return a;
	}
	if (Subset(RolePermissions(b), RolePermissions(a))) {
		return b;
	}
	return Role::ReadOnly;
}

Permissions TokenPermissions(Role token_role, Role admin_role, uint32_t admin_grants)
{
	Permissions mine = RolePermissions(token_role);
	if (token_role == admin_role) {
		mine = AccountPermissions(admin_role, admin_grants);
	}
	return mine & AccountPermissions(admin_role, admin_grants);
}

int64_t MaxTokenSeconds(Role token_role)
{
	const int64_t day = 24 * 3600;
	return (token_role == Role::Owner || token_role == Role::Admin) ? 30 * day : 90 * day;
}

PublishRoute PublishRouteFor(Permissions p)
{
	if (p & kChangesPublish) {
		return PublishRoute::Direct;
	}
	if (p & kChangesSubmit) {
		return PublishRoute::Review;
	}
	return PublishRoute::Denied;
}

bool MayApprove(Permissions p)
{
	return (p & kChangesApprove) != 0;
}

} // namespace hs::control::auth
