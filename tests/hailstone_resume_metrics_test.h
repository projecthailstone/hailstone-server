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

// Resume metrics, slice C5-8 (docs/server/client-resume.md 18): each counter goes up on its own path and only
// there (offers by reason, hellos by flag, accepted by case, refused by reason, resyncs by reason with records and
// bytes, holds, buffer losses, the silence histogram); values outside the known ranges land in "other"; the JSON form
// and its totals; reading it back (also an older or newer build's); a zone's report; world's answer turned into
// GET cluster/resume's (sum, zone filter, a bad report skipped, the age on world's clock); world's report store
// (keyed by zone server, dropped when the zone server goes or its zone unloads); GET cluster/resume's status mapping
// (400, 503, 502, 200); the silence start (a silence hello counts at least the offer's silence); world.hello's
// resume_metrics capability. The zone's call sites are checked live (utils/hailstone_resume/smoke/metrics.sh); the
// BufferedStream loss hook in buffered_stream_test.

#include "common/hailstone/resume_metrics.h"
#include "common/hailstone/resume_hello.h"
#include "common/hailstone/resume_offer.h"
#include "common/hailstone_resume.h"
#include "common/hs_cluster.h"
#include "common/hs_control_protocol.h"

#include "cppunit/cpptest.h"

#include <string>

class HailstoneResumeMetricsTest : public Test::Suite {
	typedef void (HailstoneResumeMetricsTest::*TestFunction)(void);

public:
	HailstoneResumeMetricsTest()
	{
		TEST_ADD(HailstoneResumeMetricsTest::HistogramTest);
		TEST_ADD(HailstoneResumeMetricsTest::HistogramJsonTest);
		TEST_ADD(HailstoneResumeMetricsTest::CountPerPathTest);
		TEST_ADD(HailstoneResumeMetricsTest::OtherSlotTest);
		TEST_ADD(HailstoneResumeMetricsTest::JsonTest);
		TEST_ADD(HailstoneResumeMetricsTest::ReadBackTest);
		TEST_ADD(HailstoneResumeMetricsTest::MergeTest);
		TEST_ADD(HailstoneResumeMetricsTest::ReportTest);
		TEST_ADD(HailstoneResumeMetricsTest::ClusterTest);
		TEST_ADD(HailstoneResumeMetricsTest::StoreTest);
		TEST_ADD(HailstoneResumeMetricsTest::ApiTest);
		TEST_ADD(HailstoneResumeMetricsTest::SilenceStartTest);
		TEST_ADD(HailstoneResumeMetricsTest::HelloCapabilityTest);
	}

private:
	using json = nlohmann::json;

	void HistogramTest()
	{
		using hs::resume::LatencyHistogram;
		LatencyHistogram h;
		TEST_ASSERT_EQUALS(h.Percentile(0.5), (uint64) 0); // empty
		TEST_ASSERT_EQUALS(h.MinMs(), (uint64) 0);

		h.Add(2300); // one sample reads back exactly: the bucket's bound (2500) is cut to the max
		TEST_ASSERT_EQUALS(h.Percentile(0.5), (uint64) 2300);
		TEST_ASSERT_EQUALS(h.Percentile(0.99), (uint64) 2300);
		TEST_ASSERT_EQUALS(h.MinMs(), (uint64) 2300);

		// 100 samples: 98 at 400 ms, 2 at 12 s. p50 is the 500 ms bucket's bound; p99 (rank 99) the 15 s bucket's,
		// cut to the max seen
		LatencyHistogram g;
		for (int i = 0; i < 98; ++i) {
			g.Add(400);
		}
		g.Add(12000);
		g.Add(12000);
		TEST_ASSERT_EQUALS(g.Count(), (uint64) 100);
		TEST_ASSERT_EQUALS(g.Percentile(0.50), (uint64) 500);
		TEST_ASSERT_EQUALS(g.Percentile(0.98), (uint64) 500);
		TEST_ASSERT_EQUALS(g.Percentile(0.99), (uint64) 12000);
		TEST_ASSERT_EQUALS(g.MinMs(), (uint64) 400);
		TEST_ASSERT_EQUALS(g.MaxMs(), (uint64) 12000);
		TEST_ASSERT_EQUALS(g.SumMs(), (uint64) (98 * 400 + 24000));

		// a bound itself is in its bucket (upper bounds included); past 90 s is the last bucket
		LatencyHistogram b;
		b.Add(25);
		b.Add(26);
		b.Add(0);
		b.Add(200000);
		TEST_ASSERT_EQUALS(b.Buckets()[0], (uint64) 2);
		TEST_ASSERT_EQUALS(b.Buckets()[1], (uint64) 1);
		TEST_ASSERT_EQUALS(b.Buckets()[LatencyHistogram::kBuckets - 1], (uint64) 1);
		TEST_ASSERT_EQUALS(b.Percentile(1.0), (uint64) 200000);
		TEST_ASSERT_EQUALS(b.MinMs(), (uint64) 0);

		// merging adds the buckets and keeps the extremes
		LatencyHistogram m;
		m.Merge(h);
		m.Merge(g);
		m.Merge(LatencyHistogram{});
		TEST_ASSERT_EQUALS(m.Count(), (uint64) 101);
		TEST_ASSERT_EQUALS(m.MinMs(), (uint64) 400);
		TEST_ASSERT_EQUALS(m.MaxMs(), (uint64) 12000);
		TEST_ASSERT_EQUALS(m.SumMs(), h.SumMs() + g.SumMs());
	}

