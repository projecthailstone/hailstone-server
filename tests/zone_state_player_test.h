#pragma once

// Players in the zone state (common/zone_state/player_records.h, docs/server/zone-state.md 3.11, 16.14; slice
// S5-16): the player, player_full, session, group, raid and trade records; the rules a load follows (offers kept or
// cancelled, a trade's accept flags cleared, a carried character copy used only with the lease's sequences); and what
// a load holds for a player who is not in the zone (its bots, mercs and pets, made at its arrival: question 17.13).
// Clients cannot be built in a unit test; the zone code that reads and fills them is zone/zone_state_client.cpp, and
// the member checklist is tests/zone_state_client_members_test.h.

#include "common/timer.h"
#include "common/zone_state/companion_records.h"
#include "common/zone_state/format.h"
#include "common/zone_state/npc_ai_records.h"
#include "common/zone_state/player_records.h"
#include "common/zone_state/schema.h"
#include "cppunit/cpptest.h"

#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

class ZoneStatePlayerTest : public Test::Suite {
public:
	ZoneStatePlayerTest()
	{
		TEST_ADD(ZoneStatePlayerTest::RoundTripTest);
		TEST_ADD(ZoneStatePlayerTest::EqualBytesTest);
		TEST_ADD(ZoneStatePlayerTest::DefaultsLeftOutTest);
		TEST_ADD(ZoneStatePlayerTest::EmptySpeaksTest);
		TEST_ADD(ZoneStatePlayerTest::OldStateSilentTest);
		TEST_ADD(ZoneStatePlayerTest::MalformedRefusedTest);
		TEST_ADD(ZoneStatePlayerTest::OffersInPlaceTest);
		TEST_ADD(ZoneStatePlayerTest::OffersTakeoverTest);
		TEST_ADD(ZoneStatePlayerTest::TradeAfterLoadTest);
		TEST_ADD(ZoneStatePlayerTest::UseCarriedCopyTest);
		TEST_ADD(ZoneStatePlayerTest::PlanHeldTest);
		TEST_ADD(ZoneStatePlayerTest::PlanArrivalTest);
		TEST_ADD(ZoneStatePlayerTest::HoldAndSessionTest);
		TEST_ADD(ZoneStatePlayerTest::NoContentFeedTokenTest);
		TEST_ADD(ZoneStatePlayerTest::TimerNamesTest);
		TEST_ADD(ZoneStatePlayerTest::ZoneInHoldTest);
		TEST_ADD(ZoneStatePlayerTest::ItemTimerMatchTest);
	}

private:
	using PlayerState = hs::zone_state::PlayerState;

	static hs::zone_state::Header TestHeader()
	{
		hs::zone_state::Header h;
		h.zone_id = 2;
		h.seq     = 91;
		return h;
	}

	static std::string Save(const PlayerState &s)
	{
		hs::zone_state::StateBuilder b;
		hs::zone_state::AddPlayers(b, s);
		std::string error;
		const std::string blob = b.Finish(TestHeader(), error);
		if (blob.empty()) {
			throw std::runtime_error("save: " + error);
		}
		return blob;
	}

	static bool Load(const std::string &blob, PlayerState &out, std::string &error,
		std::vector<std::string> *skipped_out = nullptr)
	{
		hs::zone_state::Blob parsed;
		if (!hs::zone_state::ParseBlob(blob, parsed, error)) {
			return false;
		}
		std::vector<std::string> skipped;
		const bool ok = hs::zone_state::ReadPlayers(parsed, out, skipped, error);
		if (skipped_out) {
			*skipped_out = skipped;
		}
		return ok;
	}

	static hs::zone_state::TimerState Running(int64 remaining, uint32 period)
	{
		hs::zone_state::TimerState t;
		t.enabled           = true;
		t.remaining_ms      = remaining;
		t.period_ms         = period;
		t.set_at_trigger_ms = period;
		return t;
	}

	static constexpr uint64 kUidA = 0x0D00000000000101ull;
	static constexpr uint64 kUidB = 0x0D00000000000102ull;

