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

// Continuous copies (docs/server/zone-state.md 8; slice S5-19; common/zone_state/delta.h, common/hs_zone_copy.h):
// the delta producer against the backup's receiver with randomized changes (every delta applied to the first full
// equals a fresh full of the same state, byte for byte), the rolling refresh and the uid sets, a removal the writer
// missed healed at the next uid set, a dropped delta refused by base_seq and the resync after it, a corrupted map
// caught by the digest (and by the heartbeat), a section that goes away, records whose only change is time left, the
// fingerprint skip, the kept fulls' spacing, hs-control's assignments, the copy frames and CompressBlob.
// S5-19b (8.2 step 2): the frames made on a worker thread (CopyPipeline) equal byte for byte the frames made on the
// calling thread, over model records and over real record structs (EncodeCopy), with quiet NPCs, faults, resyncs, a
// failed frame and a rule change; the pipeline's hand-over (one job at a time, a job in flight at its end is sent).

#include "common/hs_placement.h"
#include "common/hs_zone_copy.h"
#include "common/hs_zone_move.h"
#include "common/zone_state/copy_job.h"
#include "common/zone_state/delta.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"
#include "common/zone_state/zone_records.h"
#include "cppunit/cpptest.h"

#include <algorithm>
#include <chrono>
#include <future>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

class ZoneStateDeltaTest : public Test::Suite {
public:
	ZoneStateDeltaTest()
	{
		TEST_ADD(ZoneStateDeltaTest::RandomRoundTripTest);
		TEST_ADD(ZoneStateDeltaTest::QuietRoundTripTest);
		TEST_ADD(ZoneStateDeltaTest::RefreshTest);
		TEST_ADD(ZoneStateDeltaTest::MissedRemovalHealsTest);
		TEST_ADD(ZoneStateDeltaTest::DroppedDeltaTest);
		TEST_ADD(ZoneStateDeltaTest::CorruptedMapTest);
		TEST_ADD(ZoneStateDeltaTest::SectionGoneTest);
		TEST_ADD(ZoneStateDeltaTest::TimersOnlyTest);
		TEST_ADD(ZoneStateDeltaTest::SkipTest);
		TEST_ADD(ZoneStateDeltaTest::StaleTest);
		TEST_ADD(ZoneStateDeltaTest::KeepFullsTest);
		TEST_ADD(ZoneStateDeltaTest::AssignmentsTest);
		TEST_ADD(ZoneStateDeltaTest::FramesTest);
		TEST_ADD(ZoneStateDeltaTest::CompressBlobTest);
		TEST_ADD(ZoneStateDeltaTest::TimerNormalizationTest);
		TEST_ADD(ZoneStateDeltaTest::LinkJsonTest);
		TEST_ADD(ZoneStateDeltaTest::OffThreadModelTest);
		TEST_ADD(ZoneStateDeltaTest::OffThreadSnapshotTest);
		TEST_ADD(ZoneStateDeltaTest::PipelineTest);
	}

private:
	// A state as a model: records by (section, uid), each a kind and two fields
	struct Rec {
		uint32      kind = 1;
		uint64      a    = 0;
		std::string b;
		int64       left = 0; // a timer's time left: field 3 (left out when normalized)
		bool operator==(const Rec &) const = default;
	};
	using Model = std::map<std::pair<uint16, uint64>, Rec>;

	static hs::zone_state::Fields Encode(const Rec &r, bool normalized)
	{
		hs::zone_state::Fields f;
		f.Varint(1, r.a).BytesIf(2, r.b, "");
		if (!normalized) {
			f.SintIf(3, r.left, 0);
		}
		return f;
	}

	// Every model record into the frame, but those the caller keeps quiet; every section in `touched` is present
	static void Fill(hs::zone_state::CopyFrame &frame, const Model &m, const std::set<uint16> &touched,
		const std::set<std::pair<uint16, uint64>> &quiet = {}, bool normalized = false)
	{
		for (uint16 s : touched) {
			frame.builder.Touch(s);
			if (normalized) {
				frame.normalized.Touch(s);
			}
		}
		for (const auto &[k, r] : m) {
			if (quiet.count(k)) {
				frame.Quiet(k.first, k.second);
				continue;
			}
			frame.builder.Add(k.first, k.second, r.kind, Encode(r, false));
			if (normalized) {
				frame.normalized.Add(k.first, k.second, r.kind, Encode(r, true));
			}
		}
		frame.has_normalized = normalized;
	}

	static hs::zone_state::Header Head(uint64 seq)
	{
		hs::zone_state::Header h;
		h.zone_id     = 2;
		h.instance_id = 0;
		h.epoch       = 7;
		h.seq         = seq;
		h.wall_ms     = 1700000000000ull + seq;
		return h;
	}

	// A fresh full of the model with the receiver's last header (the state it should hold)
	static std::string Fresh(const Model &m, const std::set<uint16> &touched, const hs::zone_state::CopyReceiver &rx)
	{
		hs::zone_state::CopyFrame f;
		Fill(f, m, touched);
		hs::zone_state::Header h = rx.last_header();
		h.flags = 0;
		h.seq   = rx.map().seq();
		std::string error;
		return f.builder.Finish(h, error);
	}

	static std::set<uint16> Sections() { return {1, 4, 5, 6, 13}; }

	static Model RandomModel(std::mt19937_64 &rng, uint64 &next_uid)
	{
		Model m;
		m[{1, 0}] = Rec{1, 1, "zone"};
		for (int i = 0; i < 40; ++i) {
			const uint64 uid = next_uid++;
			m[{5, uid}] = Rec{1, rng() % 1000, "npc" + std::to_string(uid)};
			if (rng() % 3 == 0) {
				m[{6, uid}] = Rec{1, rng() % 50, ""};
			}
		}
		for (int i = 0; i < 10; ++i) {
			m[{4, next_uid++}] = Rec{1, rng() % 100, "spawn"};
		}
		return m;
	}

	static void Mutate(Model &m, std::mt19937_64 &rng, uint64 &next_uid)
	{
		const int changes = static_cast<int>(rng() % 8);
		for (int i = 0; i < changes; ++i) {
			auto it = m.begin();
			std::advance(it, static_cast<long>(rng() % m.size()));
			switch (rng() % 5) {
				case 0:
				case 1:
					it->second.a = rng() % 100000;
					break;
				case 2:
					if (it->first.first != 1) {
						m.erase(it);
					}
					break;
				case 3:
					m[{static_cast<uint16>(rng() % 2 ? 5 : 13), next_uid++}] = Rec{2, rng() % 10, "new"};
					break;
				case 4:
					it->second.b += "x";
					break;
			}
		}
	}

