// Perl's quest:: API for Lua, as the `quest` table: quest.say("Hail!"), quest.summonitem(13005), ... Converted Perl
// quests (docs/server/quests.md) call it with the same names and arguments, and get the same behaviour: each
// function is the wrapper Perl used, over the same QuestManager calls. Generated once from Perl's embparser_api.cpp
// (since deleted with Perl) and maintained by hand; functions that took or returned Perl values or object pointers
// are in zone/lua_quest_api_extra.cpp.

#ifdef LUA_EQEMU

#include "zone/lua_quest_api.h"

#include "common/content/world_content_service.h"
#include "common/data_bucket.h"
#include "common/events/player_event_logs.h"
#include "common/features.h"
#include "common/misc_functions.h"
#include "common/zone_store.h"
#include "zone/dialogue_window.h"
#include "zone/dynamic_zone.h"
#include "zone/entity.h"
#include "zone/queryserv.h"
#include "zone/questmgr.h"
#include "zone/worldserver.h"
#include "zone/zone.h"

#include "luabind/luabind.hpp"

#include <cctype>

#include "zone/zone_globals.h"

namespace {

void LuaQuest__echo(int emote_color_id, const char* message)
{
	quest_manager.echo(emote_color_id, message);
}

void LuaQuest__say(const char* message)
{
	Journal::Options opts;
	// we currently default to these
	opts.speak_mode   = Journal::SpeakMode::Say;
	opts.journal_mode = Journal::Mode::Log2;
	opts.language     = Language::CommonTongue;
	opts.message_type = Chat::NPCQuestSay;

	quest_manager.say(message, opts);
}

void LuaQuest__say(const char* message, uint8 language_id)
{
	Journal::Options opts;
	opts.speak_mode   = Journal::SpeakMode::Say;
	opts.journal_mode = Journal::Mode::Log2;
	opts.language     = language_id;
	opts.message_type = Chat::NPCQuestSay;

	quest_manager.say(message, opts);
}

void LuaQuest__say(const char* message, uint8 language_id, int message_type)
{
	Journal::Options opts;
	opts.speak_mode   = Journal::SpeakMode::Say;
	opts.journal_mode = Journal::Mode::Log2;
	opts.language     = language_id;
	opts.message_type = message_type;

	quest_manager.say(message, opts);
}

void LuaQuest__say(const char* message, uint8 language_id, int message_type, int speak_mode)
{
	Journal::Options opts;
	opts.speak_mode   = static_cast<Journal::SpeakMode>(speak_mode);
	opts.journal_mode = Journal::Mode::Log2;
	opts.language     = language_id;
	opts.message_type = message_type;

	quest_manager.say(message, opts);
}

void LuaQuest__say(const char* message, uint8 language_id, int message_type, int speak_mode, int journal_mode)
{
	Journal::Options opts;
	opts.speak_mode   = static_cast<Journal::SpeakMode>(speak_mode);
	opts.journal_mode = static_cast<Journal::Mode>(journal_mode);
	opts.language     = language_id;
	opts.message_type = message_type;

	quest_manager.say(message, opts);
}

void LuaQuest__me(const char* message)
{
	quest_manager.me(message);
}

void LuaQuest__summonitem(int item_id)
{
	quest_manager.summonitem(item_id);
}

void LuaQuest__summonitem(int item_id, int charges)
{
	quest_manager.summonitem(item_id, charges);
}

void LuaQuest__write(const char* file, const char* message)
{
	quest_manager.write(file, message);
}

int LuaQuest__spawn(int npc_type_id, int grid_id, int unused, float x, float y, float z)
{
	auto position = glm::vec4(x, y, z, 0.0f);
	Mob* mob = quest_manager.spawn2(npc_type_id, grid_id, unused, position);
	return mob ? mob->GetID() : 0;
}

int LuaQuest__spawn2(int npc_type_id, int grid_id, int unused, float x, float y, float z, float heading)
{
	auto position = glm::vec4(x, y, z, heading);
	Mob* mob = quest_manager.spawn2(npc_type_id, grid_id, unused, position);
	return mob ? mob->GetID() : 0;
}

int LuaQuest__unique_spawn(int npc_type_id, int grid_id, int unused, float x, float y, float z)
{
	auto position = glm::vec4(x, y, z, 0.0f);
	Mob* mob = quest_manager.unique_spawn(npc_type_id, grid_id, unused, position);
	return mob ? mob->GetID() : 0;
}

int LuaQuest__unique_spawn(int npc_type_id, int grid_id, int unused, float x, float y, float z, float heading)
{
	auto position = glm::vec4(x, y, z, heading);
	Mob* mob = quest_manager.unique_spawn(npc_type_id, grid_id, unused, position);
	return mob ? mob->GetID() : 0;
}

int LuaQuest__spawn_from_spawn2(uint32_t spawn2_id)
{
	Mob* mob = quest_manager.spawn_from_spawn2(spawn2_id);
	return mob ? mob->GetID() : 0;
}

void LuaQuest__enable_spawn2(uint32_t spawn2_id)
{
	quest_manager.enable_spawn2(spawn2_id);
}

void LuaQuest__disable_spawn2(uint32_t spawn2_id)
{
	quest_manager.disable_spawn2(spawn2_id);
}

void LuaQuest__setstat(int stat_id, int int_value)
{
	quest_manager.setstat(stat_id, int_value);
}

void LuaQuest__incstat(int stat_id, int int_value)
{
	quest_manager.incstat(stat_id, int_value);
}

int LuaQuest__getinventoryslotid(std::string identifier)
{
	int result = EQ::invslot::SLOT_INVALID;

	for (std::string::size_type i = 0; i < identifier.size(); ++i)
		identifier[i] = std::tolower(identifier[i]);

	if (identifier.find('.') == std::string::npos) {
		if (identifier == "invalid")                    result = EQ::invslot::SLOT_INVALID;
		else if (identifier == "charm")                 result = EQ::invslot::slotCharm;
		else if (identifier == "ear1")                  result = EQ::invslot::slotEar1;
		else if (identifier == "head")                  result = EQ::invslot::slotHead;
		else if (identifier == "face")                  result = EQ::invslot::slotFace;
		else if (identifier == "ear2")                  result = EQ::invslot::slotEar2;
		else if (identifier == "neck")                  result = EQ::invslot::slotNeck;
		else if (identifier == "shoulders")             result = EQ::invslot::slotShoulders;
		else if (identifier == "arms")                  result = EQ::invslot::slotArms;
		else if (identifier == "back")                  result = EQ::invslot::slotBack;
		else if (identifier == "wrist1")                result = EQ::invslot::slotWrist1;
		else if (identifier == "wrist2")                result = EQ::invslot::slotWrist2;
		else if (identifier == "range")                 result = EQ::invslot::slotRange;
		else if (identifier == "hands")                 result = EQ::invslot::slotHands;
		else if (identifier == "primary")               result = EQ::invslot::slotPrimary;
		else if (identifier == "secondary")             result = EQ::invslot::slotSecondary;
		else if (identifier == "finger1")               result = EQ::invslot::slotFinger1;
		else if (identifier == "finger2")               result = EQ::invslot::slotFinger2;
		else if (identifier == "chest")                 result = EQ::invslot::slotChest;
		else if (identifier == "legs")                  result = EQ::invslot::slotLegs;
		else if (identifier == "feet")                  result = EQ::invslot::slotFeet;
		else if (identifier == "waist")                 result = EQ::invslot::slotWaist;
		else if (identifier == "powersource")           result = EQ::invslot::slotPowerSource;
		else if (identifier == "ammo")                  result = EQ::invslot::slotAmmo;
		else if (identifier == "general1")              result = EQ::invslot::slotGeneral1;
		else if (identifier == "general2")              result = EQ::invslot::slotGeneral2;
		else if (identifier == "general3")              result = EQ::invslot::slotGeneral3;
		else if (identifier == "general4")              result = EQ::invslot::slotGeneral4;
		else if (identifier == "general5")              result = EQ::invslot::slotGeneral5;
		else if (identifier == "general6")              result = EQ::invslot::slotGeneral6;
		else if (identifier == "general7")              result = EQ::invslot::slotGeneral7;
		else if (identifier == "general8")              result = EQ::invslot::slotGeneral8;
		else if (identifier == "general9")              result = EQ::invslot::slotGeneral9;
		else if (identifier == "general10")             result = EQ::invslot::slotGeneral10;
		else if (identifier == "cursor")                result = EQ::invslot::slotCursor;
		else if (identifier == "tradeskill")            result = EQ::invslot::SLOT_TRADESKILL_EXPERIMENT_COMBINE;
		else if (identifier == "augment")               result = EQ::invslot::SLOT_AUGMENT_GENERIC_RETURN;
	}
	else {
		if (identifier == "possessions.begin")          result = EQ::invslot::POSSESSIONS_BEGIN;
		else if (identifier == "possessions.end")       result = EQ::invslot::POSSESSIONS_END;
		else if (identifier == "equipment.begin")       result = EQ::invslot::EQUIPMENT_BEGIN;
		else if (identifier == "equipment.end")         result = EQ::invslot::EQUIPMENT_END;
		else if (identifier == "general.begin")         result = EQ::invslot::GENERAL_BEGIN;
		else if (identifier == "general.end")           result = EQ::invslot::GENERAL_END;
		else if (identifier == "possessionsbags.begin") result = EQ::invbag::GENERAL_BAGS_BEGIN;
		else if (identifier == "possessionsbags.end")   result = EQ::invbag::CURSOR_BAG_END;
		else if (identifier == "generalbags.begin")     result = EQ::invbag::GENERAL_BAGS_BEGIN;
		else if (identifier == "generalbags.end")       result = EQ::invbag::GENERAL_BAGS_END;
		else if (identifier == "general1bag.begin")     result = EQ::invbag::GENERAL_BAGS_BEGIN;
		else if (identifier == "general1bag.end")       result = EQ::invbag::GENERAL_BAGS_BEGIN + (EQ::invbag::SLOT_COUNT - 1);
		else if (identifier == "general2bag.begin")     result = EQ::invbag::GENERAL_BAGS_BEGIN + EQ::invbag::SLOT_COUNT;
		else if (identifier == "general2bag.end")       result = EQ::invbag::GENERAL_BAGS_BEGIN + ((EQ::invbag::SLOT_COUNT * 2) - 1);
		else if (identifier == "general3bag.begin")     result = EQ::invbag::GENERAL_BAGS_BEGIN + (EQ::invbag::SLOT_COUNT * 2);
		else if (identifier == "general3bag.end")       result = EQ::invbag::GENERAL_BAGS_BEGIN + ((EQ::invbag::SLOT_COUNT * 3) - 1);
		else if (identifier == "general4bag.begin")     result = EQ::invbag::GENERAL_BAGS_BEGIN + (EQ::invbag::SLOT_COUNT * 3);
		else if (identifier == "general4bag.end")       result = EQ::invbag::GENERAL_BAGS_BEGIN + ((EQ::invbag::SLOT_COUNT * 4) - 1);
		else if (identifier == "general5bag.begin")     result = EQ::invbag::GENERAL_BAGS_BEGIN + (EQ::invbag::SLOT_COUNT * 4);
		else if (identifier == "general5bag.end")       result = EQ::invbag::GENERAL_BAGS_BEGIN + ((EQ::invbag::SLOT_COUNT * 5) - 1);
		else if (identifier == "general6bag.begin")     result = EQ::invbag::GENERAL_BAGS_BEGIN + (EQ::invbag::SLOT_COUNT * 5);
		else if (identifier == "general6bag.end")       result = EQ::invbag::GENERAL_BAGS_BEGIN + ((EQ::invbag::SLOT_COUNT * 6) - 1);
		else if (identifier == "general7bag.begin")     result = EQ::invbag::GENERAL_BAGS_BEGIN + (EQ::invbag::SLOT_COUNT * 6);
		else if (identifier == "general7bag.end")       result = EQ::invbag::GENERAL_BAGS_BEGIN + ((EQ::invbag::SLOT_COUNT * 7) - 1);
		else if (identifier == "general8bag.begin")     result = EQ::invbag::GENERAL_BAGS_BEGIN + (EQ::invbag::SLOT_COUNT * 7);
		else if (identifier == "general8bag.end")       result = EQ::invbag::GENERAL_BAGS_BEGIN + ((EQ::invbag::SLOT_COUNT * 8) - 1);
		else if (identifier == "general9bag.begin")     result = EQ::invbag::GENERAL_BAGS_BEGIN + (EQ::invbag::SLOT_COUNT * 8);
		else if (identifier == "general9bag.end")       result = EQ::invbag::GENERAL_BAGS_BEGIN + ((EQ::invbag::SLOT_COUNT * 9) - 1);
		else if (identifier == "general10bag.begin")    result = EQ::invbag::GENERAL_BAGS_BEGIN + (EQ::invbag::SLOT_COUNT * 9);
		else if (identifier == "general10bag.end")      result = EQ::invbag::GENERAL_BAGS_BEGIN + ((EQ::invbag::SLOT_COUNT * 10) - 1);
		else if (identifier == "cursorbag.begin")       result = EQ::invbag::CURSOR_BAG_BEGIN;
		else if (identifier == "cursorbag.end")         result = EQ::invbag::CURSOR_BAG_END;
		else if (identifier == "bank.begin")            result = EQ::invslot::BANK_BEGIN;
		else if (identifier == "bank.end")              result = EQ::invslot::BANK_END;
		else if (identifier == "bankbags.begin")        result = EQ::invbag::BANK_BAGS_BEGIN;
		else if (identifier == "bankbags.end")          result = EQ::invbag::BANK_BAGS_END;
		else if (identifier == "sharedbank.begin")      result = EQ::invslot::SHARED_BANK_BEGIN;
		else if (identifier == "sharedbank.end")        result = EQ::invslot::SHARED_BANK_END;
		else if (identifier == "sharedbankbags.begin")  result = EQ::invbag::SHARED_BANK_BAGS_BEGIN;
		else if (identifier == "sharedbankbags.end")    result = EQ::invbag::SHARED_BANK_BAGS_END;
		else if (identifier == "bagslot.begin")         result = EQ::invbag::SLOT_BEGIN;
		else if (identifier == "bagslot.end")           result = EQ::invbag::SLOT_END;
		else if (identifier == "augsocket.begin")       result = EQ::invaug::SOCKET_BEGIN;
		else if (identifier == "augsocket.end")         result = EQ::invaug::SOCKET_END;
	}

	return result;
}

void LuaQuest__castspell(int32 spell_id, uint16 target_id)
{
	quest_manager.castspell(spell_id, target_id);
}

void LuaQuest__selfcast(int32 spell_id)
{
	quest_manager.selfcast(spell_id);
}

void LuaQuest__addloot(int item_id)
{
	quest_manager.addloot(item_id);
}

void LuaQuest__addloot(int item_id, int charges)
{
	quest_manager.addloot(item_id, charges);
}

void LuaQuest__addloot(int item_id, int charges, bool equip_item)
{
	quest_manager.addloot(item_id, charges, equip_item);
}

void LuaQuest__zone(const char* zone_name)
{
	quest_manager.Zone(zone_name);
}

void LuaQuest__zonegroup(const char* zone_name)
{
	quest_manager.ZoneGroup(zone_name);
}

void LuaQuest__zoneraid(const char* zone_name)
{
	quest_manager.ZoneRaid(zone_name);
}

bool LuaQuest__hastimer(std::string timer_name)
{
	return quest_manager.hastimer(timer_name);
}

bool LuaQuest__ispausedtimer(std::string timer_name)
{
	return quest_manager.ispausedtimer(timer_name);
}

uint32_t LuaQuest__getremainingtimeMS(std::string timer_name)
{
	return quest_manager.getremainingtimeMS(timer_name);
}

uint32_t LuaQuest__gettimerdurationMS(std::string timer_name)
{
	return quest_manager.gettimerdurationMS(timer_name);
}

void LuaQuest__settimer(std::string timer_name, uint32 seconds)
{
	quest_manager.settimer(timer_name, seconds);
}

void LuaQuest__settimerMS(std::string timer_name, uint32 milliseconds)
{
	quest_manager.settimerMS(timer_name, milliseconds);
}

void LuaQuest__pausetimer(std::string timer_name)
{
	quest_manager.pausetimer(timer_name);
}

void LuaQuest__resumetimer(std::string timer_name)
{
	quest_manager.resumetimer(timer_name);
}

void LuaQuest__stoptimer(std::string timer_name)
{
	quest_manager.stoptimer(timer_name);
}

void LuaQuest__stopalltimers()
{
	quest_manager.stopalltimers();
}

void LuaQuest__emote(const char* message)
{
	quest_manager.emote(message);
}

void LuaQuest__shout(const char* message)
{
	quest_manager.shout(message);
}

void LuaQuest__shout2(const char* message)
{
	quest_manager.shout2(message);
}

void LuaQuest__gmsay(const char* message)
{
	quest_manager.gmsay(message, Chat::LightGray, false, 0, AccountStatus::QuestTroupe);
}

void LuaQuest__gmsay(const char* message, int color_id)
{
	quest_manager.gmsay(message, color_id, false, 0, AccountStatus::QuestTroupe);
}

void LuaQuest__gmsay(const char* message, int color_id, bool send_to_world)
{
	quest_manager.gmsay(message, color_id, send_to_world, 0, AccountStatus::QuestTroupe);
}

void LuaQuest__gmsay(const char* message, int color_id, bool send_to_world, int to_guilddbid)
{
	quest_manager.gmsay(message, color_id, send_to_world, to_guilddbid, AccountStatus::QuestTroupe);
}

void LuaQuest__gmsay(const char* message, int color_id, bool send_to_world, int to_guilddbid, int to_minstatus)
{
	quest_manager.gmsay(message, color_id, send_to_world, to_guilddbid, to_minstatus);
}

void LuaQuest__depop()
{
	quest_manager.depop();
}

void LuaQuest__depop(int npc_type_id)
{
	quest_manager.depop(npc_type_id);
}

void LuaQuest__depop_withtimer()
{
	quest_manager.depop_withtimer();
}

void LuaQuest__depop_withtimer(int npc_type_id)
{
	quest_manager.depop_withtimer(npc_type_id);
}

void LuaQuest__depopall()
{
	quest_manager.depopall();
}

void LuaQuest__depopall(int npc_type_id)
{
	quest_manager.depopall(npc_type_id);
}

void LuaQuest__settarget(const char* target_enum, int target_id)
{
	quest_manager.settarget(target_enum, target_id);
}

void LuaQuest__follow(int entity_id)
{
	quest_manager.follow(entity_id, 10);
}

void LuaQuest__follow(int entity_id, int distance)
{
	quest_manager.follow(entity_id, distance);
}

void LuaQuest__sfollow()
{
	quest_manager.sfollow();
}

void LuaQuest__changedeity(uint32 deity_id)
{
	quest_manager.changedeity(deity_id);
}

void LuaQuest__exp(int amount)
{
	quest_manager.exp(amount);
}

void LuaQuest__level(int new_level)
{
	quest_manager.level(new_level);
}

void LuaQuest__traindisc(int tome_item_id)
{
	quest_manager.traindisc(tome_item_id);
}

bool LuaQuest__isdisctome(int item_id)
{
	return quest_manager.isdisctome(item_id);
}

std::string LuaQuest__getracename(uint16 race_id)
{
	return quest_manager.getracename(race_id);
}

std::string LuaQuest__getspellname(int32 spell_id)
{
	return quest_manager.getspellname(spell_id);
}

uint8 LuaQuest__get_spell_level(int32 spell_id, uint8 class_id)
{
	const auto spell_level = GetSpellLevel(spell_id, class_id);
	return spell_level > RuleI(Character, MaxLevel) ? UINT8_MAX : spell_level;
}

std::string LuaQuest__getskillname(int skill_id)
{
	return quest_manager.getskillname(skill_id);
}

void LuaQuest__safemove()
{
	quest_manager.safemove();
}

void LuaQuest__rain(int weather)
{
	quest_manager.rain(weather);
}

void LuaQuest__snow(int weather)
{
	quest_manager.snow(weather);
}

void LuaQuest__surname(std::string last_name)
{
	quest_manager.surname(last_name);
}

void LuaQuest__permaclass(int class_id)
{
	quest_manager.permaclass(class_id);
}

void LuaQuest__permarace(int race_id)
{
	quest_manager.permarace(race_id);
}

void LuaQuest__permagender(int gender_id)
{
	quest_manager.permagender(gender_id);
}

int LuaQuest__scribespells(int max_level)
{
	return quest_manager.scribespells(max_level);
}

int LuaQuest__scribespells(int max_level, int min_level)
{
	return quest_manager.scribespells(max_level, min_level);
}

int LuaQuest__traindiscs(int max_level)
{
	return quest_manager.traindiscs(max_level);
}

int LuaQuest__traindiscs(int max_level, int min_level)
{
	return quest_manager.traindiscs(max_level, min_level);
}

void LuaQuest__unscribespells()
{
	quest_manager.unscribespells();
}

void LuaQuest__untraindiscs()
{
	quest_manager.untraindiscs();
}

void LuaQuest__givecash(uint32 copper)
{
	quest_manager.givecash(copper);
}

void LuaQuest__givecash(uint32 copper, uint32 silver)
{
	quest_manager.givecash(copper, silver);
}

void LuaQuest__givecash(uint32 copper, uint32 silver, uint32 gold)
{
	quest_manager.givecash(copper, silver, gold);
}

void LuaQuest__givecash(uint32 copper, uint32 silver, uint32 gold, uint32 platinum)
{
	quest_manager.givecash(copper, silver, gold, platinum);
}

void LuaQuest__pvp(const char* mode)
{
	quest_manager.pvp(mode);
}

void LuaQuest__movepc(int zone_id, float x, float y, float z)
{
	quest_manager.movepc(zone_id, x, y, z, 0.0f);
}

void LuaQuest__movepc(int zone_id, float x, float y, float z, float heading)
{
	quest_manager.movepc(zone_id, x, y, z, heading);
}

void LuaQuest__gmmove(float x, float y, float z)
{
	quest_manager.gmmove(x, y, z);
}

void LuaQuest__movegrp(int zone_id, float x, float y, float z)
{
	quest_manager.movegrp(zone_id, x, y, z);
}

void LuaQuest__doanim(int animation_id)
{
	quest_manager.doanim(animation_id);
}

void LuaQuest__doanim(int animation_id, int animation_speed)
{
	quest_manager.doanim(animation_id, animation_speed);
}

void LuaQuest__doanim(int animation_id, int animation_speed, bool ackreq)
{
	quest_manager.doanim(animation_id, animation_speed, ackreq);
}

void LuaQuest__doanim(int animation_id, int animation_speed, bool ackreq, int filter)
{
	quest_manager.doanim(animation_id, animation_speed, ackreq, static_cast<eqFilterType>(filter));
}

void LuaQuest__addskill(int skill_id, int value)
{
	quest_manager.addskill(skill_id, value);
}

void LuaQuest__setlanguage(uint8 language_id, uint8 language_skill)
{
	quest_manager.setlanguage(language_id, language_skill);
}

void LuaQuest__setskill(int skill_id, int value)
{
	quest_manager.setskill(skill_id, value);
}

void LuaQuest__setallskill(int value)
{
	quest_manager.setallskill(value);
}

void LuaQuest__attack(const char* client_name)
{
	quest_manager.attack(client_name);
}

void LuaQuest__attacknpc(int npc_entity_id)
{
	quest_manager.attacknpc(npc_entity_id);
}

void LuaQuest__attacknpctype(int npc_type_id)
{
	quest_manager.attacknpctype(npc_type_id);
}

void LuaQuest__save()
{
	quest_manager.save();
}

void LuaQuest__faction(int faction_id, int value)
{
	quest_manager.faction(faction_id, value, 0);
}

void LuaQuest__faction(int faction_id, int value, int temp)
{
	quest_manager.faction(faction_id, value, temp);
}

void LuaQuest__rewardfaction(int faction_id, int value)
{
	quest_manager.rewardfaction(faction_id, value);
}

void LuaQuest__setsky(uint8 new_sky)
{
	quest_manager.setsky(new_sky);
}

void LuaQuest__setguild(uint32_t guild_id, uint8_t guild_rank_id)
{
	quest_manager.SetGuild(guild_id, guild_rank_id);
}

void LuaQuest__createguild(const char* guild_name, const char* leader_name)
{
	quest_manager.CreateGuild(guild_name, leader_name);
}

void LuaQuest__settime(int new_hour, int new_min)
{
	quest_manager.settime(new_hour, new_min);
}

void LuaQuest__settime(int new_hour, int new_min, bool update_world)
{
	quest_manager.settime(new_hour, new_min, update_world);
}

void LuaQuest__itemlink(int item_id)
{
	quest_manager.itemlink(item_id);
}

void LuaQuest__signalwith(int npc_id, int signal_id)
{
	quest_manager.signalwith(npc_id, signal_id);
}

void LuaQuest__signalwith(int npc_id, int signal_id, int wait_ms)
{
	quest_manager.signalwith(npc_id, signal_id, wait_ms);
}

void LuaQuest__signal(int npc_id)
{
	quest_manager.signal(npc_id);
}

void LuaQuest__signal(int npc_id, int wait_ms)
{
	quest_manager.signal(npc_id, wait_ms);
}

void LuaQuest__setglobal(const char* key, const char* value, int options, const char* duration)
{
	quest_manager.setglobal(key, value, options, duration);
}

void LuaQuest__targlobal(const char* key, const char* value, const char* duration, int npc_id, int char_id, int zone_id)
{
	quest_manager.targlobal(key, value, duration, npc_id, char_id, zone_id);
}

void LuaQuest__delglobal(const char* key)
{
	quest_manager.delglobal(key);
}

void LuaQuest__ding()
{
	quest_manager.ding();
}

void LuaQuest__rebind(int zone_id, float x, float y, float z)
{
	quest_manager.rebind(zone_id, glm::vec3(x, y, z));
}

void LuaQuest__rebind(int zone_id, float x, float y, float z, float heading)
{
	quest_manager.rebind(zone_id, glm::vec4(x, y, z, heading));
}

void LuaQuest__start(int waypoint)
{
	quest_manager.start(waypoint);
}

void LuaQuest__stop()
{
	quest_manager.stop();
}

void LuaQuest__pause(int duration_ms)
{
	quest_manager.pause(duration_ms);
}

void LuaQuest__moveto(float x, float y, float z)
{
	quest_manager.moveto(glm::vec4(x, y, z, 0.0f), false);
}

void LuaQuest__moveto(float x, float y, float z, float h)
{
	quest_manager.moveto(glm::vec4(x, y, z, h), false);
}

void LuaQuest__moveto(float x, float y, float z, float h, bool save_guard_location)
{
	quest_manager.moveto(glm::vec4(x, y, z, h), save_guard_location);
}

void LuaQuest__resume()
{
	quest_manager.resume();
}

void LuaQuest__addldonpoints(uint32 theme_id, int points)
{
	quest_manager.addldonpoints(theme_id, points);
}

void LuaQuest__addldonwin(uint32 theme_id)
{
	quest_manager.addldonwin(theme_id);
}

void LuaQuest__removeldonwin(uint32 theme_id)
{
	quest_manager.removeldonwin(theme_id);
}

void LuaQuest__addldonloss(uint32 theme_id)
{
	quest_manager.addldonloss(theme_id);
}

void LuaQuest__removeldonloss(uint32 theme_id)
{
	quest_manager.removeldonloss(theme_id);
}

void LuaQuest__setnexthpevent(int at_mob_percentage)
{
	quest_manager.setnexthpevent(at_mob_percentage);
}

void LuaQuest__setnextinchpevent(int at_mob_percentage)
{
	quest_manager.setnextinchpevent(at_mob_percentage);
}

void LuaQuest__sethp(int mob_health_percentage)
{
	quest_manager.sethp(mob_health_percentage);
}

void LuaQuest__respawn(int npc_type_id, int grid_id)
{
	quest_manager.respawn(npc_type_id, grid_id);
}

void LuaQuest__set_proximity(float min_x, float max_x, float min_y, float max_y)
{
	quest_manager.set_proximity(min_x, max_x, min_y, max_y);
}

void LuaQuest__set_proximity(float min_x, float max_x, float min_y, float max_y, float min_z, float max_z)
{
	quest_manager.set_proximity(min_x, max_x, min_y, max_y, min_z, max_z);
}

void LuaQuest__set_proximity(float min_x, float max_x, float min_y, float max_y, float min_z, float max_z, bool enable_say)
{
	quest_manager.set_proximity(min_x, max_x, min_y, max_y, min_z, max_z, enable_say);
}

void LuaQuest__clear_proximity()
{
	quest_manager.clear_proximity();
}

void LuaQuest__enable_proximity_say()
{
	quest_manager.enable_proximity_say();
}

void LuaQuest__disable_proximity_say()
{
	quest_manager.disable_proximity_say();
}

void LuaQuest__setanim(int npc_type_id, int appearance_number)
{
	quest_manager.setanim(npc_type_id, appearance_number);
}

void LuaQuest__showgrid(int grid_id)
{
	quest_manager.showgrid(grid_id);
}

void LuaQuest__spawn_condition(const char* zone_short, uint16 condition_id, int16 value)
{
	quest_manager.spawn_condition(zone_short, zone->GetInstanceID(), condition_id, value);
}

void LuaQuest__spawn_condition(const char* zone_short, uint32_t instance_id, uint16 condition_id, int16 value)
{
	quest_manager.spawn_condition(zone_short, instance_id, condition_id, value);
}

int LuaQuest__get_spawn_condition(const char* zone_short, uint16 condition_id)
{
	return quest_manager.get_spawn_condition(zone_short, zone->GetInstanceID(), condition_id);
}

int LuaQuest__get_spawn_condition(const char* zone_short, uint32 instance_id, uint16 condition_id)
{
	return quest_manager.get_spawn_condition(zone_short, instance_id, condition_id);
}

void LuaQuest__toggle_spawn_event(int event_id, bool is_enabled, bool is_strict, bool reset_base)
{
	quest_manager.toggle_spawn_event(event_id, is_enabled, is_strict, reset_base);
}

bool LuaQuest__has_zone_flag(int zone_id)
{
	return quest_manager.has_zone_flag(zone_id);
}

void LuaQuest__set_zone_flag(int zone_id)
{
	quest_manager.set_zone_flag(zone_id);
}

void LuaQuest__clear_zone_flag(int zone_id)
{
	quest_manager.clear_zone_flag(zone_id);
}

bool LuaQuest__summonburiedplayercorpse(uint32 char_id, float dest_x, float dest_y, float dest_z, float dest_heading)
{
	auto position = glm::vec4(dest_x, dest_y, dest_z, dest_heading);
	return quest_manager.summonburiedplayercorpse(char_id, position);
}

bool LuaQuest__summonallplayercorpses(uint32 char_id, float dest_x, float dest_y, float dest_z, float dest_heading)
{
	auto position = glm::vec4(dest_x, dest_y, dest_z, dest_heading);
	return quest_manager.summonallplayercorpses(char_id, position);
}

int64 LuaQuest__getplayercorpsecount(uint32 character_id)
{
	return quest_manager.getplayercorpsecount(character_id);
}

int64 LuaQuest__getplayercorpsecountbyzoneid(uint32 character_id, uint32 zone_id)
{
	return quest_manager.getplayercorpsecountbyzoneid(character_id, zone_id);
}

int64 LuaQuest__getplayerburiedcorpsecount(uint32 char_id)
{
	return quest_manager.getplayerburiedcorpsecount(char_id);
}

bool LuaQuest__buryplayercorpse(uint32 char_id)
{
	return quest_manager.buryplayercorpse(char_id);
}

void LuaQuest__forcedooropen(uint32 door_id)
{
	quest_manager.forcedooropen(door_id, false);
}

void LuaQuest__forcedooropen(uint32 door_id, bool alt_mode)
{
	quest_manager.forcedooropen(door_id, alt_mode);
}

void LuaQuest__forcedoorclose(uint32 door_id)
{
	quest_manager.forcedoorclose(door_id, false);
}

void LuaQuest__forcedoorclose(uint32 door_id, bool alt_mode)
{
	quest_manager.forcedoorclose(door_id, alt_mode);
}

void LuaQuest__toggledoorstate(uint32 door_id)
{
	quest_manager.toggledoorstate(door_id);
}

bool LuaQuest__isdooropen(uint32 door_id)
{
	return quest_manager.isdooropen(door_id);
}

void LuaQuest__depopzone(bool start_spawn_status)
{
	quest_manager.depopzone(start_spawn_status);
}

void LuaQuest__repopzone()
{
	quest_manager.repopzone();
}

void LuaQuest__repopzone(bool is_forced)
{
	quest_manager.repopzone(is_forced);
}

void LuaQuest__processmobswhilezoneempty(bool on)
{
	quest_manager.processmobswhilezoneempty(on);
}

void LuaQuest__npcrace(uint16 race_id)
{
	quest_manager.npcrace(race_id);
}

void LuaQuest__npcgender(uint8 gender_id)
{
	quest_manager.npcgender(gender_id);
}

void LuaQuest__npcsize(float size)
{
	quest_manager.npcsize(size);
}

void LuaQuest__npctexture(uint8 texture_id)
{
	quest_manager.npctexture(texture_id);
}

void LuaQuest__playerrace(uint16 race_id)
{
	quest_manager.playerrace(race_id);
}

void LuaQuest__playergender(uint8 gender_id)
{
	quest_manager.playergender(gender_id);
}

void LuaQuest__playersize(float size)
{
	quest_manager.playersize(size);
}

void LuaQuest__playertexture(uint8 texture_id)
{
	quest_manager.playertexture(texture_id);
}

void LuaQuest__playerfeature(const char* feature, int value)
{
	quest_manager.playerfeature(feature, value);
}

void LuaQuest__npcfeature(const char* feature, int value)
{
	quest_manager.npcfeature(feature, value);
}

int LuaQuest__createbotcount()
{
	return quest_manager.createbotcount();
}

int LuaQuest__createbotcount(uint8 class_id)
{
	return quest_manager.createbotcount(class_id);
}

int LuaQuest__spawnbotcount()
{
	return quest_manager.spawnbotcount();
}

int LuaQuest__spawnbotcount(uint8 class_id)
{
	return quest_manager.spawnbotcount(class_id);
}

bool LuaQuest__botquest()
{
	return quest_manager.botquest();
}

bool LuaQuest__createBot(const char* firstname, const char* lastname, int level, int race_id, int class_id, int gender_id)
{
	return quest_manager.createBot(firstname, lastname, level, race_id, class_id, gender_id);
}

void LuaQuest__task_setselector(int task_set_id)
{
	quest_manager.tasksetselector(task_set_id);
}

void LuaQuest__task_setselector(int task_set_id, bool ignore_cooldown)
{
	quest_manager.tasksetselector(task_set_id, ignore_cooldown);
}

bool LuaQuest__istaskenabled(int task_id)
{
	return quest_manager.istaskenabled(task_id);
}

bool LuaQuest__istaskactive(int task_id)
{
	return quest_manager.istaskactive(task_id);
}

bool LuaQuest__istaskactivityactive(int task_id, int activity_id)
{
	return quest_manager.istaskactivityactive(task_id, activity_id);
}

int LuaQuest__gettaskactivitydonecount(int task_id, int activity_id)
{
	return quest_manager.gettaskactivitydonecount(task_id, activity_id);
}

void LuaQuest__updatetaskactivity(int task_id, int activity_id)
{
	quest_manager.updatetaskactivity(task_id, activity_id, 1);
}

void LuaQuest__updatetaskactivity(int task_id, int activity_id, int count)
{
	quest_manager.updatetaskactivity(task_id, activity_id, count);
}

void LuaQuest__updatetaskactivity(int task_id, int activity_id, int count, bool ignore_quest_update)
{
	quest_manager.updatetaskactivity(task_id, activity_id, count, ignore_quest_update);
}

void LuaQuest__resettaskactivity(int task_id, int activity_id)
{
	quest_manager.resettaskactivity(task_id, activity_id);
}

void LuaQuest__assigntask(int task_id)
{
	quest_manager.assigntask(task_id);
}

void LuaQuest__assigntask(int task_id, bool enforce_level_requirement)
{
	quest_manager.assigntask(task_id, enforce_level_requirement);
}

void LuaQuest__failtask(int task_id)
{
	quest_manager.failtask(task_id);
}

bool LuaQuest__completetask(int task_id)
{
	return quest_manager.completetask(task_id);
}

bool LuaQuest__uncompletetask(int task_id)
{
	return quest_manager.uncompletetask(task_id);
}

int LuaQuest__tasktimeleft(int task_id)
{
	return quest_manager.tasktimeleft(task_id);
}

bool LuaQuest__istaskcompleted(int task_id)
{
	return quest_manager.istaskcompleted(task_id);
}

int LuaQuest__enabledtaskcount(int task_set)
{
	return quest_manager.enabledtaskcount(task_set);
}

int LuaQuest__firsttaskinset(int task_set)
{
	return quest_manager.firsttaskinset(task_set);
}

int LuaQuest__lasttaskinset(int task_set)
{
	return quest_manager.lasttaskinset(task_set);
}

int LuaQuest__nexttaskinset(int task_set, int task_id)
{
	return quest_manager.nexttaskinset(task_set, task_id);
}

int LuaQuest__activespeaktask()
{
	return quest_manager.activespeaktask();
}

int LuaQuest__activespeakactivity(int task_id)
{
	return quest_manager.activespeakactivity(task_id);
}

int LuaQuest__activetasksinset(int task_set)
{
	return quest_manager.activetasksinset(task_set);
}

int LuaQuest__completedtasksinset(int task_set)
{
	return quest_manager.completedtasksinset(task_set);
}

bool LuaQuest__istaskappropriate(int task_id)
{
	return quest_manager.istaskappropriate(task_id);
}

std::string LuaQuest__gettaskname(uint32 task_id)
{
	return quest_manager.gettaskname(task_id);
}

int LuaQuest__get_dz_task_id()
{
	return quest_manager.GetCurrentDzTaskID();
}

void LuaQuest__end_dz_task()
{
	quest_manager.EndCurrentDzTask();
}

void LuaQuest__end_dz_task(bool send_fail)
{
	quest_manager.EndCurrentDzTask(send_fail);
}

void LuaQuest__popup(const char* window_title, const char* message)
{
	quest_manager.popup(window_title, message, 0, 0, 0);
}

void LuaQuest__popup(const char* window_title, const char* message, int popup_id)
{
	quest_manager.popup(window_title, message, popup_id, 0, 0);
}

void LuaQuest__popup(const char* window_title, const char* message, int popup_id, int buttons)
{
	quest_manager.popup(window_title, message, popup_id, buttons, 0);
}

void LuaQuest__popup(const char* window_title, const char* message, int popup_id, int buttons, int duration)
{
	quest_manager.popup(window_title, message, popup_id, buttons, duration);
}

void LuaQuest__clearspawntimers()
{
	quest_manager.clearspawntimers();
}

void LuaQuest__ze(int emote_color_id, const char* message)
{
	return quest_manager.ze(emote_color_id, message);
}

void LuaQuest__we(int emote_color_id, const char* message)
{
	quest_manager.we(emote_color_id, message);
}

void LuaQuest__message(int color, const char* message)
{
	quest_manager.message(color, message);
}

void LuaQuest__whisper(const char* message)
{
	quest_manager.whisper(message);
}

int LuaQuest__getlevel(uint8 type)
{
	return quest_manager.getlevel(type);
}

uint16 LuaQuest__CreateGroundObject(uint32_t item_id, float x, float y, float z, float heading)
{
	return quest_manager.CreateGroundObject(item_id, glm::vec4(x, y, z, heading));
}

uint16 LuaQuest__CreateGroundObject(uint32_t item_id, float x, float y, float z, float heading, uint32_t decay_time_ms)
{
	return quest_manager.CreateGroundObject(item_id, glm::vec4(x, y, z, heading), decay_time_ms);
}

uint16 LuaQuest__CreateGroundObjectFromModel(const char* modelname, float x, float y, float z, float heading)
{
	return quest_manager.CreateGroundObjectFromModel(modelname, glm::vec4(x, y, z, heading));
}

uint16 LuaQuest__CreateGroundObjectFromModel(const char* modelname, float x, float y, float z, float heading, uint8_t object_type)
{
	return quest_manager.CreateGroundObjectFromModel(modelname, glm::vec4(x, y, z, heading), object_type);
}

uint16 LuaQuest__CreateGroundObjectFromModel(const char* modelname, float x, float y, float z, float heading, uint8_t object_type, uint32_t decay_time_ms)
{
	return quest_manager.CreateGroundObjectFromModel(modelname, glm::vec4(x, y, z, heading), object_type, decay_time_ms);
}

uint16 LuaQuest__CreateDoor(const char* modelname, float x, float y, float z, float heading)
{
	return quest_manager.CreateDoor(modelname, x, y, z, heading, 58, 100);
}

uint16 LuaQuest__CreateDoor(const char* modelname, float x, float y, float z, float heading, uint8_t object_type)
{
	return quest_manager.CreateDoor(modelname, x, y, z, heading, object_type, 100);
}

uint16 LuaQuest__CreateDoor(const char* modelname, float x, float y, float z, float heading, uint8_t object_type, uint16_t size)
{
	return quest_manager.CreateDoor(modelname, x, y, z, heading, object_type, size);
}

void LuaQuest__ModifyNPCStat(const char* key, const char* value)
{
	quest_manager.ModifyNPCStat(key, value);
}

int LuaQuest__collectitems(uint32_t item_id, bool remove_item)
{
	return quest_manager.collectitems(item_id, remove_item);
}

uint32 LuaQuest__countitem(uint32_t item_id)
{
	return quest_manager.countitem(item_id);
}

void LuaQuest__removeitem(uint32_t item_id)
{
	quest_manager.removeitem(item_id);
}

void LuaQuest__removeitem(uint32_t item_id, int quantity)
{
	quest_manager.removeitem(item_id, quantity);
}

std::string LuaQuest__getitemcomment(uint32 item_id)
{
	return quest_manager.getitemcomment(item_id);
}

std::string LuaQuest__getitemlore(uint32 item_id)
{
	return quest_manager.getitemlore(item_id);
}

std::string LuaQuest__getitemname(uint32 item_id)
{
	return quest_manager.getitemname(item_id);
}

std::string LuaQuest__getnpcnamebyid(uint32 npc_id)
{
	return quest_manager.getnpcnamebyid(npc_id);
}

void LuaQuest__UpdateSpawnTimer(uint32 id, uint32 new_time)
{
	quest_manager.UpdateSpawnTimer(id, new_time);
}

void LuaQuest__MerchantSetItem(uint32 npc_id, uint32 item_id)
{
	quest_manager.MerchantSetItem(npc_id, item_id);
}

void LuaQuest__MerchantSetItem(uint32 npc_id, uint32 item_id, uint32 quantity)
{
	quest_manager.MerchantSetItem(npc_id, item_id, quantity);
}

uint32_t LuaQuest__MerchantCountItem(uint32 npc_id, uint32 item_id)
{
	return quest_manager.MerchantCountItem(npc_id, item_id);
}

int LuaQuest__CreateInstance(const char* zone_name, int16 version, int32 duration)
{
	return quest_manager.CreateInstance(zone_name, version, duration);
}

void LuaQuest__DestroyInstance(uint16 id)
{
	quest_manager.DestroyInstance(id);
}

void LuaQuest__UpdateInstanceTimer(int16 instance_id, uint32 duration)
{
	quest_manager.UpdateInstanceTimer(instance_id, duration);
}

uint32_t LuaQuest__GetInstanceTimer()
{
	return quest_manager.GetInstanceTimer();
}

uint32_t LuaQuest__GetInstanceTimerByID(uint16 instance_id)
{
	return quest_manager.GetInstanceTimerByID(instance_id);
}

int LuaQuest__GetInstanceID(const char* zone_name, uint16 version)
{
	return quest_manager.GetInstanceID(zone_name, version);
}

uint8 LuaQuest__GetInstanceVersionByID(uint16 instance_id)
{
	return database.GetInstanceVersion(instance_id);
}

uint32 LuaQuest__GetInstanceZoneIDByID(uint16 instance_id)
{
	return database.GetInstanceZoneID(instance_id);
}

int LuaQuest__GetInstanceIDByCharID(const char* zone_name, int16 version, uint32 character_id)
{
	return quest_manager.GetInstanceIDByCharID(zone_name, version, character_id);
}

std::string LuaQuest__GetCharactersInInstance(uint16 instance_id)
{
	std::list<uint32> character_ids;
	std::string char_id_string = "No players in that instance.";

	database.GetCharactersInInstance(instance_id, character_ids);

	if (character_ids.size() > 0)
	{
		char_id_string = fmt::format("{} player(s) in instance: ", character_ids.size());
		auto iter = character_ids.begin();
		while (iter != character_ids.end()) {
			char_id_string += database.GetCharName(*iter);
			char_id_string += "(";
			char_id_string += itoa(*iter);
			char_id_string += ")";
			++iter;
			if (iter != character_ids.end())
				char_id_string += ", ";
		}
	}

	return char_id_string;
}

void LuaQuest__AssignToInstance(uint16 instance_id)
{
	quest_manager.AssignToInstance(instance_id);
}

void LuaQuest__AssignToInstanceByCharID(uint16 instance_id, uint32 character_id)
{
	quest_manager.AssignToInstanceByCharID(instance_id, character_id);
}

void LuaQuest__AssignGroupToInstance(uint16 instance_id)
{
	quest_manager.AssignGroupToInstance(instance_id);
}

void LuaQuest__AssignRaidToInstance(uint16 instance_id)
{
	quest_manager.AssignRaidToInstance(instance_id);
}

void LuaQuest__RemoveFromInstance(uint16 instance_id)
{
	quest_manager.RemoveFromInstance(instance_id);
}

void LuaQuest__RemoveFromInstanceByCharID(uint16 instance_id, uint32 character_id)
{
	quest_manager.RemoveFromInstanceByCharID(instance_id, character_id);
}

bool LuaQuest__CheckInstanceByCharID(uint16 instance_id, uint32 character_id)
{
	return quest_manager.CheckInstanceByCharID(instance_id, character_id);
}

void LuaQuest__RemoveAllFromInstance(uint16 instance_id)
{
	quest_manager.RemoveAllFromInstance(instance_id);
}

void LuaQuest__MovePCInstance(int zone_id, int instance_id, float x, float y, float z)
{
	quest_manager.MovePCInstance(zone_id, instance_id, glm::vec4(x, y, z, 0.0f));
}

void LuaQuest__MovePCInstance(int zone_id, int instance_id, float x, float y, float z, float heading)
{
	quest_manager.MovePCInstance(zone_id, instance_id, glm::vec4(x, y, z, heading));
}

void LuaQuest__FlagInstanceByGroupLeader(uint32 zone, uint16 version)
{
	quest_manager.FlagInstanceByGroupLeader(zone, version);
}

void LuaQuest__FlagInstanceByRaidLeader(uint32 zone, uint16 version)
{
	quest_manager.FlagInstanceByRaidLeader(zone, version);
}

std::string LuaQuest__saylink(std::string text)
{
	return Saylink::Create(text);
}

std::string LuaQuest__saylink(std::string text, bool silent)
{
	return Saylink::Create(text, silent);
}

std::string LuaQuest__saylink(std::string text, bool silent, std::string link_name)
{
	return Saylink::Create(text, silent, link_name);
}

std::string LuaQuest__getcharnamebyid(uint32 char_id)
{
	return quest_manager.getcharnamebyid(char_id);
}

uint32_t LuaQuest__getcharidbyname(const char* name)
{
	return quest_manager.getcharidbyname(name);
}

std::string LuaQuest__getclassname(uint8 class_id)
{
	return quest_manager.getclassname(class_id);
}

std::string LuaQuest__getclassname(uint8 class_id, uint8 level)
{
	return quest_manager.getclassname(class_id, level);
}

uint32 LuaQuest__getcurrencyitemid(uint32 currency_id)
{
	return quest_manager.getcurrencyitemid(currency_id);
}

uint32 LuaQuest__getcurrencyid(uint32 item_id)
{
	return quest_manager.getcurrencyid(item_id);
}

std::string LuaQuest__getguildnamebyid(int guild_id)
{
	return quest_manager.getguildnamebyid(guild_id);
}

int LuaQuest__getguildidbycharid(uint32 char_id)
{
	return quest_manager.getguildidbycharid(char_id);
}

int LuaQuest__getgroupidbycharid(uint32 char_id)
{
	return quest_manager.getgroupidbycharid(char_id);
}

int LuaQuest__getraididbycharid(uint32 char_id)
{
	return quest_manager.getraididbycharid(char_id);
}

void LuaQuest__SetRunning(bool is_running)
{
	quest_manager.SetRunning(is_running);
}

bool LuaQuest__IsRunning()
{
	return quest_manager.IsRunning();
}

bool LuaQuest__IsEffectInSpell(int32 spell_id, int effect_id)
{
	return IsEffectInSpell(spell_id, effect_id);
}

bool LuaQuest__IsBeneficialSpell(int32 spell_id)
{
	return IsBeneficialSpell(spell_id);
}

bool LuaQuest__IsDetrimentalSpell(int32 spell_id)
{
	return IsDetrimentalSpell(spell_id);
}

bool LuaQuest__IsTargetableAESpell(int32 spell_id)
{
	return IsTargetableAESpell(spell_id);
}

bool LuaQuest__IsSacrificeSpell(int32 spell_id)
{
	return IsSacrificeSpell(spell_id);
}

bool LuaQuest__IsLifetapSpell(int32 spell_id)
{
	return IsLifetapSpell(spell_id);
}

bool LuaQuest__IsMesmerizeSpell(int32 spell_id)
{
	return IsMesmerizeSpell(spell_id);
}

bool LuaQuest__IsStunSpell(int32 spell_id)
{
	return IsStunSpell(spell_id);
}

bool LuaQuest__IsSummonSpell(int32 spell_id)
{
	return IsSummonSpell(spell_id);
}

bool LuaQuest__IsDamageSpell(int32 spell_id)
{
	return IsDamageSpell(spell_id);
}

bool LuaQuest__IsFearSpell(int32 spell_id)
{
	return IsFearSpell(spell_id);
}

bool LuaQuest__IsCureSpell(int32 spell_id)
{
	return IsCureSpell(spell_id);
}

bool LuaQuest__IsHasteSpell(int32 spell_id)
{
	return IsHasteSpell(spell_id);
}

bool LuaQuest__IsHarmonySpell(int32 spell_id)
{
	return IsHarmonySpell(spell_id);
}

bool LuaQuest__IsPercentalHealSpell(int32 spell_id)
{
	return IsPercentalHealSpell(spell_id);
}

bool LuaQuest__IsGroupOnlySpell(int32 spell_id)
{
	return IsGroupOnlySpell(spell_id);
}

bool LuaQuest__IsInvisibleSpell(int32 spell_id)
{
	return IsInvisibleSpell(spell_id);
}

bool LuaQuest__IsInvulnerabilitySpell(int32 spell_id)
{
	return IsInvulnerabilitySpell(spell_id);
}

bool LuaQuest__IsCompleteHealDurationSpell(int32 spell_id)
{
	return IsCompleteHealDurationSpell(spell_id);
}

bool LuaQuest__IsPoisonCounterSpell(int32 spell_id)
{
	return IsPoisonCounterSpell(spell_id);
}

bool LuaQuest__IsDiseaseCounterSpell(int32 spell_id)
{
	return IsDiseaseCounterSpell(spell_id);
}

bool LuaQuest__IsSummonItemSpell(int32 spell_id)
{
	return IsSummonItemSpell(spell_id);
}

bool LuaQuest__IsSummonSkeletonSpell(int32 spell_id)
{
	return IsSummonSkeletonSpell(spell_id);
}

bool LuaQuest__IsSummonPetSpell(int32 spell_id)
{
	return IsSummonPetSpell(spell_id);
}

bool LuaQuest__IsPetSpell(int32 spell_id)
{
	return IsPetSpell(spell_id);
}

bool LuaQuest__IsSummonPCSpell(int32 spell_id)
{
	return IsSummonPCSpell(spell_id);
}

bool LuaQuest__IsCharmSpell(int32 spell_id)
{
	return IsCharmSpell(spell_id);
}

bool LuaQuest__IsBlindSpell(int32 spell_id)
{
	return IsBlindSpell(spell_id);
}

bool LuaQuest__IsHealthSpell(int32 spell_id)
{
	return IsHealthSpell(spell_id);
}

bool LuaQuest__IsCastTimeReductionSpell(int32 spell_id)
{
	return IsCastTimeReductionSpell(spell_id);
}

bool LuaQuest__IsIncreaseDurationSpell(int32 spell_id)
{
	return IsIncreaseDurationSpell(spell_id);
}

bool LuaQuest__IsManaCostReductionSpell(int32 spell_id)
{
	return IsManaCostReductionSpell(spell_id);
}

bool LuaQuest__IsIncreaseRangeSpell(int32 spell_id)
{
	return IsIncreaseRangeSpell(spell_id);
}

bool LuaQuest__IsImprovedHealingSpell(int32 spell_id)
{
	return IsImprovedHealingSpell(spell_id);
}

bool LuaQuest__IsImprovedDamageSpell(int32 spell_id)
{
	return IsImprovedDamageSpell(spell_id);
}

bool LuaQuest__IsAEDurationSpell(int32 spell_id)
{
	return IsAEDurationSpell(spell_id);
}

bool LuaQuest__IsPureNukeSpell(int32 spell_id)
{
	return IsPureNukeSpell(spell_id);
}

bool LuaQuest__IsAENukeSpell(int32 spell_id)
{
	return IsAENukeSpell(spell_id);
}

bool LuaQuest__IsPBAENukeSpell(int32 spell_id)
{
	return IsPBAENukeSpell(spell_id);
}

bool LuaQuest__IsAERainNukeSpell(int32 spell_id)
{
	return IsAERainNukeSpell(spell_id);
}

bool LuaQuest__IsPartialResistableSpell(int32 spell_id)
{
	return IsPartialResistableSpell(spell_id);
}

bool LuaQuest__IsResistableSpell(int32 spell_id)
{
	return IsResistableSpell(spell_id);
}

bool LuaQuest__IsGroupSpell(int32 spell_id)
{
	return IsGroupSpell(spell_id);
}

bool LuaQuest__IsTGBCompatibleSpell(int32 spell_id)
{
	return IsTGBCompatibleSpell(spell_id);
}

bool LuaQuest__IsBardSong(int32 spell_id)
{
	return IsBardSong(spell_id);
}

bool LuaQuest__IsPulsingBardSong(int32 spell_id)
{
	return IsPulsingBardSong(spell_id);
}

bool LuaQuest__IsDisciplineBuff(int32 spell_id)
{
	return IsDisciplineBuff(spell_id);
}

bool LuaQuest__IsDiscipline(int32 spell_id)
{
	return IsDiscipline(spell_id);
}

bool LuaQuest__IsCombatSkill(int32 spell_id)
{
	return IsCombatSkill(spell_id);
}

bool LuaQuest__IsResurrectionEffects(int32 spell_id)
{
	return IsResurrectionEffects(spell_id);
}

bool LuaQuest__IsRuneSpell(int32 spell_id)
{
	return IsRuneSpell(spell_id);
}

bool LuaQuest__IsMagicRuneSpell(int32 spell_id)
{
	return IsMagicRuneSpell(spell_id);
}

bool LuaQuest__IsManaTapSpell(int32 spell_id)
{
	return IsManaTapSpell(spell_id);
}

bool LuaQuest__IsAllianceSpell(int32 spell_id)
{
	return IsAllianceSpell(spell_id);
}

bool LuaQuest__IsDeathSaveSpell(int32 spell_id)
{
	return IsDeathSaveSpell(spell_id);
}

bool LuaQuest__IsPartialDeathSaveSpell(int32 spell_id)
{
	return IsPartialDeathSaveSpell(spell_id);
}

bool LuaQuest__IsFullDeathSaveSpell(int32 spell_id)
{
	return IsFullDeathSaveSpell(spell_id);
}

bool LuaQuest__IsShadowStepSpell(int32 spell_id)
{
	return IsShadowStepSpell(spell_id);
}

bool LuaQuest__IsSuccorSpell(int32 spell_id)
{
	return IsSuccorSpell(spell_id);
}

bool LuaQuest__IsTeleportSpell(int32 spell_id)
{
	return IsTeleportSpell(spell_id);
}

bool LuaQuest__IsTranslocateSpell(int32 spell_id)
{
	return IsTranslocateSpell(spell_id);
}

bool LuaQuest__IsGateSpell(int32 spell_id)
{
	return IsGateSpell(spell_id);
}

bool LuaQuest__IsIllusionSpell(int32 spell_id)
{
	return IsIllusionSpell(spell_id);
}

bool LuaQuest__IsLDoNObjectSpell(int32 spell_id)
{
	return IsLDoNObjectSpell(spell_id);
}

bool LuaQuest__IsHealOverTimeSpell(int32 spell_id)
{
	return IsHealOverTimeSpell(spell_id);
}

bool LuaQuest__IsCompleteHealSpell(int32 spell_id)
{
	return IsCompleteHealSpell(spell_id);
}

bool LuaQuest__IsFastHealSpell(int32 spell_id)
{
	return IsFastHealSpell(spell_id);
}

bool LuaQuest__IsVeryFastHealSpell(int32 spell_id)
{
	return IsVeryFastHealSpell(spell_id);
}

bool LuaQuest__IsRegularSingleTargetHealSpell(int32 spell_id)
{
	return IsRegularSingleTargetHealSpell(spell_id);
}

bool LuaQuest__IsRegularGroupHealSpell(int32 spell_id)
{
	return IsRegularGroupHealSpell(spell_id);
}

bool LuaQuest__IsGroupCompleteHealSpell(int32 spell_id)
{
	return IsGroupCompleteHealSpell(spell_id);
}

bool LuaQuest__IsGroupHealOverTimeSpell(int32 spell_id)
{
	return IsGroupHealOverTimeSpell(spell_id);
}

bool LuaQuest__IsDebuffSpell(int32 spell_id)
{
	return IsDebuffSpell(spell_id);
}

bool LuaQuest__IsResistDebuffSpell(int32 spell_id)
{
	return IsResistDebuffSpell(spell_id);
}

bool LuaQuest__IsSelfConversionSpell(int32 spell_id)
{
	return IsSelfConversionSpell(spell_id);
}

bool LuaQuest__IsBuffSpell(int32 spell_id)
{
	return IsBuffSpell(spell_id);
}

bool LuaQuest__IsPersistDeathSpell(int32 spell_id)
{
	return IsPersistDeathSpell(spell_id);
}

bool LuaQuest__IsSuspendableSpell(int32 spell_id)
{
	return IsSuspendableSpell(spell_id);
}

bool LuaQuest__IsCastOnFadeDurationSpell(int32 spell_id)
{
	return IsCastOnFadeDurationSpell(spell_id);
}

bool LuaQuest__IsDistanceModifierSpell(int32 spell_id)
{
	return IsDistanceModifierSpell(spell_id);
}

bool LuaQuest__IsRestAllowedSpell(int32 spell_id)
{
	return IsRestAllowedSpell(spell_id);
}

bool LuaQuest__IsNoDetrimentalSpellAggroSpell(int32 spell_id)
{
	return IsNoDetrimentalSpellAggroSpell(spell_id);
}

bool LuaQuest__IsStackableDOT(int32 spell_id)
{
	return IsStackableDOT(spell_id);
}

bool LuaQuest__IsShortDurationBuff(int32 spell_id)
{
	return IsShortDurationBuff(spell_id);
}

bool LuaQuest__IsTargetRequiredForSpell(int32 spell_id)
{
	return IsTargetRequiredForSpell(spell_id);
}

bool LuaQuest__IsVirusSpell(int32 spell_id)
{
	return IsVirusSpell(spell_id);
}

bool LuaQuest__IsValidSpell(int32 spell_id)
{
	return IsValidSpell(spell_id);
}

bool LuaQuest__IsEffectIgnoredInStacking(int effect_id)
{
	return IsEffectIgnoredInStacking(effect_id);
}

bool LuaQuest__IsFocusLimit(int effect_id)
{
	return IsFocusLimit(effect_id);
}

bool LuaQuest__IsBardOnlyStackEffect(int effect_id)
{
	return IsBardOnlyStackEffect(effect_id);
}

bool LuaQuest__IsCastWhileInvisibleSpell(int32 spell_id)
{
	return IsCastWhileInvisibleSpell(spell_id);
}

bool LuaQuest__IsCastRestrictedSpell(int32 spell_id)
{
	return IsCastRestrictedSpell(spell_id);
}

bool LuaQuest__IsCastNotStandingSpell(int32 spell_id)
{
	return IsCastNotStandingSpell(spell_id);
}

bool LuaQuest__IsInstrumentModifierAppliedToSpellEffect(int32 spell_id, int effect_id)
{
	return IsInstrumentModifierAppliedToSpellEffect(spell_id, effect_id);
}

bool LuaQuest__IsBlankSpellEffect(int32 spell_id, int effect_index)
{
	return IsBlankSpellEffect(spell_id, effect_index);
}

int32 LuaQuest__GetSpellTriggerSpellID(int32 spell_id, int effect_id)
{
	return GetSpellTriggerSpellID(spell_id, effect_id);
}

uint8 LuaQuest__GetSpellMinimumLevel(int32 spell_id)
{
	return GetSpellMinimumLevel(spell_id);
}

int LuaQuest__GetSpellResistType(int32 spell_id)
{
	return GetSpellResistType(spell_id);
}

int LuaQuest__GetSpellTargetType(int32 spell_id)
{
	return GetSpellTargetType(spell_id);
}

int LuaQuest__GetSpellPartialMeleeRuneReduction(int32 spell_id)
{
	return GetSpellPartialMeleeRuneReduction(spell_id);
}

int LuaQuest__GetSpellPartialMagicRuneReduction(int32 spell_id)
{
	return GetSpellPartialMagicRuneReduction(spell_id);
}

int LuaQuest__GetSpellPartialMeleeRuneAmount(int32 spell_id)
{
	return GetSpellPartialMeleeRuneAmount(spell_id);
}

int LuaQuest__GetSpellPartialMagicRuneAmount(int32 spell_id)
{
	return GetSpellPartialMagicRuneAmount(spell_id);
}

int LuaQuest__GetSpellViralMinimumSpreadTime(int32 spell_id)
{
	return GetSpellViralMinimumSpreadTime(spell_id);
}

int LuaQuest__GetSpellViralMaximumSpreadTime(int32 spell_id)
{
	return GetSpellViralMaximumSpreadTime(spell_id);
}

int LuaQuest__GetSpellViralSpreadRange(int32 spell_id)
{
	return GetSpellViralSpreadRange(spell_id);
}

int LuaQuest__GetSpellProcLimitTimer(int32 spell_id, int proc_type)
{
	return GetSpellProcLimitTimer(spell_id, proc_type);
}

int LuaQuest__GetSpellEffectDescriptionNumber(int32 spell_id)
{
	return GetSpellEffectDescriptionNumber(spell_id);
}

int LuaQuest__GetSpellFuriousBash(int32 spell_id)
{
	return GetSpellFuriousBash(spell_id);
}

bool LuaQuest__IsSpellUsableInThisZoneType(int32 spell_id)
{
	return IsSpellUsableInThisZoneType(spell_id, zone->GetZoneType());
}

bool LuaQuest__IsSpellUsableInThisZoneType(int32 spell_id, uint8 zone_type)
{
	return IsSpellUsableInThisZoneType(spell_id, zone_type);
}

int LuaQuest__GetSpellEffectIndex(int32 spell_id, int effect_id)
{
	return GetSpellEffectIndex(spell_id, effect_id);
}

int LuaQuest__CalculatePoisonCounters(int32 spell_id)
{
	return CalculatePoisonCounters(spell_id);
}

int LuaQuest__CalculateDiseaseCounters(int32 spell_id)
{
	return CalculateDiseaseCounters(spell_id);
}

int LuaQuest__CalculateCurseCounters(int32 spell_id)
{
	return CalculateCurseCounters(spell_id);
}

int LuaQuest__CalculateCorruptionCounters(int32 spell_id)
{
	return CalculateCorruptionCounters(spell_id);
}

int LuaQuest__CalculateCounters(int32 spell_id)
{
	return CalculateCounters(spell_id);
}

int8 LuaQuest__GetSpellResurrectionSicknessCheck(int32 spell_id_one, int32 spell_id_two)
{
	return GetSpellResurrectionSicknessCheck(spell_id_one, spell_id_two);
}

int LuaQuest__GetSpellNimbusEffect(int32 spell_id)
{
	return GetSpellNimbusEffect(spell_id);
}

void LuaQuest__FlyMode(GravityBehavior flymode)
{
	quest_manager.FlyMode(flymode);
}

int LuaQuest__FactionValue()
{
	return quest_manager.FactionValue();
}

void LuaQuest__enabletitle(int title_set)
{
	quest_manager.enabletitle(title_set);
}

bool LuaQuest__checktitle(int title_set)
{
	return quest_manager.checktitle(title_set);
}

void LuaQuest__removetitle(int title_set)
{
	quest_manager.removetitle(title_set);
}

void LuaQuest__wearchange(uint8 slot, uint32 texture_id)
{
	quest_manager.wearchange(slot, texture_id);
}

void LuaQuest__wearchange(uint8 slot, uint32 texture_id, uint32 hero_forge_model_id)
{
	quest_manager.wearchange(slot, texture_id, hero_forge_model_id);
}

void LuaQuest__wearchange(uint8 slot, uint32 texture_id, uint32 hero_forge_model_id, uint32 elite_material_id)
{
	quest_manager.wearchange(slot, texture_id, hero_forge_model_id, elite_material_id);
}

void LuaQuest__voicetell(const char* client_name, int macro_id, int race_id, int gender_id)
{
	quest_manager.voicetell(client_name, macro_id, race_id, gender_id);
}

void LuaQuest__LearnRecipe(int recipe_id)
{
	quest_manager.LearnRecipe(recipe_id);
}

void LuaQuest__SendMail(const char* to, const char* from, const char* subject, const char* message)
{
	quest_manager.SendMail(to, from, subject, message);
}

int LuaQuest__GetZoneID(const char* zone)
{
	return quest_manager.GetZoneID(zone);
}

std::string LuaQuest__GetZoneLongName(std::string zone)
{
	return quest_manager.GetZoneLongName(zone);
}

std::string LuaQuest__GetZoneLongNameByID(uint32 zone_id)
{
	return quest_manager.GetZoneLongNameByID(zone_id);
}

std::string LuaQuest__GetZoneShortName(uint32 zone_id)
{
	return quest_manager.GetZoneShortName(zone_id);
}

uint32 LuaQuest__GetTimeSeconds()
{
	return Timer::GetTimeSeconds();
}

bool LuaQuest__enablerecipe(uint32 recipe_id)
{
	return quest_manager.EnableRecipe(recipe_id);
}

bool LuaQuest__disablerecipe(uint32 recipe_id)
{
	return quest_manager.DisableRecipe(recipe_id);
}

void LuaQuest__clear_npctype_cache(int npc_type_id)
{
	quest_manager.ClearNPCTypeCache(npc_type_id);
}

void LuaQuest__reloadzonestaticdata()
{
	quest_manager.ReloadZoneStaticData();
}

void LuaQuest__qs_send_query(std::string query)
{
	QServ->SendQuery(std::move(query));
}

void LuaQuest__log(int category, const char* message)
{
	if (category < Logs::None || category >= Logs::MaxCategoryID)
		return;

	Log(Logs::General, static_cast<Logs::LogCategory>(category), message);
}

void LuaQuest__debug(const char* message)
{
	Log(Logs::General, Logs::QuestDebug, message);
}

void LuaQuest__debug(const char* message, int level)
{
	if (level < Logs::General || level > Logs::Detail)
		return;

	Log(static_cast<Logs::DebugLevel>(level), Logs::QuestDebug, message);
}

void LuaQuest__log_combat(const char* message)
{
	Log(Logs::General, Logs::Combat, message);
}

void LuaQuest__UpdateZoneHeader(std::string key, std::string value)
{
	quest_manager.UpdateZoneHeader(key, value);
}

void LuaQuest__set_rule(const char* rule_name, const char* rule_value)
{
	RuleManager::Instance()->SetRule(rule_name, rule_value);
}

std::string LuaQuest__get_rule(const char* rule_name)
{
	std::string rule_value;
	RuleManager::Instance()->GetRule(rule_name, rule_value);
	return rule_value;
}

std::string LuaQuest__get_data(std::string bucket_key)
{
	return DataBucket::GetData(&database, bucket_key);
}

std::string LuaQuest__get_data_expires(std::string bucket_key)
{
	return DataBucket::GetDataExpires(&database, bucket_key);
}

void LuaQuest__set_data(std::string key, std::string value)
{
	DataBucket::SetData(&database, key, value);
}

void LuaQuest__set_data(std::string key, std::string value, std::string expires_at)
{
	DataBucket::SetData(&database, key, value, expires_at);
}

bool LuaQuest__delete_data(std::string bucket_key)
{
	return DataBucket::DeleteData(&database, bucket_key);
}

bool LuaQuest__IsClassicEnabled()
{
	return WorldContentService::Instance()->IsClassicEnabled();
}

bool LuaQuest__IsTheRuinsOfKunarkEnabled()
{
	return WorldContentService::Instance()->IsTheRuinsOfKunarkEnabled();
}

bool LuaQuest__IsTheScarsOfVeliousEnabled()
{
	return WorldContentService::Instance()->IsTheScarsOfVeliousEnabled();
}

bool LuaQuest__IsTheShadowsOfLuclinEnabled()
{
	return WorldContentService::Instance()->IsTheShadowsOfLuclinEnabled();
}

bool LuaQuest__IsThePlanesOfPowerEnabled()
{
	return WorldContentService::Instance()->IsThePlanesOfPowerEnabled();
}

bool LuaQuest__IsTheLegacyOfYkeshaEnabled()
{
	return WorldContentService::Instance()->IsTheLegacyOfYkeshaEnabled();
}

bool LuaQuest__IsLostDungeonsOfNorrathEnabled()
{
	return WorldContentService::Instance()->IsLostDungeonsOfNorrathEnabled();
}

bool LuaQuest__IsGatesOfDiscordEnabled()
{
	return WorldContentService::Instance()->IsGatesOfDiscordEnabled();
}

bool LuaQuest__IsOmensOfWarEnabled()
{
	return WorldContentService::Instance()->IsOmensOfWarEnabled();
}

bool LuaQuest__IsDragonsOfNorrathEnabled()
{
	return WorldContentService::Instance()->IsDragonsOfNorrathEnabled();
}

bool LuaQuest__IsDepthsOfDarkhollowEnabled()
{
	return WorldContentService::Instance()->IsDepthsOfDarkhollowEnabled();
}

bool LuaQuest__IsProphecyOfRoEnabled()
{
	return WorldContentService::Instance()->IsProphecyOfRoEnabled();
}

bool LuaQuest__IsTheSerpentsSpineEnabled()
{
	return WorldContentService::Instance()->IsTheSerpentsSpineEnabled();
}

bool LuaQuest__IsTheBuriedSeaEnabled()
{
	return WorldContentService::Instance()->IsTheBuriedSeaEnabled();
}

bool LuaQuest__IsSecretsOfFaydwerEnabled()
{
	return WorldContentService::Instance()->IsSecretsOfFaydwerEnabled();
}

bool LuaQuest__IsSeedsOfDestructionEnabled()
{
	return WorldContentService::Instance()->IsSeedsOfDestructionEnabled();
}

bool LuaQuest__IsUnderfootEnabled()
{
	return WorldContentService::Instance()->IsUnderfootEnabled();
}

bool LuaQuest__IsHouseOfThuleEnabled()
{
	return WorldContentService::Instance()->IsHouseOfThuleEnabled();
}

bool LuaQuest__IsVeilOfAlarisEnabled()
{
	return WorldContentService::Instance()->IsVeilOfAlarisEnabled();
}

bool LuaQuest__IsRainOfFearEnabled()
{
	return WorldContentService::Instance()->IsRainOfFearEnabled();
}

bool LuaQuest__IsCallOfTheForsakenEnabled()
{
	return WorldContentService::Instance()->IsCallOfTheForsakenEnabled();
}

bool LuaQuest__IsTheDarkenedSeaEnabled()
{
	return WorldContentService::Instance()->IsTheDarkenedSeaEnabled();
}

bool LuaQuest__IsTheBrokenMirrorEnabled()
{
	return WorldContentService::Instance()->IsTheBrokenMirrorEnabled();
}

bool LuaQuest__IsEmpiresOfKunarkEnabled()
{
	return WorldContentService::Instance()->IsEmpiresOfKunarkEnabled();
}

bool LuaQuest__IsRingOfScaleEnabled()
{
	return WorldContentService::Instance()->IsRingOfScaleEnabled();
}

bool LuaQuest__IsTheBurningLandsEnabled()
{
	return WorldContentService::Instance()->IsTheBurningLandsEnabled();
}

bool LuaQuest__IsTormentOfVeliousEnabled()
{
	return WorldContentService::Instance()->IsTormentOfVeliousEnabled();
}

bool LuaQuest__IsCurrentExpansionClassic()
{
	return WorldContentService::Instance()->IsCurrentExpansionClassic();
}

bool LuaQuest__IsCurrentExpansionTheRuinsOfKunark()
{
	return WorldContentService::Instance()->IsCurrentExpansionTheRuinsOfKunark();
}

bool LuaQuest__IsCurrentExpansionTheScarsOfVelious()
{
	return WorldContentService::Instance()->IsCurrentExpansionTheScarsOfVelious();
}

bool LuaQuest__IsCurrentExpansionTheShadowsOfLuclin()
{
	return WorldContentService::Instance()->IsCurrentExpansionTheShadowsOfLuclin();
}

bool LuaQuest__IsCurrentExpansionThePlanesOfPower()
{
	return WorldContentService::Instance()->IsCurrentExpansionThePlanesOfPower();
}

bool LuaQuest__IsCurrentExpansionTheLegacyOfYkesha()
{
	return WorldContentService::Instance()->IsCurrentExpansionTheLegacyOfYkesha();
}

bool LuaQuest__IsCurrentExpansionLostDungeonsOfNorrath()
{
	return WorldContentService::Instance()->IsCurrentExpansionLostDungeonsOfNorrath();
}

bool LuaQuest__IsCurrentExpansionGatesOfDiscord()
{
	return WorldContentService::Instance()->IsCurrentExpansionGatesOfDiscord();
}

bool LuaQuest__IsCurrentExpansionOmensOfWar()
{
	return WorldContentService::Instance()->IsCurrentExpansionOmensOfWar();
}

bool LuaQuest__IsCurrentExpansionDragonsOfNorrath()
{
	return WorldContentService::Instance()->IsCurrentExpansionDragonsOfNorrath();
}

bool LuaQuest__IsCurrentExpansionDepthsOfDarkhollow()
{
	return WorldContentService::Instance()->IsCurrentExpansionDepthsOfDarkhollow();
}

bool LuaQuest__IsCurrentExpansionProphecyOfRo()
{
	return WorldContentService::Instance()->IsCurrentExpansionProphecyOfRo();
}

bool LuaQuest__IsCurrentExpansionTheSerpentsSpine()
{
	return WorldContentService::Instance()->IsCurrentExpansionTheSerpentsSpine();
}

bool LuaQuest__IsCurrentExpansionTheBuriedSea()
{
	return WorldContentService::Instance()->IsCurrentExpansionTheBuriedSea();
}

bool LuaQuest__IsCurrentExpansionSecretsOfFaydwer()
{
	return WorldContentService::Instance()->IsCurrentExpansionSecretsOfFaydwer();
}

bool LuaQuest__IsCurrentExpansionSeedsOfDestruction()
{
	return WorldContentService::Instance()->IsCurrentExpansionSeedsOfDestruction();
}

bool LuaQuest__IsCurrentExpansionUnderfoot()
{
	return WorldContentService::Instance()->IsCurrentExpansionUnderfoot();
}

bool LuaQuest__IsCurrentExpansionHouseOfThule()
{
	return WorldContentService::Instance()->IsCurrentExpansionHouseOfThule();
}

bool LuaQuest__IsCurrentExpansionVeilOfAlaris()
{
	return WorldContentService::Instance()->IsCurrentExpansionVeilOfAlaris();
}

bool LuaQuest__IsCurrentExpansionRainOfFear()
{
	return WorldContentService::Instance()->IsCurrentExpansionRainOfFear();
}

bool LuaQuest__IsCurrentExpansionCallOfTheForsaken()
{
	return WorldContentService::Instance()->IsCurrentExpansionCallOfTheForsaken();
}

bool LuaQuest__IsCurrentExpansionTheDarkenedSea()
{
	return WorldContentService::Instance()->IsCurrentExpansionTheDarkenedSea();
}

bool LuaQuest__IsCurrentExpansionTheBrokenMirror()
{
	return WorldContentService::Instance()->IsCurrentExpansionTheBrokenMirror();
}

bool LuaQuest__IsCurrentExpansionEmpiresOfKunark()
{
	return WorldContentService::Instance()->IsCurrentExpansionEmpiresOfKunark();
}

bool LuaQuest__IsCurrentExpansionRingOfScale()
{
	return WorldContentService::Instance()->IsCurrentExpansionRingOfScale();
}

bool LuaQuest__IsCurrentExpansionTheBurningLands()
{
	return WorldContentService::Instance()->IsCurrentExpansionTheBurningLands();
}

bool LuaQuest__IsCurrentExpansionTormentOfVelious()
{
	return WorldContentService::Instance()->IsCurrentExpansionTormentOfVelious();
}

bool LuaQuest__IsContentFlagEnabled(std::string flag_name)
{
	return WorldContentService::Instance()->IsContentFlagEnabled(flag_name);
}

void LuaQuest__SetContentFlag(std::string flag_name, bool enabled)
{
	WorldContentService::Instance()->SetContentFlag(flag_name, enabled);
	zone->ReloadContentFlags();
}

void LuaQuest__add_expedition_lockout_all_clients(std::string expedition_name, std::string event_name, uint32 seconds)
{
	auto lockout = DzLockout::Create(expedition_name, event_name, seconds);
	DynamicZone::AddClientsLockout(lockout);
}

void LuaQuest__add_expedition_lockout_all_clients(std::string expedition_name, std::string event_name, uint32 seconds, std::string uuid)
{
	auto lockout = DzLockout::Create(expedition_name, event_name, seconds, uuid);
	DynamicZone::AddClientsLockout(lockout);
}

void LuaQuest__add_expedition_lockout_by_char_id(uint32 char_id, std::string expedition_name, std::string event_name, uint32 seconds)
{
	DynamicZone::AddCharacterLockout(char_id, expedition_name, event_name, seconds);
}

void LuaQuest__add_expedition_lockout_by_char_id(uint32 char_id, std::string expedition_name, std::string event_name, uint32 seconds, std::string uuid)
{
	DynamicZone::AddCharacterLockout(char_id, expedition_name, event_name, seconds, uuid);
}

void LuaQuest__remove_expedition_lockout_by_char_id(uint32 char_id, std::string expedition_name, std::string event_name)
{
	DynamicZone::RemoveCharacterLockouts(char_id, expedition_name, event_name);
}

void LuaQuest__remove_all_expedition_lockouts_by_char_id(uint32 char_id)
{
	DynamicZone::RemoveCharacterLockouts(char_id);
}

void LuaQuest__remove_all_expedition_lockouts_by_char_id(uint32 char_id, std::string expedition_name)
{
	DynamicZone::RemoveCharacterLockouts(char_id, expedition_name);
}

std::string LuaQuest__secondstotime(int duration)
{
	return Strings::SecondsToTime(duration);
}

uint32 LuaQuest__timetoseconds(std::string time_string)
{
	return Strings::TimeToSeconds(time_string);
}

std::string LuaQuest__gethexcolorcode(std::string color_name)
{
	return quest_manager.gethexcolorcode(color_name);
}

double LuaQuest__getaaexpmodifierbycharid(uint32 character_id, uint32 zone_id)
{
	return quest_manager.GetAAEXPModifierByCharID(character_id, zone_id);
}

double LuaQuest__getaaexpmodifierbycharid(uint32 character_id, uint32 zone_id, int16 instance_version)
{
	return quest_manager.GetAAEXPModifierByCharID(character_id, zone_id, instance_version);
}

double LuaQuest__getexpmodifierbycharid(uint32 character_id, uint32 zone_id)
{
	return quest_manager.GetEXPModifierByCharID(character_id, zone_id);
}

double LuaQuest__getexpmodifierbycharid(uint32 character_id, uint32 zone_id, int16 instance_version)
{
	return quest_manager.GetEXPModifierByCharID(character_id, zone_id, instance_version);
}

void LuaQuest__setaaexpmodifierbycharid(uint32 character_id, uint32 zone_id, double aa_modifier)
{
	quest_manager.SetAAEXPModifierByCharID(character_id, zone_id, aa_modifier);
}

void LuaQuest__setaaexpmodifierbycharid(uint32 character_id, uint32 zone_id, double aa_modifier, int16 instance_version)
{
	quest_manager.SetAAEXPModifierByCharID(character_id, zone_id, aa_modifier, instance_version);
}

void LuaQuest__setexpmodifierbycharid(uint32 character_id, uint32 zone_id, double exp_modifier)
{
	quest_manager.SetEXPModifierByCharID(character_id, zone_id, exp_modifier);
}

void LuaQuest__setexpmodifierbycharid(uint32 character_id, uint32 zone_id, double exp_modifier, int16 instance_version)
{
	quest_manager.SetEXPModifierByCharID(character_id, zone_id, exp_modifier, instance_version);
}

std::string LuaQuest__getcleannpcnamebyid(uint32 npc_id)
{
	return quest_manager.getcleannpcnamebyid(npc_id);
}

std::string LuaQuest__getgendername(uint32 gender_id)
{
	return quest_manager.getgendername(gender_id);
}

std::string LuaQuest__getdeityname(uint32 deity_id)
{
	return quest_manager.getdeityname(deity_id);
}

std::string LuaQuest__getinventoryslotname(int16 slot_id)
{
	return quest_manager.getinventoryslotname(slot_id);
}

void LuaQuest__rename(std::string name)
{
	quest_manager.rename(name);
}

std::string LuaQuest__get_data_remaining(std::string bucket_name)
{
	return DataBucket::GetDataRemaining(&database, bucket_name);
}

const int LuaQuest__getitemstat(uint32 item_id, std::string identifier)
{
	return quest_manager.getitemstat(item_id, identifier);
}

int LuaQuest__getspellstat(int32 spell_id, std::string stat_identifier)
{
	return quest_manager.getspellstat(spell_id, stat_identifier);
}

int LuaQuest__getspellstat(int32 spell_id, std::string stat_identifier, uint8 slot)
{
	return quest_manager.getspellstat(spell_id, stat_identifier, slot);
}

void LuaQuest__crosszoneaddldonlossbycharid(int character_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Character, CZLDoNUpdateSubtype_AddLoss, character_id, theme_id);
}