	static hs::zone_state::PlayerRecord Player(uint32 cid, const char *name)
	{
		hs::zone_state::PlayerRecord r;
		r.character_id = cid;
		r.account_id   = cid + 1000;
		r.entity_id    = static_cast<uint16>(cid);
		r.name         = name;
		r.x            = 10.5f;
		r.y            = -20.25f;
		r.z            = 3.0f;
		r.heading      = 128.0f;
		r.hp           = 950;
		r.mana         = 400;
		r.endurance    = 300;
		return r;
	}

	static PlayerState Sample()
	{
		namespace zs = hs::zone_state;
		PlayerState s;
		s.has_players = true;
		zs::PlayerRecord a = Player(7, "Alpha");
		a.target          = zs::MobRef{9, kUidB, 8};
		a.auto_attack     = true;
		a.appearance      = 1;
		a.afk             = true;
		a.manual_afk      = true;
		a.lfg             = true;
		a.merchant        = zs::MobRef{40, 0x0400000000000040ull, 0};
		a.rez_xp          = 12345;
		a.rez_corpse_db_id = 77;
		a.rez_spell_id    = 391;
		a.rez_corpse_name = "Alpha's corpse";
		a.translocate_pending = true;
		a.translocate_time    = 1765000000;
		a.translocate_zone_id = 202;
		a.translocate_x       = 1.0f;
		a.translocate_spell_id = 1422;
		a.duel_target     = zs::MobRef{9, kUidB, 8};
		a.guild_invitation = true;
		a.summon_zone_id  = 2;
		a.summon_x        = 5.0f;
		a.zone_mode       = 4;
		a.hs_protocol     = 5;
		a.hs_caps         = 0x1F;
		a.hs_content      = 3;
		a.tellsoff        = true;
		a.pvp_prompt_pending = true;
		a.pvp_prompt_age_ms  = 1500;
		a.pet             = zs::MobRef{31, 0x0500000000000031ull, 0};
		a.tradeskill_object_entity_id = 55;
		a.save_seq   = 41; // S5-20 (players 1.1)
		a.seqs_known = true;
		a.timers.push_back(zs::PlayerTimerRecord{zs::kPlayerTimerCamp, Running(25000, 29000)});
		a.timers.push_back(zs::PlayerTimerRecord{zs::kPlayerTimerRest, Running(1000, 1000)});
		zs::PlayerItemTimerRecord it;
		it.slot   = 23;
		it.serial = 4242;
		it.item_id = 13005;
		it.name   = "clicky";
		it.timer  = Running(60000, 0);
		a.item_timers.push_back(it);
		s.players[kUidA] = a;
		zs::PlayerRecord b = Player(8, "Bravo");
		b.feigned = true;
		s.players[kUidB] = b;

		zs::PlayerFullRecord f;
		f.character_id = 7;
		f.unit_seq     = 11;
		f.save_seq     = 4;
		f.seqs_known   = true;
		f.layout       = zs::PlayerFullLayout(100, 50);
		f.profile      = std::string(100, '\x01');
		f.extended     = std::string(50, '\x02');
		f.inventory.push_back(zs::PlayerFullItemRecord{0, "item-0"});
		f.inventory.push_back(zs::PlayerFullItemRecord{2000, "bank-0"});
		s.full[kUidA] = f;

		s.sessions[kUidA] = zs::SessionRecord{7, std::string("\x01\x02\x00\x03", 4)};

		zs::GroupRecord g;
		g.group_id = 33;
		g.leader   = "Alpha";
		g.members.push_back(zs::GroupMemberRecord{"Alpha", 7, zs::MemberKind::kClient, true});
		g.members.push_back(zs::GroupMemberRecord{"Bravo", 8, zs::MemberKind::kClient, true});
		g.members.push_back(zs::GroupMemberRecord{"Botty", 0, zs::MemberKind::kBot, true});
		g.main_tank = "Bravo";
		s.groups[zs::GroupUid(33)] = g;

		zs::RaidRecord r;
		r.raid_id = 5;
		r.leader  = "Alpha";
		zs::RaidMemberRecord rm;
		rm.name = "Alpha";
		rm.character_id = 7;
		rm.group_number = 0;
		rm.group_leader = true;
		rm.raid_leader  = true;
		rm.here = true;
		r.members.push_back(rm);
		zs::RaidMemberRecord rm2;
		rm2.name = "Zed";
		rm2.character_id = 99;
		r.members.push_back(rm2);
		s.raids[zs::RaidUid(5)] = r;

		zs::TradeRecord t;
		t.a_character_id = 7;
		t.b_character_id = 8;
		t.a_state = zs::TradeSide::kAccepted;
		t.a_coin  = zs::TradeCoin{1, 2, 3, 4};
		s.trades[zs::TradeUid(7, 8)] = t;
		return s;
	}