	void HistogramJsonTest()
	{
		using hs::resume::LatencyHistogram;
		LatencyHistogram h;
		h.Add(120);
		h.Add(3100);
		const json j = h.ToJson();
		TEST_ASSERT_EQUALS(j["count"].get<int>(), 2);
		TEST_ASSERT_EQUALS(j["min_ms"].get<int>(), 120);
		TEST_ASSERT_EQUALS(j["max_ms"].get<int>(), 3100);
		TEST_ASSERT_EQUALS(j["mean_ms"].get<int>(), 1610);
		TEST_ASSERT_EQUALS(j["p50_ms"].get<int>(), 200);
		TEST_ASSERT_EQUALS(j["p99_ms"].get<int>(), 3100);
		TEST_ASSERT_EQUALS(j["bounds_ms"].size(), LatencyHistogram::kBoundsMs.size());
		TEST_ASSERT_EQUALS(j["buckets"].size(), LatencyHistogram::kBuckets);

		LatencyHistogram back;
		std::string      error;
		TEST_ASSERT(LatencyHistogram::FromJson(j, back, error));
		TEST_ASSERT(back == h);

		// another build's bounds: the buckets are not read, the count and extremes are; a percentile falls back to max
		json other         = j;
		other["bounds_ms"] = json::array({1, 2, 3});
		TEST_ASSERT(LatencyHistogram::FromJson(other, back, error));
		TEST_ASSERT_EQUALS(back.Count(), (uint64) 2);
		TEST_ASSERT_EQUALS(back.Buckets()[0], (uint64) 0);
		TEST_ASSERT_EQUALS(back.Percentile(0.5), (uint64) 3100);

		// buckets that do not add up, a negative count, not an object: refused
		json bad          = j;
		bad["buckets"][0] = 5;
		TEST_ASSERT(!LatencyHistogram::FromJson(bad, back, error));
		bad          = j;
		bad["count"] = -1;
		TEST_ASSERT(!LatencyHistogram::FromJson(bad, back, error));
		TEST_ASSERT(!LatencyHistogram::FromJson(json::array(), back, error));
	}

