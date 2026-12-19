#include "zone/client.h"
#include "zone/hailstone_resume_offer.h"

#include "common/hailstone/resync.h"
#include "common/hailstone_resume.h"
#include "common/rulesys.h"
#include "common/strings.h"

// #resync: a same-session resync (docs/server/client-resume.md 10, slice C5-2) for a GM to see and test. Every
// answer line starts with "resync" so a test can read it.
//
//   #resync [scope] [verbose]   your target (a player) or yourself: reason GM, every scope unless one is named
//   #resync ask [reason]        as if the client asked (OP_HailstoneResumeRequest kind 3), the rate limit included
//   #resync offer [all]         a resume offer now (slice C5-3; reason gm), or every client with offers in this zone
//                               at their next tick (as when the zone's backup changes); also prints the offer state
//   #resync hold                test servers only (ZoneState:AllowFaultCommands): holds the player's link death as if
//                               its stream had died (slice C5-4b, client-resume.md 7.3 A2), but parks the live stream
//                               instead of closing it, so a probe can say hello and attach as case A2. The hold runs
//                               out after Zone:ClientLinkdeadMS as a real one does. The answer goes to the GM, or
//                               into the held player's buffer when the GM holds itself
//
// Only a player with resume (capability bit 3, World:HailstoneResume on at its world login) can be resynced.

namespace {

void Say(Client *c, const std::string &line, bool error = false)
{
	c->Message(error ? Chat::Red : Chat::White, ("resync " + line).c_str());
}

void Usage(Client *c)
{
	Say(c, "usage: #resync [scope] [verbose] | ask [reason] | offer [all] | hold");
	Say(c, "ask reasons: 1 window back from minimized, 2 frame stalled, 3 inconsistency found (default); any other number is answered as unknown");
	Say(c, "scope: all (default), same-session, a number (0x3ff) or names joined by commas: spawns doors objects "
		"vitals inventory time xtarget group tasks pet");
	Say(c, "the player is your target if it is a player, else you; it needs resume (bit 3)");
}

Client *Who(Client *c)
{
	Mob *t = c->GetTarget();
	return t && t->IsClient() ? t->CastToClient() : c;
}

std::string Describe(const Client::ResyncResult &r)
{
	return fmt::format(
		"[{}] scope {:#x} ({}): {} spawn records ({} alone), id hash {}",
		r.resync_id, r.scope, hs::resume::ResyncScopeText(r.scope), r.spawns, r.alone, r.id_hash
	);
}

} // namespace

void command_resync(Client *c, const Seperator *sep)
{
	namespace hr = hs::resume;
	const std::string first = Strings::ToLower(sep->arg[1]);
	if (first == "help") {
		Usage(c);
		return;
	}

	Client *who = Who(c);

	if (first == "offer") {
		if (Strings::ToLower(sep->arg[2]) == "all") {
			const int n = HsResumeOffer::ReofferAll(hr::OfferWhy::BackupChanged);
			Say(c, fmt::format("offer: {} client(s) with offers get a new one at their next tick (backup changed)", n));
			return;
		}
		const auto r = HsResumeOffer::Send(who, hr::OfferWhy::Gm);
		auto& s = who->ResumeOffers();
		if (!r.sent) {
			Say(c, fmt::format("offer not sent to {}: {} (keepalive {} ms)", who->GetCleanName(), r.why_not, r.keepalive_ms), true);
			return;
		}
		Say(c, fmt::format(
			"offer sent to {}: generation {} key {}, {} bytes, keepalive {} ms, {} offers this zone-in",
			who->GetCleanName(), r.generation, r.key_id, r.bytes, r.keepalive_ms, s.SentCount()
		));
		return;
	}

	if (first == "hold") {
		if (!RuleB(ZoneState, AllowFaultCommands)) {
			Say(c, "hold is refused: the rule ZoneState:AllowFaultCommands is off (test servers only)", true);
			return;
		}
		std::string why_not;
		if (!who->HoldLinkDeadForResume(Client::ResumeHoldWhy::Gm, &why_not)) {
			Say(c, fmt::format("hold refused for {}: {}", who->GetCleanName(), why_not), true);
			return;
		}
		Say(c, fmt::format(
			"hold: {} is held link dead for {} ms; its stream is parked until a hello attaches (case A2)",
			who->GetCleanName(), RuleI(Zone, ClientLinkdeadMS)
		));
		return;
	}

	if (first == "ask") {
		uint32 reason = HAILSTONE_RESUME_ASK_INCONSISTENT;
		if (sep->arg[2][0]) {
			if (!sep->IsNumber(2)) {
				Usage(c);
				return;
			}
			reason = Strings::ToUnsignedInt(sep->arg[2]);
		}
		Client::ResyncResult r;
		uint32               left = 0;
		switch (who->AskResync(reason, &r, &left)) {
			case Client::ResyncAsk::Sent:
				Say(c, fmt::format(
					"ask sent to {} (reason {} {}): {}", who->GetCleanName(), reason, hr::ResyncAskReasonName(reason), Describe(r)
				));
				return;
			case Client::ResyncAsk::NoCapability:
				Say(c, fmt::format("ask dropped: {} has no resume (bit 3)", who->GetCleanName()), true);
				return;
			case Client::ResyncAsk::RateLimited:
				Say(c, fmt::format(
					"ask dropped: rate limited, one per {} s, the next in {} s", RuleI(Zone, ResumeRequestMinIntervalS), left
				));
				return;
			case Client::ResyncAsk::Refused:
				Say(c, fmt::format("ask refused: {}", hr::ResyncRefusalName(r.refusal)), true);
				return;
		}
		return;
	}

	uint32 scope   = HAILSTONE_RESYNC_SCOPE_ALL;
	bool   verbose = false;
	for (int i = 1; i <= sep->argnum; ++i) {
		const std::string word = Strings::ToLower(sep->arg[i]);
		if (word == "verbose") {
			verbose = true;
		}
		else if (!hr::ParseResyncScope(word, scope)) {
			Say(c, fmt::format("unknown scope [{}]", word), true);
			Usage(c);
			return;
		}
	}

	const auto r = who->SendResync(HAILSTONE_RESYNC_REASON_GM, scope, verbose);
	if (!r.Sent()) {
		Say(c, fmt::format("refused for {}: {}", who->GetCleanName(), hr::ResyncRefusalName(r.refusal)), true);
		return;
	}
	Say(c, fmt::format("sent to {}: {}", who->GetCleanName(), Describe(r)));
}
