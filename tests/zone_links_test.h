#pragma once

// The zone links for the map's zone finder (common/hailstone/zone_links.h, docs/server/hailstone-native.md
// section 2): the filter on fixed rows with a local content service, the 0x1439 bytes (as hailstone.lua wrote them
// and the client's decode_zone_links reads them), the request check, the limiter and the cache.

#include "common/content/world_content_service.h"
#include "common/hailstone/zone_links.h"
#include "cppunit/cpptest.h"

#include <string>
#include <vector>

class ZoneLinksTest : public Test::Suite {
public:
	ZoneLinksTest()
	{
		TEST_ADD(ZoneLinksTest::ExpansionTest);
		TEST_ADD(ZoneLinksTest::FlagsTest);
		TEST_ADD(ZoneLinksTest::RowsTest);
		TEST_ADD(ZoneLinksTest::ZonesTest);
		TEST_ADD(ZoneLinksTest::CapTest);
		TEST_ADD(ZoneLinksTest::EncodeTest);
		TEST_ADD(ZoneLinksTest::RequestTest);
		TEST_ADD(ZoneLinksTest::WindowTest);
		TEST_ADD(ZoneLinksTest::CacheTest);
	}

private:
	using Pair = std::pair<uint16, uint16>;

	static ContentFlags F(int16 min, int16 max, std::string on = "", std::string off = "")
	{
		return ContentFlags{min, max, std::move(on), std::move(off)};
	}

	static hs::zonelinks::PointRow P(uint32 from, uint32 to, ContentFlags f = F(-1, -1))
	{
		hs::zonelinks::PointRow p;
		p.from_zone = from;
		p.to_zone   = to;
		p.filter    = std::move(f);
		return p;
	}

	static hs::zonelinks::ZoneRow Z(uint32 id, ContentFlags f = F(-1, -1))
	{
		hs::zonelinks::ZoneRow z;
		z.id     = id;
		z.filter = std::move(f);
		return z;
	}

	static ContentFlagsRepository::ContentFlags Flag(const std::string& name, bool enabled)
	{
		auto f      = ContentFlagsRepository::NewEntity();
		f.flag_name = name;
		f.enabled   = enabled ? 1 : 0;
		return f;
	}

	static WorldContentService Ctx(int expansion)
	{
		WorldContentService ctx;
		ctx.SetCurrentExpansion(expansion);
		ctx.SetContentFlags({Flag("on_a", true), Flag("on_b", true), Flag("off_a", false)});
		return ctx;
	}

	void ExpansionTest()
	{
		auto ctx = Ctx(2); // Velious
		TEST_ASSERT(hs::zonelinks::Passes(F(-1, -1), ctx));
		TEST_ASSERT(hs::zonelinks::Passes(F(0, 2), ctx));
		TEST_ASSERT(hs::zonelinks::Passes(F(2, -1), ctx));
		TEST_ASSERT(!hs::zonelinks::Passes(F(3, -1), ctx)); // not yet
		TEST_ASSERT(!hs::zonelinks::Passes(F(-1, 1), ctx)); // retired
		auto all = Ctx(-1); // every expansion: 99, as the SQL filter
		TEST_ASSERT(hs::zonelinks::Passes(F(30, -1), all));
		TEST_ASSERT(!hs::zonelinks::Passes(F(0, 5), all));

		const std::vector<hs::zonelinks::ZoneRow> zones = {Z(1), Z(2), Z(3), Z(4, F(3, -1))};
		const std::vector<hs::zonelinks::PointRow> points = {P(1, 2), P(1, 3, F(3, -1)), P(2, 4), P(3, 1, F(-1, 2))};
		const auto l = hs::zonelinks::Filter(points, zones, ctx);
		TEST_ASSERT_EQUALS(l.expansion, 2);
		TEST_ASSERT(l.links == (std::vector<Pair>{{1, 2}, {3, 1}}));
		TEST_ASSERT(l.zones == (std::vector<uint16>{1, 2, 3}));
	}