	void CountPerPathTest()
	{
		using namespace hs::resume;
		Metrics m;
		TEST_ASSERT_EQUALS(m.changes, (uint64) 0);

		m.CountOffer(static_cast<uint8>(OfferWhy::ZoneIn));
		m.CountOffer(static_cast<uint8>(OfferWhy::Refresh));
		m.CountOffer(static_cast<uint8>(OfferWhy::Refresh));
		m.CountOffer(static_cast<uint8>(OfferWhy::Accepted));
		TEST_ASSERT_EQUALS(m.offers[1], (uint64) 1);
		TEST_ASSERT_EQUALS(m.offers[2], (uint64) 2);
		TEST_ASSERT_EQUALS(m.offers[4], (uint64) 1);
		TEST_ASSERT_EQUALS(m.Offers(), (uint64) 4);

		// a hello counts once in the total and once under each flag bit it carries; none: "none"
		m.CountHello(HAILSTONE_RESUME_HELLO_SILENCE);
		m.CountHello(HAILSTONE_RESUME_HELLO_SILENCE | HAILSTONE_RESUME_HELLO_OUT_OF_SESSION);
		m.CountHello(0);
		m.CountHelloDropped();
		TEST_ASSERT_EQUALS(m.hellos, (uint64) 3);
		TEST_ASSERT_EQUALS(m.hellos_dropped, (uint64) 1);
		TEST_ASSERT_EQUALS(m.hello_flags[0], (uint64) 0);
		TEST_ASSERT_EQUALS(m.hello_flags[1], (uint64) 2);
		TEST_ASSERT_EQUALS(m.hello_flags[2], (uint64) 1);
		TEST_ASSERT_EQUALS(m.hello_no_flag, (uint64) 1);

		m.CountAccepted(static_cast<uint8>(HelloCase::A1Connected));
		m.CountAccepted(static_cast<uint8>(HelloCase::A2Held));
		m.CountAccepted(static_cast<uint8>(HelloCase::A2Held));
		TEST_ASSERT_EQUALS(m.accepted[1], (uint64) 1);
		TEST_ASSERT_EQUALS(m.accepted[2], (uint64) 2);

		m.CountRefused(HAILSTONE_RESUME_REFUSED_SUPERSEDED);
		m.CountRefused(HAILSTONE_RESUME_REFUSED_UNKNOWN_FORMAT);
		TEST_ASSERT_EQUALS(m.refused[6], (uint64) 1);
		TEST_ASSERT_EQUALS(m.refused[8], (uint64) 1);

		m.CountResync(HAILSTONE_RESYNC_REASON_RECONNECT, 12, 4000);
		m.CountResync(HAILSTONE_RESYNC_REASON_AFK, 3, 500);
		TEST_ASSERT_EQUALS(m.resyncs[3], (uint64) 1);
		TEST_ASSERT_EQUALS(m.resyncs[4], (uint64) 1);
		TEST_ASSERT_EQUALS(m.resync_records, (uint64) 15);
		TEST_ASSERT_EQUALS(m.resync_bytes, (uint64) 4500);

		m.CountHold();
		m.CountHoldRanOut();
		m.CountBufferOverflow();
		m.CountBufferTrim();
		m.CountBufferTrim();
		m.CountSilence(1800);
		TEST_ASSERT_EQUALS(m.holds, (uint64) 1);
		TEST_ASSERT_EQUALS(m.holds_ran_out, (uint64) 1);
		TEST_ASSERT_EQUALS(m.buffer_overflows, (uint64) 1);
		TEST_ASSERT_EQUALS(m.buffer_trims, (uint64) 2);
		TEST_ASSERT_EQUALS(m.silence_to_resync_end.Count(), (uint64) 1);

		// every count moved `changes`, so the zone knows to report
		TEST_ASSERT_EQUALS(m.changes, (uint64) 21);
	}

	void OtherSlotTest()
	{
		using namespace hs::resume;
		Metrics m;
		m.CountOffer(0);
		m.CountOffer(9);
		m.CountAccepted(static_cast<uint8>(HelloCase::None));
		m.CountAccepted(77);
		m.CountRefused(0);
		m.CountRefused(9);
		m.CountResync(0, 0, 0);
		m.CountResync(7, 0, 0);
		m.CountHello(1u << 9); // an unknown flag bit: no known flag, so "none"
		TEST_ASSERT_EQUALS(m.offers[0], (uint64) 2);
		TEST_ASSERT_EQUALS(m.accepted[0], (uint64) 2);
		TEST_ASSERT_EQUALS(m.refused[0], (uint64) 2);
		TEST_ASSERT_EQUALS(m.resyncs[0], (uint64) 2);
		TEST_ASSERT_EQUALS(m.hello_no_flag, (uint64) 1);
		TEST_ASSERT_EQUALS(std::string(OfferKey(9)), std::string("other"));
		TEST_ASSERT_EQUALS(std::string(RefusedKey(HAILSTONE_RESUME_REFUSED_RATE_LIMITED)), std::string("rate_limited"));
		TEST_ASSERT_EQUALS(std::string(AcceptedKey(static_cast<uint8>(HelloCase::Placeholder))), std::string("placeholder"));
		TEST_ASSERT_EQUALS(std::string(ResyncKey(HAILSTONE_RESYNC_REASON_CLIENT)), std::string("client_asked"));
		TEST_ASSERT_EQUALS(std::string(HelloFlagKey(2)), std::string("out_of_session"));
	}