	void RandomRoundTripTest()
	{
		namespace zs = hs::zone_state;
		std::mt19937_64 rng(19);
		uint64          next_uid = 100;
		Model           m        = RandomModel(rng, next_uid);
		zs::DeltaProducer p(zs::CopyConfig{200, 1000});
		zs::CopyReceiver  rx;
		std::string error;
		zs::CopyFrame first;
		Fill(first, m, Sections());
		const std::string full = p.Full(Head(1), first, error);
		TEST_ASSERT(!full.empty());
		TEST_ASSERT(!rx.OnBlob(full, 1).ask_full);
		TEST_ASSERT(rx.Good());
		uint64 sent = 0, empty = 0;
		for (uint64 seq = 2; seq < 400; ++seq) {
			Mutate(m, rng, next_uid);
			zs::CopyFrame f;
			Fill(f, m, Sections());
			std::string     delta;
			zs::DeltaStats  st;
			const auto      r = p.Next(Head(seq), f, delta, st, error);
			TEST_ASSERT(r == zs::DeltaProducer::Result::Sent || r == zs::DeltaProducer::Result::Empty);
			if (r == zs::DeltaProducer::Result::Sent) {
				++sent;
				const auto act = rx.OnBlob(seq % 7 ? delta : zs::CompressBlob(delta, 1, error), seq);
				TEST_ASSERT_MSG(!act.ask_full, act.reason.c_str());
			}
			else {
				++empty;
			}
			// the backup's map, written out, is the state's fresh full byte for byte
			TEST_ASSERT(rx.ToFull(false) == Fresh(m, Sections(), rx));
			TEST_ASSERT_EQUALS(rx.map().digest(), p.digest());
			TEST_ASSERT_EQUALS(rx.map().count(), p.count());
		}
		TEST_ASSERT(sent > 300);
		TEST_ASSERT_EQUALS(rx.metrics().resyncs_asked, 0u);
		TEST_ASSERT_EQUALS(rx.metrics().digest_bad, 0u);
	}

	// Entities the zone keeps quiet (unchanged, not serialized) stay as sent; the map still equals a fresh full
	void QuietRoundTripTest()
	{
		namespace zs = hs::zone_state;
		std::mt19937_64 rng(5);
		uint64          next_uid = 100;
		Model           m        = RandomModel(rng, next_uid);
		zs::DeltaProducer p(zs::CopyConfig{200, 2000});
		zs::CopyReceiver  rx;
		std::string error;
		zs::CopyFrame first;
		Fill(first, m, Sections());
		TEST_ASSERT(!rx.OnBlob(p.Full(Head(1), first, error), 1).ask_full);
		Model before = m;
		uint64 quiet_total = 0;
		for (uint64 seq = 2; seq < 200; ++seq) {
			Mutate(m, rng, next_uid);
			// the NPC records the step did not change, every other one quiet unless due (as Skip would answer)
			std::set<std::pair<uint16, uint64>> quiet;
			for (const auto &[k, r] : m) {
				if (k.first != 5 && k.first != 6) {
					continue;
				}
				auto b = before.find(k);
				if (b != before.end() && b->second == r && seq % 2 == 0 && !p.RefreshDue(k.second)) {
					quiet.insert(k);
				}
			}
			quiet_total += quiet.size();
			zs::CopyFrame f;
			Fill(f, m, Sections(), quiet);
			std::string    delta;
			zs::DeltaStats st;
			if (p.Next(Head(seq), f, delta, st, error) == zs::DeltaProducer::Result::Sent) {
				TEST_ASSERT(!rx.OnBlob(delta, seq).ask_full);
			}
			TEST_ASSERT(rx.ToFull(false) == Fresh(m, Sections(), rx));
			before = m;
		}
		TEST_ASSERT(quiet_total > 1000);
	}

	// An unchanged state: every record is sent once per refresh period, every section's uid set once
	void RefreshTest()
	{
		namespace zs = hs::zone_state;
		std::mt19937_64 rng(3);
		uint64          next_uid = 100;
		Model           m        = RandomModel(rng, next_uid);
		const zs::CopyConfig cfg{200, 1000};
		TEST_ASSERT_EQUALS(cfg.Slots(), 5u);
		TEST_ASSERT_EQUALS((zs::CopyConfig{200, 100}).Slots(), 1u);
		TEST_ASSERT_EQUALS((zs::CopyConfig{0, 5000}).Slots(), 5000u);
		zs::DeltaProducer p(cfg);
		std::string error;
		zs::CopyFrame first;
		Fill(first, m, Sections());
		p.Full(Head(1), first, error);
		std::map<std::pair<uint16, uint64>, int> sends;
		std::map<uint16, int>                    uid_sets;
		for (uint64 seq = 2; seq < 2 + cfg.Slots(); ++seq) {
			zs::CopyFrame f;
			Fill(f, m, Sections());
			std::string    delta;
			zs::DeltaStats st;
			TEST_ASSERT(p.Next(Head(seq), f, delta, st, error) == zs::DeltaProducer::Result::Sent);
			TEST_ASSERT_EQUALS(st.changed, 0u);
			zs::Blob b;
			TEST_ASSERT(zs::ParseBlob(delta, b, error));
			for (const auto &s : b.sections) {
				for (const auto &r : s.records) {
					if (r.op == zs::kOpUpsert) {
						++sends[{s.id, r.uid}];
					}
					else if (r.op == zs::kOpUidSet) {
						++uid_sets[s.id];
					}
				}
			}
		}
		TEST_ASSERT_EQUALS(sends.size(), m.size());
		for (const auto &[k, n] : sends) {
			TEST_ASSERT_EQUALS(n, 1);
		}
		for (uint16 s : Sections()) {
			TEST_ASSERT_EQUALS(uid_sets[s], 1);
		}
	}

	// The writer missed a removal (the zone kept an entity quiet that is gone): both sides keep the record until the
	// section's uid set, which drops it on both; the digests agree all along
	void MissedRemovalHealsTest()
	{
		namespace zs = hs::zone_state;
		Model m;
		m[{1, 0}]   = Rec{1, 1, "zone"};
		m[{5, 10}]  = Rec{1, 5, "a"};
		m[{5, 11}]  = Rec{1, 6, "gone"};
		m[{6, 11}]  = Rec{1, 3, ""};
		m[{5, 12}]  = Rec{1, 7, "c"};
		const std::set<uint16> touched = {1, 5, 6};
		zs::DeltaProducer p(zs::CopyConfig{200, 1000});
		zs::CopyReceiver  rx;
		std::string error;
		zs::CopyFrame first;
		Fill(first, m, touched);
		TEST_ASSERT(!rx.OnBlob(p.Full(Head(1), first, error), 1).ask_full);
		m.erase({5, 11});
		m.erase({6, 11});
		bool kept_once = false;
		for (uint64 seq = 2; seq < 2 + 5; ++seq) {
			zs::CopyFrame f;
			Fill(f, m, touched);
			f.Quiet(5, 11); // the missed removal
			f.Quiet(6, 11);
			f.Live({5, 6, 7, 8}, {10, 12});
			std::string    delta;
			zs::DeltaStats st;
			const auto r = p.Next(Head(seq), f, delta, st, error);
			if (r == zs::DeltaProducer::Result::Sent) {
				const auto act = rx.OnBlob(delta, seq);
				TEST_ASSERT_MSG(!act.ask_full, act.reason.c_str());
				TEST_ASSERT_EQUALS(st.removed, 0u); // never a remove record: only the uid set drops it
			}
			if (rx.map().Find(6, 11)) {
				kept_once = true; // section 6's uid set comes a frame after section 5's
			}
		}
		TEST_ASSERT(kept_once);
		TEST_ASSERT(rx.map().Find(5, 11) == nullptr);
		TEST_ASSERT(rx.map().Find(6, 11) == nullptr);
		TEST_ASSERT_EQUALS(rx.map().count(), p.count());
		TEST_ASSERT_EQUALS(rx.map().digest(), p.digest());
		TEST_ASSERT(rx.ToFull(false) == Fresh(m, touched, rx));
		TEST_ASSERT_EQUALS(rx.metrics().resyncs_asked, 0u);
	}

