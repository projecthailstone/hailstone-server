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

// Resume metrics (docs/server/client-resume.md 18, slice C5-8): per-zone counters of the resume paths, reported to
// hs-control and shown by `GET cluster/resume` (cluster.read) and `hsctl cluster resume`.
//
// What is counted, each where the zone does it (zone/hailstone_resume_metrics.h names the call sites):
//   offers     by reason (zone-in, refresh, backup changed, accepted, gm): offers sent, the packet queued
//   hellos     ours (step 1 passed) and by flag bit (move, silence, out of session, socket error, none); `dropped`
//              counts the step-1 drops (not a hello of ours: no answer), which are not in the total
//   accepted   by case (A1, A2, placeholder, D): attaches, and the placeholders' "accepted-ready" until C5-5
//   refused    by reason 1-8, every `refused` packet the zone sends: a hello's, an attach that lost its case (5), and
//              a live stream's unknown request (8)
//   resyncs    by reason (1-6): brackets sent; their spawn records and their bytes (every application packet queued to
//              the client between `begin` and `end`, both included, as the game made them: payload plus the 2-byte
//              opcode, before the stream's encoding and compression)
//   holds      link deaths held (C5-4b) and holds that ran out
//   buffer     BufferedStream overflows (the overflow rule's step 2, which drops everything buffered) and trims (step 1)
//   silence    the time from the client's silence (its last datagram on the old stream, or at least the offer's silence
//              before a hello sent on silence: SilenceStartMs) to the resync `end` sent after an attach, as a histogram
//              with fixed bounds (so zones add up), with p50 and p99 read from it
//
// A zone counts from its boot (`since`): the counters are never reset while it runs, so a reader compares two reports
// with the same zone server and `since` (the probe runs' expected increments). A zone that unloads sends an unloaded
// report and world drops its entry; the thread's next zone starts from zero. With zone hosts (H5-6) a host sends the
// same block per zone in its `metrics`.

#include "common/json/json.hpp"
#include "common/types.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace hs::resume {

constexpr uint32 kMetricsFormat     = 1;
constexpr uint32 kMetricsIntervalMs  = 5000;  // a zone reports at most this often after a change
constexpr uint32 kMetricsHeartbeatMs = 30000; // and at least this often without one, so a report's age means "fresh"
constexpr const char* kMetricsOp    = "resume.metrics"; // HsCluster zone -> world; HsControl hs-control -> world

// A latency histogram with fixed bucket bounds (milliseconds, upper bounds included), so two histograms add up.
class LatencyHistogram {
public:
	static constexpr std::array<uint32, 22> kBoundsMs = {
		25, 50, 100, 200, 300, 500, 750, 1000, 1500, 2000, 2500, 3000, 4000, 5000, 7500, 10000, 15000, 20000, 30000,
		45000, 60000, 90000,
	};
	static constexpr size_t kBuckets = kBoundsMs.size() + 1; // the last one is past 90 s

	void Add(uint64 ms);
	void Merge(const LatencyHistogram& o);

	uint64 Count() const { return m_count; }
	uint64 SumMs() const { return m_sum_ms; }
	uint64 MinMs() const { return m_count ? m_min_ms : 0; }
	uint64 MaxMs() const { return m_max_ms; }
	const std::array<uint64, kBuckets>& Buckets() const { return m_buckets; }

	// The p-th percentile (0 < p <= 1): the upper bound of the bucket where the count reaches ceil(p * count), cut to
	// the largest value seen (and raised to the smallest), so a single sample reads back exactly. 0 when empty.
	uint64 Percentile(double p) const;

	// {"count", "sum_ms", "min_ms", "max_ms", "mean_ms", "p50_ms", "p99_ms", "bounds_ms": [...], "buckets": [...]}
	nlohmann::json ToJson() const;
	// Reads ToJson's form. Buckets whose bounds differ from kBoundsMs (another build) are not read: the count, sum,
	// min and max still are. False with `error` for a malformed object.
	static bool FromJson(const nlohmann::json& j, LatencyHistogram& out, std::string& error);

