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
#include "common/zone_state/delta.h"

#include <algorithm>
#include <limits>

namespace hs::zone_state {

uint32 CopyConfig::Slots() const
{
	const uint32 interval = std::max<uint32>(1, interval_ms);
	return std::max<uint32>(1, refresh_ms / interval);
}

uint32 RefreshSlot(uint64 uid, uint32 slots)
{
	if (slots <= 1) {
		return 0;
	}
	// splitmix64's finalizer: consecutive uids land in different slots
	uint64 z = uid + 0x9e3779b97f4a7c15ull;
	z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
	z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
	z = z ^ (z >> 31);
	return static_cast<uint32>(z % slots);
}

// ---------------------------------------------------------------------------------------------------------------------
// CopyFrame

bool CopyFrame::IsQuiet(uint16 section, uint64 uid) const
{
	if (quiet_all_.count(section)) {
		return true;
	}
	auto it = quiet_.find(section);
	return it != quiet_.end() && it->second.count(uid) != 0;
}

bool CopyFrame::HasQuiet(uint16 section) const
{
	if (quiet_all_.count(section)) {
		return true;
	}
	auto it = quiet_.find(section);
	return it != quiet_.end() && !it->second.empty();
}

bool CopyFrame::HasLive(uint16 section) const
{
	return std::find(live_sections_.begin(), live_sections_.end(), section) != live_sections_.end();
}

// ---------------------------------------------------------------------------------------------------------------------
// DeltaProducer

namespace {

// The hash of a record's normalized bytes in the frame (0: the frame has none for it)
uint64 NormHash(const CopyFrame &frame, uint16 section, uint64 uid)
{
	if (!frame.has_normalized) {
		return 0;
	}
	const auto &all = frame.normalized.sections();
	auto s = all.find(section);
	if (s == all.end()) {
		return 0;
	}
	auto r = s->second.find(uid);
	if (r == s->second.end()) {
		return 0;
	}
	const uint64 h = RecordHash(section, uid, r->second.kind, r->second.fields);
	return h ? h : 1;
}

} // namespace

void DeltaProducer::SetConfig(const CopyConfig &config)
{
	config_ = config;
}

void DeltaProducer::Reset()
{
	sent_.clear();
	fingerprints_.clear();
	fingerprints_next_.clear();
	digest_  = 0;
	count_   = 0;
	seq_     = 0;
	frame_   = 0;
	started_ = false;
}

bool DeltaProducer::RefreshDue(uint64 uid) const
{
	const uint32 slots = config_.Slots();
	return RefreshSlot(uid, slots) == frame_ % slots;
}

bool DeltaProducer::UidSetDue(uint16 section) const
{
	const uint32 slots = config_.Slots();
	return section % slots == frame_ % slots;
}

bool DeltaProducer::AnyDue(uint16 section) const
{
	auto it = sent_.find(section);
	if (it == sent_.end()) {
		return false;
	}
	for (const auto &[uid, s] : it->second) {
		if (RefreshDue(uid)) {
			return true;
		}
	}
	return false;
}

bool DeltaProducer::Skip(uint64 uid, uint64 fingerprint)
{
	fingerprints_next_[uid] = fingerprint;
	if (!started_ || RefreshDue(uid)) {
		return false;
	}
	auto it = fingerprints_.find(uid);
	return it != fingerprints_.end() && it->second == fingerprint;
}

void DeltaProducer::Commit()
{
	fingerprints_.swap(fingerprints_next_);
	fingerprints_next_.clear();
}

std::string DeltaProducer::Full(const Header &header, const CopyFrame &frame, std::string &error)
{
	if (!frame.builder.ok()) {
		error = frame.builder.error();
		return {};
	}
	std::string blob = frame.builder.Finish(header, error);
	if (blob.empty()) {
		return {};
	}
	sent_.clear();
	digest_ = 0;
	count_  = 0;
	for (const auto &[id, records] : frame.builder.sections()) {
		auto &s = sent_[id];
		for (const auto &[uid, e] : records) {
			const uint64 h = RecordHash(id, uid, e.kind, e.fields);
			s[uid]         = Sent{e.kind, h, NormHash(frame, id, uid)};
			digest_ += h;
			++count_;
		}
	}
	seq_     = header.seq;
	frame_   = 0;
	started_ = true;
	Commit();
	return blob;
}

DeltaProducer::Result DeltaProducer::Next(const Header &header, const CopyFrame &frame, std::string &out,
	DeltaStats &stats, std::string &error)
{
	out.clear();
	stats = DeltaStats{};
	if (!started_) {
		return Result::NeedFull;
	}
	if (!frame.builder.ok()) {
		error = frame.builder.error();
		return Result::Failed;
	}
	const auto &now = frame.builder.sections();

	// What each section sends, decided against the last state; the state is changed only once all is decided.
	struct Op {
		uint8              op   = kOpUpsert;
		uint64             uid  = 0;
		uint32             kind = 0;
		const std::string *fields = nullptr;
		uint64             hash = 0;
		uint64             norm = 0;
	};
	struct Plan {
		std::vector<Op>     ops;
		bool                fresh = false; // a section new to the state
		bool                gone  = false; // a section that left the state (kSectionGone): its records go with it
		bool                uid_set = false;
		std::vector<uint64> drops;         // dropped by the uid set
	};
	std::map<uint16, Plan> plans;
	std::set<uint16> ids;
	for (const auto &[id, r] : now) {
		ids.insert(id);
	}
	for (const auto &[id, r] : sent_) {
		ids.insert(id);
	}
	static const std::map<uint64, StateBuilder::Entry> kNone;
	static const std::map<uint64, Sent>                kNoneSent;
	for (const uint16 id : ids) {
		auto        nit    = now.find(id);
		auto        sit    = sent_.find(id);
		const auto &recs   = nit == now.end() ? kNone : nit->second;
		const auto &sent   = sit == sent_.end() ? kNoneSent : sit->second;
		Plan        plan;
		plan.fresh = sit == sent_.end();
		if (nit == now.end() && !frame.HasQuiet(id)) {
			// The section went away (not touched, no record, nothing kept quiet): one gone section says so, and the
			// backup's map drops it as a fresh full would not have it.
			plan.gone = true;
			stats.removed += static_cast<uint32>(sent.size());
			plans.emplace(id, std::move(plan));
			continue;
		}
		auto a = recs.begin();
		auto b = sent.begin();
		while (a != recs.end() || b != sent.end()) {
			if (b == sent.end() || (a != recs.end() && a->first < b->first)) {
				++stats.serialized;
				const uint64 h = RecordHash(id, a->first, a->second.kind, a->second.fields);
				plan.ops.push_back(Op{kOpUpsert, a->first, a->second.kind, &a->second.fields, h,
					NormHash(frame, id, a->first)});
				++stats.changed;
				++a;
			}
			else if (a == recs.end() || b->first < a->first) {
				if (frame.IsQuiet(id, b->first)) {
					++stats.quiet;
				}
				else {
					plan.ops.push_back(Op{kOpRemove, b->first, 0, nullptr, 0});
					++stats.removed;
				}
				++b;
			}
			else {
				++stats.serialized;
				const uint64 h    = RecordHash(id, a->first, a->second.kind, a->second.fields);
				const uint64 norm = NormHash(frame, id, a->first);
				const bool   due  = RefreshDue(a->first);
				if (h != b->second.hash || a->second.kind != b->second.kind) {
					if (!due && norm != 0 && norm == b->second.norm && a->second.kind == b->second.kind) {
						++stats.timers_only; // only time left moved: kept as sent (the refresh sends it)
					}
					else {
						plan.ops.push_back(Op{kOpUpsert, a->first, a->second.kind, &a->second.fields, h, norm});
						++stats.changed;
					}
				}
				else if (due) {
					plan.ops.push_back(Op{kOpUpsert, a->first, a->second.kind, &a->second.fields, h, norm});
					++stats.refreshed;
				}
				else {
					++stats.same;
				}
				++a;
				++b;
			}
		}
		if (UidSetDue(id)) {
			plan.uid_set = true;
			++stats.uid_sets;
			if (frame.HasLive(id)) {
				for (const auto &[uid, s] : sent) {
					// kept only because it was quiet, and not alive: a removal the writer missed (8.1)
					if (!recs.count(uid) && frame.IsQuiet(id, uid) && !frame.IsLive(uid)) {
						plan.drops.push_back(uid);
					}
				}
			}
		}
		if (!plan.ops.empty() || plan.fresh || plan.uid_set) {
			plans.emplace(id, std::move(plan));
		}
	}

	if (plans.empty()) {
		++frame_;
		Commit();
		return Result::Empty;
	}

	// Apply to the writer's state: the digest and count the delta carries are the whole state's after it.
	for (auto &[id, plan] : plans) {
		if (plan.gone) {
			auto it = sent_.find(id);
			if (it != sent_.end()) {
				for (const auto &[uid, s] : it->second) {
					digest_ -= s.hash;
					--count_;
				}
				sent_.erase(it);
			}
			continue;
		}
		auto &sent = sent_[id];
		for (const auto &op : plan.ops) {
			auto it = sent.find(op.uid);
			if (op.op == kOpUpsert) {
				if (it != sent.end()) {
					digest_ -= it->second.hash;
					it->second = Sent{op.kind, op.hash, op.norm};
				}
				else {
					sent.emplace(op.uid, Sent{op.kind, op.hash, op.norm});
					++count_;
				}
				digest_ += op.hash;
			}
			else if (it != sent.end()) {
				digest_ -= it->second.hash;
				sent.erase(it);
				--count_;
			}
		}
		for (const uint64 uid : plan.drops) {
			auto it = sent.find(uid);
			if (it != sent.end()) {
				digest_ -= it->second.hash;
				sent.erase(it);
				--count_;
				++stats.uid_set_drops;
			}
		}
	}

	Header h       = header;
	h.delta        = true;
	h.base_seq     = seq_;
	h.state_digest = digest_;
	h.record_count = count_;
	BlobWriter w(h);
	for (const auto &[id, plan] : plans) {
		if (plan.gone) {
			w.BeginSection(id, kSectionGone);
			w.EndSection();
			continue;
		}
		w.BeginSection(id);
		for (const auto &op : plan.ops) {
			if (op.op == kOpUpsert) {
				w.UpsertRaw(op.uid, op.kind, *op.fields);
			}
			else {
				w.Remove(op.uid);
			}
		}
		if (plan.uid_set) {
			std::vector<uint64> uids;
			uids.reserve(sent_[id].size());
			for (const auto &[uid, s] : sent_[id]) {
				uids.push_back(uid);
			}
			w.UidSet(uids);
		}
		w.EndSection();
	}
	out = w.Finish();
	if (out.empty()) {
		error = w.error();
		Reset(); // the state was changed for a delta that was never made: start again from a full
		return Result::Failed;
	}
	seq_ = header.seq;
	++frame_;
	Commit();
	stats.bytes = out.size();
	return Result::Sent;
}

// ---------------------------------------------------------------------------------------------------------------------
// CopyReceiver

CopyReceiver::Action CopyReceiver::Ask(std::string reason, uint64 now_ms)
{
	awaiting_full_ = true;
	asked_ms_      = now_ms;
	++metrics_.resyncs_asked;
	return Action{true, std::move(reason)};
}

CopyReceiver::Action CopyReceiver::OnBlob(std::string_view bytes, uint64 now_ms)
{
	last_frame_ms_ = now_ms;
	stale_         = false;
	metrics_.bytes += bytes.size();
	Blob        blob;
	std::string error;
	if (!ParseBlob(bytes, blob, error)) {
		++metrics_.malformed;
		return Ask("a blob that does not read: " + error, now_ms);
	}
	if (!blob.header.delta) {
		++metrics_.fulls;
		awaiting_full_ = false;
		const auto r   = map_.LoadFull(blob);
		last_header_   = blob.header;
		if (r == RecordMap::Result::Ok) {
			++metrics_.digest_ok;
			return {};
		}
		if (r == RecordMap::Result::DigestMismatch) {
			++metrics_.digest_bad;
			return Ask("a full whose digest does not match its records", now_ms);
		}
		++metrics_.malformed;
		return Ask("a full that does not apply", now_ms);
	}
	++metrics_.deltas;
	if (awaiting_full_) {
		++metrics_.base_refused; // asked already: the deltas wait for the full
		return {};
	}
	const uint64 map_seq = map_.seq();
	const auto   r       = map_.ApplyDelta(blob);
	switch (r) {
		case RecordMap::Result::Ok:
			++metrics_.digest_ok;
			last_header_ = blob.header;
			return {};
		case RecordMap::Result::BaseMismatch:
			++metrics_.base_refused;
			return Ask(map_.loaded() ? "a delta on seq " + std::to_string(blob.header.base_seq) + ", the map is at " +
				std::to_string(map_seq) : std::string("a delta before any full"), now_ms);
		case RecordMap::Result::DigestMismatch:
			++metrics_.digest_bad;
			return Ask("the map's digest after seq " + std::to_string(blob.header.seq) + " is not the writer's", now_ms);
		case RecordMap::Result::Malformed:
			break;
	}
	++metrics_.malformed;
	return Ask("a delta that does not apply", now_ms);
}

CopyReceiver::Action CopyReceiver::OnHeartbeat(uint64 seq, uint64 digest, uint32 count, uint64 now_ms)
{
	last_frame_ms_ = now_ms;
	stale_         = false;
	++metrics_.heartbeats;
	if (awaiting_full_) {
		return {};
	}
	if (!map_.loaded()) {
		return seq ? Ask("no full yet", now_ms) : Action{};
	}
	if (seq > map_.seq()) {
		++metrics_.heartbeat_bad;
		return Ask("a delta was lost (the writer is at seq " + std::to_string(seq) + ", the map at " +
			std::to_string(map_.seq()) + ")", now_ms);
	}
	if (seq == map_.seq() && (digest != map_.digest() || count != map_.count())) {
		++metrics_.heartbeat_bad;
		return Ask("the writer's digest at seq " + std::to_string(seq) + " is not the map's", now_ms);
	}
	return {};
}

CopyReceiver::Action CopyReceiver::Tick(uint64 now_ms)
{
	if (awaiting_full_ && now_ms - asked_ms_ >= kResyncRetryMs) {
		return Ask("the full asked for did not come", now_ms);
	}
	return {};
}

bool CopyReceiver::Stale(uint64 now_ms)
{
	if (last_frame_ms_ == 0 || now_ms - last_frame_ms_ < link_timeout_ms_) {
		return false;
	}
	if (!stale_) {
		stale_ = true;
		++metrics_.stale_periods;
	}
	return true;
}

std::string CopyReceiver::ToFull(bool compress) const
{
	if (!Good()) {
		return {};
	}
	Header h = last_header_;
	h.flags  = static_cast<uint16>(h.flags & ~(kBlobCompressed | kBlobMove | kBlobResync));
	return map_.ToFull(h, compress);
}

// ---------------------------------------------------------------------------------------------------------------------
// Kept fulls

std::vector<uint64> KeepAges(uint32 keep)
{
	static constexpr uint64 kBase[] = {30000, 120000, 300000, 600000, 1800000};
	std::vector<uint64> out;
	for (uint32 i = 0; i < keep; ++i) {
		out.push_back(i < 5 ? kBase[i] : out.back() * 2);
	}
	return out;
}

std::vector<size_t> FullsToDelete(const std::vector<KeptFull> &files, uint64 now_ms, const std::vector<uint64> &ages)
{
	if (files.empty()) {
		return {};
	}
	const auto age = [&](const KeptFull &f) { return now_ms > f.wall_ms ? now_ms - f.wall_ms : 0; };
	std::vector<bool> keep(files.size(), false);
	size_t newest = 0;
	for (size_t i = 1; i < files.size(); ++i) {
		const uint64 a = age(files[i]), n = age(files[newest]);
		if (a < n || (a == n && files[i].seq > files[newest].seq)) {
			newest = i;
		}
	}
	keep[newest] = true;
	for (size_t band = 0; band < ages.size(); ++band) {
		const bool   last = band + 1 == ages.size();
		const uint64 lo   = ages[band];
		size_t aging = files.size();
		const uint64 hi   = last ? std::numeric_limits<uint64>::max() : ages[band + 1];
		size_t       pick = files.size();
		for (size_t i = 0; i < files.size(); ++i) {
			if (i == newest) {
				continue;
			}
			const uint64 a = age(files[i]);
			// Keep one candidate until it can reach the first band,
			// even when every write is less than 30 seconds apart.
			if (!band && a && a < lo && (aging == files.size() || a > age(files[aging]))) {
				aging = i;
			}
			if (a < lo || a >= hi) {
				continue;
			}
			if (pick == files.size() || (last ? a < age(files[pick]) : a > age(files[pick]))) {
				pick = i;
			}
		}
		if (pick != files.size()) {
			keep[pick] = true;
		} else if (aging != files.size()) {
			keep[aging] = true;
		}
	}
	std::vector<size_t> out;
	for (size_t i = 0; i < files.size(); ++i) {
		if (!keep[i]) {
			out.push_back(i);
		}
	}
	return out;
}

} // namespace hs::zone_state
