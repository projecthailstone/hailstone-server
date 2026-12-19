#include "zone/zone_owner.h"
#include "zone/zone_move.h"
#include "zone/zone_copy.h"
#include "zone/client.h"
#include "zone/npc.h"

#include "common/rulesys.h"
#include "common/strings.h"
#include "common/hs_zone_watch.h"
#include "common/zone_state/format.h"
#include "common/zone_state/addon_records.h"
#include "common/zone_state/lua_records.h"
#include "common/zone_state/quest_records.h"
#include "common/zone_state/zone_records.h"
#include "zone/entity.h"
#include "zone/merc.h"
#include "zone/questmgr.h"
#include "zone/worldserver.h"
#include "zone/object.h"
#include "zone/zone_effects.h"
#include "zone/zone_state.h"
#include "zone/zone_thread_runner.h"
#include "common/timer.h"
#ifdef LUA_EQEMU
#include "zone/addon_host.h"
#include "zone/lua_parser.h"
#endif

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <memory>

#include "zone/zone_globals.h"

// #zonestate: save, load and check this zone's state (docs/server/zone-state.md 14, slice S5-2). Every answer line
// starts with "zonestate" so a test can read it. crash and hang are for test servers: they take the zone down on
// purpose (ZoneState:AllowFaultCommands).

namespace {

void Say(Client *c, const std::string &line, bool error = false)
{
	c->Message(error ? Chat::Red : Chat::White, ("zonestate " + line).c_str());
}

std::string Hex(uint64 v)
{
	return fmt::format("0x{:016x}", v);
}

void Usage(Client *c)
{
	Say(c, "usage: #zonestate size | digest | verify | save <file> | load <file> | diff <a> [b] | npc [id|name|var <name>] "
		"| combat [id|name|var <name>|idle] | pets [target|id|name] | hiremerc <template> | timers "
		"| corpses [npc|player|beacon|aura|encounter] | lua [report|<package>|<encounter>] | addons | crash "
		"| hang [seconds] | hang db [seconds] "
		"| owner [epoch [owner|shadow|held] | hold <seconds>] | effects [above-seq [limit]] | container open|put|take|show|close [slot] "
		"| players [name] | held | move | copy [reset|drop|corrupt|full|disconnect] | qtimer <name> <seconds> [pause] | trade open <a> <b>|accept <name>|cancel <name>|show <name> "
		"| rezoffer <name> <xp> [spell]");
	Say(c, "test servers: pause [ms] [moved] freezes the zone (H5-4b); moved makes the deadline find a higher epoch, so "
		"the pause turns into a hold that never resumes (end it with SIGTERM: the zone ends abandoned, nothing saved)");
	Say(c, "files are in zone_state/ on the server; diff with one file compares it with the zone now; "
		"load <file> effects also applies the hs_zone_effects rows above the file's seq; save <file> full also "
		"carries each player's profile and inventory (player_full)");
}

bool LoadBlob(Client *c, const std::string &name, std::string &bytes, hs::zone_state::Blob &blob)
{
	std::string error;
	if (!hs::zone_state::ReadStateFile(name, bytes, error)) {
		Say(c, error, true);
		return false;
	}
	if (!hs::zone_state::ParseBlob(bytes, blob, error)) {
		Say(c, name + " does not read: " + error, true);
		return false;
	}
	return true;
}

// A fault in game code, on the zone thread: the crash handler (H5-4c) sees a real SIGSEGV with this stack.
[[noreturn]] void CrashOnPurpose()
{
	volatile int *volatile p = nullptr;
	*p = 0x5A5A;
	std::abort(); // not reached
}

// Spins the zone thread in game code without returning to the loop (the watchdog's case, H5-4c). seconds 0: forever.
void SpinOnPurpose(uint32 seconds)
{
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
	volatile uint64 n = 0;
	while (seconds == 0 || std::chrono::steady_clock::now() < until) {
		n = n + 1;
	}
}

} // namespace