	void RoundTripTest()
	{
		const PlayerState s = Sample();
		PlayerState back;
		std::string error;
		TEST_ASSERT_MSG(Load(Save(s), back, error), error.c_str());
		TEST_ASSERT(back.has_players);
		TEST_ASSERT(back.players == s.players);
		TEST_ASSERT(back.full == s.full);
		TEST_ASSERT(back.sessions == s.sessions);
		TEST_ASSERT(back.groups == s.groups);
		TEST_ASSERT(back.raids == s.raids);
		TEST_ASSERT(back.trades == s.trades);
		TEST_ASSERT(back == s);
	}

	void EqualBytesTest()
	{
		const std::string one = Save(Sample());
		PlayerState back;
		std::string error;
		TEST_ASSERT_MSG(Load(one, back, error), error.c_str());
		TEST_ASSERT(Save(back) == one);
	}

	void DefaultsLeftOutTest()
	{
		namespace zs = hs::zone_state;
		// A player with only its character id: everything else at its default writes nothing.
		zs::PlayerRecord bare;
		bare.character_id = 7;
		zs::Fields only_id;
		only_id.Varint(zs::kTagPlayerCharacterId, 7);
		TEST_ASSERT(zs::EncodePlayer(bare).bytes() == only_id.bytes());
		// The zone mode's default is "no zone request" (ZoneUnsolicited), which is not written.
		TEST_ASSERT_EQUALS(bare.zone_mode, zs::kZoneModeIdle);
		zs::PlayerRecord with_mode = bare;
		with_mode.zone_mode = 0;
		only_id.Varint(zs::kTagPlayerZoneMode, 0);
		TEST_ASSERT(zs::EncodePlayer(with_mode).bytes() == only_id.bytes());
		PlayerState s;
		s.has_players = true;
		s.players[kUidA] = with_mode;
		PlayerState back;
		std::string error;
		TEST_ASSERT_MSG(Load(Save(s), back, error), error.c_str());
		TEST_ASSERT_EQUALS(back.players[kUidA].zone_mode, 0u);
		// A raid member's group number defaults to groupless.
		zs::RaidMemberRecord rm;
		TEST_ASSERT_EQUALS(rm.group_number, 0xFFFFFFFFu);
	}

	void EmptySpeaksTest()
	{
		// No players: sections 13, 15 and 16 are still written (the state speaks for the zone's players: none).
		PlayerState s;
		s.has_players = true;
		PlayerState back;
		std::string error;
		TEST_ASSERT_MSG(Load(Save(s), back, error), error.c_str());
		TEST_ASSERT(back.has_players);
		TEST_ASSERT(back.players.empty());
	}

	void OldStateSilentTest()
	{
		// A blob without section 13 (a state from before S5-16) does not speak for players.
		hs::zone_state::StateBuilder b;
		std::string error;
		const std::string blob = b.Finish(TestHeader(), error);
		TEST_ASSERT_MSG(!blob.empty(), error.c_str());
		PlayerState back;
		TEST_ASSERT_MSG(Load(blob, back, error), error.c_str());
		TEST_ASSERT(!back.has_players);
	}

