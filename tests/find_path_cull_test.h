#pragma once
// Slice H5-3a (docs/server/zone-hosts.md 3.9): the /find path cull, which runs on a libuv pool thread with the
// zone's map captured on the zone thread. A stand-in map: points on the x axis, and a wall that blocks line of sight
// across it. The live stand-in (#show proximity) sends a short path, so these are the cases that reach the culling.

#include "common/eq_packet_structs.h"
#include "cppunit/cpptest.h"
#include "zone/find_path_cull.h"

#include <any>
#include <memory>
#include <thread>
#include <vector>

namespace find_path_cull_test {

// sight is blocked between two points on either side of x = wall_x
struct WallMap {
	float wall_x = 1e9f;
	int   calls  = 0;
	bool  CheckLoS(const FindPerson_Point &a, const FindPerson_Point &b)
	{
		++calls;
		const float lo = a.x < b.x ? a.x : b.x;
		const float hi = a.x < b.x ? b.x : a.x;
		return !(lo < wall_x && wall_x < hi);
	}
};

inline std::vector<FindPerson_Point> Line(int n)
{
	std::vector<FindPerson_Point> points;
	for (int i = 0; i < n; ++i) {
		FindPerson_Point p{};
		p.x = static_cast<float>(i);
		p.y = 0.0f;
		p.z = 0.0f;
		points.push_back(p);
	}
	return points;
}

inline std::vector<int> Xs(const std::vector<FindPerson_Point> &points)
{
	std::vector<int> xs;
	for (const auto &p : points) {
		xs.push_back(static_cast<int>(p.x));
	}
	return xs;
}

inline size_t Cull(WallMap &map, std::vector<FindPerson_Point> &points)
{
	return hs::CullFindPath(points, [&map](const FindPerson_Point &a, const FindPerson_Point &b) {
		return map.CheckLoS(a, b);
	});
}

} // namespace find_path_cull_test

class FindPathCullTest : public Test::Suite {
public:
	FindPathCullTest()
	{
		TEST_ADD(FindPathCullTest::ShortPathUntouchedTest);
		TEST_ADD(FindPathCullTest::OpenGroundCullsTo35Test);
		TEST_ADD(FindPathCullTest::NoSightNoCullTest);
		TEST_ADD(FindPathCullTest::WallKeepsCornersTest);
		TEST_ADD(FindPathCullTest::OnPoolThreadAfterReloadTest);
	}

private:
	// under 36 points the map is never read (what the live #show proximity stand-in exercises)
	void ShortPathUntouchedTest()
	{
		using namespace find_path_cull_test;
		WallMap map;
		auto    points = Line(35);
		TEST_ASSERT_EQUALS(Cull(map, points), (size_t) 0);
		TEST_ASSERT_EQUALS(points.size(), (size_t) 35);
		TEST_ASSERT_EQUALS(map.calls, 0);
		std::vector<FindPerson_Point> empty;
		TEST_ASSERT_EQUALS(Cull(map, empty), (size_t) 0);
	}

	// everything in sight: points after the first are dropped until 35 are left, the ends are kept
	void OpenGroundCullsTo35Test()
	{
		using namespace find_path_cull_test;
		WallMap map;
		auto    points = Line(50);
		TEST_ASSERT_EQUALS(Cull(map, points), (size_t) 15);
		TEST_ASSERT_EQUALS(points.size(), (size_t) 35);
		auto xs = Xs(points);
		TEST_ASSERT_EQUALS(xs.front(), 0);
		TEST_ASSERT_EQUALS(xs[1], 16);
		TEST_ASSERT_EQUALS(xs.back(), 49);
	}

	// nothing in sight (a wall between every pair): nothing is dropped, every point is tried once
	void NoSightNoCullTest()
	{
		using namespace find_path_cull_test;
		struct Blind {
			int calls = 0;
		} blind;
		auto points = Line(40);
		auto culled = hs::CullFindPath(points, [&blind](const FindPerson_Point &, const FindPerson_Point &) {
			++blind.calls;
			return false;
		});
		TEST_ASSERT_EQUALS(culled, (size_t) 0);
		TEST_ASSERT_EQUALS(points.size(), (size_t) 40);
		TEST_ASSERT_EQUALS(blind.calls, 38);
	}

	// a wall at x = 10.5: the cull runs up to it, keeps the points either side, then carries on past it
	void WallKeepsCornersTest()
	{
		using namespace find_path_cull_test;
		WallMap map;
		map.wall_x  = 10.5f;
		auto points = Line(60);
		TEST_ASSERT_EQUALS(Cull(map, points), (size_t) 25);
		std::vector<int> want = {0, 10, 11};
		for (int x = 28; x < 60; ++x) {
			want.push_back(x);
		}
		TEST_ASSERT(Xs(points) == want);
		// no segment left in the path crosses the wall except the one the path must take
		int crossings = 0;
		for (size_t i = 0; i + 1 < points.size(); ++i) {
			crossings += map.CheckLoS(points[i], points[i + 1]) ? 0 : 1;
		}
		TEST_ASSERT_EQUALS(crossings, 1);
	}

	// as SendPathPacket hands it over: the map is captured as a shared_ptr<const> on the zone thread, the zone drops
	// its own (#reload maps) before the pool thread runs, and the work comes back through std::any
	void OnPoolThreadAfterReloadTest()
	{
		using namespace find_path_cull_test;
		struct ConstWallMap {
			float wall_x;
			bool  CheckLoS(const FindPerson_Point &a, const FindPerson_Point &b) const
			{
				return WallMap{wall_x, 0}.CheckLoS(a, b);
			}
		};
		struct Work {
			std::vector<FindPerson_Point> points;
			size_t                        culled = 0;
		};
		auto zonemap = std::make_shared<const ConstWallMap>(ConstWallMap{10.5f});
		std::shared_ptr<const ConstWallMap> map = zonemap;
		std::any data(Work{Line(60), 0});
		zonemap.reset(); // #reload maps on the zone thread
		std::any    result;
		std::thread pool([data, map, &result] {
			auto work   = std::any_cast<Work>(data);
			work.culled = hs::CullFindPath(work.points, [&map](const FindPerson_Point &a, const FindPerson_Point &b) {
				return map->CheckLoS(a, b);
			});
			result = work;
		});
		pool.join();
		const auto &work = std::any_cast<const Work &>(result);
		TEST_ASSERT_EQUALS(work.culled, (size_t) 25);
		TEST_ASSERT_EQUALS(work.points.size(), (size_t) 35);
	}
};
