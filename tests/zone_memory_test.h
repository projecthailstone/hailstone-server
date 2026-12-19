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

// Slice H5-9a (docs/server/zone-hosts.md H5-9a): a zone host boots the same zone again and again, so what one boot
// allocates must all come back at the zone's end. Wave 9's host grew about 1 MB per stop and start of freporte: the
// map's raycast mesh allocated its face normals twice and dropped the first buffer. These cases read the allocator's
// own count of bytes in use (hs::zonehost::ReadHeapStats, glibc's mallinfo2); in a sanitizer build (allocator
// "sanitizer", told at compile time: glibc does not see the sanitizer's allocator) they check only what does not need it.

#pragma once

#include "tests/cppunit/cpptest.h"

#include "zone/raycast_mesh.h"
#include "zone/zone_host.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

class ZoneMemoryTest : public Test::Suite {
	typedef void (ZoneMemoryTest::*TestFunction)(void);
public:
	ZoneMemoryTest()
	{
		TEST_ADD(ZoneMemoryTest::AllocatorNameTest);
		TEST_ADD(ZoneMemoryTest::HeapStatsTest);
		TEST_ADD(ZoneMemoryTest::RaycastMeshGivesBackEverythingTest);
		TEST_ADD(ZoneMemoryTest::RaycastMeshFaceNormalsOnFirstUseTest);
	}

private:
	// a flat grid of n x n quads (2 n^2 triangles) at z = 0
	static void MakeGrid(uint32_t n, std::vector<RmReal> &verts, std::vector<RmUint32> &indices)
	{
		verts.clear();
		indices.clear();
		for (uint32_t y = 0; y <= n; ++y) {
			for (uint32_t x = 0; x <= n; ++x) {
				verts.push_back(static_cast<RmReal>(x));
				verts.push_back(static_cast<RmReal>(y));
				verts.push_back(0.0f);
			}
		}
		const auto at = [n](uint32_t x, uint32_t y) { return y * (n + 1) + x; };
		for (uint32_t y = 0; y < n; ++y) {
			for (uint32_t x = 0; x < n; ++x) {
				indices.insert(indices.end(), {at(x, y), at(x + 1, y), at(x + 1, y + 1)});
				indices.insert(indices.end(), {at(x, y), at(x + 1, y + 1), at(x, y + 1)});
			}
		}
	}

	// glibc's numbers are the program's (not a sanitizer build, whose allocator glibc does not count)
	static bool HeapCounted() { return hs::zonehost::ReadHeapStats().allocator == "glibc"; }

	// The build decides which allocator is counted, at compile time: a sanitizer build never reports glibc's numbers
	// (mallinfo2 there is glibc's own idle arena: libasan intercepts only mallinfo, libtsan neither)
	void AllocatorNameTest()
	{
		const auto s = hs::zonehost::ReadHeapStats();
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
		const bool sanitized = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
		const bool sanitized = true;
#else
		const bool sanitized = false;
#endif
#else
		const bool sanitized = false;
#endif
		if (sanitized) {
			TEST_ASSERT(s.allocator == "sanitizer");
			TEST_ASSERT(s.in_use == 0 && s.free == 0 && s.mapped == 0);
			TEST_ASSERT(hs::zonehost::HeapStatsLine(s).find("allocator=sanitizer ") == 0);
		}
		else {
			TEST_ASSERT(s.allocator == "glibc" || s.allocator == "unknown");
			if (s.allocator == "glibc") {
				TEST_ASSERT(s.in_use > 0); // a running test binary holds heap
			}
		}
	}