	bool operator==(const LatencyHistogram& o) const;

private:
	std::array<uint64, kBuckets> m_buckets{};
	uint64                       m_count  = 0;
	uint64                       m_sum_ms = 0;
	uint64                       m_min_ms = 0;
	uint64                       m_max_ms = 0;
};

struct Metrics {
	// indices: OfferWhy (1-5), HelloCase (1-4), HAILSTONE_RESUME_REFUSED_* (1-8), HAILSTONE_RESYNC_REASON_* (1-6);
	// index 0 counts a value outside those (a later build's), so nothing is lost
	std::array<uint64, 6> offers{};
	uint64                hellos         = 0; // ours: step 1 passed
	uint64                hellos_dropped = 0; // step 1 failed: not counted in `hellos`
	std::array<uint64, 4> hello_flags{};      // bit 0 move, 1 silence, 2 out of session, 3 socket error
	uint64                hello_no_flag  = 0;
	std::array<uint64, 5> accepted{};
	std::array<uint64, 9> refused{};
	std::array<uint64, 7> resyncs{};
	uint64                resync_records = 0;
	uint64                resync_bytes   = 0;
	uint64                holds          = 0;
	uint64                holds_ran_out  = 0;
	uint64                buffer_overflows = 0;
	uint64                buffer_trims     = 0;
	LatencyHistogram      silence_to_resync_end;

	// Bumped by every Count* below: a zone reports only when it moved.
	uint64 changes = 0;

	void CountOffer(uint8 why);
	void CountHello(uint32 flags);
	void CountHelloDropped();
	void CountAccepted(uint8 kase);
	void CountRefused(uint16 reason);
	void CountResync(uint32 reason, uint32 records, uint64 bytes);
	void CountHold();
	void CountHoldRanOut();
	void CountBufferOverflow();
	void CountBufferTrim();
	void CountSilence(uint64 ms);

	void Merge(const Metrics& o);

	uint64 Offers() const;
	uint64 Accepted() const;
	uint64 Refused() const;
	uint64 Resyncs() const;

	// The JSON form (format 1), with a "total" in each group:
	//   {"format": 1,
	//    "offers": {"zone_in", "refresh", "backup_changed", "accepted", "gm", "other", "total"},
	//    "hellos": {"total", "dropped", "flags": {"move", "silence", "out_of_session", "socket_error", "none"}},
	//    "accepted": {"A1", "A2", "placeholder", "D", "other", "total"},
	//    "refused": {"bad_token", "expired", "not_owner", "loading", "not_here", "superseded", "rate_limited",
	//                "unknown_format", "other", "total"},
	//    "resyncs": {"planned_move", "failover", "reconnect", "afk_return", "client_asked", "gm", "other", "total",
	//                "records", "bytes"},
	//    "holds": {"started", "ran_out"}, "buffer": {"overflows", "trims"},
	//    "silence_to_resync_end": LatencyHistogram::ToJson}
	nlohmann::json ToJson() const;
	// Reads ToJson's form; a missing key reads as 0 (an older build), an unknown one is ignored (a newer one). Totals
	// are not read (they are sums). False with `error` when a value is not a non-negative number or a group not an
	// object.
	static bool FromJson(const nlohmann::json& j, Metrics& out, std::string& error);

	bool SameCounts(const Metrics& o) const; // every counter equal (`changes` not compared)
};

// --- The report a zone sends to world (HsCluster op resume.metrics) ---
//   {"op": "resume.metrics", "format": 1, "zone": "qrg", "zone_id": 3, "instance_id": 0, "since": <unix>,
//    "at": <unix>, "counters": Metrics::ToJson(), "ruleset_id": <optional active ID>}
// `since` is when the zone process started counting; `at` when the report was made.
struct ZoneReport {
	std::string zone;
	uint32      zone_id     = 0;
	uint16      instance_id = 0;
	bool        has_ruleset_id = false; // optional; absent from older zone builds
	int32       ruleset_id = 0;
	int64       since       = 0;
	int64       at          = 0;
	Metrics     counters;
};
nlohmann::json ZoneReportJson(const ZoneReport& r);
bool           ParseZoneReport(const nlohmann::json& body, ZoneReport& out, std::string& error);

