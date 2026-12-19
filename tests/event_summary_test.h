#pragma once

// Player event summaries and the 90-day defaults (common/events/hs_event_summary.h; hot-patch-ops.md 12.6 and 12.10,
// slice D5-14).

#include "common/database/database_update.h"
#include "common/database/db_roles.h"
#include "common/events/hs_event_summary.h"
#include "common/events/player_event_logs.h"
#include "common/events/player_events.h"
#include "common/json/json_archive_single_line.h"
#include "common/version.h"
#include "cppunit/cpptest.h"

#include "cereal/archives/json.hpp"
#include "cereal/types/vector.hpp"
#include "fmt/format.h"
#include "fmt/ranges.h"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

extern std::vector<ManifestEntry> manifest_entries_custom;

class EventSummaryTest : public Test::Suite {
public:
	EventSummaryTest()
	{
		TEST_ADD(EventSummaryTest::DetailedTypesTest);
		TEST_ADD(EventSummaryTest::DefaultsTest);
		TEST_ADD(EventSummaryTest::MigrationsTest);
		TEST_ADD(EventSummaryTest::LogsRoleTest);
		TEST_ADD(EventSummaryTest::MeasureTradeTest);
		TEST_ADD(EventSummaryTest::MeasureMoneyTest);
		TEST_ADD(EventSummaryTest::MeasureItemsTest);
		TEST_ADD(EventSummaryTest::MeasureBadDataTest);
		TEST_ADD(EventSummaryTest::AccumulatorTest);
		TEST_ADD(EventSummaryTest::DayTest);
		TEST_ADD(EventSummaryTest::WriteDaySqlTest);
		TEST_ADD(EventSummaryTest::RetentionConditionTest);
		TEST_ADD(EventSummaryTest::SummariserTest);
		TEST_ADD(EventSummaryTest::SummariserFailureTest);
		TEST_ADD(EventSummaryTest::CheckDayTest);
		TEST_ADD(EventSummaryTest::ResummariseDayTest);
	}

	~EventSummaryTest() override { hs::db::Configure("", ""); }

private:
	// An in-memory SummaryStore: detail rows per day, "today" decides which days are due.
	class FakeStore : public hs::events::SummaryStore {
	public:
		struct Detail {
			std::string           day;
			hs::events::DetailRow row;
		};
		std::vector<Detail>                                         detail;
		std::map<std::string, std::vector<hs::events::SummaryRow>> summaries;
		std::string                                                 today = "2026-12-14";
		bool                                                        fail_write = false;
		bool                                                        fail_read  = false;
		std::string                                                 oldest_intact; // "" = every day intact
		int                                                         chunks_read = 0;

		void Add(const std::string& day, int64_t character, int type, std::string data = "{}")
		{
			const int64_t id = static_cast<int64_t>(detail.size()) + 100;
			detail.push_back({day, {id, character, type, std::move(data)}});
		}

		bool LastSummarisedDay(std::optional<std::string>& out) override
		{
			out.reset();
			for (const auto& [day, rows] : summaries) {
				for (const auto& r : rows) {
					if (r.character_id == 0 && r.event_type_id == 0) out = day; // map order: the last is the newest
				}
			}
			return true;
		}
		bool FirstDetailDay(const std::string& from, std::optional<std::string>& out) override
		{
			out.reset();
			for (const auto& d : detail) {
				if ((from.empty() || d.day >= from) && (!out || d.day < *out)) out = d.day;
			}
			return true;
		}
		bool DayIsDue(const std::string& day, bool& due) override
		{
			due = day < today;
			return true;
		}
		bool DayDetailIntact(const std::string& day, bool& intact) override
		{
			intact = oldest_intact.empty() || day >= oldest_intact;
			return true;
		}
		bool DayIdRange(const std::string& day, int64_t& min_id, int64_t& max_id) override
		{
			min_id = max_id = 0;
			for (const auto& d : detail) {
				if (d.day != day) continue;
				if (min_id == 0 || d.row.id < min_id) min_id = d.row.id;
				max_id = std::max(max_id, d.row.id);
			}
			return true;
		}
		bool ReadChunk(const std::string& day, int64_t after_id, int64_t max_id, size_t limit,
			std::vector<hs::events::DetailRow>& out) override
		{
			out.clear();
			if (fail_read) return false;
			++chunks_read;
			std::vector<hs::events::DetailRow> rows;
			for (const auto& d : detail) {
				if (d.day == day && d.row.id > after_id && d.row.id <= max_id) rows.push_back(d.row);
			}
			std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
			if (rows.size() > limit) rows.resize(limit);
			out = rows;
			return true;
		}
		bool WriteDay(const std::string& day, const std::vector<hs::events::SummaryRow>& rows) override
		{
			if (fail_write) return false;
			summaries[day] = rows;
			return true;
		}
		bool ReadSummary(const std::string& day, std::vector<hs::events::SummaryRow>& out) override
		{
			out.clear();
			const auto it = summaries.find(day);
			if (it != summaries.end()) out = it->second;
			return true;
		}
	};