void command_zonestate(Client *c, const Seperator *sep)
{
	namespace zs = hs::zone_state;
	const std::string sub = Strings::ToLower(sep->arg[1]);

	if (sub.empty() || sub == "help") {
		Usage(c);
		return;
	}

	if (sub == "size" || sub == "digest") {
		std::string error;
		const std::string bytes = zs::TakeFull(error);
		zs::Blob blob;
		if (bytes.empty() || !zs::ParseBlob(bytes, blob, error)) {
			Say(c, "save failed: " + error, true);
			return;
		}
		const auto sizes = zs::SizeReport(blob);
		if (sub == "digest") {
			Say(c, fmt::format("digest {} records {} seq {}", Hex(blob.header.state_digest), blob.header.record_count,
				blob.header.seq));
			for (const auto &s : sizes) {
				Say(c, fmt::format("section {} records {} digest {}", zs::SectionName(s.section), s.records,
					Hex(s.digest)));
			}
			return;
		}
		Say(c, fmt::format("size {} bytes ({} compressed) records {}", bytes.size(),
			zs::TakeFull(error, true).size(), blob.header.record_count));
		for (const auto &s : sizes) {
			std::string kinds;
			for (const auto &[kind, kb] : s.kinds) {
				kinds += fmt::format(" kind {}: {} x {} bytes;", kind, kb.first, kb.second);
			}
			Say(c, fmt::format("section {} records {} bytes {}{}", zs::SectionName(s.section), s.records, s.bytes,
				kinds));
		}
		return;
	}

	if (sub == "npc") {
		// S5-3: an NPC's uid, state generation and core record (the target, an entity id or name, or every NPC with
		// the entity variable <name>).
		std::string which = sep->arg[2];
		if (Strings::ToLower(which) == "var" && sep->arg[3][0]) {
			which = std::string("var ") + sep->arg[3];
		}
		Mob *t = c->GetTarget();
		std::vector<std::string> lines;
		zs::DescribeNpcs(which, t && t->IsNPC() ? t->CastToNPC() : nullptr, lines);
		for (const auto &l : lines) {
			Say(c, l);
		}
		return;
	}

	if (sub == "combat") {
		// S5-4: an NPC's combat and AI state (as npc picks them): engaged, target, hate list, buffs, a cast.
		std::string which = sep->arg[2];
		if (Strings::ToLower(which) == "var" && sep->arg[3][0]) {
			which = std::string("var ") + sep->arg[3];
		}
		Mob *t = c->GetTarget();
		std::vector<std::string> lines;
		zs::DescribeNpcCombat(which, t && t->IsNPC() ? t->CastToNPC() : nullptr, lines);
		for (const auto &l : lines) {
			Say(c, l);
		}
		return;
	}

	if (sub == "pets") {
		// S5-5: pets, swarm pets, bots, mercs and heal rotations as the zone state carries them.
		std::vector<std::string> lines;
		zs::ZoneAccess::DescribeCompanions(sep->arg[2], c->GetTarget(), lines);
		for (const auto &l : lines) {
			Say(c, l);
		}
		return;
	}

	if (sub == "players") {
		// S5-16: the players as the zone state carries them.
		std::vector<std::string> lines;
		zs::ZoneAccess::DescribePlayers(sep->arg[2], lines);
		for (const auto &l : lines) {
			Say(c, l);
		}
		return;
	}

	if (sub == "qtimer") {
		// S5-17's live test (ZoneState:AllowFaultCommands): a quest timer on the targeted NPC, paused (disabled) when
		// asked, for "a disabled timer stays disabled" across a move (#zonestate timers on the target shows it)
		if (!RuleB(ZoneState, AllowFaultCommands)) {
			Say(c, "#zonestate qtimer needs ZoneState:AllowFaultCommands (test servers)");
			return;
		}
		Mob *t = c->GetTarget();
		if (!t || !t->IsNPC() || sep->argnum < 3 || !Strings::IsNumber(sep->arg[3])) {
			Say(c, "usage: target an NPC, then #zonestate qtimer <name> <seconds> [pause]");
			return;
		}
		const std::string name = sep->arg[2];
		quest_manager.settimer(name, Strings::ToUnsignedInt(sep->arg[3]), t);
		const bool pause = sep->argnum >= 4 && Strings::ToLower(sep->arg[4]) == "pause";
		if (pause) {
			quest_manager.pausetimer(name, t);
		}
		Say(c, fmt::format("qtimer {} on {} ({} s){}", name, t->GetCleanName(), sep->arg[3], pause ? " paused" : ""));
		return;
	}

	if (sub == "copy") {
		// S5-19 (zone-state.md 8): the zone's continuous copy to its backup: counters, bytes per second, zone-thread
		// time per delta. drop, corrupt, full and disconnect are test faults (ZoneState:AllowFaultCommands)
		const std::string what = Strings::ToLower(sep->arg[2] ? sep->arg[2] : "");
		if (what == "drop" || what == "corrupt" || what == "full" || what == "disconnect") {
			if (!RuleB(ZoneState, AllowFaultCommands)) {
				Say(c, "#zonestate copy " + what + " needs ZoneState:AllowFaultCommands (test servers)", true);
				return;
			}
			const auto f = what == "drop" ? hs::zone_copy_z::Fault::DropNext :
				what == "corrupt" ? hs::zone_copy_z::Fault::CorruptNext :
				what == "disconnect" ? hs::zone_copy_z::Fault::Disconnect : hs::zone_copy_z::Fault::Full;
			Say(c, hs::zone_copy_z::Inject(f) ? "copy: " + what + " armed" : "copy: no stream");
			return;
		}
		std::vector<std::string> lines;
		hs::zone_copy_z::Describe(lines, what == "reset");
		for (const auto &l : lines) {
			Say(c, l);
		}
		return;
	}

	if (sub == "move") {
		// S5-17 (zone-state.md 7): this zone's part in a planned move: held source (players gone, messages forwarded)
		// or target (parked references and messages, the world gate, ids cooling)
		std::vector<std::string> lines;
		hs::zone_move_z::Describe(lines);
		for (const auto &l : lines) {
			Say(c, l);
		}
		return;
	}

	if (sub == "held") {
		// S5-16: what the last load holds for players who were not here, and the last arrival's notes.
		std::vector<std::string> lines;
		zs::ZoneAccess::DescribeHeld(lines);
		for (const auto &l : lines) {
			Say(c, l);
		}
		return;
	}

	if (sub == "trade" || sub == "rezoffer") {
		// S5-16 test tools (ZoneState:AllowLoadCommand): a player trade and a rez offer without a second client's
		// clicks or a cleric (playprobe has neither).
		if (!RuleB(ZoneState, AllowLoadCommand)) {
			Say(c, sub + " is refused: the rule ZoneState:AllowLoadCommand is off (test servers only)", true);
			return;
		}
		if (sub == "trade") {
			std::vector<std::string> args;
			for (int i = 2; i < 6 && sep->arg[i][0]; ++i) {
				args.emplace_back(sep->arg[i]);
			}
			Say(c, zs::ZoneAccess::TestTrade(args));
			return;
		}
		if (!sep->arg[2][0] || !sep->IsNumber(3)) {
			Usage(c);
			return;
		}
		const int32 spell_id = sep->IsNumber(4) ? Strings::ToInt(sep->arg[4]) : 1; // only kept: the test never accepts it
		Say(c, zs::ZoneAccess::TestRezOffer(sep->arg[2], Strings::ToInt(sep->arg[3]), spell_id));
		return;
	}

	if (sub == "corpses") {
		// S5-6: the corpses, beacons, auras and encounters as the state carries them.
		std::vector<std::string> lines;
		zs::DescribeShortLived(Strings::ToLower(sep->arg[2]), lines);
		for (const auto &l : lines) {
			Say(c, l);
		}
		return;
	}

	if (sub == "hiremerc") {
		// S5-5 live test: hire a merc of a template with no merchant and no cost (Handle_OP_MercenaryHire's steps).
		// Test servers only, as load.
		if (!RuleB(ZoneState, AllowLoadCommand) || !RuleB(Mercs, AllowMercs)) {
			Say(c, "hiremerc is refused: it needs the rules ZoneState:AllowLoadCommand and Mercs:AllowMercs on", true);
			return;
		}
		const uint32 template_id = sep->IsNumber(2) ? Strings::ToUnsignedInt(sep->arg[2]) : 0;
		MercTemplate *tmpl = template_id ? zone->GetMercTemplate(template_id) : nullptr;
		if (!tmpl) {
			Say(c, fmt::format("hiremerc: no merc template {}", template_id), true);
			return;
		}
		if (c->GetMerc()) {
			Say(c, "hiremerc: you have a merc already", true);
			return;
		}
		const int slot = c->GetFirstFreeMercSlot();
		if (slot < 0) {
			Say(c, "hiremerc: no free merc slot", true);
			return;
		}
		c->SetMercSlot(static_cast<uint8>(slot));
		c->GetMercInfo().MercTimerRemaining = RuleI(Mercs, UpkeepIntervalMS);
		Merc *merc = Merc::LoadMercenary(c, tmpl, 0, false);
		if (!merc) {
			Say(c, "hiremerc: the merc failed to load", true);
			return;
		}
		c->SpawnMerc(merc, true);
		merc->Save();
		c->SendMercPersonalInfo();
		c->SendMercTimer(merc);
		Say(c, fmt::format("hiremerc: {} id {} merc_id {}", merc->GetCleanName(), merc->GetID(),
			merc->GetMercenaryID()));
		return;
	}

	if (sub == "timers") {
		// S5-7: the quest section as it would be saved now: each owner's running and paused quest timers, and the
		// queued signals.
		zs::QuestState q;
		quest_manager.GatherZoneState(q);
		Say(c, fmt::format("timers owners {} signals {} generation {}", q.owners.size(), q.signals.size(),
			quest_manager.GetStateGeneration()));
		for (const auto &[uid, r] : q.owners) {
			Entity *e = entity_list.GetID(r.entity_id);
			const std::string who = r.encounter.empty() ? (e && e->IsMob() ? e->CastToMob()->GetCleanName() : "?")
				: "encounter " + r.encounter;
			for (const auto &t : r.timers) {
				Say(c, fmt::format("timer owner {} uid {} entity {} name {} remaining {} period {} enabled {}", who,
					Hex(uid), r.entity_id, t.name, t.timer.remaining_ms, t.timer.period_ms, t.timer.enabled ? 1 : 0));
			}
			for (const auto &p : r.paused) {
				Say(c, fmt::format("paused owner {} uid {} entity {} name {} remaining {}", who, Hex(uid), r.entity_id,
					p.name, p.remaining_ms));
			}
		}
		for (const auto &sg : q.signals) {
			Say(c, fmt::format("signal npc {} signal {} remaining {}", sg.npc_id, sg.signal_id, sg.timer.remaining_ms));
		}
		return;
	}

	if (sub == "lua") {
		// S5-8: the quest scripts' file-level state as it would be saved now: one line per script with its entries or
		// why it is refused; "lua report" counts the refusals by cause; "lua <package>" lists one script's values.
		zs::LuaState state;
#ifdef LUA_EQEMU
		LuaParser::Instance()->GatherZoneState(state);
#endif
		const std::string which = sep->arg[2];
		if (Strings::ToLower(which) == "report") {
			zs::LuaRefusalReport report;
			for (const auto &[p, r] : state.scripts) {
				report.Add(r);
			}
			for (const auto &l : report.Lines()) {
				Say(c, "lua report " + l);
			}
			for (const auto &[p, r] : state.scripts) {
				for (const auto &x : r.refused) {
					Say(c, fmt::format("lua refused {} {} at {}", p, x.cause, x.where));
				}
			}
			return;
		}
		Say(c, fmt::format("lua scripts {}", state.scripts.size()));
		for (const auto &[p, r] : state.scripts) {
			if (!which.empty() && which != p) {
				continue;
			}
			if (!r.refused.empty()) {
				Say(c, fmt::format("lua script {} refused {} first {} at {}", p, r.refused.size(), r.refused.front().cause,
					r.refused.front().where));
				continue;
			}
			Say(c, fmt::format("lua script {} entries {} checksum {}", p, r.entries.size(), Hex(r.checksum)));
			if (which.empty()) {
				continue;
			}
			const auto text = zs::DescribeLuaEntries(r);
			for (size_t i = 0; i < r.entries.size(); ++i) {
				const auto &e = r.entries[i];
				Say(c, fmt::format("lua {} {}{}{} = {}", e.kind == zs::LuaEntryKind::kGlobal ? "global" : "upvalue",
					e.function, e.function.empty() ? "" : "^", e.name, text[i]));
			}
		}
		// S5-9: the loaded encounters and their registrations ("lua <encounter>" lists them one by one).
		Say(c, fmt::format("lua encounters {}", state.encounters.size()));
		for (const auto &[n, r] : state.encounters) {
			if (!which.empty() && which != n && which != zs::LuaEncounterPackage(n)) {
				continue;
			}
			if (!r.refused.empty()) {
				Say(c, fmt::format("lua encounter {} refused {} first {} at {}", n, r.refused.size(),
					r.refused.front().cause, r.refused.front().where));
				continue;
			}
			Say(c, fmt::format("lua encounter {} registrations {} checksum {}", n, r.registrations.size(),
				Hex(r.checksum)));
			if (which.empty()) {
				continue;
			}
			for (const auto &g : r.registrations) {
				Say(c, fmt::format("lua registration {} {} event {} {}", n, g.target, g.event,
					zs::DescribeLuaValue(g.function)));
			}
		}
		return;
	}

	if (sub == "addons") {
		// S5-9: the server add-ons as a save would write them now (section 20).
		zs::AddonState state;
#ifdef LUA_EQEMU
		if (auto *host = hs::ZoneAddons()) {
			host->GatherZoneState(state, hs::AddonHost::NowMs());
		}
#endif
		Say(c, fmt::format("addons {}", state.addons.size()));
		for (const auto &[n, r] : state.addons) {
			Say(c, fmt::format("addon {} version {} state {} timers {} errors {}{}", n,
				r.version.empty() ? "-" : r.version,
				r.state_refused.empty() ? fmt::format("{}b", r.state.size()) : "refused: " + r.state_refused,
				r.timers.size(), r.errors, r.disabled ? " disabled: " + r.disabled_why : std::string()));
			for (const auto &t : r.timers) {
				Say(c, fmt::format("addon {} timer {} remaining {} interval {} repeat {}", n, t.name, t.remaining_ms,
					t.interval_ms, t.repeat ? 1 : 0));
			}
		}
		return;
	}

	if (sub == "verify") {
		std::vector<std::string> lines;
		const bool ok = zs::Verify(lines, RuleB(ZoneState, AllowLoadCommand));
		for (const auto &l : lines) {
			Say(c, "verify: " + l, !ok);
		}
		Say(c, ok ? "verify passed" : "verify FAILED", !ok);
		return;
	}

	if (sub == "save") {
		const std::string name = sep->arg[2];
		if (name.empty()) {
			Usage(c);
			return;
		}
		std::string error;
		const bool full = Strings::ToLower(sep->arg[3]) == "full";
		const std::string bytes = zs::TakeFull(error, true, full);
		if (bytes.empty()) {
			Say(c, "save failed: " + error, true);
			return;
		}
		if (!zs::WriteStateFile(name, bytes, error)) {
			Say(c, "save failed: " + error, true);
			return;
		}
		zs::Header h;
		zs::PeekHeader(bytes, h, error);
		Say(c, fmt::format("saved {} ({} bytes) digest {} records {} seq {}", zs::StateFilePath(name), bytes.size(),
			Hex(h.state_digest), h.record_count, h.seq));
		return;
	}

	if (sub == "load") {
		if (!RuleB(ZoneState, AllowLoadCommand)) {
			Say(c, "load is refused: the rule ZoneState:AllowLoadCommand is off (test servers only)", true);
			return;
		}
		const std::string name = sep->arg[2];
		if (name.empty()) {
			Usage(c);
			return;
		}
		std::string bytes;
		std::string error;
		if (!zs::ReadStateFile(name, bytes, error)) {
			Say(c, error, true);
			return;
		}
		std::vector<std::string> lines;
		const bool equal = zs::LoadInPlace(bytes, lines);
		for (const auto &l : lines) {
			Say(c, "load: " + l);
		}
		Say(c, equal ? "load done: every section equals the file" : "load done: some sections differ from the file");
		// S5-12: "load <file> effects" then applies the zone effects written after the file (as a takeover does)
		if (Strings::ToLower(sep->arg[3]) == "effects") {
			zs::Header h;
			std::string why;
			if (!zs::PeekHeader(bytes, h, why)) {
				Say(c, "effects: the file's header does not read: " + why, true);
				return;
			}
			std::vector<std::string> notes;
			const bool ok = hs::effects::Restore(h.seq, true, notes);
			for (const auto &l : notes) {
				Say(c, "load: " + l, !ok);
			}
			Say(c, fmt::format("load effects {} above seq {}", ok ? "applied" : "FAILED", h.seq), !ok);
		}
		return;
	}

	if (sub == "diff") {
		const std::string a = sep->arg[2];
		const std::string b = sep->arg[3];
		if (a.empty()) {
			Usage(c);
			return;
		}
		std::string bytes_a;
		std::string bytes_b;
		zs::Blob blob_a;
		zs::Blob blob_b;
		if (!LoadBlob(c, a, bytes_a, blob_a)) {
			return;
		}
		if (b.empty()) {
			std::string error;
			bytes_b = zs::TakeFull(error);
			if (bytes_b.empty() || !zs::ParseBlob(bytes_b, blob_b, error)) {
				Say(c, "save failed: " + error, true);
				return;
			}
		} else if (!LoadBlob(c, b, bytes_b, blob_b)) {
			return;
		}
		const auto lines = zs::DiffBlobs(blob_a, blob_b, 40);
		Say(c, fmt::format("diff {} -> {}: {} digest {} -> {}", a, b.empty() ? "now" : b,
			lines.empty() ? "equal" : "differs", Hex(blob_a.header.state_digest), Hex(blob_b.header.state_digest)));
		for (const auto &l : lines) {
			Say(c, "diff: " + l);
		}
		return;
	}

	// S5-14: "owner" shows world's last word on this zone's routing; "owner <epoch> [role]" sends world a zone.owner
	// claim by hand, a test-server tool until S5-13 takes real epochs (ZoneState:AllowFaultCommands)
	// S5-13: the line starts with this zone's own epoch and lease (hs_zone_owner); "owner hold <seconds>" stops this
	// zone's lease renewals for a while (a test's fault: the lease expires as if the DB did not answer)
	if (sub == "owner") {
		if (Strings::ToLower(sep->arg[2]) == "hold") {
			if (!RuleB(ZoneState, AllowFaultCommands)) {
				Say(c, "owner hold is refused: the rule ZoneState:AllowFaultCommands is off (test servers only)", true);
				return;
			}
			const uint32 seconds = sep->IsNumber(3) ? std::clamp<uint32>(Strings::ToUnsignedInt(sep->arg[3]), 1, 600) : 10;
			LogInfo("zonestate owner hold by [{}]: [{}] s", c->GetCleanName(), seconds);
			if (!ZoneOwner::HoldRenewals(seconds)) {
				Say(c, "owner hold: this zone holds no epoch", true);
				return;
			}
			Say(c, fmt::format("owner hold: no lease renewal for {} s; the lease expires after ZoneState:OwnerLeaseMS "
				"({} ms): the zone stops at Hailstorm:UnitMode 2 or more, else logs 'would stop'", seconds,
				RuleI(ZoneState, OwnerLeaseMS)));
			return;
		}
		if (!sep->IsNumber(2)) {
			const auto &status = worldserver.RoutingStatus();
			Say(c, fmt::format("owner: lease: {}", ZoneOwner::Describe()));
			Say(c, fmt::format("owner: zone server {}: {}", worldserver.ZoneServerId(),
				status.empty() ? std::string("no answer from world yet") : status));
			return;
		}
		if (!RuleB(ZoneState, AllowFaultCommands)) {
			Say(c, "owner is refused: the rule ZoneState:AllowFaultCommands is off (test servers only)", true);
			return;
		}
		hs::zone_routing::Role role = hs::zone_routing::Role::Owner;
		const std::string role_name = Strings::ToLower(sep->arg[3]);
		if (!role_name.empty() && !hs::zone_routing::ParseRole(role_name, role)) {
			Usage(c);
			return;
		}
		const uint64 epoch = Strings::ToUnsignedBigInt(sep->arg[2]);
		LogInfo("zonestate owner by [{}]: epoch [{}] as [{}]", c->GetCleanName(), epoch, hs::zone_routing::RoleName(role));
		if (!worldserver.SendZoneOwner(epoch, role)) {
			Say(c, "owner: not sent (no zone loaded)", true);
			return;
		}
		Say(c, fmt::format("owner: sent epoch {} as {}; #zonestate owner shows world's answer", epoch,
			hs::zone_routing::RoleName(role)));
		return;
	}

	// S5-12: the zone's hs_zone_effects rows (and its pid, for a test's kill -9)
	if (sub == "effects") {
		const uint64 above = sep->IsNumber(2) ? Strings::ToUnsignedBigInt(sep->arg[2]) : 0;
		const uint32 limit = sep->IsNumber(3) ? Strings::ToUnsignedInt(sep->arg[3]) : 20;
		std::vector<std::string> lines;
		hs::effects::Describe(above, limit, lines);
		for (const auto &l : lines) {
			Say(c, l);
		}
		return;
	}

	// S5-12 test tool (ZoneState:AllowLoadCommand): a world container moved through the client's own move path
	// (Client::SwapItem), for the live test of a move across a kill -9 when the probe has no container verb
	if (sub == "container") {
		if (!RuleB(ZoneState, AllowLoadCommand)) {
			Say(c, "container is refused: the rule ZoneState:AllowLoadCommand is off (test servers only)", true);
			return;
		}
		const std::string what = Strings::ToLower(sep->arg[2]);
		const uint32      slot = sep->IsNumber(3) ? Strings::ToUnsignedInt(sep->arg[3]) : 0;
		if (what == "open") {
			Object *best = nullptr;
			float   best_d = 0.0f;
			for (const auto &[id, o] : entity_list.GetObjectList()) {
				// a world container: a tradeskill object from the object table (not a dropped item, a ground spawn or a
				// static one)
				if (!o || o->GetType() < ObjectTypes::ToolBox || o->GetType() == ObjectTypes::StaticUnlocked ||
					!o->GetDBID() || o->IsGroundSpawn()) {
					continue;
				}
				const float dx = o->GetX() - c->GetX(), dy = o->GetY() - c->GetY(), dz = o->GetZ() - c->GetZ();
				const float d  = dx * dx + dy * dy + dz * dz;
				if (!best || d < best_d) {
					best   = o;
					best_d = d;
				}
			}
			if (!best || best_d > 40.0f * 40.0f) {
				Say(c, "container: no world container within 40 units", true);
				return;
			}
			ClickObject_Struct click{};
			click.drop_id   = best->GetID();
			click.player_id = c->GetID();
			best->HandleClick(c, &click);
			Say(c, fmt::format("container open: object {} (entity {}) {}", best->GetDBID(), best->GetID(),
				c->GetTradeskillObject() == best ? "opened" : "not opened (someone else uses it?)"),
				c->GetTradeskillObject() != best);
			return;
		}
		Object *o = c->GetTradeskillObject();
		if (!o) {
			Say(c, "container: none open (#zonestate container open)", true);
			return;
		}
		if (what == "put" || what == "take") {
			if (slot > EQ::invslot::WORLD_END - EQ::invslot::WORLD_BEGIN) {
				Usage(c);
				return;
			}
			const EQ::ItemInstance *cur = c->GetInv().GetItem(EQ::invslot::slotCursor);
			if (what == "put" && !cur) {
				Say(c, "container put: nothing on the cursor", true);
				return;
			}
			if (what == "take" && (cur || !o->GetItem(slot))) {
				Say(c, cur ? "container take: the cursor is not empty" : "container take: that slot is empty", true);
				return;
			}
			MoveItem_Struct mi{};
			mi.from_slot       = what == "put" ? EQ::invslot::slotCursor : EQ::invslot::WORLD_BEGIN + slot;
			mi.to_slot         = what == "put" ? EQ::invslot::WORLD_BEGIN + slot : EQ::invslot::slotCursor;
			const EQ::ItemInstance *moving = what == "put" ? cur : o->GetItem(slot);
			mi.number_in_stack = moving && moving->IsStackable() ? moving->GetCharges() : 0;
			const uint32 item  = moving ? moving->GetID() : 0;
			const bool ok      = c->SwapItem(&mi);
			Say(c, fmt::format("container {} {}: item {} slot {} of object {}", what, ok ? "done" : "FAILED", item,
				slot, o->GetDBID()), !ok);
			return;
		}
		// slice WC: closes it as the client's close does (Object::Close: what is left goes back to the inventory and
		// the emptied container is written back)
		if (what == "close") {
			const uint32 id = o->GetDBID();
			o->Close();
			Say(c, fmt::format("container close done: object {} {}", id,
				c->GetTradeskillObject() ? "still open (FAILED)" : "closed"), c->GetTradeskillObject() != nullptr);
			return;
		}
		if (what == "show") {
			int n = 0;
			for (uint8 i = 0; i <= EQ::invslot::WORLD_END - EQ::invslot::WORLD_BEGIN; ++i) {
				if (const auto *inst = o->GetItem(i)) {
					Say(c, fmt::format("container {} slot {} item {} charges {}", o->GetDBID(), i, inst->GetID(),
						inst->GetCharges()));
					++n;
				}
			}
			Say(c, fmt::format("container {} holds {} item(s); user {} last user {}", o->GetDBID(), n, o->GetUserId(),
				o->GetLastUserId()));
			return;
		}
		Usage(c);
		return;
	}

	// H5-4b (zone-hosts.md 4.3): freeze this zone at its next tick boundary for <ms> (default 5000). Nothing reads a
	// packet while it is frozen, so it ends at its deadline: the owner is still this zone, so it resumes and the GM gets
	// "zonestate pause: PASS|FAIL (...)": no game tick ran, the zone clock did not move, a 1 s Timer started at the
	// freeze still has nearly 1 s left, the GM's and the target's HP did not change while frozen. "moved": the owner
	// check at the deadline finds a higher epoch (a lost commit message), so the pause becomes a hold.
	if (sub == "pause") {
		if (!RuleB(ZoneState, AllowFaultCommands)) {
			Say(c, "pause is refused: the rule ZoneState:AllowFaultCommands is off (test servers only)", true);
			return;
		}
		auto *self = hs::zone_thread::Self();
		if (!self) {
			Say(c, "pause: this zone does not run on a zone thread", true);
			return;
		}
		const uint32 ms    = sep->IsNumber(2) ? std::clamp<uint32>(Strings::ToUnsignedInt(sep->arg[2]), 50, 60000) : 5000;
		const bool   moved = Strings::ToLower(sep->arg[3]) == "moved" || Strings::ToLower(sep->arg[2]) == "moved";

		struct Probe {
			uint32  char_id   = 0;
			uint16  target_id = 0;
			bool    frozen    = false; // the snapshot below ran (at the freeze)
			uint64  ticks     = 0;
			uint32  clock     = 0;
			int64   hp        = 0;
			int64   target_hp = 0;
			Timer   timer{1000};
		};
		auto probe       = std::make_shared<Probe>();
		probe->char_id   = c->CharacterID();
		probe->target_id = c->GetTarget() ? c->GetTarget()->GetID() : 0;

		if (moved) {
			const uint64 own = self->Epoch();
			self->SetOwnerCheck([own](uint64_t &owner) {
				owner = own + 1; // a test epoch take: another host owns the zone now
				return true;
			});
		}
		// At the resume (before any game logic): the HP and the tick count. One tick boundary later (after the next
		// tick's clock, so a clock that counted the pause would show it), the clock and the Timer.
		self->SetResumeHook([probe, ms](hs::zone_thread::ResumeReason reason, uint64_t frozen_ms) {
			auto *zt = hs::zone_thread::Self();
			zt->SetResumeHook({});
			if (!probe->frozen) {
				return;
			}
			Client      *gm        = entity_list.GetClientByCharID(probe->char_id);
			Mob         *t         = probe->target_id ? entity_list.GetMob(probe->target_id) : nullptr;
			const uint64 ticks     = zt->GameTicks() - probe->ticks;
			const int64  hp        = gm ? gm->GetHP() : 0;
			const int64  target_hp = t ? t->GetHP() : 0;
			const std::string why  = hs::zone_thread::ResumeReasonName(reason);
			zt->Exec([probe, ms, ticks, hp, target_hp, why, frozen_ms]() {
				Client      *gm    = entity_list.GetClientByCharID(probe->char_id);
				const uint32 clock = Timer::GetCurrentTime() - probe->clock;
				const uint32 left  = probe->timer.GetRemainingTime();
				const bool   pass  = ticks == 0 && clock < 200 && left > 800 && hp == probe->hp &&
					target_hp == probe->target_hp && frozen_ms + 50 >= ms;
				if (gm) {
					Say(gm, fmt::format(
						"pause: {} (resumed by {} after {} ms frozen; game ticks while frozen {}; zone clock +{} ms one "
						"tick after; 1 s timer {} ms left; hp {} -> {}; target hp {} -> {})",
						pass ? "PASS" : "FAIL", why, frozen_ms, ticks, clock, left, probe->hp, hp, probe->target_hp,
						target_hp
					), !pass);
				}
				return std::string(pass ? "PASS" : "FAIL");
			});
		});
		if (!self->Post(hs::zone_thread::Command::MakePause(ms))) {
			Say(c, "pause: the zone's inbox refused it (busy)", true);
			return;
		}
		// runs in the same boundary, right after the pause took the zone: the state at the freeze
		self->Exec([probe]() {
			Client *gm = entity_list.GetClientByCharID(probe->char_id);
			Mob    *t  = probe->target_id ? entity_list.GetMob(probe->target_id) : nullptr;
			probe->frozen    = hs::zone_thread::Frozen();
			probe->ticks     = hs::zone_thread::Self()->GameTicks();
			probe->clock     = Timer::GetCurrentTime();
			probe->hp        = gm ? gm->GetHP() : 0;
			probe->target_hp = t ? t->GetHP() : 0;
			probe->timer.Start(1000);
			return std::string("snapshot");
		});
		LogInfo("zonestate pause by [{}]: [{}] ms{}", c->GetCleanName(), ms, moved ? " (moved: the deadline holds)" : "");
		Say(c, fmt::format("pause: freezing the zone for {} ms at the next tick boundary{}", ms,
			moved ? "; at the deadline it finds a higher epoch and holds (never resumes)" : ""));
		return;
	}

	if (sub == "crash" || sub == "hang") {
		if (!RuleB(ZoneState, AllowFaultCommands)) {
			Say(c, sub + " is refused: the rule ZoneState:AllowFaultCommands is off (test servers only)", true);
			return;
		}
		if (sub == "crash") {
			LogInfo("zonestate crash by [{}]: crashing the zone thread on purpose", c->GetCleanName());
			Say(c, "crashing the zone on purpose");
			CrashOnPurpose();
		}
		if (Strings::ToLower(sep->arg[2]) == "db") {
			// a stall in a DB call (zone-hosts.md H5-4c's live test): the watchdog reports zone.db_stall and does not
			// abort at stuck_abort_seconds (it would at stuck_db_abort_seconds, 300)
			const uint32 db_seconds = sep->IsNumber(3) ? Strings::ToUnsignedInt(sep->arg[3]) : 75;
			LogInfo("zonestate hang db by [{}]: a DB call of {} s on the zone thread", c->GetCleanName(), db_seconds);
			Say(c, fmt::format("waiting {} s in a DB call on the zone thread", db_seconds));
			// sleeps of at most 5 s, under any read timeout (10 s with Hailstorm:UnitMode 1 or more), all inside one
			// `db` phase: the stall is the whole call, as a slow statement would be
			const auto  started = std::chrono::steady_clock::now();
			const auto  until   = started + std::chrono::seconds(db_seconds);
			std::string error;
			{
				hs::watchdog::PhaseScope db_phase(hs::watchdog::TickPhase::Db);
				while (error.empty()) {
					const int64_t left = std::chrono::duration_cast<std::chrono::milliseconds>(
						until - std::chrono::steady_clock::now()).count();
					if (left <= 0) {
						break;
					}
					auto r = database.QueryDatabase(fmt::format("SELECT SLEEP({:.3f})",
						std::min<int64_t>(left, 5000) / 1000.0));
					if (!r.Success()) {
						error = r.ErrorMessage();
					}
				}
			}
			const auto took = std::chrono::duration_cast<std::chrono::seconds>(
				std::chrono::steady_clock::now() - started).count();
			// logged too: a client's link does not live through a 75 s stall of its zone thread (nothing acknowledges
			// its packets), so h5_4c.sh reads the end from the zone log
			LogInfo("zonestate hang db over after {} s ({})", took, error.empty() ? "ok" : error);
			Say(c, fmt::format("hang db over after {} s ({})", took, error.empty() ? "ok" : error));
			return;
		}
		const uint32 seconds = sep->IsNumber(2) ? Strings::ToUnsignedInt(sep->arg[2]) : 0;
		LogInfo("zonestate hang by [{}]: spinning the zone thread {}", c->GetCleanName(),
			seconds ? fmt::format("for {} s", seconds) : std::string("until it is killed"));
		Say(c, seconds ? fmt::format("spinning the zone thread for {} s", seconds) :
			std::string("spinning the zone thread until it is killed"));
		SpinOnPurpose(seconds);
		Say(c, "hang over");
		return;
	}

	Usage(c);
}