	void MalformedRefusedTest()
	{
		namespace zs = hs::zone_state;
		std::string error;
		{
			PlayerState s = Sample();
			s.players[kUidB].character_id = 0; // a player with no character
			PlayerState back;
			TEST_ASSERT(!Load(Save(s), back, error));
		}
		{
			PlayerState s = Sample();
			s.players[kUidB].character_id = 7; // the same character twice
			PlayerState back;
			TEST_ASSERT(!Load(Save(s), back, error));
		}
		{
			PlayerState s = Sample();
			std::swap(s.players[kUidA].timers[0], s.players[kUidA].timers[1]); // timers out of order
			PlayerState back;
			TEST_ASSERT(!Load(Save(s), back, error));
		}
		{
			PlayerState s = Sample();
			zs::TradeRecord t = s.trades.begin()->second;
			std::swap(t.a_character_id, t.b_character_id); // the higher id first
			s.trades.clear();
			s.trades[zs::TradeUid(7, 8)] = t;
			PlayerState back;
			TEST_ASSERT(!Load(Save(s), back, error));
		}
		{
			PlayerState s = Sample();
			zs::TradeRecord t;
			t.a_character_id = 7;
			t.b_character_id = 7; // with itself
			s.trades.clear();
			s.trades[zs::TradeUid(7, 7)] = t;
			PlayerState back;
			TEST_ASSERT(!Load(Save(s), back, error));
		}
		{
			PlayerState s = Sample();
			zs::GroupRecord g = s.groups.begin()->second;
			s.groups.clear();
			s.groups[zs::GroupUid(34)] = g; // uid does not name its group id
			PlayerState back;
			TEST_ASSERT(!Load(Save(s), back, error));
		}
		{
			PlayerState s = Sample();
			std::swap(s.full[kUidA].inventory[0], s.full[kUidA].inventory[1]); // slots out of order
			PlayerState back;
			TEST_ASSERT(!Load(Save(s), back, error));
		}
	}

	void OffersInPlaceTest()
	{
		namespace zs = hs::zone_state;
		const zs::PlayerRecord a = Sample().players[kUidA];
		for (zs::LoadKind k : {zs::LoadKind::kInPlace, zs::LoadKind::kMove}) {
			std::vector<std::string> cancelled;
			const zs::PlayerRecord r = zs::OffersAfterLoad(k, a, cancelled);
			TEST_ASSERT(cancelled.empty());
			TEST_ASSERT(r == a);
		}
	}

	void OffersTakeoverTest()
	{
		namespace zs = hs::zone_state;
		const zs::PlayerRecord a = Sample().players[kUidA];
		std::vector<std::string> cancelled;
		const zs::PlayerRecord r = zs::OffersAfterLoad(zs::LoadKind::kTakeover, a, cancelled);
		// The rez offer stays (the corpse is in the DB and the offer is worth exp).
		TEST_ASSERT(r.HasRezOffer());
		TEST_ASSERT_EQUALS(r.rez_xp, a.rez_xp);
		TEST_ASSERT_EQUALS(r.rez_corpse_name, a.rez_corpse_name);
		// Translocate, a pending duel, the guild invitation and the zone summon go.
		TEST_ASSERT(!r.translocate_pending);
		TEST_ASSERT_EQUALS(r.translocate_zone_id, 0u);
		TEST_ASSERT(r.duel_target.empty());
		TEST_ASSERT(!r.guild_invitation);
		TEST_ASSERT_EQUALS(r.summon_zone_id, 0u);
		TEST_ASSERT_EQUALS(r.zone_mode, zs::kZoneModeIdle);
		TEST_ASSERT_EQUALS(cancelled.size(), static_cast<size_t>(4));
		// An accepted duel stays.
		zs::PlayerRecord duel = a;
		duel.duel_accepted = true;
		cancelled.clear();
		const zs::PlayerRecord d = zs::OffersAfterLoad(zs::LoadKind::kTakeover, duel, cancelled);
		TEST_ASSERT(!d.duel_target.empty());
		TEST_ASSERT(d.duel_accepted);
		// A sacrifice offer goes.
		zs::PlayerRecord sac = Player(9, "Sac");
		sac.sacrifice_pending = true;
		sac.sacrifice_caster  = zs::MobRef{3, 0, 4};
		cancelled.clear();
		const zs::PlayerRecord sr = zs::OffersAfterLoad(zs::LoadKind::kTakeover, sac, cancelled);
		TEST_ASSERT(!sr.sacrifice_pending);
		TEST_ASSERT(sr.sacrifice_caster.empty());
		TEST_ASSERT_EQUALS(cancelled.size(), static_cast<size_t>(1));
	}