	void FlagsTest()
	{
		auto ctx = Ctx(-1);
		TEST_ASSERT(hs::zonelinks::Passes(F(-1, -1, "on_a"), ctx));
		TEST_ASSERT(hs::zonelinks::Passes(F(-1, -1, "nope,on_b"), ctx));   // one of them enabled, as the SQL
		TEST_ASSERT(!hs::zonelinks::Passes(F(-1, -1, "off_a"), ctx));      // disabled
		TEST_ASSERT(!hs::zonelinks::Passes(F(-1, -1, "unknown"), ctx));    // not in the table: not enabled
		TEST_ASSERT(!hs::zonelinks::Passes(F(-1, -1, "on_"), ctx));        // whole names only
		TEST_ASSERT(hs::zonelinks::Passes(F(-1, -1, "", "off_a"), ctx));   // shown while off_a is disabled
		TEST_ASSERT(!hs::zonelinks::Passes(F(-1, -1, "", "on_a"), ctx));
		TEST_ASSERT(!hs::zonelinks::Passes(F(-1, -1, "", "unknown"), ctx)); // a flag not in the table is not disabled
		TEST_ASSERT(hs::zonelinks::Passes(F(-1, -1, "on_a", "off_a"), ctx));
		TEST_ASSERT(!hs::zonelinks::Passes(F(-1, -1, "on_a", "on_b"), ctx));
		// Names without case, as the zone's SQL REGEXP on a case-insensitive column: the map shows what it honours.
		TEST_ASSERT(hs::zonelinks::Passes(F(-1, -1, "On_A"), ctx));
		TEST_ASSERT(hs::zonelinks::Passes(F(-1, -1, "x,ON_B"), ctx));
		TEST_ASSERT(!hs::zonelinks::Passes(F(-1, -1, "OFF_A"), ctx));
		TEST_ASSERT(hs::zonelinks::Passes(F(-1, -1, "", "Off_A"), ctx));
		TEST_ASSERT(!hs::zonelinks::Passes(F(-1, -1, "", "ON_A"), ctx));
		TEST_ASSERT(!hs::zonelinks::Passes(F(-1, -1, "On_"), ctx)); // still whole names

		// The flag enabled in memory (the event scheduler's way) shows the link; disabled, it goes.
		const std::vector<hs::zonelinks::ZoneRow> zones = {Z(1), Z(9)};
		const std::vector<hs::zonelinks::PointRow> points = {P(1, 9, F(-1, -1, "probe"))};
		TEST_ASSERT(hs::zonelinks::Filter(points, zones, ctx).links.empty());
		auto flags = ctx.GetContentFlags();
		flags.push_back(Flag("probe", true));
		ctx.SetContentFlags(flags);
		TEST_ASSERT(hs::zonelinks::Filter(points, zones, ctx).links == (std::vector<Pair>{{1, 9}}));
	}

	void RowsTest()
	{
		auto ctx = Ctx(-1);
		const std::vector<hs::zonelinks::ZoneRow> zones = {Z(1), Z(2), Z(3), Z(70000), Z(5, F(-1, -1, "off_a"))};
		const std::vector<hs::zonelinks::PointRow> points = {
			P(2, 1), P(1, 2), P(1, 2), // a duplicate pair is kept once; sorted
			P(1, 1),                    // self link
			P(0, 2), P(2, 0),           // zone 0
			P(1, 70000), P(70000, 1),   // ids above 65535
			P(1, 4),                    // no zone row for the target: dropped, as the script's join
			P(4, 1),                    // nor for the zone it is in
			P(1, 5), P(5, 1),           // a zone the flags hide, either end
			P(3, 2, F(-1, -1, "off_a")), P(3, 2), // the first row fails, the second passes: kept
		};
		const auto l = hs::zonelinks::Filter(points, zones, ctx);
		TEST_ASSERT(l.links == (std::vector<Pair>{{1, 2}, {2, 1}, {3, 2}}));
	}

	void ZonesTest()
	{
		auto ctx = Ctx(2);
		// A zone with two version-0 rows passes when either does; zone 0 and ids above 65535 are left out.
		const std::vector<hs::zonelinks::ZoneRow> zones = {
			Z(7, F(5, -1)), Z(7), Z(3), Z(0), Z(65536), Z(65535), Z(4, F(-1, -1, "", "on_a"))
		};
		const auto l = hs::zonelinks::Filter({}, zones, ctx);
		TEST_ASSERT(l.links.empty());
		TEST_ASSERT(l.zones == (std::vector<uint16>{3, 7, 65535}));
	}

	void CapTest()
	{
		auto ctx = Ctx(-1);
		std::vector<hs::zonelinks::ZoneRow> zones;
		for (uint32 id = 1; id <= 300; ++id) {
			zones.push_back(Z(id));
		}
		std::vector<hs::zonelinks::PointRow> points;
		for (uint32 a = 300; a >= 1; --a) { // 300 x 299 = 89,700 pairs, given in reverse
			for (uint32 b = 1; b <= 300; ++b) {
				points.push_back(P(a, b));
			}
		}
		const auto l = hs::zonelinks::Filter(points, zones, ctx);
		TEST_ASSERT_EQUALS(l.links.size(), hs::zonelinks::kMaxLinks);
		TEST_ASSERT(l.links.front() == Pair(1, 2)); // the lowest pairs are kept
		TEST_ASSERT(l.links.back() < Pair(111, 1));
		TEST_ASSERT_EQUALS(l.zones.size(), 300u);
		const auto bytes = hs::zonelinks::Encode(l);
		TEST_ASSERT_EQUALS(bytes.size(), 12 + 4 * hs::zonelinks::kMaxLinks + 6 + 2 * 300);
	}

