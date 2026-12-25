// Invoked only by definitions_db_test's disposable MariaDB fixture.
#include "common/database.h"
#include "common/database/db_roles.h"
#include "common/events/player_event_logs.h"

#include <barrier>
#include <chrono>
#include <thread>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
template<class Repository>
void MakeTable(Database& db, int start)
{
	std::string sql = "CREATE TABLE " + Repository::TableName() + " (id BIGINT PRIMARY KEY AUTO_INCREMENT";
	for (const auto& column : Repository::Columns()) {
		if (column == "id") continue;
		sql += ", " + column;
		if (column == "created_at") sql += " DATETIME NOT NULL";
		else if (column == "corpse_name" || column == "item_name" || column == "npc_name" || column == "event_type_name" || column == "event_data") sql += " TEXT";
		else sql += " BIGINT";
	}
	sql += ") ENGINE=InnoDB AUTO_INCREMENT=" + std::to_string(start);
	if (!db.QueryDatabase(sql).Success()) throw std::runtime_error("ETL test table " + Repository::TableName());
}
}

void TestEventEtl(Database& db, const std::function<void(bool)>& toggle)
{
	if (!db.QueryDatabase("RENAME TABLE player_event_logs TO previous_event_logs").Success())
		throw std::runtime_error("ETL fixture preparation");
	MakeTable<PlayerEventLogsRepository>(db, 1);
	MakeTable<PlayerEventKilledNpcRepository>(db, 31);
	MakeTable<PlayerEventKilledNamedNpcRepository>(db, 45);
	MakeTable<PlayerEventKilledRaidNpcRepository>(db, 89);
	MakeTable<PlayerEventNpcHandinRepository>(db, 17);
	MakeTable<PlayerEventNpcHandinEntriesRepository>(db, 1);
	MakeTable<PlayerEventTradeRepository>(db, 23);
	MakeTable<PlayerEventTradeEntriesRepository>(db, 1);

	PlayerEventLogs logs;
	logs.SetDatabase(&db);
	for (auto type : {PlayerEvent::KILLED_NPC, PlayerEvent::KILLED_NAMED_NPC, PlayerEvent::KILLED_RAID_NPC,
	                  PlayerEvent::TRADE, PlayerEvent::NPC_HANDIN, PlayerEvent::LOOT_ITEM}) {
		auto setting = PlayerEventLogSettingsRepository::NewEntity();
		setting.id = type;
		setting.event_enabled = setting.etl_enabled = 1;
		logs.ApplySettingsForTest({setting});
	}
	logs.LoadEtlIds();

	auto enqueue = [&](PlayerEvent::EventType type, auto data) {
		auto event = PlayerEventLogsRepository::NewEntity();
		event.event_type_id = type;
		event.created_at = 1700000000;
		std::stringstream ss;
		{
			cereal::JSONOutputArchiveSingleLine archive(ss);
			data.serialize(archive);
		}
		event.event_data = ss.str();
		logs.AddToQueue(event);
		return event.event_data;
	};
	// An incomplete payload must not shift the sequence for the next event.
	enqueue(PlayerEvent::KILLED_NAMED_NPC, PlayerEvent::EmptyEvent{});
	enqueue(PlayerEvent::LOOT_ITEM, PlayerEvent::LootItemEvent{}); // no destination table
	for (auto type : {PlayerEvent::KILLED_NPC, PlayerEvent::KILLED_NAMED_NPC, PlayerEvent::KILLED_RAID_NPC})
		enqueue(type, PlayerEvent::KilledNPCEvent{42, "Fixture", 4, 5, 6});
	PlayerEvent::TradeEvent trade{};
	trade.character_1_id = 101;
	trade.character_2_id = 102;
	trade.character_1_give_items.emplace_back().item_id = 55;
	trade.character_1_give_items.back().augment_4_id = 123;
	trade.character_1_give_items.back().in_bag = true;
	trade.character_2_give_items.emplace_back().item_id = 56;
	enqueue(PlayerEvent::TRADE, trade);
	PlayerEvent::HandinEvent handin{};
	handin.handin_items.emplace_back().item_id = 57;
	handin.return_items.emplace_back().item_id = 58;
	enqueue(PlayerEvent::NPC_HANDIN, handin);
	logs.Flush();

	auto count = [&](const std::string& from, int expected) {
		auto result = db.QueryDatabase("SELECT COUNT(*) FROM " + from);
		if (!result.Success() || result.RowCount() != 1 || result.begin()[0] != std::to_string(expected))
			throw std::runtime_error("ETL count: " + from);
	};
	count("player_event_logs", 7);
	count("player_event_logs WHERE etl_table_id=0 AND event_type_id=45", 1);
	count("player_event_logs WHERE etl_table_id=0 AND event_type_id=14", 1);
	count("player_event_trade_entries WHERE item_id=55 AND augment_4_id=123 AND in_bag=1", 1);
	count("player_event_trade_entries WHERE item_id=56 AND augment_4_id=0 AND in_bag=0", 1);
	MakeTable<PlayerEventLootItemsRepository>(db, 113);
	logs.LoadEtlIds();
	PlayerEvent::LootItemEvent loot{};
	loot.npc_id = 78;
	loot.augment_6_id = 95;
	loot.corpse_name = "Fixture";
	enqueue(PlayerEvent::LOOT_ITEM, loot);
	logs.Flush();
	count("player_event_loot_items d JOIN player_event_logs e ON d.id=e.etl_table_id "
	      "WHERE e.event_type_id=14 AND d.npc_id=78 AND d.augment_1_id=0 AND d.augment_6_id=95 AND d.corpse_name='Fixture'", 1);
	for (const auto* name : {"npc", "named_npc", "raid_npc"}) {
		const int type = std::string(name) == "npc" ? 44 : std::string(name) == "named_npc" ? 45 : 46;
		count("player_event_killed_" + std::string(name) +
		      " d JOIN player_event_logs e ON d.id=e.etl_table_id WHERE d.npc_id=42 AND d.npc_name='Fixture' "
		      "AND d.combat_time_seconds=4 AND d.total_damage_per_second_taken=5 AND d.total_heal_per_second_taken=6 "
		      "AND d.created_at=e.created_at AND e.event_type_id=" + std::to_string(type), 1);
	}
	count("player_event_trade_entries d JOIN player_event_trade t ON t.id=d.player_event_trade_id "
	      "JOIN player_event_logs e ON t.id=e.etl_table_id WHERE e.event_type_id=27 AND d.created_at=e.created_at "
	      "AND UNIX_TIMESTAMP(d.created_at)=1700000000 AND d.item_id IN (55,56)", 2);
	count("player_event_npc_handin_entries d JOIN player_event_npc_handin t ON t.id=d.player_event_npc_handin_id "
	      "JOIN player_event_logs e ON t.id=e.etl_table_id WHERE e.event_type_id=22 AND d.created_at=e.created_at "
	      "AND UNIX_TIMESTAMP(d.created_at)=1700000000 AND d.item_id IN (57,58)", 2);
	// Reload the saved setting without reseeding IDs. Prior base rows must
	// retain their links, and an off interval must not advance the sequence.
	toggle(true);
	logs.ReloadSettings();
	enqueue(PlayerEvent::LOOT_ITEM, loot);
	logs.Flush();
	count("player_event_loot_items", 2);
	toggle(false);
	logs.ReloadSettings();
	enqueue(PlayerEvent::LOOT_ITEM, loot);
	logs.Flush();
	count("player_event_loot_items", 2);
	count("player_event_logs WHERE event_type_id=14 AND etl_table_id=0", 2);
	toggle(true);
	logs.ReloadSettings();
	enqueue(PlayerEvent::LOOT_ITEM, loot);
	logs.Flush();
	count("player_event_loot_items d JOIN player_event_logs e ON d.id=e.etl_table_id WHERE e.event_type_id=14 AND d.id=115", 1);
	auto execute = [&](const std::string& sql) {
		if (!db.QueryDatabase(sql).Success()) throw std::runtime_error("ETL fixture statement: " + sql);
	};
	// A different writer consumes the next ID between flushes. The base row
	// must link to our actual detail, never the other writer's row.
	execute("INSERT INTO player_event_loot_items(npc_id,created_at) VALUES(79,FROM_UNIXTIME(1700000000))");
	loot.npc_id = 80;
	enqueue(PlayerEvent::LOOT_ITEM, loot);
	logs.Flush();
	count("player_event_loot_items WHERE npc_id=79", 1);
	count("player_event_loot_items d JOIN player_event_logs e ON d.id=e.etl_table_id "
	      "WHERE e.event_type_id=14 AND d.npc_id=79", 0);
	count("player_event_loot_items d JOIN player_event_logs e ON d.id=e.etl_table_id "
	      "WHERE e.event_type_id=14 AND d.npc_id=80", 1);

	execute("ALTER TABLE player_event_loot_items AUTO_INCREMENT=4294967296");
	loot.npc_id = 81;
	enqueue(PlayerEvent::LOOT_ITEM, loot);
	logs.Flush();
	count("player_event_loot_items d JOIN player_event_logs e ON d.id=e.etl_table_id "
	      "WHERE e.event_type_id=14 AND d.npc_id=81 AND d.id>4294967295", 1);

	// A rejected child must roll back its parent. Preserve exactly one base
	// event with its original payload so operators can still review it.
	const std::string trigger = hs::db::Split() ? "fixture_logs.reject_trade_child" : "reject_trade_child";
	execute("CREATE TRIGGER " + trigger + " BEFORE INSERT ON player_event_trade_entries FOR EACH ROW "
	        "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='synthetic trade entry failure'");
	trade.character_1_id = 103;
	const auto payload = enqueue(PlayerEvent::TRADE, trade);
	logs.Flush();
	count("player_event_trade", 1);
	count("player_event_trade_entries", 2);
	count("player_event_logs WHERE event_type_id=27", 2);
	count("player_event_logs WHERE event_type_id=27 AND etl_table_id=0 AND BINARY event_data='" +
	      db.Escape(payload) + "'", 1);
	execute("DROP TRIGGER " + trigger);
	trade.character_1_id = 104;
	enqueue(PlayerEvent::TRADE, trade);
	logs.Flush();
	count("player_event_trade", 2);
	count("player_event_trade_entries", 4);
	count("player_event_logs WHERE event_type_id=27", 3);
	count("player_event_trade_entries d JOIN player_event_trade t ON t.id=d.player_event_trade_id "
	      "JOIN player_event_logs e ON t.id=e.etl_table_id WHERE e.event_type_id=27 AND t.char1_id=104 "
	      "AND d.item_id IN (55,56)", 2);
	const std::string base_trigger = hs::db::Split() ? "fixture_logs.reject_event_base" : "reject_event_base";
	execute("CREATE TRIGGER " + base_trigger + " BEFORE INSERT ON player_event_logs FOR EACH ROW "
	        "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT='synthetic base failure'");
	auto mixed = [&] {
		for (int i = 0; i < 2; ++i) {
			trade.character_1_id = 110 + i;
			trade.character_1_give_items.front().item_id = 210 + i;
			enqueue(PlayerEvent::TRADE, trade);
		}
		loot.npc_id = 82;
		enqueue(PlayerEvent::LOOT_ITEM, loot);
		logs.Flush();
	};
	mixed();
	count("player_event_trade", 2);
	count("player_event_trade_entries", 4);
	count("player_event_loot_items WHERE npc_id=82", 0);
	execute("DROP TRIGGER " + base_trigger);
	mixed();
	count("player_event_trade_entries d JOIN player_event_trade t ON t.id=d.player_event_trade_id "
	      "JOIN player_event_logs e ON t.id=e.etl_table_id WHERE e.event_type_id=27 AND t.char1_id IN (110,111) "
	      "AND d.item_id=t.char1_id+100", 2);
	count("player_event_loot_items WHERE npc_id=82", 1);
	execute("SET @prior_mode=@@SESSION.sql_mode");
	execute("SET SESSION sql_mode='NO_AUTO_VALUE_ON_ZERO'");
	enqueue(PlayerEvent::LOOT_ITEM, loot);
	logs.Flush();
	execute("SET SESSION sql_mode=@prior_mode");
	count("player_event_logs WHERE id=0", 0);
	count("player_event_loot_items WHERE id=0", 0);
	std::cout << "PASS ETL rejected base rolls back mixed details and child links recover after gaps\n";

	// Use distinct DB sessions and queues. Both start with the same metadata.
	// Use the character ID as a per-event marker to detect crossed links.
	Database other;
	if (!other.Connect("127.0.0.1", "root", "", "fixture", 3306))
		throw std::runtime_error("second fixture database connection");
	PlayerEventLogs peer;
	peer.SetDatabase(&other);
	peer.ReloadSettings();
	peer.LoadEtlIds();
	constexpr int per_writer = 128;
	for (int i = 0; i < 2 * per_writer; ++i) {
		auto event = PlayerEventLogsRepository::NewEntity();
		event.event_type_id = PlayerEvent::LOOT_ITEM;
		event.created_at = 1700000000;
		event.character_id = loot.npc_id = 1000 + i;
		std::stringstream payload;
		{
			cereal::JSONOutputArchiveSingleLine archive(payload);
			loot.serialize(archive);
		}
		event.event_data = payload.str();
		(i % 2 ? peer : logs).AddToQueue(event);
	}
	std::barrier start(2);
	const auto begin = std::chrono::steady_clock::now();
	std::thread competing([&]() {
		start.arrive_and_wait();
		peer.Flush();
	});
	start.arrive_and_wait();
	logs.Flush();
	competing.join();
	const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin);
	count("player_event_loot_items d JOIN player_event_logs e ON d.id=e.etl_table_id "
	      "WHERE e.event_type_id=14 AND d.npc_id>=1000 AND d.npc_id=e.character_id", 2 * per_writer);
	count("player_event_logs WHERE event_type_id=14 AND character_id>=1000", 2 * per_writer);
	std::cout << "PASS ETL simultaneous writers preserved all 256 links in " << elapsed.count() << " ms\n";
	std::cout << "PASS ETL competing insert, wide detail ID, child rollback, payload fallback and recovery\n";
	std::cout << "PASS ETL kill routes, broken metadata and payloads, trade and hand-in child timestamps\n";
}
