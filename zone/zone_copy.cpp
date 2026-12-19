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
#include "zone/zone_copy.h"
#include "zone/hailstone_resume_offer.h"

#include "common/eqemu_logsys.h"
#include "common/hs_tick_page.h"
#include "common/rulesys.h"
#include "common/spdat.h"
#include "common/zone_state/copy_job.h"
#include "common/zone_state/delta.h"
#include "common/zone_state/lua_records.h"
#include "common/zone_state/npc_ai_records.h"
#include "common/zone_state/schema.h"
#include "zone/entity.h"
#ifdef LUA_EQEMU
#include "zone/addon_sandbox.h"
#endif
#include "zone/mob.h"
#include "zone/npc.h"
#include "zone/questmgr.h"
#include "zone/zone.h"
#include "zone/zone_state.h"

#include "fmt/format.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <string_view>
#include <bitset>

#include "zone/zone_globals.h"

namespace zs = hs::zone_state;

// ---------------------------------------------------------------------------------------------------------------------
// The fingerprint (zone-state.md 8.2 step 1)

// Hint the next few scattered objects while the current fingerprint is computed.
// No state is cached across ticks or accessed from the copy worker.
void zs::ZoneAccess::PrefetchFingerprint(NPC *n)
{
#if defined(__GNUC__) || defined(__clang__)
	__builtin_prefetch(&n->m_Position);
	__builtin_prefetch(&n->current_hp);
	__builtin_prefetch(&n->hate_list);
	__builtin_prefetch(&n->combat_event);
	__builtin_prefetch(&n->attacked_timer);
	__builtin_prefetch(&n->attack_timer);
	__builtin_prefetch(&n->NPCTypedata);
	if (const auto *list = n->GetBuffs()) {
		const int slots = n->GetMaxTotalSlots();
		for (int i = 0; i < slots; ++i) {
			__builtin_prefetch(&list[i].spellid);
		}
	}
#endif
}

