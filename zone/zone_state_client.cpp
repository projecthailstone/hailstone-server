// Players in the zone state (docs/server/zone-state.md 3.11, 3.3, 16.14; slice S5-16). The records and the pure
// rules are common/zone_state/player_records.h; ZoneAccess::Apply (zone/zone_state.cpp) calls PlacePlayers before the
// NPCs take their uids and ApplyPlayers after the corpses. A player's buffs are section 6 records under its uid
// (ZoneAccess::BuffsOf, ApplyMobBuffs). What the state has of a player who is not in the zone (its record, its bots,
// mercs and pet with their buffs, hate and AI) is held on the Zone until the player arrives (PlayerArrived, from
// Client::CompleteConnect and the resume attach): owner's answer to question 17.13.

#include "zone/zone_state.h"

#include "common/emu_constants.h"
#include "common/hs_ground_items.h"
#include "common/rulesys.h"
#include "common/spdat.h"
#include "common/strings.h"
#include "zone/bot.h"
#include "zone/client.h"
#include "zone/client_version.h"
#include "zone/corpse.h"
#include "zone/entity.h"
#include "zone/groups.h"
#include "zone/merc.h"
#include "zone/mob.h"
#include "zone/npc.h"
#include "zone/object.h"
#include "zone/raids.h"
#include "zone/zone.h"
#include "zone/zone_fence.h"
#include "zone/zone_move.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <set>

#include "zone/zone_globals.h"

