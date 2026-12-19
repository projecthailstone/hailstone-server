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
#include "world/world_content_feed.h"

#include "common/content_acks.h"
#include "common/content_apply.h"
#include "common/content_build.h"
#include "common/content_domains.h"
#include "common/content_export.h"
#include "common/content_feed.h"
#include "common/content_git.h"
#include "common/content_registry.h"
#include "common/eqemu_config.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone/client_policy_store.h"
#include "common/path_manager.h"
#include "common/quest_data_domain.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "common/skill_caps.h"
#include "common/strings.h"
#include "common/timer.h"
#include "common/zone_store.h"
#include "world/clientlist.h"
#include "world/cliententry.h"
#include "world/worlddb.h"
#include "world/zonelist.h"
#include "world/zoneserver.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <cstring>
#include <memory>
#include <set>
#include <vector>

namespace WorldContentFeed {

namespace {

// Which content version each zone server plays by (content-registry.md 8.2, slice R3c), and the GMs waiting for the
// zones' answer to their apply.
hs::content::ZoneAcks g_acks;
struct AckReport {
	std::string gm;
	uint64      set      = 0;
	uint32      version  = 0;
	uint64      deadline = 0; // ms
};
std::vector<AckReport> g_reports;
uint64                 g_acks_checked = 0; // ms

// How the registry version world serves came to be ("segments reused", ...), for #content status; and the boot's
// verdict (Boot).
std::string g_registry_note;
std::string g_registry_problem; // the last apply's segments that could not be published (the note's version plays on)
bool        g_registry_ready = false;
std::string g_registry_error = "the boot apply did not run";

uint64 AckMs()
{
	return static_cast<uint64>(std::max(1, RuleI(Content, ZoneAckSeconds))) * 1000;
}

// The segments world plays by (what VersionPacket names).
hs::content::RegistryMark RegistryNow()
{
	hs::content::RegistryMark m;
	if (const auto reg = hs::content::Registry::Instance().Current(); reg && reg->BuildHash() != 0) {
		m.set     = reg->SetId();
		m.version = reg->Number();
		m.build   = reg->BuildHash();
	}
	return m;
}

std::vector<uint32> ZoneIds()
{
	std::vector<uint32> ids;
	for (const auto& z : ZSList::Instance()->getZoneServerList()) {
		ids.push_back(z->GetID());
	}
	return ids;
}

std::string ZoneLabel(uint32 id)
{
	auto z = ZSList::Instance()->FindByID(id);
	if (!z) {
		return fmt::format("zone server {}", id);
	}
	const std::string name = z->GetZoneName() ? z->GetZoneName() : "";
	return name.empty() ? fmt::format("zone server {} (no zone)", id) : fmt::format("{} (zone server {})", name, id);
}

// ServerOP_HailstoneContentVersion for the current state: domains changed, and the spell ids to read again.
std::unique_ptr<ServerPacket> VersionPacket(uint32 domains, std::vector<uint32> spells, bool all_spells)
{
	const auto& feed = hs::content::Feed::Instance();

	if (!(domains & hs::content::DomainBit(HAILSTONE_CONTENT_DOMAIN_SPELLS))) {
		spells.clear();
		all_spells = false;
	}
	if (spells.size() > HAILSTONE_CONTENT_MAX_SPELLS_SENT) {
		all_spells = true;
	}
	if (all_spells) {
		spells.clear();
	}

	auto pack = std::make_unique<ServerPacket>(
		ServerOP_HailstoneContentVersion,
		static_cast<uint32>(sizeof(ServerHailstoneContentVersion_Struct) + spells.size() * sizeof(uint32))
	);
	auto s = reinterpret_cast<ServerHailstoneContentVersion_Struct *>(pack->pBuffer);
	s->set_id      = feed.SetId();
	s->version     = feed.Version();
	s->feed_on     = On() ? 1 : 0;
	s->domains     = domains;
	// the segments world plays by: the zones prepare them and swap at their next tick boundary
	const auto reg      = RegistryNow();
	s->registry_set     = reg.set;
	s->registry_version = reg.version;
	s->build_hash       = reg.build;
	s->spell_count = all_spells ? HAILSTONE_CONTENT_ALL_SPELLS : static_cast<uint32>(spells.size());
	if (!spells.empty()) {
		memcpy(s->spell_ids, spells.data(), spells.size() * sizeof(uint32));
	}
	return pack;
}

// changes is what an apply changed, or null.
std::unique_ptr<ServerPacket> VersionPacket(const hs::content::Changes *changes)
{
	if (!changes) {
		return VersionPacket(0, {}, false);
	}
	return VersionPacket(changes->domains, changes->SpellIds(), false);
}

// The item build rules world read at boot (content-registry.md 7.4): every apply builds items under them, and their
// build hash names the segments.
hs::content::ItemBuildRules g_item_rules;
bool                        g_item_rules_set = false;

// The content export after each apply and adopt (content-registry.md 8.1 and 12, slice R8; Content:AutoExport): set
// on the main thread when the worker is made, read only by the worker afterwards.
std::string g_export_dir;
std::string g_quests_dir;

// On the apply worker, after the result is posted: the history of the version(s) now served into the export folder,
// then a git commit when the folder is a repository of its own. Never undoes the apply; a failure is logged.
void ExportAfter(hs::content::ApplyStore& store, const hs::content::AfterApply& after)
{
	std::error_code ec;
	if (g_export_dir.empty() || !std::filesystem::is_directory(g_export_dir, ec)) {
		return; // said once at boot
	}
	if (hs::content::InQuestsRepository(g_export_dir, g_quests_dir)) {
		LogWarning(
			"Content export: [{}] is in the quests repository, not exported (it must be a git repository of its own)",
			g_export_dir
		);
		return;
	}
	hs::content::SqlHistorySource    source(store.Db());
	hs::content::HistoryExportResult r;
	std::string                      error;
	if (!hs::content::ExportHistory(source, g_export_dir, after.set_id, after.version, r, error)) {
		LogError("Content export of version [{}] to [{}] failed (the {} stands): {}", after.version, g_export_dir,
			hs::content::ApplyKindName(after.kind), error);
		return;
	}
	if (!r.done) {
		LogInfo("Content export to [{}]: {}", g_export_dir, r.note);
		return;
	}
	if (!r.already) {
		LogInfo(
			"Content export: version [{}] to [{}]{}: [{}] written, [{}] removed",
			after.version,
			g_export_dir,
			r.full ? " (every key, from history)" : "",
			r.counts.added + r.counts.changed,
			r.counts.removed
		);
	}
	if (!std::filesystem::exists(std::filesystem::path(g_export_dir) / ".git", ec)) {
		return;
	}
	// already at the version too: the whole folder is staged, so what a failed commit left is committed now (and
	// nothing is when the tree is clean)
	hs::content::GitCommitResult git;
	if (!hs::content::GitCommit(g_export_dir, hs::content::ExportCommitMessage(after.version, r.versions), git, error)) {
		LogError("Content export: git commit in [{}] failed (the files are written): {}", g_export_dir, error);
		return;
	}
	if (git.committed) {
		LogInfo("Content export: committed version [{}] in [{}]", after.version, g_export_dir);
	}
}

// The apply worker's own connection to the content database, then the worker. Declared in this order so the
// worker (whose store refers to the connection) goes first at exit.
std::unique_ptr<Database>              g_apply_db;
std::unique_ptr<hs::content::Applier>  g_applier;
bool                                   g_own_connection = false;

hs::content::Applier& GetApplier()
{
	if (g_applier) {
		return *g_applier;
	}

	// the same database content_db reads (world_boot.cpp), on a connection of its own: an apply holds the publish
	// lock and a long snapshot on it, and the worker must never share a MYSQL handle with the main thread
	const auto c  = EQEmuConfig::get();
	auto       db = std::make_unique<Database>();
	const bool own_host = !c->ContentDbHost.empty();
	g_own_connection = db->Connect(
		own_host ? c->ContentDbHost : c->DatabaseHost,
		own_host ? c->ContentDbUsername : c->DatabaseUsername,
		own_host ? c->ContentDbPassword : c->DatabasePassword,
		own_host ? c->ContentDbName : c->DatabaseDB,
		own_host ? c->ContentDbPort : c->DatabasePort,
		"content-apply"
	);
	if (g_own_connection) {
		g_apply_db = std::move(db);
		g_applier  = std::make_unique<hs::content::Applier>(std::make_unique<hs::content::SqlApplyStore>(*g_apply_db));
	}
	else {
		LogError("Content apply: no connection of its own to the content database; applies run on the main thread");
		g_applier = std::make_unique<hs::content::Applier>(std::make_unique<hs::content::SqlApplyStore>(content_db));
	}
	{
		const auto quests = PathManager::Instance()->GetQuestPaths();
		g_quests_dir      = quests.empty() ? std::string("quests") : quests.front();
		g_export_dir      = hs::content::ExportDirOf(c->ContentExportDir, g_quests_dir);
		g_applier->SetAfter(ExportAfter);
		std::error_code ec;
		if (!RuleB(Content, AutoExport)) {
			LogInfo("Content export: off (Content:AutoExport)");
		}
		else if (!std::filesystem::is_directory(g_export_dir, ec)) {
			LogInfo("Content export: [{}] does not exist, nothing is exported until it does (world content:export makes it)", g_export_dir);
		}
		else if (hs::content::InQuestsRepository(g_export_dir, g_quests_dir)) {
			LogWarning("Content export: [{}] is in the quests repository: nothing is exported there (hailstorm.json content.export_dir)", g_export_dir);
		}
		else {
			LogInfo(
				"Content export: after each apply into [{}]{}", g_export_dir,
				std::filesystem::exists(std::filesystem::path(g_export_dir) / ".git", ec) ? ", committed to its git repository" : " (not a git repository: not committed)"
			);
		}
	}
	// test servers only (hailstorm.json testing.content_apply_hold_ms): every apply on the worker waits, holding the
	// publish lock, so login_during_apply.sh can log in while one runs. Only the worker holds: without a connection of
	// its own world runs every apply inline (Start starts no worker), so the key does nothing and the log says so.
	// Logged as Info, which LoadLogDatabaseSettings forces to the file and the console in every log configuration.
	if (c->TestContentApplyHoldMs > 0) {
		if (g_own_connection) {
			g_applier->SetTestHold(std::chrono::milliseconds{c->TestContentApplyHoldMs});
			LogInfo(
				"Content apply: TEST HOLD of [{}] ms on every apply (hailstorm.json testing.content_apply_hold_ms); "
				"every apply holds the publish lock that much longer: remove the key on a live server",
				g_applier->TestHold().count()
			);
		}
		else {
			LogInfo(
				"Content apply: hailstorm.json testing.content_apply_hold_ms [{}] has NO EFFECT: applies run on the "
				"main thread (no connection of its own to the content database)",
				c->TestContentApplyHoldMs
			);
		}
	}
	return *g_applier;
}

VersionListener g_version_listener;

hs::content::ApplyInput Input(hs::content::ApplyKind kind, const std::string& who, const std::string& note)
{
	const auto& feed = hs::content::Feed::Instance();

	hs::content::ApplyInput in;
	in.kind           = kind;
	in.who            = who;
	in.note           = note;
	in.feed_loaded    = feed.Loaded();
	in.served_set     = feed.SetId();
	in.served_version = feed.Version();
	in.rules           = g_item_rules;
	in.registry_root   = hs::content::Registry::Instance().Root();
	in.registry_served = hs::content::Registry::Instance().Current();
	in.compact_percent = static_cast<uint32>(std::clamp(RuleI(Content, RegistryCompactPercent), 0, 1000));
	in.segment_keep_minutes = static_cast<uint32>(std::max(0, RuleI(Content, SegmentKeepMinutes)));
	in.history_days         = static_cast<uint32>(std::max(0, RuleI(Content, HistoryDays)));
	in.export_after         = RuleB(Content, AutoExport);
	// on the worker: Current() pins the version the main loop serves
	in.served_item = [](uint32 id, EQ::ItemData& out) {
		const auto version = hs::content::Registry::Instance().Current();
		const auto item    = version ? version->Item(id) : nullptr;
		if (!item) {
			return false;
		}
		out = *item;
		return true;
	};
	return in;
}

// Who moved the feed, for the feed.version event.
std::string MovedBy(const hs::content::ApplyOutput& out)
{
	if (out.kind == hs::content::ApplyKind::Boot) {
		return "boot";
	}
	const auto& source = out.audit.actor.source;
	if (out.kind == hs::content::ApplyKind::Adopt || source == "web" || source == "cli" || source == "cli-local") {
		return "control";
	}
	return "gm";
}

// The registry's segments an apply (or the boot, or an adopt) picked: world swaps its own version to them (world
// reads items at character select), and the zones follow when they get the version message.
void TakeRegistry(const hs::content::RegistryOutcome& r, bool at_boot, bool apply_ok, const std::string& apply_error)
{
	if (!r.kept) {
		return;
	}
	if (!r.ready) {
		LogError("Content registry: not ready: {}", r.note);
		if (at_boot) {
			g_registry_ready = false;
			g_registry_error = apply_ok
				? fmt::format("{}. Fix the cause (see above) and start again.", r.note)
				: fmt::format(
					"{}, and the tables hold changes that fail validation: {}. Fix the tables (or restore the segment "
					"folder) and start again.",
					r.note,
					apply_error
				);
		}
		else {
			g_registry_problem = r.note; // replaced by the next apply's, cleared by a ready one
		}
		return;
	}

	auto&      reg     = hs::content::Registry::Instance();
	const auto current = reg.Current();
	if (!current || current->SetId() != r.set_id || current->Number() != r.version ||
		current->BuildHash() != r.build_hash) {
		std::string error;
		if (!reg.Prepare(r.set_id, r.version, r.build_hash, error)) {
			LogError("Content registry: the segments of version [{}] cannot be mapped: {}", r.version, error);
			if (at_boot) {
				g_registry_ready = false;
				g_registry_error = fmt::format("the segments of version {} cannot be mapped: {}", r.version, error);
			}
			return;
		}
		reg.SwapPrepared();
	}
	g_registry_ready   = true;
	g_registry_note    = r.note;
	g_registry_problem.clear();
	const auto& v    = hs::content::Now();
	LogInfo(
		"Content registry: set [{}] version [{}] build [{}]: {}; [{}] spell ids, items up to id [{}], [{}] old files removed",
		hs::content::Hex16(r.set_id),
		r.version,
		hs::content::Hex16(r.build_hash),
		r.note,
		Strings::Commify(v.SpellCount()),
		Strings::Commify(v.ItemMaxId()),
		r.pruned
	);
	if (r.stale) {
		LogWarning(
			"Content registry: content version [{}] needs an apply: item or spell rows were edited after it was "
			"published, and the registry stays on version [{}] until they are applied",
			hs::content::Feed::Instance().Version(),
			r.version
		);
	}
}

// What an apply's result does on the main thread: the feed takes it, world reloads its own copies of what changed
// and tells every zone. Returns the result line; `info`, when given, gets ok and changed.
std::string TakeResult(hs::content::ApplyOutput&& out, bool at_boot, Result* info)
{
	auto& feed = hs::content::Feed::Instance();

	const bool   was_on      = On();
	const uint64 was_set     = feed.SetId();
	const uint32 was_version = feed.Version();

	const char* what = hs::content::ApplyKindName(out.kind);
	for (const auto& p : out.problems) {
		LogError("Content {} refused: {}", what, p); // all of them: the GM's answer holds only the first
	}
	for (const auto& w : out.warnings) {
		LogWarning("Content {}: {}", what, w);
	}
	if (out.ok && out.changed && hs::content::Audited(out.kind) && !hs::content::GetAuditSink()) {
		LogInfo(
			"Content audit: version [{}] ({}) by [{}]{}{}",
			out.audit.version,
			hs::content::ApplyKindName(out.kind),
			out.audit.who,
			out.audit.note.empty() ? "" : ": ",
			out.audit.note
		);
	}

	const auto registry    = out.registry;
	const bool apply_ok    = out.ok;
	const auto apply_error = out.error;
	const auto was_registry = RegistryNow();

	auto result = feed.Adopt(std::move(out));
	TakeRegistry(registry, at_boot, apply_ok, apply_error);
	const bool registry_moved = RegistryNow() != was_registry;
	if (result.ok && result.changed) {
		result.message += hs::quests::data::ApplySummary(result.changes); // "; 3 quests changed"
	}
	if (info) {
		info->ok      = result.ok;
		info->changed = result.ok && result.changed;
	}
	if (result.ok) {
		LogInfo("{}", result.message);
	}
	else {
		LogError("{}", result.message);
	}

	if (at_boot) {
		// what the zones are to take, before any connects: without it the acks expect set 0 and every zone that
		// connects and takes the boot's version counts as behind, and is sent it again every Content:ZoneAckSeconds
		g_acks.Expect(feed.SetId(), feed.Version(), RegistryNow(), ZoneIds(), hs::content::SteadyMs(), AckMs());
		return result.message;
	}
	if (!result.ok || !result.changed) {
		// Nothing to reload, but where the feed stands may have moved all the same: a failed apply can switch it
		// on at the last applied version, when the apply at boot could not. And an apply that changed nothing can
		// publish the segments an earlier one could not: the zones swap to them.
		if (On() != was_on || feed.SetId() != was_set || feed.Version() != was_version || registry_moved) {
			auto pack = VersionPacket(nullptr);
			ZSList::Instance()->SendPacket(pack.get());
			g_acks.Expect(feed.SetId(), feed.Version(), RegistryNow(), ZoneIds(), hs::content::SteadyMs(), AckMs());
		}
		return result.message;
	}

	// world's own copies of what changed
	if (result.changes.domains & hs::content::DomainBit(HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS)) {
		SkillCaps::Instance()->ReloadSkillCaps();
	}
	if (result.changes.domains & hs::content::DomainBit(HAILSTONE_CONTENT_DOMAIN_ZONES)) {
		ZoneStore::Instance()->LoadZones(content_db);
	}

	// each zone prepares the segments, swaps at its tick boundary, runs its domain hooks, tells its feed clients and
	// answers ServerOP_HailstoneContentTaken
	auto pack = VersionPacket(&result.changes);
	ZSList::Instance()->SendPacket(pack.get());
	g_acks.Expect(feed.SetId(), feed.Version(), RegistryNow(), ZoneIds(), hs::content::SteadyMs(), AckMs());

	return result.message;
}

// TakeResult, then the listener hears any move of the served set or version.
std::string Take(hs::content::ApplyOutput&& out, bool at_boot, Result* info = nullptr)
{
	const auto&  feed        = hs::content::Feed::Instance();
	const uint64 was_set     = feed.SetId();
	const uint32 was_version = feed.Version();
	const bool   busy        = out.busy;
	const bool   written     = hs::content::WroteAuditedVersion(out) && hs::content::GetAuditSink();
	const auto   by          = MovedBy(out);

	auto message = TakeResult(std::move(out), at_boot, info);
	if (info) {
		info->busy    = busy;
		info->written = written; // committed with its row, whatever the feed made of it
		info->message = message;
		info->set_id  = feed.SetId();
		info->version = feed.Version();
	}
	if (g_version_listener && (feed.SetId() != was_set || feed.Version() != was_version)) {
		g_version_listener(feed.SetId(), feed.Version(), by);
	}
	return message;
}

} // namespace

bool On()
{
	return RuleB(World, ContentFeed) && hs::content::Feed::Instance().Active();
}

std::string Apply(bool at_boot)
{
	auto& applier = GetApplier();

	if (!g_item_rules_set) {
		// read once, for the life of this process (content-registry.md 7.4): a changed item build rule takes effect at
		// the next world restart, under a new build hash
		g_item_rules     = hs::content::ItemBuildRulesFromServer(&database);
		g_item_rules_set = true;
		// slice D5-2b: world maps only segments of its own layout, and counts a zone of another layout current at the
		// same registry version in its own build
		std::string layout_note;
		hs::content::ContentLayoutHash(&layout_note);
		if (!layout_note.empty()) {
			LogWarning("Content registry: {}", layout_note);
		}
		hs::content::Registry::Instance().SetBuild(
			hs::content::BuildHash(g_item_rules), [](uint64 b) { return hs::content::LayoutReads(b); }
		);
		g_acks.SetReads([](uint64 b) { return hs::content::LayoutReads(b); });
	}

	auto in         = Input(at_boot ? hs::content::ApplyKind::Boot : hs::content::ApplyKind::Apply, at_boot ? "boot" : "world", "");
	in.lock_seconds = at_boot ? hs::content::kBootLockSeconds : 0;

	auto out = applier.RunNow(in);
	if (out.busy && at_boot) {
		// a publish holds the lock: serve what it journaled (or the last applied version) and let it go on
		LogWarning("Content apply at boot: {}; adopting the journal instead", out.error);
		in.kind = hs::content::ApplyKind::Adopt;
		out     = applier.RunNow(in);
	}
	return Take(std::move(out), at_boot);
}

bool Boot(std::string& error)
{
	const auto root = hs::content::Registry::Instance().Root();
	std::error_code ec;
	std::filesystem::create_directories(root, ec);
	if (ec) {
		error = fmt::format("cannot create [{}]: {}", root, ec.message());
		return false;
	}
	g_registry_ready = false;
	g_registry_error = "the boot apply did not pick the registry's segments";
	const auto started = std::chrono::steady_clock::now();
	Apply(true);
	if (!g_registry_ready) {
		error = g_registry_error;
		return false;
	}
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
	LogInfo("Content registry: ready in [{}] ms ({})", ms.count(), g_registry_note);
	return true;
}

void Start()
{
	// the worker iterates the handler registry from now on (content_domains.h "Threads")
	hs::content::FreezeDomainHandlers();
	if (g_own_connection) {
		GetApplier().Start();
	}
}

void Stop()
{
	if (g_applier) {
		g_applier->Stop();
		g_applier->Poll();
	}
}

// every held apply says so, so a test hold left on a live server shows up beside each apply it slows
static void LogTestHold(hs::content::ApplyKind kind)
{
	if (auto& applier = GetApplier(); hs::content::TakesPublishLock(kind) && applier.TestHold().count() > 0) {
		LogInfo(
			"Content apply: TEST HOLD, this {} holds the publish lock [{}] ms longer (hailstorm.json "
			"testing.content_apply_hold_ms)",
			hs::content::ApplyKindName(kind),
			applier.TestHold().count()
		);
	}
}

void RequestApply(hs::content::ApplyKind kind, const std::string& who, const std::string& note, Reply reply)
{
	LogTestHold(kind);
	GetApplier().Post(
		Input(kind, who, note),
		[reply = std::move(reply)](hs::content::ApplyOutput&& out) {
			const auto text = Take(std::move(out), false);
			if (reply) {
				reply(text);
			}
		}
	);
}

void RequestApply(
	hs::content::ApplyKind         kind,
	const std::string&             who,
	const std::string&             note,
	const hs::content::AuditActor& actor,
	ResultReply                    reply
)
{
	RequestApply(kind, who, note, actor, Extra{}, std::move(reply));
}

void RequestApply(
	hs::content::ApplyKind         kind,
	const std::string&             who,
	const std::string&             note,
	const hs::content::AuditActor& actor,
	const Extra&                   extra,
	ResultReply                    reply
)
{
	LogTestHold(kind);
	auto in           = Input(kind, who, note);
	in.actor          = actor;
	in.target_version = extra.target_version;
	in.only           = extra.only;
	GetApplier().Post(
		in,
		[reply = std::move(reply)](hs::content::ApplyOutput&& out) {
			Result info;
			Take(std::move(out), false, &info);
			if (reply) {
				reply(info);
			}
		}
	);
}

std::string StatusText()
{
	auto text = hs::content::Feed::Instance().Status();
	hs::content::HandlerStatus(content_db, hs::content::Feed::Instance().GetState(), text);
	if (const auto v = hs::content::Registry::Instance().Current(); v && v->BuildHash() != 0) {
		bool all = false;
		text += fmt::format(
			" Registry: set {} version {} build {} ({}): items base {} + {} in its delta, spells base {} + {}, {} spell ids, items up to id {}.",
			hs::content::Hex16(v->SetId()),
			v->Number(),
			hs::content::Hex16(v->BuildHash()),
			g_registry_problem.empty() ? g_registry_note : fmt::format("{}; the last apply's segments are not ready: {}", g_registry_note, g_registry_problem),
			v->BaseNumber(),
			v->ItemsChangedSince(v->BaseNumber(), &all).size(),
			v->SpellBaseNumber(),
			v->SpellsChangedSince(v->SpellBaseNumber(), &all).size(),
			v->SpellCount(),
			v->ItemMaxId()
		);
	}
	{
		const auto ids = ZoneIds();
		size_t     took = 0;
		std::vector<std::string> behind;
		for (const auto id : ids) {
			if (g_acks.Current(id)) {
				++took;
				continue;
			}
			const auto& zones = g_acks.Zones();
			const auto  it    = zones.find(id);
			std::string why   = "no answer yet";
			if (it != zones.end() && it->second.heard) {
				why = fmt::format("at version {}", it->second.version);
				if (it->second.registry != g_acks.Registry()) {
					why += fmt::format(", registry version {}", it->second.registry.version);
				}
				if (!it->second.ok) {
					why += ": " + it->second.reason;
				}
			}
			behind.push_back(fmt::format("{} ({})", ZoneLabel(id), why));
		}
		text += fmt::format(" Zones: {} of {} at version {}", took, ids.size(), g_acks.Version());
		if (g_acks.Registry().build != 0) {
			text += fmt::format(" (registry version {})", g_acks.Registry().version);
		}
		text += behind.empty() ? "." : fmt::format("; behind: {}.", Strings::Join(behind, ", "));
	}
	if (Applying()) {
		text += " An apply is running.";
	}
	if (!RuleB(World, ContentFeed)) {
		text += " The rule World:ContentFeed is off: clients are not offered the feed.";
	}
	return text;
}

std::string HistoryText(uint8 domain, const std::string& key)
{
	hs::content::SqlApplyStore              store(content_db);
	std::vector<hs::content::KeyHistoryLine> lines;
	uint32                                   floor = 0;
	std::string                              error;
	if (!store.ReadHistoryFloor(floor, error) || !store.ReadKeyHistory(domain, key, lines, error)) {
		return fmt::format("Content history could not be read: {}", error);
	}
	return hs::content::KeyHistoryText(domain, key, lines, floor);
}

bool Applying()
{
	return g_applier && g_applier->Applying();
}

void SetVersionListener(VersionListener listener)
{
	g_version_listener = std::move(listener);
}

void AdoptJournal(Reply reply)
{
	RequestApply(hs::content::ApplyKind::Adopt, "adopt", "", std::move(reply));
}

void AdoptJournal(const std::string& who, ResultReply reply)
{
	RequestApply(hs::content::ApplyKind::Adopt, who, "", hs::content::AuditActor{}, std::move(reply));
}

void Process()
{
	if (g_applier) {
		g_applier->Poll();
	}

	const uint64 now = hs::content::SteadyMs();
	if (now - g_acks_checked < 250) {
		return;
	}
	g_acks_checked = now;
	hs::content::Registry::Instance().ReleaseRetired();

	// zones that left
	{
		const auto ids = ZoneIds();
		std::vector<uint32> gone;
		for (const auto& [id, z] : g_acks.Zones()) {
			if (std::find(ids.begin(), ids.end(), id) == ids.end()) {
				gone.push_back(id);
			}
		}
		for (const auto id : gone) {
			g_acks.Gone(id);
		}
	}

	// zones behind: the version again, every Content:ZoneAckSeconds
	for (const auto id : g_acks.Due(now, AckMs())) {
		auto zone = ZSList::Instance()->FindByID(id);
		if (!zone) {
			continue;
		}
		const auto& z = g_acks.Zones().at(id);
		LogWarning(
			"Content: [{}] has not taken version [{}] after [{}] s; sending it again ({}){}{}",
			ZoneLabel(id),
			g_acks.Version(),
			RuleI(Content, ZoneAckSeconds),
			z.resends,
			z.ok ? "" : ": ",
			z.ok ? "" : z.reason
		);
		auto pack = VersionPacket(nullptr);
		zone->SendPacket(pack.get());
	}

	// GMs waiting for the zones' answer to their apply
	for (auto it = g_reports.begin(); it != g_reports.end();) {
		const bool same = g_acks.Set() == it->set && g_acks.Version() == it->version;
		const bool all  = same && g_acks.Took() == g_acks.Count();
		if (!all && now < it->deadline) {
			++it;
			continue;
		}
		std::string text = fmt::format(
			"Content version {}: {} of {} zones took it", it->version, same ? g_acks.Took() : 0, g_acks.Count()
		);
		if (!same) {
			text += fmt::format(" (version {} has gone out since)", g_acks.Version());
		}
		else if (!all) {
			std::vector<std::string> behind;
			for (const auto& [id, z] : g_acks.Zones()) {
				if (!g_acks.Current(id)) {
					behind.push_back(fmt::format("{}{}{}", ZoneLabel(id), z.ok ? "" : ": ", z.ok ? "" : z.reason));
				}
			}
			text += fmt::format("; behind (sent again every {} s): {}", RuleI(Content, ZoneAckSeconds), Strings::Join(behind, ", "));
		}
		LogInfo("{}", text);
		ZSList::Instance()->SendEmoteMessageRaw(it->gm.c_str(), 0, AccountStatus::Player, Chat::White, text.c_str());
		it = g_reports.erase(it);
	}
}

hs::policy::ServerPolicy ServerPolicy()
{
	static std::string last;

	bool       served = false;
	const auto policy = hs::policy::ServerPolicyOf(hs::content::Feed::Instance().GetState(), &served);
	auto       text   = hs::policy::Describe(policy);
	if (!served) {
		text += " (no server keys served: none applied, or hs_client_policy edited since the last apply)";
	}
	if (text != last) {
		LogInfo("Server policy: {}", text);
		last = std::move(text);
	}
	return policy;
}

void SendVersion(ZoneServer *zone)
{
	if (!zone) {
		return;
	}
	auto pack = VersionPacket(nullptr);
	zone->SendPacket(pack.get());
	g_acks.Connected(zone->GetID(), hs::content::SteadyMs(), AckMs());
}

// A GM's apply, for its audit row (management.md "The audit log": source world, the GM's account and character).
static hs::content::AuditActor GmActor(const std::string& character)
{
	hs::content::AuditActor actor;
	actor.source = "world";
	actor.name   = character;
	if (auto cle = ClientList::Instance()->FindCharacter(character.c_str())) {
		actor.admin_id = cle->AccountID();
		actor.name     = fmt::format("{} ({})", cle->AccountName(), character);
		actor.role     = fmt::format("status {}", cle->Admin());
	}
	return actor;
}

void HandleZoneApply(ZoneServer *zone, ServerPacket *pack)
{
	if (!zone || pack->size != sizeof(ServerHailstoneContentApply_Struct)) {
		return;
	}
	auto s = reinterpret_cast<ServerHailstoneContentApply_Struct *>(pack->pBuffer);
	s->gm_name[sizeof(s->gm_name) - 1] = 0;
	s->note[sizeof(s->note) - 1]       = 0;
	s->key[sizeof(s->key) - 1]         = 0;
	s->only[sizeof(s->only) - 1]       = 0;

	const std::string gm = s->gm_name;
	const auto        answer = [gm](const std::string& text) {
		ZSList::Instance()->SendEmoteMessageRaw(gm.c_str(), 0, AccountStatus::Player, Chat::White, text.c_str());
	};

	using hs::content::ApplyKind;
	ApplyKind kind;
	Extra     extra;
	switch (s->action) {
	case HAILSTONE_CONTENT_ACTION_APPLY: kind = ApplyKind::Apply; break;
	case HAILSTONE_CONTENT_ACTION_CHECK: kind = ApplyKind::Check; break;
	case HAILSTONE_CONTENT_ACTION_CHECK_ALL: kind = ApplyKind::CheckAll; break;
	case HAILSTONE_CONTENT_ACTION_UNDO: kind = ApplyKind::Undo; break;
	case HAILSTONE_CONTENT_ACTION_ROLLBACK:
		kind                 = ApplyKind::Rollback;
		extra.target_version = s->target_version;
		break;
	case HAILSTONE_CONTENT_ACTION_STATUS:
		answer(StatusText());
		return;
	case HAILSTONE_CONTENT_ACTION_HISTORY:
		answer(HistoryText(s->domain, s->key));
		return;
	default:
		answer("That #content command is not built yet.");
		return;
	}

	if (s->only[0]) {
		std::string error;
		if (!hs::content::ParseSelectionText(s->only, extra.only, error)) {
			answer(fmt::format("Content not applied: {}", error));
			return;
		}
	}

	LogInfo(
		"Content {} requested by [{}]{}", hs::content::ApplyKindName(kind), gm,
		extra.only.Empty() ? std::string() : fmt::format(" for {}", extra.only.Text())
	);
	RequestApply(kind, gm, s->note, GmActor(gm), extra, [answer, gm](const Result& r) {
		answer(r.message);
		// the zones answer when they have swapped: the GM hears how many took it (content-registry.md 3)
		if (r.ok && r.changed) {
			g_reports.push_back(AckReport{gm, r.set_id, r.version, hs::content::SteadyMs() + AckMs()});
		}
	});
}

void HandleZoneTaken(ZoneServer *zone, ServerPacket *pack)
{
	if (!zone || pack->size != sizeof(ServerHailstoneContentTaken_Struct)) {
		return;
	}
	auto s = reinterpret_cast<ServerHailstoneContentTaken_Struct *>(pack->pBuffer);
	s->reason[sizeof(s->reason) - 1] = 0;
	g_acks.Taken(
		zone->GetID(),
		s->set_id,
		s->version,
		hs::content::RegistryMark{s->registry_set, s->registry_version, s->build_hash},
		s->ok != 0,
		s->reason,
		hs::content::SteadyMs(),
		AckMs()
	);
	if (s->ok) {
		LogInfo("Content: [{}] took version [{}]", ZoneLabel(zone->GetID()), s->version);
	}
	else {
		LogWarning(
			"Content: [{}] could not take the registry's segments and stays on version [{}]: {}",
			ZoneLabel(zone->GetID()),
			s->version,
			s->reason
		);
	}
}

void HandleZoneRequest(ZoneServer *zone, ServerPacket *pack)
{
	if (!zone || pack->size != sizeof(ServerHailstoneContentRequest_Struct) || !On()) {
		return;
	}
	auto in = reinterpret_cast<const ServerHailstoneContentRequest_Struct *>(pack->pBuffer);

	// the zone metered the connection that asks (hs::content::RequestGate)
	const auto packets = hs::content::Feed::Instance().Answer(
		std::string_view(in->request, sizeof(in->request)),
		Timer::GetCurrentTime()
	);
	for (const auto& packet : packets) {
		ServerPacket out(
			ServerOP_HailstoneContentReply,
			static_cast<uint32>(sizeof(ServerHailstoneContentReply_Struct) + packet.size())
		);
		auto r     = reinterpret_cast<ServerHailstoneContentReply_Struct *>(out.pBuffer);
		r->char_id = in->char_id;
		r->token   = in->token;
		r->length  = static_cast<uint32>(packet.size());
		memcpy(r->payload, packet.data(), packet.size());
		zone->SendPacket(&out);
	}
}

} // namespace WorldContentFeed