	template <typename T>
	static std::string Json(T e)
	{
		std::stringstream ss;
		{
			cereal::JSONOutputArchiveSingleLine ar(ss);
			e.serialize(ar);
		}
		return ss.str();
	}

	static hs::events::Measure M(uint64_t ci, uint64_t co, uint64_t ii, uint64_t io)
	{
		hs::events::Measure m;
		m.coin_in   = ci;
		m.coin_out  = co;
		m.items_in  = ii;
		m.items_out = io;
		return m;
	}

	static PlayerEvent::TradeItemEntry Item(uint32 id)
	{
		PlayerEvent::TradeItemEntry e{};
		e.item_id   = id;
		e.item_name = "thing";
		e.charges   = 1;
		return e;
	}

	void DetailedTypesTest()
	{
		using namespace PlayerEvent;
		const auto& t = hs::events::DetailedEventTypes();
		TEST_ASSERT(std::is_sorted(t.begin(), t.end()));
		TEST_ASSERT(std::adjacent_find(t.begin(), t.end()) == t.end());
		// the plan's list: trade, loot, merchant, parcel, bazaar
		for (int e : {TRADE, LOOT_ITEM, MERCHANT_PURCHASE, MERCHANT_SELL, PARCEL_SEND, PARCEL_RETRIEVE, PARCEL_DELETE,
			TRADER_PURCHASE, TRADER_SELL, BARTER_TRANSACTION, NPC_HANDIN, SPLIT_MONEY}) {
			TEST_ASSERT(hs::events::IsDetailedEventType(e));
		}
		for (int e : {GM_COMMAND, ZONING, SPEECH, KILLED_NPC, LEVEL_GAIN, PLAYER_FEEDBACK}) {
			TEST_ASSERT(!hs::events::IsDetailedEventType(e));
		}
		for (int e : t) {
			TEST_ASSERT(e > 0 && e < MAX);
			// no unimplemented or deprecated event (Init removes their settings rows)
			TEST_ASSERT(std::string(EventName[e]).find("Unimplemented") == std::string::npos);
			TEST_ASSERT(std::string(EventName[e]).find("Deprecated") == std::string::npos);
		}
	}

	void DefaultsTest()
	{
		using namespace PlayerEvent;
		for (int i = GM_COMMAND; i < MAX; ++i) {
			const int want = hs::events::IsDetailedEventType(i) ? 90
			                 : (i == PLAYER_FEEDBACK || i == PETITION_GUIDE || i == SOULMARK_CHANGE) ? 365 : 7;
			TEST_ASSERT_EQUALS(hs::events::DefaultRetentionDays(i), want);
		}
		// PlayerEventLogs' own defaults (the values a new settings row is inserted with)
		auto logs = std::make_unique<PlayerEventLogs>();
		logs->ApplyDefaultsForTest();
		const auto s = logs->GetSettings();
		TEST_ASSERT_EQUALS((*s)[TRADE].retention_days, 90);
		TEST_ASSERT_EQUALS((*s)[LOOT_ITEM].retention_days, 90);
		TEST_ASSERT_EQUALS((*s)[MERCHANT_SELL].retention_days, 90);
		TEST_ASSERT_EQUALS((*s)[PARCEL_SEND].retention_days, 90);
		TEST_ASSERT_EQUALS((*s)[TRADER_PURCHASE].retention_days, 90);
		TEST_ASSERT_EQUALS((*s)[ZONING].retention_days, 7);
		TEST_ASSERT_EQUALS((*s)[PLAYER_FEEDBACK].retention_days, 365);
		TEST_ASSERT_EQUALS((*s)[SOULMARK_CHANGE].retention_days, 365);
		TEST_ASSERT_EQUALS((*s)[TRADE].event_enabled, 1);
		TEST_ASSERT_EQUALS((*s)[PLAYER_FEEDBACK].event_enabled, 1);
	}