	void HeapStatsTest()
	{
		const auto s = hs::zonehost::ReadHeapStats();
		TEST_ASSERT(s.rss_kb > 0);
		const std::string line = hs::zonehost::HeapStatsLine(s);
		TEST_ASSERT(line.find("allocator=") == 0);
		TEST_ASSERT(line.find(" rss_kb=") != std::string::npos);
		TEST_ASSERT(line.find(" in_use=") != std::string::npos);
		TEST_ASSERT(line.find(" free=") != std::string::npos);
		TEST_ASSERT(line.find(" mapped=") != std::string::npos);
		hs::zonehost::TrimHeap(); // may or may not give anything back; it must not fail
		if (!HeapCounted()) {
			return;
		}
		// 8 MB the program holds shows in in_use, and leaves it when freed
		constexpr size_t kBytes = 8u << 20;
		const uint64_t   before = hs::zonehost::ReadHeapStats().in_use;
		auto            *p      = static_cast<char *>(std::malloc(kBytes));
		TEST_ASSERT(p != nullptr);
		if (!p) {
			return;
		}
		// Keep the allocation observable even when the optimizer can elide malloc/free.
		static_cast<volatile char *>(p)[0] = 1;
		static_cast<volatile char *>(p)[kBytes - 1] = 1;
		const uint64_t held = hs::zonehost::ReadHeapStats().in_use;
		TEST_ASSERT(held >= before + kBytes);
		std::free(p);
		const uint64_t after = hs::zonehost::ReadHeapStats().in_use;
		TEST_ASSERT(after + kBytes / 2 < held);
	}

	// A map's mesh made and released leaves nothing allocated (H5-9a: stock leaked 12 bytes per triangle per load)
	void RaycastMeshGivesBackEverythingTest()
	{
		std::vector<RmReal>   verts;
		std::vector<RmUint32> indices;
		MakeGrid(200, verts, indices); // 80,000 triangles: the old leak was 960,000 bytes per mesh
		const RmUint32 tcount = static_cast<RmUint32>(indices.size() / 3);
		// one mesh first, so whatever the allocator sets up once is not counted
		createRaycastMesh(static_cast<RmUint32>(verts.size() / 3), verts.data(), tcount, indices.data())->release();
		const bool     counted = HeapCounted();
		const uint64_t before  = hs::zonehost::ReadHeapStats().in_use;
		for (int i = 0; i < 5; ++i) {
			RaycastMesh *rm =
				createRaycastMesh(static_cast<RmUint32>(verts.size() / 3), verts.data(), tcount, indices.data());
			TEST_ASSERT(rm != nullptr);
			if (!rm) {
				return;
			}
			rm->release();
		}
		if (!counted) {
			return;
		}
		const uint64_t after = hs::zonehost::ReadHeapStats().in_use;
		// five meshes: the old leak would be 4.8 MB; allow 256 KB of the test binary's own noise
		TEST_ASSERT(after < before + (256u << 10));
	}

	// The normals are still made when first asked for (a raycast that wants the hit's normal), and released with the mesh
	void RaycastMeshFaceNormalsOnFirstUseTest()
	{
		std::vector<RmReal>   verts;
		std::vector<RmUint32> indices;
		MakeGrid(100, verts, indices);
		const RmUint32 tcount = static_cast<RmUint32>(indices.size() / 3);
		const uint64_t before = hs::zonehost::ReadHeapStats().in_use;
		const bool     counted = HeapCounted();
		RaycastMesh   *rm =
			createRaycastMesh(static_cast<RmUint32>(verts.size() / 3), verts.data(), tcount, indices.data());
		TEST_ASSERT(rm != nullptr);
		if (!rm) {
			return;
		}
		const RmReal from[3] = {10.5f, 20.25f, 50.0f};
		const RmReal to[3]   = {10.5f, 20.25f, -50.0f};
		RmReal       hit[3]  = {0, 0, 0};
		RmReal       normal[3] = {0, 0, 0};
		RmReal       distance = 0;
		TEST_ASSERT(rm->raycast(from, to, hit, normal, &distance));
		TEST_ASSERT(std::fabs(hit[2]) < 0.001f);
		TEST_ASSERT(std::fabs(distance - 50.0f) < 0.01f);
		TEST_ASSERT(std::fabs(std::fabs(normal[2]) - 1.0f) < 0.001f); // the grid's plane: (0, 0, +-1)
		TEST_ASSERT(std::fabs(normal[0]) < 0.001f && std::fabs(normal[1]) < 0.001f);
		// a second ray reads the normals already made
		const RmReal from2[3] = {70.75f, 3.5f, 5.0f};
		const RmReal to2[3]   = {70.75f, 3.5f, -5.0f};
		TEST_ASSERT(rm->raycast(from2, to2, hit, normal, &distance));
		TEST_ASSERT(std::fabs(std::fabs(normal[2]) - 1.0f) < 0.001f);
		rm->release();
		if (counted) {
			TEST_ASSERT(hs::zonehost::ReadHeapStats().in_use < before + (256u << 10));
		}
	}
};
