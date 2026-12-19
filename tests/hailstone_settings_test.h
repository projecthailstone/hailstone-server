#pragma once

// The native settings answer (common/hailstone/settings.h, docs/server/hailstone-native.md section 4): the
// request check, the flags, the status clamp, the reply's bytes (as hailstone.lua wrote them and the client's
// decode_hailstone_settings reads them) and the limiter.

#include "common/hailstone/settings.h"
#include "cppunit/cpptest.h"

#include <vector>

class HailstoneSettingsTest : public Test::Suite {
public:
	HailstoneSettingsTest()
	{
		TEST_ADD(HailstoneSettingsTest::RequestTest);
		TEST_ADD(HailstoneSettingsTest::FlagsTest);
		TEST_ADD(HailstoneSettingsTest::StatusTest);
		TEST_ADD(HailstoneSettingsTest::EncodeTest);
		TEST_ADD(HailstoneSettingsTest::WindowTest);
		TEST_ADD(HailstoneSettingsTest::ManagementOfferTest);
		TEST_ADD(HailstoneSettingsTest::SessionTest);
		TEST_ADD(HailstoneSettingsTest::BucketNumberTest);
		TEST_ADD(HailstoneSettingsTest::EnabledTest);
	}

private:
	void RequestTest()
	{
		const std::vector<uint8> good = {'N', 'M', 'S', 'P', 1, 0};
		TEST_ASSERT(hs::settings::ValidRequest(good.data(), good.size()));
		std::vector<uint8> longer = good;
		longer.push_back(9);
		TEST_ASSERT(hs::settings::ValidRequest(longer.data(), longer.size()));
		const std::vector<uint8> later = {'N', 'M', 'S', 'P', 2, 0}; // version not checked, as the script
		TEST_ASSERT(hs::settings::ValidRequest(later.data(), later.size()));
		TEST_ASSERT(!hs::settings::ValidRequest(good.data(), 5));
		TEST_ASSERT(!hs::settings::ValidRequest(nullptr, 6));
		const std::vector<uint8> wrong = {'N', 'M', 'S', 'Q', 1, 0};
		TEST_ASSERT(!hs::settings::ValidRequest(wrong.data(), wrong.size()));
	}

	void FlagsTest()
	{
		TEST_ASSERT_EQUALS(hs::settings::Flags(false), 4u);
		TEST_ASSERT_EQUALS(hs::settings::Flags(true), 12u);
		TEST_ASSERT_EQUALS(hs::settings::Flags(true) & HAILSTONE_SETTINGS_MANAGEMENT, 0u);
		TEST_ASSERT_EQUALS(hs::settings::Flags(false, true), 6u); // the script's flags for a GM with the window
		TEST_ASSERT_EQUALS(hs::settings::Flags(true, true), 14u);
	}

	void StatusTest()
	{
		TEST_ASSERT_EQUALS(hs::settings::ClampStatus(0), 0);
		TEST_ASSERT_EQUALS(hs::settings::ClampStatus(255), 255);
		TEST_ASSERT_EQUALS(hs::settings::ClampStatus(-2), 0);
		TEST_ASSERT_EQUALS(hs::settings::ClampStatus(32767), 32767);
		TEST_ASSERT_EQUALS(hs::settings::ClampStatus(40000), 32767);
	}

	void EncodeTest()
	{
		// The script's bytes for flags 4 + 8 and status 255: WriteInt32(0, magic), WriteInt16(4, 1),
		// WriteInt32(6, flags), WriteInt16(10, rank), little-endian.
		const auto r = hs::settings::Encode(hs::settings::Flags(true), hs::settings::ClampStatus(255));
		const std::vector<uint8> want = {'N', 'M', 'S', 'P', 1, 0, 12, 0, 0, 0, 255, 0};
		TEST_ASSERT(std::vector<uint8>(r.begin(), r.end()) == want);
		const auto z = hs::settings::Encode(hs::settings::Flags(false), 0);
		const std::vector<uint8> want0 = {'N', 'M', 'S', 'P', 1, 0, 4, 0, 0, 0, 0, 0};
		TEST_ASSERT(std::vector<uint8>(z.begin(), z.end()) == want0);
	}