	void MigrationsTest()
	{
		const ManifestEntry* table = nullptr;
		const ManifestEntry* days  = nullptr;
		int                  top   = 0;
		for (const auto& e : manifest_entries_custom) {
			top = std::max(top, e.version);
			if (e.description.find("hs_event_summaries") != std::string::npos) table = &e;
			if (e.description.find("event_retention_90_days") != std::string::npos) days = &e;
		}
		TEST_ASSERT(table != nullptr && days != nullptr);
		if (!table || !days) {
			return;
		}
		TEST_ASSERT_EQUALS(top, CUSTOM_BINARY_DATABASE_VERSION);
		TEST_ASSERT(table->version < days->version);
		TEST_ASSERT(table->phase == MigrationPhase::Expand);
		TEST_ASSERT(!table->content_schema_update);
		TEST_ASSERT(table->sql.find("CREATE TABLE IF NOT EXISTS `hs_event_summaries`") != std::string::npos);
		TEST_ASSERT(table->sql.find("PRIMARY KEY (`day`, `character_id`, `event_type_id`)") != std::string::npos);
		TEST_ASSERT_EQUALS(table->condition, std::string("empty"));
		// the check is qualified on a split server (SHOW TABLES LIKE would look in the player schema)
		hs::db::Configure("peq_runtime", "peq_logs");
		std::string out;
		TEST_ASSERT(hs::db::QualifyTables(table->check, out));
		TEST_ASSERT_EQUALS(out, std::string("SHOW CREATE TABLE `peq_logs`.`hs_event_summaries`"));
		TEST_ASSERT(hs::db::QualifyTables(table->sql, out));
		TEST_ASSERT(out.find("CREATE TABLE IF NOT EXISTS `peq_logs`.`hs_event_summaries`") != std::string::npos);
		hs::db::Configure("", "");

		// the 90-day data entry names exactly DetailedEventTypes, and only rows still at the stock 7 days
		TEST_ASSERT(days->phase == MigrationPhase::Data);
		const std::string ids = fmt::format("`id` IN ({})", fmt::join(hs::events::DetailedEventTypes(), ", "));
		TEST_ASSERT(days->sql.find("SET `retention_days` = 90 WHERE `retention_days` = 7 AND " + ids) !=
		            std::string::npos);
		TEST_ASSERT(days->check.find("`retention_days` = 7 AND " + ids) != std::string::npos);
		TEST_ASSERT_EQUALS(days->condition, std::string("not_empty"));
		TEST_ASSERT_EQUALS(hs::events::kDetailRetentionDays, 90);
	}

	void LogsRoleTest()
	{
		TEST_ASSERT(hs::db::TableRole("hs_event_summaries") == hs::db::Role::Logs);
		const auto& logs = hs::db::RoleTables(hs::db::Role::Logs);
		TEST_ASSERT(std::is_sorted(logs.begin(), logs.end()));
		hs::db::Configure("peq_runtime", "peq_logs");
		TEST_ASSERT_EQUALS(hs::db::Table("hs_event_summaries"), std::string("`peq_logs`.`hs_event_summaries`"));
		hs::db::Configure("", "");
	}

	void MeasureTradeTest()
	{
		PlayerEvent::TradeEvent e{};
		e.character_1_id         = 11;
		e.character_2_id         = 22;
		e.character_1_give_money = {1, 2, 3, 4};  // 1234 copper
		e.character_2_give_money = {0, 0, 5, 0};  // 50 copper
		e.character_1_give_items = {Item(1001), Item(1002)};
		e.character_2_give_items = {Item(1003)};
		const auto j = Json(e);
		TEST_ASSERT(hs::events::MeasureEvent(PlayerEvent::TRADE, 11, j) == M(50, 1234, 1, 2));
		TEST_ASSERT(hs::events::MeasureEvent(PlayerEvent::TRADE, 22, j) == M(1234, 50, 2, 1));
		// both rows of one trade: what one gives the other gets
		const auto a = hs::events::MeasureEvent(PlayerEvent::TRADE, 11, j);
		const auto b = hs::events::MeasureEvent(PlayerEvent::TRADE, 22, j);
		TEST_ASSERT_EQUALS(a.coin_out, b.coin_in);
		TEST_ASSERT_EQUALS(a.items_in, b.items_out);
	}