// The last report of a zone that unloaded (Zone::Shutdown with the process kept, a zone thread that ends):
//   {"op": "resume.metrics", "format": 1, "unloaded": true}
// World drops that zone server's report, so a sleeping process does not show the old zone's counters, and the thread's
// counters start again at the next boot (`since` then changes).
nlohmann::json UnloadedReportJson();
bool           IsUnloadedReport(const nlohmann::json& body);

// The A1/A2 silence start for the silence-to-resync-end sample (steady ms): the client's last datagram on the old
// stream (`last_recv_ms`; 0 when unknown: `now_ms`), moved earlier to `now_ms - silence_ms` when the hello says the
// client resumed on silence (flag bit 1): the client then heard nothing from the server for at least its offer's
// silence, even when it kept sending (only the server-to-client direction lost), which the inbound time cannot see.
uint64 SilenceStartMs(uint64 now_ms, uint64 last_recv_ms, uint32 hello_flags, uint32 silence_ms);

// World's store of the zones' last reports (world/world_cluster.cpp), by zone server id.
class ReportStore {
public:
	// A zone's resume.metrics: kept with "zone_server_id" and "received" (world's clock) added; an unloaded report
	// drops that zone server's entry. False with `error` (and nothing changed) for a report that does not parse.
	bool Accept(uint32 zone_server_id, nlohmann::json body, int64 now, std::string& error, ZoneReport* parsed = nullptr);
	void Gone(uint32 zone_server_id); // the zone server disconnected
	// World's answer to hs-control's resume.metrics: {"op", "at": now, "zones": [...the kept reports, by id]}.
	nlohmann::json Json(int64 now) const;
	size_t Size() const { return m_reports.size(); }

private:
	std::map<uint32, nlohmann::json> m_reports;
};

// --- What world answers hs-control's resume.metrics, and hs-control's GET cluster/resume ---
// World keeps each zone server's last report and answers
//   {"op": "resume.metrics", "at": <unix now>, "zones": [{"zone_server_id": N, "received": <unix>, ...ZoneReportJson}]}
// in zone server id order. GET cluster/resume answers (ClusterResume)
//   {"at", "zones": [{"zone_server_id", "zone", "zone_id", "instance_id", "since", "at", "received", "age_s",
//    "counters"}], "total": Metrics::ToJson over every zone, "skipped": n}
// `age_s` is the time since world received the report, on world's clock alone (world's "at" less "received"), so
// zone hosts' clocks do not enter it; a zone reports at least every kMetricsHeartbeatMs, so an age past about 35 s
// means its reports stopped. Without "received" (not world's form) it is `now` less the report's own `at`.
// `zone` given (a short name) keeps only that zone's reports; a report that does not parse is skipped and counted.
nlohmann::json ClusterResume(const nlohmann::json& world_reply, int64 now, const std::string& zone = "");

// GET cluster/resume's answer, without hs-control's HTTP types (hs-control/api/resume.cpp maps it 1:1).
// status 0 from the precheck: ask world.
struct ApiAnswer {
	int            status = 0;
	std::string    code;    // the error code when status is not 200
	std::string    message;
	nlohmann::json body;    // 200's body
};
// Before asking world: 400 "invalid" for a zone that is not a short name, 503 "world_not_connected" without world.
ApiAnswer ClusterResumePrecheck(const std::string& zone, bool world_connected);
// World's reply: 503 "world_not_connected" when it did not answer (`error`), 502 "world_refused" for an error status
// (a world built before C5-8 answers unknown op; `status_name` and the body's "message" are named), else 200 with
// ClusterResume's body.
ApiAnswer ClusterResumeReply(
	bool answered, bool ok, const std::string& status_name, const nlohmann::json& world_body, const std::string& error,
	int64 now, const std::string& zone
);

// The key names, for the CLI's table and the dashboard.
const char* OfferKey(uint8 why);
const char* AcceptedKey(uint8 kase);
const char* RefusedKey(uint16 reason);
const char* ResyncKey(uint32 reason);
const char* HelloFlagKey(uint8 bit);

} // namespace hs::resume