void LuaQuest__crosszoneaddldonlossbygroupid(int group_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Group, CZLDoNUpdateSubtype_AddLoss, group_id, theme_id);
}

void LuaQuest__crosszoneaddldonlossbyraidid(int raid_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Raid, CZLDoNUpdateSubtype_AddLoss, raid_id, theme_id);
}

void LuaQuest__crosszoneaddldonlossbyguildid(int guild_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Guild, CZLDoNUpdateSubtype_AddLoss, guild_id, theme_id);
}

void LuaQuest__crosszoneaddldonlossbyexpeditionid(uint32 expedition_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Expedition, CZLDoNUpdateSubtype_AddLoss, expedition_id, theme_id);
}

void LuaQuest__crosszoneaddldonlossbyclientname(const char* client_name, uint32 theme_id)
{
	int update_identifier = 0;
	int points = 1;
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_ClientName, CZLDoNUpdateSubtype_AddLoss, update_identifier, theme_id, points, client_name);
}

void LuaQuest__crosszoneaddldonpointsbycharid(int character_id, uint32 theme_id, int points)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Character, CZLDoNUpdateSubtype_AddPoints, character_id, theme_id, points);
}

void LuaQuest__crosszoneaddldonpointsbygroupid(int group_id, uint32 theme_id, int points)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Group, CZLDoNUpdateSubtype_AddPoints, group_id, theme_id, points);
}