	void MeasureMoneyTest()
	{
		using namespace PlayerEvent;
		{
			MerchantPurchaseEvent e{};
			e.item_id = 5;
			e.cost    = 250;
			TEST_ASSERT(hs::events::MeasureEvent(MERCHANT_PURCHASE, 1, Json(e)) == M(0, 250, 1, 0));
			e.alternate_currency_id = 3; // not coin
			TEST_ASSERT(hs::events::MeasureEvent(MERCHANT_PURCHASE, 1, Json(e)) == M(0, 0, 1, 0));
		}
		{
			MerchantSellEvent e{};
			e.cost                 = 75;
			e.player_money_balance = 123456;
			TEST_ASSERT(hs::events::MeasureEvent(MERCHANT_SELL, 1, Json(e)) == M(75, 0, 0, 1));
			// an alternate-currency sale as zone logs it since D5-14
			e.alternate_currency_id   = 4;
			e.player_currency_balance = 80;
			TEST_ASSERT(hs::events::MeasureEvent(MERCHANT_SELL, 1, Json(e)) == M(0, 0, 0, 1));
			// and as it was logged before (alternate_currency_id 0): the currency balance tells it
			e.alternate_currency_id = 0;
			TEST_ASSERT(hs::events::MeasureEvent(MERCHANT_SELL, 1, Json(e)) == M(0, 0, 0, 1));
		}
		{
			SplitMoneyEvent e{};
			e.copper   = 1;
			e.silver   = 2;
			e.gold     = 3;
			e.platinum = 4;
			e.player_money_balance = 999999;
			TEST_ASSERT(hs::events::MeasureEvent(SPLIT_MONEY, 1, Json(e)) == M(4321, 0, 0, 0));
		}
		{
			HandinEvent e{};
			e.handin_items = {HandinEntry{}, HandinEntry{}};
			e.handin_money = {1, 0, 0, 2}; // copper 1, platinum 2
			e.return_items = {HandinEntry{}};
			e.return_money = {0, 3, 0, 0}; // silver 3
			TEST_ASSERT(hs::events::MeasureEvent(NPC_HANDIN, 1, Json(e)) == M(30, 2001, 1, 2));
		}
		{
			TraderPurchaseEvent e{};
			e.item_id    = 7;
			e.total_cost = 5000000000ull; // over 32 bits
			TEST_ASSERT(hs::events::MeasureEvent(TRADER_PURCHASE, 1, Json(e)) == M(0, 5000000000ull, 1, 0));
			TraderSellEvent s{};
			s.item_id    = 7;
			s.total_cost = 1200;
			TEST_ASSERT(hs::events::MeasureEvent(TRADER_SELL, 1, Json(s)) == M(1200, 0, 0, 1));
		}
		{
			BarterTransaction e{};
			e.status      = "Successful Barter Transaction";
			e.total_cost  = 640;
			e.trade_items = {BuyerLineTradeItems_Struct{}, BuyerLineTradeItems_Struct{}};
			// same zone: one row, the seller's, with both ids
			e.buyer_id  = 7;
			e.seller_id = 8;
			TEST_ASSERT(hs::events::MeasureEvent(BARTER_TRANSACTION, 8, Json(e)) == M(640, 0, 2, 1));
			// the buyer's row (cross-zone, the buyer's zone logs only its id): the other way round
			e.seller_id = 0;
			TEST_ASSERT(hs::events::MeasureEvent(BARTER_TRANSACTION, 7, Json(e)) == M(0, 640, 1, 2));
			// the seller's row from the seller's zone
			e.buyer_id  = 0;
			e.seller_id = 8;
			TEST_ASSERT(hs::events::MeasureEvent(BARTER_TRANSACTION, 8, Json(e)) == M(640, 0, 2, 1));
			// a character that is neither side
			TEST_ASSERT(hs::events::MeasureEvent(BARTER_TRANSACTION, 9, Json(e)) == M(0, 0, 0, 0));
			// a failed (rolled back) transaction is counted only
			e.status = "Failed Barter Transaction";
			TEST_ASSERT(hs::events::MeasureEvent(BARTER_TRANSACTION, 8, Json(e)) == M(0, 0, 0, 0));
			// a row from before D5-14 has no ids: its side is unknown, counted only
			e.status    = "Successful Barter Transaction";
			e.seller_id = 0;
			TEST_ASSERT(hs::events::MeasureEvent(BARTER_TRANSACTION, 8, Json(e)) == M(0, 0, 0, 0));
			TEST_ASSERT(hs::events::MeasureEvent(
				BARTER_TRANSACTION, 8, R"({"status":"Successful Barter Transaction","total_cost":640})"
			) == M(0, 0, 0, 0));
		}
		{
			ParcelSend e{};
			e.item_id  = hs::events::kParcelMoneyItemId;
			e.quantity = 12345;
			TEST_ASSERT(hs::events::MeasureEvent(PARCEL_SEND, 1, Json(e)) == M(0, 12345, 0, 0));
			e.item_id = 1001;
			TEST_ASSERT(hs::events::MeasureEvent(PARCEL_SEND, 1, Json(e)) == M(0, 0, 0, 1));
			ParcelRetrieve r{};
			r.item_id  = hs::events::kParcelMoneyItemId;
			r.quantity = 99;
			TEST_ASSERT(hs::events::MeasureEvent(PARCEL_RETRIEVE, 1, Json(r)) == M(99, 0, 0, 0));
			r.item_id = 1001;
			TEST_ASSERT(hs::events::MeasureEvent(PARCEL_RETRIEVE, 1, Json(r)) == M(0, 0, 1, 0));
		}
		{
			GuildTributeDonatePlat e{};
			e.plat = 12;
			TEST_ASSERT(hs::events::MeasureEvent(GUILD_TRIBUTE_DONATE_PLAT, 1, Json(e)) == M(0, 12000, 0, 0));
		}
	}

	void MeasureItemsTest()
	{
		using namespace PlayerEvent;
		LootItemEvent loot{};
		loot.item_id = 1001;
		TEST_ASSERT(hs::events::MeasureEvent(LOOT_ITEM, 1, Json(loot)) == M(0, 0, 1, 0));
		DestroyItemEvent destroy{};
		destroy.item_id = 1001;
		TEST_ASSERT(hs::events::MeasureEvent(ITEM_DESTROY, 1, Json(destroy)) == M(0, 0, 0, 1));
		DroppedItemEvent dropped{};
		dropped.item_id = 1001;
		TEST_ASSERT(hs::events::MeasureEvent(DROPPED_ITEM, 1, Json(dropped)) == M(0, 0, 0, 1));
		GroundSpawnPickupEvent pick{};
		pick.item_id = 1001;
		TEST_ASSERT(hs::events::MeasureEvent(GROUNDSPAWN_PICKUP, 1, Json(pick)) == M(0, 0, 1, 0));
		GuildBankTransaction bank{};
		bank.item_id = 1001;
		TEST_ASSERT(hs::events::MeasureEvent(GUILD_BANK_DEPOSIT, 1, Json(bank)) == M(0, 0, 0, 1));
		TEST_ASSERT(hs::events::MeasureEvent(GUILD_BANK_WITHDRAWAL, 1, Json(bank)) == M(0, 0, 1, 0));
		// counted only
		ParcelDelete del{};
		del.item_id = 1001;
		TEST_ASSERT(hs::events::MeasureEvent(PARCEL_DELETE, 1, Json(del)) == M(0, 0, 0, 0));
	}