	void TradeAfterLoadTest()
	{
		namespace zs = hs::zone_state;
		const zs::TradeRecord t = Sample().trades.begin()->second;
		zs::TradeRecord out;
		for (zs::LoadKind k : {zs::LoadKind::kInPlace, zs::LoadKind::kMove}) {
			TEST_ASSERT(zs::TradeAfterLoad(k, t, out));
			// Both sides must accept again; the coin stays.
			TEST_ASSERT(out.a_state == zs::TradeSide::kTrading);
			TEST_ASSERT(out.b_state == zs::TradeSide::kTrading);
			TEST_ASSERT(out.a_coin == t.a_coin);
			TEST_ASSERT_EQUALS(out.a_character_id, t.a_character_id);
		}
		TEST_ASSERT(!zs::TradeAfterLoad(zs::LoadKind::kTakeover, t, out));
		TEST_ASSERT_EQUALS(zs::TradeUid(8, 7), zs::TradeUid(7, 8));
	}

	void UseCarriedCopyTest()
	{
		namespace zs = hs::zone_state;
		const zs::PlayerFullRecord f = Sample().full[kUidA];
		const uint64 layout = zs::PlayerFullLayout(100, 50);
		TEST_ASSERT(layout != zs::PlayerFullLayout(101, 50));
		TEST_ASSERT(zs::UseCarriedCopy(f, zs::LeaseSeqs{11, 4, true}, layout) == zs::FullCopyUse::kUse);
		TEST_ASSERT(zs::UseCarriedCopy(f, zs::LeaseSeqs{12, 4, true}, layout) == zs::FullCopyUse::kSeqsDiffer);
		TEST_ASSERT(zs::UseCarriedCopy(f, zs::LeaseSeqs{11, 5, true}, layout) == zs::FullCopyUse::kSeqsDiffer);
		TEST_ASSERT(zs::UseCarriedCopy(f, zs::LeaseSeqs{11, 4, false}, layout) == zs::FullCopyUse::kNoSeqs);
		TEST_ASSERT(zs::UseCarriedCopy(f, zs::LeaseSeqs{11, 4, true}, layout + 1) == zs::FullCopyUse::kLayout);
		zs::PlayerFullRecord unknown = f;
		unknown.seqs_known = false;
		TEST_ASSERT(zs::UseCarriedCopy(unknown, zs::LeaseSeqs{11, 4, true}, layout) == zs::FullCopyUse::kNoSeqs);
		zs::PlayerFullRecord empty = f;
		empty.profile.clear();
		TEST_ASSERT(zs::UseCarriedCopy(empty, zs::LeaseSeqs{11, 4, true}, layout) == zs::FullCopyUse::kEmpty);
		TEST_ASSERT(std::strlen(zs::FullCopyUseName(zs::FullCopyUse::kSeqsDiffer)) > 0);
	}

	static hs::zone_state::CompanionState Companions()
	{
		namespace zs = hs::zone_state;
		zs::CompanionState c;
		zs::BotRecord bot;
		bot.bot_id = 501;
		bot.owner_character_id = 7;
		bot.core.name = "Botty";
		c.bots[0x0700000000000501ull] = bot;
		zs::BotRecord other;
		other.bot_id = 502;
		other.owner_character_id = 8; // Bravo is here: not held
		other.core.name = "Other";
		c.bots[0x0700000000000502ull] = other;
		zs::MercRecord merc;
		merc.merc_id = 61;
		merc.owner_character_id = 7;
		merc.core.name = "Mercy";
		c.mercs[0x0800000000000061ull] = merc;
		zs::PetRecord pet;
		pet.core.name   = "Gobaner";
		pet.owner       = zs::MobRef{7, kUidA, 7};
		pet.owner_kind  = zs::OwnerKind::kClient;
		pet.pet_type    = 0;
		pet.spell_id    = 632;
		c.pets[0x0500000000000031ull] = pet;
		zs::PetRecord bot_pet;
		bot_pet.core.name  = "Botpet";
		bot_pet.owner      = zs::MobRef{50, 0x0700000000000501ull, 0};
		bot_pet.owner_kind = zs::OwnerKind::kBot;
		bot_pet.pet_type   = 0;
		c.pets[0x0500000000000032ull] = bot_pet;
		zs::PetRecord npc_pet;
		npc_pet.core.name  = "Npcpet";
		npc_pet.owner_kind = zs::OwnerKind::kNpc;
		c.pets[0x0500000000000033ull] = npc_pet;
		return c;
	}

