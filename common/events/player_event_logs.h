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

#include "common/eqemu_config.h"
#include "common/json/json_archive_single_line.h"
#include "common/repositories/player_event_aa_purchase_repository.h"
#include "common/repositories/player_event_killed_named_npc_repository.h"
#include "common/repositories/player_event_killed_npc_repository.h"
#include "common/repositories/player_event_killed_raid_npc_repository.h"
#include "common/repositories/player_event_log_settings_repository.h"
#include "common/repositories/player_event_logs_repository.h"
#include "common/repositories/player_event_loot_items_repository.h"
#include "common/repositories/player_event_merchant_purchase_repository.h"
#include "common/repositories/player_event_merchant_sell_repository.h"
#include "common/repositories/player_event_npc_handin_entries_repository.h"
#include "common/repositories/player_event_npc_handin_repository.h"
#include "common/repositories/player_event_speech_repository.h"
#include "common/repositories/player_event_trade_entries_repository.h"
#include "common/repositories/player_event_trade_repository.h"
#include "common/servertalk.h"
#include "common/timer.h"
#include "common/hs_snapshot.h"
#include "common/events/hs_event_summary.h"

#include "cereal/archives/json.hpp"
#include <array>
#include <memory>
#include <mutex>
#include <type_traits>


class PlayerEventLogs {
public:
	Database player_event_database{};

	void Init();
	bool LoadDatabaseConnection();
	void ReloadSettings();
	// ReloadSettings without the database: these rows replace the settings of their ids and are published (tests).
	void ApplySettingsForTest(const std::vector<PlayerEventLogSettingsRepository::PlayerEventLogSettings> &rows);
	// SetSettingsDefaults without the database, published (tests: the 90-day defaults, D5-14).
	void ApplyDefaultsForTest();
	void LoadEtlIds();
	PlayerEventLogs *SetDatabase(Database *db);
	bool ValidateDatabaseConnection();
	bool IsEventEnabled(PlayerEvent::EventType event);

	void Process();
	// hailstorm (W5-3): writes the queued batch now, whatever the batch timer says (world's planned handover exits
	// right after, so Process's timer would leave it unwritten)
	void Flush() { ProcessBatchQueue(); }

	// batch queue
	void AddToQueue(PlayerEventLogsRepository::PlayerEventLogs &logs);

	// main event record generic function
	// can ingest any struct event types
	template<typename T>
	std::unique_ptr<ServerPacket> RecordEvent(
		PlayerEvent::EventType t,
		const PlayerEvent::PlayerEvent &p,
		T e
	)
	{
		auto n = PlayerEventLogsRepository::NewEntity();
		FillPlayerEvent(p, n);
		n.event_type_id = t;

		std::stringstream ss;
		{
			cereal::JSONOutputArchiveSingleLine ar(ss);
			e.serialize(ar);
		}

		n.event_type_name = PlayerEvent::EventName[t];
		n.event_data      = std::is_same_v<T, PlayerEvent::EmptyEvent> ? "{}" : ss.str();
		n.created_at      = std::time(nullptr);

		auto c = PlayerEvent::PlayerEventContainer{
			.player_event = p,
			.player_event_log = n
		};

		return BuildPlayerEventPacket(c);
	}

	// Every event type's settings (PlayerEvent::MAX entries), an immutable snapshot (zone-hosts.md 3.10, slice H5-2):
	// a reload publishes a new array, and a holder keeps reading the one it took.
	using SettingsArray = std::array<PlayerEventLogSettingsRepository::PlayerEventLogSettings, PlayerEvent::EventType::MAX>;
	[[nodiscard]] std::shared_ptr<const SettingsArray> GetSettings() const;
	bool                                                                           IsEventDiscordEnabled(int32_t event_type_id);
	std::string                                                                    GetDiscordWebhookUrlFromEventType(int32_t event_type_id);

	void LoadPlayerEventSettingsFromQS(const std::vector<PlayerEventLogSettingsRepository::PlayerEventLogSettings>& settings);

	static std::string GetDiscordPayloadFromEvent(const PlayerEvent::PlayerEventContainer &e);

	struct EtlQueues {
		std::vector<PlayerEventLootItemsRepository::PlayerEventLootItems>               loot_items;
		std::vector<PlayerEventMerchantPurchaseRepository::PlayerEventMerchantPurchase> merchant_purchase;
		std::vector<PlayerEventMerchantSellRepository::PlayerEventMerchantSell>         merchant_sell;
		std::vector<PlayerEventNpcHandinRepository::PlayerEventNpcHandin>               npc_handin;
		std::vector<PlayerEventNpcHandinEntriesRepository::PlayerEventNpcHandinEntries> npc_handin_entries;
		std::vector<PlayerEventTradeRepository::PlayerEventTrade>                       trade;
		std::vector<PlayerEventTradeEntriesRepository::PlayerEventTradeEntries>         trade_entries;
		std::vector<PlayerEventSpeechRepository::PlayerEventSpeech>                     speech;
		std::vector<PlayerEventKilledNpcRepository::PlayerEventKilledNpc>               killed_npc;
		std::vector<PlayerEventKilledNamedNpcRepository::PlayerEventKilledNamedNpc>     killed_named_npc;
		std::vector<PlayerEventKilledRaidNpcRepository::PlayerEventKilledRaidNpc>       killed_raid_npc;
		std::vector<PlayerEventAaPurchaseRepository::PlayerEventAaPurchase>             aa_purchase;
	};

	static PlayerEventLogs* Instance()
	{
		static PlayerEventLogs instance;
		return &instance;
	}

private:
	struct EtlSettings {
		bool        enabled;
		std::string table_name;
		int64       next_id;
	};

	Database                                                 *m_database; // reference to database
	// The writers' copy (Init, ReloadSettings, LoadPlayerEventSettingsFromQS, SetSettingsDefaults), under
	// m_settings_lock; each writer ends with PublishSettings. Readers on any thread read m_published.
	SettingsArray                 m_settings{};
	std::mutex                    m_settings_lock{};
	hs::Snapshot<SettingsArray>   m_published{std::make_shared<const SettingsArray>()};
	void PublishSettings(); // under m_settings_lock

	// batch queue is used to record events in batch
	std::vector<PlayerEventLogsRepository::PlayerEventLogs> m_record_batch_queue{};
	static void FillPlayerEvent(const PlayerEvent::PlayerEvent &p, PlayerEventLogsRepository::PlayerEventLogs &n);
	static std::unique_ptr<ServerPacket>
	BuildPlayerEventPacket(const PlayerEvent::PlayerEventContainer &e);

	std::map<PlayerEvent::EventType, EtlSettings>  m_etl_settings{};

	// timers
	Timer m_database_ping_timer; // database ping timer
	Timer m_process_batch_events_timer; // events processing timer
	Timer m_process_retention_truncation_timer; // timer for truncating events based on retention settings

	// hailstorm (D5-14, hot-patch-ops.md 12.10): every day of detail is summed into hs_event_summaries, one chunk a
	// Process call, before retention may delete it (ProcessRetentionTruncation stops at the summarised watermark)
	hs::events::Summariser m_summariser{};
	Timer                  m_summary_look_timer;
	bool                   m_summary_first_look = true;
	void ProcessSummaries();

	// processing
	std::mutex m_batch_queue_lock{};
	void ProcessBatchQueue();
	void ProcessRetentionTruncation();
	void SetSettingsDefaults();

public:
	std::map<PlayerEvent::EventType, EtlSettings> &GetEtlSettings() { return m_etl_settings;}
};