void LuaQuest__crosszoneaddldonpointsbyraidid(int raid_id, uint32 theme_id, int points)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Raid, CZLDoNUpdateSubtype_AddPoints, raid_id, theme_id, points);
}

void LuaQuest__crosszoneaddldonpointsbyguildid(int guild_id, uint32 theme_id, int points)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Guild, CZLDoNUpdateSubtype_AddPoints, guild_id, theme_id, points);
}

void LuaQuest__crosszoneaddldonpointsbyexpeditionid(uint32 expedition_id, uint32 theme_id, int points)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Expedition, CZLDoNUpdateSubtype_AddPoints, expedition_id, theme_id, points);
}

void LuaQuest__crosszoneaddldonpointsbyclientname(const char* client_name, uint32 theme_id, int points)
{
	int update_identifier = 0;
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_ClientName, CZLDoNUpdateSubtype_AddPoints, update_identifier, theme_id, points, client_name);
}

void LuaQuest__crosszoneaddldonwinbycharid(int character_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Character, CZLDoNUpdateSubtype_AddWin, character_id, theme_id);
}

void LuaQuest__crosszoneaddldonwinbygroupid(int group_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Group, CZLDoNUpdateSubtype_AddWin, group_id, theme_id);
}

void LuaQuest__crosszoneaddldonwinbyraidid(int raid_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Raid, CZLDoNUpdateSubtype_AddWin, raid_id, theme_id);
}

void LuaQuest__crosszoneaddldonwinbyguildid(int guild_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Guild, CZLDoNUpdateSubtype_AddWin, guild_id, theme_id);
}

void LuaQuest__crosszoneaddldonwinbyexpeditionid(uint32 expedition_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Expedition, CZLDoNUpdateSubtype_AddWin, expedition_id, theme_id);
}

void LuaQuest__crosszoneaddldonwinbyclientname(const char* client_name, uint32 theme_id)
{
	int update_identifier = 0;
	int points = 1;
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_ClientName, CZLDoNUpdateSubtype_AddWin, update_identifier, theme_id, points, client_name);
}