	static hs::resume::Metrics Sample()
	{
		using namespace hs::resume;
		Metrics m;
		m.CountOffer(static_cast<uint8>(OfferWhy::ZoneIn));
		m.CountOffer(static_cast<uint8>(OfferWhy::Gm));
		m.CountHello(HAILSTONE_RESUME_HELLO_MOVE);
		m.CountHelloDropped();
		m.CountAccepted(static_cast<uint8>(HelloCase::A1Connected));
		m.CountRefused(HAILSTONE_RESUME_REFUSED_EXPIRED);
		m.CountResync(HAILSTONE_RESYNC_REASON_RECONNECT, 7, 2048);
		m.CountHold();
		m.CountBufferOverflow();
		m.CountSilence(650);
		return m;
	}

	void JsonTest()
	{
		const json j = Sample().ToJson();
		TEST_ASSERT_EQUALS(j["format"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["offers"]["zone_in"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["offers"]["gm"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["offers"]["refresh"].get<int>(), 0);
		TEST_ASSERT_EQUALS(j["offers"]["total"].get<int>(), 2);
		TEST_ASSERT_EQUALS(j["hellos"]["total"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["hellos"]["dropped"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["hellos"]["flags"]["move"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["hellos"]["flags"]["none"].get<int>(), 0);
		TEST_ASSERT_EQUALS(j["accepted"]["A1"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["accepted"]["total"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["refused"]["expired"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["refused"]["total"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["resyncs"]["reconnect"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["resyncs"]["records"].get<int>(), 7);
		TEST_ASSERT_EQUALS(j["resyncs"]["bytes"].get<int>(), 2048);
		TEST_ASSERT_EQUALS(j["holds"]["started"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["holds"]["ran_out"].get<int>(), 0);
		TEST_ASSERT_EQUALS(j["buffer"]["overflows"].get<int>(), 1);
		TEST_ASSERT_EQUALS(j["silence_to_resync_end"]["p50_ms"].get<int>(), 650);
		// every reason has a key, so a dashboard shows zeros rather than gaps
		TEST_ASSERT_EQUALS(j["refused"].size(), (size_t) 10); // 8 reasons, other, total
		TEST_ASSERT_EQUALS(j["resyncs"].size(), (size_t) 10); // 6 reasons, other, total, records, bytes
	}

	void ReadBackTest()
	{
		using hs::resume::Metrics;
		const Metrics m = Sample();
		Metrics       back;
		std::string   error;
		TEST_ASSERT(Metrics::FromJson(m.ToJson(), back, error));
		TEST_ASSERT(back.SameCounts(m));

		// an older build's report (no buffer group, no histogram) reads with zeros; a newer one's extra keys are ignored
		json older = m.ToJson();
		older.erase("buffer");
		older.erase("silence_to_resync_end");
		older["offers"]["warp_drive"] = 5;
		older["newer_group"]          = json{{"x", 1}};
		TEST_ASSERT(Metrics::FromJson(older, back, error));
		TEST_ASSERT_EQUALS(back.buffer_overflows, (uint64) 0);
		TEST_ASSERT_EQUALS(back.silence_to_resync_end.Count(), (uint64) 0);
		TEST_ASSERT_EQUALS(back.offers[1], (uint64) 1);

		// totals are not read: they are sums
		json total_off               = m.ToJson();
		total_off["offers"]["total"] = 999;
		TEST_ASSERT(Metrics::FromJson(total_off, back, error));
		TEST_ASSERT_EQUALS(back.Offers(), (uint64) 2);

		// refused: a negative or text count, a group that is not an object, not an object at all
		json bad                = m.ToJson();
		bad["refused"]["expired"] = -1;
		TEST_ASSERT(!Metrics::FromJson(bad, back, error));
		bad                     = m.ToJson();
		bad["accepted"]["A2"]   = "two";
		TEST_ASSERT(!Metrics::FromJson(bad, back, error));
		bad                     = m.ToJson();
		bad["hellos"]           = 3;
		TEST_ASSERT(!Metrics::FromJson(bad, back, error));
		TEST_ASSERT(!Metrics::FromJson(json("x"), back, error));
	}

	void MergeTest()
	{
		using hs::resume::Metrics;
		Metrics a = Sample();
		Metrics b = Sample();
		b.CountSilence(5000);
		b.CountRefused(HAILSTONE_RESUME_REFUSED_RATE_LIMITED);
		Metrics sum;
		sum.Merge(a);
		sum.Merge(b);
		TEST_ASSERT_EQUALS(sum.Offers(), (uint64) 4);
		TEST_ASSERT_EQUALS(sum.hellos, (uint64) 2);
		TEST_ASSERT_EQUALS(sum.hello_flags[0], (uint64) 2);
		TEST_ASSERT_EQUALS(sum.Refused(), (uint64) 3);
		TEST_ASSERT_EQUALS(sum.refused[7], (uint64) 1);
		TEST_ASSERT_EQUALS(sum.resync_bytes, (uint64) 4096);
		TEST_ASSERT_EQUALS(sum.silence_to_resync_end.Count(), (uint64) 3);
		TEST_ASSERT_EQUALS(sum.silence_to_resync_end.MaxMs(), (uint64) 5000);
		TEST_ASSERT(!sum.SameCounts(a));
	}

	void ReportTest()
	{
		using namespace hs::resume;
		ZoneReport r;
		r.zone        = "qrg";
		r.zone_id     = 3;
		r.instance_id = 0;
		r.has_ruleset_id = true;
		r.ruleset_id = 21;
		r.since       = 1765800000;
		r.at          = 1765800100;
		r.counters    = Sample();
		const json j  = ZoneReportJson(r);
		TEST_ASSERT_EQUALS(j["op"].get<std::string>(), std::string(kMetricsOp));
		// the HsControl op hs-control asks world with has the same name
		TEST_ASSERT_EQUALS(std::string(hs::control::protocol::op::kResumeMetrics), std::string(kMetricsOp));

		ZoneReport  back;
		std::string error;
		TEST_ASSERT(ParseZoneReport(j, back, error));
		TEST_ASSERT_EQUALS(back.zone, std::string("qrg"));
		TEST_ASSERT_EQUALS(back.zone_id, (uint32) 3);
		TEST_ASSERT(back.has_ruleset_id);
		TEST_ASSERT_EQUALS(back.ruleset_id, 21);
		TEST_ASSERT_EQUALS(back.since, (int64) 1765800000);
		TEST_ASSERT_EQUALS(back.at, (int64) 1765800100);
		TEST_ASSERT(back.counters.SameCounts(r.counters));

		for (const char* drop : {"format", "counters", "zone_id", "at"}) {
			json bad = j;
			bad.erase(drop);
			TEST_ASSERT(!ParseZoneReport(bad, back, error));
		}
		json bad            = j;
		bad["instance_id"]  = 70000;
		TEST_ASSERT(!ParseZoneReport(bad, back, error));
		bad                 = j;
		bad["counters"]     = json::array();
		TEST_ASSERT(!ParseZoneReport(bad, back, error));
		bad = j;
		bad["ruleset_id"] = -1;
		TEST_ASSERT(!ParseZoneReport(bad, back, error));
		bad = j;
		bad["ruleset_id"] = "21";
		TEST_ASSERT(!ParseZoneReport(bad, back, error));
		// Older reports omit the optional field and remain valid.
		bad = j;
		bad.erase("ruleset_id");
		TEST_ASSERT(ParseZoneReport(bad, back, error));
		TEST_ASSERT(!back.has_ruleset_id);
	}

	void ClusterTest()
	{
		using namespace hs::resume;
		ZoneReport a;
		a.zone     = "qrg";
		a.zone_id  = 3;
		a.since    = 1000;
		a.at       = 1990;
		a.counters = Sample();
		ZoneReport b = a;
		b.zone       = "qeynos2";
		b.zone_id    = 2;
		b.has_ruleset_id = true;
		b.ruleset_id = 22;
		b.at         = 2000;
		b.counters.CountOffer(static_cast<uint8>(OfferWhy::Refresh));

		json ja              = ZoneReportJson(a);
		ja["zone_server_id"] = 4;
		ja["received"]       = 1991;
		json jb              = ZoneReportJson(b);
		jb["zone_server_id"] = 7;
		jb["received"]       = 2001;
		json world = {{"op", kMetricsOp}, {"at", 2005}, {"zones", json::array({ja, jb, json{{"op", kMetricsOp}}})}};

		const json all = ClusterResume(world, 2005);
		TEST_ASSERT_EQUALS(all["zones"].size(), (size_t) 2);
		TEST_ASSERT_EQUALS(all["skipped"].get<int>(), 1); // the report without fields
		TEST_ASSERT_EQUALS(all["zones"][0]["zone_server_id"].get<int>(), 4);
		// the age is world's "at" less "received" (world's clock), not hs-control's now less the zone's own "at"
		TEST_ASSERT_EQUALS(all["zones"][0]["age_s"].get<int>(), 14);
		TEST_ASSERT_EQUALS(all["zones"][1]["age_s"].get<int>(), 4);
		TEST_ASSERT_EQUALS(all["zones"][0]["ruleset_id"], json(nullptr));
		TEST_ASSERT_EQUALS(all["zones"][1]["ruleset_id"].get<int>(), 22);
		TEST_ASSERT_EQUALS(all["zones"][0]["received"].get<int>(), 1991);
		TEST_ASSERT_EQUALS(all["total"]["offers"]["total"].get<int>(), 5);
		TEST_ASSERT_EQUALS(all["total"]["offers"]["refresh"].get<int>(), 1);
		TEST_ASSERT_EQUALS(all["total"]["accepted"]["A1"].get<int>(), 2);
		TEST_ASSERT_EQUALS(all["total"]["silence_to_resync_end"]["count"].get<int>(), 2);
		TEST_ASSERT_EQUALS(all["at"].get<int>(), 2005);

		const json one = ClusterResume(world, 2005, "qeynos2");
		TEST_ASSERT_EQUALS(one["zones"].size(), (size_t) 1);
		TEST_ASSERT_EQUALS(one["zones"][0]["zone"].get<std::string>(), std::string("qeynos2"));
		TEST_ASSERT_EQUALS(one["total"]["offers"]["total"].get<int>(), 3);

		// nothing reported yet (or world before C5-8 with no zones key): empty, zeros
		const json none = ClusterResume(json{{"at", 1}}, 10);
		TEST_ASSERT_EQUALS(none["zones"].size(), (size_t) 0);
		TEST_ASSERT_EQUALS(none["total"]["offers"]["total"].get<int>(), 0);
		// hs-control's own clock does not enter world's form
		TEST_ASSERT_EQUALS(ClusterResume(world, 1000)["zones"][0]["age_s"].get<int>(), 14);
		// without "received" (not world's form) the age is now less the report's "at", never negative
		json bare = {{"zones", json::array({ZoneReportJson(a)})}};
		TEST_ASSERT_EQUALS(ClusterResume(bare, 2000)["zones"][0]["age_s"].get<int>(), 10);
		TEST_ASSERT_EQUALS(ClusterResume(bare, 1000)["zones"][0]["age_s"].get<int>(), 0);
	}

	void StoreTest()
	{
		using namespace hs::resume;
		ReportStore store;
		std::string error;
		ZoneReport  a;
		a.zone     = "qrg";
		a.zone_id  = 3;
		a.since    = 1000;
		a.at       = 1990;
		a.counters = Sample();
		ZoneReport b = a;
		b.zone       = "qeynos2";
		b.zone_id    = 2;

		// keyed by zone server id; "zone_server_id" and "received" added; answered in id order
		ZoneReport parsed;
		TEST_ASSERT(store.Accept(9, ZoneReportJson(b), 2000, error, &parsed));
		TEST_ASSERT_EQUALS(parsed.zone, std::string("qeynos2"));
		TEST_ASSERT(store.Accept(4, ZoneReportJson(a), 2001, error));
		json j = store.Json(2010);
		TEST_ASSERT_EQUALS(j["op"].get<std::string>(), std::string(kMetricsOp));
		TEST_ASSERT_EQUALS(j["at"].get<int>(), 2010);
		TEST_ASSERT_EQUALS(j["zones"].size(), (size_t) 2);
		TEST_ASSERT_EQUALS(j["zones"][0]["zone_server_id"].get<int>(), 4);
		TEST_ASSERT_EQUALS(j["zones"][0]["received"].get<int>(), 2001);
		TEST_ASSERT_EQUALS(j["zones"][1]["zone"].get<std::string>(), std::string("qeynos2"));
		TEST_ASSERT_EQUALS(ClusterResume(j, 0)["zones"][0]["age_s"].get<int>(), 9);

		// a newer report replaces the zone server's last one
		a.counters.CountOffer(static_cast<uint8>(OfferWhy::Gm));
		TEST_ASSERT(store.Accept(4, ZoneReportJson(a), 2005, error));
		TEST_ASSERT_EQUALS(store.Size(), (size_t) 2);
		TEST_ASSERT_EQUALS(store.Json(2010)["zones"][0]["counters"]["offers"]["gm"].get<int>(), 2); // Sample has one

		// a report that does not parse is refused and changes nothing
		json bad = ZoneReportJson(a);
		bad.erase("since");
		TEST_ASSERT(!store.Accept(4, bad, 2006, error));
		TEST_ASSERT(!error.empty());
		TEST_ASSERT(!store.Accept(5, json{{"op", kMetricsOp}}, 2006, error));
		TEST_ASSERT_EQUALS(store.Size(), (size_t) 2);
		TEST_ASSERT_EQUALS(store.Json(2010)["zones"][0]["received"].get<int>(), 2005);

		// the zone unloaded (it sleeps or the thread boots another zone): its report goes
		TEST_ASSERT(IsUnloadedReport(UnloadedReportJson()));
		TEST_ASSERT(!IsUnloadedReport(ZoneReportJson(a)));
		TEST_ASSERT(store.Accept(9, UnloadedReportJson(), 2007, error));
		TEST_ASSERT_EQUALS(store.Size(), (size_t) 1);
		TEST_ASSERT(store.Accept(9, UnloadedReportJson(), 2007, error)); // twice, or for a zone never seen: harmless

		// the zone server disconnected: its report goes
		store.Gone(4);
		store.Gone(77);
		TEST_ASSERT_EQUALS(store.Size(), (size_t) 0);
		TEST_ASSERT_EQUALS(store.Json(2010)["zones"].size(), (size_t) 0);
		TEST_ASSERT_EQUALS(ClusterResume(store.Json(2010), 0)["total"]["offers"]["total"].get<int>(), 0);
	}

	void ApiTest()
	{
		using namespace hs::resume;
		// before asking world
		auto p = ClusterResumePrecheck("", true);
		TEST_ASSERT_EQUALS(p.status, 0);
		TEST_ASSERT_EQUALS(ClusterResumePrecheck("qrg", true).status, 0);
		p = ClusterResumePrecheck("not a zone!", true);
		TEST_ASSERT_EQUALS(p.status, 400);
		TEST_ASSERT_EQUALS(p.code, std::string("invalid"));
		TEST_ASSERT_EQUALS(ClusterResumePrecheck("not a zone!", false).status, 400); // the request is bad either way
		p = ClusterResumePrecheck("qrg", false);
		TEST_ASSERT_EQUALS(p.status, 503);
		TEST_ASSERT_EQUALS(p.code, std::string("world_not_connected"));

		// world's reply
		auto r = ClusterResumeReply(false, false, "failed", json::object(), "timed out", 100, "");
		TEST_ASSERT_EQUALS(r.status, 503);
		TEST_ASSERT_EQUALS(r.code, std::string("world_not_connected"));
		TEST_ASSERT(r.message.find("timed out") != std::string::npos);
		r = ClusterResumeReply(true, false, "unknown op", json{{"op", "resume.metrics"}, {"message", "unknown op"}}, "", 100, "");
		TEST_ASSERT_EQUALS(r.status, 502); // a world built before C5-8
		TEST_ASSERT_EQUALS(r.code, std::string("world_refused"));
		TEST_ASSERT(r.message.find("unknown op") != std::string::npos);
		TEST_ASSERT_EQUALS(ClusterResumeReply(true, false, "failed", json::array(), "", 100, "").status, 502);

		ReportStore store;
		std::string error;
		ZoneReport  a;
		a.zone     = "qrg";
		a.zone_id  = 3;
		a.at       = 90;
		a.counters = Sample();
		TEST_ASSERT(store.Accept(4, ZoneReportJson(a), 95, error));
		r = ClusterResumeReply(true, true, "ok", store.Json(100), "", 100, "");
		TEST_ASSERT_EQUALS(r.status, 200);
		TEST_ASSERT_EQUALS(r.body["zones"].size(), (size_t) 1);
		TEST_ASSERT_EQUALS(r.body["zones"][0]["age_s"].get<int>(), 5);
		TEST_ASSERT_EQUALS(ClusterResumeReply(true, true, "ok", store.Json(100), "", 100, "qeynos2").body["zones"].size(), (size_t) 0);
	}

	void SilenceStartTest()
	{
		using hs::resume::SilenceStartMs;
		const uint32 silence = 2000, flag_silence = 0x2, flag_oos = 0x4;
		// the last datagram, when the hello was not sent on silence
		TEST_ASSERT_EQUALS(SilenceStartMs(10000, 9950, flag_oos, silence), (uint64) 9950);
		TEST_ASSERT_EQUALS(SilenceStartMs(10000, 9950, 0, silence), (uint64) 9950);
		// unknown last datagram: now
		TEST_ASSERT_EQUALS(SilenceStartMs(10000, 0, 0, silence), (uint64) 10000);
		// only the server-to-client direction lost: the client kept sending, yet heard nothing for its silence
		TEST_ASSERT_EQUALS(SilenceStartMs(10000, 9950, flag_silence, silence), (uint64) 8000);
		TEST_ASSERT_EQUALS(SilenceStartMs(10000, 0, flag_silence | flag_oos, silence), (uint64) 8000);
		// both directions lost earlier (an A2 hold): the earlier last datagram stands
		TEST_ASSERT_EQUALS(SilenceStartMs(70000, 5000, flag_silence, silence), (uint64) 5000);
		// a last datagram "after now" (another clock) is cut to now; no underflow near 0
		TEST_ASSERT_EQUALS(SilenceStartMs(10000, 12000, 0, silence), (uint64) 10000);
		TEST_ASSERT_EQUALS(SilenceStartMs(500, 0, flag_silence, silence), (uint64) 0);
	}

	void HelloCapabilityTest()
	{
		// world.hello's resume_metrics: a world built before C5-8 leaves it out (false), so a zone does not send it
		// reports it would warn about
		hs::cluster::WorldHello h, back;
		std::string             error;
		h.world_epoch = 3;
		TEST_ASSERT(hs::cluster::ParseHello(hs::cluster::HelloJson(h), back, error));
		TEST_ASSERT(!back.resume_metrics);
		h.resume_metrics = true;
		TEST_ASSERT(hs::cluster::ParseHello(hs::cluster::HelloJson(h), back, error));
		TEST_ASSERT(back.resume_metrics);
		TEST_ASSERT(hs::cluster::ParseHello(json{{"op", "world.hello"}, {"world_epoch", 1}}, back, error));
		TEST_ASSERT(!back.resume_metrics);
		TEST_ASSERT(!hs::cluster::ParseHello(json{{"op", "world.hello"}, {"world_epoch", 1}, {"resume_metrics", 1}}, back, error));
	}
};