	void MeasureBadDataTest()
	{
		using namespace PlayerEvent;
		TEST_ASSERT(hs::events::MeasureEvent(LOOT_ITEM, 1, "not json") == M(0, 0, 0, 0));
		TEST_ASSERT(hs::events::MeasureEvent(LOOT_ITEM, 1, "") == M(0, 0, 0, 0));
		TEST_ASSERT(hs::events::MeasureEvent(TRADE, 1, "[1,2]") == M(0, 0, 0, 0));
		// cereal leaves zero fields out: missing keys count 0
		TEST_ASSERT(hs::events::MeasureEvent(MERCHANT_SELL, 1, "{}") == M(0, 0, 0, 1));
		TEST_ASSERT(hs::events::MeasureEvent(SPLIT_MONEY, 1, R"({"gold":"7","copper":-5})") == M(700, 0, 0, 0));
		// an event that moves nothing measures nothing, whatever its data
		TEST_ASSERT(hs::events::MeasureEvent(ZONING, 1, R"({"cost":5})") == M(0, 0, 0, 0));
		TEST_ASSERT(hs::events::MeasureEvent(0, 1, "{}") == M(0, 0, 0, 0));
		TEST_ASSERT(hs::events::MeasureEvent(9999, 1, "{}") == M(0, 0, 0, 0));
	}

	void AccumulatorTest()
	{
		using namespace PlayerEvent;
		hs::events::DayAccumulator acc;
		TEST_ASSERT_EQUALS(acc.Rows("2026-12-01").size(), (size_t) 1); // the marker alone
		TEST_ASSERT_EQUALS(acc.Rows("2026-12-01")[0].events, (uint64_t) 0);

		acc.Add(7, MERCHANT_SELL, M(75, 0, 0, 1));
		acc.Add(5, ZONING, M(0, 0, 0, 0));
		acc.Add(7, MERCHANT_SELL, M(25, 0, 0, 1));
		acc.Add(5, TRADE, M(10, 20, 1, 2));
		acc.Add(0, LOOT_ITEM, M(0, 0, 1, 0)); // a row without a character keeps its own key
		const auto rows = acc.Rows("2026-12-01");
		TEST_ASSERT_EQUALS(rows.size(), (size_t) 5);
		TEST_ASSERT_EQUALS(acc.Events(), (uint64_t) 5);
		// key order (character, type), marker last
		TEST_ASSERT(rows[0].character_id == 0 && rows[0].event_type_id == LOOT_ITEM);
		TEST_ASSERT(rows[1].character_id == 5 && rows[1].event_type_id == ZONING);
		TEST_ASSERT(rows[2].character_id == 5 && rows[2].event_type_id == TRADE);
		TEST_ASSERT(rows[3].character_id == 7 && rows[3].event_type_id == MERCHANT_SELL);
		TEST_ASSERT_EQUALS(rows[3].events, (uint64_t) 2);
		TEST_ASSERT_EQUALS(rows[3].coin_in, (uint64_t) 100);
		TEST_ASSERT_EQUALS(rows[3].items_out, (uint64_t) 2);
		const auto& marker = rows.back();
		TEST_ASSERT(marker.character_id == 0 && marker.event_type_id == 0);
		TEST_ASSERT_EQUALS(marker.events, (uint64_t) 5);
		TEST_ASSERT_EQUALS(marker.coin_in, (uint64_t) 110);
		TEST_ASSERT_EQUALS(marker.coin_out, (uint64_t) 20);
		TEST_ASSERT_EQUALS(marker.items_in, (uint64_t) 2);
		TEST_ASSERT_EQUALS(marker.items_out, (uint64_t) 4);
		for (const auto& r : rows) TEST_ASSERT_EQUALS(r.day, std::string("2026-12-01"));

		// a detail row goes through MeasureEvent
		hs::events::DayAccumulator one;
		MerchantSellEvent e{};
		e.cost = 9;
		one.Add(hs::events::DetailRow{1, 3, MERCHANT_SELL, Json(e)});
		TEST_ASSERT_EQUALS(one.Rows("2026-12-01")[0].coin_in, (uint64_t) 9);
		one.Clear();
		TEST_ASSERT_EQUALS(one.Events(), (uint64_t) 0);
	}