void LuaQuest__crosszoneassigntaskbycharid(int character_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Character, CZTaskUpdateSubtype_AssignTask, character_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneassigntaskbycharid(int character_id, uint32 task_id, bool enforce_level_requirement)
{
	int task_subidentifier = -1;
	int update_count = 1;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Character, CZTaskUpdateSubtype_AssignTask, character_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneassigntaskbygroupid(int group_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Group, CZTaskUpdateSubtype_AssignTask, group_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneassigntaskbygroupid(int group_id, uint32 task_id, bool enforce_level_requirement)
{
	int task_subidentifier = -1;
	int update_count = 1;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Group, CZTaskUpdateSubtype_AssignTask, group_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneassigntaskbyraidid(int raid_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Raid, CZTaskUpdateSubtype_AssignTask, raid_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneassigntaskbyraidid(int raid_id, uint32 task_id, bool enforce_level_requirement)
{
	int task_subidentifier = -1;
	int update_count = 1;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Raid, CZTaskUpdateSubtype_AssignTask, raid_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneassigntaskbyguildid(int guild_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Guild, CZTaskUpdateSubtype_AssignTask, guild_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneassigntaskbyguildid(int guild_id, uint32 task_id, bool enforce_level_requirement)
{
	int task_subidentifier = -1;
	int update_count = 1;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Guild, CZTaskUpdateSubtype_AssignTask, guild_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneassigntaskbyexpeditionid(uint32 expedition_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Expedition, CZTaskUpdateSubtype_AssignTask, expedition_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneassigntaskbyexpeditionid(uint32 expedition_id, uint32 task_id, bool enforce_level_requirement)
{
	int task_subidentifier = -1;
	int update_count = 1;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Expedition, CZTaskUpdateSubtype_AssignTask, expedition_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneassigntaskbyclientname(const char* client_name, uint32 task_id)
{
	int update_identifier = 0;
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_ClientName, CZTaskUpdateSubtype_AssignTask, update_identifier, task_id, task_subidentifier, update_count, enforce_level_requirement, client_name);
}

void LuaQuest__crosszoneassigntaskbyclientname(const char* client_name, uint32 task_id, bool enforce_level_requirement)
{
	int update_identifier = 0;
	int task_subidentifier = -1;
	int update_count = 1;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_ClientName, CZTaskUpdateSubtype_AssignTask, update_identifier, task_id, task_subidentifier, update_count, enforce_level_requirement, client_name);
}

void LuaQuest__crosszonecastspellbycharid(int character_id, int32 spell_id)
{
	quest_manager.CrossZoneSpell(CZUpdateType_Character, CZSpellUpdateSubtype_Cast, character_id, spell_id);
}

void LuaQuest__crosszonecastspellbygroupid(int group_id, int32 spell_id)
{
	quest_manager.CrossZoneSpell(CZUpdateType_Group, CZSpellUpdateSubtype_Cast, group_id, spell_id);
}

void LuaQuest__crosszonecastspellbyraidid(int raid_id, int32 spell_id)
{
	quest_manager.CrossZoneSpell(CZUpdateType_Raid, CZSpellUpdateSubtype_Cast, raid_id, spell_id);
}

void LuaQuest__crosszonecastspellbyguildid(int guild_id, int32 spell_id)
{
	quest_manager.CrossZoneSpell(CZUpdateType_Guild, CZSpellUpdateSubtype_Cast, guild_id, spell_id);
}

void LuaQuest__crosszonecastspellbyexpeditionid(uint32 expedition_id, int32 spell_id)
{
	quest_manager.CrossZoneSpell(CZUpdateType_Expedition, CZSpellUpdateSubtype_Cast, expedition_id, spell_id);
}

void LuaQuest__crosszonecastspellbyclientname(const char* client_name, int32 spell_id)
{
	int update_identifier = 0;
	quest_manager.CrossZoneSpell(CZUpdateType_ClientName, CZSpellUpdateSubtype_Cast, update_identifier, spell_id, client_name);
}

void LuaQuest__crosszonedialoguewindowbycharid(int character_id, const char* message)
{
	quest_manager.CrossZoneDialogueWindow(CZUpdateType_Character, character_id, message);
}

void LuaQuest__crosszonedialoguewindowbygroupid(int group_id, const char* message)
{
	quest_manager.CrossZoneDialogueWindow(CZUpdateType_Group, group_id, message);
}

void LuaQuest__crosszonedialoguewindowbyraidid(int raid_id, const char* message)
{
	quest_manager.CrossZoneDialogueWindow(CZUpdateType_Raid, raid_id, message);
}

void LuaQuest__crosszonedialoguewindowbyguildid(int guild_id, const char* message)
{
	quest_manager.CrossZoneDialogueWindow(CZUpdateType_Guild, guild_id, message);
}

void LuaQuest__crosszonedialoguewindowbyexpeditionid(uint32 expedition_id, const char* message)
{
	quest_manager.CrossZoneDialogueWindow(CZUpdateType_Expedition, expedition_id, message);
}

void LuaQuest__crosszonedialoguewindowbyclientname(const char* client_name, const char* message)
{
	int update_identifier = 0;
	quest_manager.CrossZoneDialogueWindow(CZUpdateType_ClientName, update_identifier, message, client_name);
}

void LuaQuest__crosszonedisabletaskbycharid(int character_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Character, CZTaskUpdateSubtype_DisableTask, character_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszonedisabletaskbygroupid(int group_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Group, CZTaskUpdateSubtype_DisableTask, group_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszonedisabletaskbyraidid(int raid_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Raid, CZTaskUpdateSubtype_DisableTask, raid_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszonedisabletaskbyguildid(int guild_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Guild, CZTaskUpdateSubtype_DisableTask, guild_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszonedisabletaskbyexpeditionid(uint32 expedition_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Expedition, CZTaskUpdateSubtype_DisableTask, expedition_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszonedisabletaskbyclientname(const char* client_name, uint32 task_id)
{
	int update_identifier = 0;
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_ClientName, CZTaskUpdateSubtype_DisableTask, update_identifier, task_id, task_subidentifier, update_count, enforce_level_requirement, client_name);
}

void LuaQuest__crosszoneenabletaskbycharid(int character_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Character, CZTaskUpdateSubtype_EnableTask, character_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneenabletaskbygroupid(int group_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Group, CZTaskUpdateSubtype_EnableTask, group_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneenabletaskbyraidid(int raid_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Raid, CZTaskUpdateSubtype_EnableTask, raid_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneenabletaskbyguildid(int guild_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Guild, CZTaskUpdateSubtype_EnableTask, guild_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneenabletaskbyexpeditionid(uint32 expedition_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Expedition, CZTaskUpdateSubtype_EnableTask, expedition_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneenabletaskbyclientname(const char* client_name, uint32 task_id)
{
	int update_identifier = 0;
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_ClientName, CZTaskUpdateSubtype_EnableTask, update_identifier, task_id, task_subidentifier, update_count, enforce_level_requirement, client_name);
}

void LuaQuest__crosszonefailtaskbycharid(int character_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Character, CZTaskUpdateSubtype_FailTask, character_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszonefailtaskbygroupid(int group_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Group, CZTaskUpdateSubtype_FailTask, group_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszonefailtaskbyraidid(int raid_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Raid, CZTaskUpdateSubtype_FailTask, raid_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszonefailtaskbyguildid(int guild_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Guild, CZTaskUpdateSubtype_FailTask, guild_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszonefailtaskbyexpeditionid(uint32 expedition_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Expedition, CZTaskUpdateSubtype_FailTask, expedition_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszonefailtaskbyclientname(const char* client_name, uint32 task_id)
{
	int update_identifier = 0;
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_ClientName, CZTaskUpdateSubtype_FailTask, update_identifier, task_id, task_subidentifier, update_count, enforce_level_requirement, client_name);
}

void LuaQuest__crosszonemarqueebycharid(int character_id, uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, const char* message)
{
	quest_manager.CrossZoneMarquee(CZUpdateType_Character, character_id, type, priority, fade_in, fade_out, duration, message);
}

void LuaQuest__crosszonemarqueebygroupid(int group_id, uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, const char* message)
{
	quest_manager.CrossZoneMarquee(CZUpdateType_Group, group_id, type, priority, fade_in, fade_out, duration, message);
}

void LuaQuest__crosszonemarqueebyraidid(int raid_id, uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, const char* message)
{
	quest_manager.CrossZoneMarquee(CZUpdateType_Raid, raid_id, type, priority, fade_in, fade_out, duration, message);
}

void LuaQuest__crosszonemarqueebyguildid(int guild_id, uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, const char* message)
{
	quest_manager.CrossZoneMarquee(CZUpdateType_Guild, guild_id, type, priority, fade_in, fade_out, duration, message);
}

void LuaQuest__crosszonemarqueebyexpeditionid(uint32 expedition_id, uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, const char* message)
{
	quest_manager.CrossZoneMarquee(CZUpdateType_Expedition, expedition_id, type, priority, fade_in, fade_out, duration, message);
}

void LuaQuest__crosszonemarqueebyclientname(const char* client_name, uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, const char* message)
{
	int update_identifier = 0;
	quest_manager.CrossZoneMarquee(CZUpdateType_ClientName, update_identifier, type, priority, fade_in, fade_out, duration, message, client_name);
}

void LuaQuest__crosszonemessageplayerbycharid(int character_id, uint32 type, const char* message)
{
	quest_manager.CrossZoneMessage(CZUpdateType_Character, character_id, type, message);
}

void LuaQuest__crosszonemessageplayerbygroupid(int group_id, uint32 type, const char* message)
{
	quest_manager.CrossZoneMessage(CZUpdateType_Group, group_id, type, message);
}

void LuaQuest__crosszonemessageplayerbyraidid(int raid_id, uint32 type, const char* message)
{
	quest_manager.CrossZoneMessage(CZUpdateType_Raid, raid_id, type, message);
}

void LuaQuest__crosszonemessageplayerbyguildid(int guild_id, uint32 type, const char* message)
{
	quest_manager.CrossZoneMessage(CZUpdateType_Guild, guild_id, type, message);
}

void LuaQuest__crosszonemessageplayerbyexpeditionid(uint32 expedition_id, uint32 type, const char* message)
{
	quest_manager.CrossZoneMessage(CZUpdateType_Expedition, expedition_id, type, message);
}

void LuaQuest__crosszonemessageplayerbyname(const char* client_name, uint32 type, const char* message)
{
	int update_identifier = 0;
	quest_manager.CrossZoneMessage(CZUpdateType_ClientName, update_identifier, type, message, client_name);
}

void LuaQuest__crosszonemoveplayerbycharid(uint32 character_id, std::string zone_short_name)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.update_identifier = character_id,
			.update_type = CZUpdateType_Character,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbycharid(uint32 character_id, std::string zone_short_name, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.update_identifier = character_id,
			.update_type = CZUpdateType_Character,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbycharid(uint32 character_id, std::string zone_short_name, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, heading),
			.update_identifier = character_id,
			.update_type = CZUpdateType_Character,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbygroupid(uint32 group_id, std::string zone_short_name)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.update_identifier = group_id,
			.update_type = CZUpdateType_Group,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbygroupid(uint32 group_id, std::string zone_short_name, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.update_identifier = group_id,
			.update_type = CZUpdateType_Group,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbygroupid(uint32 group_id, std::string zone_short_name, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, heading),
			.update_identifier = group_id,
			.update_type = CZUpdateType_Group,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyraidid(uint32 raid_id, std::string zone_short_name)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.update_identifier = raid_id,
			.update_type = CZUpdateType_Raid,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyraidid(uint32 raid_id, std::string zone_short_name, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.update_identifier = raid_id,
			.update_type = CZUpdateType_Raid,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyraidid(uint32 raid_id, std::string zone_short_name, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, heading),
			.update_identifier = raid_id,
			.update_type = CZUpdateType_Raid,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyguildid(uint32 guild_id, std::string zone_short_name)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.update_identifier = guild_id,
			.update_type = CZUpdateType_Guild,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyguildid(uint32 guild_id, std::string zone_short_name, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.update_identifier = guild_id,
			.update_type = CZUpdateType_Guild,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyguildid(uint32 guild_id, std::string zone_short_name, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, heading),
			.update_identifier = guild_id,
			.update_type = CZUpdateType_Guild,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyexpeditionid(uint32 expedition_id, std::string zone_short_name)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.update_identifier = expedition_id,
			.update_type = CZUpdateType_Expedition,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyexpeditionid(uint32 expedition_id, std::string zone_short_name, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.update_identifier = expedition_id,
			.update_type = CZUpdateType_Expedition,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyexpeditionid(uint32 expedition_id, std::string zone_short_name, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, heading),
			.update_identifier = expedition_id,
			.update_type = CZUpdateType_Expedition,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyname(std::string client_name, std::string zone_short_name)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.client_name = client_name,
			.update_type = CZUpdateType_ClientName,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyname(std::string client_name, std::string zone_short_name, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.client_name = client_name,
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.update_type = CZUpdateType_ClientName,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveplayerbyname(std::string client_name, std::string zone_short_name, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.client_name = client_name,
			.coordinates = glm::vec4(x, y, z, heading),
			.update_type = CZUpdateType_ClientName,
			.update_subtype = CZMoveUpdateSubtype_MoveZone,
			.zone_short_name = zone_short_name,
		}
	);
}

void LuaQuest__crosszonemoveinstancebycharid(uint32 character_id, uint16 instance_id)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.instance_id = instance_id,
			.update_identifier = character_id,
			.update_type = CZUpdateType_Character,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebycharid(uint32 character_id, uint16 instance_id, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.instance_id = instance_id,
			.update_identifier = character_id,
			.update_type = CZUpdateType_Character,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebycharid(uint32 character_id, uint16 instance_id, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, heading),
			.instance_id = instance_id,
			.update_identifier = character_id,
			.update_type = CZUpdateType_Character,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebygroupid(uint32 group_id, uint16 instance_id)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.instance_id = instance_id,
			.update_identifier = group_id,
			.update_type = CZUpdateType_Group,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebygroupid(uint32 group_id, uint16 instance_id, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.instance_id = instance_id,
			.update_identifier = group_id,
			.update_type = CZUpdateType_Group,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebygroupid(uint32 group_id, uint16 instance_id, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, heading),
			.instance_id = instance_id,
			.update_identifier = group_id,
			.update_type = CZUpdateType_Group,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyraidid(uint32 raid_id, uint16 instance_id)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.instance_id = instance_id,
			.update_identifier = raid_id,
			.update_type = CZUpdateType_Raid,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyraidid(uint32 raid_id, uint16 instance_id, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.instance_id = instance_id,
			.update_identifier = raid_id,
			.update_type = CZUpdateType_Raid,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyraidid(uint32 raid_id, uint16 instance_id, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, heading),
			.instance_id = instance_id,
			.update_identifier = raid_id,
			.update_type = CZUpdateType_Raid,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyguildid(uint32 guild_id, uint16 instance_id)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.instance_id = instance_id,
			.update_identifier = guild_id,
			.update_type = CZUpdateType_Guild,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyguildid(uint32 guild_id, uint16 instance_id, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.instance_id = instance_id,
			.update_identifier = guild_id,
			.update_type = CZUpdateType_Guild,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyguildid(uint32 guild_id, uint16 instance_id, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, heading),
			.instance_id = instance_id,
			.update_identifier = guild_id,
			.update_type = CZUpdateType_Guild,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyexpeditionid(uint32 expedition_id, uint16 instance_id)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.instance_id = instance_id,
			.update_identifier = expedition_id,
			.update_type = CZUpdateType_Expedition,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyexpeditionid(uint32 expedition_id, uint16 instance_id, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.instance_id = instance_id,
			.update_identifier = expedition_id,
			.update_type = CZUpdateType_Expedition,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyexpeditionid(uint32 expedition_id, uint16 instance_id, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.coordinates = glm::vec4(x, y, z, heading),
			.instance_id = instance_id,
			.update_identifier = expedition_id,
			.update_type = CZUpdateType_Expedition,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyclientname(std::string client_name, uint16 instance_id)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.client_name = client_name,
			.instance_id = instance_id,
			.update_type = CZUpdateType_ClientName,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyclientname(std::string client_name, uint16 instance_id, float x, float y, float z)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.client_name = client_name,
			.coordinates = glm::vec4(x, y, z, 0.0f),
			.instance_id = instance_id,
			.update_type = CZUpdateType_ClientName,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszonemoveinstancebyclientname(std::string client_name, uint16 instance_id, float x, float y, float z, float heading)
{
	quest_manager.CrossZoneMove(
		CZMove_Struct{
			.client_name = client_name,
			.coordinates = glm::vec4(x, y, z, heading),
			.instance_id = instance_id,
			.update_type = CZUpdateType_ClientName,
			.update_subtype = CZMoveUpdateSubtype_MoveZoneInstance,
		}
	);
}

void LuaQuest__crosszoneremoveldonlossbycharid(int character_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Character, CZLDoNUpdateSubtype_RemoveLoss, character_id, theme_id);
}

void LuaQuest__crosszoneremoveldonlossbygroupid(int group_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Group, CZLDoNUpdateSubtype_RemoveLoss, group_id, theme_id);
}

void LuaQuest__crosszoneremoveldonlossbyraidid(int raid_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Raid, CZLDoNUpdateSubtype_RemoveLoss, raid_id, theme_id);
}

void LuaQuest__crosszoneremoveldonlossbyguildid(int guild_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Guild, CZLDoNUpdateSubtype_RemoveLoss, guild_id, theme_id);
}

void LuaQuest__crosszoneremoveldonlossbyexpeditionid(uint32 expedition_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Expedition, CZLDoNUpdateSubtype_RemoveLoss, expedition_id, theme_id);
}

void LuaQuest__crosszoneremoveldonlossbyclientname(const char* client_name, uint32 theme_id)
{
	int update_identifier = 0;
	int points = 1;
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_ClientName, CZLDoNUpdateSubtype_RemoveLoss, update_identifier, theme_id, points, client_name);
}

void LuaQuest__crosszoneremoveldonwinbycharid(int character_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Character, CZLDoNUpdateSubtype_RemoveWin, character_id, theme_id);
}

void LuaQuest__crosszoneremoveldonwinbygroupid(int group_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Group, CZLDoNUpdateSubtype_RemoveWin, group_id, theme_id);
}

void LuaQuest__crosszoneremoveldonwinbyraidid(int raid_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Raid, CZLDoNUpdateSubtype_RemoveWin, raid_id, theme_id);
}

void LuaQuest__crosszoneremoveldonwinbyguildid(int guild_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Guild, CZLDoNUpdateSubtype_RemoveWin, guild_id, theme_id);
}

void LuaQuest__crosszoneremoveldonwinbyexpeditionid(uint32 expedition_id, uint32 theme_id)
{
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_Expedition, CZLDoNUpdateSubtype_RemoveWin, expedition_id, theme_id);
}

void LuaQuest__crosszoneremoveldonwinbyclientname(const char* client_name, uint32 theme_id)
{
	int update_identifier = 0;
	int points = 1;
	quest_manager.CrossZoneLDoNUpdate(CZUpdateType_ClientName, CZLDoNUpdateSubtype_RemoveWin, update_identifier, theme_id, points, client_name);
}

void LuaQuest__crosszoneremovespellbycharid(int character_id, int32 spell_id)
{
	quest_manager.CrossZoneSpell(CZUpdateType_Character, CZSpellUpdateSubtype_Remove, character_id, spell_id);
}

void LuaQuest__crosszoneremovespellbygroupid(int group_id, int32 spell_id)
{
	quest_manager.CrossZoneSpell(CZUpdateType_Group, CZSpellUpdateSubtype_Remove, group_id, spell_id);
}

void LuaQuest__crosszoneremovespellbyraidid(int raid_id, int32 spell_id)
{
	quest_manager.CrossZoneSpell(CZUpdateType_Raid, CZSpellUpdateSubtype_Remove, raid_id, spell_id);
}

void LuaQuest__crosszoneremovespellbyguildid(int guild_id, int32 spell_id)
{
	quest_manager.CrossZoneSpell(CZUpdateType_Guild, CZSpellUpdateSubtype_Remove, guild_id, spell_id);
}

void LuaQuest__crosszoneremovespellbyexpeditionid(uint32 expedition_id, int32 spell_id)
{
	quest_manager.CrossZoneSpell(CZUpdateType_Expedition, CZSpellUpdateSubtype_Remove, expedition_id, spell_id);
}

void LuaQuest__crosszoneremovespellbyclientname(const char* client_name, int32 spell_id)
{
	int update_identifier = 0;
	quest_manager.CrossZoneSpell(CZUpdateType_ClientName, CZSpellUpdateSubtype_Remove, update_identifier, spell_id, client_name);
}

void LuaQuest__crosszoneremovetaskbycharid(int character_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Character, CZTaskUpdateSubtype_RemoveTask, character_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneremovetaskbygroupid(int group_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Group, CZTaskUpdateSubtype_RemoveTask, group_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneremovetaskbyraidid(int raid_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Raid, CZTaskUpdateSubtype_RemoveTask, raid_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneremovetaskbyguildid(int guild_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Guild, CZTaskUpdateSubtype_RemoveTask, guild_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneremovetaskbyexpeditionid(uint32 expedition_id, uint32 task_id)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Expedition, CZTaskUpdateSubtype_RemoveTask, expedition_id, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneremovetaskbyclientname(const char* client_name, uint32 task_id)
{
	int update_identifier = 0;
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_ClientName, CZTaskUpdateSubtype_RemoveTask, update_identifier, task_id, task_subidentifier, update_count, enforce_level_requirement, client_name);
}

void LuaQuest__crosszoneresetactivitybycharid(int character_id, uint32 task_id, int activity_id)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Character, CZTaskUpdateSubtype_ActivityReset, character_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneresetactivitybygroupid(int group_id, uint32 task_id, int activity_id)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Group, CZTaskUpdateSubtype_ActivityReset, group_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneresetactivitybyraidid(int raid_id, uint32 task_id, int activity_id)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Raid, CZTaskUpdateSubtype_ActivityReset, raid_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneresetactivitybyguildid(int guild_id, uint32 task_id, int activity_id)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Guild, CZTaskUpdateSubtype_ActivityReset, guild_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneresetactivitybyexpeditionid(uint32 expedition_id, uint32 task_id, int activity_id)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Expedition, CZTaskUpdateSubtype_ActivityReset, expedition_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneresetactivitybyclientname(const char* client_name, uint32 task_id, int activity_id)
{
	int update_identifier = 0;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_ClientName, CZTaskUpdateSubtype_ActivityReset, update_identifier, task_id, activity_id, update_count, enforce_level_requirement, client_name);
}

void LuaQuest__crosszonesetentityvariablebycharid(int character_id, const char* variable_name, const char* variable_value)
{
	quest_manager.CrossZoneSetEntityVariable(CZUpdateType_Character, character_id, variable_name, variable_value);
}

void LuaQuest__crosszonesetentityvariablebygroupid(int group_id, const char* variable_name, const char* variable_value)
{
	quest_manager.CrossZoneSetEntityVariable(CZUpdateType_Group, group_id, variable_name, variable_value);
}

void LuaQuest__crosszonesetentityvariablebyraidid(int raid_id, const char* variable_name, const char* variable_value)
{
	quest_manager.CrossZoneSetEntityVariable(CZUpdateType_Raid, raid_id, variable_name, variable_value);
}

void LuaQuest__crosszonesetentityvariablebyguildid(int guild_id, const char* variable_name, const char* variable_value)
{
	quest_manager.CrossZoneSetEntityVariable(CZUpdateType_Guild, guild_id, variable_name, variable_value);
}

void LuaQuest__crosszonesetentityvariablebyexpeditionid(uint32 expedition_id, const char* variable_name, const char* variable_value)
{
	quest_manager.CrossZoneSetEntityVariable(CZUpdateType_Expedition, expedition_id, variable_name, variable_value);
}

void LuaQuest__crosszonesetentityvariablebyclientname(const char* client_name, const char* variable_name, const char* variable_value)
{
	int update_identifier = 0;
	quest_manager.CrossZoneSetEntityVariable(CZUpdateType_ClientName, update_identifier, variable_name, variable_value, client_name);
}

void LuaQuest__crosszonesetentityvariablebynpctypeid(int npc_id, const char* variable_name, const char* variable_value)
{
	quest_manager.CrossZoneSetEntityVariable(CZUpdateType_NPC, npc_id, variable_name, variable_value);
}

void LuaQuest__crosszonesignalclientbycharid(int character_id, int signal_id)
{
	quest_manager.CrossZoneSignal(CZUpdateType_Character, character_id, signal_id);
}

void LuaQuest__crosszonesignalclientbygroupid(int group_id, int signal_id)
{
	quest_manager.CrossZoneSignal(CZUpdateType_Group, group_id, signal_id);
}

void LuaQuest__crosszonesignalclientbyraidid(int raid_id, int signal_id)
{
	quest_manager.CrossZoneSignal(CZUpdateType_Raid, raid_id, signal_id);
}

void LuaQuest__crosszonesignalclientbyguildid(int guild_id, int signal_id)
{
	quest_manager.CrossZoneSignal(CZUpdateType_Guild, guild_id, signal_id);
}

void LuaQuest__crosszonesignalclientbyexpeditionid(uint32 expedition_id, int signal_id)
{
	quest_manager.CrossZoneSignal(CZUpdateType_Expedition, expedition_id, signal_id);
}

void LuaQuest__crosszonesignalclientbyname(const char* client_name, int signal_id)
{
	int update_identifier = 0;
	quest_manager.CrossZoneSignal(CZUpdateType_Expedition, update_identifier, signal_id, client_name);
}

void LuaQuest__crosszonesignalnpcbynpctypeid(uint32 npc_id, int signal_id)
{
	quest_manager.CrossZoneSignal(CZUpdateType_NPC, npc_id, signal_id);
}

void LuaQuest__crosszoneupdateactivitybycharid(int character_id, uint32 task_id, int activity_id)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Character, CZTaskUpdateSubtype_ActivityUpdate, character_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneupdateactivitybycharid(int character_id, uint32 task_id, int activity_id, int update_count)
{
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Character, CZTaskUpdateSubtype_ActivityUpdate, character_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneupdateactivitybygroupid(int group_id, uint32 task_id, int activity_id)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Group, CZTaskUpdateSubtype_ActivityUpdate, group_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneupdateactivitybygroupid(int group_id, uint32 task_id, int activity_id, int update_count)
{
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Group, CZTaskUpdateSubtype_ActivityUpdate, group_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneupdateactivitybyraidid(int raid_id, uint32 task_id, int activity_id)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Raid, CZTaskUpdateSubtype_ActivityUpdate, raid_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneupdateactivitybyraidid(int raid_id, uint32 task_id, int activity_id, int update_count)
{
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Raid, CZTaskUpdateSubtype_ActivityUpdate, raid_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneupdateactivitybyguildid(int guild_id, uint32 task_id, int activity_id)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Guild, CZTaskUpdateSubtype_ActivityUpdate, guild_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneupdateactivitybyguildid(int guild_id, uint32 task_id, int activity_id, int update_count)
{
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Guild, CZTaskUpdateSubtype_ActivityUpdate, guild_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneupdateactivitybyexpeditionid(uint32 expedition_id, uint32 task_id, int activity_id)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Expedition, CZTaskUpdateSubtype_ActivityUpdate, expedition_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneupdateactivitybyexpeditionid(uint32 expedition_id, uint32 task_id, int activity_id, int update_count)
{
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_Expedition, CZTaskUpdateSubtype_ActivityUpdate, expedition_id, task_id, activity_id, update_count, enforce_level_requirement);
}

void LuaQuest__crosszoneupdateactivitybyclientname(const char* client_name, uint32 task_id, int activity_id)
{
	int update_identifier = 0;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_ClientName, CZTaskUpdateSubtype_ActivityUpdate, update_identifier, task_id, activity_id, update_count, enforce_level_requirement, client_name);
}

void LuaQuest__crosszoneupdateactivitybyclientname(const char* client_name, uint32 task_id, int activity_id, int update_count)
{
	int update_identifier = 0;
	bool enforce_level_requirement = false;
	quest_manager.CrossZoneTaskUpdate(CZUpdateType_ClientName, CZTaskUpdateSubtype_ActivityUpdate, update_identifier, task_id, activity_id, update_count, enforce_level_requirement, client_name);
}

void LuaQuest__worldwideaddldonloss(uint32 theme_id)
{
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_AddLoss, theme_id);
}

void LuaQuest__worldwideaddldonloss(uint32 theme_id, uint8 min_status)
{
	int points = 1;
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_AddLoss, theme_id, points, min_status);
}

void LuaQuest__worldwideaddldonloss(uint32 theme_id, uint8 min_status, uint8 max_status)
{
	int points = 1;
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_AddLoss, theme_id, points, min_status, max_status);
}

void LuaQuest__worldwideaddldonpoints(uint32 theme_id)
{
	int points = 1;
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_AddPoints, theme_id, points);
}

void LuaQuest__worldwideaddldonpoints(uint32 theme_id, int points)
{
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_AddPoints, theme_id, points);
}

void LuaQuest__worldwideaddldonpoints(uint32 theme_id, int points, uint8 min_status)
{
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_AddPoints, theme_id, points, min_status);
}

void LuaQuest__worldwideaddldonpoints(uint32 theme_id, int points, uint8 min_status, uint8 max_status)
{
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_AddPoints, theme_id, points, min_status, max_status);
}

void LuaQuest__worldwideaddldonwin(uint32 theme_id)
{
	int points = 1;
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_AddWin, theme_id, points);
}

void LuaQuest__worldwideaddldonwin(uint32 theme_id, uint8 min_status)
{
	int points = 1;
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_AddWin, theme_id, points, min_status);
}

void LuaQuest__worldwideaddldonwin(uint32 theme_id, uint8 min_status, uint8 max_status)
{
	int points = 1;
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_AddWin, theme_id, points, min_status, max_status);
}

void LuaQuest__worldwideassigntask(uint32 task_id)
{
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_AssignTask, task_id);
}

void LuaQuest__worldwideassigntask(uint32 task_id, bool enforce_level_requirement)
{
	int task_subidentifier = -1;
	int update_count = 1;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_AssignTask, task_id, task_subidentifier, update_count, enforce_level_requirement);
}

void LuaQuest__worldwideassigntask(uint32 task_id, bool enforce_level_requirement, uint8 min_status)
{
	int task_subidentifier = -1;
	int update_count = 1;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_AssignTask, task_id, task_subidentifier, update_count, enforce_level_requirement, min_status);
}

void LuaQuest__worldwideassigntask(uint32 task_id, bool enforce_level_requirement, uint8 min_status, uint8 max_status)
{
	int task_subidentifier = -1;
	int update_count = 1;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_AssignTask, task_id, task_subidentifier, update_count, enforce_level_requirement, min_status, max_status);
}

void LuaQuest__worldwidecastspell(int32 spell_id)
{
	quest_manager.WorldWideSpell(WWSpellUpdateType_Cast, spell_id);
}

void LuaQuest__worldwidecastspell(int32 spell_id, uint8 min_status)
{
	quest_manager.WorldWideSpell(WWSpellUpdateType_Cast, spell_id, min_status);
}

void LuaQuest__worldwidecastspell(int32 spell_id, uint8 min_status, uint8 max_status)
{
	quest_manager.WorldWideSpell(WWSpellUpdateType_Cast, spell_id, min_status, max_status);
}

void LuaQuest__worldwidedialoguewindow(const char* message)
{
	quest_manager.WorldWideDialogueWindow(message);
}

void LuaQuest__worldwidedialoguewindow(const char* message, uint8 min_status)
{
	quest_manager.WorldWideDialogueWindow(message, min_status);
}

void LuaQuest__worldwidedialoguewindow(const char* message, uint8 min_status, uint8 max_status)
{
	quest_manager.WorldWideDialogueWindow(message, min_status, max_status);
}

void LuaQuest__worldwidedisabletask(uint32 task_id)
{
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_DisableTask, task_id);
}

void LuaQuest__worldwidedisabletask(uint32 task_id, uint8 min_status)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_DisableTask, task_id, task_subidentifier, update_count, enforce_level_requirement, min_status);
}

void LuaQuest__worldwidedisabletask(uint32 task_id, uint8 min_status, uint8 max_status)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_DisableTask, task_id, task_subidentifier, update_count, enforce_level_requirement, min_status, max_status);
}

void LuaQuest__worldwideenabletask(uint32 task_id)
{
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_EnableTask, task_id);
}

void LuaQuest__worldwideenabletask(uint32 task_id, uint8 min_status)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_EnableTask, task_id, task_subidentifier, update_count, enforce_level_requirement, min_status);
}

void LuaQuest__worldwideenabletask(uint32 task_id, uint8 min_status, uint8 max_status)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_EnableTask, task_id, task_subidentifier, update_count, enforce_level_requirement, min_status, max_status);
}

void LuaQuest__worldwidefailtask(uint32 task_id)
{
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_FailTask, task_id);
}

void LuaQuest__worldwidefailtask(uint32 task_id, uint8 min_status)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_FailTask, task_id, task_subidentifier, update_count, enforce_level_requirement, min_status);
}

void LuaQuest__worldwidefailtask(uint32 task_id, uint8 min_status, uint8 max_status)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_FailTask, task_id, task_subidentifier, update_count, enforce_level_requirement, min_status, max_status);
}

void LuaQuest__worldwidemarquee(uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, const char* message)
{
	quest_manager.WorldWideMarquee(type, priority, fade_in, fade_out, duration, message);
}

void LuaQuest__worldwidemarquee(uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, const char* message, uint8 min_status)
{
	quest_manager.WorldWideMarquee(type, priority, fade_in, fade_out, duration, message, min_status);
}

void LuaQuest__worldwidemarquee(uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, const char* message, uint8 min_status, uint8 max_status)
{
	quest_manager.WorldWideMarquee(type, priority, fade_in, fade_out, duration, message, min_status, max_status);
}

void LuaQuest__worldwidemessage(uint32 type, const char* message)
{
	quest_manager.WorldWideMessage(type, message);
}

void LuaQuest__worldwidemessage(uint32 type, const char* message, uint8 min_status)
{
	quest_manager.WorldWideMessage(type, message, min_status);
}

void LuaQuest__worldwidemessage(uint32 type, const char* message, uint8 min_status, uint8 max_status)
{
	quest_manager.WorldWideMessage(type, message, min_status, max_status);
}

void LuaQuest__worldwidemove(const char* zone_short_name)
{
	quest_manager.WorldWideMove(WWMoveUpdateType_MoveZone, zone_short_name);
}

void LuaQuest__worldwidemove(const char* zone_short_name, uint8 min_status)
{
	uint16 instance_id = 0;
	quest_manager.WorldWideMove(WWMoveUpdateType_MoveZone, zone_short_name, instance_id, min_status);
}

void LuaQuest__worldwidemove(const char* zone_short_name, uint8 min_status, uint8 max_status)
{
	uint16 instance_id = 0;
	quest_manager.WorldWideMove(WWMoveUpdateType_MoveZone, zone_short_name, instance_id, min_status, max_status);
}

void LuaQuest__worldwidemoveinstance(uint16 instance_id)
{
	const char* zone_short_name = "";
	quest_manager.WorldWideMove(WWMoveUpdateType_MoveZoneInstance, zone_short_name, instance_id);
}

void LuaQuest__worldwidemoveinstance(uint16 instance_id, uint8 min_status)
{
	const char* zone_short_name = "";
	quest_manager.WorldWideMove(WWMoveUpdateType_MoveZoneInstance, zone_short_name, instance_id, min_status);
}

void LuaQuest__worldwidemoveinstance(uint16 instance_id, uint8 min_status, uint8 max_status)
{
	const char* zone_short_name = "";
	quest_manager.WorldWideMove(WWMoveUpdateType_MoveZoneInstance, zone_short_name, instance_id, min_status, max_status);
}

void LuaQuest__worldwideremoveldonloss(uint32 theme_id)
{
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_RemoveLoss, theme_id);
}

void LuaQuest__worldwideremoveldonloss(uint32 theme_id, uint8 min_status)
{
	int points = 1;
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_RemoveLoss, theme_id, points, min_status);
}

void LuaQuest__worldwideremoveldonloss(uint32 theme_id, uint8 min_status, uint8 max_status)
{
	int points = 1;
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_RemoveLoss, theme_id, points, min_status, max_status);
}

void LuaQuest__worldwideremoveldonwin(uint32 theme_id)
{
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_RemoveWin, theme_id);
}

void LuaQuest__worldwideremoveldonwin(uint32 theme_id, uint8 min_status)
{
	int points = 1;
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_RemoveWin, theme_id, points, min_status);
}

void LuaQuest__worldwideremoveldonwin(uint32 theme_id, uint8 min_status, uint8 max_status)
{
	int points = 1;
	quest_manager.WorldWideLDoNUpdate(CZLDoNUpdateSubtype_RemoveWin, theme_id, points, min_status, max_status);
}

void LuaQuest__worldwideremovespell(int32 spell_id)
{
	quest_manager.WorldWideSpell(WWSpellUpdateType_Remove, spell_id);
}

void LuaQuest__worldwideremovespell(int32 spell_id, uint8 min_status)
{
	quest_manager.WorldWideSpell(WWSpellUpdateType_Remove, spell_id, min_status);
}

void LuaQuest__worldwideremovespell(int32 spell_id, uint8 min_status, uint8 max_status)
{
	quest_manager.WorldWideSpell(WWSpellUpdateType_Remove, spell_id, min_status, max_status);
}

void LuaQuest__worldwideremovetask(uint32 task_id)
{
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_RemoveTask, task_id);
}

void LuaQuest__worldwideremovetask(uint32 task_id, uint8 min_status)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_RemoveTask, task_id, task_subidentifier, update_count, enforce_level_requirement, min_status);
}

void LuaQuest__worldwideremovetask(uint32 task_id, uint8 min_status, uint8 max_status)
{
	int task_subidentifier = -1;
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_RemoveTask, task_id, task_subidentifier, update_count, enforce_level_requirement, min_status, max_status);
}

void LuaQuest__worldwideresetactivity(uint32 task_id, int activity_id)
{
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_ActivityReset, task_id);
}

void LuaQuest__worldwideresetactivity(uint32 task_id, int activity_id, uint8 min_status)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_ActivityReset, task_id, activity_id, update_count, enforce_level_requirement, min_status);
}

void LuaQuest__worldwideresetactivity(uint32 task_id, int activity_id, uint8 min_status, uint8 max_status)
{
	int update_count = 1;
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_ActivityReset, task_id, activity_id, update_count, enforce_level_requirement, min_status, max_status);
}

void LuaQuest__worldwidesetentityvariableclient(const char* variable_name, const char* variable_value)
{
	quest_manager.WorldWideSetEntityVariable(WWSetEntityVariableUpdateType_Character, variable_name, variable_value);
}

void LuaQuest__worldwidesetentityvariableclient(const char* variable_name, const char* variable_value, uint8 min_status)
{
	quest_manager.WorldWideSetEntityVariable(WWSetEntityVariableUpdateType_Character, variable_name, variable_value, min_status);
}

void LuaQuest__worldwidesetentityvariableclient(const char* variable_name, const char* variable_value, uint8 min_status, uint8 max_status)
{
	quest_manager.WorldWideSetEntityVariable(WWSetEntityVariableUpdateType_Character, variable_name, variable_value, min_status, max_status);
}

void LuaQuest__worldwidesetentityvariablenpc(const char* variable_name, const char* variable_value)
{
	quest_manager.WorldWideSetEntityVariable(WWSetEntityVariableUpdateType_NPC, variable_name, variable_value);
}

void LuaQuest__worldwidesignalnpc(int signal_id)
{
	quest_manager.WorldWideSignal(WWSignalUpdateType_NPC, signal_id);
}

void LuaQuest__worldwidesignalclient(int signal_id)
{
	quest_manager.WorldWideSignal(WWSignalUpdateType_Character, signal_id);
}