	// A delta lost on the way: the next is refused by base_seq, a full is asked for once (the deltas in between wait),
	// and the full (flag resync) puts the map right; the heartbeat sees the lost delta too
	void DroppedDeltaTest()
	{
		namespace zs = hs::zone_state;
		std::mt19937_64 rng(7);
		uint64          next_uid = 100;
		Model           m        = RandomModel(rng, next_uid);
		zs::DeltaProducer p(zs::CopyConfig{200, 1000});
		zs::CopyReceiver  rx;
		std::string error;
		zs::CopyFrame first;
		Fill(first, m, Sections());
		TEST_ASSERT(!rx.OnBlob(p.Full(Head(1), first, error), 1).ask_full);
		uint32 not_sent = 0;
		auto next = [&](uint64 seq) -> std::string {
			m[{5, 100}].a = seq; // something changes every frame
			zs::CopyFrame f;
			Fill(f, m, Sections());
			std::string    delta;
			zs::DeltaStats st;
			if (p.Next(Head(seq), f, delta, st, error) != zs::DeltaProducer::Result::Sent) {
				++not_sent;
			}
			return delta;
		};
		TEST_ASSERT(!rx.OnBlob(next(2), 2).ask_full);
		next(3); // lost
		// the heartbeat says the writer is past the map
		auto act = rx.OnHeartbeat(p.seq(), p.digest(), p.count(), 3);
		TEST_ASSERT(act.ask_full);
		TEST_ASSERT(act.reason.find("lost") != std::string::npos);
		TEST_ASSERT(rx.AwaitingFull());
		TEST_ASSERT(!rx.Good());
		TEST_ASSERT(rx.ToFull().empty());
		// a fresh receiver: the next delta itself is refused by base_seq
		zs::CopyReceiver rx2;
		zs::CopyFrame f4;
		Fill(f4, m, Sections());
		TEST_ASSERT(!rx2.OnBlob(p.Full(Head(4), f4, error), 4).ask_full);
		next(5); // lost
		act = rx2.OnBlob(next(6), 6);
		TEST_ASSERT(act.ask_full);
		TEST_ASSERT(act.reason.find("seq") != std::string::npos);
		TEST_ASSERT_EQUALS(rx2.metrics().base_refused, 1u);
		// the deltas that come before the full wait without asking again
		TEST_ASSERT(!rx2.OnBlob(next(7), 7).ask_full);
		TEST_ASSERT_EQUALS(rx2.metrics().base_refused, 2u);
		TEST_ASSERT_EQUALS(rx2.metrics().resyncs_asked, 1u);
		// no full within kResyncRetryMs: asked again
		TEST_ASSERT(!rx2.Tick(6 + zs::kResyncRetryMs - 1).ask_full);
		TEST_ASSERT(rx2.Tick(6 + zs::kResyncRetryMs).ask_full);
		TEST_ASSERT_EQUALS(rx2.metrics().resyncs_asked, 2u);
		// the resync full
		p.Reset();
		zs::CopyFrame f;
		Fill(f, m, Sections());
		zs::Header h = Head(8);
		h.flags      = zs::kBlobResync;
		const std::string full = p.Full(h, f, error);
		zs::Header peek;
		TEST_ASSERT(zs::PeekHeader(full, peek, error));
		TEST_ASSERT(peek.flags & zs::kBlobResync);
		TEST_ASSERT(!rx2.OnBlob(full, 9).ask_full);
		TEST_ASSERT(rx2.Good());
		TEST_ASSERT(!rx2.OnBlob(next(10), 10).ask_full);
		TEST_ASSERT(rx2.ToFull(false) == Fresh(m, Sections(), rx2));
		TEST_ASSERT_EQUALS(not_sent, 0u);
	}

	// A delta whose records were changed on the way (or a map gone wrong): applied, the digest differs from the
	// writer's, the map is not trusted (no full is written from it) and a full is asked for; a heartbeat with another
	// digest at the map's seq does the same
	void CorruptedMapTest()
	{
		namespace zs = hs::zone_state;
		std::mt19937_64 rng(11);
		uint64          next_uid = 100;
		Model           m        = RandomModel(rng, next_uid);
		zs::DeltaProducer p(zs::CopyConfig{200, 1000});
		zs::CopyReceiver  rx;
		std::string error;
		zs::CopyFrame first;
		Fill(first, m, Sections());
		TEST_ASSERT(!rx.OnBlob(p.Full(Head(1), first, error), 1).ask_full);
		m[{5, 100}].a = 4242;
		zs::CopyFrame f;
		Fill(f, m, Sections());
		std::string    delta;
		zs::DeltaStats st;
		TEST_ASSERT(p.Next(Head(2), f, delta, st, error) == zs::DeltaProducer::Result::Sent);
		// the same delta with one record's value changed (a good CRC: the bytes were wrong before the CRC)
		zs::Blob b;
		TEST_ASSERT(zs::ParseBlob(delta, b, error));
		zs::BlobWriter w(b.header);
		bool changed = false;
		for (const auto &s : b.sections) {
			w.BeginSection(s.id, s.major, s.minor, s.flags);
			for (const auto &r : s.records) {
				if (r.op == zs::kOpUpsert) {
					if (!changed && s.id == 5 && r.uid == 100) {
						w.Upsert(r.uid, r.kind, Encode(Rec{1, 4243, m[{5, 100}].b}, false));
						changed = true;
					}
					else {
						w.UpsertRaw(r.uid, r.kind, r.fields);
					}
				}
				else if (r.op == zs::kOpRemove) {
					w.Remove(r.uid);
				}
				else {
					w.UidSet(r.uids);
				}
			}
			w.EndSection();
		}
		TEST_ASSERT(changed);
		const auto act = rx.OnBlob(w.Finish(), 2);
		TEST_ASSERT(act.ask_full);
		TEST_ASSERT(act.reason.find("digest") != std::string::npos);
		TEST_ASSERT_EQUALS(rx.metrics().digest_bad, 1u);
		TEST_ASSERT(!rx.Good());
		TEST_ASSERT(rx.ToFull().empty());
		// a good full repairs it
		p.Reset();
		zs::CopyFrame f2;
		Fill(f2, m, Sections());
		TEST_ASSERT(!rx.OnBlob(p.Full(Head(3), f2, error), 3).ask_full);
		TEST_ASSERT(rx.Good());
		TEST_ASSERT(!rx.ToFull().empty());
		// the heartbeat at the map's seq with the writer's digest is fine; with another it asks
		TEST_ASSERT(!rx.OnHeartbeat(p.seq(), p.digest(), p.count(), 4).ask_full);
		TEST_ASSERT(rx.OnHeartbeat(p.seq(), p.digest() + 1, p.count(), 5).ask_full);
		TEST_ASSERT_EQUALS(rx.metrics().heartbeat_bad, 1u);
		// a full whose own digest is wrong is refused too
		zs::CopyReceiver rx2;
		std::string full = p.Full(Head(6), f2, error);
		full[92] = static_cast<char>(full[92] ^ 1);
		TEST_ASSERT(zs::ResealCrc(full));
		TEST_ASSERT(rx2.OnBlob(full, 6).ask_full);
		TEST_ASSERT(!rx2.Good());
	}