	void DayTest()
	{
		using hs::events::NextDay;
		TEST_ASSERT(hs::events::IsDay("2026-12-14"));
		TEST_ASSERT(!hs::events::IsDay("2026-13-01"));
		TEST_ASSERT(!hs::events::IsDay("2026-02-29"));
		TEST_ASSERT(hs::events::IsDay("2028-02-29"));
		TEST_ASSERT(!hs::events::IsDay("2026-1-01"));
		TEST_ASSERT(!hs::events::IsDay("2026-12-14'; DROP"));
		TEST_ASSERT(!hs::events::IsDay(""));
		TEST_ASSERT_EQUALS(NextDay("2026-12-14"), std::string("2026-12-15"));
		TEST_ASSERT_EQUALS(NextDay("2026-12-31"), std::string("2027-01-01"));
		TEST_ASSERT_EQUALS(NextDay("2026-04-30"), std::string("2026-05-01"));
		TEST_ASSERT_EQUALS(NextDay("2026-02-28"), std::string("2026-03-01"));
		TEST_ASSERT_EQUALS(NextDay("2028-02-28"), std::string("2028-02-29"));
		TEST_ASSERT_EQUALS(NextDay("2100-02-28"), std::string("2100-03-01"));
		TEST_ASSERT_EQUALS(NextDay("2000-02-28"), std::string("2000-02-29"));
		TEST_ASSERT_EQUALS(NextDay("junk"), std::string(""));
	}

	void WriteDaySqlTest()
	{
		hs::events::DayAccumulator acc;
		for (int c = 1; c <= 4; ++c) acc.Add(c, PlayerEvent::LOOT_ITEM, M(0, 0, 1, 0));
		const auto rows = acc.Rows("2026-12-01"); // 4 + marker
		const auto sql  = hs::events::WriteDaySql("2026-12-01", rows, 2);
		TEST_ASSERT_EQUALS(sql.size(), (size_t) 4); // DELETE, then 2 + 2 + 1
		TEST_ASSERT_EQUALS(sql[0], std::string("DELETE FROM `hs_event_summaries` WHERE `day` = '2026-12-01'"));
		TEST_ASSERT(sql[1].rfind("INSERT INTO `hs_event_summaries` (`day`, `character_id`, `event_type_id`, `events`, "
			"`coin_in`, `coin_out`, `items_in`, `items_out`) VALUES ('2026-12-01', 1, 14, 1, 0, 0, 1, 0), "
			"('2026-12-01', 2, 14, 1, 0, 0, 1, 0)", 0) == 0);
		TEST_ASSERT(sql[3].find("('2026-12-01', 0, 0, 4, 0, 0, 4, 0)") != std::string::npos);
		TEST_ASSERT(hs::events::WriteDaySql("bad", rows).empty());
		TEST_ASSERT_EQUALS(hs::events::WriteDaySql("2026-12-01", {}).size(), (size_t) 1);
		// on a split server the statements reach the logs schema
		hs::db::Configure("peq_runtime", "peq_logs");
		std::string out;
		TEST_ASSERT(hs::db::QualifyTables(sql[0], out));
		TEST_ASSERT_EQUALS(out, std::string("DELETE FROM `peq_logs`.`hs_event_summaries` WHERE `day` = '2026-12-01'"));
		TEST_ASSERT(hs::db::QualifyTables(sql[1], out));
		TEST_ASSERT(out.rfind("INSERT INTO `peq_logs`.`hs_event_summaries` (", 0) == 0);
		hs::db::Configure("", "");
	}

	void RetentionConditionTest()
	{
		TEST_ASSERT_EQUALS(hs::events::RetentionCondition(90, std::nullopt), std::string(""));
		TEST_ASSERT_EQUALS(hs::events::RetentionCondition(0, std::string("2026-12-13")), std::string(""));
		TEST_ASSERT_EQUALS(hs::events::RetentionCondition(7, std::string("bad")), std::string(""));
		TEST_ASSERT_EQUALS(
			hs::events::RetentionCondition(90, std::string("2026-12-31")),
			std::string("created_at < (NOW() - INTERVAL 90 DAY) AND created_at < '2027-01-01'")
		);
	}