namespace hs::zone_copy_z {

void Stats::Reset()
{
	for (auto *a : {&frames, &deltas, &fulls, &resyncs, &empty, &raw_bytes, &sent_bytes, &frame_us, &delta_us,
		&max_delta_us, &last_delta_us, &full_us, &changed, &refreshed, &removed, &uid_sets, &quiet_npcs, &timers_only,
		&same, &encode_us, &max_encode_us, &last_encode_us, &waits}) {
		a->store(0);
	}
	started_ms.store(hs::tickpage::MonotonicMs());
}

namespace {

struct Copy {
	ChannelPtr                                 channel;
	// S5-19b (8.2 step 2): the producer and the worker that encodes, diffs and sends each frame
	std::unique_ptr<zs::CopyPipeline>          pipeline;
	std::map<std::string, zs::LuaScriptRecord> lua_cache;
	uint64                                     next_ms     = 0;
	uint64                                     quest_gen   = 0;
	uint64                                     addon_seen  = 0;
	bool                                       want_full   = true;
	bool                                       resync      = false;
	bool                                       drop_next    = false; // test faults
	bool                                       corrupt_next = false;
	std::string                                last_error;
};
thread_local std::unique_ptr<Copy> t_copy;

void AddMax(std::atomic<uint64> &a, uint64 v)
{
	uint64 cur = a.load();
	while (v > cur && !a.compare_exchange_weak(cur, v)) {
	}
}

uint64 AddonRuns()
{
#ifdef LUA_EQEMU
	return hs::AddonSandbox::ThreadCalls();
#else
	return 0;
#endif
}

zs::CopyConfig ConfigFromRules()
{
	zs::CopyConfig c;
	c.interval_ms = static_cast<uint32>(std::clamp(RuleI(ZoneState, DeltaIntervalMS), 50, 10000));
	c.refresh_ms  = static_cast<uint32>(std::clamp(RuleI(ZoneState, RefreshSeconds), 1, 300)) * 1000;
	return c;
}

} // namespace

namespace {

// After each job, on the stream's worker: count, then hand the blob to the host thread (it compresses and sends)
void OnDone(const ChannelPtr &ch, zs::CopyResult &r)
{
	if (Stats *stats = ch->stats.get()) {
		if (r.kind != zs::CopyResult::Kind::Failed) {
			stats->frames++;
			stats->frame_us += r.capture_us;
			stats->quiet_npcs += r.quiet_npcs;
		}
		stats->encode_us += r.encode_us;
		stats->last_encode_us.store(r.encode_us);
		AddMax(stats->max_encode_us, r.encode_us);
		switch (r.kind) {
			case zs::CopyResult::Kind::Full:
				stats->fulls++;
				stats->full_us += r.capture_us;
				if (r.resync) {
					stats->resyncs++;
				}
				break;
			case zs::CopyResult::Kind::Delta:
				stats->deltas++;
				stats->delta_us += r.capture_us;
				stats->last_delta_us.store(r.capture_us);
				AddMax(stats->max_delta_us, r.capture_us);
				stats->changed += r.stats.changed;
				stats->refreshed += r.stats.refreshed;
				stats->removed += r.stats.removed;
				stats->uid_sets += r.stats.uid_sets;
				stats->timers_only += r.stats.timers_only;
				stats->same += r.stats.same;
				break;
			case zs::CopyResult::Kind::Empty:
				stats->empty++;
				break;
			default:
				break;
		}
		stats->raw_bytes += r.raw_bytes;
	}
	if (!r.blob.empty() && ch->send) {
		ch->send(std::move(r.blob), r.kind == zs::CopyResult::Kind::Full, r.seq, r.digest, r.count);
	}
}

// On the zone thread: a finished job's outcome (what the next frame must be, the faults it used, its log lines)
void Collect(Copy &c)
{
	auto r = c.pipeline->Collect();
	if (!r) {
		return;
	}
	switch (r->kind) {
		case zs::CopyResult::Kind::Full:
		case zs::CopyResult::Kind::Empty:
			break;
		case zs::CopyResult::Kind::Delta:
			if (r->dropped) {
				c.drop_next = false;
				LogInfo("[copy] Stream [{}]: delta at seq [{}] dropped (test fault)", c.channel->stream, r->seq);
			}
			if (r->corrupted) {
				c.corrupt_next = false;
				LogInfo("[copy] Stream [{}]: delta at seq [{}] sent with a wrong digest (test fault)",
					c.channel->stream, r->seq);
			}
			break;
		case zs::CopyResult::Kind::NeedFull:
			c.want_full = true;
			c.next_ms   = 0; // the next tick
			break;
		case zs::CopyResult::Kind::Failed:
			if (r->full) {
				if (r->error != c.last_error) {
					LogWarning("[copy] Stream [{}]: no full: {}", c.channel->stream, r->error);
					c.last_error = r->error;
				}
				c.resync = c.resync || r->resync; // the retry still answers the backup's ask
			}
			else {
				LogWarning("[copy] Stream [{}]: no delta: {} (a full follows)", c.channel->stream, r->error);
			}
			c.want_full = true;
			break;
	}
}

} // namespace

ChannelPtr Active()
{
	return t_copy ? t_copy->channel : nullptr;
}

void Start(ChannelPtr channel)
{
	t_copy = std::make_unique<Copy>(); // a stream before it is ended here (its worker joined)
	t_copy->channel = std::move(channel);
	HsResumeOffer::ReofferAll(hs::resume::OfferWhy::BackupChanged);
	if (t_copy->channel->stats) {
		t_copy->channel->stats->Reset();
	}
	t_copy->pipeline = std::make_unique<zs::CopyPipeline>(true,
		[ch = t_copy->channel](zs::CopyResult &r) { OnDone(ch, r); });
	LogInfo("[copy] Stream [{}] to [{}] starts: a full first", t_copy->channel->stream, t_copy->channel->backup);
}

void Stop()
{
	if (t_copy) {
		LogInfo("[copy] Stream [{}] to [{}] ends", t_copy->channel->stream, t_copy->channel->backup);
		t_copy.reset();
		HsResumeOffer::ReofferAll(hs::resume::OfferWhy::BackupChanged);
	}
}

void Resync(const std::string &reason)
{
	if (!t_copy) {
		return;
	}
	LogInfo("[copy] Stream [{}]: the backup asks for a full ({})", t_copy->channel->stream, reason);
	t_copy->want_full = true;
	t_copy->resync    = true;
	t_copy->next_ms   = 0;
}

void Tick()
{
	if (!t_copy || !zone) {
		return;
	}
	Copy &c = *t_copy;
	Collect(c);
	const uint64 now = hs::tickpage::MonotonicMs();
	if (now < c.next_ms) {
		return;
	}
	Stats *stats = c.channel->stats.get();
	if (!c.pipeline->Idle()) {
		// the last frame is still being made: this one waits for the next tick (the producer is the worker's)
		if (stats) {
			stats->waits++;
		}
		return;
	}
	Collect(c); // it may have finished since the top
	zs::DeltaProducer &producer = c.pipeline->producer();
	const zs::CopyConfig config = ConfigFromRules();
	c.next_ms = now + config.interval_ms;
	if (config.interval_ms != producer.config().interval_ms || config.refresh_ms != producer.config().refresh_ms) {
		producer.SetConfig(config);
	}
	if (stats) {
		stats->interval_ms.store(config.interval_ms);
		stats->refresh_s.store(config.refresh_ms / 1000);
	}

	const auto t0   = std::chrono::steady_clock::now();
	const bool full = c.want_full || !producer.started();
	if (full) {
		producer.Reset();
		c.lua_cache.clear();
	}

	// 8.2 step 1 and the capture (step 2's plain fields): the only parts that read live objects
	zs::CopyJob job;
	zs::CopyFrame &frame = job.frame;
	// Entity IDs are unique within this synchronous gather. Only stable UIDs
	// go into the job that survives the tick.
	std::bitset<65536> quiet;
	job.quiet_ids.reserve(entity_list.GetNPCList().size());
	auto &live = job.live_ids.emplace();
	live.reserve(entity_list.GetMobList().size());
	for (const auto &[id, m] : entity_list.GetMobList()) {
		if (m && m->GetUid()) {
			live.push_back(m->GetUid());
		}
	}
	const auto &npcs = entity_list.GetNPCList();
	auto ahead = npcs.begin();
	std::advance(ahead, std::min<size_t>(4, npcs.size()));
	for (const auto &[id, n] : npcs) {
		if (ahead != npcs.end()) {
			if (auto *next = (ahead++)->second) {
				zs::ZoneAccess::PrefetchFingerprint(next);
			}
		}
		if (!n || !zs::ZoneAccess::CarriedNpc(n)) {
			continue;
		}
		if (producer.Skip(n->GetUid(), zs::ZoneAccess::CopyFingerprint(n))) {
			quiet.set(n->GetID());
			job.quiet_ids.push_back(n->GetUid());
		}
	}

	zs::CopyGather g;
	g.quiet_npcs = &quiet;
	g.lua_cache  = &c.lua_cache;
	g.lua_all    = full;
	std::map<std::string, uint64> lua_uids;
	{
		std::vector<std::string> names;
		for (const auto &[p, r] : c.lua_cache) {
			names.push_back(p);
		}
		lua_uids = zs::LuaScriptUids(names);
	}
	g.lua_due = [&producer, &lua_uids](const std::string &package) {
		auto it = lua_uids.find(package);
		if (it != lua_uids.end()) {
			return producer.RefreshDue(it->second);
		}
		// a loaded script the cache does not hold (it had no state when last captured): its uid alone
		const auto one = zs::LuaScriptUids({package});
		return !one.empty() && producer.RefreshDue(one.begin()->second);
	};
	const uint64 gen = quest_manager.GetStateGeneration();
	g.quest = full || gen != c.quest_gen || producer.AnyDue(zs::kSectionQuest);
	if (!g.quest) {
		frame.QuietSection(zs::kSectionQuest);
	}
	g.addons = full || AddonRuns() != c.addon_seen || producer.AnyDue(zs::kSectionAddons);
	if (!g.addons) {
		frame.QuietSection(zs::kSectionAddons);
	}

	std::string error;
	if (!zs::CaptureForCopy(g, job.snapshot, error)) {
		if (error != c.last_error) {
			LogWarning("[copy] Stream [{}]: the frame was not gathered: {}", c.channel->stream, error);
			c.last_error = error;
		}
		c.want_full = true;
		return;
	}
	c.quest_gen  = gen;
	c.addon_seen = AddonRuns();

	job.header     = zs::CurrentHeader();
	job.full       = full;
	job.resync     = full && c.resync;
	job.drop       = !full && c.drop_next;
	job.corrupt    = !full && c.corrupt_next;
	job.quiet_npcs = job.quiet_ids.size();
	if (full) {
		c.want_full = false; // a failed full sets it again when its result is collected
		c.resync    = false;
	}
	job.capture_us = static_cast<uint64>(std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now() - t0).count());
	c.pipeline->Submit(std::move(job));
}