	// A section that goes away is said in a delta (one gone section) and the backup's map drops it, so its full equals
	// a fresh full without it; a quiet section is kept; a section of the map's that was never in the frame is not
	void SectionGoneTest()
	{
		namespace zs = hs::zone_state;
		Model m;
		m[{1, 0}]  = Rec{1, 1, "zone"};
		m[{2, 0}]  = Rec{1, 3, "retired"};
		m[{18, 5}] = Rec{1, 2, "timer"};
		m[{18, 6}] = Rec{1, 4, "timer2"};
		zs::DeltaProducer p(zs::CopyConfig{200, 1000});
		zs::CopyReceiver  rx;
		std::string error;
		zs::CopyFrame first;
		Fill(first, m, {1, 2, 18});
		TEST_ASSERT(!rx.OnBlob(p.Full(Head(1), first, error), 1).ask_full);
		Model zone_only;
		zone_only[{1, 0}] = Rec{1, 1, "zone"};
		zs::CopyFrame quiet;
		Fill(quiet, zone_only, {1});
		quiet.QuietSection(18);
		std::string    delta;
		zs::DeltaStats st;
		quiet.QuietSection(2);
		const auto r = p.Next(Head(2), quiet, delta, st, error);
		TEST_ASSERT(r == zs::DeltaProducer::Result::Sent || r == zs::DeltaProducer::Result::Empty);
		if (r == zs::DeltaProducer::Result::Sent) {
			TEST_ASSERT(!rx.OnBlob(delta, 2).ask_full);
		}
		TEST_ASSERT_EQUALS(p.count(), 4u);
		TEST_ASSERT(rx.ToFull(false) == Fresh(m, {1, 2, 18}, rx));
		// sections 2 and 18 leave: a delta, not a full; the map drops both
		zs::CopyFrame gone;
		Fill(gone, zone_only, {1});
		TEST_ASSERT(p.Next(Head(3), gone, delta, st, error) == zs::DeltaProducer::Result::Sent);
		TEST_ASSERT_EQUALS(st.removed, 3u);
		TEST_ASSERT_EQUALS(p.count(), 1u);
		TEST_ASSERT(!rx.OnBlob(delta, 3).ask_full);
		TEST_ASSERT(rx.Good());
		TEST_ASSERT_EQUALS(rx.map().count(), 1u);
		TEST_ASSERT_EQUALS(rx.map().digest(), p.digest());
		TEST_ASSERT(rx.ToFull(false) == Fresh(zone_only, {1}, rx));
		// the next frame the same: no section goes again (at most a refresh or a uid set)
		{
			const auto r4 = p.Next(Head(4), gone, delta, st, error);
			TEST_ASSERT(r4 == zs::DeltaProducer::Result::Sent || r4 == zs::DeltaProducer::Result::Empty);
			TEST_ASSERT_EQUALS(st.removed, 0u);
			if (r4 == zs::DeltaProducer::Result::Sent) {
				TEST_ASSERT(!rx.OnBlob(delta, 4).ask_full);
			}
			TEST_ASSERT(rx.ToFull(false) == Fresh(zone_only, {1}, rx));
		}
		// it comes back: a delta makes it again
		zs::CopyFrame back;
		Fill(back, m, {1, 2, 18});
		TEST_ASSERT(p.Next(Head(5), back, delta, st, error) == zs::DeltaProducer::Result::Sent);
		TEST_ASSERT(!rx.OnBlob(delta, 5).ask_full);
		TEST_ASSERT(rx.ToFull(false) == Fresh(m, {1, 2, 18}, rx));
		// a touched, empty section that leaves goes too
		zs::CopyFrame touched;
		Fill(touched, zone_only, {1, 9});
		TEST_ASSERT(p.Next(Head(6), touched, delta, st, error) == zs::DeltaProducer::Result::Sent);
		TEST_ASSERT(!rx.OnBlob(delta, 6).ask_full);
		TEST_ASSERT(rx.ToFull(false) == Fresh(zone_only, {1, 9}, rx));
		TEST_ASSERT(p.Next(Head(7), gone, delta, st, error) == zs::DeltaProducer::Result::Sent);
		TEST_ASSERT(!rx.OnBlob(delta, 7).ask_full);
		TEST_ASSERT(rx.ToFull(false) == Fresh(zone_only, {1}, rx));
		// a gone section in a full, or one with records, does not apply
		{
			zs::BlobWriter w(Head(8));
			w.BeginSection(1, zs::kSectionGone);
			w.EndSection();
			zs::Blob b;
			TEST_ASSERT(zs::ParseBlob(w.Finish(), b, error));
			zs::RecordMap map;
			TEST_ASSERT(map.LoadFull(b) == zs::RecordMap::Result::Malformed);
		}
		zs::DeltaProducer fresh;
		TEST_ASSERT(fresh.Next(Head(1), gone, delta, st, error) == zs::DeltaProducer::Result::NeedFull);
		// a new section is said in a delta (the map makes it, even empty)
		zs::CopyReceiver rx2;
		zs::DeltaProducer p2(zs::CopyConfig{200, 1000});
		zs::CopyFrame a;
		Fill(a, zone_only, {1});
		TEST_ASSERT(!rx2.OnBlob(p2.Full(Head(1), a, error), 1).ask_full);
		zs::CopyFrame b2;
		Fill(b2, zone_only, {1, 9});
		TEST_ASSERT(p2.Next(Head(2), b2, delta, st, error) == zs::DeltaProducer::Result::Sent);
		TEST_ASSERT(!rx2.OnBlob(delta, 2).ask_full);
		TEST_ASSERT(rx2.ToFull(false) == Fresh(zone_only, {1, 9}, rx2));
	}

	// A record whose only change is a running timer's time left is not sent until its refresh is due; a real change
	// is sent at once
	void TimersOnlyTest()
	{
		namespace zs = hs::zone_state;
		Model m;
		for (uint64 uid = 1; uid <= 20; ++uid) {
			m[{4, uid}] = Rec{1, uid, "spawn", 30000};
		}
		zs::DeltaProducer p(zs::CopyConfig{200, 1000});
		zs::CopyReceiver  rx;
		std::string error;
		zs::CopyFrame first;
		Fill(first, m, {4}, {}, true);
		TEST_ASSERT(!rx.OnBlob(p.Full(Head(1), first, error), 1).ask_full);
		uint32 timers_only = 0;
		std::set<uint64> refreshed_uids;
		for (uint64 seq = 2; seq < 2 + 5; ++seq) {
			for (auto &[k, r] : m) {
				r.left -= 200;
			}
			if (seq == 3) {
				m[{4, 7}].a = 777; // a real change
			}
			zs::CopyFrame f;
			Fill(f, m, {4}, {}, true);
			std::string    delta;
			zs::DeltaStats st;
			if (p.Next(Head(seq), f, delta, st, error) == zs::DeltaProducer::Result::Sent) {
				TEST_ASSERT(!rx.OnBlob(delta, seq).ask_full);
				zs::Blob b;
				TEST_ASSERT(zs::ParseBlob(delta, b, error));
				for (const auto &s : b.sections) {
					for (const auto &r : s.records) {
						if (r.op == zs::kOpUpsert) {
							refreshed_uids.insert(r.uid);
						}
					}
				}
			}
			if (seq == 3) {
				TEST_ASSERT(rx.map().Find(4, 7) != nullptr);
				zs::FieldView v;
				TEST_ASSERT(v.Parse(rx.map().Find(4, 7)->fields, error));
				TEST_ASSERT_EQUALS(v.U(1), 777u);
			}
			timers_only += st.timers_only;
		}
		TEST_ASSERT(timers_only > 50);
		// within one refresh period every record went again, with its time left of that frame
		TEST_ASSERT_EQUALS(refreshed_uids.size(), 20u);
		TEST_ASSERT_EQUALS(rx.map().digest(), p.digest());
	}

