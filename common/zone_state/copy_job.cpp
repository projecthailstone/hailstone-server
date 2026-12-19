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
#include "common/zone_state/copy_job.h"

#include "common/eqemu_logsys.h"
#include "common/hs_crash_record.h"

#include <chrono>
#include <utility>

namespace hs::zone_state {

bool EncodeCopy(const CopySnapshot &s, StateBuilder &out, StateBuilder *normalized, std::string &error)
{
	// The order of TakeFull's Build (zone/zone_state.cpp); a section a frame did not gather is left out (quiet)
	const auto add = [&s](StateBuilder &b) {
		AddZoneLevel(b, s.zone);
		AddPlayers(b, s.players);
		AddCompanions(b, s.companions);
		AddShortLived(b, s.short_lived);
		if (s.with_quest) {
			AddQuest(b, s.quest);
		}
		AddLua(b, s.lua);
		if (s.with_addons) {
			AddAddons(b, s.addons);
		}
		AddSystems(b, s.systems);
		AddNpcCombat(b, s.combat);
	};
	add(out);
	if (!out.ok()) {
		error = out.error();
		return false;
	}
	if (normalized) {
		TimersWithoutTimeLeft scope; // thread-local: this thread's encoding only
		add(*normalized);
	}
	return true;
}

CopyResult RunCopyJob(DeltaProducer &producer, CopyJob &job)
{
	const auto t0 = std::chrono::steady_clock::now();
	CopyResult r;
	r.full       = job.full;
	r.resync     = job.resync;
	r.capture_us = job.capture_us;
	r.quiet_npcs = job.quiet_npcs;
	for (uint64 uid : job.quiet_ids) {
		for (uint16 section : {kSectionNpcs, kSectionBuffs, kSectionHate, kSectionAi, kSectionTraps}) {
			job.frame.Quiet(section, uid);
		}
	}
	if (job.live_ids) {
		const auto &ids = *job.live_ids;
		job.frame.Live({kSectionNpcs, kSectionBuffs, kSectionHate, kSectionAi},
			std::unordered_set<uint64>(ids.begin(), ids.end()));
	}

	std::string error;
	const bool  encoded = job.encode ? job.encode(job.frame.builder, &job.frame.normalized, error)
		: EncodeCopy(job.snapshot, job.frame.builder, &job.frame.normalized, error);
	if (encoded) {
		job.frame.has_normalized = true;
		Header h = job.header;
		if (job.full) {
			if (job.resync) {
				h.flags = static_cast<uint16>(h.flags | kBlobResync);
			}
			r.blob = producer.Full(h, job.frame, error);
			r.kind = r.blob.empty() ? CopyResult::Kind::Failed : CopyResult::Kind::Full;
		}
		else {
			switch (producer.Next(h, job.frame, r.blob, r.stats, error)) {
				case DeltaProducer::Result::Sent:
					r.kind = CopyResult::Kind::Delta;
					break;
				case DeltaProducer::Result::Empty:
					r.kind = CopyResult::Kind::Empty;
					break;
				case DeltaProducer::Result::NeedFull:
					r.kind = CopyResult::Kind::NeedFull;
					break;
				case DeltaProducer::Result::Failed:
					r.kind = CopyResult::Kind::Failed;
					break;
			}
		}
	}
	if (r.kind == CopyResult::Kind::Failed) {
		r.error = error.empty() ? "failed" : error;
		r.blob.clear();
	}
	r.raw_bytes = r.blob.size();
	if (r.kind == CopyResult::Kind::Delta && !r.blob.empty()) {
		if (job.drop) {
			r.dropped = true;
			r.blob.clear();
		}
		else if (job.corrupt && r.blob.size() > kHeaderDigestOffset + 8) {
			r.corrupted = true;
			r.blob[kHeaderDigestOffset] = static_cast<char>(r.blob[kHeaderDigestOffset] ^ 0x5A);
			ResealCrc(r.blob);
		}
	}
	r.seq    = producer.seq();
	r.digest = producer.digest();
	r.count  = producer.count();
	// the snapshot and the frame are freed here, off the zone thread when this is the worker
	job.snapshot = CopySnapshot{};
	job.frame    = CopyFrame{};
	r.encode_us  = static_cast<uint64>(std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now() - t0).count());
	return r;
}

// ---------------------------------------------------------------------------------------------------------------------
// CopyPipeline

CopyPipeline::CopyPipeline(bool threaded, Done done) : m_threaded(threaded), m_done(std::move(done))
{
	if (m_threaded) {
		m_thread = std::thread([this] { Work(); });
	}
}

CopyPipeline::~CopyPipeline()
{
	if (m_threaded) {
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_stop = true;
		}
		m_cv.notify_all();
		m_thread.join(); // the worker finishes a job it holds first
	}
}

bool CopyPipeline::Idle()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_state != State::Running;
}

std::optional<CopyResult> CopyPipeline::Collect()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (m_state != State::Finished) {
		return std::nullopt;
	}
	m_state = State::Free;
	return std::move(m_result);
}

bool CopyPipeline::Submit(CopyJob job)
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_state != State::Free || m_stop) {
			return false;
		}
		m_state = State::Running;
		if (m_threaded) {
			m_job.emplace(std::move(job));
		}
	}
	if (m_threaded) {
		m_cv.notify_all();
	}
	else {
		Run(job);
	}
	return true;
}

void CopyPipeline::Wait()
{
	std::unique_lock<std::mutex> lock(m_mutex);
	m_cv.wait(lock, [this] { return m_state != State::Running; });
}

void CopyPipeline::Run(CopyJob &job)
{
	CopyResult r = RunCopyJob(m_producer, job);
	if (m_done) {
		m_done(r);
	}
	r.blob.clear(); // sent by Done; the zone thread needs only the rest
	r.blob.shrink_to_fit();
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_result = std::move(r);
		m_state  = State::Finished;
	}
	m_cv.notify_all();
}

void CopyPipeline::Work()
{
	EQEmuLogSys::MarkWorkerThread();
	hs::crash::SetThreadKind(hs::crash::ThreadKind::Job);
	for (;;) {
		std::optional<CopyJob> job;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			m_cv.wait(lock, [this] { return m_stop || m_job.has_value(); });
			if (!m_job) {
				return; // stopped with nothing to do
			}
			job = std::move(m_job);
			m_job.reset();
		}
		Run(*job);
	}
}

} // namespace hs::zone_state