bool Inject(Fault f)
{
	if (!t_copy) {
		return false;
	}
	switch (f) {
		case Fault::Disconnect:
			if (!t_copy->channel->disconnect) {
				return false;
			}
			t_copy->channel->disconnect();
			break;
		case Fault::DropNext:
			t_copy->drop_next = true;
			break;
		case Fault::CorruptNext:
			t_copy->corrupt_next = true;
			break;
		case Fault::Full:
			t_copy->want_full = true;
			t_copy->next_ms   = 0;
			break;
	}
	return true;
}

void Describe(std::vector<std::string> &lines, bool reset)
{
	if (!t_copy) {
		lines.push_back("copy: no stream (the zone has no backup, or none is connected)");
		return;
	}
	Copy &c = *t_copy;
	c.pipeline->Wait(); // the producer is the zone thread's again (a frame being made finishes first)
	Collect(c);
	const zs::DeltaProducer &producer = c.pipeline->producer();
	Stats *s = c.channel->stats.get();
	if (!s) {
		lines.push_back(fmt::format("copy: stream {} to {}", c.channel->stream, c.channel->backup));
		return;
	}
	const uint64 now    = hs::tickpage::MonotonicMs();
	const uint64 start  = s->started_ms.load();
	const double secs   = now > start ? (now - start) / 1000.0 : 0.0;
	const uint64 deltas = s->deltas.load();
	const auto   per_s  = [secs](uint64 v) { return secs > 0 ? v / secs : 0.0; };
	lines.push_back(fmt::format(
		"copy: stream {} to {} interval {} ms refresh {} s seq {} records {} digest {:016x} over {:.1f} s",
		c.channel->stream, c.channel->backup, s->interval_ms.load(), s->refresh_s.load(), producer.seq(),
		producer.count(), producer.digest(), secs));
	lines.push_back(fmt::format(
		"copy: frames {} deltas {} fulls {} resyncs {} empty {} bytes raw {} sent {} sent_per_s {:.0f} raw_per_s {:.0f}",
		s->frames.load(), deltas, s->fulls.load(), s->resyncs.load(), s->empty.load(), s->raw_bytes.load(),
		s->sent_bytes.load(), per_s(s->sent_bytes.load()), per_s(s->raw_bytes.load())));
	lines.push_back(fmt::format(
		"copy: delta_us avg {} max {} last {} frame_us avg {} full_us total {} records changed {} refreshed {} removed {} "
		"uid_sets {} quiet_npcs {} timers_only {} same {}",
		deltas ? s->delta_us.load() / deltas : 0, s->max_delta_us.load(), s->last_delta_us.load(),
		s->frames.load() ? s->frame_us.load() / s->frames.load() : 0, s->full_us.load(), s->changed.load(),
		s->refreshed.load(), s->removed.load(), s->uid_sets.load(), s->quiet_npcs.load(), s->timers_only.load(),
		s->same.load()));
	// S5-19b: delta_us above is the zone thread's part (fingerprints and capture); the worker encodes, diffs and sends
	const uint64 jobs = s->frames.load();
	lines.push_back(fmt::format("copy: worker encode_us avg {} max {} last {} waits {}",
		jobs ? s->encode_us.load() / jobs : 0, s->max_encode_us.load(), s->last_encode_us.load(), s->waits.load()));
	if (reset) {
		s->Reset();
		lines.push_back("copy: counters reset");
	}
}

} // namespace hs::zone_copy_z