	void WindowTest()
	{
		hs::settings::RequestWindow w;
		const uint32 t0 = 1000;
		for (uint32 i = 0; i < hs::settings::kMaxRequests; ++i) {
			TEST_ASSERT(w.Allow(t0 + i * 100));
			TEST_ASSERT(!w.FirstOver());
		}
		TEST_ASSERT(!w.Allow(t0 + 900)); // the sixth in the window
		TEST_ASSERT(w.FirstOver());
		TEST_ASSERT(!w.Allow(t0 + 1000));
		TEST_ASSERT(!w.FirstOver()); // logged once
		TEST_ASSERT(!w.Allow(t0 + 9999));
		TEST_ASSERT(w.Allow(t0 + 10000)); // a new window from here
		TEST_ASSERT(!w.FirstOver());
		for (uint32 i = 1; i < hs::settings::kMaxRequests; ++i) {
			TEST_ASSERT(w.Allow(t0 + 10000 + i));
		}
		TEST_ASSERT(!w.Allow(t0 + 10010));
		TEST_ASSERT(w.FirstOver());

		hs::settings::RequestWindow wrap; // the millisecond clock wraps
		TEST_ASSERT(wrap.Allow(0xFFFFFF00u));
		TEST_ASSERT(wrap.Allow(0x00000010u)); // 0x110 ms later: same window
		TEST_ASSERT(wrap.Allow(0x00002800u)); // past 10 s: a new window
	}

	void ManagementOfferTest()
	{
		// Slice N8c: bit 1 from the policy's [management] min_status (200 when unset), never below status 1
		TEST_ASSERT(hs::settings::OffersManagement(255, 200));
		TEST_ASSERT(hs::settings::OffersManagement(200, 200));
		TEST_ASSERT(!hs::settings::OffersManagement(199, 200));
		TEST_ASSERT(hs::settings::OffersManagement(1, 1));
		TEST_ASSERT(!hs::settings::OffersManagement(0, 1));
		TEST_ASSERT(!hs::settings::OffersManagement(-2, 1));
		TEST_ASSERT(!hs::settings::OffersManagement(255, std::nullopt)); // an unreadable min_status admits no one
		TEST_ASSERT_EQUALS(hs::settings::Flags(false, hs::settings::OffersManagement(255, 200)), 6u);
	}

	void SessionTest()
	{
		// OP_HailstoneSession 0x1442, 16 bytes: magic 'HSSS', u16 format 1, u16 0, u32 flags, u16 status, u16 0
		const auto r = hs::settings::EncodeSession(hs::settings::Flags(true, true), hs::settings::ClampStatus(255));
		const std::vector<uint8> want = {'H', 'S', 'S', 'S', 1, 0, 0, 0, 14, 0, 0, 0, 255, 0, 0, 0};
		TEST_ASSERT(std::vector<uint8>(r.begin(), r.end()) == want);
		const auto z = hs::settings::EncodeSession(hs::settings::Flags(false), hs::settings::ClampStatus(40000));
		const std::vector<uint8> want0 = {'H', 'S', 'S', 'S', 1, 0, 0, 0, 4, 0, 0, 0, 0xFF, 0x7F, 0, 0};
		TEST_ASSERT(std::vector<uint8>(z.begin(), z.end()) == want0);
		TEST_ASSERT_EQUALS(HAILSTONE_CAP_POLICY, 2u);
		TEST_ASSERT(HAILSTONE_CLIENT_CAPS_KNOWN & HAILSTONE_CAP_POLICY);
	}

	void BucketNumberTest()
	{
		// The script's tonumber(eq.get_data(...)), with its default for no number.
		TEST_ASSERT_EQUALS(hs::settings::BucketNumber("", 7), 7.0);
		TEST_ASSERT_EQUALS(hs::settings::BucketNumber("0", 7), 0.0);
		TEST_ASSERT_EQUALS(hs::settings::BucketNumber("1", 7), 1.0);
		TEST_ASSERT_EQUALS(hs::settings::BucketNumber(" 1 ", 7), 1.0);
		TEST_ASSERT_EQUALS(hs::settings::BucketNumber("1.0", 7), 1.0);
		TEST_ASSERT_EQUALS(hs::settings::BucketNumber("2", 7), 2.0);
		TEST_ASSERT_EQUALS(hs::settings::BucketNumber("on", 7), 7.0);
		TEST_ASSERT_EQUALS(hs::settings::BucketNumber("1x", 7), 7.0);
		TEST_ASSERT_EQUALS(hs::settings::BucketNumber("   ", 7), 7.0);
		TEST_ASSERT_EQUALS(hs::settings::BucketNumber("inf", 7), 7.0);
	}

	void EnabledTest()
	{
		// hailstone:enabled: unset answers (the default 1); 0 stops 0x1433 and 0x1442, as send_settings
		const auto enabled = [](const std::string& bucket) {
			return hs::settings::Answers(hs::settings::BucketNumber(bucket, hs::settings::kEnabledDefault));
		};
		TEST_ASSERT(enabled(""));
		TEST_ASSERT(enabled("1"));
		TEST_ASSERT(enabled("2"));
		TEST_ASSERT(enabled("off")); // not a number: the default
		TEST_ASSERT(!enabled("0"));
		TEST_ASSERT(!enabled(" 0.0 "));
	}
};