	void SummariserTest()
	{
		using namespace PlayerEvent;
		using R = hs::events::Summariser::StepResult;
		FakeStore store;
		MerchantSellEvent sell{};
		sell.cost = 100;
		const auto sj = Json(sell);
		store.Add("2026-12-10", 1, MERCHANT_SELL, sj);
		store.Add("2026-12-10", 1, MERCHANT_SELL, sj);
		store.Add("2026-12-10", 2, ZONING);
		// 12-11 has no detail: no rows, no marker
		for (int i = 0; i < 5; ++i) store.Add("2026-12-12", 3, LOOT_ITEM);
		store.Add("2026-12-14", 1, MERCHANT_SELL, sj); // today: not due

		hs::events::Summariser s(2);
		TEST_ASSERT(s.Step(store, false) == R::Idle); // idle until the caller looks
		TEST_ASSERT(!s.Busy());
		TEST_ASSERT(s.Step(store, true) == R::Working);
		TEST_ASSERT(s.Busy());
		TEST_ASSERT_EQUALS(s.Day(), std::string("2026-12-10"));
		TEST_ASSERT(s.Step(store, false) == R::Working); // 2 rows, a full chunk
		TEST_ASSERT(s.Step(store, false) == R::Wrote);   // the third, then written
		TEST_ASSERT(store.summaries.count("2026-12-10") == 1);
		{
			const auto& rows = store.summaries["2026-12-10"];
			TEST_ASSERT_EQUALS(rows.size(), (size_t) 3);
			TEST_ASSERT(rows[0].character_id == 1 && rows[0].event_type_id == MERCHANT_SELL);
			TEST_ASSERT_EQUALS(rows[0].events, (uint64_t) 2);
			TEST_ASSERT_EQUALS(rows[0].coin_in, (uint64_t) 200);
			TEST_ASSERT_EQUALS(rows.back().events, (uint64_t) 3);
		}
		// the backlog goes on without a look; the empty 12-11 is skipped
		TEST_ASSERT(s.Step(store, false) == R::Working);
		TEST_ASSERT_EQUALS(s.Day(), std::string("2026-12-12"));
		int steps = 0;
		R   r     = R::Working;
		while (r == R::Working && steps < 10) {
			r = s.Step(store, false);
			++steps;
		}
		TEST_ASSERT(r == R::Wrote);
		TEST_ASSERT_EQUALS(steps, 3); // 2 + 2 + 1 rows
		TEST_ASSERT(store.summaries.count("2026-12-11") == 0);
		TEST_ASSERT_EQUALS(store.summaries["2026-12-12"].back().events, (uint64_t) 5);
		TEST_ASSERT_EQUALS(store.summaries["2026-12-12"].back().items_in, (uint64_t) 5);
		// nothing more is due; today's row waits
		TEST_ASSERT(s.Step(store, false) == R::Idle);
		TEST_ASSERT(s.Step(store, true) == R::Idle);
		TEST_ASSERT(store.summaries.count("2026-12-14") == 0);
		std::optional<std::string> last;
		TEST_ASSERT(store.LastSummarisedDay(last) && last && *last == "2026-12-12");
		// the watermark gates retention: detail of 12-13 on is kept whatever its age
		TEST_ASSERT(hs::events::RetentionCondition(7, last).find("created_at < '2026-12-13'") != std::string::npos);

		// the day ends: it is summarised at the next look, and only it
		store.today = "2026-12-15";
		TEST_ASSERT(s.Step(store, false) == R::Idle);
		TEST_ASSERT_EQUALS(s.RunUntilIdle(store), 1);
		TEST_ASSERT_EQUALS(store.summaries["2026-12-14"].back().coin_in, (uint64_t) 100);
		TEST_ASSERT_EQUALS(s.RunUntilIdle(store), 0); // again: nothing
		TEST_ASSERT_EQUALS(store.summaries.size(), (size_t) 3);

		// a fresh summariser over the same store writes nothing again
		hs::events::Summariser again;
		TEST_ASSERT_EQUALS(again.RunUntilIdle(store), 0);
		// an empty store
		FakeStore empty;
		TEST_ASSERT_EQUALS(again.RunUntilIdle(empty), 0);
	}

	void SummariserFailureTest()
	{
		using R = hs::events::Summariser::StepResult;
		FakeStore store;
		store.Add("2026-12-10", 1, PlayerEvent::LOOT_ITEM);
		hs::events::Summariser s;
		store.fail_write = true;
		TEST_ASSERT(s.Step(store, true) == R::Working);
		TEST_ASSERT(s.Step(store, false) == R::Failed);
		TEST_ASSERT(!s.Busy());
		TEST_ASSERT(store.summaries.empty());
		// no look again after a failure: the next look retries
		TEST_ASSERT(s.Step(store, false) == R::Idle);
		store.fail_write = false;
		store.fail_read  = true;
		TEST_ASSERT(s.Step(store, true) == R::Working);
		TEST_ASSERT(s.Step(store, false) == R::Failed);
		store.fail_read = false;
		TEST_ASSERT_EQUALS(s.RunUntilIdle(store), 1);
		TEST_ASSERT_EQUALS(store.summaries["2026-12-10"].back().events, (uint64_t) 1);
	}

