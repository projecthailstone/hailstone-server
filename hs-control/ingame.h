#pragma once

// The in-game Server Management window (docs/server/hailstone-native.md "Server Management", slice N8c; owner's
// answer 6 in step4-plan.md section 5). World forwards a character's 0x143a request as op ingame.policy
// (common/hs_control_protocol.h); hs-control answers it on a worker:
//
//   - the GM's account status (from the zone) must be at least 1 and at least the policy's [management] min_status;
//   - the game account must be linked to an enabled admin account (hs_admin_accounts.game_account_id, set with
//     hs-control admin:link), whose role decides: open needs content.read, save changes.edit and changes.submit;
//   - open answers the policy as hs_client_policy holds it (hs::policy::RenderAll) with its revision;
//   - save checks the revision (Conflict when the table changed), judges the edits and the whole policy after them,
//     then makes a change set of hs_client_policy rows and publishes it (owner, admin: Ok with the new policy) or
//     submits it for review (content developer: Conflict with "Submitted for review as change set #N"), with the
//     change set's own audit rows (source ingame); each save and each denied request also writes one
//     ingame.policy.<action> audit row.

#include "common/hs_control_protocol.h"
#include "hs-control/ingame_rules.h"

#include <functional>

namespace hs::control::api {
struct Services;
}

namespace hs::control::ingame {

using Replier = std::function<void(protocol::Status, nlohmann::json)>;

// On the event loop: the request's work on a worker, then `reply` on the loop (and the delivery kicked after a
// publish).
void ServeDeploy(api::Services& services, const nlohmann::json& body, Replier reply);
void Serve(api::Services& services, const nlohmann::json& body, Replier reply);

} // namespace hs::control::ingame
