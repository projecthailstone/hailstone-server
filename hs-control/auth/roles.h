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
#pragma once

// The five roles and their permissions (docs/server/management.md, "Roles", with the owner's answers in
// step4-plan.md section 5). The table is code, tested as a whole (tests/hs_control_auth_test.h).
//
// Review rule (owner's answer 33): a content developer's publish (quests, content, policy) is submitted for
// approval; an admin or owner approves and publishes it, and may publish their own change sets directly. So a
// content developer has `changes.submit` and not `changes.publish`; owner and admin have both and
// `changes.approve`. The change set states (submitted, approved, rejected) are M4b/M6's; they ask PublishRouteFor
// and MayApprove.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hs::control::auth {

// Ordered by trust where it is comparable; gm and content_developer are not comparable (LowerRole).
enum class Role : uint8_t { ReadOnly = 0, ContentDeveloper = 1, Gm = 2, Admin = 3, Owner = 4 };

const char*         RoleName(Role role); // "owner", "admin", "gm", "content_developer", "read_only"
std::optional<Role> ParseRole(std::string_view name);

using Permissions = uint32_t;

enum Perm : Permissions {
	kStatusRead     = 1u << 0,
	kQuestsRead     = 1u << 1,
	kContentRead    = 1u << 2,
	kChangesRead    = 1u << 3,
	kQuestsTest     = 1u << 4,
	kQuestsReload   = 1u << 5,
	kChangesEdit    = 1u << 6,
	kChangesSubmit  = 1u << 7,  // send a change set for review (owner's answer 33)
	kChangesPublish = 1u << 8,  // publish directly
	kChangesApprove = 1u << 9,  // approve (and so publish) someone else's submitted change set
	kQuestsEdit     = 1u << 10, // draft, test and publish scripts: owner-level trust (management.md, Roles)
	kContentApply   = 1u << 11,
	kAuditRead      = 1u << 12,
	kAuditVerify    = 1u << 13, // GET audit/verify: owner
	kAdminsManage   = 1u << 14,
	// Step 5 (step5-plan.md 1.10; added by slice C5-1, the first with a path that needs one): the cluster (zone
	// hosts, resume keys, world), releases and deploys, and backups.
	kClusterRead    = 1u << 15, // GET cluster, processes, metrics, resume counters
	kClusterManage  = 1u << 16, // drain, stop, move, isolate, cold start, handover, POST resume/rotate
	kDeployRead     = 1u << 17,
	kDeployRun      = 1u << 18,
	kDeployRollback = 1u << 19,
	kBackupsRead    = 1u << 20,
	kBackupsRun     = 1u << 21,
	kPlayersRead    = 1u << 22,
	kPlayersManage  = 1u << 23,
	kRulesRead      = 1u << 24,
	kLogsRead       = 1u << 25,
	kAccountsRead   = 1u << 26,
	kAccountsManage = 1u << 27,
	kLivePositionsRead = 1u << 28,
	kLiveActionsManage = 1u << 29,
	kPlayersInspect = 1u << 30,
	kLiveInspectRead = 1u << 31,

};

constexpr int         kPermissionCount = 32;
constexpr Permissions kAllPermissions  = ~Permissions{0};

// The names as the API shows them ("quests.edit", ...), in bit order.
std::vector<std::string> PermissionNames(Permissions p);
const char*              PermissionName(Perm p);

// hs_admin_accounts.grants: SET('quests.edit').
constexpr uint32_t kGrantQuestsEdit = 1;
std::string        GrantsText(uint32_t grants);         // "quests.edit" or ""
uint32_t           ParseGrants(std::string_view text);  // unknown names ignored

Permissions RolePermissions(Role role);
// The role's permissions plus its grants. quests.edit is the only grant the column knows, and until the Lua sandbox
// (step 5) none can be given: quests.edit is owner and admin only (step4-plan.md section 5, answer 34). So
// GrantAllowed is true only for no grants, and a stored grant adds nothing.
Permissions AccountPermissions(Role role, uint32_t grants);
bool        GrantAllowed(Role role, uint32_t grants);

// admins.manage: an owner manages every account, an admin manages gm, content_developer and read_only accounts.
// The same sets limit the roles each may give.
bool CanManage(Role actor, Role target);
bool CanAssign(Role actor, Role new_role);
// Grants are the owner's decision only (today that means clearing one; none can be given before step 5).
bool CanGrant(Role actor);

// A token's role must not exceed its admin's: its permissions a subset of the admin's.
bool TokenRoleAllowed(Role admin_role, Role token_role);
// The lower of two roles: the one whose permissions are a subset of the other's, else read_only (incomparable).
Role LowerRole(Role a, Role b);

// What a request through an API token may do: the token's role permissions, cut to what its admin may do now (a
// demotion caps the admin's tokens at once). A token with the admin's own role carries the admin's grants.
Permissions TokenPermissions(Role token_role, Role admin_role, uint32_t admin_grants);

// Expiry caps: every token expires within 90 days; an owner or admin token within 30.
int64_t MaxTokenSeconds(Role token_role);

// --- The review rule ---
enum class PublishRoute { Direct, Review, Denied };
PublishRoute PublishRouteFor(Permissions p);
bool         MayApprove(Permissions p);

} // namespace hs::control::auth