	static hs::zone_state::NpcCombatState Combat()
	{
		namespace zs = hs::zone_state;
		zs::NpcCombatState c;
		c.has_buffs = c.has_hate = c.has_ai = true;
		zs::BuffsRecord b;
		zs::BuffRecord one;
		one.slot = 0;
		one.spell_id = 278;
		one.tics_remaining = 40;
		b.buffs.push_back(one);
		c.buffs[kUidA] = b;                       // Alpha's own
		c.buffs[0x0700000000000501ull] = b;       // its bot's
		c.buffs[kUidB] = b;                       // Bravo's (here: not held)
		zs::HateRecord h;
		h.feign_memory.insert(99);
		c.hate[0x0500000000000031ull] = h;        // its pet's
		c.ai[0x0800000000000061ull] = zs::AiRecord{}; // its merc's
		return c;
	}

	void PlanHeldTest()
	{
		namespace zs = hs::zone_state;
		const PlayerState s = Sample();
		const auto held = zs::PlanHeld(s, Companions(), Combat(), {8}); // Bravo is here, Alpha is not
		TEST_ASSERT_EQUALS(held.size(), static_cast<size_t>(1));
		const zs::HeldPlayer &h = held.at(7);
		TEST_ASSERT_EQUALS(h.uid, kUidA);
		TEST_ASSERT(h.player.has_value() && h.player->name == "Alpha");
		TEST_ASSERT(h.session.has_value());
		TEST_ASSERT(h.full.has_value());
		TEST_ASSERT_EQUALS(h.companions.bots.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(h.companions.mercs.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(h.companions.pets.size(), static_cast<size_t>(2)); // its pet and its bot's pet
		TEST_ASSERT(h.combat.buffs.count(kUidA));
		TEST_ASSERT(h.combat.buffs.count(0x0700000000000501ull));
		TEST_ASSERT(!h.combat.buffs.count(kUidB));
		TEST_ASSERT(h.combat.hate.count(0x0500000000000031ull));
		TEST_ASSERT(h.combat.ai.count(0x0800000000000061ull));
		TEST_ASSERT(h.trades.count(zs::TradeUid(7, 8)));

		// Both here: nothing held.
		TEST_ASSERT(zs::PlanHeld(s, Companions(), Combat(), {7, 8}).empty());

		// An owner with companions but no player record is still held for.
		PlayerState none;
		none.has_players = true;
		const auto only = zs::PlanHeld(none, Companions(), Combat(), {});
		TEST_ASSERT(only.count(7));
		TEST_ASSERT(!only.at(7).player.has_value());
		TEST_ASSERT(only.count(8)); // Other's owner
	}

	void PlanArrivalTest()
	{
		namespace zs = hs::zone_state;
		const auto held = zs::PlanHeld(Sample(), Companions(), Combat(), {8});
		const zs::HeldPlayer &h = held.at(7);

		// A resume: its record and session too; the bot is made (not up), the merc is updated (up), the pet made.
		const zs::ArrivalPlan r = zs::PlanArrival(h, zs::Arrival::kResume, {}, {61}, false);
		TEST_ASSERT(r.apply_player);
		TEST_ASSERT(r.apply_session);
		TEST_ASSERT_EQUALS(r.make_bots.size(), static_cast<size_t>(1));
		TEST_ASSERT(r.update_bots.empty());
		TEST_ASSERT_EQUALS(r.update_mercs.size(), static_cast<size_t>(1));
		TEST_ASSERT(r.make_mercs.empty());
		TEST_ASSERT_EQUALS(r.pet, 0x0500000000000031ull);
		TEST_ASSERT(r.make_pet);
		TEST_ASSERT_EQUALS(r.bot_pets.size(), static_cast<size_t>(1));

		// A zone-in: the DB's character is newer, so no record or session; the bot came up (grouped), the pet too.
		const zs::ArrivalPlan z = zs::PlanArrival(h, zs::Arrival::kZoneIn, {501}, {}, true);
		TEST_ASSERT(!z.apply_player);
		TEST_ASSERT(!z.apply_session);
		TEST_ASSERT_EQUALS(z.update_bots.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(z.make_mercs.size(), static_cast<size_t>(1));
		TEST_ASSERT_EQUALS(z.pet, 0x0500000000000031ull);
		TEST_ASSERT(!z.make_pet);
	}

	void HoldAndSessionTest()
	{
		namespace zs = hs::zone_state;
		TEST_ASSERT_EQUALS(zs::HoldMs(60, 90000), static_cast<uint64>(150000));
		TEST_ASSERT_EQUALS(zs::HoldMs(0, 0), static_cast<uint64>(0));
		TEST_ASSERT(zs::SessionBlobFits(4096, zs::kSessionBlobMaxDefault));
		TEST_ASSERT(!zs::SessionBlobFits(4097, zs::kSessionBlobMaxDefault));
		TEST_ASSERT(zs::SessionBlobFits(0, 0));
	}

	void ZoneInHoldTest()
	{
		namespace zs = hs::zone_state;
		// Back from character select, last saved (its camp) before the load: the hold is used.
		TEST_ASSERT(zs::ZoneInDropsHold(true, 1000, 1050) == nullptr);
		// From another zone: it played on elsewhere.
		TEST_ASSERT(zs::ZoneInDropsHold(false, 1000, 1050) != nullptr);
		// Saved after the hold began (it played on and then camped or zoned out): stale.
		TEST_ASSERT(zs::ZoneInDropsHold(true, 1060, 1050) != nullptr);
		TEST_ASSERT(zs::ZoneInDropsHold(true, 1050, 1050) != nullptr);
	}

	void ItemTimerMatchTest()
	{
		namespace zs = hs::zone_state;
		zs::PlayerItemTimerRecord t;
		t.slot    = 23;
		t.serial  = 4242;
		t.item_id = 13005;
		// A Client loaded from the DB (a move, a takeover): another serial, the same item in the slot.
		TEST_ASSERT(zs::ItemTimerMatches(t, 23, 13005, 9999));
		TEST_ASSERT(zs::ItemTimerMatches(t, 23, 13005, 4242));
		TEST_ASSERT(!zs::ItemTimerMatches(t, 23, 13006, 4242)); // another item there now
		TEST_ASSERT(!zs::ItemTimerMatches(t, 24, 13005, 4242)); // another slot
		// A record without an item id: the serial.
		t.item_id = 0;
		TEST_ASSERT(zs::ItemTimerMatches(t, 23, 13005, 4242));
		TEST_ASSERT(!zs::ItemTimerMatches(t, 23, 13005, 9999));
	}

	void NoContentFeedTokenTest()
	{
		// The content-feed token is not carried (3.11.1): no tag of the players' sections names it.
		namespace zs = hs::zone_state;
		for (const auto &t : zs::kTags) {
			if (t.section < 13 || t.section > 17) {
				continue;
			}
			const std::string name = t.name;
			TEST_ASSERT_MSG(name.find("content_feed") == std::string::npos, name.c_str());
			TEST_ASSERT_MSG(name.find("feed_token") == std::string::npos, name.c_str());
		}
	}

	void TimerNamesTest()
	{
		namespace zs = hs::zone_state;
		for (uint32 id = 1; id <= zs::kPlayerTimerLast; ++id) {
			TEST_ASSERT(zs::PlayerTimerName(id) != nullptr && std::strlen(zs::PlayerTimerName(id)) > 0);
		}
		TEST_ASSERT_EQUALS(std::string(zs::LoadKindName(zs::LoadKind::kTakeover)), std::string("takeover"));
	}
};
