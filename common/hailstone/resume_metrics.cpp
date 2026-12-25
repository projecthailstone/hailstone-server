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
#include "common/hailstone/resume_metrics.h"

#include "common/hailstone_resume.h"
#include "common/hs_control_protocol.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>

namespace hs::resume {

using nlohmann::json;

namespace {

// keys in index order; index 0 is "other"
constexpr const char* kOfferKeys[]    = {"other", "zone_in", "refresh", "backup_changed", "accepted", "gm"};
constexpr const char* kAcceptedKeys[] = {"other", "A1", "A2", "placeholder", "D"};
constexpr const char* kRefusedKeys[]  = {
	"other", "bad_token", "expired", "not_owner", "loading", "not_here", "superseded", "rate_limited", "unknown_format",
};
constexpr const char* kResyncKeys[] = {
	"other", "planned_move", "failover", "reconnect", "afk_return", "client_asked", "gm",
};
constexpr const char* kFlagKeys[] = {"move", "silence", "out_of_session", "socket_error"};

template <size_t N>
size_t Slot(uint64 value)
{
	return value > 0 && value < N ? static_cast<size_t>(value) : 0;
}

template <size_t N>
json GroupJson(const std::array<uint64, N>& counts, const char* const (&keys)[N])
{
	json   g     = json::object();
	uint64 total = 0;
	for (size_t i = 1; i < N; ++i) {
		g[keys[i]] = counts[i];
		total += counts[i];
	}
	g["other"] = counts[0];
	total += counts[0];
	g["total"] = total;
	return g;
}

bool ReadCount(const json& obj, const char* key, uint64& out, std::string& error)
{
	out = 0;
	if (!obj.contains(key)) {
		return true;
	}
	const auto& v = obj[key];
	if (v.is_number_unsigned()) {
		out = v.get<uint64>();
		return true;
	}
	if (v.is_number_integer() && v.get<int64_t>() >= 0) {
		out = static_cast<uint64>(v.get<int64_t>());
		return true;
	}
	error = std::string("\"") + key + "\" is not a non-negative integer";
	return false;
}

bool ReadGroup(const json& j, const char* name, const json*& out, std::string& error)
{
	static const json kEmpty = json::object();
	out                      = &kEmpty;
	if (!j.contains(name)) {
		return true;
	}
	if (!j[name].is_object()) {
		error = std::string("\"") + name + "\" is not an object";
		return false;
	}
	out = &j[name];
	return true;
}

template <size_t N>
bool ReadArray(const json& g, const char* const (&keys)[N], std::array<uint64, N>& out, std::string& error)
{
	for (size_t i = 0; i < N; ++i) {
		if (!ReadCount(g, keys[i], out[i], error)) {
			return false;
		}
	}
	return true;
}

template <size_t N>
void AddArray(std::array<uint64, N>& to, const std::array<uint64, N>& from)
{
	for (size_t i = 0; i < N; ++i) {
		to[i] += from[i];
	}
}

template <size_t N>
uint64 Sum(const std::array<uint64, N>& a)
{
	uint64 s = 0;
	for (auto v : a) {
		s += v;
	}
	return s;
}

} // namespace

// --- LatencyHistogram ---

void LatencyHistogram::Add(uint64 ms)
{
	size_t i = 0;
	while (i < kBoundsMs.size() && ms > kBoundsMs[i]) {
		++i;
	}
	++m_buckets[i];
	m_min_ms = m_count ? std::min(m_min_ms, ms) : ms;
	m_max_ms = std::max(m_max_ms, ms);
	m_sum_ms += ms;
	++m_count;
}

void LatencyHistogram::Merge(const LatencyHistogram& o)
{
	if (!o.m_count) {
		return;
	}
	for (size_t i = 0; i < kBuckets; ++i) {
		m_buckets[i] += o.m_buckets[i];
	}
	m_min_ms = m_count ? std::min(m_min_ms, o.m_min_ms) : o.m_min_ms;
	m_max_ms = std::max(m_max_ms, o.m_max_ms);
	m_sum_ms += o.m_sum_ms;
	m_count += o.m_count;
}

uint64 LatencyHistogram::Percentile(double p) const
{
	if (!m_count) {
		return 0;
	}
	p                  = std::clamp(p, 0.0, 1.0);
	const uint64 rank  = std::max<uint64>(1, static_cast<uint64>(std::ceil(p * static_cast<double>(m_count))));
	uint64       seen  = 0;
	uint64       bound = m_max_ms;
	for (size_t i = 0; i < kBuckets; ++i) {
		seen += m_buckets[i];
		if (seen >= rank) {
			bound = i < kBoundsMs.size() ? kBoundsMs[i] : m_max_ms;
			break;
		}
	}
	// a histogram read from another build has no buckets: the count is there but nothing is found; max stands in
	return std::clamp(bound, m_min_ms, m_max_ms);
}

json LatencyHistogram::ToJson() const
{
	json bounds  = json::array();
	json buckets = json::array();
	for (auto b : kBoundsMs) {
		bounds.push_back(b);
	}
	for (auto c : m_buckets) {
		buckets.push_back(c);
	}
	return json{
		{"count", m_count},
		{"sum_ms", m_sum_ms},
		{"min_ms", MinMs()},
		{"max_ms", m_max_ms},
		{"mean_ms", m_count ? m_sum_ms / m_count : 0},
		{"p50_ms", Percentile(0.50)},
		{"p99_ms", Percentile(0.99)},
		{"bounds_ms", bounds},
		{"buckets", buckets},
	};
}

bool LatencyHistogram::FromJson(const json& j, LatencyHistogram& out, std::string& error)
{
	out = LatencyHistogram{};
	if (!j.is_object()) {
		error = "the histogram is not an object";
		return false;
	}
	if (!ReadCount(j, "count", out.m_count, error) || !ReadCount(j, "sum_ms", out.m_sum_ms, error) ||
		!ReadCount(j, "min_ms", out.m_min_ms, error) || !ReadCount(j, "max_ms", out.m_max_ms, error)) {
		return false;
	}
	bool same_bounds = j.contains("bounds_ms") && j["bounds_ms"].is_array() && j["bounds_ms"].size() == kBoundsMs.size();
	for (size_t i = 0; same_bounds && i < kBoundsMs.size(); ++i) {
		const auto& b = j["bounds_ms"][i];
		same_bounds   = b.is_number_integer() && b.get<int64_t>() == static_cast<int64_t>(kBoundsMs[i]);
	}
	if (same_bounds && j.contains("buckets") && j["buckets"].is_array() && j["buckets"].size() == kBuckets) {
		uint64 total = 0;
		for (size_t i = 0; i < kBuckets; ++i) {
			const auto& c = j["buckets"][i];
			if (!c.is_number_integer() || c.get<int64_t>() < 0) {
				error = "a histogram bucket is not a non-negative integer";
				return false;
			}
			out.m_buckets[i] = static_cast<uint64>(c.get<int64_t>());
			total += out.m_buckets[i];
		}
		if (total != out.m_count) {
			error = "the histogram's buckets do not add up to its count";
			return false;
		}
	}
	return true;
}

bool LatencyHistogram::operator==(const LatencyHistogram& o) const
{
	return m_buckets == o.m_buckets && m_count == o.m_count && m_sum_ms == o.m_sum_ms && MinMs() == o.MinMs() &&
		   m_max_ms == o.m_max_ms;
}

// --- Metrics ---

void Metrics::CountOffer(uint8 why)
{
	++offers[Slot<6>(why)];
	++changes;
}

void Metrics::CountHello(uint32 flags)
{
	++hellos;
	bool any = false;
	for (uint8 b = 0; b < hello_flags.size(); ++b) {
		if (flags & (1u << b)) {
			++hello_flags[b];
			any = true;
		}
	}
	if (!any) {
		++hello_no_flag;
	}
	++changes;
}

void Metrics::CountHelloDropped()
{
	++hellos_dropped;
	++changes;
}

void Metrics::CountAccepted(uint8 kase)
{
	++accepted[Slot<5>(kase)];
	++changes;
}

void Metrics::CountRefused(uint16 reason)
{
	++refused[Slot<9>(reason)];
	++changes;
}

void Metrics::CountResync(uint32 reason, uint32 records, uint64 bytes)
{
	++resyncs[Slot<7>(reason)];
	resync_records += records;
	resync_bytes += bytes;
	++changes;
}

void Metrics::CountHold()
{
	++holds;
	++changes;
}

void Metrics::CountHoldRanOut()
{
	++holds_ran_out;
	++changes;
}

void Metrics::CountBufferOverflow()
{
	++buffer_overflows;
	++changes;
}

void Metrics::CountBufferTrim()
{
	++buffer_trims;
	++changes;
}

void Metrics::CountSilence(uint64 ms)
{
	silence_to_resync_end.Add(ms);
	++changes;
}

void Metrics::Merge(const Metrics& o)
{
	AddArray(offers, o.offers);
	hellos += o.hellos;
	hellos_dropped += o.hellos_dropped;
	AddArray(hello_flags, o.hello_flags);
	hello_no_flag += o.hello_no_flag;
	AddArray(accepted, o.accepted);
	AddArray(refused, o.refused);
	AddArray(resyncs, o.resyncs);
	resync_records += o.resync_records;
	resync_bytes += o.resync_bytes;
	holds += o.holds;
	holds_ran_out += o.holds_ran_out;
	buffer_overflows += o.buffer_overflows;
	buffer_trims += o.buffer_trims;
	silence_to_resync_end.Merge(o.silence_to_resync_end);
	changes += o.changes;
}

uint64 Metrics::Offers() const { return Sum(offers); }
uint64 Metrics::Accepted() const { return Sum(accepted); }
uint64 Metrics::Refused() const { return Sum(refused); }
uint64 Metrics::Resyncs() const { return Sum(resyncs); }

json Metrics::ToJson() const
{
	json flags = json::object();
	for (size_t b = 0; b < hello_flags.size(); ++b) {
		flags[kFlagKeys[b]] = hello_flags[b];
	}
	flags["none"] = hello_no_flag;

	json rs       = GroupJson(resyncs, kResyncKeys);
	rs["records"] = resync_records;
	rs["bytes"]   = resync_bytes;

	return json{
		{"format", kMetricsFormat},
		{"offers", GroupJson(offers, kOfferKeys)},
		{"hellos", json{{"total", hellos}, {"dropped", hellos_dropped}, {"flags", flags}}},
		{"accepted", GroupJson(accepted, kAcceptedKeys)},
		{"refused", GroupJson(refused, kRefusedKeys)},
		{"resyncs", rs},
		{"holds", json{{"started", holds}, {"ran_out", holds_ran_out}}},
		{"buffer", json{{"overflows", buffer_overflows}, {"trims", buffer_trims}}},
		{"silence_to_resync_end", silence_to_resync_end.ToJson()},
	};
}

bool Metrics::FromJson(const json& j, Metrics& out, std::string& error)
{
	out = Metrics{};
	if (!j.is_object()) {
		error = "the counters are not an object";
		return false;
	}
	const json* g = nullptr;
	if (!ReadGroup(j, "offers", g, error) || !ReadArray(*g, kOfferKeys, out.offers, error)) {
		return false;
	}
	if (!ReadGroup(j, "hellos", g, error) || !ReadCount(*g, "total", out.hellos, error) ||
		!ReadCount(*g, "dropped", out.hellos_dropped, error)) {
		return false;
	}
	const json* f = nullptr;
	if (!ReadGroup(*g, "flags", f, error) || !ReadArray(*f, kFlagKeys, out.hello_flags, error) ||
		!ReadCount(*f, "none", out.hello_no_flag, error)) {
		return false;
	}
	if (!ReadGroup(j, "accepted", g, error) || !ReadArray(*g, kAcceptedKeys, out.accepted, error)) {
		return false;
	}
	if (!ReadGroup(j, "refused", g, error) || !ReadArray(*g, kRefusedKeys, out.refused, error)) {
		return false;
	}
	if (!ReadGroup(j, "resyncs", g, error) || !ReadArray(*g, kResyncKeys, out.resyncs, error) ||
		!ReadCount(*g, "records", out.resync_records, error) || !ReadCount(*g, "bytes", out.resync_bytes, error)) {
		return false;
	}
	if (!ReadGroup(j, "holds", g, error) || !ReadCount(*g, "started", out.holds, error) ||
		!ReadCount(*g, "ran_out", out.holds_ran_out, error)) {
		return false;
	}
	if (!ReadGroup(j, "buffer", g, error) || !ReadCount(*g, "overflows", out.buffer_overflows, error) ||
		!ReadCount(*g, "trims", out.buffer_trims, error)) {
		return false;
	}
	if (j.contains("silence_to_resync_end") &&
		!LatencyHistogram::FromJson(j["silence_to_resync_end"], out.silence_to_resync_end, error)) {
		return false;
	}
	return true;
}

bool Metrics::SameCounts(const Metrics& o) const
{
	return offers == o.offers && hellos == o.hellos && hellos_dropped == o.hellos_dropped &&
		   hello_flags == o.hello_flags && hello_no_flag == o.hello_no_flag && accepted == o.accepted &&
		   refused == o.refused && resyncs == o.resyncs && resync_records == o.resync_records &&
		   resync_bytes == o.resync_bytes && holds == o.holds && holds_ran_out == o.holds_ran_out &&
		   buffer_overflows == o.buffer_overflows && buffer_trims == o.buffer_trims &&
		   silence_to_resync_end == o.silence_to_resync_end;
}

// --- Reports ---

json ZoneReportJson(const ZoneReport& r)
{
	json out{
		{"op", kMetricsOp},
		{"format", kMetricsFormat},
		{"zone", r.zone},
		{"zone_id", r.zone_id},
		{"instance_id", r.instance_id},
		{"since", r.since},
		{"at", r.at},
		{"counters", r.counters.ToJson()},
	};
	if (r.has_ruleset_id) out["ruleset_id"] = r.ruleset_id;
	return out;
}

bool ParseZoneReport(const json& body, ZoneReport& out, std::string& error)
{
	out = ZoneReport{};
	if (!body.is_object()) {
		error = "the report is not an object";
		return false;
	}
	if (!body.contains("format") || !body["format"].is_number_integer() || body["format"].get<int64_t>() < 1) {
		error = "no format";
		return false;
	}
	if (!body.contains("counters")) {
		error = "no counters";
		return false;
	}
	auto num = [&body](const char* key, int64_t& v) {
		if (!body.contains(key) || !body[key].is_number_integer()) {
			return false;
		}
		v = body[key].get<int64_t>();
		return true;
	};
	int64_t zone_id = 0, instance_id = 0, since = 0, at = 0;
	if (!num("zone_id", zone_id) || zone_id < 0 || zone_id > 0xffffffffLL || !num("instance_id", instance_id) ||
		instance_id < 0 || instance_id > 0xffff || !num("since", since) || !num("at", at)) {
		error = "zone_id, instance_id, since and at must be integers in range";
		return false;
	}
	out.zone        = body.contains("zone") && body["zone"].is_string() ? body["zone"].get<std::string>() : "";
	out.zone_id     = static_cast<uint32>(zone_id);
	out.instance_id = static_cast<uint16>(instance_id);
	if (body.contains("ruleset_id")) {
		if (!body["ruleset_id"].is_number_integer() || body["ruleset_id"].get<int64_t>() < 0 ||
			body["ruleset_id"].get<int64_t>() > std::numeric_limits<int32>::max()) {
			error = "ruleset_id must be a non-negative 32-bit integer";
			return false;
		}
		out.has_ruleset_id = true;
		out.ruleset_id = body["ruleset_id"].get<int32>();
	}
	out.since       = since;
	out.at          = at;
	return Metrics::FromJson(body["counters"], out.counters, error);
}

json UnloadedReportJson()
{
	return json{{"op", kMetricsOp}, {"format", kMetricsFormat}, {"unloaded", true}};
}

bool IsUnloadedReport(const json& body)
{
	return body.is_object() && body.contains("unloaded") && body["unloaded"].is_boolean() &&
		   body["unloaded"].get<bool>();
}

uint64 SilenceStartMs(uint64 now_ms, uint64 last_recv_ms, uint32 hello_flags, uint32 silence_ms)
{
	uint64 start = last_recv_ms ? std::min(last_recv_ms, now_ms) : now_ms;
	if (hello_flags & 0x2u) { // bit 1: the client resumed on silence
		const uint64 heard = now_ms > silence_ms ? now_ms - silence_ms : 0;
		start              = std::min(start, heard);
	}
	return start;
}

bool ReportStore::Accept(uint32 zone_server_id, json body, int64 now, std::string& error, ZoneReport* parsed)
{
	if (IsUnloadedReport(body)) {
		m_reports.erase(zone_server_id);
		if (parsed) {
			*parsed = ZoneReport{};
		}
		return true;
	}
	ZoneReport r;
	if (!ParseZoneReport(body, r, error)) {
		return false;
	}
	body["zone_server_id"]     = zone_server_id;
	body["received"]           = now;
	m_reports[zone_server_id]  = std::move(body);
	if (parsed) {
		*parsed = std::move(r);
	}
	return true;
}

void ReportStore::Gone(uint32 zone_server_id)
{
	m_reports.erase(zone_server_id);
}

json ReportStore::Json(int64 now) const
{
	auto zones = json::array();
	for (const auto& [id, report] : m_reports) {
		zones.push_back(report);
	}
	return json{{"op", kMetricsOp}, {"at", now}, {"zones", zones}};
}

ApiAnswer ClusterResumePrecheck(const std::string& zone, bool world_connected)
{
	ApiAnswer a;
	if (!zone.empty() && !hs::control::protocol::ValidShortName(zone)) {
		a.status  = 400;
		a.code    = "invalid";
		a.message = "zone is a zone short name";
	}
	else if (!world_connected) {
		a.status  = 503;
		a.code    = "world_not_connected";
		a.message = "world is not connected to hs-control";
	}
	return a;
}

ApiAnswer ClusterResumeReply(
	bool answered, bool ok, const std::string& status_name, const json& world_body, const std::string& error,
	int64 now, const std::string& zone
)
{
	ApiAnswer a;
	if (!answered) {
		a.status  = 503;
		a.code    = "world_not_connected";
		a.message = "world did not answer: " + error;
	}
	else if (!ok) {
		// a world built before C5-8 answers unknown op
		const std::string msg = world_body.is_object() && world_body.contains("message") && world_body["message"].is_string()
			? world_body["message"].get<std::string>() : std::string();
		a.status  = 502;
		a.code    = "world_refused";
		a.message = "world answered " + status_name + ": " + msg;
	}
	else {
		a.status = 200;
		a.body   = ClusterResume(world_body, now, zone);
	}
	return a;
}

json ClusterResume(const json& world_reply, int64 now, const std::string& zone)
{
	json    zones   = json::array();
	Metrics total;
	int     skipped = 0;
	if (world_reply.contains("zones") && world_reply["zones"].is_array()) {
		for (const auto& z : world_reply["zones"]) {
			ZoneReport  r;
			std::string error;
			if (!ParseZoneReport(z, r, error)) {
				++skipped;
				continue;
			}
			if (!zone.empty() && r.zone != zone) {
				continue;
			}
			total.Merge(r.counters);
			const auto id = z.contains("zone_server_id") && z["zone_server_id"].is_number_integer()
				? z["zone_server_id"].get<int64_t>() : 0;
			// age on world's clock alone when it is world's form (world's "at" less "received")
			const bool  worlds   = z.contains("received") && z["received"].is_number_integer() &&
				world_reply.contains("at") && world_reply["at"].is_number_integer();
			const int64 received = worlds ? z["received"].get<int64_t>() : r.at;
			const int64 base     = worlds ? world_reply["at"].get<int64_t>() : now;
			zones.push_back(json{
				{"zone_server_id", id},
				{"zone", r.zone},
				{"zone_id", r.zone_id},
				{"instance_id", r.instance_id},
				{"ruleset_id", r.has_ruleset_id ? json(r.ruleset_id) : json(nullptr)},
				{"since", r.since},
				{"at", r.at},
				{"received", received},
				{"age_s", std::max<int64>(0, base - received)},
				{"counters", r.counters.ToJson()},
			});
		}
	}
	return json{{"at", now}, {"zones", zones}, {"total", total.ToJson()}, {"skipped", skipped}};
}

const char* OfferKey(uint8 why) { return kOfferKeys[Slot<6>(why)]; }
const char* AcceptedKey(uint8 kase) { return kAcceptedKeys[Slot<5>(kase)]; }
const char* RefusedKey(uint16 reason) { return kRefusedKeys[Slot<9>(reason)]; }
const char* ResyncKey(uint32 reason) { return kResyncKeys[Slot<7>(reason)]; }
const char* HelloFlagKey(uint8 bit) { return bit < 4 ? kFlagKeys[bit] : "?"; }

} // namespace hs::resume
