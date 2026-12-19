#pragma once

// The zone links for the map's zone finder, answered by the zone (docs/server/hailstone-native.md section 2,
// slice N6). The zone builds them from the content database's zone_points and zone tables, filtered by its own
// expansion rule and content flags (including flags its event scheduler set only in memory), keeps the encoded
// answer, and rebuilds it when something it depends on changes; Hailstone clients in the zone get the new answer
// pushed when it differs. Hailstone asks for the links once a login, so a client is signed up for pushes in every
// zone it enters: when the zone answers its settings request (sent at each zone-in; N4) or its links request. A
// stock RoF2 client sends neither and never gets 0x1439. The pure parts are in common/hailstone/zone_links.h.

class Client;
class EQApplicationPacket;

namespace HsZoneLinks {

// At zone boot: the hook on the zone content domain (hs::content::zone::OnDomainChanged), which also runs when
// a content version moved without naming its domains.
void Register();

// The links may have changed (content flags, rules, zone points or zone data reloaded, the event scheduler's
// changes, the zone table fed). Rebuilt on the next Process() if anyone asked, otherwise on the next request.
void MarkStale();

// From the zone's main loop: builds the zone's first answer soon after boot (not pushed: later builds are compared
// with it), then rebuilds a stale answer when a signed-up client is in the zone, and sends it to those
// clients when it differs. A failed build keeps the last answer and is tried again after kRetryMs. Also marks the
// answer stale when Expansion:CurrentExpansion moved.
void Process();

// Signs a Hailstone client up for pushes (Client::Handle_OP_HailstoneSettingsRequest after its answer).
void SignUp(Client *client);

// Client::Handle_OP_HsZoneLinksRequest's work: the window, the request check, the rule, the answer.
void HandleRequest(Client *client, const EQApplicationPacket *app);

} // namespace HsZoneLinks