	// 8.2 step 1: a fingerprint equal to the last one taken skips the entity, unless its refresh is due
	void SkipTest()
	{
		namespace zs = hs::zone_state;
		zs::DeltaProducer p(zs::CopyConfig{200, 1000});
		TEST_ASSERT(!p.Skip(10, 1)); // not started
		std::string error;
		Model one;
		one[{5, 10}] = Rec{1, 1, "a"};
		zs::CopyFrame f;
		Fill(f, one, {5});
		p.Full(Head(1), f, error);
		int skipped = 0, due = 0;
		for (uint64 seq = 2; seq < 2 + 5; ++seq) {
			const bool d = p.RefreshDue(10);
			const bool s = p.Skip(10, 1);
			TEST_ASSERT(s != d);
			skipped += s;
			due += d;
			zs::CopyFrame g;
			Fill(g, one, {5}, s ? std::set<std::pair<uint16, uint64>>{{5, 10}} :
				std::set<std::pair<uint16, uint64>>{});
			std::string    delta;
			zs::DeltaStats st;
			p.Next(Head(seq), g, delta, st, error);
		}
		TEST_ASSERT_EQUALS(due, 1);
		TEST_ASSERT_EQUALS(skipped, 4);
		TEST_ASSERT(!p.Skip(10, 2) || p.RefreshDue(10)); // another fingerprint: serialize
		// the uid sets, spread: section s at frames where s % slots matches
		int sets = 0;
		for (int i = 0; i < 5; ++i) {
			sets += p.UidSetDue(5);
			zs::CopyFrame g;
			Fill(g, one, {5});
			std::string    delta;
			zs::DeltaStats st;
			p.Next(Head(10 + i), g, delta, st, error);
		}
		TEST_ASSERT_EQUALS(sets, 1);
		TEST_ASSERT(zs::RefreshSlot(12345, 1) == 0);
		std::set<uint32> slots;
		for (uint64 uid = 1; uid <= 50; ++uid) {
			slots.insert(zs::RefreshSlot(uid, 5));
		}
		TEST_ASSERT_EQUALS(slots.size(), 5u);
	}

	void StaleTest()
	{
		namespace zs = hs::zone_state;
		zs::CopyReceiver rx(1000);
		TEST_ASSERT(!rx.Stale(50000)); // nothing heard yet: not a stream
		TEST_ASSERT(!rx.OnHeartbeat(0, 0, 0, 100).ask_full);
		TEST_ASSERT(!rx.Stale(1099));
		TEST_ASSERT(rx.Stale(1100));
		TEST_ASSERT(rx.Stale(1500));
		TEST_ASSERT_EQUALS(rx.metrics().stale_periods, 1u);
		rx.OnHeartbeat(0, 0, 0, 1600);
		TEST_ASSERT(!rx.Stale(1700));
		TEST_ASSERT(rx.Stale(2600));
		TEST_ASSERT_EQUALS(rx.metrics().stale_periods, 2u);
		TEST_ASSERT(rx.OnHeartbeat(5, 0, 0, 2700).ask_full); // a writer with state, a map with none
	}

	// One full every 30 s for two hours: the newest and one per age band are kept (at most KeepFulls + 1), and at any
	// time there is a copy at least 2 minutes old once the zone ran that long (rung 2, CrashRollbackSeconds 120)
	void KeepFullsTest()
	{
		namespace zs = hs::zone_state;
		const auto ages = zs::KeepAges(5);
		TEST_ASSERT_EQUALS(ages.size(), 5u);
		TEST_ASSERT_EQUALS(ages[0], 30000u);
		TEST_ASSERT_EQUALS(ages[4], 1800000u);
		const auto seven = zs::KeepAges(7);
		TEST_ASSERT_EQUALS(seven[5], 3600000u);
		TEST_ASSERT_EQUALS(seven[6], 7200000u);
		TEST_ASSERT_EQUALS(zs::KeepAges(2).size(), 2u);

		std::vector<zs::KeptFull> files;
		const uint64 t0 = 1700000000000ull;
		size_t most = 0;
		for (uint64 i = 0; i < 240; ++i) {
			const uint64 now = t0 + i * 30000;
			files.push_back(zs::KeptFull{i, now, std::to_string(i)});
			const auto drop = zs::FullsToDelete(files, now, ages);
			for (auto d = drop.rbegin(); d != drop.rend(); ++d) {
				files.erase(files.begin() + static_cast<long>(*d));
			}
			most = std::max(most, files.size());
			if (now - t0 >= 150000) {
				bool old_enough = false;
				for (const auto &f : files) {
					old_enough = old_enough || now - f.wall_ms >= 120000;
				}
				TEST_ASSERT(old_enough);
			}
		}
		TEST_ASSERT(most <= 6);
		const uint64 now = t0 + 239 * 30000;
		std::vector<uint64> kept;
		for (const auto &f : files) {
			kept.push_back(now - f.wall_ms);
		}
		std::sort(kept.begin(), kept.end());
		TEST_ASSERT(kept.size() >= 5 && kept.size() <= 6);
		TEST_ASSERT_EQUALS(kept[0], 0u);
		TEST_ASSERT(kept.back() >= 1800000); // past the last age: the copy nearest 30 min
		// At the minimum cadence a candidate must survive six writes
		// just to reach the first band. Also exercise a single slot.
		for (const auto slots : {1u, 5u}) {
			files.clear();
			for (uint64 i = 0; i <= 60; ++i) {
				const auto t = t0 + i * 5000;
				files.push_back(zs::KeptFull{i, t, std::to_string(i)});
				const auto drop = zs::FullsToDelete(files, t, zs::KeepAges(slots));
				for (auto d = drop.rbegin(); d != drop.rend(); ++d) {
					files.erase(files.begin() + static_cast<long>(*d));
				}
				TEST_ASSERT(files.size() <= slots + 1);
				if (i >= 24) {
					TEST_ASSERT(t - files.front().wall_ms >= (slots == 1 ? 30000u : 120000u));
				}
			}
		}
		// a file from the future counts as new (age 0, not the newest by seq: it goes); an empty list deletes nothing
		TEST_ASSERT(zs::FullsToDelete({}, now, ages).empty());
		const auto d = zs::FullsToDelete({zs::KeptFull{1, now + 5000, "a"}, zs::KeptFull{2, now, "b"}}, now, ages);
		TEST_ASSERT_EQUALS(d.size(), 1u);
	}

	// The copy control bodies are read type-checked (zone/zone_copy_host.cpp): a body of another shape reads as
	// empty fields, never an exception that would end the host
	void LinkJsonTest()
	{
		namespace zc = hs::zone_copy;
		const auto j = [](const char *text) { return nlohmann::json::parse(text); };
		TEST_ASSERT_EQUALS(zc::JsonU64(j(R"([[1,2]])"), "stream"), 0u);
		TEST_ASSERT_EQUALS(zc::JsonU64(j(R"(7)"), "seq"), 0u);
		TEST_ASSERT_EQUALS(zc::JsonStr(j(R"([1])"), "op"), std::string());
		TEST_ASSERT_EQUALS(zc::JsonU64(j(R"({"seq":"12"})"), "seq"), 0u);
		TEST_ASSERT_EQUALS(zc::JsonU64(j(R"({"seq":-3})"), "seq"), 0u);
		TEST_ASSERT_EQUALS(zc::JsonU64(j(R"({"seq":1.5})"), "seq"), 0u);
		TEST_ASSERT_EQUALS(zc::JsonU64(j(R"({"seq":18446744073709551615})"), "seq"), 18446744073709551615ull);
		TEST_ASSERT_EQUALS(zc::JsonStr(j(R"({"op":5})"), "op"), std::string());
		TEST_ASSERT_EQUALS(zc::JsonStr(j(R"({"op":"copy.open"})"), "op"), std::string("copy.open"));
		TEST_ASSERT_EQUALS(zc::JsonStr(j(R"(null)"), "op"), std::string());
		zc::Assignment a;
		std::string    why;
		TEST_ASSERT(!zc::ParseAssignment(j(R"([1,2])"), a, why));
		TEST_ASSERT(!zc::ParseAssignment(j(R"({"zone":7,"backup":[]})"), a, why));
	}