void LuaQuest__worldwidesignalclient(int signal_id, uint8 min_status)
{
	quest_manager.WorldWideSignal(WWSignalUpdateType_Character, signal_id, min_status);
}

void LuaQuest__worldwidesignalclient(int signal_id, uint8 min_status, uint8 max_status)
{
	quest_manager.WorldWideSignal(WWSignalUpdateType_Character, signal_id, min_status, max_status);
}

void LuaQuest__worldwideupdateactivity(uint32 task_id, int activity_id)
{
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_ActivityUpdate, task_id, activity_id);
}

void LuaQuest__worldwideupdateactivity(uint32 task_id, int activity_id, int update_count)
{
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_ActivityUpdate, task_id, activity_id, update_count);
}

void LuaQuest__worldwideupdateactivity(uint32 task_id, int activity_id, int update_count, uint8 min_status)
{
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_ActivityUpdate, task_id, activity_id, update_count, enforce_level_requirement, min_status);
}

void LuaQuest__worldwideupdateactivity(uint32 task_id, int activity_id, int update_count, uint8 min_status, uint8 max_status)
{
	bool enforce_level_requirement = false;
	quest_manager.WorldWideTaskUpdate(WWTaskUpdateType_ActivityUpdate, task_id, activity_id, update_count, enforce_level_requirement, min_status, max_status);
}

std::string LuaQuest__getldonthemename(uint32 theme_id)
{
	return quest_manager.getldonthemename(theme_id);
}

std::string LuaQuest__getfactionname(int faction_id)
{
	return quest_manager.getfactionname(faction_id);
}

std::string LuaQuest__getlanguagename(uint8 language_id)
{
	return quest_manager.getlanguagename(language_id);
}

std::string LuaQuest__getbodytypename(uint8 body_type_id)
{
	return quest_manager.getbodytypename(body_type_id);
}

std::string LuaQuest__getconsiderlevelname(uint8 consider_level)
{
	return quest_manager.getconsiderlevelname(consider_level);
}

std::string LuaQuest__getenvironmentaldamagename(uint8 damage_type)
{
	return quest_manager.getenvironmentaldamagename(damage_type);
}

bool LuaQuest__checknamefilter(std::string name)
{
	return database.CheckNameFilter(name);
}

void LuaQuest__discordsend(std::string webhook_name, std::string message)
{
	zone->SendDiscordMessage(webhook_name, message);
}

void LuaQuest__tracknpc(uint32 entity_id)
{
	quest_manager.TrackNPC(entity_id);
}

int LuaQuest__getrecipemadecount(uint32 recipe_id)
{
	return quest_manager.GetRecipeMadeCount(recipe_id);
}

std::string LuaQuest__getrecipename(uint32 recipe_id)
{
	return quest_manager.GetRecipeName(recipe_id);
}

bool LuaQuest__hasrecipelearned(uint32 recipe_id)
{
	return quest_manager.HasRecipeLearned(recipe_id);
}

bool LuaQuest__IsRaining()
{
	if (!zone) {
		return false;
	}

	return zone->IsRaining();
}

bool LuaQuest__IsSnowing()
{
	if (!zone) {
		return false;
	}

	return zone->IsSnowing();
}

std::string LuaQuest__getaaname(int aa_id)
{
	if (!zone) {
		return std::string();
	}

	return zone->GetAAName(aa_id);
}

std::string LuaQuest__popupbreak() {
	return DialogueWindow::Break();
}

std::string LuaQuest__popupbreak(uint32 break_count) {
	return DialogueWindow::Break(break_count);
}

std::string LuaQuest__popupcentermessage(std::string message) {
	return DialogueWindow::CenterMessage(message);
}

std::string LuaQuest__popupcolormessage(std::string color, std::string message) {
	return DialogueWindow::ColorMessage(color, message);
}

std::string LuaQuest__popupindent() {
	return DialogueWindow::Indent();
}

std::string LuaQuest__popupindent(uint32 indent_count) {
	return DialogueWindow::Indent(indent_count);
}

std::string LuaQuest__popuplink(std::string link) {
	return DialogueWindow::Link(link);
}

std::string LuaQuest__popuplink(std::string link, std::string message) {
	return DialogueWindow::Link(link, message);
}

std::string LuaQuest__popuptable(std::string message) {
	return DialogueWindow::Table(message);
}

std::string LuaQuest__popuptablecell() {
	return DialogueWindow::TableCell();
}

std::string LuaQuest__popuptablecell(std::string message) {
	return DialogueWindow::TableCell(message);
}

std::string LuaQuest__popuptablerow(std::string message) {
	return DialogueWindow::TableRow(message);
}

void LuaQuest__marquee(uint32 type, std::string message)
{
	quest_manager.marquee(type, message);
}

void LuaQuest__marquee(uint32 type, std::string message, uint32 duration)
{
	quest_manager.marquee(type, message, duration);
}

void LuaQuest__marquee(uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, std::string message)
{
	quest_manager.marquee(type, priority, fade_in, fade_out, duration, message);
}

void LuaQuest__zonemarquee(uint32 type, std::string message)
{
	if (!zone) {
		return;
	}

	entity_list.Marquee(type, message);
}

void LuaQuest__zonemarquee(uint32 type, std::string message, uint32 duration)
{
	if (!zone) {
		return;
	}

	entity_list.Marquee(type, message, duration);
}

void LuaQuest__zonemarquee(uint32 type, uint32 priority, uint32 fade_in, uint32 fade_out, uint32 duration, std::string message)
{
	if (!zone) {
		return;
	}

	entity_list.Marquee(type, priority, fade_in, fade_out, duration, message);
}

bool LuaQuest__ishotzone()
{
	if (!zone) {
		return false;
	}

	return zone->IsHotzone();
}

void LuaQuest__sethotzone(bool is_hotzone)
{
	if (!zone) {
		return;
	}

	zone->SetIsHotzone(is_hotzone);
}

void LuaQuest__set_proximity_range(float x_range, float y_range)
{
	quest_manager.set_proximity_range(x_range, y_range);
}

void LuaQuest__set_proximity_range(float x_range, float y_range, float z_range)
{
	quest_manager.set_proximity_range(x_range, y_range, z_range);
}

void LuaQuest__set_proximity_range(float x_range, float y_range, float z_range, bool enable_say)
{
	quest_manager.set_proximity_range(x_range, y_range, z_range, enable_say);
}

std::string LuaQuest__varlink(uint32 item_id)
{
	return quest_manager.varlink(item_id);
}

std::string LuaQuest__varlink(uint32 item_id, int16 charges)
{
	return quest_manager.varlink(item_id, charges);
}

std::string LuaQuest__varlink(uint32 item_id, int16 charges, uint32 aug1)
{
	return quest_manager.varlink(item_id, charges, aug1);
}

std::string LuaQuest__varlink(uint32 item_id, int16 charges, uint32 aug1, uint32 aug2)
{
	return quest_manager.varlink(item_id, charges, aug1, aug2);
}

std::string LuaQuest__varlink(uint32 item_id, int16 charges, uint32 aug1, uint32 aug2, uint32 aug3)
{
	return quest_manager.varlink(item_id, charges, aug1, aug2, aug3);
}

std::string LuaQuest__varlink(uint32 item_id, int16 charges, uint32 aug1, uint32 aug2, uint32 aug3, uint32 aug4)
{
	return quest_manager.varlink(item_id, charges, aug1, aug2, aug3, aug4);
}

std::string LuaQuest__varlink(uint32 item_id, int16 charges, uint32 aug1, uint32 aug2, uint32 aug3, uint32 aug4, uint32 aug5)
{
	return quest_manager.varlink(item_id, charges, aug1, aug2, aug3, aug4, aug5);
}

std::string LuaQuest__varlink(uint32 item_id, int16 charges, uint32 aug1, uint32 aug2, uint32 aug3, uint32 aug4, uint32 aug5, uint32 aug6)
{
	return quest_manager.varlink(item_id, charges, aug1, aug2, aug3, aug4, aug5, aug6);
}

std::string LuaQuest__varlink(uint32 item_id, int16 charges, uint32 aug1, uint32 aug2, uint32 aug3, uint32 aug4, uint32 aug5, uint32 aug6, bool attuned)
{
	return quest_manager.varlink(item_id, charges, aug1, aug2, aug3, aug4, aug5, aug6, attuned);
}

bool LuaQuest__do_augment_slots_match(uint32 item_one, uint32 item_two)
{
	return quest_manager.DoAugmentSlotsMatch(item_one, item_two);
}

int8 LuaQuest__GetRecipeComponentCount(uint32 recipe_id, uint32 item_id)
{
	return content_db.GetRecipeComponentCount(RecipeCountType::Component, recipe_id, item_id);
}

int8 LuaQuest__GetRecipeFailCount(uint32 recipe_id, uint32 item_id)
{
	return content_db.GetRecipeComponentCount(RecipeCountType::Fail, recipe_id, item_id);
}

int8 LuaQuest__GetRecipeSalvageCount(uint32 recipe_id, uint32 item_id)
{
	return content_db.GetRecipeComponentCount(RecipeCountType::Salvage, recipe_id, item_id);
}

int8 LuaQuest__GetRecipeSuccessCount(uint32 recipe_id, uint32 item_id)
{
	return content_db.GetRecipeComponentCount(RecipeCountType::Success, recipe_id, item_id);
}

void LuaQuest__send_player_handin_event()
{
	quest_manager.SendPlayerHandinEvent();
}

float LuaQuest__GetZoneSafeX(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneSafeCoordinates(zone_id).x;
}

float LuaQuest__GetZoneSafeX(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneSafeCoordinates(zone_id, version).x;
}

float LuaQuest__GetZoneSafeY(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneSafeCoordinates(zone_id).y;
}

float LuaQuest__GetZoneSafeY(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneSafeCoordinates(zone_id, version).y;
}

float LuaQuest__GetZoneSafeZ(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneSafeCoordinates(zone_id).z;
}

float LuaQuest__GetZoneSafeZ(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneSafeCoordinates(zone_id, version).z;
}

float LuaQuest__GetZoneSafeHeading(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneSafeCoordinates(zone_id).w;
}

float LuaQuest__GetZoneSafeHeading(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneSafeCoordinates(zone_id, version).w;
}

float LuaQuest__GetZoneGraveyardID(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneGraveyardID(zone_id);
}

float LuaQuest__GetZoneGraveyardID(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneGraveyardID(zone_id, version);
}

uint8 LuaQuest__GetZoneMinimumLevel(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneMinimumLevel(zone_id);
}

uint8 LuaQuest__GetZoneMinimumLevel(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneMinimumLevel(zone_id, version);
}

uint8 LuaQuest__GetZoneMaximumLevel(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneMaximumLevel(zone_id);
}

uint8 LuaQuest__GetZoneMaximumLevel(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneMaximumLevel(zone_id, version);
}

uint8 LuaQuest__GetZoneMinimumStatus(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneMinimumStatus(zone_id);
}

uint8 LuaQuest__GetZoneMinimumStatus(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneMinimumStatus(zone_id, version);
}

int LuaQuest__GetZoneTimeZone(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneTimeZone(zone_id);
}

int LuaQuest__GetZoneTimeZone(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneTimeZone(zone_id, version);
}

int LuaQuest__GetZoneMaximumPlayers(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneMaximumPlayers(zone_id);
}

int LuaQuest__GetZoneMaximumPlayers(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneMaximumPlayers(zone_id, version);
}

uint32 LuaQuest__GetZoneRuleSet(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneRuleSet(zone_id);
}

uint32 LuaQuest__GetZoneRuleSet(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneRuleSet(zone_id, version);
}

std::string LuaQuest__GetZoneNote(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneNote(zone_id);
}

std::string LuaQuest__GetZoneNote(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneNote(zone_id, version);
}

float LuaQuest__GetZoneUnderworld(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneUnderworld(zone_id);
}

float LuaQuest__GetZoneUnderworld(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneUnderworld(zone_id, version);
}

float LuaQuest__GetZoneMinimumClip(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneMinimumClip(zone_id);
}

float LuaQuest__GetZoneMinimumClip(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneMinimumClip(zone_id, version);
}

float LuaQuest__GetZoneMaximumClip(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneMaximumClip(zone_id);
}

float LuaQuest__GetZoneMaximumClip(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneMaximumClip(zone_id, version);
}

float LuaQuest__GetZoneFogMinimumClip(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneFogMinimumClip(zone_id);
}

float LuaQuest__GetZoneFogMinimumClip(uint32 zone_id, uint8 slot)
{
	return ZoneStore::Instance()->GetZoneFogMinimumClip(zone_id, slot);
}

float LuaQuest__GetZoneFogMinimumClip(uint32 zone_id, uint8 slot, int version)
{
	return ZoneStore::Instance()->GetZoneFogMinimumClip(zone_id, slot, version);
}

float LuaQuest__GetZoneFogMaximumClip(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneFogMaximumClip(zone_id);
}

float LuaQuest__GetZoneFogMaximumClip(uint32 zone_id, uint8 slot)
{
	return ZoneStore::Instance()->GetZoneFogMaximumClip(zone_id, slot);
}

float LuaQuest__GetZoneFogMaximumClip(uint32 zone_id, uint8 slot, int version)
{
	return ZoneStore::Instance()->GetZoneFogMaximumClip(zone_id, slot, version);
}

uint8 LuaQuest__GetZoneFogRed(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneFogRed(zone_id);
}

uint8 LuaQuest__GetZoneFogRed(uint32 zone_id, uint8 slot)
{
	return ZoneStore::Instance()->GetZoneFogRed(zone_id, slot);
}

uint8 LuaQuest__GetZoneFogRed(uint32 zone_id, uint8 slot, int version)
{
	return ZoneStore::Instance()->GetZoneFogRed(zone_id, slot, version);
}

uint8 LuaQuest__GetZoneFogGreen(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneFogGreen(zone_id);
}

uint8 LuaQuest__GetZoneFogGreen(uint32 zone_id, uint8 slot)
{
	return ZoneStore::Instance()->GetZoneFogGreen(zone_id, slot);
}

uint8 LuaQuest__GetZoneFogGreen(uint32 zone_id, uint8 slot, int version)
{
	return ZoneStore::Instance()->GetZoneFogGreen(zone_id, slot, version);
}

uint8 LuaQuest__GetZoneFogBlue(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneFogBlue(zone_id);
}

uint8 LuaQuest__GetZoneFogBlue(uint32 zone_id, uint8 slot)
{
	return ZoneStore::Instance()->GetZoneFogBlue(zone_id, slot);
}

uint8 LuaQuest__GetZoneFogBlue(uint32 zone_id, uint8 slot, int version)
{
	return ZoneStore::Instance()->GetZoneFogBlue(zone_id, slot, version);
}

uint8 LuaQuest__GetZoneSky(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneSky(zone_id);
}

uint8 LuaQuest__GetZoneSky(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneSky(zone_id, version);
}

uint8 LuaQuest__GetZoneZType(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneZType(zone_id);
}

uint8 LuaQuest__GetZoneZType(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneZType(zone_id, version);
}

float LuaQuest__GetZoneExperienceMultiplier(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneExperienceMultiplier(zone_id);
}

float LuaQuest__GetZoneExperienceMultiplier(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneExperienceMultiplier(zone_id, version);
}

float LuaQuest__GetZoneWalkSpeed(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneWalkSpeed(zone_id);
}

float LuaQuest__GetZoneWalkSpeed(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneWalkSpeed(zone_id, version);
}

uint8 LuaQuest__GetZoneTimeType(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneTimeType(zone_id);
}

uint8 LuaQuest__GetZoneTimeType(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneTimeType(zone_id, version);
}

float LuaQuest__GetZoneFogDensity(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneFogDensity(zone_id);
}

float LuaQuest__GetZoneFogDensity(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneFogDensity(zone_id, version);
}

std::string LuaQuest__GetZoneFlagNeeded(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneFlagNeeded(zone_id);
}

std::string LuaQuest__GetZoneFlagNeeded(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneFlagNeeded(zone_id, version);
}

int8 LuaQuest__GetZoneCanBind(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneCanBind(zone_id);
}

int8 LuaQuest__GetZoneCanBind(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneCanBind(zone_id, version);
}

int8 LuaQuest__GetZoneCanCombat(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneCanCombat(zone_id);
}

int8 LuaQuest__GetZoneCanCombat(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneCanCombat(zone_id, version);
}

int8 LuaQuest__GetZoneCanLevitate(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneCanLevitate(zone_id);
}

int8 LuaQuest__GetZoneCanLevitate(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneCanLevitate(zone_id, version);
}

int8 LuaQuest__GetZoneCastOutdoor(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneCastOutdoor(zone_id);
}

int8 LuaQuest__GetZoneCastOutdoor(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneCastOutdoor(zone_id, version);
}

uint8 LuaQuest__GetZoneHotzone(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneHotzone(zone_id);
}

uint8 LuaQuest__GetZoneHotzone(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneHotzone(zone_id, version);
}

uint8 LuaQuest__GetZoneInstanceType(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneInstanceType(zone_id);
}

uint8 LuaQuest__GetZoneInstanceType(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneInstanceType(zone_id, version);
}

uint64 LuaQuest__GetZoneShutdownDelay(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneShutdownDelay(zone_id);
}

uint64 LuaQuest__GetZoneShutdownDelay(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneShutdownDelay(zone_id, version);
}

int8 LuaQuest__GetZonePEQZone(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZonePEQZone(zone_id);
}

int8 LuaQuest__GetZonePEQZone(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZonePEQZone(zone_id, version);
}

int8 LuaQuest__GetZoneExpansion(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneExpansion(zone_id);
}

int8 LuaQuest__GetZoneExpansion(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneExpansion(zone_id, version);
}

int8 LuaQuest__GetZoneBypassExpansionCheck(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneBypassExpansionCheck(zone_id);
}

int8 LuaQuest__GetZoneBypassExpansionCheck(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneBypassExpansionCheck(zone_id, version);
}

uint8 LuaQuest__GetZoneSuspendBuffs(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneSuspendBuffs(zone_id);
}

uint8 LuaQuest__GetZoneSuspendBuffs(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneSuspendBuffs(zone_id, version);
}

int LuaQuest__GetZoneRainChance(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneRainChance(zone_id);
}

int LuaQuest__GetZoneRainChance(uint32 zone_id, uint8 slot)
{
	return ZoneStore::Instance()->GetZoneRainChance(zone_id, slot);
}

int LuaQuest__GetZoneRainChance(uint32 zone_id, uint8 slot, int version)
{
	return ZoneStore::Instance()->GetZoneRainChance(zone_id, slot, version);
}

int LuaQuest__GetZoneRainDuration(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneRainDuration(zone_id);
}

int LuaQuest__GetZoneRainDuration(uint32 zone_id, uint8 slot)
{
	return ZoneStore::Instance()->GetZoneRainDuration(zone_id, slot);
}

int LuaQuest__GetZoneRainDuration(uint32 zone_id, uint8 slot, int version)
{
	return ZoneStore::Instance()->GetZoneRainDuration(zone_id, slot, version);
}

int LuaQuest__GetZoneSnowChance(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneSnowChance(zone_id);
}

int LuaQuest__GetZoneSnowChance(uint32 zone_id, uint8 slot)
{
	return ZoneStore::Instance()->GetZoneSnowChance(zone_id, slot);
}

int LuaQuest__GetZoneSnowChance(uint32 zone_id, uint8 slot, int version)
{
	return ZoneStore::Instance()->GetZoneSnowChance(zone_id, slot, version);
}

int LuaQuest__GetZoneSnowDuration(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneSnowDuration(zone_id);
}

int LuaQuest__GetZoneSnowDuration(uint32 zone_id, uint8 slot)
{
	return ZoneStore::Instance()->GetZoneSnowDuration(zone_id, slot);
}

int LuaQuest__GetZoneSnowDuration(uint32 zone_id, uint8 slot, int version)
{
	return ZoneStore::Instance()->GetZoneSnowDuration(zone_id, slot, version);
}

float LuaQuest__GetZoneGravity(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneGravity(zone_id);
}

float LuaQuest__GetZoneGravity(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneGravity(zone_id, version);
}

int LuaQuest__GetZoneType(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneType(zone_id);
}

int LuaQuest__GetZoneType(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneType(zone_id, version);
}

int8 LuaQuest__GetZoneSkyLock(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneSkyLock(zone_id);
}

int8 LuaQuest__GetZoneSkyLock(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneSkyLock(zone_id, version);
}

int LuaQuest__GetZoneFastRegenHP(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneFastRegenHP(zone_id);
}

int LuaQuest__GetZoneFastRegenHP(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneFastRegenHP(zone_id, version);
}

int LuaQuest__GetZoneFastRegenMana(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneFastRegenMana(zone_id);
}

int LuaQuest__GetZoneFastRegenMana(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneFastRegenMana(zone_id, version);
}

int LuaQuest__GetZoneFastRegenEndurance(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneFastRegenEndurance(zone_id);
}

int LuaQuest__GetZoneFastRegenEndurance(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneFastRegenEndurance(zone_id, version);
}

int LuaQuest__GetZoneNPCMaximumAggroDistance(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneNPCMaximumAggroDistance(zone_id);
}

int LuaQuest__GetZoneNPCMaximumAggroDistance(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneNPCMaximumAggroDistance(zone_id, version);
}

int8 LuaQuest__GetZoneMinimumExpansion(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneMinimumExpansion(zone_id);
}

int8 LuaQuest__GetZoneMinimumExpansion(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneMinimumExpansion(zone_id, version);
}

int8 LuaQuest__GetZoneMaximumExpansion(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneMaximumExpansion(zone_id);
}

int8 LuaQuest__GetZoneMaximumExpansion(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneMaximumExpansion(zone_id, version);
}

std::string LuaQuest__GetZoneContentFlags(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneContentFlags(zone_id);
}

std::string LuaQuest__GetZoneContentFlags(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneContentFlags(zone_id, version);
}

std::string LuaQuest__GetZoneContentFlagsDisabled(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneContentFlagsDisabled(zone_id);
}

std::string LuaQuest__GetZoneContentFlagsDisabled(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneContentFlagsDisabled(zone_id, version);
}

int LuaQuest__GetZoneUnderworldTeleportIndex(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneUnderworldTeleportIndex(zone_id);
}

int LuaQuest__GetZoneUnderworldTeleportIndex(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneUnderworldTeleportIndex(zone_id, version);
}

int LuaQuest__GetZoneLavaDamage(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneLavaDamage(zone_id);
}

int LuaQuest__GetZoneLavaDamage(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneLavaDamage(zone_id, version);
}

int LuaQuest__GetZoneMinimumLavaDamage(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneMinimumLavaDamage(zone_id);
}

int LuaQuest__GetZoneMinimumLavaDamage(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneMinimumLavaDamage(zone_id, version);
}

uint8 LuaQuest__GetZoneIdleWhenEmpty(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneIdleWhenEmpty(zone_id);
}

uint8 LuaQuest__GetZoneIdleWhenEmpty(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneIdleWhenEmpty(zone_id, version);
}

uint32 LuaQuest__GetZoneSecondsBeforeIdle(uint32 zone_id)
{
	return ZoneStore::Instance()->GetZoneSecondsBeforeIdle(zone_id);
}

uint32 LuaQuest__GetZoneSecondsBeforeIdle(uint32 zone_id, int version)
{
	return ZoneStore::Instance()->GetZoneSecondsBeforeIdle(zone_id, version);
}

void LuaQuest__send_channel_message(uint8 channel_number, uint32 guild_id, uint8 language_id, uint8 language_skill, const char* message)
{
	quest_manager.SendChannelMessage(channel_number, guild_id, language_id, language_skill, message);
}

uint8 LuaQuest__GetBotClassByID(uint32 bot_id)
{
	return database.botdb.GetBotClassByID(bot_id);
}

uint8 LuaQuest__GetBotGenderByID(uint32 bot_id)
{
	return database.botdb.GetBotGenderByID(bot_id);
}

uint8 LuaQuest__GetBotLevelByID(uint32 bot_id)
{
	return database.botdb.GetBotLevelByID(bot_id);
}

std::string LuaQuest__GetBotNameByID(uint32 bot_id)
{
	return database.botdb.GetBotNameByID(bot_id);
}

uint16 LuaQuest__GetBotRaceByID(uint32 bot_id)
{
	return database.botdb.GetBotRaceByID(bot_id);
}

std::string LuaQuest__silent_saylink(std::string text)
{
	return Saylink::Silent(text);
}

std::string LuaQuest__silent_saylink(std::string text, std::string link_name)
{
	return Saylink::Silent(text, link_name);
}

uint16 LuaQuest__get_class_bitmask(uint8 class_id)
{
	return GetPlayerClassBit(class_id);
}

uint32 LuaQuest__get_deity_bitmask(uint32 deity_id)
{
	return Deity::GetBitmask(deity_id);
}

uint16 LuaQuest__get_race_bitmask(uint16 race_id)
{
	return GetPlayerRaceBit(race_id);
}

std::string LuaQuest__GetAutoLoginCharacterNameByAccountID(uint32 account_id)
{
	return quest_manager.GetAutoLoginCharacterNameByAccountID(account_id);
}

bool LuaQuest__SetAutoLoginCharacterNameByAccountID(uint32 account_id, std::string character_name)
{
	return quest_manager.SetAutoLoginCharacterNameByAccountID(account_id, character_name);
}

uint32 LuaQuest__GetZoneIDByLongName(std::string zone_long_name)
{
	return ZoneStore::Instance()->GetZoneIDByLongName(zone_long_name);
}

std::string LuaQuest__GetZoneShortNameByLongName(std::string zone_long_name)
{
	return ZoneStore::Instance()->GetZoneShortNameByLongName(zone_long_name);
}

void LuaQuest__SpawnCircle(uint32 npc_id, float x, float y, float z, float heading, float radius, uint32 points)
{
	quest_manager.SpawnCircle(npc_id, glm::vec4(x, y, z, heading), radius, points);
}

void LuaQuest__SpawnGrid(uint32 npc_id, float x, float y, float z, float heading, float spacing, uint32 spawn_count)
{
	quest_manager.SpawnGrid(npc_id, glm::vec4(x, y, z, heading), spacing, spawn_count);
}

std::string LuaQuest__get_pet_command_name(uint8 pet_command)
{
	return PetCommand::GetName(pet_command);
}

std::string LuaQuest__get_pet_type_name(uint8 pet_type)
{
	return PetType::GetName(pet_type);
}

} // namespace