	void EncodeTest()
	{
		// The script's bytes for links 2->1 and 1->2 and zones 1, 2 at expansion -1 (WriteInt32 at 0, WriteInt16 at
		// 4, 6, the count at 8, each pair, then i16 expansion, u32 zone count and the zones), little-endian.
		auto ctx = Ctx(-1);
		const auto l = hs::zonelinks::Filter({P(2, 1), P(1, 2)}, {Z(2), Z(1)}, ctx);
		const std::string bytes = hs::zonelinks::Encode(l);
		const std::vector<uint8> want = {
			'H', 'S', 'Z', 'L', 1, 0, 0, 0, 2, 0, 0, 0, // magic, version 1, flags 0, two links
			1, 0, 2, 0, 2, 0, 1, 0,                     // 1->2, 2->1
			0xff, 0xff, 2, 0, 0, 0,                     // expansion -1, two zones
			1, 0, 2, 0,
		};
		TEST_ASSERT(bytes == std::string(want.begin(), want.end()));

		hs::zonelinks::Links none;
		none.expansion = 4;
		const std::vector<uint8> empty = {'H', 'S', 'Z', 'L', 1, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0};
		TEST_ASSERT(hs::zonelinks::Encode(none) == std::string(empty.begin(), empty.end()));
	}

	void RequestTest()
	{
		const std::vector<uint8> good = {'H', 'S', 'Z', 'L', 1, 0};
		TEST_ASSERT(hs::zonelinks::ValidRequest(good.data(), good.size()));
		const std::vector<uint8> later = {'H', 'S', 'Z', 'L', 2, 0, 7}; // version not checked; extra bytes fine
		TEST_ASSERT(hs::zonelinks::ValidRequest(later.data(), later.size()));
		TEST_ASSERT(!hs::zonelinks::ValidRequest(good.data(), 5));
		TEST_ASSERT(!hs::zonelinks::ValidRequest(nullptr, 6));
		const std::vector<uint8> wrong = {'H', 'S', 'Q', 'N', 1, 0};
		TEST_ASSERT(!hs::zonelinks::ValidRequest(wrong.data(), wrong.size()));
	}

	void WindowTest()
	{
		hs::zonelinks::RequestWindow w;
		TEST_ASSERT(w.Allow(1000));
		TEST_ASSERT(w.Allow(2000));
		TEST_ASSERT(!w.Allow(3000));
		TEST_ASSERT(w.FirstOver());
		TEST_ASSERT(!w.Allow(4000));
		TEST_ASSERT(!w.FirstOver());
		TEST_ASSERT(!w.Allow(60999)); // the window started at 1000
		TEST_ASSERT(w.Allow(61000));
		TEST_ASSERT(w.Allow(61001));
		TEST_ASSERT(!w.Allow(61002));
	}

	void CacheTest()
	{
		hs::zonelinks::Cache c;
		TEST_ASSERT(c.Stale());
		TEST_ASSERT(!c.Built());
		TEST_ASSERT(c.Set("a")); // the first build counts as a change
		TEST_ASSERT(!c.Stale());
		TEST_ASSERT(c.Built());
		c.MarkStale();
		TEST_ASSERT(c.Stale());
		TEST_ASSERT(!c.Set("a")); // rebuilt the same: nothing to push
		TEST_ASSERT(!c.Stale());
		TEST_ASSERT(c.Set("b"));
		TEST_ASSERT(c.Bytes() == "b");

		// A failed build keeps the last bytes and the stale mark, and is tried again only after kRetryMs.
		const uint32 t = 4000000000u; // near the wrap of the millisecond clock
		TEST_ASSERT(!c.MayBuild(t)); // not stale
		c.MarkStale();
		TEST_ASSERT(c.MayBuild(t));
		c.Failed(t);
		TEST_ASSERT(c.Stale());
		TEST_ASSERT(c.Bytes() == "b");
		TEST_ASSERT(!c.MayBuild(t + 1));
		TEST_ASSERT(!c.MayBuild(t + hs::zonelinks::kRetryMs - 1));
		TEST_ASSERT(c.MayBuild(t + hs::zonelinks::kRetryMs)); // wraps past 2^32
		TEST_ASSERT(!c.Set("b")); // the retry built the same: nothing to push
		c.MarkStale();
		TEST_ASSERT(c.MayBuild(t + 1)); // a good build clears the failure

		// A failure before any good build: nothing to answer with.
		hs::zonelinks::Cache first;
		first.Failed(0);
		TEST_ASSERT(!first.Built());
		TEST_ASSERT(first.Bytes().empty());
		TEST_ASSERT(!first.MayBuild(10));
		TEST_ASSERT(first.MayBuild(hs::zonelinks::kRetryMs));
		TEST_ASSERT(first.Set("a")); // the first good build counts as a change
	}
};