	void AssignmentsTest()
	{
		namespace zc = hs::zone_copy;
		const nlohmann::json hosts = nlohmann::json::parse(R"([
			{"host": "1", "connected": true, "node": "n1", "address": "10.0.0.1", "resume_port": 7000,
			 "zones": [{"zone": "qeynos2", "instance_id": 0}, {"zone": "moved", "instance_id": 0}]},
			{"host": "2", "connected": true, "node": "n1", "address": "10.0.0.1", "resume_port": 7025,
			 "zones": [{"zone": "moved", "instance_id": 0}]},
			{"host": "3", "connected": true, "node": "n2", "local_address": "192.168.1.3", "address": "1.2.3.4",
			 "resume_port": 7050, "zones": [{"zone": "freport", "instance_id": 4}]},
			{"host": "4", "connected": false, "node": "n3", "address": "10.0.0.4", "resume_port": 7075, "zones": []}
		])");
		std::vector<hs::placement::Placement> rows(5);
		rows[0].zone = "qeynos2"; rows[0].zone_id = 2; rows[0].primary = "1"; rows[0].backup = "2";
		rows[1].zone = "freport"; rows[1].zone_id = 9; rows[1].instance_id = 4; rows[1].primary = "3"; rows[1].backup = "1";
		rows[2].zone = "moved"; rows[2].zone_id = 5; rows[2].primary = "1"; rows[2].backup = "2";
		rows[3].zone = "asleep"; rows[3].zone_id = 6; rows[3].primary = "1"; rows[3].backup = "2";
		rows[4].zone = "qeynos2"; rows[4].zone_id = 2; rows[4].instance_id = 1; rows[4].primary = "1";
		auto list = zc::Assignments(hosts, rows);
		TEST_ASSERT_EQUALS(list.size(), 2u); // moved runs twice, asleep and qeynos2@1 nowhere
		std::map<std::string, zc::Assignment> by;
		for (const auto &a : list) {
			by[a.zone] = a;
		}
		TEST_ASSERT_EQUALS(by["qeynos2"].host, std::string("1"));
		TEST_ASSERT_EQUALS(by["qeynos2"].backup, std::string("2"));
		TEST_ASSERT_EQUALS(by["qeynos2"].address, std::string("127.0.0.1")); // one hs-node
		TEST_ASSERT_EQUALS(by["qeynos2"].state_port, 7025);
		TEST_ASSERT_EQUALS(by["freport"].host, std::string("3"));
		TEST_ASSERT_EQUALS(by["freport"].address, std::string("10.0.0.1"));
		TEST_ASSERT_EQUALS(by["freport"].state_port, 7000);
		TEST_ASSERT_EQUALS(by["freport"].instance_id, 4u);
		// a backup that is not connected: the zone gets "none"
		rows[0].backup = "4";
		list = zc::Assignments(hosts, rows);
		for (const auto &a : list) {
			if (a.zone == "qeynos2") {
				TEST_ASSERT(a.backup.empty());
			}
		}
		// the JSON both ways
		zc::Assignment back;
		std::string    error;
		TEST_ASSERT(zc::ParseAssignment(zc::AssignmentJson(by["freport"]), back, error));
		back.host = by["freport"].host;
		TEST_ASSERT(back == by["freport"]);
		TEST_ASSERT(!zc::ParseAssignment(nlohmann::json{{"zone", "x"}, {"backup", "2"}}, back, error));
		TEST_ASSERT(zc::ParseAssignment(nlohmann::json{{"zone", "x"}, {"backup", ""}}, back, error));
		TEST_ASSERT(!zc::ParseAssignment(nlohmann::json{{"backup", ""}}, back, error));
		TEST_ASSERT(zc::Assignments(nlohmann::json::object(), rows).empty());
	}

	void FramesTest()
	{
		namespace zm = hs::zone_move;
		zm::Frame   back;
		std::string error;
		TEST_ASSERT(zm::DecodeFrame(zm::EncodeFrame(zm::Frame{zm::FrameKind::CopyState, 9, "HSZD"}), back, error));
		TEST_ASSERT(back.kind == zm::FrameKind::CopyState);
		TEST_ASSERT_EQUALS(back.move_id, 9u);
		TEST_ASSERT(zm::DecodeFrame(zm::EncodeFrame(zm::Frame{zm::FrameKind::CopyControl, 1, "{}"}), back, error));
		TEST_ASSERT(back.kind == zm::FrameKind::CopyControl);
		std::string bad = zm::EncodeFrame(zm::Frame{zm::FrameKind::CopyState, 9, "x"});
		bad[0] = 8; // 6 is C5-5's session chunk, 7 S5-20's kept full
		TEST_ASSERT(!zm::DecodeFrame(bad, back, error));
		TEST_ASSERT_EQUALS(std::string(zm::FrameKindName(zm::FrameKind::CopyState)), std::string("copy-state"));
	}

	void CompressBlobTest()
	{
		namespace zs = hs::zone_state;
		std::mt19937_64 rng(1);
		uint64          next_uid = 100;
		Model           m        = RandomModel(rng, next_uid);
		zs::CopyFrame f;
		Fill(f, m, Sections());
		std::string error;
		const std::string raw = f.builder.Finish(Head(3), error);
		const std::string z   = zs::CompressBlob(raw, 1, error);
		TEST_ASSERT(!z.empty());
		TEST_ASSERT(z.size() < raw.size());
		zs::Blob a, b;
		TEST_ASSERT(zs::ParseBlob(raw, a, error));
		TEST_ASSERT(zs::ParseBlob(z, b, error));
		TEST_ASSERT(b.header.flags & zs::kBlobCompressed);
		TEST_ASSERT_EQUALS(a.header.state_digest, b.header.state_digest);
		TEST_ASSERT_EQUALS(a.sections.size(), b.sections.size());
		TEST_ASSERT(zs::CompressBlob(z, 1, error) == z);
		std::string broken = raw;
		broken[raw.size() / 2] ^= 1;
		TEST_ASSERT(zs::CompressBlob(broken, 1, error).empty());
		TEST_ASSERT(zs::CompressBlob("short", 1, error).empty());
	}

	void TimerNormalizationTest()
	{
		namespace zs = hs::zone_state;
		zs::TimerState t;
		t.enabled      = true;
		t.remaining_ms = 1234;
		t.period_ms    = 5000;
		const std::string full = zs::EncodeTimer(t, zs::TimerState{}).bytes();
		std::string       norm;
		{
			zs::TimersWithoutTimeLeft scope;
			norm = zs::EncodeTimer(t, zs::TimerState{}).bytes();
			t.remaining_ms = 99;
			TEST_ASSERT(zs::EncodeTimer(t, zs::TimerState{}).bytes() == norm);
		}
		TEST_ASSERT(full != norm);
		TEST_ASSERT(zs::EncodeTimer(t, zs::TimerState{}).bytes() != norm); // the scope ended
	}

	// --- S5-19b: the frame off the zone thread -------------------------------------------------------------------

	// What one pipeline sent, in order (Done runs on the worker; read after Wait)
	struct Sink {
		std::mutex                                     mutex;
		std::vector<std::pair<int, std::string>>       blobs; // (kind, bytes)
		std::vector<hs::zone_state::DeltaStats>        stats;
		void Add(hs::zone_state::CopyResult &r)
		{
			std::lock_guard<std::mutex> lock(mutex);
			blobs.emplace_back(static_cast<int>(r.kind), r.blob);
			stats.push_back(r.stats);
		}
	};

	// The zone thread's side of zone_copy_z::Tick over a model: Collect, Reset on a full, Skip by a fingerprint of the
	// NPC's records (sections 5 and 6), the live set, the scripted faults and resyncs, then Submit. The job encodes the
	// model with Fill's rules (a copy of the model travels in it).
	struct Driver {
		bool want_full = true;
		bool resync    = false;
		bool drop      = false;
		bool corrupt   = false;

		void Collect(hs::zone_state::CopyPipeline &pl)
		{
			namespace zs = hs::zone_state;
			pl.Wait();
			if (auto r = pl.Collect()) {
				if (r->dropped) {
					drop = false;
				}
				if (r->corrupted) {
					corrupt = false;
				}
				if (r->kind == zs::CopyResult::Kind::NeedFull || r->kind == zs::CopyResult::Kind::Failed) {
					want_full = true;
					resync    = resync || (r->full && r->resync);
				}
			}
		}

		bool Frame(hs::zone_state::CopyPipeline &pl, const Model &m, uint64 seq, bool fail_encode)
		{
			namespace zs = hs::zone_state;
			Collect(pl);
			zs::DeltaProducer &p = pl.producer();
			const bool full = want_full || !p.started();
			if (full) {
				p.Reset();
			}
			zs::CopyJob job;
			auto &live = job.live_ids.emplace();
			std::set<std::pair<uint16, uint64>> quiet;
			for (const auto &[k, r] : m) {
				if (k.first != 5) {
					continue;
				}
				live.push_back(k.second);
				std::string fp = std::to_string(r.a) + r.b;
				auto six = m.find({6, k.second});
				if (six != m.end()) {
					fp += "/" + std::to_string(six->second.a) + six->second.b;
				}
				if (p.Skip(k.second, zs::Fnv1a64(fp))) {
					quiet.insert({5, k.second});
					quiet.insert({6, k.second});
					job.quiet_ids.push_back(k.second);
				}
			}
			job.header  = Head(seq);
			job.full    = full;
			job.resync  = full && resync;
			job.drop    = !full && drop;
			job.corrupt = !full && corrupt;
			if (full) {
				want_full = false;
				resync    = false;
			}
			job.encode = [m, quiet, fail_encode](zs::StateBuilder &out, zs::StateBuilder *norm, std::string &error) {
				if (fail_encode) {
					error = "test: encode failed";
					return false;
				}
				for (uint16 s : Sections()) {
					out.Touch(s);
					norm->Touch(s);
				}
				for (const auto &[k, r] : m) {
					if (!quiet.count(k)) {
						out.Add(k.first, k.second, r.kind, Encode(r, false));
						norm->Add(k.first, k.second, r.kind, Encode(r, true));
					}
				}
				return true;
			};
			return pl.Submit(std::move(job));
		}
	};

	void RunModel(hs::zone_state::CopyPipeline &pl, Model &m)
	{
		namespace zs = hs::zone_state;
		std::mt19937_64 rng(77);
		uint64          next_uid = 100;
		m = RandomModel(rng, next_uid);
		Driver d;
		for (uint64 seq = 1; seq < 320; ++seq) {
			if (seq > 1) {
				Mutate(m, rng, next_uid);
				for (auto &[k, r] : m) { // timers tick down: only time left changes (timers_only)
					if (k.first == 4) {
						r.left = static_cast<int64>(1000 - seq);
					}
				}
			}
			if (seq == 50) {
				d.drop = true; // lost; the backup refuses the rest by base_seq until the resync at 60
			}
			if (seq == 60 || seq == 100) {
				d.want_full = true;
				d.resync    = true;
			}
			if (seq == 90) {
				d.corrupt = true;
			}
			if (seq == 150) {
				pl.Wait();
				pl.producer().SetConfig(zs::CopyConfig{200, 2000});
			}
			TEST_ASSERT(d.Frame(pl, m, seq, seq == 200));
		}
		d.Collect(pl);
	}

	// The model's frames made on a worker thread equal those made on the calling thread, byte for byte
	void OffThreadModelTest()
	{
		namespace zs = hs::zone_state;
		Sink  on, off;
		Model m_on, m_off;
		{
			zs::CopyPipeline inline_pl(false, [&on](zs::CopyResult &r) { on.Add(r); });
			inline_pl.producer().SetConfig(zs::CopyConfig{200, 1000});
			RunModel(inline_pl, m_on);
		}
		{
			zs::CopyPipeline worker_pl(true, [&off](zs::CopyResult &r) { off.Add(r); });
			TEST_ASSERT(worker_pl.threaded());
			worker_pl.producer().SetConfig(zs::CopyConfig{200, 1000});
			RunModel(worker_pl, m_off);
		}
		TEST_ASSERT(m_on == m_off);
		TEST_ASSERT_EQUALS(on.blobs.size(), off.blobs.size());
		TEST_ASSERT(on.blobs == off.blobs);
		size_t fulls = 0, deltas = 0, failed = 0, empty_blobs = 0, timers_only = 0;
		for (size_t i = 0; i < off.blobs.size(); ++i) {
			const auto kind = static_cast<zs::CopyResult::Kind>(off.blobs[i].first);
			fulls += kind == zs::CopyResult::Kind::Full;
			deltas += kind == zs::CopyResult::Kind::Delta;
			failed += kind == zs::CopyResult::Kind::Failed;
			empty_blobs += kind == zs::CopyResult::Kind::Delta && off.blobs[i].second.empty();
			timers_only += off.stats[i].timers_only;
			TEST_ASSERT_EQUALS(on.stats[i].changed, off.stats[i].changed);
			TEST_ASSERT_EQUALS(on.stats[i].timers_only, off.stats[i].timers_only);
		}
		TEST_ASSERT_EQUALS(fulls, 4u);       // the first, the resyncs at 60 and 100, the one after the failed frame
		TEST_ASSERT_EQUALS(failed, 1u);
		TEST_ASSERT_EQUALS(empty_blobs, 1u); // the dropped delta
		TEST_ASSERT(deltas > 250);
		TEST_ASSERT(timers_only > 0);

		// The worker's blobs, applied on a backup: after the last full every delta checks, and the map is the state
		zs::CopyReceiver rx;
		std::string      error;
		uint64           now = 0;
		size_t           last_full = 0;
		for (size_t i = 0; i < off.blobs.size(); ++i) {
			if (static_cast<zs::CopyResult::Kind>(off.blobs[i].first) == zs::CopyResult::Kind::Full) {
				last_full = i;
			}
		}
		for (size_t i = 0; i < off.blobs.size(); ++i) {
			if (off.blobs[i].second.empty()) {
				continue;
			}
			now += 200;
			const auto act = rx.OnBlob(off.blobs[i].second, now);
			if (i >= last_full) {
				TEST_ASSERT_MSG(!act.ask_full, act.reason.c_str());
			}
		}
		TEST_ASSERT(rx.metrics().base_refused > 0); // the dropped delta was seen
		TEST_ASSERT(rx.metrics().digest_bad > 0);   // and the corrupted one
		TEST_ASSERT(rx.Good());
		TEST_ASSERT(rx.ToFull(false) == Fresh(m_off, Sections(), rx));
	}

	// Real record structs: EncodeCopy equals the on-thread Add* order, and the snapshot's frames made on a worker
	// equal those made on the calling thread (the normalized encoding is thread-local, so the worker's timers_only
	// must equal the caller's)
	void OffThreadSnapshotTest()
	{
		namespace zs = hs::zone_state;
		const auto snapshot_at = [](uint64 seq) {
			zs::CopySnapshot s;
			s.zone.zone.weather = static_cast<uint8>(seq / 40);
			for (uint32 id = 1; id <= 30; ++id) {
				if (id % 7 == 0 && (seq / 25) % 2 == 1) {
					continue; // a spawn point that comes and goes
				}
				zs::SpawnRecord r;
				r.spawn2_id          = id;
				r.timer.enabled      = id % 2 == 0;
				r.timer.remaining_ms = static_cast<int64>(100000 - seq * 37 - id); // ticks down every frame
				r.timer.period_ms    = 100000;
				r.kill_count         = static_cast<uint32>(id % 5 == 0 ? seq / 10 : 0);
				r.respawn_s          = 640;
				s.zone.spawns[zs::SpawnUid(id)] = r;
			}
			s.with_quest  = seq % 3 == 0;
			s.with_addons = false;
			return s;
		};

		// EncodeCopy is the on-thread order: the same records and bytes as the Add* calls GatherForCopy made
		{
			const zs::CopySnapshot s = snapshot_at(7);
			zs::StateBuilder a, an, b;
			std::string      error;
			TEST_ASSERT(zs::EncodeCopy(s, a, &an, error));
			zs::AddZoneLevel(b, s.zone);
			zs::AddPlayers(b, s.players);
			zs::AddCompanions(b, s.companions);
			zs::AddShortLived(b, s.short_lived);
			zs::AddLua(b, s.lua);
			zs::AddSystems(b, s.systems);
			zs::AddNpcCombat(b, s.combat);
			TEST_ASSERT(a.Finish(Head(7), error) == b.Finish(Head(7), error));
			TEST_ASSERT(a.Finish(Head(7), error) != an.Finish(Head(7), error)); // the running timers' time left
		}

		const auto run = [&snapshot_at](zs::CopyPipeline &pl) {
			pl.producer().SetConfig(zs::CopyConfig{200, 1000});
			bool want_full = true;
			for (uint64 seq = 1; seq < 120; ++seq) {
				pl.Wait();
				if (auto r = pl.Collect(); r && r->kind == zs::CopyResult::Kind::NeedFull) {
					want_full = true;
				}
				const bool full = want_full || !pl.producer().started();
				if (full) {
					pl.producer().Reset();
					want_full = false;
				}
				zs::CopyJob job;
				job.header   = Head(seq);
				job.full     = full;
				job.snapshot = snapshot_at(seq);
				if (!job.snapshot.with_quest) {
					job.frame.QuietSection(zs::kSectionQuest);
				}
				job.frame.QuietSection(zs::kSectionAddons);
				pl.Submit(std::move(job));
			}
			pl.Wait();
			pl.Collect();
		};
		Sink on, off;
		{
			zs::CopyPipeline inline_pl(false, [&on](zs::CopyResult &r) { on.Add(r); });
			run(inline_pl);
		}
		{
			zs::CopyPipeline worker_pl(true, [&off](zs::CopyResult &r) { off.Add(r); });
			run(worker_pl);
		}
		TEST_ASSERT(on.blobs == off.blobs);
		uint64 timers_only = 0, changed = 0;
		for (size_t i = 0; i < off.stats.size(); ++i) {
			TEST_ASSERT_EQUALS(on.stats[i].timers_only, off.stats[i].timers_only);
			timers_only += off.stats[i].timers_only;
			changed += off.stats[i].changed;
		}
		TEST_ASSERT(timers_only > 100); // the running timers were held back until their refresh, on the worker too
		TEST_ASSERT(changed > 0);

		// and the backup that took them holds the last snapshot's state
		zs::CopyReceiver rx;
		uint64           now = 0;
		for (const auto &[kind, blob] : off.blobs) {
			if (!blob.empty()) {
				TEST_ASSERT(!rx.OnBlob(blob, now += 200).ask_full);
			}
		}
		TEST_ASSERT(rx.Good());
		TEST_ASSERT_EQUALS(rx.map().seq(), 119u);
	}

	// The hand-over: one job at a time, Collect only once it finished, a job in flight at the end is still sent
	void PipelineTest()
	{
		namespace zs = hs::zone_state;
		Sink sink;
		std::promise<void> release;
		std::shared_future<void> gate = release.get_future().share();
		{
			zs::CopyPipeline pl(true, [&sink](zs::CopyResult &r) { sink.Add(r); });
			TEST_ASSERT(pl.Idle());
			TEST_ASSERT(!pl.Collect());
			zs::CopyJob job;
			job.header = Head(1);
			job.full   = true;
			job.encode = [gate](zs::StateBuilder &out, zs::StateBuilder *, std::string &) {
				gate.wait();
				out.Add(5, 10, 1, Encode(Rec{1, 1, "a"}, false));
				return true;
			};
			TEST_ASSERT(pl.Submit(std::move(job)));
			TEST_ASSERT(!pl.Idle());
			TEST_ASSERT(!pl.Collect());
			zs::CopyJob second;
			TEST_ASSERT(!pl.Submit(std::move(second))); // refused while one runs
			release.set_value();
			pl.Wait();
			TEST_ASSERT(pl.Idle());
			zs::CopyJob third;
			TEST_ASSERT(!pl.Submit(std::move(third))); // refused until the result is collected
			auto r = pl.Collect();
			TEST_ASSERT(r.has_value());
			TEST_ASSERT(r->kind == zs::CopyResult::Kind::Full);
			TEST_ASSERT(r->blob.empty()); // the blob went to Done
			TEST_ASSERT_EQUALS(r->seq, 1u);
			TEST_ASSERT_EQUALS(r->count, 1u);
			TEST_ASSERT(!pl.Collect()); // once
			TEST_ASSERT_EQUALS(pl.producer().count(), 1u);

			zs::CopyJob last; // in flight when the pipeline ends: it is made and sent first
			last.header = Head(2);
			last.encode = [](zs::StateBuilder &out, zs::StateBuilder *, std::string &) {
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
				out.Add(5, 10, 1, Encode(Rec{1, 2, "a"}, false));
				return true;
			};
			TEST_ASSERT(pl.Submit(std::move(last)));
		}
		TEST_ASSERT_EQUALS(sink.blobs.size(), 2u);
		TEST_ASSERT(static_cast<zs::CopyResult::Kind>(sink.blobs[1].first) == zs::CopyResult::Kind::Delta);
		TEST_ASSERT(!sink.blobs[1].second.empty());
	}
};