luabind::scope lua_register_quest_api()
{
	return luabind::namespace_("quest")
	[
		luabind::def("botquest", &LuaQuest__botquest),
		luabind::def("spawnbotcount", (int(*)())&LuaQuest__spawnbotcount),
		luabind::def("spawnbotcount", (int(*)(uint8))&LuaQuest__spawnbotcount),
		luabind::def("createbotcount", (int(*)())&LuaQuest__createbotcount),
		luabind::def("createbotcount", (int(*)(uint8))&LuaQuest__createbotcount),
		luabind::def("createBot", &LuaQuest__createBot),
		luabind::def("CalculateCorruptionCounters", &LuaQuest__CalculateCorruptionCounters),
		luabind::def("CalculateCounters", &LuaQuest__CalculateCounters),
		luabind::def("CalculateCurseCounters", &LuaQuest__CalculateCurseCounters),
		luabind::def("CalculateDiseaseCounters", &LuaQuest__CalculateDiseaseCounters),
		luabind::def("CalculatePoisonCounters", &LuaQuest__CalculatePoisonCounters),
		luabind::def("AssignGroupToInstance", &LuaQuest__AssignGroupToInstance),
		luabind::def("AssignRaidToInstance", &LuaQuest__AssignRaidToInstance),
		luabind::def("AssignToInstance", &LuaQuest__AssignToInstance),
		luabind::def("AssignToInstanceByCharID", &LuaQuest__AssignToInstanceByCharID),
		luabind::def("CreateInstance", &LuaQuest__CreateInstance),
		luabind::def("DestroyInstance", &LuaQuest__DestroyInstance),
		luabind::def("UpdateInstanceTimer", &LuaQuest__UpdateInstanceTimer),
		luabind::def("GetInstanceTimer", &LuaQuest__GetInstanceTimer),
		luabind::def("GetInstanceTimerByID", &LuaQuest__GetInstanceTimerByID),
		luabind::def("FlagInstanceByGroupLeader", &LuaQuest__FlagInstanceByGroupLeader),
		luabind::def("FlagInstanceByRaidLeader", &LuaQuest__FlagInstanceByRaidLeader),
		luabind::def("FlyMode", &LuaQuest__FlyMode),
		luabind::def("GetAutoLoginCharacterNameByAccountID", &LuaQuest__GetAutoLoginCharacterNameByAccountID),
		luabind::def("GetBotClassByID", &LuaQuest__GetBotClassByID),
		luabind::def("GetBotGenderByID", &LuaQuest__GetBotGenderByID),
		luabind::def("GetBotLevelByID", &LuaQuest__GetBotLevelByID),
		luabind::def("GetBotNameByID", &LuaQuest__GetBotNameByID),
		luabind::def("GetBotRaceByID", &LuaQuest__GetBotRaceByID),
		luabind::def("GetCharactersInInstance", &LuaQuest__GetCharactersInInstance),
		luabind::def("GetInstanceID", &LuaQuest__GetInstanceID),
		luabind::def("GetInstanceIDByCharID", &LuaQuest__GetInstanceIDByCharID),
		luabind::def("GetInstanceVersionByID", &LuaQuest__GetInstanceVersionByID),
		luabind::def("GetInstanceZoneIDByID", &LuaQuest__GetInstanceZoneIDByID),
		luabind::def("GetSpellPartialMagicRuneReduction", &LuaQuest__GetSpellPartialMagicRuneReduction),
		luabind::def("GetSpellPartialMagicRuneAmount", &LuaQuest__GetSpellPartialMagicRuneAmount),
		luabind::def("GetSpellPartialMeleeRuneReduction", &LuaQuest__GetSpellPartialMeleeRuneReduction),
		luabind::def("GetSpellPartialMeleeRuneAmount", &LuaQuest__GetSpellPartialMeleeRuneAmount),
		luabind::def("GetSpellProcLimitTimer", &LuaQuest__GetSpellProcLimitTimer),
		luabind::def("GetSpellResurrectionSicknessCheck", &LuaQuest__GetSpellResurrectionSicknessCheck),
		luabind::def("GetSpellEffectDescriptionNumber", &LuaQuest__GetSpellEffectDescriptionNumber),
		luabind::def("GetSpellEffectIndex", &LuaQuest__GetSpellEffectIndex),
		luabind::def("GetSpellFuriousBash", &LuaQuest__GetSpellFuriousBash),
		luabind::def("GetSpellMinimumLevel", &LuaQuest__GetSpellMinimumLevel),
		luabind::def("GetSpellNimbusEffect", &LuaQuest__GetSpellNimbusEffect),
		luabind::def("GetSpellResistType", &LuaQuest__GetSpellResistType),
		luabind::def("GetSpellTargetType", &LuaQuest__GetSpellTargetType),
		luabind::def("GetSpellTriggerSpellID", &LuaQuest__GetSpellTriggerSpellID),
		luabind::def("GetSpellViralMaximumSpreadTime", &LuaQuest__GetSpellViralMaximumSpreadTime),
		luabind::def("GetSpellViralMinimumSpreadTime", &LuaQuest__GetSpellViralMinimumSpreadTime),
		luabind::def("GetSpellViralSpreadRange", &LuaQuest__GetSpellViralSpreadRange),
		luabind::def("GetTimeSeconds", &LuaQuest__GetTimeSeconds),
		luabind::def("GetZoneBypassExpansionCheck", (int8(*)(uint32))&LuaQuest__GetZoneBypassExpansionCheck),
		luabind::def("GetZoneBypassExpansionCheck", (int8(*)(uint32, int))&LuaQuest__GetZoneBypassExpansionCheck),
		luabind::def("GetZoneCanBind", (int8(*)(uint32))&LuaQuest__GetZoneCanBind),
		luabind::def("GetZoneCanBind", (int8(*)(uint32, int))&LuaQuest__GetZoneCanBind),
		luabind::def("GetZoneCanCombat", (int8(*)(uint32))&LuaQuest__GetZoneCanCombat),
		luabind::def("GetZoneCanCombat", (int8(*)(uint32, int))&LuaQuest__GetZoneCanCombat),
		luabind::def("GetZoneCanLevitate", (int8(*)(uint32))&LuaQuest__GetZoneCanLevitate),
		luabind::def("GetZoneCanLevitate", (int8(*)(uint32, int))&LuaQuest__GetZoneCanLevitate),
		luabind::def("GetZoneCastOutdoor", (int8(*)(uint32))&LuaQuest__GetZoneCastOutdoor),
		luabind::def("GetZoneCastOutdoor", (int8(*)(uint32, int))&LuaQuest__GetZoneCastOutdoor),
		luabind::def("GetZoneContentFlags", (std::string(*)(uint32))&LuaQuest__GetZoneContentFlags),
		luabind::def("GetZoneContentFlags", (std::string(*)(uint32, int))&LuaQuest__GetZoneContentFlags),
		luabind::def("GetZoneContentFlagsDisabled", (std::string(*)(uint32))&LuaQuest__GetZoneContentFlagsDisabled),
		luabind::def("GetZoneContentFlagsDisabled", (std::string(*)(uint32, int))&LuaQuest__GetZoneContentFlagsDisabled),
		luabind::def("GetZoneGraveyardID", (float(*)(uint32))&LuaQuest__GetZoneGraveyardID),
		luabind::def("GetZoneGraveyardID", (float(*)(uint32, int))&LuaQuest__GetZoneGraveyardID),
		luabind::def("GetZoneHotzone", (uint8(*)(uint32))&LuaQuest__GetZoneHotzone),
		luabind::def("GetZoneHotzone", (uint8(*)(uint32, int))&LuaQuest__GetZoneHotzone),
		luabind::def("GetZoneIdleWhenEmpty", (uint8(*)(uint32))&LuaQuest__GetZoneIdleWhenEmpty),
		luabind::def("GetZoneIdleWhenEmpty", (uint8(*)(uint32, int))&LuaQuest__GetZoneIdleWhenEmpty),
		luabind::def("GetZoneInstanceType", (uint8(*)(uint32))&LuaQuest__GetZoneInstanceType),
		luabind::def("GetZoneInstanceType", (uint8(*)(uint32, int))&LuaQuest__GetZoneInstanceType),
		luabind::def("GetZoneID", &LuaQuest__GetZoneID),
		luabind::def("GetZoneIDByLongName", (uint32(*)(std::string))&LuaQuest__GetZoneIDByLongName),
		luabind::def("GetZoneExpansion", (int8(*)(uint32))&LuaQuest__GetZoneExpansion),
		luabind::def("GetZoneExpansion", (int8(*)(uint32, int))&LuaQuest__GetZoneExpansion),
		luabind::def("GetZoneExperienceMultiplier", (float(*)(uint32))&LuaQuest__GetZoneExperienceMultiplier),
		luabind::def("GetZoneExperienceMultiplier", (float(*)(uint32, int))&LuaQuest__GetZoneExperienceMultiplier),
		luabind::def("GetZoneFastRegenHP", (int(*)(uint32))&LuaQuest__GetZoneFastRegenHP),
		luabind::def("GetZoneFastRegenHP", (int(*)(uint32, int))&LuaQuest__GetZoneFastRegenHP),
		luabind::def("GetZoneFastRegenMana", (int(*)(uint32))&LuaQuest__GetZoneFastRegenMana),
		luabind::def("GetZoneFastRegenMana", (int(*)(uint32, int))&LuaQuest__GetZoneFastRegenMana),
		luabind::def("GetZoneFastRegenEndurance", (int(*)(uint32))&LuaQuest__GetZoneFastRegenEndurance),
		luabind::def("GetZoneFastRegenEndurance", (int(*)(uint32, int))&LuaQuest__GetZoneFastRegenEndurance),
		luabind::def("GetZoneFlagNeeded", (std::string(*)(uint32))&LuaQuest__GetZoneFlagNeeded),
		luabind::def("GetZoneFlagNeeded", (std::string(*)(uint32, int))&LuaQuest__GetZoneFlagNeeded),
		luabind::def("GetZoneFogMaximumClip", (float(*)(uint32))&LuaQuest__GetZoneFogMaximumClip),
		luabind::def("GetZoneFogMaximumClip", (float(*)(uint32, uint8))&LuaQuest__GetZoneFogMaximumClip),
		luabind::def("GetZoneFogMaximumClip", (float(*)(uint32, uint8, int))&LuaQuest__GetZoneFogMaximumClip),
		luabind::def("GetZoneFogMinimumClip", (float(*)(uint32))&LuaQuest__GetZoneFogMinimumClip),
		luabind::def("GetZoneFogMinimumClip", (float(*)(uint32, uint8))&LuaQuest__GetZoneFogMinimumClip),
		luabind::def("GetZoneFogMinimumClip", (float(*)(uint32, uint8, int))&LuaQuest__GetZoneFogMinimumClip),
		luabind::def("GetZoneFogBlue", (uint8(*)(uint32))&LuaQuest__GetZoneFogBlue),
		luabind::def("GetZoneFogBlue", (uint8(*)(uint32, uint8))&LuaQuest__GetZoneFogBlue),
		luabind::def("GetZoneFogBlue", (uint8(*)(uint32, uint8, int))&LuaQuest__GetZoneFogBlue),
		luabind::def("GetZoneFogDensity", (float(*)(uint32))&LuaQuest__GetZoneFogDensity),
		luabind::def("GetZoneFogDensity", (float(*)(uint32, int))&LuaQuest__GetZoneFogDensity),
		luabind::def("GetZoneFogGreen", (uint8(*)(uint32))&LuaQuest__GetZoneFogGreen),
		luabind::def("GetZoneFogGreen", (uint8(*)(uint32, uint8))&LuaQuest__GetZoneFogGreen),
		luabind::def("GetZoneFogGreen", (uint8(*)(uint32, uint8, int))&LuaQuest__GetZoneFogGreen),
		luabind::def("GetZoneFogRed", (uint8(*)(uint32))&LuaQuest__GetZoneFogRed),
		luabind::def("GetZoneFogRed", (uint8(*)(uint32, uint8))&LuaQuest__GetZoneFogRed),
		luabind::def("GetZoneFogRed", (uint8(*)(uint32, uint8, int))&LuaQuest__GetZoneFogRed),
		luabind::def("GetZoneGravity", (float(*)(uint32))&LuaQuest__GetZoneGravity),
		luabind::def("GetZoneGravity", (float(*)(uint32, int))&LuaQuest__GetZoneGravity),
		luabind::def("GetZoneMaximumClip", (float(*)(uint32))&LuaQuest__GetZoneMaximumClip),
		luabind::def("GetZoneMaximumClip", (float(*)(uint32, int))&LuaQuest__GetZoneMaximumClip),
		luabind::def("GetZoneMaximumExpansion", (int8(*)(uint32))&LuaQuest__GetZoneMaximumExpansion),
		luabind::def("GetZoneMaximumExpansion", (int8(*)(uint32, int))&LuaQuest__GetZoneMaximumExpansion),
		luabind::def("GetZoneMaximumLevel", (uint8(*)(uint32))&LuaQuest__GetZoneMaximumLevel),
		luabind::def("GetZoneMaximumLevel", (uint8(*)(uint32, int))&LuaQuest__GetZoneMaximumLevel),
		luabind::def("GetZoneMaximumPlayers", (int(*)(uint32))&LuaQuest__GetZoneMaximumPlayers),
		luabind::def("GetZoneMaximumPlayers", (int(*)(uint32, int))&LuaQuest__GetZoneMaximumPlayers),
		luabind::def("GetZoneMinimumClip", (float(*)(uint32))&LuaQuest__GetZoneMinimumClip),
		luabind::def("GetZoneMinimumClip", (float(*)(uint32, int))&LuaQuest__GetZoneMinimumClip),
		luabind::def("GetZoneMinimumExpansion", (int8(*)(uint32))&LuaQuest__GetZoneMinimumExpansion),
		luabind::def("GetZoneMinimumExpansion", (int8(*)(uint32, int))&LuaQuest__GetZoneMinimumExpansion),
		luabind::def("GetZoneMinimumLavaDamage", (int(*)(uint32))&LuaQuest__GetZoneMinimumLavaDamage),
		luabind::def("GetZoneMinimumLavaDamage", (int(*)(uint32, int))&LuaQuest__GetZoneMinimumLavaDamage),
		luabind::def("GetZoneMinimumLevel", (uint8(*)(uint32))&LuaQuest__GetZoneMinimumLevel),
		luabind::def("GetZoneMinimumLevel", (uint8(*)(uint32, int))&LuaQuest__GetZoneMinimumLevel),
		luabind::def("GetZoneMinimumStatus", (uint8(*)(uint32))&LuaQuest__GetZoneMinimumStatus),
		luabind::def("GetZoneMinimumStatus", (uint8(*)(uint32, int))&LuaQuest__GetZoneMinimumStatus),
		luabind::def("GetZoneNote", (std::string(*)(uint32))&LuaQuest__GetZoneNote),
		luabind::def("GetZoneNote", (std::string(*)(uint32, int))&LuaQuest__GetZoneNote),
		luabind::def("GetZoneNPCMaximumAggroDistance", (int(*)(uint32))&LuaQuest__GetZoneNPCMaximumAggroDistance),
		luabind::def("GetZoneNPCMaximumAggroDistance", (int(*)(uint32, int))&LuaQuest__GetZoneNPCMaximumAggroDistance),
		luabind::def("GetZoneLavaDamage", (int(*)(uint32))&LuaQuest__GetZoneLavaDamage),
		luabind::def("GetZoneLavaDamage", (int(*)(uint32, int))&LuaQuest__GetZoneLavaDamage),
		luabind::def("GetZoneLongName", &LuaQuest__GetZoneLongName),
		luabind::def("GetZoneLongNameByID", &LuaQuest__GetZoneLongNameByID),
		luabind::def("GetZonePEQZone", (int8(*)(uint32))&LuaQuest__GetZonePEQZone),
		luabind::def("GetZonePEQZone", (int8(*)(uint32, int))&LuaQuest__GetZonePEQZone),
		luabind::def("GetZoneRainChance", (int(*)(uint32))&LuaQuest__GetZoneRainChance),
		luabind::def("GetZoneRainChance", (int(*)(uint32, uint8))&LuaQuest__GetZoneRainChance),
		luabind::def("GetZoneRainChance", (int(*)(uint32, uint8, int))&LuaQuest__GetZoneRainChance),
		luabind::def("GetZoneRainDuration", (int(*)(uint32))&LuaQuest__GetZoneRainDuration),
		luabind::def("GetZoneRainDuration", (int(*)(uint32, uint8))&LuaQuest__GetZoneRainDuration),
		luabind::def("GetZoneRainDuration", (int(*)(uint32, uint8, int))&LuaQuest__GetZoneRainDuration),
		luabind::def("GetZoneRuleSet", (uint32(*)(uint32))&LuaQuest__GetZoneRuleSet),
		luabind::def("GetZoneRuleSet", (uint32(*)(uint32, int))&LuaQuest__GetZoneRuleSet),
		luabind::def("GetZoneSafeHeading", (float(*)(uint32))&LuaQuest__GetZoneSafeHeading),
		luabind::def("GetZoneSafeHeading", (float(*)(uint32, int))&LuaQuest__GetZoneSafeHeading),
		luabind::def("GetZoneSafeX", (float(*)(uint32))&LuaQuest__GetZoneSafeX),
		luabind::def("GetZoneSafeX", (float(*)(uint32, int))&LuaQuest__GetZoneSafeX),
		luabind::def("GetZoneSafeY", (float(*)(uint32))&LuaQuest__GetZoneSafeY),
		luabind::def("GetZoneSafeY", (float(*)(uint32, int))&LuaQuest__GetZoneSafeY),
		luabind::def("GetZoneSafeZ", (float(*)(uint32))&LuaQuest__GetZoneSafeZ),
		luabind::def("GetZoneSafeZ", (float(*)(uint32, int))&LuaQuest__GetZoneSafeZ),
		luabind::def("GetZoneSecondsBeforeIdle", (uint32(*)(uint32))&LuaQuest__GetZoneSecondsBeforeIdle),
		luabind::def("GetZoneSecondsBeforeIdle", (uint32(*)(uint32, int))&LuaQuest__GetZoneSecondsBeforeIdle),
		luabind::def("GetZoneShortName", (std::string(*)(uint32))&LuaQuest__GetZoneShortName),
		luabind::def("GetZoneShortNameByLongName", (std::string(*)(std::string))&LuaQuest__GetZoneShortNameByLongName),
		luabind::def("GetZoneShutdownDelay", (uint64(*)(uint32))&LuaQuest__GetZoneShutdownDelay),
		luabind::def("GetZoneShutdownDelay", (uint64(*)(uint32, int))&LuaQuest__GetZoneShutdownDelay),
		luabind::def("GetZoneSky", (uint8(*)(uint32))&LuaQuest__GetZoneSky),
		luabind::def("GetZoneSky", (uint8(*)(uint32, int))&LuaQuest__GetZoneSky),
		luabind::def("GetZoneSkyLock", (int8(*)(uint32))&LuaQuest__GetZoneSkyLock),
		luabind::def("GetZoneSkyLock", (int8(*)(uint32, int))&LuaQuest__GetZoneSkyLock),
		luabind::def("GetZoneSnowChance", (int(*)(uint32))&LuaQuest__GetZoneSnowChance),
		luabind::def("GetZoneSnowChance", (int(*)(uint32, uint8))&LuaQuest__GetZoneSnowChance),
		luabind::def("GetZoneSnowChance", (int(*)(uint32, uint8, int))&LuaQuest__GetZoneSnowChance),
		luabind::def("GetZoneSnowDuration", (int(*)(uint32))&LuaQuest__GetZoneSnowDuration),
		luabind::def("GetZoneSnowDuration", (int(*)(uint32, uint8))&LuaQuest__GetZoneSnowDuration),
		luabind::def("GetZoneSnowDuration", (int(*)(uint32, uint8, int))&LuaQuest__GetZoneSnowDuration),
		luabind::def("GetZoneSuspendBuffs", (uint8(*)(uint32))&LuaQuest__GetZoneSuspendBuffs),
		luabind::def("GetZoneSuspendBuffs", (uint8(*)(uint32, int))&LuaQuest__GetZoneSuspendBuffs),
		luabind::def("GetZoneZType", (uint8(*)(uint32))&LuaQuest__GetZoneZType),
		luabind::def("GetZoneZType", (uint8(*)(uint32, int))&LuaQuest__GetZoneZType),
		luabind::def("GetZoneTimeType", (uint8(*)(uint32))&LuaQuest__GetZoneTimeType),
		luabind::def("GetZoneTimeType", (uint8(*)(uint32, int))&LuaQuest__GetZoneTimeType),
		luabind::def("GetZoneTimeZone", (int(*)(uint32))&LuaQuest__GetZoneTimeZone),
		luabind::def("GetZoneTimeZone", (int(*)(uint32, int))&LuaQuest__GetZoneTimeZone),
		luabind::def("GetZoneType", (int(*)(uint32))&LuaQuest__GetZoneType),
		luabind::def("GetZoneType", (int(*)(uint32, int))&LuaQuest__GetZoneType),
		luabind::def("GetZoneUnderworld", (float(*)(uint32))&LuaQuest__GetZoneUnderworld),
		luabind::def("GetZoneUnderworld", (float(*)(uint32, int))&LuaQuest__GetZoneUnderworld),
		luabind::def("GetZoneUnderworldTeleportIndex", (int(*)(uint32))&LuaQuest__GetZoneUnderworldTeleportIndex),
		luabind::def("GetZoneUnderworldTeleportIndex", (int(*)(uint32, int))&LuaQuest__GetZoneUnderworldTeleportIndex),
		luabind::def("GetZoneWalkSpeed", (float(*)(uint32))&LuaQuest__GetZoneWalkSpeed),
		luabind::def("GetZoneWalkSpeed", (float(*)(uint32, int))&LuaQuest__GetZoneWalkSpeed),
		luabind::def("IsAEDurationSpell", &LuaQuest__IsAEDurationSpell),
		luabind::def("IsAENukeSpell", &LuaQuest__IsAENukeSpell),
		luabind::def("IsAERainNukeSpell", &LuaQuest__IsAERainNukeSpell),
		luabind::def("IsAllianceSpell", &LuaQuest__IsAllianceSpell),
		luabind::def("IsBardOnlyStackEffect", &LuaQuest__IsBardOnlyStackEffect),
		luabind::def("IsBardSong", &LuaQuest__IsBardSong),
		luabind::def("IsBeneficialSpell", &LuaQuest__IsBeneficialSpell),
		luabind::def("IsBlankSpellEffect", &LuaQuest__IsBlankSpellEffect),
		luabind::def("IsBlindSpell", &LuaQuest__IsBlindSpell),
		luabind::def("IsBuffSpell", &LuaQuest__IsBuffSpell),
		luabind::def("IsCastOnFadeDurationSpell", &LuaQuest__IsCastOnFadeDurationSpell),
		luabind::def("IsCastNotStandingSpell", &LuaQuest__IsCastNotStandingSpell),
		luabind::def("IsCastRestrictedSpell", &LuaQuest__IsCastRestrictedSpell),
		luabind::def("IsCastTimeReductionSpell", &LuaQuest__IsCastTimeReductionSpell),
		luabind::def("IsCastWhileInvisibleSpell", &LuaQuest__IsCastWhileInvisibleSpell),
		luabind::def("IsCharmSpell", &LuaQuest__IsCharmSpell),
		luabind::def("IsCombatSkill", &LuaQuest__IsCombatSkill),
		luabind::def("IsCompleteHealSpell", &LuaQuest__IsCompleteHealSpell),
		luabind::def("IsCompleteHealDurationSpell", &LuaQuest__IsCompleteHealDurationSpell),
		luabind::def("IsCureSpell", &LuaQuest__IsCureSpell),
		luabind::def("IsDamageSpell", &LuaQuest__IsDamageSpell),
		luabind::def("IsDeathSaveSpell", &LuaQuest__IsDeathSaveSpell),
		luabind::def("IsDebuffSpell", &LuaQuest__IsDebuffSpell),
		luabind::def("IsDetrimentalSpell", &LuaQuest__IsDetrimentalSpell),
		luabind::def("IsDiscipline", &LuaQuest__IsDiscipline),
		luabind::def("IsDisciplineBuff", &LuaQuest__IsDisciplineBuff),
		luabind::def("IsDiseaseCounterSpell", &LuaQuest__IsDiseaseCounterSpell),
		luabind::def("IsDistanceModifierSpell", &LuaQuest__IsDistanceModifierSpell),
		luabind::def("IsEffectIgnoredInStacking", &LuaQuest__IsEffectIgnoredInStacking),
		luabind::def("IsEffectInSpell", &LuaQuest__IsEffectInSpell),
		luabind::def("IsFastHealSpell", &LuaQuest__IsFastHealSpell),
		luabind::def("IsFearSpell", &LuaQuest__IsFearSpell),
		luabind::def("IsFocusLimit", &LuaQuest__IsFocusLimit),
		luabind::def("IsFullDeathSaveSpell", &LuaQuest__IsFullDeathSaveSpell),
		luabind::def("IsGateSpell", &LuaQuest__IsGateSpell),
		luabind::def("IsGroupCompleteHealSpell", &LuaQuest__IsGroupCompleteHealSpell),
		luabind::def("IsGroupHealOverTimeSpell", &LuaQuest__IsGroupHealOverTimeSpell),
		luabind::def("IsGroupOnlySpell", &LuaQuest__IsGroupOnlySpell),
		luabind::def("IsGroupSpell", &LuaQuest__IsGroupSpell),
		luabind::def("IsHarmonySpell", &LuaQuest__IsHarmonySpell),
		luabind::def("IsHasteSpell", &LuaQuest__IsHasteSpell),
		luabind::def("IsHealOverTimeSpell", &LuaQuest__IsHealOverTimeSpell),
		luabind::def("IsHealthSpell", &LuaQuest__IsHealthSpell),
		luabind::def("IsIllusionSpell", &LuaQuest__IsIllusionSpell),
		luabind::def("IsImprovedDamageSpell", &LuaQuest__IsImprovedDamageSpell),
		luabind::def("IsImprovedHealingSpell", &LuaQuest__IsImprovedHealingSpell),
		luabind::def("IsIncreaseDurationSpell", &LuaQuest__IsIncreaseDurationSpell),
		luabind::def("IsIncreaseRangeSpell", &LuaQuest__IsIncreaseRangeSpell),
		luabind::def("IsInstrumentModifierAppliedToSpellEffect", &LuaQuest__IsInstrumentModifierAppliedToSpellEffect),
		luabind::def("IsInvisibleSpell", &LuaQuest__IsInvisibleSpell),
		luabind::def("IsInvulnerabilitySpell", &LuaQuest__IsInvulnerabilitySpell),
		luabind::def("IsLDoNObjectSpell", &LuaQuest__IsLDoNObjectSpell),
		luabind::def("IsLifetapSpell", &LuaQuest__IsLifetapSpell),
		luabind::def("IsMagicRuneSpell", &LuaQuest__IsMagicRuneSpell),
		luabind::def("IsManaCostReductionSpell", &LuaQuest__IsManaCostReductionSpell),
		luabind::def("IsManaTapSpell", &LuaQuest__IsManaTapSpell),
		luabind::def("IsMesmerizeSpell", &LuaQuest__IsMesmerizeSpell),
		luabind::def("IsNoDetrimentalSpellAggroSpell", &LuaQuest__IsNoDetrimentalSpellAggroSpell),
		luabind::def("IsPartialDeathSaveSpell", &LuaQuest__IsPartialDeathSaveSpell),
		luabind::def("IsPartialResistableSpell", &LuaQuest__IsPartialResistableSpell),
		luabind::def("IsPBAENukeSpell", &LuaQuest__IsPBAENukeSpell),
		luabind::def("IsPercentalHealSpell", &LuaQuest__IsPercentalHealSpell),
		luabind::def("IsPersistDeathSpell", &LuaQuest__IsPersistDeathSpell),
		luabind::def("IsPetSpell", &LuaQuest__IsPetSpell),
		luabind::def("IsPoisonCounterSpell", &LuaQuest__IsPoisonCounterSpell),
		luabind::def("IsPulsingBardSong", &LuaQuest__IsPulsingBardSong),
		luabind::def("IsPureNukeSpell", &LuaQuest__IsPureNukeSpell),
		luabind::def("IsRaining", &LuaQuest__IsRaining),
		luabind::def("IsRegularGroupHealSpell", &LuaQuest__IsRegularGroupHealSpell),
		luabind::def("IsRegularSingleTargetHealSpell", &LuaQuest__IsRegularSingleTargetHealSpell),
		luabind::def("IsResistableSpell", &LuaQuest__IsResistableSpell),
		luabind::def("IsResistDebuffSpell", &LuaQuest__IsResistDebuffSpell),
		luabind::def("IsRestAllowedSpell", &LuaQuest__IsRestAllowedSpell),
		luabind::def("IsResurrectionEffects", &LuaQuest__IsResurrectionEffects),
		luabind::def("IsRuneSpell", &LuaQuest__IsRuneSpell),
		luabind::def("IsRunning", &LuaQuest__IsRunning),
		luabind::def("IsSacrificeSpell", &LuaQuest__IsSacrificeSpell),
		luabind::def("IsSelfConversionSpell", &LuaQuest__IsSelfConversionSpell),
		luabind::def("IsShadowStepSpell", &LuaQuest__IsShadowStepSpell),
		luabind::def("IsShortDurationBuff", &LuaQuest__IsShortDurationBuff),
		luabind::def("IsSnowing", &LuaQuest__IsSnowing),
		luabind::def("IsSpellUsableInThisZoneType", (bool(*)(int32))&LuaQuest__IsSpellUsableInThisZoneType),
		luabind::def("IsSpellUsableInThisZoneType", (bool(*)(int32, uint8))&LuaQuest__IsSpellUsableInThisZoneType),
		luabind::def("IsStackableDOT", &LuaQuest__IsStackableDOT),
		luabind::def("IsStunSpell", &LuaQuest__IsStunSpell),
		luabind::def("IsSuccorSpell", &LuaQuest__IsSuccorSpell),
		luabind::def("IsSummonItemSpell", &LuaQuest__IsSummonItemSpell),
		luabind::def("IsSummonPCSpell", &LuaQuest__IsSummonPCSpell),
		luabind::def("IsSummonPetSpell", &LuaQuest__IsSummonPetSpell),
		luabind::def("IsSummonSkeletonSpell", &LuaQuest__IsSummonSkeletonSpell),
		luabind::def("IsSummonSpell", &LuaQuest__IsSummonSpell),
		luabind::def("IsSuspendableSpell", &LuaQuest__IsSuspendableSpell),
		luabind::def("IsTargetableAESpell", &LuaQuest__IsTargetableAESpell),
		luabind::def("IsTargetRequiredForSpell", &LuaQuest__IsTargetRequiredForSpell),
		luabind::def("IsTeleportSpell", &LuaQuest__IsTeleportSpell),
		luabind::def("IsTranslocateSpell", &LuaQuest__IsTranslocateSpell),
		luabind::def("IsTGBCompatibleSpell", &LuaQuest__IsTGBCompatibleSpell),
		luabind::def("IsVeryFastHealSpell", &LuaQuest__IsVeryFastHealSpell),
		luabind::def("IsVirusSpell", &LuaQuest__IsVirusSpell),
		luabind::def("IsValidSpell", &LuaQuest__IsValidSpell),
		luabind::def("LearnRecipe", &LuaQuest__LearnRecipe),
		luabind::def("MerchantCountItem", &LuaQuest__MerchantCountItem),
		luabind::def("MerchantSetItem", (void(*)(uint32, uint32))&LuaQuest__MerchantSetItem),
		luabind::def("MerchantSetItem", (void(*)(uint32, uint32, uint32))&LuaQuest__MerchantSetItem),
		luabind::def("MovePCInstance", (void(*)(int, int, float, float, float))&LuaQuest__MovePCInstance),
		luabind::def("MovePCInstance", (void(*)(int, int, float, float, float, float))&LuaQuest__MovePCInstance),
		luabind::def("RemoveAllFromInstance", &LuaQuest__RemoveAllFromInstance),
		luabind::def("RemoveFromInstance", &LuaQuest__RemoveFromInstance),
		luabind::def("RemoveFromInstanceByCharID", &LuaQuest__RemoveFromInstanceByCharID),
		luabind::def("CheckInstanceByCharID", &LuaQuest__CheckInstanceByCharID),
		luabind::def("SendMail", &LuaQuest__SendMail),
		luabind::def("SetAutoLoginCharacterNameByAccountID", &LuaQuest__SetAutoLoginCharacterNameByAccountID),
		luabind::def("SetRunning", &LuaQuest__SetRunning),
		luabind::def("SpawnCircle", &LuaQuest__SpawnCircle),
		luabind::def("SpawnGrid", &LuaQuest__SpawnGrid),
		luabind::def("activespeakactivity", &LuaQuest__activespeakactivity),
		luabind::def("activespeaktask", &LuaQuest__activespeaktask),
		luabind::def("activetasksinset", &LuaQuest__activetasksinset),
		luabind::def("add_expedition_lockout_all_clients", (void(*)(std::string, std::string, uint32))&LuaQuest__add_expedition_lockout_all_clients),
		luabind::def("add_expedition_lockout_all_clients", (void(*)(std::string, std::string, uint32, std::string))&LuaQuest__add_expedition_lockout_all_clients),
		luabind::def("add_expedition_lockout_by_char_id", (void(*)(uint32, std::string, std::string, uint32))&LuaQuest__add_expedition_lockout_by_char_id),
		luabind::def("add_expedition_lockout_by_char_id", (void(*)(uint32, std::string, std::string, uint32, std::string))&LuaQuest__add_expedition_lockout_by_char_id),
		luabind::def("addldonloss", &LuaQuest__addldonloss),
		luabind::def("addldonpoints", &LuaQuest__addldonpoints),
		luabind::def("addldonwin", &LuaQuest__addldonwin),
		luabind::def("addloot", (void(*)(int))&LuaQuest__addloot),
		luabind::def("addloot", (void(*)(int, int))&LuaQuest__addloot),
		luabind::def("addloot", (void(*)(int, int, bool))&LuaQuest__addloot),
		luabind::def("addskill", &LuaQuest__addskill),
		luabind::def("assigntask", (void(*)(int))&LuaQuest__assigntask),
		luabind::def("assigntask", (void(*)(int, bool))&LuaQuest__assigntask),
		luabind::def("attack", &LuaQuest__attack),
		luabind::def("attacknpc", &LuaQuest__attacknpc),
		luabind::def("attacknpctype", &LuaQuest__attacknpctype),
		luabind::def("buryplayercorpse", &LuaQuest__buryplayercorpse),
		luabind::def("castspell", &LuaQuest__castspell),
		luabind::def("changedeity", &LuaQuest__changedeity),
		luabind::def("checktitle", &LuaQuest__checktitle),
		luabind::def("clear_npctype_cache", &LuaQuest__clear_npctype_cache),
		luabind::def("clear_proximity", &LuaQuest__clear_proximity),
		luabind::def("clear_zone_flag", &LuaQuest__clear_zone_flag),
		luabind::def("clearspawntimers", &LuaQuest__clearspawntimers),
		luabind::def("collectitems", &LuaQuest__collectitems),
		luabind::def("completedtasksinset", &LuaQuest__completedtasksinset),
		luabind::def("countitem", &LuaQuest__countitem),
		luabind::def("createdoor", (uint16(*)(const char*, float, float, float, float))&LuaQuest__CreateDoor),
		luabind::def("createdoor", (uint16(*)(const char*, float, float, float, float, uint8_t))&LuaQuest__CreateDoor),
		luabind::def("createdoor", (uint16(*)(const char*, float, float, float, float, uint8_t, uint16_t))&LuaQuest__CreateDoor),
		luabind::def("creategroundobject", (uint16(*)(uint32_t, float, float, float, float))&LuaQuest__CreateGroundObject),
		luabind::def("creategroundobject", (uint16(*)(uint32_t, float, float, float, float, uint32_t))&LuaQuest__CreateGroundObject),
		luabind::def("creategroundobjectfrommodel", (uint16(*)(const char*, float, float, float, float))&LuaQuest__CreateGroundObjectFromModel),
		luabind::def("creategroundobjectfrommodel", (uint16(*)(const char*, float, float, float, float, uint8_t))&LuaQuest__CreateGroundObjectFromModel),
		luabind::def("creategroundobjectfrommodel", (uint16(*)(const char*, float, float, float, float, uint8_t, uint32_t))&LuaQuest__CreateGroundObjectFromModel),
		luabind::def("createguild", &LuaQuest__createguild),
		luabind::def("crosszoneaddldonlossbycharid", &LuaQuest__crosszoneaddldonlossbycharid),
		luabind::def("crosszoneaddldonlossbygroupid", &LuaQuest__crosszoneaddldonlossbygroupid),
		luabind::def("crosszoneaddldonlossbyraidid", &LuaQuest__crosszoneaddldonlossbyraidid),
		luabind::def("crosszoneaddldonlossbyguildid", &LuaQuest__crosszoneaddldonlossbyguildid),
		luabind::def("crosszoneaddldonlossbyexpeditionid", &LuaQuest__crosszoneaddldonlossbyexpeditionid),
		luabind::def("crosszoneaddldonlossbyclientname", &LuaQuest__crosszoneaddldonlossbyclientname),
		luabind::def("crosszoneaddldonpointsbycharid", &LuaQuest__crosszoneaddldonpointsbycharid),
		luabind::def("crosszoneaddldonpointsbygroupid", &LuaQuest__crosszoneaddldonpointsbygroupid),
		luabind::def("crosszoneaddldonpointsbyraidid", &LuaQuest__crosszoneaddldonpointsbyraidid),
		luabind::def("crosszoneaddldonpointsbyguildid", &LuaQuest__crosszoneaddldonpointsbyguildid),
		luabind::def("crosszoneaddldonpointsbyexpeditionid", &LuaQuest__crosszoneaddldonpointsbyexpeditionid),
		luabind::def("crosszoneaddldonpointsbyclientname", &LuaQuest__crosszoneaddldonpointsbyclientname),
		luabind::def("crosszoneaddldonwinbycharid", &LuaQuest__crosszoneaddldonwinbycharid),
		luabind::def("crosszoneaddldonwinbygroupid", &LuaQuest__crosszoneaddldonwinbygroupid),
		luabind::def("crosszoneaddldonwinbyraidid", &LuaQuest__crosszoneaddldonwinbyraidid),
		luabind::def("crosszoneaddldonwinbyguildid", &LuaQuest__crosszoneaddldonwinbyguildid),
		luabind::def("crosszoneaddldonwinbyexpeditionid", &LuaQuest__crosszoneaddldonwinbyexpeditionid),
		luabind::def("crosszoneaddldonwinbyclientname", &LuaQuest__crosszoneaddldonwinbyclientname),
		luabind::def("crosszoneassigntaskbycharid", (void(*)(int, uint32))&LuaQuest__crosszoneassigntaskbycharid),
		luabind::def("crosszoneassigntaskbycharid", (void(*)(int, uint32, bool))&LuaQuest__crosszoneassigntaskbycharid),
		luabind::def("crosszoneassigntaskbygroupid", (void(*)(int, uint32))&LuaQuest__crosszoneassigntaskbygroupid),
		luabind::def("crosszoneassigntaskbygroupid", (void(*)(int, uint32, bool))&LuaQuest__crosszoneassigntaskbygroupid),
		luabind::def("crosszoneassigntaskbyraidid", (void(*)(int, uint32))&LuaQuest__crosszoneassigntaskbyraidid),
		luabind::def("crosszoneassigntaskbyraidid", (void(*)(int, uint32, bool))&LuaQuest__crosszoneassigntaskbyraidid),
		luabind::def("crosszoneassigntaskbyguildid", (void(*)(int, uint32))&LuaQuest__crosszoneassigntaskbyguildid),
		luabind::def("crosszoneassigntaskbyguildid", (void(*)(int, uint32, bool))&LuaQuest__crosszoneassigntaskbyguildid),
		luabind::def("crosszoneassigntaskbyexpeditionid", (void(*)(uint32, uint32))&LuaQuest__crosszoneassigntaskbyexpeditionid),
		luabind::def("crosszoneassigntaskbyexpeditionid", (void(*)(uint32, uint32, bool))&LuaQuest__crosszoneassigntaskbyexpeditionid),
		luabind::def("crosszoneassigntaskbyclientname", (void(*)(const char*, uint32))&LuaQuest__crosszoneassigntaskbyclientname),
		luabind::def("crosszoneassigntaskbyclientname", (void(*)(const char*, uint32, bool))&LuaQuest__crosszoneassigntaskbyclientname),
		luabind::def("crosszonecastspellbycharid", &LuaQuest__crosszonecastspellbycharid),
		luabind::def("crosszonecastspellbygroupid", &LuaQuest__crosszonecastspellbygroupid),
		luabind::def("crosszonecastspellbyraidid", &LuaQuest__crosszonecastspellbyraidid),
		luabind::def("crosszonecastspellbyguildid", &LuaQuest__crosszonecastspellbyguildid),
		luabind::def("crosszonecastspellbyexpeditionid", &LuaQuest__crosszonecastspellbyexpeditionid),
		luabind::def("crosszonecastspellbyclientname", &LuaQuest__crosszonecastspellbyclientname),
		luabind::def("crosszonedialoguewindowbycharid", &LuaQuest__crosszonedialoguewindowbycharid),
		luabind::def("crosszonedialoguewindowbygroupid", &LuaQuest__crosszonedialoguewindowbygroupid),
		luabind::def("crosszonedialoguewindowbyraidid", &LuaQuest__crosszonedialoguewindowbyraidid),
		luabind::def("crosszonedialoguewindowbyguildid", &LuaQuest__crosszonedialoguewindowbyguildid),
		luabind::def("crosszonedialoguewindowbyexpeditionid", &LuaQuest__crosszonedialoguewindowbyexpeditionid),
		luabind::def("crosszonedialoguewindowbyclientname", &LuaQuest__crosszonedialoguewindowbyclientname),
		luabind::def("crosszonedisabletaskbycharid", &LuaQuest__crosszonedisabletaskbycharid),
		luabind::def("crosszonedisabletaskbygroupid", &LuaQuest__crosszonedisabletaskbygroupid),
		luabind::def("crosszonedisabletaskbyraidid", &LuaQuest__crosszonedisabletaskbyraidid),
		luabind::def("crosszonedisabletaskbyguildid", &LuaQuest__crosszonedisabletaskbyguildid),
		luabind::def("crosszonedisabletaskbyexpeditionid", &LuaQuest__crosszonedisabletaskbyexpeditionid),
		luabind::def("crosszonedisabletaskbyclientname", &LuaQuest__crosszonedisabletaskbyclientname),
		luabind::def("crosszoneenabletaskbycharid", &LuaQuest__crosszoneenabletaskbycharid),
		luabind::def("crosszoneenabletaskbygroupid", &LuaQuest__crosszoneenabletaskbygroupid),
		luabind::def("crosszoneenabletaskbyraidid", &LuaQuest__crosszoneenabletaskbyraidid),
		luabind::def("crosszoneenabletaskbyguildid", &LuaQuest__crosszoneenabletaskbyguildid),
		luabind::def("crosszoneenabletaskbyexpeditionid", &LuaQuest__crosszoneenabletaskbyexpeditionid),
		luabind::def("crosszoneenabletaskbyclientname", &LuaQuest__crosszoneenabletaskbyclientname),
		luabind::def("crosszonefailtaskbycharid", &LuaQuest__crosszonefailtaskbycharid),
		luabind::def("crosszonefailtaskbygroupid", &LuaQuest__crosszonefailtaskbygroupid),
		luabind::def("crosszonefailtaskbyraidid", &LuaQuest__crosszonefailtaskbyraidid),
		luabind::def("crosszonefailtaskbyguildid", &LuaQuest__crosszonefailtaskbyguildid),
		luabind::def("crosszonefailtaskbyexpeditionid", &LuaQuest__crosszonefailtaskbyexpeditionid),
		luabind::def("crosszonefailtaskbyclientname", &LuaQuest__crosszonefailtaskbyclientname),
		luabind::def("crosszonemarqueebycharid", &LuaQuest__crosszonemarqueebycharid),
		luabind::def("crosszonemarqueebygroupid", &LuaQuest__crosszonemarqueebygroupid),
		luabind::def("crosszonemarqueebyraidid", &LuaQuest__crosszonemarqueebyraidid),
		luabind::def("crosszonemarqueebyguildid", &LuaQuest__crosszonemarqueebyguildid),
		luabind::def("crosszonemarqueebyexpeditionid", &LuaQuest__crosszonemarqueebyexpeditionid),
		luabind::def("crosszonemarqueebyclientname", &LuaQuest__crosszonemarqueebyclientname),
		luabind::def("crosszonemessageplayerbycharid", &LuaQuest__crosszonemessageplayerbycharid),
		luabind::def("crosszonemessageplayerbygroupid", &LuaQuest__crosszonemessageplayerbygroupid),
		luabind::def("crosszonemessageplayerbyraidid", &LuaQuest__crosszonemessageplayerbyraidid),
		luabind::def("crosszonemessageplayerbyguildid", &LuaQuest__crosszonemessageplayerbyguildid),
		luabind::def("crosszonemessageplayerbyexpeditionid", &LuaQuest__crosszonemessageplayerbyexpeditionid),
		luabind::def("crosszonemessageplayerbyname", &LuaQuest__crosszonemessageplayerbyname),
		luabind::def("crosszonemoveplayerbycharid", (void(*)(uint32, std::string))&LuaQuest__crosszonemoveplayerbycharid),
		luabind::def("crosszonemoveplayerbycharid", (void(*)(uint32, std::string, float, float, float))&LuaQuest__crosszonemoveplayerbycharid),
		luabind::def("crosszonemoveplayerbycharid", (void(*)(uint32, std::string, float, float, float, float))&LuaQuest__crosszonemoveplayerbycharid),
		luabind::def("crosszonemoveplayerbygroupid", (void(*)(uint32, std::string))&LuaQuest__crosszonemoveplayerbygroupid),
		luabind::def("crosszonemoveplayerbygroupid", (void(*)(uint32, std::string, float, float, float))&LuaQuest__crosszonemoveplayerbygroupid),
		luabind::def("crosszonemoveplayerbygroupid", (void(*)(uint32, std::string, float, float, float, float))&LuaQuest__crosszonemoveplayerbygroupid),
		luabind::def("crosszonemoveplayerbyraidid", (void(*)(uint32, std::string))&LuaQuest__crosszonemoveplayerbyraidid),
		luabind::def("crosszonemoveplayerbyraidid", (void(*)(uint32, std::string, float, float, float))&LuaQuest__crosszonemoveplayerbyraidid),
		luabind::def("crosszonemoveplayerbyraidid", (void(*)(uint32, std::string, float, float, float, float))&LuaQuest__crosszonemoveplayerbyraidid),
		luabind::def("crosszonemoveplayerbyguildid", (void(*)(uint32, std::string))&LuaQuest__crosszonemoveplayerbyguildid),
		luabind::def("crosszonemoveplayerbyguildid", (void(*)(uint32, std::string, float, float, float))&LuaQuest__crosszonemoveplayerbyguildid),
		luabind::def("crosszonemoveplayerbyguildid", (void(*)(uint32, std::string, float, float, float, float))&LuaQuest__crosszonemoveplayerbyguildid),
		luabind::def("crosszonemoveplayerbyexpeditionid", (void(*)(uint32, std::string))&LuaQuest__crosszonemoveplayerbyexpeditionid),
		luabind::def("crosszonemoveplayerbyexpeditionid", (void(*)(uint32, std::string, float, float, float))&LuaQuest__crosszonemoveplayerbyexpeditionid),
		luabind::def("crosszonemoveplayerbyexpeditionid", (void(*)(uint32, std::string, float, float, float, float))&LuaQuest__crosszonemoveplayerbyexpeditionid),
		luabind::def("crosszonemoveplayerbyname", (void(*)(std::string, std::string))&LuaQuest__crosszonemoveplayerbyname),
		luabind::def("crosszonemoveplayerbyname", (void(*)(std::string, std::string, float, float, float))&LuaQuest__crosszonemoveplayerbyname),
		luabind::def("crosszonemoveplayerbyname", (void(*)(std::string, std::string, float, float, float, float))&LuaQuest__crosszonemoveplayerbyname),
		luabind::def("crosszonemoveinstancebycharid", (void(*)(uint32, uint16))&LuaQuest__crosszonemoveinstancebycharid),
		luabind::def("crosszonemoveinstancebycharid", (void(*)(uint32, uint16, float, float, float))&LuaQuest__crosszonemoveinstancebycharid),
		luabind::def("crosszonemoveinstancebycharid", (void(*)(uint32, uint16, float, float, float, float))&LuaQuest__crosszonemoveinstancebycharid),
		luabind::def("crosszonemoveinstancebygroupid", (void(*)(uint32, uint16))&LuaQuest__crosszonemoveinstancebygroupid),
		luabind::def("crosszonemoveinstancebygroupid", (void(*)(uint32, uint16, float, float, float))&LuaQuest__crosszonemoveinstancebygroupid),
		luabind::def("crosszonemoveinstancebygroupid", (void(*)(uint32, uint16, float, float, float, float))&LuaQuest__crosszonemoveinstancebygroupid),
		luabind::def("crosszonemoveinstancebyraidid", (void(*)(uint32, uint16))&LuaQuest__crosszonemoveinstancebyraidid),
		luabind::def("crosszonemoveinstancebyraidid", (void(*)(uint32, uint16, float, float, float))&LuaQuest__crosszonemoveinstancebyraidid),
		luabind::def("crosszonemoveinstancebyraidid", (void(*)(uint32, uint16, float, float, float, float))&LuaQuest__crosszonemoveinstancebyraidid),
		luabind::def("crosszonemoveinstancebyguildid", (void(*)(uint32, uint16))&LuaQuest__crosszonemoveinstancebyguildid),
		luabind::def("crosszonemoveinstancebyguildid", (void(*)(uint32, uint16, float, float, float))&LuaQuest__crosszonemoveinstancebyguildid),
		luabind::def("crosszonemoveinstancebyguildid", (void(*)(uint32, uint16, float, float, float, float))&LuaQuest__crosszonemoveinstancebyguildid),
		luabind::def("crosszonemoveinstancebyexpeditionid", (void(*)(uint32, uint16))&LuaQuest__crosszonemoveinstancebyexpeditionid),
		luabind::def("crosszonemoveinstancebyexpeditionid", (void(*)(uint32, uint16, float, float, float))&LuaQuest__crosszonemoveinstancebyexpeditionid),
		luabind::def("crosszonemoveinstancebyexpeditionid", (void(*)(uint32, uint16, float, float, float, float))&LuaQuest__crosszonemoveinstancebyexpeditionid),
		luabind::def("crosszonemoveinstancebyclientname", (void(*)(std::string, uint16))&LuaQuest__crosszonemoveinstancebyclientname),
		luabind::def("crosszonemoveinstancebyclientname", (void(*)(std::string, uint16, float, float, float))&LuaQuest__crosszonemoveinstancebyclientname),
		luabind::def("crosszonemoveinstancebyclientname", (void(*)(std::string, uint16, float, float, float, float))&LuaQuest__crosszonemoveinstancebyclientname),
		luabind::def("crosszoneremoveldonlossbycharid", &LuaQuest__crosszoneremoveldonlossbycharid),
		luabind::def("crosszoneremoveldonlossbygroupid", &LuaQuest__crosszoneremoveldonlossbygroupid),
		luabind::def("crosszoneremoveldonlossbyraidid", &LuaQuest__crosszoneremoveldonlossbyraidid),
		luabind::def("crosszoneremoveldonlossbyguildid", &LuaQuest__crosszoneremoveldonlossbyguildid),
		luabind::def("crosszoneremoveldonlossbyexpeditionid", &LuaQuest__crosszoneremoveldonlossbyexpeditionid),
		luabind::def("crosszoneremoveldonlossbyclientname", &LuaQuest__crosszoneremoveldonlossbyclientname),
		luabind::def("crosszoneremoveldonwinbycharid", &LuaQuest__crosszoneremoveldonwinbycharid),
		luabind::def("crosszoneremoveldonwinbygroupid", &LuaQuest__crosszoneremoveldonwinbygroupid),
		luabind::def("crosszoneremoveldonwinbyraidid", &LuaQuest__crosszoneremoveldonwinbyraidid),
		luabind::def("crosszoneremoveldonwinbyguildid", &LuaQuest__crosszoneremoveldonwinbyguildid),
		luabind::def("crosszoneremoveldonwinbyexpeditionid", &LuaQuest__crosszoneremoveldonwinbyexpeditionid),
		luabind::def("crosszoneremoveldonwinbyclientname", &LuaQuest__crosszoneremoveldonwinbyclientname),
		luabind::def("crosszoneremovespellbycharid", &LuaQuest__crosszoneremovespellbycharid),
		luabind::def("crosszoneremovespellbygroupid", &LuaQuest__crosszoneremovespellbygroupid),
		luabind::def("crosszoneremovespellbyraidid", &LuaQuest__crosszoneremovespellbyraidid),
		luabind::def("crosszoneremovespellbyguildid", &LuaQuest__crosszoneremovespellbyguildid),
		luabind::def("crosszoneremovespellbyexpeditionid", &LuaQuest__crosszoneremovespellbyexpeditionid),
		luabind::def("crosszoneremovespellbyclientname", &LuaQuest__crosszoneremovespellbyclientname),
		luabind::def("crosszoneremovetaskbycharid", &LuaQuest__crosszoneremovetaskbycharid),
		luabind::def("crosszoneremovetaskbygroupid", &LuaQuest__crosszoneremovetaskbygroupid),
		luabind::def("crosszoneremovetaskbyraidid", &LuaQuest__crosszoneremovetaskbyraidid),
		luabind::def("crosszoneremovetaskbyguildid", &LuaQuest__crosszoneremovetaskbyguildid),
		luabind::def("crosszoneremovetaskbyexpeditionid", &LuaQuest__crosszoneremovetaskbyexpeditionid),
		luabind::def("crosszoneremovetaskbyclientname", &LuaQuest__crosszoneremovetaskbyclientname),
		luabind::def("crosszoneresetactivitybycharid", &LuaQuest__crosszoneresetactivitybycharid),
		luabind::def("crosszoneresetactivitybygroupid", &LuaQuest__crosszoneresetactivitybygroupid),
		luabind::def("crosszoneresetactivitybyraidid", &LuaQuest__crosszoneresetactivitybyraidid),
		luabind::def("crosszoneresetactivitybyguildid", &LuaQuest__crosszoneresetactivitybyguildid),
		luabind::def("crosszoneresetactivitybyexpeditionid", &LuaQuest__crosszoneresetactivitybyexpeditionid),
		luabind::def("crosszoneresetactivitybyclientname", &LuaQuest__crosszoneresetactivitybyclientname),
		luabind::def("crosszonesetentityvariablebycharid", &LuaQuest__crosszonesetentityvariablebycharid),
		luabind::def("crosszonesetentityvariablebygroupid", &LuaQuest__crosszonesetentityvariablebygroupid),
		luabind::def("crosszonesetentityvariablebyraidid", &LuaQuest__crosszonesetentityvariablebyraidid),
		luabind::def("crosszonesetentityvariablebyguildid", &LuaQuest__crosszonesetentityvariablebyguildid),
		luabind::def("crosszonesetentityvariablebyexpeditionid", &LuaQuest__crosszonesetentityvariablebyexpeditionid),
		luabind::def("crosszonesetentityvariablebyclientname", &LuaQuest__crosszonesetentityvariablebyclientname),
		luabind::def("crosszonesetentityvariablebynpctypeid", &LuaQuest__crosszonesetentityvariablebynpctypeid),
		luabind::def("crosszonesignalclientbycharid", &LuaQuest__crosszonesignalclientbycharid),
		luabind::def("crosszonesignalclientbygroupid", &LuaQuest__crosszonesignalclientbygroupid),
		luabind::def("crosszonesignalclientbyraidid", &LuaQuest__crosszonesignalclientbyraidid),
		luabind::def("crosszonesignalclientbyguildid", &LuaQuest__crosszonesignalclientbyguildid),
		luabind::def("crosszonesignalclientbyexpeditionid", &LuaQuest__crosszonesignalclientbyexpeditionid),
		luabind::def("crosszonesignalclientbyname", &LuaQuest__crosszonesignalclientbyname),
		luabind::def("crosszonesignalnpcbynpctypeid", &LuaQuest__crosszonesignalnpcbynpctypeid),
		luabind::def("crosszoneupdateactivitybycharid", (void(*)(int, uint32, int))&LuaQuest__crosszoneupdateactivitybycharid),
		luabind::def("crosszoneupdateactivitybycharid", (void(*)(int, uint32, int, int))&LuaQuest__crosszoneupdateactivitybycharid),
		luabind::def("crosszoneupdateactivitybygroupid", (void(*)(int, uint32, int))&LuaQuest__crosszoneupdateactivitybygroupid),
		luabind::def("crosszoneupdateactivitybygroupid", (void(*)(int, uint32, int, int))&LuaQuest__crosszoneupdateactivitybygroupid),
		luabind::def("crosszoneupdateactivitybyraidid", (void(*)(int, uint32, int))&LuaQuest__crosszoneupdateactivitybyraidid),
		luabind::def("crosszoneupdateactivitybyraidid", (void(*)(int, uint32, int, int))&LuaQuest__crosszoneupdateactivitybyraidid),
		luabind::def("crosszoneupdateactivitybyguildid", (void(*)(int, uint32, int))&LuaQuest__crosszoneupdateactivitybyguildid),
		luabind::def("crosszoneupdateactivitybyguildid", (void(*)(int, uint32, int, int))&LuaQuest__crosszoneupdateactivitybyguildid),
		luabind::def("crosszoneupdateactivitybyexpeditionid", (void(*)(uint32, uint32, int))&LuaQuest__crosszoneupdateactivitybyexpeditionid),
		luabind::def("crosszoneupdateactivitybyexpeditionid", (void(*)(uint32, uint32, int, int))&LuaQuest__crosszoneupdateactivitybyexpeditionid),
		luabind::def("crosszoneupdateactivitybyclientname", (void(*)(const char*, uint32, int))&LuaQuest__crosszoneupdateactivitybyclientname),
		luabind::def("crosszoneupdateactivitybyclientname", (void(*)(const char*, uint32, int, int))&LuaQuest__crosszoneupdateactivitybyclientname),
		luabind::def("worldwideaddldonloss", (void(*)(uint32))&LuaQuest__worldwideaddldonloss),
		luabind::def("worldwideaddldonloss", (void(*)(uint32, uint8))&LuaQuest__worldwideaddldonloss),
		luabind::def("worldwideaddldonloss", (void(*)(uint32, uint8, uint8))&LuaQuest__worldwideaddldonloss),
		luabind::def("worldwideaddldonpoints", (void(*)(uint32))&LuaQuest__worldwideaddldonpoints),
		luabind::def("worldwideaddldonpoints", (void(*)(uint32, int))&LuaQuest__worldwideaddldonpoints),
		luabind::def("worldwideaddldonpoints", (void(*)(uint32, int, uint8))&LuaQuest__worldwideaddldonpoints),
		luabind::def("worldwideaddldonpoints", (void(*)(uint32, int, uint8, uint8))&LuaQuest__worldwideaddldonpoints),
		luabind::def("worldwideaddldonwin", (void(*)(uint32))&LuaQuest__worldwideaddldonwin),
		luabind::def("worldwideaddldonwin", (void(*)(uint32, uint8))&LuaQuest__worldwideaddldonwin),
		luabind::def("worldwideaddldonwin", (void(*)(uint32, uint8, uint8))&LuaQuest__worldwideaddldonwin),
		luabind::def("worldwideassigntask", (void(*)(uint32))&LuaQuest__worldwideassigntask),
		luabind::def("worldwideassigntask", (void(*)(uint32, bool))&LuaQuest__worldwideassigntask),
		luabind::def("worldwideassigntask", (void(*)(uint32, bool, uint8))&LuaQuest__worldwideassigntask),
		luabind::def("worldwideassigntask", (void(*)(uint32, bool, uint8, uint8))&LuaQuest__worldwideassigntask),
		luabind::def("worldwidecastspell", (void(*)(int32))&LuaQuest__worldwidecastspell),
		luabind::def("worldwidecastspell", (void(*)(int32, uint8))&LuaQuest__worldwidecastspell),
		luabind::def("worldwidedialoguewindow", (void(*)(const char*))&LuaQuest__worldwidedialoguewindow),
		luabind::def("worldwidedialoguewindow", (void(*)(const char*, uint8))&LuaQuest__worldwidedialoguewindow),
		luabind::def("worldwidedialoguewindow", (void(*)(const char*, uint8, uint8))&LuaQuest__worldwidedialoguewindow),
		luabind::def("worldwidedisabletask", (void(*)(uint32))&LuaQuest__worldwidedisabletask),
		luabind::def("worldwidedisabletask", (void(*)(uint32, uint8))&LuaQuest__worldwidedisabletask),
		luabind::def("worldwidedisabletask", (void(*)(uint32, uint8, uint8))&LuaQuest__worldwidedisabletask),
		luabind::def("worldwideenabletask", (void(*)(uint32))&LuaQuest__worldwideenabletask),
		luabind::def("worldwideenabletask", (void(*)(uint32, uint8))&LuaQuest__worldwideenabletask),
		luabind::def("worldwideenabletask", (void(*)(uint32, uint8, uint8))&LuaQuest__worldwideenabletask),
		luabind::def("worldwidefailtask", (void(*)(uint32))&LuaQuest__worldwidefailtask),
		luabind::def("worldwidefailtask", (void(*)(uint32, uint8))&LuaQuest__worldwidefailtask),
		luabind::def("worldwidefailtask", (void(*)(uint32, uint8, uint8))&LuaQuest__worldwidefailtask),
		luabind::def("worldwidemarquee", (void(*)(uint32, uint32, uint32, uint32, uint32, const char*))&LuaQuest__worldwidemarquee),
		luabind::def("worldwidemarquee", (void(*)(uint32, uint32, uint32, uint32, uint32, const char*, uint8))&LuaQuest__worldwidemarquee),
		luabind::def("worldwidemarquee", (void(*)(uint32, uint32, uint32, uint32, uint32, const char*, uint8, uint8))&LuaQuest__worldwidemarquee),
		luabind::def("worldwidemessage", (void(*)(uint32, const char*))&LuaQuest__worldwidemessage),
		luabind::def("worldwidemessage", (void(*)(uint32, const char*, uint8))&LuaQuest__worldwidemessage),
		luabind::def("worldwidemessage", (void(*)(uint32, const char*, uint8, uint8))&LuaQuest__worldwidemessage),
		luabind::def("worldwidemove", (void(*)(const char*))&LuaQuest__worldwidemove),
		luabind::def("worldwidemove", (void(*)(const char*, uint8))&LuaQuest__worldwidemove),
		luabind::def("worldwidemove", (void(*)(const char*, uint8, uint8))&LuaQuest__worldwidemove),
		luabind::def("worldwidemoveinstance", (void(*)(uint16))&LuaQuest__worldwidemoveinstance),
		luabind::def("worldwidemoveinstance", (void(*)(uint16, uint8))&LuaQuest__worldwidemoveinstance),
		luabind::def("worldwidemoveinstance", (void(*)(uint16, uint8, uint8))&LuaQuest__worldwidemoveinstance),
		luabind::def("worldwideremoveldonloss", (void(*)(uint32))&LuaQuest__worldwideremoveldonloss),
		luabind::def("worldwideremoveldonloss", (void(*)(uint32, uint8))&LuaQuest__worldwideremoveldonloss),
		luabind::def("worldwideremoveldonloss", (void(*)(uint32, uint8, uint8))&LuaQuest__worldwideremoveldonloss),
		luabind::def("worldwideremoveldonwin", (void(*)(uint32))&LuaQuest__worldwideremoveldonwin),
		luabind::def("worldwideremoveldonwin", (void(*)(uint32, uint8))&LuaQuest__worldwideremoveldonwin),
		luabind::def("worldwideremoveldonwin", (void(*)(uint32, uint8, uint8))&LuaQuest__worldwideremoveldonwin),
		luabind::def("worldwideremovespell", (void(*)(int32))&LuaQuest__worldwideremovespell),
		luabind::def("worldwideremovespell", (void(*)(int32, uint8))&LuaQuest__worldwideremovespell),
		luabind::def("worldwideremovespell", (void(*)(int32, uint8, uint8))&LuaQuest__worldwideremovespell),
		luabind::def("worldwideremovetask", (void(*)(uint32))&LuaQuest__worldwideremovetask),
		luabind::def("worldwideremovetask", (void(*)(uint32, uint8))&LuaQuest__worldwideremovetask),
		luabind::def("worldwideremovetask", (void(*)(uint32, uint8, uint8))&LuaQuest__worldwideremovetask),
		luabind::def("worldwideresetactivity", (void(*)(uint32, int))&LuaQuest__worldwideresetactivity),
		luabind::def("worldwideresetactivity", (void(*)(uint32, int, uint8))&LuaQuest__worldwideresetactivity),
		luabind::def("worldwideresetactivity", (void(*)(uint32, int, uint8, uint8))&LuaQuest__worldwideresetactivity),
		luabind::def("worldwidesetentityvariableclient", (void(*)(const char*, const char*))&LuaQuest__worldwidesetentityvariableclient),
		luabind::def("worldwidesetentityvariableclient", (void(*)(const char*, const char*, uint8))&LuaQuest__worldwidesetentityvariableclient),
		luabind::def("worldwidesetentityvariableclient", (void(*)(const char*, const char*, uint8, uint8))&LuaQuest__worldwidesetentityvariableclient),
		luabind::def("worldwidesetentityvariablenpc", &LuaQuest__worldwidesetentityvariablenpc),
		luabind::def("worldwidesignalclient", (void(*)(int))&LuaQuest__worldwidesignalclient),
		luabind::def("worldwidesignalclient", (void(*)(int, uint8))&LuaQuest__worldwidesignalclient),
		luabind::def("worldwidesignalclient", (void(*)(int, uint8, uint8))&LuaQuest__worldwidesignalclient),
		luabind::def("worldwidesignalnpc", &LuaQuest__worldwidesignalnpc),
		luabind::def("worldwideupdateactivity", (void(*)(uint32, int))&LuaQuest__worldwideupdateactivity),
		luabind::def("worldwideupdateactivity", (void(*)(uint32, int, int))&LuaQuest__worldwideupdateactivity),
		luabind::def("worldwideupdateactivity", (void(*)(uint32, int, int, uint8))&LuaQuest__worldwideupdateactivity),
		luabind::def("worldwideupdateactivity", (void(*)(uint32, int, int, uint8, uint8))&LuaQuest__worldwideupdateactivity),
		luabind::def("debug", (void(*)(const char*))&LuaQuest__debug),
		luabind::def("debug", (void(*)(const char*, int))&LuaQuest__debug),
		luabind::def("delete_data", &LuaQuest__delete_data),
		luabind::def("delglobal", &LuaQuest__delglobal),
		luabind::def("depop", (void(*)())&LuaQuest__depop),
		luabind::def("depop", (void(*)(int))&LuaQuest__depop),
		luabind::def("depop_withtimer", (void(*)())&LuaQuest__depop_withtimer),
		luabind::def("depop_withtimer", (void(*)(int))&LuaQuest__depop_withtimer),
		luabind::def("depopall", (void(*)())&LuaQuest__depopall),
		luabind::def("depopall", (void(*)(int))&LuaQuest__depopall),
		luabind::def("depopzone", &LuaQuest__depopzone),
		luabind::def("ding", &LuaQuest__ding),
		luabind::def("disable_proximity_say", &LuaQuest__disable_proximity_say),
		luabind::def("disable_spawn2", &LuaQuest__disable_spawn2),
		luabind::def("disablerecipe", &LuaQuest__disablerecipe),
		luabind::def("discordsend", &LuaQuest__discordsend),
		luabind::def("doanim", (void(*)(int))&LuaQuest__doanim),
		luabind::def("doanim", (void(*)(int, int))&LuaQuest__doanim),
		luabind::def("doanim", (void(*)(int, int, bool))&LuaQuest__doanim),
		luabind::def("doanim", (void(*)(int, int, bool, int))&LuaQuest__doanim),
		luabind::def("do_augment_slots_match", &LuaQuest__do_augment_slots_match),
		luabind::def("echo", &LuaQuest__echo),
		luabind::def("emote", &LuaQuest__emote),
		luabind::def("enable_proximity_say", &LuaQuest__enable_proximity_say),
		luabind::def("enable_spawn2", &LuaQuest__enable_spawn2),
		luabind::def("enabledtaskcount", &LuaQuest__enabledtaskcount),
		luabind::def("enablerecipe", &LuaQuest__enablerecipe),
		luabind::def("enabletitle", &LuaQuest__enabletitle),
		luabind::def("end_dz_task", (void(*)())&LuaQuest__end_dz_task),
		luabind::def("end_dz_task", (void(*)(bool))&LuaQuest__end_dz_task),
		luabind::def("exp", &LuaQuest__exp),
		luabind::def("faction", (void(*)(int, int))&LuaQuest__faction),
		luabind::def("faction", (void(*)(int, int, int))&LuaQuest__faction),
		luabind::def("factionvalue", &LuaQuest__FactionValue),
		luabind::def("failtask", &LuaQuest__failtask),
		luabind::def("completetask", &LuaQuest__completetask),
		luabind::def("uncompletetask", &LuaQuest__uncompletetask),
		luabind::def("firsttaskinset", &LuaQuest__firsttaskinset),
		luabind::def("follow", (void(*)(int))&LuaQuest__follow),
		luabind::def("follow", (void(*)(int, int))&LuaQuest__follow),
		luabind::def("forcedoorclose", (void(*)(uint32))&LuaQuest__forcedoorclose),
		luabind::def("forcedoorclose", (void(*)(uint32, bool))&LuaQuest__forcedoorclose),
		luabind::def("forcedooropen", (void(*)(uint32))&LuaQuest__forcedooropen),
		luabind::def("forcedooropen", (void(*)(uint32, bool))&LuaQuest__forcedooropen),
		luabind::def("getaaexpmodifierbycharid", (double(*)(uint32, uint32))&LuaQuest__getaaexpmodifierbycharid),
		luabind::def("getaaexpmodifierbycharid", (double(*)(uint32, uint32, int16))&LuaQuest__getaaexpmodifierbycharid),
		luabind::def("getaaname", (std::string(*)(int))&LuaQuest__getaaname),
		luabind::def("getbodytypename", &LuaQuest__getbodytypename),
		luabind::def("getcharidbyname", &LuaQuest__getcharidbyname),
		luabind::def("getclassname", (std::string(*)(uint8))&LuaQuest__getclassname),
		luabind::def("getclassname", (std::string(*)(uint8, uint8))&LuaQuest__getclassname),
		luabind::def("getcleannpcnamebyid", &LuaQuest__getcleannpcnamebyid),
		luabind::def("getconsiderlevelname", &LuaQuest__getconsiderlevelname),
		luabind::def("gethexcolorcode", &LuaQuest__gethexcolorcode),
		luabind::def("getcurrencyid", &LuaQuest__getcurrencyid),
		luabind::def("get_class_bitmask", &LuaQuest__get_class_bitmask),
		luabind::def("get_data", &LuaQuest__get_data),
		luabind::def("get_data_expires", &LuaQuest__get_data_expires),
		luabind::def("get_data_remaining", &LuaQuest__get_data_remaining),
		luabind::def("get_deity_bitmask", &LuaQuest__get_deity_bitmask),
		luabind::def("get_dz_task_id", &LuaQuest__get_dz_task_id),
		luabind::def("getexpmodifierbycharid", (double(*)(uint32, uint32))&LuaQuest__getexpmodifierbycharid),
		luabind::def("getexpmodifierbycharid", (double(*)(uint32, uint32, int16))&LuaQuest__getexpmodifierbycharid),
		luabind::def("getfactionname", &LuaQuest__getfactionname),
		luabind::def("getinventoryslotid", &LuaQuest__getinventoryslotid),
		luabind::def("getitemcomment", &LuaQuest__getitemcomment),
		luabind::def("getitemlore", &LuaQuest__getitemlore),
		luabind::def("getitemname", &LuaQuest__getitemname),
		luabind::def("getitemstat", &LuaQuest__getitemstat),
		luabind::def("getlanguagename", &LuaQuest__getlanguagename),
		luabind::def("getldonthemename", &LuaQuest__getldonthemename),
		luabind::def("getnpcnamebyid", &LuaQuest__getnpcnamebyid),
		luabind::def("get_rule", &LuaQuest__get_rule),
		luabind::def("get_spawn_condition", (int(*)(const char*, uint16))&LuaQuest__get_spawn_condition),
		luabind::def("get_spawn_condition", (int(*)(const char*, uint32, uint16))&LuaQuest__get_spawn_condition),
		luabind::def("getcharnamebyid", &LuaQuest__getcharnamebyid),
		luabind::def("getcurrencyitemid", &LuaQuest__getcurrencyitemid),
		luabind::def("getgendername", &LuaQuest__getgendername),
		luabind::def("getdeityname", &LuaQuest__getdeityname),
		luabind::def("getenvironmentaldamagename", &LuaQuest__getenvironmentaldamagename),
		luabind::def("getguildnamebyid", &LuaQuest__getguildnamebyid),
		luabind::def("getguildidbycharid", &LuaQuest__getguildidbycharid),
		luabind::def("getgroupidbycharid", &LuaQuest__getgroupidbycharid),
		luabind::def("getinventoryslotname", &LuaQuest__getinventoryslotname),
		luabind::def("get_pet_command_name", &LuaQuest__get_pet_command_name),
		luabind::def("get_pet_type_name", &LuaQuest__get_pet_type_name),
		luabind::def("getraididbycharid", &LuaQuest__getraididbycharid),
		luabind::def("get_race_bitmask", &LuaQuest__get_race_bitmask),
		luabind::def("get_recipe_component_count", &LuaQuest__GetRecipeComponentCount),
		luabind::def("get_recipe_fail_count", &LuaQuest__GetRecipeFailCount),
		luabind::def("get_recipe_salvage_count", &LuaQuest__GetRecipeSalvageCount),
		luabind::def("get_recipe_success_count", &LuaQuest__GetRecipeSuccessCount),
		luabind::def("getracename", &LuaQuest__getracename),
		luabind::def("getremainingtimeMS", &LuaQuest__getremainingtimeMS),
		luabind::def("getspellname", &LuaQuest__getspellname),
		luabind::def("get_spell_level", &LuaQuest__get_spell_level),
		luabind::def("getspellstat", (int(*)(int32, std::string))&LuaQuest__getspellstat),
		luabind::def("getspellstat", (int(*)(int32, std::string, uint8))&LuaQuest__getspellstat),
		luabind::def("getskillname", &LuaQuest__getskillname),
		luabind::def("getlevel", &LuaQuest__getlevel),
		luabind::def("getplayerburiedcorpsecount", &LuaQuest__getplayerburiedcorpsecount),
		luabind::def("getplayercorpsecount", &LuaQuest__getplayercorpsecount),
		luabind::def("getplayercorpsecountbyzoneid", &LuaQuest__getplayercorpsecountbyzoneid),
		luabind::def("getrecipemadecount", &LuaQuest__getrecipemadecount),
		luabind::def("getrecipename", &LuaQuest__getrecipename),
		luabind::def("gettaskactivitydonecount", &LuaQuest__gettaskactivitydonecount),
		luabind::def("gettaskname", &LuaQuest__gettaskname),
		luabind::def("gettimerdurationMS", &LuaQuest__gettimerdurationMS),
		luabind::def("givecash", (void(*)(uint32))&LuaQuest__givecash),
		luabind::def("givecash", (void(*)(uint32, uint32))&LuaQuest__givecash),
		luabind::def("givecash", (void(*)(uint32, uint32, uint32))&LuaQuest__givecash),
		luabind::def("givecash", (void(*)(uint32, uint32, uint32, uint32))&LuaQuest__givecash),
		luabind::def("gmmove", &LuaQuest__gmmove),
		luabind::def("gmsay", (void(*)(const char*))&LuaQuest__gmsay),
		luabind::def("gmsay", (void(*)(const char*, int))&LuaQuest__gmsay),
		luabind::def("gmsay", (void(*)(const char*, int, bool))&LuaQuest__gmsay),
		luabind::def("gmsay", (void(*)(const char*, int, bool, int))&LuaQuest__gmsay),
		luabind::def("gmsay", (void(*)(const char*, int, bool, int, int))&LuaQuest__gmsay),
		luabind::def("has_zone_flag", &LuaQuest__has_zone_flag),
		luabind::def("hasrecipelearned", &LuaQuest__hasrecipelearned),
		luabind::def("hastimer", &LuaQuest__hastimer),
		luabind::def("incstat", &LuaQuest__incstat),
		luabind::def("isdisctome", &LuaQuest__isdisctome),
		luabind::def("isdooropen", &LuaQuest__isdooropen),
		luabind::def("ishotzone", &LuaQuest__ishotzone),
		luabind::def("ispausedtimer", &LuaQuest__ispausedtimer),
		luabind::def("istaskactive", &LuaQuest__istaskactive),
		luabind::def("istaskactivityactive", &LuaQuest__istaskactivityactive),
		luabind::def("istaskappropriate", &LuaQuest__istaskappropriate),
		luabind::def("istaskcompleted", &LuaQuest__istaskcompleted),
		luabind::def("istaskenabled", &LuaQuest__istaskenabled),
		luabind::def("itemlink", &LuaQuest__itemlink),
		luabind::def("lasttaskinset", &LuaQuest__lasttaskinset),
		luabind::def("level", &LuaQuest__level),
		luabind::def("log", &LuaQuest__log),
		luabind::def("log_combat", &LuaQuest__log_combat),
		luabind::def("marquee", (void(*)(uint32, std::string))&LuaQuest__marquee),
		luabind::def("marquee", (void(*)(uint32, std::string, uint32))&LuaQuest__marquee),
		luabind::def("marquee", (void(*)(uint32, uint32, uint32, uint32, uint32, std::string))&LuaQuest__marquee),
		luabind::def("me", &LuaQuest__me),
		luabind::def("message", &LuaQuest__message),
		luabind::def("modifynpcstat", &LuaQuest__ModifyNPCStat),
		luabind::def("movegrp", &LuaQuest__movegrp),
		luabind::def("movepc", (void(*)(int, float, float, float))&LuaQuest__movepc),
		luabind::def("movepc", (void(*)(int, float, float, float, float))&LuaQuest__movepc),
		luabind::def("moveto", (void(*)(float, float, float))&LuaQuest__moveto),
		luabind::def("moveto", (void(*)(float, float, float, float))&LuaQuest__moveto),
		luabind::def("moveto", (void(*)(float, float, float, float, bool))&LuaQuest__moveto),
		luabind::def("nexttaskinset", &LuaQuest__nexttaskinset),
		luabind::def("npcfeature", &LuaQuest__npcfeature),
		luabind::def("npcgender", &LuaQuest__npcgender),
		luabind::def("npcrace", &LuaQuest__npcrace),
		luabind::def("npcsize", &LuaQuest__npcsize),
		luabind::def("npctexture", &LuaQuest__npctexture),
		luabind::def("pause", &LuaQuest__pause),
		luabind::def("pausetimer", &LuaQuest__pausetimer),
		luabind::def("permaclass", &LuaQuest__permaclass),
		luabind::def("permagender", &LuaQuest__permagender),
		luabind::def("permarace", &LuaQuest__permarace),
		luabind::def("playerfeature", &LuaQuest__playerfeature),
		luabind::def("playergender", &LuaQuest__playergender),
		luabind::def("playerrace", &LuaQuest__playerrace),
		luabind::def("playersize", &LuaQuest__playersize),
		luabind::def("playertexture", &LuaQuest__playertexture),
		luabind::def("popup", (void(*)(const char*, const char*))&LuaQuest__popup),
		luabind::def("popup", (void(*)(const char*, const char*, int))&LuaQuest__popup),
		luabind::def("popup", (void(*)(const char*, const char*, int, int))&LuaQuest__popup),
		luabind::def("popup", (void(*)(const char*, const char*, int, int, int))&LuaQuest__popup),
		luabind::def("popupbreak", (std::string(*)())&LuaQuest__popupbreak),
		luabind::def("popupbreak", (std::string(*)(uint32))&LuaQuest__popupbreak),
		luabind::def("popupcentermessage", &LuaQuest__popupcentermessage),
		luabind::def("popupcolormessage", &LuaQuest__popupcolormessage),
		luabind::def("popupindent", (std::string(*)())&LuaQuest__popupindent),
		luabind::def("popupindent", (std::string(*)(uint32))&LuaQuest__popupindent),
		luabind::def("popuplink", (std::string(*)(std::string))&LuaQuest__popuplink),
		luabind::def("popuplink", (std::string(*)(std::string, std::string))&LuaQuest__popuplink),
		luabind::def("popuptable", &LuaQuest__popuptable),
		luabind::def("popuptablecell", (std::string(*)())&LuaQuest__popuptablecell),
		luabind::def("popuptablecell", (std::string(*)(std::string))&LuaQuest__popuptablecell),
		luabind::def("popuptablerow", &LuaQuest__popuptablerow),
		luabind::def("processmobswhilezoneempty", &LuaQuest__processmobswhilezoneempty),
		luabind::def("pvp", &LuaQuest__pvp),
		luabind::def("qs_send_query", &LuaQuest__qs_send_query),
		luabind::def("rain", &LuaQuest__rain),
		luabind::def("rebind", (void(*)(int, float, float, float))&LuaQuest__rebind),
		luabind::def("rebind", (void(*)(int, float, float, float, float))&LuaQuest__rebind),
		luabind::def("reloadzonestaticdata", &LuaQuest__reloadzonestaticdata),
		luabind::def("remove_all_expedition_lockouts_by_char_id", (void(*)(uint32))&LuaQuest__remove_all_expedition_lockouts_by_char_id),
		luabind::def("remove_all_expedition_lockouts_by_char_id", (void(*)(uint32, std::string))&LuaQuest__remove_all_expedition_lockouts_by_char_id),
		luabind::def("remove_expedition_lockout_by_char_id", &LuaQuest__remove_expedition_lockout_by_char_id),
		luabind::def("removeitem", (void(*)(uint32_t))&LuaQuest__removeitem),
		luabind::def("removeitem", (void(*)(uint32_t, int))&LuaQuest__removeitem),
		luabind::def("removeldonloss", &LuaQuest__removeldonloss),
		luabind::def("removeldonwin", &LuaQuest__removeldonwin),
		luabind::def("removetitle", &LuaQuest__removetitle),
		luabind::def("rename", &LuaQuest__rename),
		luabind::def("repopzone", (void(*)(bool))&LuaQuest__repopzone),
		luabind::def("resettaskactivity", &LuaQuest__resettaskactivity),
		luabind::def("respawn", &LuaQuest__respawn),
		luabind::def("resume", &LuaQuest__resume),
		luabind::def("resumetimer", &LuaQuest__resumetimer),
		luabind::def("rewardfaction", &LuaQuest__rewardfaction),
		luabind::def("safemove", &LuaQuest__safemove),
		luabind::def("save", &LuaQuest__save),
		luabind::def("say", (void(*)(const char*))&LuaQuest__say),
		luabind::def("say", (void(*)(const char*, uint8))&LuaQuest__say),
		luabind::def("say", (void(*)(const char*, uint8, int))&LuaQuest__say),
		luabind::def("say", (void(*)(const char*, uint8, int, int))&LuaQuest__say),
		luabind::def("say", (void(*)(const char*, uint8, int, int, int))&LuaQuest__say),
		luabind::def("saylink", (std::string(*)(std::string))&LuaQuest__saylink),
		luabind::def("saylink", (std::string(*)(std::string, bool))&LuaQuest__saylink),
		luabind::def("saylink", (std::string(*)(std::string, bool, std::string))&LuaQuest__saylink),
		luabind::def("scribespells", (int(*)(int))&LuaQuest__scribespells),
		luabind::def("scribespells", (int(*)(int, int))&LuaQuest__scribespells),
		luabind::def("secondstotime", &LuaQuest__secondstotime),
		luabind::def("selfcast", &LuaQuest__selfcast),
		luabind::def("send_player_handin_event", &LuaQuest__send_player_handin_event),
		luabind::def("send_channel_message", (void(*)(uint8, uint32, uint8, uint8, const char*))&LuaQuest__send_channel_message),
		luabind::def("setaaexpmodifierbycharid", (void(*)(uint32, uint32, double))&LuaQuest__setaaexpmodifierbycharid),
		luabind::def("setaaexpmodifierbycharid", (void(*)(uint32, uint32, double, int16))&LuaQuest__setaaexpmodifierbycharid),
		luabind::def("set_data", (void(*)(std::string, std::string))&LuaQuest__set_data),
		luabind::def("set_data", (void(*)(std::string, std::string, std::string))&LuaQuest__set_data),
		luabind::def("set_proximity", (void(*)(float, float, float, float))&LuaQuest__set_proximity),
		luabind::def("set_proximity", (void(*)(float, float, float, float, float, float))&LuaQuest__set_proximity),
		luabind::def("set_proximity", (void(*)(float, float, float, float, float, float, bool))&LuaQuest__set_proximity),
		luabind::def("set_proximity_range", (void(*)(float, float))&LuaQuest__set_proximity_range),
		luabind::def("set_proximity_range", (void(*)(float, float, float))&LuaQuest__set_proximity_range),
		luabind::def("set_proximity_range", (void(*)(float, float, float, bool))&LuaQuest__set_proximity_range),
		luabind::def("set_rule", &LuaQuest__set_rule),
		luabind::def("set_zone_flag", &LuaQuest__set_zone_flag),
		luabind::def("setallskill", &LuaQuest__setallskill),
		luabind::def("setanim", &LuaQuest__setanim),
		luabind::def("setexpmodifierbycharid", (void(*)(uint32, uint32, double))&LuaQuest__setexpmodifierbycharid),
		luabind::def("setexpmodifierbycharid", (void(*)(uint32, uint32, double, int16))&LuaQuest__setexpmodifierbycharid),
		luabind::def("setglobal", &LuaQuest__setglobal),
		luabind::def("setguild", &LuaQuest__setguild),
		luabind::def("sethp", &LuaQuest__sethp),
		luabind::def("sethotzone", &LuaQuest__sethotzone),
		luabind::def("setlanguage", &LuaQuest__setlanguage),
		luabind::def("setnexthpevent", &LuaQuest__setnexthpevent),
		luabind::def("setnextinchpevent", &LuaQuest__setnextinchpevent),
		luabind::def("setskill", &LuaQuest__setskill),
		luabind::def("setsky", &LuaQuest__setsky),
		luabind::def("setstat", &LuaQuest__setstat),
		luabind::def("settarget", &LuaQuest__settarget),
		luabind::def("settime", (void(*)(int, int))&LuaQuest__settime),
		luabind::def("settime", (void(*)(int, int, bool))&LuaQuest__settime),
		luabind::def("settimer", (void(*)(std::string, uint32))&LuaQuest__settimer),
		luabind::def("settimerMS", (void(*)(std::string, uint32))&LuaQuest__settimerMS),
		luabind::def("sfollow", &LuaQuest__sfollow),
		luabind::def("shout", &LuaQuest__shout),
		luabind::def("shout2", &LuaQuest__shout2),
		luabind::def("showgrid", &LuaQuest__showgrid),
		luabind::def("signal", (void(*)(int))&LuaQuest__signal),
		luabind::def("signal", (void(*)(int, int))&LuaQuest__signal),
		luabind::def("signalwith", (void(*)(int, int))&LuaQuest__signalwith),
		luabind::def("signalwith", (void(*)(int, int, int))&LuaQuest__signalwith),
		luabind::def("silent_saylink", (std::string(*)(std::string))&LuaQuest__silent_saylink),
		luabind::def("silent_saylink", (std::string(*)(std::string, std::string))&LuaQuest__silent_saylink),
		luabind::def("snow", &LuaQuest__snow),
		luabind::def("spawn", &LuaQuest__spawn),
		luabind::def("spawn2", &LuaQuest__spawn2),
		luabind::def("spawn_condition", (void(*)(const char*, uint16, int16))&LuaQuest__spawn_condition),
		luabind::def("spawn_condition", (void(*)(const char*, uint32_t, uint16, int16))&LuaQuest__spawn_condition),
		luabind::def("spawn_from_spawn2", &LuaQuest__spawn_from_spawn2),
		luabind::def("start", &LuaQuest__start),
		luabind::def("stop", &LuaQuest__stop),
		luabind::def("stopalltimers", &LuaQuest__stopalltimers),
		luabind::def("stoptimer", &LuaQuest__stoptimer),
		luabind::def("summonallplayercorpses", &LuaQuest__summonallplayercorpses),
		luabind::def("summonburiedplayercorpse", &LuaQuest__summonburiedplayercorpse),
		luabind::def("summonitem", (void(*)(int))&LuaQuest__summonitem),
		luabind::def("summonitem", (void(*)(int, int))&LuaQuest__summonitem),
		luabind::def("surname", &LuaQuest__surname),
		luabind::def("targlobal", &LuaQuest__targlobal),
		luabind::def("task_setselector", (void(*)(int))&LuaQuest__task_setselector),
		luabind::def("task_setselector", (void(*)(int, bool))&LuaQuest__task_setselector),
		luabind::def("tasktimeleft", &LuaQuest__tasktimeleft),
		luabind::def("timetoseconds", &LuaQuest__timetoseconds),
		luabind::def("toggle_spawn_event", &LuaQuest__toggle_spawn_event),
		luabind::def("toggledoorstate", &LuaQuest__toggledoorstate),
		luabind::def("tracknpc", &LuaQuest__tracknpc),
		luabind::def("traindisc", &LuaQuest__traindisc),
		luabind::def("traindiscs", (int(*)(int))&LuaQuest__traindiscs),
		luabind::def("traindiscs", (int(*)(int, int))&LuaQuest__traindiscs),
		luabind::def("unique_spawn", (int(*)(int, int, int, float, float, float))&LuaQuest__unique_spawn),
		luabind::def("unique_spawn", (int(*)(int, int, int, float, float, float, float))&LuaQuest__unique_spawn),
		luabind::def("unscribespells", &LuaQuest__unscribespells),
		luabind::def("untraindiscs", &LuaQuest__untraindiscs),
		luabind::def("updatespawntimer", &LuaQuest__UpdateSpawnTimer),
		luabind::def("updatetaskactivity", (void(*)(int, int))&LuaQuest__updatetaskactivity),
		luabind::def("updatetaskactivity", (void(*)(int, int, int))&LuaQuest__updatetaskactivity),
		luabind::def("updatetaskactivity", (void(*)(int, int, int, bool))&LuaQuest__updatetaskactivity),
		luabind::def("UpdateZoneHeader", &LuaQuest__UpdateZoneHeader),
		luabind::def("varlink", (std::string(*)(uint32))&LuaQuest__varlink),
		luabind::def("varlink", (std::string(*)(uint32, int16))&LuaQuest__varlink),
		luabind::def("varlink", (std::string(*)(uint32, int16, uint32))&LuaQuest__varlink),
		luabind::def("varlink", (std::string(*)(uint32, int16, uint32, uint32))&LuaQuest__varlink),
		luabind::def("varlink", (std::string(*)(uint32, int16, uint32, uint32, uint32))&LuaQuest__varlink),
		luabind::def("varlink", (std::string(*)(uint32, int16, uint32, uint32, uint32, uint32))&LuaQuest__varlink),
		luabind::def("varlink", (std::string(*)(uint32, int16, uint32, uint32, uint32, uint32, uint32))&LuaQuest__varlink),
		luabind::def("varlink", (std::string(*)(uint32, int16, uint32, uint32, uint32, uint32, uint32, uint32))&LuaQuest__varlink),
		luabind::def("varlink", (std::string(*)(uint32, int16, uint32, uint32, uint32, uint32, uint32, uint32, bool))&LuaQuest__varlink),
		luabind::def("voicetell", &LuaQuest__voicetell),
		luabind::def("we", &LuaQuest__we),
		luabind::def("wearchange", (void(*)(uint8, uint32))&LuaQuest__wearchange),
		luabind::def("wearchange", (void(*)(uint8, uint32, uint32))&LuaQuest__wearchange),
		luabind::def("wearchange", (void(*)(uint8, uint32, uint32, uint32))&LuaQuest__wearchange),
		luabind::def("whisper", &LuaQuest__whisper),
		luabind::def("write", &LuaQuest__write),
		luabind::def("ze", &LuaQuest__ze),
		luabind::def("zone", &LuaQuest__zone),
		luabind::def("zonemarquee", (void(*)(uint32, std::string))&LuaQuest__zonemarquee),
		luabind::def("zonemarquee", (void(*)(uint32, std::string, uint32))&LuaQuest__zonemarquee),
		luabind::def("zonemarquee", (void(*)(uint32, uint32, uint32, uint32, uint32, std::string))&LuaQuest__zonemarquee),
		luabind::def("zonegroup", &LuaQuest__zonegroup),
		luabind::def("zoneraid", &LuaQuest__zoneraid),
		luabind::def("is_classic_enabled", &LuaQuest__IsClassicEnabled),
		luabind::def("is_the_ruins_of_kunark_enabled", &LuaQuest__IsTheRuinsOfKunarkEnabled),
		luabind::def("is_the_scars_of_velious_enabled", &LuaQuest__IsTheScarsOfVeliousEnabled),
		luabind::def("is_the_shadows_of_luclin_enabled", &LuaQuest__IsTheShadowsOfLuclinEnabled),
		luabind::def("is_the_planes_of_power_enabled", &LuaQuest__IsThePlanesOfPowerEnabled),
		luabind::def("is_the_legacy_of_ykesha_enabled", &LuaQuest__IsTheLegacyOfYkeshaEnabled),
		luabind::def("is_lost_dungeons_of_norrath_enabled", &LuaQuest__IsLostDungeonsOfNorrathEnabled),
		luabind::def("is_gates_of_discord_enabled", &LuaQuest__IsGatesOfDiscordEnabled),
		luabind::def("is_omens_of_war_enabled", &LuaQuest__IsOmensOfWarEnabled),
		luabind::def("is_dragons_of_norrath_enabled", &LuaQuest__IsDragonsOfNorrathEnabled),
		luabind::def("is_depths_of_darkhollow_enabled", &LuaQuest__IsDepthsOfDarkhollowEnabled),
		luabind::def("is_prophecy_of_ro_enabled", &LuaQuest__IsProphecyOfRoEnabled),
		luabind::def("is_the_serpents_spine_enabled", &LuaQuest__IsTheSerpentsSpineEnabled),
		luabind::def("is_the_buried_sea_enabled", &LuaQuest__IsTheBuriedSeaEnabled),
		luabind::def("is_secrets_of_faydwer_enabled", &LuaQuest__IsSecretsOfFaydwerEnabled),
		luabind::def("is_seeds_of_destruction_enabled", &LuaQuest__IsSeedsOfDestructionEnabled),
		luabind::def("is_underfoot_enabled", &LuaQuest__IsUnderfootEnabled),
		luabind::def("is_house_of_thule_enabled", &LuaQuest__IsHouseOfThuleEnabled),
		luabind::def("is_veil_of_alaris_enabled", &LuaQuest__IsVeilOfAlarisEnabled),
		luabind::def("is_rain_of_fear_enabled", &LuaQuest__IsRainOfFearEnabled),
		luabind::def("is_call_of_the_forsaken_enabled", &LuaQuest__IsCallOfTheForsakenEnabled),
		luabind::def("is_the_darkened_sea_enabled", &LuaQuest__IsTheDarkenedSeaEnabled),
		luabind::def("is_the_broken_mirror_enabled", &LuaQuest__IsTheBrokenMirrorEnabled),
		luabind::def("is_empires_of_kunark_enabled", &LuaQuest__IsEmpiresOfKunarkEnabled),
		luabind::def("is_ring_of_scale_enabled", &LuaQuest__IsRingOfScaleEnabled),
		luabind::def("is_the_burning_lands_enabled", &LuaQuest__IsTheBurningLandsEnabled),
		luabind::def("is_torment_of_velious_enabled", &LuaQuest__IsTormentOfVeliousEnabled),
		luabind::def("is_current_expansion_classic", &LuaQuest__IsCurrentExpansionClassic),
		luabind::def("is_current_expansion_the_ruins_of_kunark", &LuaQuest__IsCurrentExpansionTheRuinsOfKunark),
		luabind::def("is_current_expansion_the_scars_of_velious", &LuaQuest__IsCurrentExpansionTheScarsOfVelious),
		luabind::def("is_current_expansion_the_shadows_of_luclin", &LuaQuest__IsCurrentExpansionTheShadowsOfLuclin),
		luabind::def("is_current_expansion_the_planes_of_power", &LuaQuest__IsCurrentExpansionThePlanesOfPower),
		luabind::def("is_current_expansion_the_legacy_of_ykesha", &LuaQuest__IsCurrentExpansionTheLegacyOfYkesha),
		luabind::def("is_current_expansion_lost_dungeons_of_norrath", &LuaQuest__IsCurrentExpansionLostDungeonsOfNorrath),
		luabind::def("is_current_expansion_gates_of_discord", &LuaQuest__IsCurrentExpansionGatesOfDiscord),
		luabind::def("is_current_expansion_omens_of_war", &LuaQuest__IsCurrentExpansionOmensOfWar),
		luabind::def("is_current_expansion_dragons_of_norrath", &LuaQuest__IsCurrentExpansionDragonsOfNorrath),
		luabind::def("is_current_expansion_depths_of_darkhollow", &LuaQuest__IsCurrentExpansionDepthsOfDarkhollow),
		luabind::def("is_current_expansion_prophecy_of_ro", &LuaQuest__IsCurrentExpansionProphecyOfRo),
		luabind::def("is_current_expansion_the_serpents_spine", &LuaQuest__IsCurrentExpansionTheSerpentsSpine),
		luabind::def("is_current_expansion_the_buried_sea", &LuaQuest__IsCurrentExpansionTheBuriedSea),
		luabind::def("is_current_expansion_secrets_of_faydwer", &LuaQuest__IsCurrentExpansionSecretsOfFaydwer),
		luabind::def("is_current_expansion_seeds_of_destruction", &LuaQuest__IsCurrentExpansionSeedsOfDestruction),
		luabind::def("is_current_expansion_underfoot", &LuaQuest__IsCurrentExpansionUnderfoot),
		luabind::def("is_current_expansion_house_of_thule", &LuaQuest__IsCurrentExpansionHouseOfThule),
		luabind::def("is_current_expansion_veil_of_alaris", &LuaQuest__IsCurrentExpansionVeilOfAlaris),
		luabind::def("is_current_expansion_rain_of_fear", &LuaQuest__IsCurrentExpansionRainOfFear),
		luabind::def("is_current_expansion_call_of_the_forsaken", &LuaQuest__IsCurrentExpansionCallOfTheForsaken),
		luabind::def("is_current_expansion_the_darkened_sea", &LuaQuest__IsCurrentExpansionTheDarkenedSea),
		luabind::def("is_current_expansion_the_broken_mirror", &LuaQuest__IsCurrentExpansionTheBrokenMirror),
		luabind::def("is_current_expansion_empires_of_kunark", &LuaQuest__IsCurrentExpansionEmpiresOfKunark),
		luabind::def("is_current_expansion_ring_of_scale", &LuaQuest__IsCurrentExpansionRingOfScale),
		luabind::def("is_current_expansion_the_burning_lands", &LuaQuest__IsCurrentExpansionTheBurningLands),
		luabind::def("is_current_expansion_torment_of_velious", &LuaQuest__IsCurrentExpansionTormentOfVelious),
		luabind::def("is_content_flag_enabled", &LuaQuest__IsContentFlagEnabled),
		luabind::def("set_content_flag", &LuaQuest__SetContentFlag)
	];
}

#endif