	void CheckDayTest()
	{
		using namespace PlayerEvent;
		FakeStore store;
		TradeEvent t{};
		t.character_1_id         = 1;
		t.character_2_id         = 2;
		t.character_1_give_money = {1, 0, 0, 0};
		t.character_2_give_items = {Item(5)};
		const auto tj = Json(t);
		store.Add("2026-12-10", 1, TRADE, tj);
		store.Add("2026-12-10", 2, TRADE, tj);
		std::vector<std::string> problems;
		TEST_ASSERT(hs::events::CheckDay(store, "2026-12-10", problems));
		TEST_ASSERT_EQUALS(problems.size(), (size_t) 1);
		TEST_ASSERT(problems[0].find("is not summarised") != std::string::npos);

		hs::events::Summariser s;
		TEST_ASSERT_EQUALS(s.RunUntilIdle(store), 1);
		problems.clear();
		TEST_ASSERT(hs::events::CheckDay(store, "2026-12-10", problems));
		TEST_ASSERT(problems.empty());
		const auto& rows = store.summaries["2026-12-10"];
		TEST_ASSERT_EQUALS(rows.size(), (size_t) 3);
		TEST_ASSERT_EQUALS(rows[0].coin_out, (uint64_t) 1000); // character 1 gave 1 platinum
		TEST_ASSERT_EQUALS(rows[0].items_in, (uint64_t) 1);
		TEST_ASSERT_EQUALS(rows[1].coin_in, (uint64_t) 1000);
		TEST_ASSERT_EQUALS(rows[1].items_out, (uint64_t) 1);
		TEST_ASSERT_EQUALS(rows[2].coin_in, rows[2].coin_out); // a trade's coin balances over the day

		// a detail row added after the day was summarised shows up as a difference
		store.Add("2026-12-10", 1, TRADE, tj);
		problems.clear();
		TEST_ASSERT(hs::events::CheckDay(store, "2026-12-10", problems));
		TEST_ASSERT_EQUALS(problems.size(), (size_t) 2); // the marker (key 0, 0 comes first) and character 1's row
		TEST_ASSERT(problems[0].find("differs: detail character 0 type 0: events 3") == 0);
		TEST_ASSERT(problems[1].find("differs: detail character 1 type 27: events 2") == 0);

		// missing and extra rows
		std::vector<hs::events::SummaryRow> want = rows;
		std::vector<hs::events::SummaryRow> have = rows;
		have.erase(have.begin());
		hs::events::SummaryRow extra;
		extra.character_id  = 9;
		extra.event_type_id = LOOT_ITEM;
		have.push_back(extra);
		problems.clear();
		hs::events::CompareRows(want, have, problems);
		TEST_ASSERT_EQUALS(problems.size(), (size_t) 2);
		TEST_ASSERT(problems[0].find("missing character 1 type 27") == 0);
		TEST_ASSERT(problems[1].find("extra character 9 type 14") == 0);
	}

	void ResummariseDayTest()
	{
		using R = hs::events::ResummariseResult;
		FakeStore store;
		store.Add("2026-12-10", 1, PlayerEvent::LOOT_ITEM);
		store.Add("2026-12-12", 1, PlayerEvent::LOOT_ITEM);
		// nothing summarised yet: every day is after the (missing) watermark
		TEST_ASSERT(hs::events::ResummariseDay(store, "2026-12-10") == R::AfterWatermark);
		TEST_ASSERT(hs::events::ResummariseDay(store, "2026-12-1") == R::NotADay);

		hs::events::Summariser s;
		TEST_ASSERT_EQUALS(s.RunUntilIdle(store), 2); // watermark 2026-12-12
		// rows added to an already summarised day (the live test's seed), then that day alone summarised again
		store.Add("2026-12-12", 2, PlayerEvent::LOOT_ITEM);
		store.Add("2026-12-12", 2, PlayerEvent::LOOT_ITEM);
		std::vector<std::string> problems;
		TEST_ASSERT(hs::events::CheckDay(store, "2026-12-12", problems));
		TEST_ASSERT(!problems.empty());
		TEST_ASSERT_EQUALS(s.RunUntilIdle(store), 0); // the Summariser leaves it alone
		uint64_t events = 0;
		TEST_ASSERT(hs::events::ResummariseDay(store, "2026-12-12", &events) == R::Wrote);
		TEST_ASSERT_EQUALS(events, (uint64_t) 3);
		problems.clear();
		TEST_ASSERT(hs::events::CheckDay(store, "2026-12-12", problems));
		TEST_ASSERT(problems.empty());
		// a gap day at or before the watermark (no detail when the Summariser passed) may be written
		store.Add("2026-12-11", 3, PlayerEvent::LOOT_ITEM);
		TEST_ASSERT(hs::events::ResummariseDay(store, "2026-12-11") == R::Wrote);
		std::optional<std::string> last;
		store.LastSummarisedDay(last);
		TEST_ASSERT(last && *last == "2026-12-12"); // the watermark does not move

		// refused: after the watermark (even when due), not due, cut by retention
		store.Add("2026-12-13", 1, PlayerEvent::LOOT_ITEM);
		TEST_ASSERT(hs::events::ResummariseDay(store, "2026-12-13") == R::AfterWatermark);
		TEST_ASSERT(store.summaries.find("2026-12-13") == store.summaries.end());
		store.today = "2026-12-12";
		TEST_ASSERT(hs::events::ResummariseDay(store, "2026-12-12") == R::NotDue);
		store.today         = "2026-12-14";
		store.oldest_intact = "2026-12-11";
		const auto kept     = store.summaries["2026-12-10"];
		TEST_ASSERT(hs::events::ResummariseDay(store, "2026-12-10") == R::DetailGone);
		TEST_ASSERT(store.summaries["2026-12-10"] == kept);
		TEST_ASSERT(hs::events::ResummariseDay(store, "2026-12-11") == R::Wrote);

		// a failed write or read
		store.fail_write = true;
		TEST_ASSERT(hs::events::ResummariseDay(store, "2026-12-12") == R::Failed);
		store.fail_write = false;
		store.fail_read  = true;
		TEST_ASSERT(hs::events::ResummariseDay(store, "2026-12-12") == R::Failed);
	}
};