namespace hs::zone_state {

static_assert(kZoneModeIdle == static_cast<uint32>(ZoneUnsolicited), "player_records.h kZoneModeIdle");
static_assert(static_cast<uint32>(TradeSide::kNone) == TradeNone && static_cast<uint32>(TradeSide::kTrading) == Trading &&
	static_cast<uint32>(TradeSide::kAccepted) == TradeAccepted &&
	static_cast<uint32>(TradeSide::kCompleting) == TradeCompleting, "player_records.h TradeSide");

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// The checklist (zone-state.md 3.11.1): every data member of Client and how a load treats it. tests/
// zone_state_client_members_test.h reads zone/client.h and this table and fails when a member has no row here or a row
// names no member. Treat: kCarried (in a record of sections 13-17, named), kDb (the player DB; a planned move carries
// the in-memory copy in player_full), kRebuilt (recomputed or started again on the target), kSession (the network
// session: client-resume's), kNotCarried (short-lived or derived; dropped).
enum class Treat { kCarried, kDb, kRebuilt, kSession, kNotCarried };
struct MemberRow {
	const char *name;
	Treat       treat;
	const char *why;
};

// clang-format off
const MemberRow kClientMembers[] = {
	{"m_pvp_prompt_pending", Treat::kCarried, "player.pvp_prompt_pending"},
	{"m_pvp_prompt_sent_ms", Treat::kCarried, "player.pvp_prompt_age_ms (age)"},
	{"m_trophy_slots", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_trophy_loaded", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_trophy_active", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_trophy_guild_opt_in", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_trophy_time_remaining", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_trophy_timer", Treat::kCarried, "player.timers"},
	{"m_power_source_timer", Treat::kCarried, "player.timers"},
	{"m_power_source_serial", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_power_source_ticks", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_crafted_by", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_summon_held", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_chat_copy_recipient", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_chat_copy_status", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_shroud_type", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_shroud_template", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_shroud_shared_task_id", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_shroud_busy", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_shroud_offer_open", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_shroud_offer_npc", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_shroud_bank_npc", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_shroud_bank_open", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_shroud_bank_discard_key", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_monster_mission_select_ms", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"CanUseReport", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"PendingTranslocate", Treat::kCarried, "player.translocate_pending"},
	{"TranslocateTime", Treat::kCarried, "player.translocate_time"},
	{"PendingSacrifice", Treat::kCarried, "player.sacrifice_pending"},
	{"sacrifice_caster_id", Treat::kCarried, "player.sacrifice_caster"},
	{"PendingTranslocateData", Treat::kCarried, "player.translocate_*"},
	{"m_requesting_shared_task", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_shared_task_update", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_requested_shared_task_removal", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"respawn_options", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"trapid", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"p_raid_instance", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"cheat_manager", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_list_task_timers_rate_limit", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_external_handin_money_returned", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_external_handin_items_returned", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"client_data_loaded", Treat::kNotCarried, "set when the client finishes its zone-in"},
	{"bind_sight_target", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_AutoAttackPosition", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_AutoAttackTargetLocation", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"aa_los_them_mob", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"los_status", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"los_status_facing", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"qGlobals", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"adventure_request_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"adventure_create_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"adventure_leave_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"adventure_door_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"adventure_stats_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"adventure_leaderboard_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"adv_requested_theme", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"adv_requested_id", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"adv_requested_data", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"adv_requested_member_count", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"adv_data", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"ClientFilters", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"playeraction", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"eqs", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"ip", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"port", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"client_state", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"character_id", Treat::kCarried, "player.character_id"},
	{"WID", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"account_id", Treat::kCarried, "player.account_id"},
	{"account_name", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"loginserver", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"lsaccountid", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"lskey", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"admin", Treat::kCarried, "player.gm (status from the account)"},
	{"guild_id", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"guildrank", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"guild_tribute_opt_in", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"guild_dirty", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_guild_names_sent", Treat::kNotCarried, "rebuilt: the target sends the guild names again at the resume resync"},
	{"GuildBanker", Treat::kDb, "from the guild tables at zone-in"},
	{"duel_target", Treat::kCarried, "player.duel_target"},
	{"duel_challenger", Treat::kCarried, "player.duel_challenger"},
	{"duelaccepted", Treat::kCarried, "player.duel_accepted"},
	{"keyring", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"tellsoff", Treat::kCarried, "player.tellsoff"},
	{"m_hailstone_protocol", Treat::kCarried, "player.hs_protocol"},
	{"m_hailstone_caps", Treat::kCarried, "player.hs_caps"},
	{"m_hailstone_content", Treat::kCarried, "player.hs_content"},
	{"m_hailstone_zoning", Treat::kCarried, "player.hs_zoning"},
	{"m_hailstone_session", Treat::kCarried, "section 15 session blob"},
	{"m_buffered_stream", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_placeholder_wait_timer", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_resume_held", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_parked_stream", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_resume_attaches", Treat::kCarried, "section 15 session blob"},
	{"m_stream_keepalive_ms", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_hailstone_local", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_resync_seq", Treat::kCarried, "section 15 session blob"},
	{"m_resync_counting", Treat::kSession, "C5-8 metrics: only true while SendResync builds a bracket"},
	{"m_resync_bytes", Treat::kSession, "C5-8 metrics: the bytes of the bracket SendResync is building"},
	{"m_resume_silence_start_ms", Treat::kSession, "C5-8 metrics: the old stream's last datagram (steady ms); a new stream or the resume engine sets it again"},
	{"m_resume_offers", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_resync_requests", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_lease_token", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_lease_pending", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_lease_retired", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_hs_move_build", Treat::kSession, "a seamless move's placeholder (C5-5): its quiet zone-in, on the target only"},
	{"m_hs_failover", Treat::kSession, "an unattached crash takeover placeholder on this host"},
	{"m_hs_move_id", Treat::kSession, "a seamless move's placeholder (C5-5): the move it waits on, on the target only"},
	{"m_hs_move_replace_token", Treat::kSession, "a seamless move's placeholder (C5-5): the source's lease token its zone-in replaces"},
	{"m_hs_arrived_move_id", Treat::kSession, "the move it arrived seamlessly by (C5-5): which co-movers have its spawn, on the target only"},
	{"m_hs_move_kept_id", Treat::kSession, "a seamless move's placeholder (C5-5): it kept its source entity id, on the target only"},
	{"m_content_feed_token", Treat::kSession, "not carried (3.11.1): the zone that takes the player issues a new token from its own counter"},
	{"m_content_feed_gate", Treat::kSession, "not carried with the token: requests in flight are dropped and the client asks again"},
	{"m_hailstone_settings_window", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_hailstone_management_window", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_hs_quest_npcs_window", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_hs_quest_npcs_asked", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_hs_zone_links_window", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_hs_zone_links_pushes", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"gm_hide_me", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"LFG", Treat::kCarried, "player.lfg"},
	{"LFP", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"LFGFromLevel", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"LFGToLevel", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"LFGMatchFilter", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"LFGComments", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_is_afk", Treat::kCarried, "player.afk"},
	{"m_is_manual_afk", Treat::kCarried, "player.manual_afk"},
	{"auto_attack", Treat::kCarried, "player.auto_attack"},
	{"auto_fire", Treat::kCarried, "player.auto_fire"},
	{"runmode", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"gmspeed", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"gminvul", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"medding", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"horseId", Treat::kRebuilt, "the horse is remade from the player's mount at zone-in"},
	{"revoked", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"pClientSideTarget", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"weight", Treat::kRebuilt, "recomputed from the inventory"},
	{"berserk", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_merc_auto_assist", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"dead", Treat::kNotCarried, "a dead player is not a client in the zone: it is hovering or zoning to bind"},
	{"controlling_boat_id", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"controlled_mob_id", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"TrackingID", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"trader", Treat::kDb, "bazaar: player DB and the parked list (3.7)"},
	{"trader_id", Treat::kDb, "bazaar: player DB and the parked list (3.7)"},
	{"customer_id", Treat::kDb, "bazaar: player DB and the parked list (3.7)"},
	{"account_creation", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"first_login", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"ingame", Treat::kNotCarried, "set when the client finishes its zone-in"},
	{"mercid", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"mercSlot", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_trader_transaction_date", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_trader_count", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_buyer_id", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_barter_time", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_parcel_platinum", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_parcel_gold", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_parcel_silver", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_parcel_copper", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_parcel_count", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_parcel_enabled", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_parcel_merchant_engaged", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_parcels", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"Haste", Treat::kRebuilt, "recomputed by CalcBonuses"},
	{"tmSitting", Treat::kNotCarried, "the sitting regen stamp: the appearance (sitting) is carried in player.appearance"},
	{"m_last_petition_refresh", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_petition_refresh_seen", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_soulmark_inquiry_seen", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_last_soulmark_inquiry", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_soulmark_add_seen", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_last_soulmark_add", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_feedback_seen", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_last_feedback", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_soulmark_snapshot", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_soulmark_snapshot_account_id", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_soulmark_snapshot_count", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_soulmark_update_seen", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_last_soulmark_update", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"environment_damage_modifier", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"invulnerable_environment_damage", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"display_mob_info_window", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"dev_tools_enabled", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_door_tool_entity_id", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_object_tool_entity_id", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"max_end", Treat::kRebuilt, "recomputed by CalcBonuses"},
	{"current_endurance", Treat::kCarried, "player.endurance"},
	{"m_lock_save_position", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_pp", Treat::kCarried, "player_full.profile (move); player DB"},
	{"m_epp", Treat::kCarried, "player_full.extended (move); player DB"},
	{"m_inv", Treat::kCarried, "player_full.inventory (move); player DB; item timers in player.item_timers"},
	{"m_tradeskill_object", Treat::kCarried, "player.tradeskill_object_entity_id"},
	{"m_petinfo", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_suspendedminion", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_mercinfo", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_inspect_message", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"temp_pvp", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"clientpackets", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_ZoneSummonLocation", Treat::kCarried, "player.summon_x/y/z/heading"},
	{"zonesummon_id", Treat::kCarried, "player.summon_zone_id"},
	{"zonesummon_ignorerestrictions", Treat::kCarried, "player.summon_ignore_restrictions"},
	{"zone_mode", Treat::kCarried, "player.zone_mode"},
	{"last_region_type", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"p_timers", Treat::kDb, "player DB (Client::Save stores them; a move carries the DB's)"},
	{"hpupdate_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"camp_timer", Treat::kCarried, "player.timers"},
	{"bot_camp_timer", Treat::kCarried, "player.timers"},
	{"process_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"consume_food_timer", Treat::kCarried, "player.timers"},
	{"zoneinpacket_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"linkdead_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"dead_timer", Treat::kCarried, "player.timers"},
	{"global_channel_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"fishing_timer", Treat::kCarried, "player.timers"},
	{"endupkeep_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"autosave_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_save_reason", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"tribute_timer", Treat::kCarried, "player.timers"},
	{"proximity_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"TaskPeriodic_Timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"charm_update_timer", Treat::kCarried, "player.timers"},
	{"m_housing_occupancy_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_housing_plot_id", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"rest_timer", Treat::kCarried, "player.timers"},
	{"charm_class_attacks_timer", Treat::kCarried, "player.timers"},
	{"charm_cast_timer", Treat::kCarried, "player.timers"},
	{"qglobal_purge_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"TrackingTimer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"RespawnFromHoverTimer", Treat::kCarried, "player.timers"},
	{"merc_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"anon_toggle_timer", Treat::kCarried, "player.timers"},
	{"afk_toggle_timer", Treat::kCarried, "player.timers"},
	{"helm_toggle_timer", Treat::kCarried, "player.timers"},
	{"aggro_meter_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"consent_throttle_timer", Treat::kCarried, "player.timers"},
	{"dynamiczone_removal_timer", Treat::kCarried, "player.timers"},
	{"task_request_timer", Treat::kCarried, "player.timers"},
	{"pick_lock_timer", Treat::kCarried, "player.timers"},
	{"parcel_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"lazy_load_bank_check_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"bandolier_throttle_timer", Treat::kCarried, "player.timers"},
	{"m_multi_move_hack_log_rate_limit", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_fellowship_xp_toggle_rate_limit", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_fellowship_motd_rate_limit", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_trophy_opt_in_out_rate_limit", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_uptime_request_rate_limit", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_lazy_load_bank", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_lazy_load_sent_bank_slots", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_Proximity", Treat::kRebuilt, "recomputed on the next position update"},
	{"m_client_npc_aggro_scan_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_last_position_before_bulk_update", Treat::kSession, "the network session (client-resume.md): a new stream or the resume engine rebuilds it"},
	{"m_client_bulk_npc_pos_update_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_position_update_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_is_idle", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_afk_reset", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_last_moved", Treat::kNotCarried, "not carried: steady-clock idle time; a player resumes as just moved (auto-AFK a little later)"},
	{"factionvalues", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"tribute_master_id", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"npcflag", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"npclevel", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"bZoning", Treat::kNotCarried, "a move does not start while a zone-in or zone-out is in flight (client-resume.md 8 step 0)"},
	{"tgb", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"instalog", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"last_reported_mana", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"last_reported_endurance", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"last_reported_mana_percent", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"last_reported_endurance_percent", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"AggroCount", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"ooc_regen", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"AreaHPRegen", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"AreaManaRegen", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"AreaEndRegen", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"zone_flags", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"peqzone_flags", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"task_state", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"TotalSecondsPlayed", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_shared_task_id", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_exp_enabled", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_exp_modifiers", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_player_title_sets", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"KarmaUpdateTimer", Treat::kCarried, "player.timers"},
	{"TotalKarma", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"GlobalChatLimiterTimer", Treat::kCarried, "player.timers"},
	{"AttemptedMessages", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_ClientVersion", Treat::kSession, "the client version of the stream: set again when a stream attaches"},
	{"m_ClientVersionBit", Treat::kSession, "the client version of the stream: set again when a stream attaches"},
	{"XPRate", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"alternate_currency_loaded", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"alternate_currency", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"alternate_currency_queued_operations", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"HideCorpseMode", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"PendingGuildInvitation", Treat::kCarried, "player.guild_invitation"},
	{"PendingRezzXP", Treat::kCarried, "player.rez_xp"},
	{"PendingRezzDBID", Treat::kCarried, "player.rez_corpse_db_id"},
	{"PendingRezzSpellID", Treat::kCarried, "player.rez_spell_id"},
	{"PendingRezzCorpseName", Treat::kCarried, "player.rez_corpse_name"},
	{"PlayerBlockedBuffs", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"PetBlockedBuffs", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"DraggedCorpses", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"MaxXTargets", Treat::kRebuilt, "extended targets are rebuilt from the hate lists (3.11.1 deviation, 16.14)"},
	{"XTargetAutoAddHaters", Treat::kRebuilt, "extended targets are rebuilt from the hate lists (16.14)"},
	{"m_dirtyautohaters", Treat::kRebuilt, "extended targets are rebuilt from the hate lists (16.14)"},
	{"m_autohatermgr", Treat::kRebuilt, "extended targets are rebuilt from the hate lists (16.14)"},
	{"m_activeautohatermgr", Treat::kRebuilt, "extended targets are rebuilt from the hate lists (16.14)"},
	{"m_aggrometer", Treat::kRebuilt, "recomputed every aggro_meter_timer tick"},
	{"ItemQuestTimer", Treat::kCarried, "player.timers"},
	{"accountflags", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"initial_respawn_selection", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"interrogateinv_flag", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"client_max_level", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_dz_invite", Treat::kNotCarried, "a dynamic zone invitation in flight: cancelled; the inviter asks again (3.11.1)"},
	{"m_dz_lockouts", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_quest_compass", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_has_quest_compass", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_dynamic_zone_ids", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_completed_shared_tasks", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_reward_selection", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_achievement_state", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_deferred_achievement_state_updates", Treat::kRebuilt, "achievements: the target sets the state-load-pending flag and reloads from the DB (3.11.1)"},
	{"m_achievement_state_load_retry_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_achievement_ownership_reconcile_timer", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_achievement_window_request_rate_limit", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_achievement_compare_request_rate_limit", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_achievement_link_request_rate_limit", Treat::kRebuilt, "process timer or rate limit: starts again on the target"},
	{"m_achievement_inventory_transaction_depth", Treat::kRebuilt, "achievements: the target sets the state-load-pending flag and reloads from the DB (3.11.1)"},
	{"m_achievement_inventory_transaction_update_checkpoint", Treat::kRebuilt, "achievements: the target sets the state-load-pending flag and reloads from the DB (3.11.1)"},
	{"m_achievement_inventory_update_pending", Treat::kRebuilt, "achievements: the target sets the state-load-pending flag and reloads from the DB (3.11.1)"},
	{"m_achievement_inventory_transaction_failed", Treat::kRebuilt, "achievements: the target sets the state-load-pending flag and reloads from the DB (3.11.1)"},
	{"m_achievement_pending_state_updates", Treat::kRebuilt, "achievements: the target sets the state-load-pending flag and reloads from the DB (3.11.1)"},
	{"m_achievement_state_load_pending", Treat::kRebuilt, "achievements: the target sets the state-load-pending flag and reloads from the DB (3.11.1)"},
	{"m_achievement_state_load_send_initial", Treat::kRebuilt, "achievements: the target sets the state-load-pending flag and reloads from the DB (3.11.1)"},
	{"m_achievement_state_load_allow_disabled", Treat::kRebuilt, "achievements: the target sets the state-load-pending flag and reloads from the DB (3.11.1)"},
	{"bot_owner_options", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_bot_pulling", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_bot_precombat", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"bot_assistee", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_bot_spell_settings", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"_illusion_block", Treat::kNotCarried, "short-lived or derived: rebuilt by the zone-in or the next update"},
	{"m_mail_key_full", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_mail_key", Treat::kDb, "player DB: loaded at zone-in (a move: from the carried player_full or the DB)"},
	{"m_group_invites", Treat::kNotCarried, "group invitations in flight: world holds or forwards them (7.3); cancelled by a takeover"},
	{"m_group_invite_rate", Treat::kRebuilt, "rate limit: starts again on the target"},
};
// clang-format on

MobRef RefOf(Mob *m)
{
	MobRef r;
	if (!m) {
		return r;
	}
	r.entity_id = m->GetID();
	r.uid       = m->GetUid();
	if (m->IsClient()) {
		r.character_id = m->CastToClient()->CharacterID();
	}
	return r;
}

MobRef RefOfId(uint32 id)
{
	return id ? RefOf(entity_list.GetMob(static_cast<uint16>(id))) : MobRef{};
}

Mob *Find(const MobLookup &lookup, const MobRef &ref)
{
	uint16 id = 0;
	if (ref.empty() || ResolveRef(ref, lookup, id) == RefFound::kNone) {
		return nullptr;
	}
	return entity_list.GetMob(id);
}

std::string Hex(uint64 v) { return fmt::format("0x{:016x}", v); }

std::string NameOf(Mob *m) { return m ? std::string(m->GetCleanName()) : std::string("none"); }

// The clients a save carries: loaded (past the zone-in's character load), not a session a ghost hand-over retired.
// In entity id order.
std::vector<Client *> CarriedClients()
{
	std::vector<Client *> out;
	for (const auto &[id, c] : entity_list.GetClientList()) {
		if (c && c->GetID() != 0 && c->ClientDataLoaded() && c->CharacterID() != 0) {
			out.push_back(c);
		}
	}
	std::sort(out.begin(), out.end(), [](Client *a, Client *b) { return a->GetID() < b->GetID(); });
	return out;
}

int32 TimeLeftS(uint32 until_ms, uint32 now)
{
	return static_cast<int32>(until_ms - now) / 1000;
}

bool HoldOver(const HeldPlayers &h, uint32 now)
{
	return static_cast<int32>(h.until_ms - now) < 0;
}

std::string TradeText(Client *c)
{
	if (!c->trade || c->trade->state == TradeNone) {
		return "none";
	}
	Mob *with = c->trade->With();
	auto state = [](Mob *m) -> const char * {
		if (!m || !m->trade) {
			return "none";
		}
		switch (m->trade->state) {
			case TradeNone:       return "none";
			case Trading:         return "trading";
			case TradeAccepted:   return "accepted";
			case TradeCompleting: return "completing";
		}
		return "?";
	};
	return fmt::format("with {} mine {} theirs {} coin {}/{}/{}/{}", NameOf(with), state(c), state(with), c->trade->pp,
		c->trade->gp, c->trade->sp, c->trade->cp);
}

} // namespace

size_t ZoneAccess::ClientMemberCount() { return std::size(kClientMembers); }

// ---------------------------------------------------------------------------------------------------------------------
// The record

Timer *ZoneAccess::PlayerTimerOf(Client *c, uint32 id)
{
	switch (id) {
		case kPlayerTimerCamp:              return &c->camp_timer;
		case kPlayerTimerConsumeFood:       return &c->consume_food_timer;
		case kPlayerTimerTribute:           return &c->tribute_timer;
		case kPlayerTimerRest:              return &c->rest_timer;
		case kPlayerTimerAnonToggle:        return &c->anon_toggle_timer;
		case kPlayerTimerAfkToggle:         return &c->afk_toggle_timer;
		case kPlayerTimerHelmToggle:        return &c->helm_toggle_timer;
		case kPlayerTimerFishing:           return &c->fishing_timer;
		case kPlayerTimerDead:              return &c->dead_timer;
		case kPlayerTimerRespawnFromHover:  return &c->RespawnFromHoverTimer;
		case kPlayerTimerPickLock:          return &c->pick_lock_timer;
		case kPlayerTimerCharmUpdate:       return &c->charm_update_timer;
		case kPlayerTimerCharmClassAttacks: return &c->charm_class_attacks_timer;
		case kPlayerTimerCharmCast:         return &c->charm_cast_timer;
		case kPlayerTimerDynamicZoneRemoval: return &c->dynamiczone_removal_timer;
		case kPlayerTimerConsentThrottle:   return &c->consent_throttle_timer;
		case kPlayerTimerBandolierThrottle: return &c->bandolier_throttle_timer;
		case kPlayerTimerTaskRequest:       return &c->task_request_timer;
		case kPlayerTimerTrophy:            return &c->m_trophy_timer;
		case kPlayerTimerPowerSource:       return &c->m_power_source_timer;
		case kPlayerTimerItemQuest:         return &c->ItemQuestTimer;
		case kPlayerTimerGlobalChatLimiter: return c->GlobalChatLimiterTimer;
		case kPlayerTimerKarmaUpdate:       return c->KarmaUpdateTimer;
		case kPlayerTimerBotCamp:           return &c->bot_camp_timer;
		default:                            return nullptr;
	}
}

namespace {

// The items whose quest timers a player record carries: the possessions and the bags in them, by slot.
template <typename F>
void ForEachHeldItem(Client *c, F &&f)
{
	auto &inv = c->GetInv();
	for (int16 slot = EQ::invslot::POSSESSIONS_BEGIN; slot <= EQ::invslot::POSSESSIONS_END; ++slot) {
		EQ::ItemInstance *inst = inv.GetItem(slot);
		if (!inst) {
			continue;
		}
		f(slot, inst);
		if (!inst->IsClassBag()) {
			continue;
		}
		for (uint8 sub = EQ::invbag::SLOT_BEGIN; sub <= EQ::invbag::SLOT_END; ++sub) {
			const int16 bag_slot = EQ::InventoryProfile::CalcSlotId(slot, sub);
			if (EQ::ItemInstance *in_bag = inv.GetItem(bag_slot)) {
				f(bag_slot, in_bag);
			}
		}
	}
}

} // namespace

PlayerRecord ZoneAccess::PlayerToRecord(Client *c, uint32 now)
{
	PlayerRecord r;
	r.character_id = c->CharacterID();
	r.account_id   = c->AccountID();
	r.entity_id    = c->GetID();
	r.name         = c->GetName();
	r.gm           = c->GetGM();
	r.x            = c->GetX();
	r.y            = c->GetY();
	r.z            = c->GetZ();
	r.heading      = c->GetHeading();
	r.hp           = c->GetHP();
	r.mana         = c->GetMana();
	r.endurance    = c->GetEndurance();
	r.appearance   = static_cast<uint32>(c->GetAppearance());
	r.afk          = c->m_is_afk;
	r.manual_afk   = c->m_is_manual_afk;
	r.lfg          = c->LFG;
	r.target       = RefOf(c->GetTarget());
	r.auto_attack  = c->auto_attack;
	r.auto_fire    = c->auto_fire;
	r.feigned      = c->feigned;
	r.pet          = RefOf(c->GetPet());
	r.merchant     = RefOfId(c->m_merchant_session_entity_id);
	r.looting      = RefOfId(c->entity_id_being_looted);
	r.tradeskill_object_entity_id = c->m_tradeskill_object ? c->m_tradeskill_object->GetID() : 0;
	{
		const ZoneFence::Seqs seqs = ZoneFence::Get(c->CharacterID()); // S5-20: the takeover's copy-or-DB choice
		r.save_seq   = seqs.save_seq;
		r.seqs_known = seqs.known;
	}
	r.rez_xp           = c->PendingRezzXP;
	r.rez_corpse_db_id = c->PendingRezzDBID;
	r.rez_spell_id     = c->PendingRezzSpellID;
	r.rez_corpse_name  = c->PendingRezzCorpseName;
	r.translocate_pending = c->PendingTranslocate;
	if (c->PendingTranslocate) {
		r.translocate_time        = static_cast<int64>(c->TranslocateTime);
		r.translocate_zone_id     = c->PendingTranslocateData.zone_id;
		r.translocate_instance_id = c->PendingTranslocateData.instance_id;
		r.translocate_x           = c->PendingTranslocateData.x;
		r.translocate_y           = c->PendingTranslocateData.y;
		r.translocate_z           = c->PendingTranslocateData.z;
		r.translocate_heading     = c->PendingTranslocateData.heading;
		r.translocate_spell_id    = c->PendingTranslocateData.spell_id;
	}
	r.sacrifice_pending = c->PendingSacrifice;
	if (c->PendingSacrifice) {
		r.sacrifice_caster = RefOfId(c->sacrifice_caster_id);
	}
	r.duel_target     = RefOfId(c->duel_target);
	r.duel_challenger = RefOfId(c->duel_challenger);
	r.duel_accepted   = c->duelaccepted;
	r.guild_invitation = c->PendingGuildInvitation;
	r.summon_zone_id   = c->zonesummon_id;
	if (c->zonesummon_id != 0) {
		r.summon_x       = c->m_ZoneSummonLocation.x;
		r.summon_y       = c->m_ZoneSummonLocation.y;
		r.summon_z       = c->m_ZoneSummonLocation.z;
		r.summon_heading = c->m_ZoneSummonLocation.w;
		r.summon_ignore_restrictions = c->zonesummon_ignorerestrictions;
	}
	r.zone_mode   = static_cast<uint32>(c->zone_mode);
	r.hs_protocol = c->m_hailstone_protocol;
	r.hs_caps     = c->m_hailstone_caps;
	r.hs_content  = c->m_hailstone_content;
	r.hs_zoning   = c->m_hailstone_zoning;
	r.tellsoff    = c->tellsoff;
	r.pvp_prompt_pending = c->m_pvp_prompt_pending;
	r.pvp_prompt_age_ms  = c->m_pvp_prompt_sent_ms ? std::max<uint32>(now - c->m_pvp_prompt_sent_ms, 1) : 0;
	r.timers.reserve(kPlayerTimerLast);
	for (uint32 id = 1; id <= kPlayerTimerLast; ++id) {
		if (Timer *t = PlayerTimerOf(c, id)) {
			r.timers.push_back(PlayerTimerRecord{id, Settled(t->SaveState())});
		}
	}
	ForEachHeldItem(c, [&](int16 slot, EQ::ItemInstance *inst) {
		for (const auto &[name, t] : inst->GetTimers()) { // a std::map: by name
			PlayerItemTimerRecord it;
			it.slot   = slot;
			it.serial = inst->GetSerialNumber();
			it.item_id = inst->GetID();
			it.name   = name;
			it.timer  = Settled(t.SaveState());
			r.item_timers.push_back(std::move(it));
		}
	});
	return r;
}

namespace {

PlayerFullRecord FullOf(Client *c)
{
	PlayerFullRecord f;
	f.character_id = c->CharacterID();
	const auto seqs = ZoneFence::Get(c->CharacterID());
	f.unit_seq   = seqs.unit_seq;
	f.save_seq   = seqs.save_seq;
	f.seqs_known = seqs.known;
	f.layout     = PlayerFullLayout(sizeof(PlayerProfile_Struct), sizeof(ExtendedProfile_Struct));
	f.profile.assign(reinterpret_cast<const char *>(&c->GetPP()), sizeof(PlayerProfile_Struct));
	f.extended.assign(reinterpret_cast<const char *>(&c->GetEPP()), sizeof(ExtendedProfile_Struct));
	auto &inv = c->GetInv();
	auto range = [&](int16 begin, int16 end) {
		for (int16 slot = begin; slot <= end; ++slot) {
			if (const EQ::ItemInstance *inst = inv.GetItem(slot)) {
				std::string bytes = hs::ground_items::EncodeItem(hs::ground_items::FromInstance(*inst));
				if (!bytes.empty()) {
					f.inventory.push_back(PlayerFullItemRecord{slot, std::move(bytes)});
				}
			}
		}
	};
	range(EQ::invslot::POSSESSIONS_BEGIN, EQ::invslot::POSSESSIONS_END);
	range(EQ::invslot::TRADE_BEGIN, EQ::invslot::TRADE_END);
	range(EQ::invslot::BANK_BEGIN, EQ::invslot::BANK_END);
	range(EQ::invslot::SHARED_BANK_BEGIN, EQ::invslot::SHARED_BANK_END);
	std::sort(f.inventory.begin(), f.inventory.end(),
		[](const PlayerFullItemRecord &a, const PlayerFullItemRecord &b) { return a.slot < b.slot; });
	return f;
}

MemberKind KindOfMember(Mob *m)
{
	if (m && m->IsBot()) {
		return MemberKind::kBot;
	}
	if (m && m->IsMerc()) {
		return MemberKind::kMerc;
	}
	return MemberKind::kClient;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Gather

void ZoneAccess::GatherPlayers(PlayerState &out, NpcCombatState &combat, bool with_full)
{
	out = PlayerState{};
	out.has_players = true;
	const uint32 now = Timer::GetCurrentTime();
	const std::vector<Client *> clients = CarriedClients();
	std::set<Client *> carried(clients.begin(), clients.end());
	const size_t blob_max = static_cast<size_t>(std::max(0, RuleI(ZoneState, SessionBlobMax)));
	for (size_t i = 0; i < clients.size(); ++i) {
#if defined(__GNUC__) || defined(__clang__)
		if (i + 2 < clients.size()) {
			auto *next = clients[i + 2];
			__builtin_prefetch(&next->camp_timer);
			__builtin_prefetch(&next->m_hailstone_session);
			if (const auto *list = next->GetBuffs()) {
				const int slots = next->GetMaxTotalSlots();
				for (int slot = 0; slot < slots; ++slot) {
					__builtin_prefetch(&list[slot].spellid);
				}
			}
		}
#endif
		Client *c = clients[i];
		const uint64 uid = c->GetUid();
		out.players.emplace(uid, PlayerToRecord(c, now));
		BuffsOf(c, combat);
		std::string blob = SessionBlobOf(c);
		if (!blob.empty()) {
			if (SessionBlobFits(blob.size(), blob_max)) {
				out.sessions[uid] = SessionRecord{c->CharacterID(), std::move(blob)};
			} else {
				LogInfo("zonestate: the session blob of [{}] ({} bytes) is over ZoneState:SessionBlobMax [{}]: not carried",
					c->GetCleanName(), blob.size(), blob_max);
			}
		}
		if (with_full) {
			out.full[uid] = FullOf(c);
		}
		// A player-player trade, once (from the side with the lower character id), when both are carried.
		if (c->trade && c->trade->state != TradeNone) {
			Mob *with = c->trade->With();
			Client *o = with && with->IsClient() ? with->CastToClient() : nullptr;
			if (o && carried.count(o) && c->CharacterID() < o->CharacterID() && o->trade && o->trade->With() == c) {
				TradeRecord t;
				t.a_character_id = c->CharacterID();
				t.b_character_id = o->CharacterID();
				t.a_state = static_cast<TradeSide>(c->trade->state);
				t.b_state = static_cast<TradeSide>(o->trade->state);
				t.a_coin  = TradeCoin{static_cast<uint32>(c->trade->pp), static_cast<uint32>(c->trade->gp),
					static_cast<uint32>(c->trade->sp), static_cast<uint32>(c->trade->cp)};
				t.b_coin  = TradeCoin{static_cast<uint32>(o->trade->pp), static_cast<uint32>(o->trade->gp),
					static_cast<uint32>(o->trade->sp), static_cast<uint32>(o->trade->cp)};
				out.trades[TradeUid(t.a_character_id, t.b_character_id)] = t;
			}
		}
	}

	// Groups and raids with a carried player in them.
	for (Group *g : entity_list.GetGroupList()) {
		if (!g || g->GetID() == 0) {
			continue;
		}
		GroupRecord gr;
		gr.group_id = g->GetID();
		gr.leader   = g->GetLeaderName();
		bool any = false;
		for (int i = 0; i < MAX_GROUP_MEMBERS; ++i) {
			if (g->membername[i][0] == '\0') {
				continue;
			}
			GroupMemberRecord m;
			Mob *mob = g->members[i];
			m.name = g->membername[i];
			m.kind = KindOfMember(mob);
			m.here = mob != nullptr;
			if (mob && mob->IsClient()) {
				m.character_id = mob->CastToClient()->CharacterID();
				any = any || carried.count(mob->CastToClient());
			}
			gr.members.push_back(std::move(m));
		}
		gr.main_tank = g->GetMainTankName();
		gr.assist    = g->GetMainAssistName();
		gr.puller    = g->GetPullerName();
		if (any) {
			out.groups[GroupUid(gr.group_id)] = std::move(gr);
		}
	}
	for (Raid *r : entity_list.GetRaidList()) {
		if (!r || r->GetID() == 0) {
			continue;
		}
		RaidRecord rr;
		rr.raid_id = r->GetID();
		rr.leader  = r->leadername;
		bool any = false;
		for (const RaidMember &m : r->members) {
			if (m.member_name[0] == '\0') {
				continue;
			}
			RaidMemberRecord e;
			e.name         = m.member_name;
			e.group_number = m.group_number;
			e.group_leader = m.is_group_leader;
			e.raid_leader  = m.is_raid_leader;
			e.kind         = m.is_bot ? MemberKind::kBot : MemberKind::kClient;
			e.here         = m.member != nullptr;
			// A bot member's `member` is its Bot forced to Client* (Raid::VerifyRaid): no Client field may be read
			// through it. A bot's character_id stays 0 (as in a group record); its name names it.
			if (m.member && !m.is_bot) {
				e.character_id = m.member->CharacterID();
				any = any || carried.count(m.member);
			}
			rr.members.push_back(std::move(e));
		}
		std::sort(rr.members.begin(), rr.members.end(),
			[](const RaidMemberRecord &a, const RaidMemberRecord &b) { return a.name < b.name; });
		if (any) {
			out.raids[RaidUid(rr.raid_id)] = std::move(rr);
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Load

void ZoneAccess::PlacePlayers(const PlayerState &in, std::map<uint64, Client *> &placed, std::vector<std::string> &notes)
{
	std::map<uint32, uint64> by_character;
	for (const auto &[uid, r] : in.players) {
		by_character[r.character_id] = uid;
	}
	for (Client *c : CarriedClients()) {
		auto it = by_character.find(c->CharacterID());
		if (it == by_character.end()) {
			notes.push_back(fmt::format("player {} here is not in the state; it stays as it is", c->GetCleanName()));
			continue;
		}
		const PlayerRecord &r = in.players.at(it->second);
		if (r.entity_id != c->GetID()) {
			notes.push_back(fmt::format("player {} keeps entity id {} (entity id {} in the state)", c->GetCleanName(),
				c->GetID(), r.entity_id));
		}
		c->m_uid = it->second;
		placed[it->second] = c;
	}
}

void ZoneAccess::ApplyPlayerRecord(Client *c, const PlayerRecord &r, LoadKind kind, std::vector<std::string> &notes)
{
	const MobLookup lookup = MakeLookup();
	const uint32 now = Timer::GetCurrentTime();
	const std::string who = c->GetCleanName();

	// Position: a player that moved since the save is put back where it was, through a move the client follows.
	const float dx = c->GetX() - r.x, dy = c->GetY() - r.y, dz = c->GetZ() - r.z;
	if (std::sqrt(dx * dx + dy * dy + dz * dz) > 1.0f && zone) {
		c->MovePC(zone->GetZoneID(), zone->GetInstanceID(), r.x, r.y, r.z, r.heading, 0, SummonPC);
		notes.push_back(fmt::format("player {}: moved back to {:.1f}, {:.1f}, {:.1f}", who, r.x, r.y, r.z));
	}

	// Vitals (the buffs went in first: their bonuses are part of the maxima).
	const int64 hp = std::min<int64>(r.hp, c->GetMaxHP()), mana = std::min<int64>(r.mana, c->GetMaxMana());
	const int32 end = static_cast<int32>(std::min<int64>(r.endurance, c->GetMaxEndurance()));
	if (hp != c->GetHP() || mana != c->GetMana() || end != c->GetEndurance()) {
		c->SetHP(hp);
		c->SetMana(mana);
		c->SetEndurance(end);
		c->SendHPUpdate(true);
		c->SendManaUpdate();
		c->SendEnduranceUpdate();
	}
	if (static_cast<uint32>(c->GetAppearance()) != r.appearance) {
		c->SetAppearance(static_cast<EmuAppearance>(r.appearance), false);
	}
	if (c->m_is_afk != r.afk) {
		c->SetAFK(r.afk ? 1 : 0);
	}
	c->m_is_manual_afk = r.manual_afk;
	c->LFG             = r.lfg;

	// Combat.
	Mob *target = Find(lookup, r.target);
	if (!r.target.empty() && !target) {
		notes.push_back(fmt::format("player {}: its target is not here", who));
	}
	if (c->GetTarget() != target) {
		c->SetTarget(target);
	}
	c->auto_attack = r.auto_attack;
	c->auto_fire   = r.auto_fire;
	if (c->feigned != r.feigned) {
		c->SetFeigned(r.feigned);
	}

	// Merchant, loot, a world container in use.
	Mob *merchant = Find(lookup, r.merchant);
	c->m_merchant_session_entity_id = merchant ? merchant->GetID() : 0;
	Mob *looted = Find(lookup, r.looting);
	if (!r.looting.empty() && !looted) {
		notes.push_back(fmt::format("player {}: the corpse it was looting is not here", who));
	}
	c->entity_id_being_looted = looted ? looted->GetID() : 0;
	if (r.tradeskill_object_entity_id != 0) {
		Object *o = entity_list.GetObjectByID(r.tradeskill_object_entity_id);
		if (o && (o->user == nullptr || o->user == c) && (!c->m_tradeskill_object || c->m_tradeskill_object == o)) {
			o->user                 = c;
			c->m_tradeskill_object  = o;
		} else if (c->m_tradeskill_object != o) {
			notes.push_back(fmt::format("player {}: the world container {} it had open is not free here", who,
				r.tradeskill_object_entity_id));
		}
	}

	// Offers (OffersAfterLoad decided what a load of this kind keeps).
	c->PendingRezzXP         = r.rez_xp;
	c->PendingRezzDBID       = r.rez_corpse_db_id;
	c->PendingRezzSpellID    = r.rez_spell_id;
	c->PendingRezzCorpseName = r.rez_corpse_name;
	c->PendingTranslocate    = r.translocate_pending;
	c->TranslocateTime       = static_cast<time_t>(r.translocate_time);
	c->PendingTranslocateData.zone_id     = r.translocate_zone_id;
	c->PendingTranslocateData.instance_id = static_cast<uint16>(r.translocate_instance_id);
	c->PendingTranslocateData.x           = r.translocate_x;
	c->PendingTranslocateData.y           = r.translocate_y;
	c->PendingTranslocateData.z           = r.translocate_z;
	c->PendingTranslocateData.heading     = r.translocate_heading;
	c->PendingTranslocateData.spell_id    = r.translocate_spell_id;
	c->PendingSacrifice    = r.sacrifice_pending;
	Mob *sac = Find(lookup, r.sacrifice_caster);
	c->sacrifice_caster_id = sac ? sac->GetID() : 0;
	Mob *duel_t = Find(lookup, r.duel_target);
	Mob *duel_c = Find(lookup, r.duel_challenger);
	if ((!r.duel_target.empty() && !duel_t) || (!r.duel_challenger.empty() && !duel_c)) {
		notes.push_back(fmt::format("player {}: the other side of its duel is not here: the duel ends", who));
		duel_t = duel_c = nullptr;
	}
	c->duel_target     = duel_t ? duel_t->GetID() : 0;
	c->duel_challenger = duel_c ? duel_c->GetID() : 0;
	c->duelaccepted    = (duel_t || duel_c) && r.duel_accepted;
	c->PendingGuildInvitation = r.guild_invitation;
	c->zonesummon_id                 = static_cast<uint16>(r.summon_zone_id);
	c->m_ZoneSummonLocation          = glm::vec4(r.summon_x, r.summon_y, r.summon_z, r.summon_heading);
	c->zonesummon_ignorerestrictions = static_cast<uint8>(r.summon_ignore_restrictions);
	c->zone_mode                     = static_cast<ZoneMode>(r.zone_mode);

	// The Hailstone handshake belongs to the connection: a load in place keeps the live one (the same session), a client
	// made for a move or a takeover takes the record's (the handshake is not repeated).
	if (kind != LoadKind::kInPlace) {
		c->m_hailstone_protocol = static_cast<uint16>(r.hs_protocol);
		c->m_hailstone_caps     = r.hs_caps;
		c->m_hailstone_content  = r.hs_content;
		c->m_hailstone_zoning   = r.hs_zoning;
	} else if (c->m_hailstone_protocol != r.hs_protocol || c->m_hailstone_caps != r.hs_caps) {
		notes.push_back(fmt::format("player {}: its Hailstone handshake here (protocol {}, caps {:#x}) is not the "
			"state's (protocol {}, caps {:#x}); the live one stays", who, c->m_hailstone_protocol, c->m_hailstone_caps,
			r.hs_protocol, r.hs_caps));
	}
	// The content-feed token is not carried (3.11.1): a load in place keeps the live one, which world's answers name.
	c->tellsoff             = r.tellsoff;
	c->m_pvp_prompt_pending = r.pvp_prompt_pending;
	c->m_pvp_prompt_sent_ms = r.pvp_prompt_age_ms ? now - r.pvp_prompt_age_ms : 0;

	// Timers and item timers.
	for (const PlayerTimerRecord &t : r.timers) {
		if (Timer *timer = PlayerTimerOf(c, t.id)) {
			timer->LoadState(t.timer);
		}
	}
	// By slot and item id (ItemTimerMatches): a Client loaded from the DB (a move, a takeover) has new serial numbers.
	std::map<int16, EQ::ItemInstance *> items;
	ForEachHeldItem(c, [&](int16 slot, EQ::ItemInstance *inst) { items[slot] = inst; });
	for (const PlayerItemTimerRecord &t : r.item_timers) {
		auto it = items.find(static_cast<int16>(t.slot));
		if (it == items.end() ||
			!ItemTimerMatches(t, t.slot, it->second->GetID(), it->second->GetSerialNumber())) {
			notes.push_back(fmt::format("player {}: the item {} in slot {} with timer {} is not there any more", who,
				t.item_id, t.slot, t.name));
			continue;
		}
		if (it->second->GetSerialNumber() != t.serial && kind == LoadKind::kInPlace) {
			notes.push_back(fmt::format("player {}: the item {} in slot {} is another copy of it (serial {}, {} in the "
				"state): its timer {} goes on it", who, t.item_id, t.slot, it->second->GetSerialNumber(), t.serial,
				t.name));
		}
		it->second->GetTimers()[t.name].LoadState(t.timer);
	}
}

void ZoneAccess::ApplyGroups(const PlayerState &in, std::vector<std::string> &notes)
{
	// World owns groups and raids (world-ha.md 4.3): a load checks the zone's against the state and says what differs.
	for (const auto &[uid, gr] : in.groups) {
		Group *g = entity_list.GetGroupByID(gr.group_id);
		if (!g) {
			notes.push_back(fmt::format("group {} of the state is not here (it ended or its members left)", gr.group_id));
			continue;
		}
		std::set<std::string> now, then;
		for (int i = 0; i < MAX_GROUP_MEMBERS; ++i) {
			if (g->membername[i][0] != '\0') {
				now.insert(g->membername[i]);
			}
		}
		for (const auto &m : gr.members) {
			then.insert(m.name);
		}
		if (now != then) {
			notes.push_back(fmt::format("group {}: members {} here, {} in the state", gr.group_id,
				Strings::Join(std::vector<std::string>(now.begin(), now.end()), ","),
				Strings::Join(std::vector<std::string>(then.begin(), then.end()), ",")));
		}
		if (g->GetLeaderName() != gr.leader) {
			notes.push_back(fmt::format("group {}: leader {} here, {} in the state", gr.group_id, g->GetLeaderName(),
				gr.leader));
		}
		// A member here that the group lost hold of (its pointer cleared) is put back.
		for (const auto &m : gr.members) {
			if (m.kind != MemberKind::kClient || m.character_id == 0) {
				continue;
			}
			Client *c = entity_list.GetClientByCharID(m.character_id);
			if (c && now.count(m.name) && !g->IsGroupMember(c)) {
				g->UpdatePlayer(c);
				notes.push_back(fmt::format("group {}: {} linked to it again", gr.group_id, m.name));
			}
		}
	}
	for (const auto &[uid, rr] : in.raids) {
		Raid *r = entity_list.GetRaidByID(rr.raid_id);
		if (!r) {
			notes.push_back(fmt::format("raid {} of the state is not here", rr.raid_id));
			continue;
		}
		size_t now = 0;
		for (const RaidMember &m : r->members) {
			now += m.member_name[0] != '\0';
		}
		if (now != rr.members.size()) {
			notes.push_back(fmt::format("raid {}: {} members here, {} in the state", rr.raid_id, now, rr.members.size()));
		}
	}
}

void ZoneAccess::ApplyTrades(const PlayerState &in, LoadKind kind, std::vector<std::string> &notes)
{
	for (const auto &[uid, saved] : in.trades) {
		TradeRecord t;
		if (!TradeAfterLoad(kind, saved, t)) {
			notes.push_back(fmt::format("trade of characters {} and {}: cancelled ({})", saved.a_character_id,
				saved.b_character_id, LoadKindName(kind)));
			continue;
		}
		Client *a = entity_list.GetClientByCharID(t.a_character_id);
		Client *b = entity_list.GetClientByCharID(t.b_character_id);
		if (!a || !b || !a->trade || !b->trade || a->trade->With() != b || b->trade->With() != a) {
			notes.push_back(fmt::format("trade of characters {} and {}: not open here any more; not opened again",
				t.a_character_id, t.b_character_id));
			continue;
		}
		const bool was_accepted = a->trade->state != Trading || b->trade->state != Trading;
		a->trade->state = static_cast<TradeState>(t.a_state);
		b->trade->state = static_cast<TradeState>(t.b_state);
		// Coin in a trade has left the player's purse already (Client::OPMoveCoin): a load never changes it.
		const TradeCoin a_now{static_cast<uint32>(a->trade->pp), static_cast<uint32>(a->trade->gp),
			static_cast<uint32>(a->trade->sp), static_cast<uint32>(a->trade->cp)};
		const TradeCoin b_now{static_cast<uint32>(b->trade->pp), static_cast<uint32>(b->trade->gp),
			static_cast<uint32>(b->trade->sp), static_cast<uint32>(b->trade->cp)};
		if (a_now != t.a_coin || b_now != t.b_coin) {
			notes.push_back(fmt::format("trade of {} and {}: its coin changed since the save; the coin here stays",
				a->GetCleanName(), b->GetCleanName()));
		}
		// Each client's trade window clears its accept marks when the other side's offer changes: a coin update of
		// nothing from the other side, so both must accept again what they see.
		if (was_accepted) {
			for (Client *to : {a, b}) {
				Client *from = to == a ? b : a;
				auto outapp = new EQApplicationPacket(OP_TradeCoins, sizeof(TradeCoin_Struct));
				auto *tcs = reinterpret_cast<TradeCoin_Struct *>(outapp->pBuffer);
				tcs->trader   = to->GetID(); // as Client::OPMoveCoin fills it: the recipient's id
				tcs->slot     = 0;
				tcs->unknown5 = 0x4fD2;
				tcs->unknown7 = 0;
				tcs->amount   = 0;
				to->QueuePacket(outapp);
				safe_delete(outapp);
				to->Message(Chat::Yellow, "The trade with %s was reset: accept it again.", from->GetCleanName());
			}
		}
		notes.push_back(fmt::format("trade of {} and {}: kept, both must accept again", a->GetCleanName(),
			b->GetCleanName()));
	}
}

void ZoneAccess::ApplyPlayers(const PlayerState &in, LoadKind kind, const std::map<uint64, Client *> &placed,
	const CompanionState *companions, const NpcCombatState *combat, const MobLookup &lookup,
	std::vector<std::string> &notes, bool hold)
{
	const uint32 now = Timer::GetCurrentTime();
	std::set<uint32> here;
	for (Client *c : CarriedClients()) {
		here.insert(c->CharacterID());
	}

	for (const auto &[uid, c] : placed) {
		std::vector<std::string> cancelled;
		const PlayerRecord r = OffersAfterLoad(kind, in.players.at(uid), cancelled);
		for (const auto &what : cancelled) {
			notes.push_back(fmt::format("player {}: its {} is cancelled ({})", c->GetCleanName(), what, LoadKindName(kind)));
		}
		if (combat) {
			NpcCombatState before;
			BuffsOf(c, before);
			if (ApplyMobBuffs(c, uid, *combat, lookup, notes)) {
				NpcCombatState after;
				BuffsOf(c, after);
				if (before.buffs != after.buffs) {
					ClientPatch::SendFullBuffRefresh(c);
				}
			}
		}
		ApplyPlayerRecord(c, r, kind, notes);
		if (auto s = in.sessions.find(uid); s != in.sessions.end()) {
			ApplySessionBlob(c, s->second.blob, kind, notes);
		}
	}

	// A carried copy of a character (a planned move's): would the target use it? (7.5; the move is S5-17's.)
	for (const auto &[uid, f] : in.full) {
		const auto seqs = ZoneFence::Get(f.character_id);
		const FullCopyUse use = UseCarriedCopy(f, LeaseSeqs{seqs.unit_seq, seqs.save_seq, seqs.known},
			PlayerFullLayout(sizeof(PlayerProfile_Struct), sizeof(ExtendedProfile_Struct)));
		notes.push_back(fmt::format("player_full of character {} (unit_seq {} save_seq {}, the lease here {} {}{}): {}",
			f.character_id, f.unit_seq, f.save_seq, seqs.unit_seq, seqs.save_seq, seqs.known ? "" : " unknown",
			FullCopyUseName(use)));
	}

	ApplyGroups(in, notes);
	ApplyTrades(in, kind, notes);

	// What the state has of players who are not here: held until each arrives (question 17.13).
	if (!hold) {
		return;
	}
	auto held = std::make_shared<HeldPlayers>();
	held->kind     = kind;
	held->started_unix = static_cast<uint32>(time(nullptr));
	held->until_ms = now + static_cast<uint32>(HoldMs(static_cast<uint32>(std::max(0, RuleI(ZoneState, ResumeWaitSeconds))),
		static_cast<uint32>(std::max(0, RuleI(Zone, ClientLinkdeadMS)))));
	held->players  = PlanHeld(in, companions ? *companions : CompanionState{}, combat ? *combat : NpcCombatState{}, here);
	for (const auto &[cid, h] : held->players) {
		std::vector<std::string> what;
		if (h.player) {
			what.push_back("its record");
		}
		if (!h.companions.bots.empty()) {
			what.push_back(fmt::format("{} bot(s)", h.companions.bots.size()));
		}
		if (!h.companions.mercs.empty()) {
			what.push_back(fmt::format("{} merc(s)", h.companions.mercs.size()));
		}
		if (!h.companions.pets.empty()) {
			what.push_back(fmt::format("{} pet(s)", h.companions.pets.size()));
		}
		if (!h.trades.empty()) {
			notes.push_back(fmt::format("character {} is not here: its trade is not opened again", cid));
		}
		notes.push_back(fmt::format("character {} ({}) is not here: {} held for its arrival ({} s)", cid,
			h.player ? h.player->name : std::string("no record"), Strings::Join(what, ", "),
			TimeLeftS(held->until_ms, now)));
	}
	if (zone) {
		zone->m_held_players = held->players.empty() ? nullptr : held;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Arrival

void ZoneAccess::PlayerArrived(Client *c, Arrival how)
{
	if (!zone || !zone->m_held_players || !c) {
		return;
	}
	HeldPlayers &hp = *zone->m_held_players;
	const uint32 now = Timer::GetCurrentTime();
	if (HoldOver(hp, now)) {
		if (!hp.players.empty()) {
			LogInfo("zonestate: the hold of the last load ran out; [{}] held player(s) dropped", hp.players.size());
		}
		zone->m_held_players.reset();
		return;
	}
	auto it = hp.players.find(c->CharacterID());
	if (it == hp.players.end()) {
		return;
	}
	const HeldPlayer held = std::move(it->second);
	hp.players.erase(it);
	HeldPlayers::ZoneEntry entry;
	bool noted = false;
	if (auto e = hp.zone_entries.find(c->CharacterID()); e != hp.zone_entries.end()) {
		entry = e->second;
		noted = true;
		hp.zone_entries.erase(e);
	}
	const char *kind = how == Arrival::kResume ? "resume" : "zone-in";

	// A zone-in uses the hold only for an owner who was away the whole time (ZoneInDropsHold): one that played on
	// elsewhere has newer bots, pet and fights than the held records (its pet may have died, a bot been camped).
	if (how == Arrival::kZoneIn) {
		const char *why = !noted ? "its zone-in was not noted" :
			hp.kind == LoadKind::kMove ? MoveZoneInDropsHold(entry.last_save_unix, hp.started_unix) :
			ZoneInDropsHold(entry.login_from_world, entry.last_save_unix, hp.started_unix);
		if (why) {
			hp.last_arrival.clear();
			hp.last_arrival.push_back(fmt::format("arrival {} ({}) character {}: 1 note(s)", c->GetCleanName(), kind,
				c->CharacterID()));
			const std::string note = fmt::format("the held records are dropped: {} (last saved {}, the hold began {})",
				why, entry.last_save_unix, hp.started_unix);
			LogInfo("zonestate: arrival of [{}] ([{}]): {}", c->GetCleanName(), kind, note);
			hp.last_arrival.push_back(note);
			return;
		}
	}

	std::vector<std::string> notes;
	std::set<uint32> live_bots, live_mercs;
	for (Bot *b : entity_list.GetBotListByCharacterID(c->CharacterID())) {
		live_bots.insert(b->GetBotID());
	}
	if (Merc *m = c->GetMerc()) {
		live_mercs.insert(m->GetMercenaryID());
	}
	const ArrivalPlan plan = PlanArrival(held, how, live_bots, live_mercs, c->GetPet() != nullptr);

	bool apply_player = plan.apply_player;
	if (apply_player && hp.kind == LoadKind::kTakeover) {
		// S5-20 (9.4 step 2): the copy's soft fields only when its save_seq is the lease's; else the DB's stand
		auto ls = hp.lease_save_seqs.find(c->CharacterID());
		const TakeoverRecordUse use = TakeoverUsesRecord(*held.player,
			ls == hp.lease_save_seqs.end() ? std::nullopt : std::optional<uint64>(ls->second));
		notes.push_back(fmt::format("its soft fields: {} (copy save_seq {}{})", TakeoverRecordUseName(use),
			held.player->save_seq, held.player->seqs_known ? "" : " unknown"));
		if (use != TakeoverRecordUse::kUse) {
			apply_player = false;
			c->m_uid     = held.uid;
		}
	}
	if (apply_player) {
		c->m_uid = held.uid;
		const MobLookup lookup = MakeLookup();
		std::vector<std::string> cancelled;
		const PlayerRecord r = OffersAfterLoad(hp.kind, *held.player, cancelled);
		for (const auto &what : cancelled) {
			notes.push_back(fmt::format("its {} is cancelled ({})", what, LoadKindName(hp.kind)));
		}
		if (ApplyMobBuffs(c, held.uid, held.combat, lookup, notes)) {
			ClientPatch::SendFullBuffRefresh(c);
		}
		ApplyPlayerRecord(c, r, hp.kind, notes);
		notes.push_back("its record applied");
	}
	if (plan.apply_session) {
		ApplySessionBlob(c, held.session->blob, hp.kind, notes);
	}
	MakeHeldCompanions(c, held, plan, MakeLookup(), notes);

	hp.last_arrival.clear();
	hp.last_arrival.push_back(fmt::format("arrival {} ({}) character {}: {} note(s)", c->GetCleanName(), kind,
		c->CharacterID(), notes.size()));
	for (const auto &n : notes) {
		LogInfo("zonestate: arrival of [{}] ([{}]): {}", c->GetCleanName(), kind, n);
		hp.last_arrival.push_back(n);
	}
}

void ZoneAccess::NoteZoneEntry(uint32 character_id, bool login_from_world, uint32 last_save_unix)
{
	if (!zone || !zone->m_held_players || !zone->m_held_players->players.count(character_id)) {
		return;
	}
	zone->m_held_players->zone_entries[character_id] = HeldPlayers::ZoneEntry{login_from_world, last_save_unix};
}

void ZoneAccess::MakeHeldCompanions(Client *c, const HeldPlayer &held, const ArrivalPlan &plan,
	const MobLookup &, std::vector<std::string> &notes)
{
	CompanionState sub;
	CompanionPlan  cplan;
	std::vector<std::pair<Mob *, glm::vec4>> zone_in_places; // a zone-in keeps the companions by their owner
	const bool keep_place = plan.apply_player == false;

	// Bots: the live ones (the zone-in spawned the grouped ones), then the others spawned from the player DB.
	for (uint64 uid : plan.update_bots) {
		const BotRecord &r = held.companions.bots.at(uid);
		if (Bot *b = entity_list.GetBotByBotID(r.bot_id)) {
			b->m_uid = uid;
			cplan.bots.emplace_back(b, uid);
			sub.bots[uid] = r;
			notes.push_back(fmt::format("bot {} (bot id {}): updated from its record", r.core.name, r.bot_id));
		}
	}
	for (uint64 uid : plan.make_bots) {
		const BotRecord &r = held.companions.bots.at(uid);
		if (!RuleB(Bots, Enabled)) {
			notes.push_back(fmt::format("bot {}: not made (Bots:Enabled is off)", r.core.name));
			continue;
		}
		const int limit = c->GetBotSpawnLimit();
		if (limit >= 0 && static_cast<int>(entity_list.GetBotListByCharacterID(c->CharacterID()).size()) >= limit) {
			notes.push_back(fmt::format("bot {}: not made (the owner's bot spawn limit {} is reached)", r.core.name, limit));
			continue;
		}
		Bot *b = Bot::LoadBot(r.bot_id);
		if (!b) {
			notes.push_back(fmt::format("bot {} (bot id {}): not made (not in the player DB)", r.core.name, r.bot_id));
			continue;
		}
		if (b->GetBotOwnerCharacterID() != c->CharacterID()) {
			notes.push_back(fmt::format("bot {}: not made (its owner in the player DB is another character)", r.core.name));
			safe_delete(b);
			continue;
		}
		if (!b->Spawn(c)) {
			notes.push_back(fmt::format("bot {}: not made (it did not spawn)", r.core.name));
			safe_delete(b);
			continue;
		}
		if (Group *g = c->GetGroup(); g && !g->IsGroupMember(b)) {
			for (int i = 0; i < MAX_GROUP_MEMBERS; ++i) {
				if (strcasecmp(g->membername[i], b->GetCleanName()) == 0) {
					g->UpdatePlayer(b);
					b->SetFollowID(c->GetID());
					break;
				}
			}
		}
		b->m_uid = uid;
		cplan.bots.emplace_back(b, uid);
		sub.bots[uid] = r;
		notes.push_back(fmt::format("bot {} (bot id {}): made from the player DB and its record", r.core.name, r.bot_id));
	}

	// Mercs: the owner's merc comes back through the stock zone-in when it was not suspended; the record goes into it.
	if (!plan.make_mercs.empty() && RuleB(Mercs, AllowMercs) && !c->GetMerc()) {
		c->SpawnMercOnZone();
	}
	for (uint64 uid : plan.update_mercs) {
		cplan.mercs.emplace_back(nullptr, uid);
	}
	for (uint64 uid : plan.make_mercs) {
		cplan.mercs.emplace_back(nullptr, uid);
	}
	{
		std::vector<std::pair<Merc *, uint64>> mercs;
		for (const auto &[unused, uid] : cplan.mercs) {
			const MercRecord &r = held.companions.mercs.at(uid);
			Merc *m = c->GetMerc();
			if (m && m->GetMercenaryID() == r.merc_id) {
				m->m_uid = uid;
				mercs.emplace_back(m, uid);
				sub.mercs[uid] = r;
				notes.push_back(fmt::format("merc {} (merc id {}): updated from its record", r.core.name, r.merc_id));
			} else {
				notes.push_back(fmt::format("merc {} (merc id {}): not made (the owner's merc is suspended or another)",
					r.core.name, r.merc_id));
			}
		}
		cplan.mercs = std::move(mercs);
	}

	// The owner's pet: the one the zone-in remade (character_pet_info), else made as MakePoweredPet makes it.
	struct PetPlace {
		NPC              *npc = nullptr;
		uint64            uid = 0;
		const PetRecord  *rec = nullptr;
		bool              fresh = false;
	};
	std::vector<PetPlace> pets;
	if (plan.pet) {
		const PetRecord &r = held.companions.pets.at(plan.pet);
		NPC *pet = nullptr;
		bool fresh = false;
		if (plan.make_pet) {
			if (!IsValidSpell(r.spell_id)) {
				notes.push_back(fmt::format("pet {}: not made (spell {} is not a spell here)", r.core.name, r.spell_id));
			} else {
				// Its saved entity id when that is free here. A seamless move's placeholder (C5-5): no spawn packet to
				// its own client, which keeps the pet's spawn from the source when the id is kept (its attach resyncs it
				// otherwise); the others that lack it get it as the placeholder's own spawn goes (rm::SpawnGoesTo).
				const bool seamless = c->HsMovePlaceholder();
				c->MakePoweredPet(r.spell_id, spells[r.spell_id].teleport_zone, static_cast<int16>(r.pet_power),
					r.core.name.c_str(), r.core.size.value_or(0.0f), r.core.entity_id, !seamless);
				pet   = c->GetPet() && c->GetPet()->IsNPC() ? c->GetPet()->CastToNPC() : nullptr;
				fresh = pet != nullptr;
				if (pet && seamless) {
					c->HsMoveSendSpawnOf(pet, pet->GetID() == r.core.entity_id);
				}
				notes.push_back(pet ? fmt::format("pet {}: made by its owner and its record (entity id {}{})", r.core.name,
					pet->GetID(), pet->GetID() == r.core.entity_id ? ", as saved" :
					fmt::format(", the saved {} is held here", r.core.entity_id)) :
					fmt::format("pet {}: not made (pet type {} here)", r.core.name, spells[r.spell_id].teleport_zone));
			}
		} else if (c->GetPet() && c->GetPet()->IsNPC()) {
			pet = c->GetPet()->CastToNPC();
			notes.push_back(fmt::format("pet {}: updated from its record", r.core.name));
		}
		if (pet) {
			pets.push_back(PetPlace{pet, plan.pet, &r, fresh});
		}
	}
	// A held bot's pet: its bot brings it (its own pet table); the record goes into it.
	for (uint64 uid : plan.bot_pets) {
		const PetRecord &r = held.companions.pets.at(uid);
		Mob *owner = nullptr;
		for (const auto &[b, buid] : cplan.bots) {
			if (buid == r.owner.uid) {
				owner = b;
			}
		}
		if (owner && owner->GetPet() && owner->GetPet()->IsNPC()) {
			pets.push_back(PetPlace{owner->GetPet()->CastToNPC(), uid, &r, false});
			notes.push_back(fmt::format("bot pet {}: updated from its record", r.core.name));
		} else {
			notes.push_back(fmt::format("bot pet {}: its bot has no pet here (a bot makes its own when it casts)",
				r.core.name));
		}
	}

	// Every companion has its uid now: the lookup sees them, then the records go in (as Apply's order: the cores and
	// buffs, then owners and pet fields, then hate lists and AI).
	for (const auto &[b, uid] : cplan.bots) {
		zone_in_places.emplace_back(b, b->GetPosition());
	}
	for (const auto &[m, uid] : cplan.mercs) {
		zone_in_places.emplace_back(m, m->GetPosition());
	}
	for (const auto &p : pets) {
		p.npc->m_uid = p.uid;
		zone_in_places.emplace_back(p.npc, p.npc->GetPosition());
	}
	const MobLookup lookup = MakeLookup();
	for (const auto &p : pets) {
		ApplyNpcRecord(p.npc, p.uid, p.rec->core, p.fresh, notes, &held.combat, &lookup);
		sub.pets[p.uid] = *p.rec;
		CompanionPlace place;
		place.npc     = p.npc;
		place.uid     = p.uid;
		place.core    = &sub.pets[p.uid].core;
		place.pet     = &sub.pets[p.uid];
		place.fresh   = p.fresh;
		place.keep_id = true;
		cplan.places.push_back(place);
	}
	std::map<uint64, NPC *> combat_mobs;
	LinkCompanions(sub, cplan, lookup, &held.combat, nullptr, combat_mobs, notes);
	for (const auto &[uid, n] : combat_mobs) {
		ApplyNpcCombat(n, uid, held.combat, lookup, notes, nullptr);
	}
	// A zone-in: the owner is somewhere else than at the save; its companions stay by it. Then every client sees them
	// as they are now (the load's changes are quiet).
	for (auto &[m, pos] : zone_in_places) {
		if (keep_place) {
			m->m_Position = pos;
		}
		m->SentPositionPacket(0.0f, 0.0f, 0.0f, 0.0f, 0);
		m->SendHPUpdate(true);
		ClientPatch::SendFullBuffRefresh(m);
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// #zonestate players, held, and the test tools

void ZoneAccess::DescribePlayers(const std::string &which, std::vector<std::string> &lines)
{
	const uint32 now = Timer::GetCurrentTime();
	for (Client *c : CarriedClients()) {
		if (!which.empty() && strcasecmp(which.c_str(), c->GetCleanName()) != 0) {
			continue;
		}
		const PlayerRecord r = PlayerToRecord(c, now);
		std::vector<std::string> buffs;
		if (Buffs_Struct *b = c->GetBuffs()) {
			for (int s = 0; s < c->GetMaxTotalSlots(); ++s) {
				if (IsValidBuff(b[s])) {
					buffs.push_back(fmt::format("{}:{}", b[s].spellid, b[s].ticsremaining));
				}
			}
		}
		Group *g = c->GetGroup();
		std::vector<std::string> members;
		if (g) {
			for (int i = 0; i < MAX_GROUP_MEMBERS; ++i) {
				if (g->membername[i][0] != '\0') {
					members.push_back(g->membername[i]);
				}
			}
		}
		Raid *raid = c->GetRaid();
		lines.push_back(fmt::format("players {} char {} entity {} uid {} pos {:.1f},{:.1f},{:.1f} hp {} mana {} "
			"buffs [{}] target {} autoattack {} rez {} trade {} group {} [{}] raid {} pet {} session {} bytes",
			c->GetCleanName(), r.character_id, r.entity_id, Hex(c->GetUid()), r.x, r.y, r.z, r.hp, r.mana,
			Strings::Join(buffs, ","), NameOf(c->GetTarget()), r.auto_attack ? "yes" : "no",
			r.HasRezOffer() ? fmt::format("{}:{}:{}", r.rez_spell_id, r.rez_xp, r.rez_corpse_name) : std::string("none"),
			TradeText(c), g ? std::to_string(g->GetID()) : std::string("none"), Strings::Join(members, ","),
			raid ? std::to_string(raid->GetID()) : std::string("none"), NameOf(c->GetPet()), SessionBlobOf(c).size()));
	}
	if (lines.empty()) {
		lines.push_back(which.empty() ? "players none" : "players no player named " + which);
	}
}

void ZoneAccess::DescribeHeld(std::vector<std::string> &lines)
{
	if (!zone || !zone->m_held_players) {
		lines.push_back("held none");
		return;
	}
	const HeldPlayers &hp = *zone->m_held_players;
	const uint32 now = Timer::GetCurrentTime();
	for (const auto &[cid, h] : hp.players) {
		std::vector<std::string> bots, mercs, pets;
		for (const auto &[uid, b] : h.companions.bots) {
			bots.push_back(b.core.name);
		}
		for (const auto &[uid, m] : h.companions.mercs) {
			mercs.push_back(m.core.name);
		}
		for (const auto &[uid, p] : h.companions.pets) {
			pets.push_back(p.core.name);
		}
		lines.push_back(fmt::format("held {} char {} kind {} left {} s record {} bots [{}] mercs [{}] pets [{}]",
			h.player ? h.player->name : std::string("?"), cid, LoadKindName(hp.kind),
			HoldOver(hp, now) ? 0 : TimeLeftS(hp.until_ms, now), h.player ? "yes" : "no", Strings::Join(bots, ","),
			Strings::Join(mercs, ","), Strings::Join(pets, ",")));
	}
	for (const auto &l : hp.last_arrival) {
		lines.push_back("held " + l);
	}
	if (lines.empty()) {
		lines.push_back("held none");
	}
}

std::string ZoneAccess::TestTrade(const std::vector<std::string> &args)
{
	auto client = [](const std::string &name) -> Client * {
		return name.empty() ? nullptr : entity_list.GetClientByName(name.c_str());
	};
	const std::string what = args.empty() ? std::string() : Strings::ToLower(args[0]);
	if (what == "open" && args.size() >= 3) {
		Client *a = client(args[1]);
		Client *b = client(args[2]);
		if (!a || !b || a == b) {
			return "trade open: two players of this zone, by name";
		}
		if ((a->trade && a->trade->state != TradeNone) || (b->trade && b->trade->state != TradeNone)) {
			return "trade open: one of them is trading already";
		}
		a->trade->Start(b->GetID()); // as OP_TradeRequestAck starts it, on both sides
		return fmt::format("trade open: {} and {}", a->GetCleanName(), b->GetCleanName());
	}
	if (what == "accept" && args.size() >= 2) {
		Client *a = client(args[1]);
		if (!a || !a->trade || a->trade->state == TradeNone) {
			return "trade accept: no such player in a trade";
		}
		EQApplicationPacket app(OP_TradeAcceptClick, sizeof(TradeAccept_Struct));
		reinterpret_cast<TradeAccept_Struct *>(app.pBuffer)->from_mob_id = a->GetID();
		a->Handle_OP_TradeAcceptClick(&app); // as the client's own click: completes when both accepted
		return fmt::format("trade accept: {} now {}", a->GetCleanName(), TradeText(a));
	}
	if (what == "cancel" && args.size() >= 2) {
		Client *a = client(args[1]);
		if (!a || !a->trade || a->trade->state == TradeNone) {
			return "trade cancel: no such player in a trade";
		}
		Mob *with = a->trade->With();
		EQApplicationPacket app(OP_CancelTrade, sizeof(CancelTrade_Struct));
		reinterpret_cast<CancelTrade_Struct *>(app.pBuffer)->fromid = a->GetID();
		a->Handle_OP_CancelTrade(&app);
		if (with && with->IsClient() && with->trade && with->trade->state != TradeNone) {
			with->CastToClient()->FinishTrade(with);
			with->trade->Reset();
		}
		return fmt::format("trade cancel: {}", a->GetCleanName());
	}
	if (what == "show" && args.size() >= 2) {
		Client *a = client(args[1]);
		return a ? fmt::format("trade {} {}", a->GetCleanName(), TradeText(a)) : "trade show: no such player";
	}
	return "trade open A B | accept NAME | cancel NAME | show NAME";
}

std::string ZoneAccess::TestRezOffer(const std::string &name, int32 xp, int32 spell_id)
{
	Client *c = entity_list.GetClientByName(name.c_str());
	if (!c) {
		return "rezoffer: no player named " + name;
	}
	Corpse *corpse = entity_list.GetCorpseByOwner(c);
	const uint32 db_id = corpse ? corpse->GetCorpseDBID() : 0;
	const std::string corpse_name = corpse ? std::string(corpse->GetName()) : fmt::format("{}'s corpse", c->GetName());
	c->SetPendingRezzData(xp, db_id, spell_id, corpse_name.c_str());
	return fmt::format("rezoffer: {} spell {} xp {} corpse {} (db id {})", c->GetCleanName(), spell_id, xp, corpse_name,
		db_id);
}

// ---------------------------------------------------------------------------------------------------------------------
// The session blob (client-resume.md C5-5 replaces the body)

std::string ZoneAccess::SessionBlobOf(Client *c)
{
	hs::resume::move::SessionBlob b;
	b.session    = c->m_hailstone_session;
	b.resync_seq = c->m_resync_seq;
	b.attaches   = c->m_resume_attaches;
	b.slot       = hs::zone_move_z::SlotFor(c->CharacterID());
	if (!b.slot && b.session && c->m_lease_token && c->HasHailstoneCap(HAILSTONE_CAP_RESUME) &&
	    RuleB(World, HailstoneResume) && c->m_resume_offers.SentCount()) {
		b.slot = c->HsMoveSlot(true, 0);
		b.slot->generation = c->m_resume_offers.LastGeneration();
		b.slot->lskey.clear(); // a continuous copy never carries the login key
	}
	return hs::resume::move::EncodeSessionBlob(b);
}

void ZoneAccess::ApplySessionBlob(Client *c, std::string_view blob, LoadKind kind, std::vector<std::string> &notes)
{
	hs::resume::move::SessionBlob b;
	std::string                   error;
	if (!hs::resume::move::DecodeSessionBlob(blob, b, error)) {
		notes.push_back(fmt::format("player {}: a session blob that does not read ({} bytes, {}): ignored",
			c->GetCleanName(), blob.size(), error));
		return;
	}
	if (b.session != c->m_hailstone_session) {
		notes.push_back(fmt::format("player {}: session {:#x} here, {:#x} in the state ({})", c->GetCleanName(),
			c->m_hailstone_session, b.session, kind == LoadKind::kInPlace ? "a later login" : "another session"));
		return;
	}
	// The same session: resync ids carry on from the state's (a client never sees one twice).
	c->m_resync_seq = std::max<uint32>(c->m_resync_seq, b.resync_seq);
	if (b.slot && b.slot->seamless) {
		notes.push_back(fmt::format("player {}: moved seamlessly (move {}), resync ids from {}", c->GetCleanName(),
			b.slot->move_id, b.resync_seq));
	}
}

void ZoneAccess::SetHeldLeaseSeqs(const std::map<uint32, uint64> &save_seqs)
{
	if (zone && zone->m_held_players) {
		zone->m_held_players->lease_save_seqs = save_seqs;
	}
}

std::vector<uint32> ZoneAccess::HeldCharacters()
{
	std::vector<uint32> out;
	if (zone && zone->m_held_players) {
		for (const auto &[cid, h] : zone->m_held_players->players) {
			out.push_back(cid);
		}
	}
	return out;
}

std::vector<std::pair<uint32, std::string>> ZoneAccess::HeldSessionBlobs()
{
	std::vector<std::pair<uint32, std::string>> out;
	if (!zone || !zone->m_held_players) {
		return out;
	}
	for (const auto &[cid, h] : zone->m_held_players->players) {
		if (h.session && !h.session->blob.empty()) {
			out.emplace_back(cid, h.session->blob);
		}
	}
	return out;
}

} // namespace hs::zone_state
