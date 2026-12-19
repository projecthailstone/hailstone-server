#pragma once

// Slice R2 of the content registry (docs/server/content-registry.md, sections 7.3 and 7.4): the item and spell
// record builders, world's boot build, and the spell table's zone overlay.
//
// The reference conversions below (OldItemLoop, OldSpellRow) are verbatim copies of the code shared_memory ran before
// slice R2 (SharedDatabase::LoadItems(void*, ...)'s loop body and LoadSpellRow in common/shareddb.cpp). They are the
// oracle the builders must match byte for byte; do not "fix" them.

#include "common/content_build.h"
#include "common/content_feed.h"
#include "common/content_registry.h"
#include "common/data_verification.h"
#include "common/emu_constants.h"
#include "common/fixed_memory_hash_set.h"
#include "common/spdat.h"
#include "common/strings.h"
#include "cppunit/cpptest.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace content_build_test {

struct OldFlags {
	bool disable_attuneable          = false;
	bool disable_bard_focus_effects  = false;
	bool disable_lore                = false;
	bool disable_no_drop             = false;
	bool disable_no_pet              = false;
	bool disable_no_rent             = false;
	bool disable_no_transfer         = false;
	bool disable_potion_belt         = false;
	bool disable_spell_focus_effects = false;
};

inline void OldItemLoop(const ItemsRepository::Items& e, const OldFlags& f, EQ::ItemData& item)
{
	const bool disable_attuneable          = f.disable_attuneable;
	const bool disable_bard_focus_effects  = f.disable_bard_focus_effects;
	const bool disable_lore                = f.disable_lore;
	const bool disable_no_drop             = f.disable_no_drop;
	const bool disable_no_pet              = f.disable_no_pet;
	const bool disable_no_rent             = f.disable_no_rent;
	const bool disable_no_transfer         = f.disable_no_transfer;
	const bool disable_potion_belt         = f.disable_potion_belt;
	const bool disable_spell_focus_effects = f.disable_spell_focus_effects;

	memset(&item, 0, sizeof(EQ::ItemData));

	// Unique Identifier
	item.ID = e.id;

	// Minimum Status
	item.MinStatus = static_cast<uint8>(e.minstatus);

	// Name, Lore, and Comment
	strn0cpy(item.Name, e.Name.c_str(), sizeof(item.Name));
	strn0cpy(item.Lore, e.lore.c_str(), sizeof(item.Lore));
	strn0cpy(item.Comment, e.comment.c_str(), sizeof(item.Comment));

	// Flags
	item.ArtifactFlag    = e.artifactflag;
	item.Attuneable      = !disable_attuneable && e.attuneable;
	item.BenefitFlag     = e.benefitflag;
	item.FVNoDrop        = e.fvnodrop;
	item.Placeable       = static_cast<uint8>(e.placeable != 0);
	item.Magic           = e.magic;
	item.NoDrop          = disable_no_drop ? std::numeric_limits<uint8>::max() : e.nodrop;
	item.NoPet           = !disable_no_pet && e.nopet;
	item.NoRent          = disable_no_rent ? std::numeric_limits<uint8>::max() : e.norent;
	item.NoTransfer      = !disable_no_transfer && e.notransfer;
	item.PendingLoreFlag = e.pendingloreflag;
	item.QuestItemFlag   = e.questitemflag;
	item.Stackable       = e.stackable;
	item.Tradeskills     = e.tradeskills;
	item.SummonedFlag    = e.summonedflag;

	// Lore
	item.LoreGroup = disable_lore ? 0 : e.loregroup;
	item.LoreFlag  = !disable_lore && item.LoreGroup != 0;

	// Type
	item.AugType  = e.augtype;
	item.ItemType = static_cast<uint8>(e.itemtype);
	item.SubType  = e.subtype;

	// Miscellaneous
	item.ExpendableArrow = e.expendablearrow;
	item.Light           = EQ::Clamp(e.light, -128, 127);
	item.MaxCharges      = e.maxcharges;
	item.Size            = static_cast<uint8>(e.size);
	item.StackSize       = e.stacksize;
	item.Weight          = e.weight;

	// Potion Belt
	item.PotionBelt      = !disable_potion_belt && e.potionbelt;
	item.PotionBeltSlots = disable_potion_belt ? 0 : static_cast<uint8>(e.potionbeltslots);

	// Merchant
	item.Favor      = e.favor;
	item.GuildFavor = e.guildfavor;
	item.Price      = e.price;
	item.SellRate   = e.sellrate;

	// Display
	item.Color           = e.color;
	item.EliteMaterial   = e.elitematerial;
	item.HerosForgeModel = e.herosforgemodel;
	item.Icon            = e.icon;
	strn0cpy(item.IDFile, e.idfile.c_str(), sizeof(item.IDFile));
	item.Material = e.material;

	// Resists
	item.CR           = EQ::Clamp(e.cr, -128, 127);
	item.DR           = EQ::Clamp(e.dr, -128, 127);
	item.FR           = EQ::Clamp(e.fr, -128, 127);
	item.MR           = EQ::Clamp(e.mr, -128, 127);
	item.PR           = EQ::Clamp(e.pr, -128, 127);
	item.SVCorruption = EQ::Clamp(e.svcorruption, -128, 127);

	// Heroic Resists
	item.HeroicCR       = e.heroic_cr;
	item.HeroicDR       = e.heroic_dr;
	item.HeroicFR       = e.heroic_fr;
	item.HeroicMR       = e.heroic_mr;
	item.HeroicPR       = e.heroic_pr;
	item.HeroicSVCorrup = e.heroic_svcorrup;

	// Stats
	item.AAgi = EQ::Clamp(e.aagi, -128, 127);
	item.ACha = EQ::Clamp(e.acha, -128, 127);
	item.ADex = EQ::Clamp(e.adex, -128, 127);
	item.AInt = EQ::Clamp(e.aint, -128, 127);
	item.ASta = EQ::Clamp(e.asta, -128, 127);
	item.AStr = EQ::Clamp(e.astr, -128, 127);
	item.AWis = EQ::Clamp(e.awis, -128, 127);

	// Heroic Stats
	item.HeroicAgi = e.heroic_agi;
	item.HeroicCha = e.heroic_cha;
	item.HeroicDex = e.heroic_dex;
	item.HeroicInt = e.heroic_int;
	item.HeroicSta = e.heroic_sta;
	item.HeroicStr = e.heroic_str;
	item.HeroicWis = e.heroic_wis;

	// Health, Mana, and Endurance
	item.HP             = e.hp;
	item.Regen          = e.regen;
	item.Mana           = e.mana;
	item.ManaRegen      = e.manaregen;
	item.Endur          = e.endur;
	item.EnduranceRegen = e.enduranceregen;

	// Bane Damage
	item.BaneDmgAmt     = e.banedmgamt;
	item.BaneDmgBody    = e.banedmgbody;
	item.BaneDmgRace    = e.banedmgrace;
	item.BaneDmgRaceAmt = e.banedmgraceamt;

	// Elemental Damage
	item.ElemDmgType = static_cast<uint8>(e.elemdmgtype);
	item.ElemDmgAmt  = static_cast<uint8>(e.elemdmgamt);

	// Combat
	item.BackstabDmg = e.backstabdmg;
	item.Damage      = e.damage;
	item.Delay       = static_cast<uint8>(e.delay);
	item.Range       = static_cast<uint8>(e.range_);

	// Combat Stats
	item.AC           = e.ac;
	item.Accuracy     = EQ::Clamp(e.accuracy, -128, 127);
	item.Attack       = e.attack;
	item.Avoidance    = EQ::Clamp(e.avoidance, -128, 127);
	item.Clairvoyance = e.clairvoyance;
	item.CombatEffects = Strings::IsNumber(e.combateffects) ? static_cast<int8>(EQ::Clamp(Strings::ToInt(e.combateffects), -128, 127)) : 0;
	item.DamageShield  = e.damageshield;
	item.DotShielding  = e.dotshielding;
	item.DSMitigation  = e.dsmitigation;
	item.Haste         = e.haste;
	item.HealAmt       = e.healamt;
	item.Purity        = e.purity;
	item.PowerSourceCapacity = e.powersourcecapacity > 0 ? static_cast<uint32>(e.powersourcecapacity) : 0;
	item.Shielding     = EQ::Clamp(e.shielding, -128, 127);
	item.SpellDmg      = e.spelldmg;
	item.SpellShield   = EQ::Clamp(e.spellshield, -128, 127);
	item.StrikeThrough = EQ::Clamp(e.strikethrough, -128, 127);
	item.StunResist    = EQ::Clamp(e.stunresist, -128, 127);

	// Restrictions
	item.AugRestrict = e.augrestrict;
	item.Classes     = e.classes;
	item.Deity       = e.deity;
	item.ItemClass   = static_cast<uint8>(e.itemclass);
	item.Races       = e.races;
	item.RecLevel    = static_cast<uint8>(e.reclevel);
	item.RecSkill    = static_cast<uint8>(e.recskill);
	item.ReqLevel    = static_cast<uint8>(e.reqlevel);
	item.Slots       = e.slots;

	// Skill Modifier
	item.SkillModValue = e.skillmodvalue;
	item.SkillModMax   = e.skillmodmax;
	item.SkillModType  = e.skillmodtype;

	// Extra Damage Skill
	item.ExtraDmgSkill = e.extradmgskill;
	item.ExtraDmgAmt   = e.extradmgamt;

	// Bard
	item.BardType  = e.bardtype;
	item.BardValue = e.bardvalue;

	// Faction
	item.FactionAmt1 = e.factionamt1;
	item.FactionMod1 = e.factionmod1;
	item.FactionAmt2 = e.factionamt2;
	item.FactionMod2 = e.factionmod2;
	item.FactionAmt3 = e.factionamt3;
	item.FactionMod3 = e.factionmod3;
	item.FactionAmt4 = e.factionamt4;
	item.FactionMod4 = e.factionmod4;

	// Augment Distiller
	item.AugDistiller = e.augdistiller;

	// Augment Slots
	item.AugSlotType[0]    = static_cast<uint8>(e.augslot1type);
	item.AugSlotVisible[0] = static_cast<uint8>(e.augslot1visible);
	item.AugSlotType[1]    = static_cast<uint8>(e.augslot2type);
	item.AugSlotVisible[1] = static_cast<uint8>(e.augslot2visible);
	item.AugSlotType[2]    = static_cast<uint8>(e.augslot3type);
	item.AugSlotVisible[2] = static_cast<uint8>(e.augslot3visible);
	item.AugSlotType[3]    = static_cast<uint8>(e.augslot4type);
	item.AugSlotVisible[3] = static_cast<uint8>(e.augslot4visible);
	item.AugSlotType[4]    = static_cast<uint8>(e.augslot5type);
	item.AugSlotVisible[4] = static_cast<uint8>(e.augslot5visible);
	item.AugSlotType[5]    = static_cast<uint8>(e.augslot6type);
	item.AugSlotVisible[5] = static_cast<uint8>(e.augslot6visible);

	// Augment Unknowns
	for (uint8 i = EQ::invaug::SOCKET_BEGIN; i <= EQ::invaug::SOCKET_END; i++) {
		item.AugSlotUnk2[i] = 0;
	}

	// LDoN
	item.LDoNTheme        = e.ldontheme;
	item.LDoNPrice        = e.ldonprice;
	item.LDoNSellBackRate = e.ldonsellbackrate;
	item.LDoNSold         = e.ldonsold;
	item.PointType        = e.pointtype;

	// Bag
	item.BagSize  = static_cast<uint8>(e.bagsize);
	item.BagSlots = EQ::Clamp(e.bagslots, 0, static_cast<int>(EQ::invbag::SLOT_COUNT));
	item.BagType  = static_cast<uint8>(e.bagtype);
	item.BagWR    = EQ::Clamp(e.bagwr, 0, 100);

	// Bard Effect
	item.Bard.Effect = disable_bard_focus_effects ? 0 : e.bardeffect;
	item.Bard.Type   = disable_bard_focus_effects ? 0 : static_cast<uint8>(e.bardtype);
	item.Bard.Level  = disable_bard_focus_effects ? 0 : static_cast<uint8>(e.bardlevel);
	item.Bard.Level2 = disable_bard_focus_effects ? 0 : static_cast<uint8>(e.bardlevel2);

	// Book
	item.Book     = static_cast<uint8>(e.book);
	item.BookType = e.booktype;

	// Click Effect
	item.CastTime     = e.casttime;
	item.CastTime_    = e.casttime_;
	item.Click.Effect = e.clickeffect;
	item.Click.Type   = static_cast<uint8>(e.clicktype);
	item.Click.Level  = static_cast<uint8>(e.clicklevel);
	item.Click.Level2 = static_cast<uint8>(e.clicklevel2);
	strn0cpy(item.ClickName, e.clickname.c_str(), sizeof(item.ClickName));
	item.RecastDelay = e.recastdelay;
	item.RecastType  = e.recasttype;

	// Focus Effect
	item.Focus.Effect = disable_spell_focus_effects ? 0 : e.focuseffect;
	item.Focus.Type   = disable_spell_focus_effects ? 0 : static_cast<uint8>(e.focustype);
	item.Focus.Level  = disable_spell_focus_effects ? 0 : static_cast<uint8>(e.focuslevel);
	item.Focus.Level2 = disable_spell_focus_effects ? 0 : static_cast<uint8>(e.focuslevel2);
	strn0cpy(item.FocusName, disable_spell_focus_effects ? "" : e.focusname.c_str(), sizeof(item.FocusName));

	// Proc Effect
	item.Proc.Effect = e.proceffect;
	item.Proc.Type   = static_cast<uint8>(e.proctype);
	item.Proc.Level  = static_cast<uint8>(e.proclevel);
	item.Proc.Level2 = static_cast<uint8>(e.proclevel2);
	strn0cpy(item.ProcName, e.procname.c_str(), sizeof(item.ProcName));
	item.ProcRate = e.procrate;

	// Scroll Effect
	item.Scroll.Effect = e.scrolleffect;
	item.Scroll.Type   = static_cast<uint8>(e.scrolltype);
	item.Scroll.Level  = static_cast<uint8>(e.scrolllevel);
	item.Scroll.Level2 = static_cast<uint8>(e.scrolllevel2);
	strn0cpy(item.ScrollName, e.scrollname.c_str(), sizeof(item.ScrollName));

	// Worn Effect
	item.Worn.Effect = e.worneffect;
	item.Worn.Type   = static_cast<uint8>(e.worntype);
	item.Worn.Level  = static_cast<uint8>(e.wornlevel);
	item.Worn.Level2 = static_cast<uint8>(e.wornlevel2);
	strn0cpy(item.WornName, e.wornname.c_str(), sizeof(item.WornName));

	// Evolving Item
	item.EvolvingID    = e.evoid;
	item.EvolvingItem  = static_cast<uint8>(e.evoitem);
	item.EvolvingLevel = static_cast<uint8>(e.evolvinglevel);
	item.EvolvingMax   = static_cast<uint8>(e.evomax);

	// Scripting
	item.CharmFileID = Strings::IsNumber(e.charmfileid) ? Strings::ToUnsignedInt(e.charmfileid) : 0;
	strn0cpy(item.CharmFile, e.charmfile.c_str(), sizeof(item.CharmFile));
	strn0cpy(item.Filename, e.filename.c_str(), sizeof(item.Filename));
	item.ScriptFileID = e.scriptfileid;
}

// A spells_new row as LoadSpellRow read it: a NULL column reads as "".
struct OldRowFields {
	const std::vector<const char*>& row;
	const char* operator[](int i) const
	{
		const char* v = row[i];
		return v ? v : "";
	}
};

inline void OldSpellRow(SPDat_Spell_Struct& s, const OldRowFields& row, int id)
{
        s.id = id;
        strn0cpy(s.name, row[1], sizeof(s.name));
        strn0cpy(s.player_1, row[2], sizeof(s.player_1));
		strn0cpy(s.teleport_zone, row[3], sizeof(s.teleport_zone));
		strn0cpy(s.you_cast, row[4], sizeof(s.you_cast));
		strn0cpy(s.other_casts, row[5], sizeof(s.other_casts));
		strn0cpy(s.cast_on_you, row[6], sizeof(s.cast_on_you));
		strn0cpy(s.cast_on_other, row[7], sizeof(s.cast_on_other));
		strn0cpy(s.spell_fades, row[8], sizeof(s.spell_fades));

		s.range = Strings::ToFloat(row[9]);
		s.aoe_range = Strings::ToFloat(row[10]);
		s.push_back = Strings::ToFloat(row[11]);
		s.push_up = Strings::ToFloat(row[12]);
		s.cast_time=Strings::ToUnsignedInt(row[13]);
		s.recovery_time=Strings::ToUnsignedInt(row[14]);
		s.recast_time=Strings::ToUnsignedInt(row[15]);
		s.buff_duration_formula=Strings::ToUnsignedInt(row[16]);
		s.buff_duration=Strings::ToUnsignedInt(row[17]);
		s.aoe_duration=Strings::ToUnsignedInt(row[18]);
		s.mana=Strings::ToInt(row[19]);

		int y=0;
		for(y=0; y< EFFECT_COUNT;y++)
			s.base_value[y]=Strings::ToInt(row[20+y]); // effect_base_value

		for(y=0; y < EFFECT_COUNT; y++)
			s.limit_value[y]=Strings::ToInt(row[32+y]); // effect_limit_value

		for(y=0; y< EFFECT_COUNT;y++)
			s.max_value[y]=Strings::ToInt(row[44+y]);

		for(y=0; y< 4;y++)
			s.component[y]=Strings::ToInt(row[58+y]);

		for(y=0; y< 4;y++)
			s.component_count[y]=Strings::ToInt(row[62+y]);

		for(y=0; y< 4;y++)
			s.no_expend_reagent[y]=Strings::ToInt(row[66+y]);

		for(y=0; y< EFFECT_COUNT;y++)
			s.formula[y]=Strings::ToUnsignedInt(row[70+y]);

		s.good_effect=Strings::ToInt(row[83]);
		s.activated=Strings::ToInt(row[84]);
		s.resist_type=Strings::ToInt(row[85]);

		for(y=0; y< EFFECT_COUNT;y++)
			s.effect_id[y]=Strings::ToInt(row[86+y]);

		s.target_type = static_cast<SpellTargetType>(Strings::ToInt(row[98]));
		s.base_difficulty=Strings::ToInt(row[99]);

		int tmp_skill = Strings::ToInt(row[100]);

		if (tmp_skill < 0 || tmp_skill > EQ::skills::HIGHEST_SKILL)
			s.skill = EQ::skills::SkillBegging; /* not much better we can do. */ // can probably be changed to client-based 'SkillNone' once activated
        else
			s.skill = static_cast<EQ::skills::SkillType>(tmp_skill);

		s.zone_type=Strings::ToInt(row[101]);
		s.environment_type=Strings::ToInt(row[102]);
		s.time_of_day=Strings::ToInt(row[103]);

		for(y=0; y < Class::PLAYER_CLASS_COUNT;y++)
			s.classes[y]=Strings::ToInt(row[104+y]);

		s.casting_animation=Strings::ToInt(row[120]);
		s.spell_affect_index=Strings::ToInt(row[123]);
		s.disallow_sit=Strings::ToInt(row[124]);
		s.deity_agnostic=Strings::ToInt(row[125]);

		for (y = 0; y < 16; y++)
			s.deities[y]=Strings::ToInt(row[126+y]);

		s.new_icon=Strings::ToInt(row[144]);
		s.uninterruptable=Strings::ToBool(row[146]);
		s.resist_difficulty=Strings::ToInt(row[147]);
		s.unstackable_dot = Strings::ToBool(row[148]);
		s.recourse_link = Strings::ToUnsignedInt(row[150]);
		s.no_partial_resist = Strings::ToBool(row[151]);

		s.short_buff_box = Strings::ToInt(row[154]);
		s.description_id = Strings::ToInt(row[155]);
		s.type_description_id = Strings::ToInt(row[156]);
		s.effect_description_id = Strings::ToInt(row[157]);

		s.npc_no_los = Strings::ToBool(row[159]);
		s.feedbackable = Strings::ToBool(row[160]);
		s.reflectable = Strings::ToBool(row[161]);
		s.bonus_hate=Strings::ToInt(row[162]);

		s.ldon_trap = Strings::ToBool(row[165]);
		s.endurance_cost= Strings::ToInt(row[166]);
		s.timer_id= Strings::ToInt(row[167]);
		s.is_discipline = Strings::ToBool(row[168]);
		s.hate_added= Strings::ToInt(row[173]);
		s.endurance_upkeep=Strings::ToInt(row[174]);
		s.hit_number_type = Strings::ToInt(row[175]);
		s.hit_number = Strings::ToInt(row[176]);
		s.pvp_resist_base= Strings::ToInt(row[177]);
		s.pvp_resist_per_level= Strings::ToInt(row[178]);
		s.pvp_resist_cap= Strings::ToInt(row[179]);
		s.spell_category= Strings::ToInt(row[180]);
		s.pvp_duration = Strings::ToInt(row[181]);
		s.pvp_duration_cap = Strings::ToInt(row[182]);
		s.pcnpc_only_flag= Strings::ToInt(row[183]);
		s.cast_not_standing = Strings::ToInt(row[184]) != 0;
		s.can_mgb= Strings::ToBool(row[185]);
		s.dispel_flag = Strings::ToInt(row[186]);
		s.min_resist = Strings::ToInt(row[189]);
		s.max_resist = Strings::ToInt(row[190]);
		s.viral_targets = Strings::ToInt(row[191]);
		s.viral_timer = Strings::ToInt(row[192]);
		s.nimbus_effect = Strings::ToInt(row[193]);
		s.directional_start = Strings::ToFloat(row[194]);
		s.directional_end = Strings::ToFloat(row[195]);
		s.sneak = Strings::ToBool(row[196]);
		s.not_focusable = Strings::ToBool(row[197]);
		s.no_detrimental_spell_aggro = Strings::ToBool(row[198]);
		s.suspendable = Strings::ToBool(row[200]);
		s.viral_range = Strings::ToInt(row[201]);
		s.song_cap = Strings::ToInt(row[202]);
		s.no_block = Strings::ToInt(row[205]);
		s.spell_group=Strings::ToInt(row[207]);
		s.rank = Strings::ToInt(row[208]);
		s.no_resist=Strings::ToInt(row[209]);
		s.cast_restriction = Strings::ToInt(row[211]);
		s.allow_rest = Strings::ToBool(row[212]);
		s.can_cast_in_combat = Strings::ToBool(row[213]);
		s.can_cast_out_of_combat = Strings::ToBool(row[214]);
		s.override_crit_chance = Strings::ToInt(row[217]);
		s.aoe_max_targets = Strings::ToInt(row[218]);
		s.no_heal_damage_item_mod = Strings::ToInt(row[219]);
		s.caster_requirement_id = Strings::ToInt(row[220]);
		s.spell_class = Strings::ToInt(row[221]);
		s.spell_subclass = Strings::ToInt(row[222]);
		s.persist_death = Strings::ToBool(row[224]);
		s.min_distance = Strings::ToFloat(row[227]);
		s.min_distance_mod = Strings::ToFloat(row[228]);
		s.max_distance = Strings::ToFloat(row[229]);
		s.max_distance_mod = Strings::ToFloat(row[230]);
		s.min_range = Strings::ToFloat(row[231]);
		s.no_remove = Strings::ToBool(row[232]);
		s.damage_shield_type = 0;
}

// An items row with every column set from `seed`: wide values (beyond int8 and uint8, negative), long strings.
inline ItemsRepository::Items MakeRow(int32 id, int seed)
{
	auto e = ItemsRepository::NewEntity();
	e.id   = id;
		e.minstatus = static_cast<int16_t>((seed * 17) % 65536 - 32768);
		e.Name = "Item " + std::to_string(seed) + std::string(80, 'n');
		e.aagi = static_cast<int32_t>((seed * 31) % 4000 - 2000);
		e.ac = static_cast<int32_t>((seed * 38) % 4000 - 2000);
		e.accuracy = static_cast<int32_t>((seed * 45) % 4000 - 2000);
		e.acha = static_cast<int32_t>((seed * 52) % 4000 - 2000);
		e.adex = static_cast<int32_t>((seed * 59) % 4000 - 2000);
		e.aint = static_cast<int32_t>((seed * 66) % 4000 - 2000);
		e.artifactflag = static_cast<uint8_t>((seed * 73) % 256 - 0);
		e.asta = static_cast<int32_t>((seed * 80) % 4000 - 2000);
		e.astr = static_cast<int32_t>((seed * 87) % 4000 - 2000);
		e.attack = static_cast<int32_t>((seed * 94) % 4000 - 2000);
		e.augrestrict = static_cast<int32_t>((seed * 101) % 4000 - 2000);
		e.augslot1type = static_cast<int8_t>((seed * 108) % 256 - 128);
		e.augslot1visible = static_cast<int8_t>((seed * 115) % 256 - 128);
		e.augslot2type = static_cast<int8_t>((seed * 122) % 256 - 128);
		e.augslot2visible = static_cast<int8_t>((seed * 129) % 256 - 128);
		e.augslot3type = static_cast<int8_t>((seed * 136) % 256 - 128);
		e.augslot3visible = static_cast<int8_t>((seed * 143) % 256 - 128);
		e.augslot4type = static_cast<int8_t>((seed * 150) % 256 - 128);
		e.augslot4visible = static_cast<int8_t>((seed * 157) % 256 - 128);
		e.augslot5type = static_cast<int8_t>((seed * 164) % 256 - 128);
		e.augslot5visible = static_cast<int8_t>((seed * 171) % 256 - 128);
		e.augslot6type = static_cast<int8_t>((seed * 178) % 256 - 128);
		e.augslot6visible = static_cast<int8_t>((seed * 185) % 256 - 128);
		e.augtype = static_cast<int32_t>((seed * 192) % 4000 - 2000);
		e.avoidance = static_cast<int32_t>((seed * 199) % 4000 - 2000);
		e.awis = static_cast<int32_t>((seed * 206) % 4000 - 2000);
		e.bagsize = static_cast<int32_t>((seed * 213) % 4000 - 2000);
		e.bagslots = static_cast<int32_t>((seed * 220) % 4000 - 2000);
		e.bagtype = static_cast<int32_t>((seed * 227) % 4000 - 2000);
		e.bagwr = static_cast<int32_t>((seed * 234) % 4000 - 2000);
		e.banedmgamt = static_cast<int32_t>((seed * 241) % 4000 - 2000);
		e.banedmgraceamt = static_cast<int32_t>((seed * 248) % 4000 - 2000);
		e.banedmgbody = static_cast<int32_t>((seed * 255) % 4000 - 2000);
		e.banedmgrace = static_cast<int32_t>((seed * 262) % 4000 - 2000);
		e.bardtype = static_cast<int32_t>((seed * 269) % 4000 - 2000);
		e.bardvalue = static_cast<int32_t>((seed * 276) % 4000 - 2000);
		e.book = static_cast<int32_t>((seed * 283) % 4000 - 2000);
		e.casttime = static_cast<int32_t>((seed * 290) % 4000 - 2000);
		e.casttime_ = static_cast<int32_t>((seed * 297) % 4000 - 2000);
		e.charmfile = "charmfile" + std::to_string(seed + 43) + std::string(seed % 300, 'x');
		e.charmfileid = std::to_string(seed % 300 - 150);
		e.classes = static_cast<int32_t>((seed * 318) % 4000 - 2000);
		e.color = static_cast<uint32_t>((seed * 325) % 1048576 - 0);
		e.combateffects = std::to_string(seed % 300 - 150);
		e.extradmgskill = static_cast<int32_t>((seed * 339) % 4000 - 2000);
		e.extradmgamt = static_cast<int32_t>((seed * 346) % 4000 - 2000);
		e.price = static_cast<int32_t>((seed * 353) % 4000 - 2000);
		e.cr = static_cast<int32_t>((seed * 360) % 4000 - 2000);
		e.damage = static_cast<int32_t>((seed * 367) % 4000 - 2000);
		e.damageshield = static_cast<int32_t>((seed * 374) % 4000 - 2000);
		e.deity = static_cast<int32_t>((seed * 381) % 4000 - 2000);
		e.delay = static_cast<int32_t>((seed * 388) % 4000 - 2000);
		e.augdistiller = static_cast<uint32_t>((seed * 395) % 1048576 - 0);
		e.dotshielding = static_cast<int32_t>((seed * 402) % 4000 - 2000);
		e.dr = static_cast<int32_t>((seed * 409) % 4000 - 2000);
		e.clicktype = static_cast<int32_t>((seed * 416) % 4000 - 2000);
		e.clicklevel2 = static_cast<int32_t>((seed * 423) % 4000 - 2000);
		e.elemdmgtype = static_cast<int32_t>((seed * 430) % 4000 - 2000);
		e.elemdmgamt = static_cast<int32_t>((seed * 437) % 4000 - 2000);
		e.endur = static_cast<int32_t>((seed * 444) % 4000 - 2000);
		e.factionamt1 = static_cast<int32_t>((seed * 451) % 4000 - 2000);
		e.factionamt2 = static_cast<int32_t>((seed * 458) % 4000 - 2000);
		e.factionamt3 = static_cast<int32_t>((seed * 465) % 4000 - 2000);
		e.factionamt4 = static_cast<int32_t>((seed * 472) % 4000 - 2000);
		e.factionmod1 = static_cast<int32_t>((seed * 479) % 4000 - 2000);
		e.factionmod2 = static_cast<int32_t>((seed * 486) % 4000 - 2000);
		e.factionmod3 = static_cast<int32_t>((seed * 493) % 4000 - 2000);
		e.factionmod4 = static_cast<int32_t>((seed * 500) % 4000 - 2000);
		e.filename = "filename" + std::to_string(seed + 72) + std::string(seed % 300, 'x');
		e.focuseffect = static_cast<int32_t>((seed * 514) % 4000 - 2000);
		e.fr = static_cast<int32_t>((seed * 521) % 4000 - 2000);
		e.fvnodrop = static_cast<int32_t>((seed * 528) % 4000 - 2000);
		e.haste = static_cast<int32_t>((seed * 535) % 4000 - 2000);
		e.clicklevel = static_cast<int32_t>((seed * 542) % 4000 - 2000);
		e.hp = static_cast<int32_t>((seed * 549) % 4000 - 2000);
		e.regen = static_cast<int32_t>((seed * 556) % 4000 - 2000);
		e.icon = static_cast<int32_t>((seed * 563) % 4000 - 2000);
		e.idfile = "idfile" + std::to_string(seed + 81) + std::string(seed % 300, 'x');
		e.itemclass = static_cast<int32_t>((seed * 577) % 4000 - 2000);
		e.itemtype = static_cast<int32_t>((seed * 584) % 4000 - 2000);
		e.ldonprice = static_cast<int32_t>((seed * 591) % 4000 - 2000);
		e.ldontheme = static_cast<int32_t>((seed * 598) % 4000 - 2000);
		e.ldonsold = static_cast<int32_t>((seed * 605) % 4000 - 2000);
		e.light = static_cast<int32_t>((seed * 612) % 4000 - 2000);
		e.lore = "lore" + std::to_string(seed + 88) + std::string(seed % 300, 'x');
		e.loregroup = static_cast<int32_t>((seed * 626) % 4000 - 2000);
		e.magic = static_cast<int32_t>((seed * 633) % 4000 - 2000);
		e.mana = static_cast<int32_t>((seed * 640) % 4000 - 2000);
		e.manaregen = static_cast<int32_t>((seed * 647) % 4000 - 2000);
		e.enduranceregen = static_cast<int32_t>((seed * 654) % 4000 - 2000);
		e.material = static_cast<int32_t>((seed * 661) % 4000 - 2000);
		e.herosforgemodel = static_cast<int32_t>((seed * 668) % 4000 - 2000);
		e.maxcharges = static_cast<int32_t>((seed * 675) % 4000 - 2000);
		e.mr = static_cast<int32_t>((seed * 682) % 4000 - 2000);
		e.nodrop = static_cast<int32_t>((seed * 689) % 4000 - 2000);
		e.norent = static_cast<int32_t>((seed * 696) % 4000 - 2000);
		e.pendingloreflag = static_cast<uint8_t>((seed * 703) % 256 - 0);
		e.pr = static_cast<int32_t>((seed * 710) % 4000 - 2000);
		e.procrate = static_cast<int32_t>((seed * 717) % 4000 - 2000);
		e.races = static_cast<int32_t>((seed * 724) % 4000 - 2000);
		e.range_ = static_cast<int32_t>((seed * 731) % 4000 - 2000);
		e.reclevel = static_cast<int32_t>((seed * 738) % 4000 - 2000);
		e.recskill = static_cast<int32_t>((seed * 745) % 4000 - 2000);
		e.reqlevel = static_cast<int32_t>((seed * 752) % 4000 - 2000);
		e.sellrate = static_cast<float>(seed % 97) / 4.0f;
		e.shielding = static_cast<int32_t>((seed * 766) % 4000 - 2000);
		e.size = static_cast<int32_t>((seed * 773) % 4000 - 2000);
		e.skillmodtype = static_cast<int32_t>((seed * 780) % 4000 - 2000);
		e.skillmodvalue = static_cast<int32_t>((seed * 787) % 4000 - 2000);
		e.slots = static_cast<int32_t>((seed * 794) % 4000 - 2000);
		e.clickeffect = static_cast<int32_t>((seed * 801) % 4000 - 2000);
		e.spellshield = static_cast<int32_t>((seed * 808) % 4000 - 2000);
		e.strikethrough = static_cast<int32_t>((seed * 815) % 4000 - 2000);
		e.stunresist = static_cast<int32_t>((seed * 822) % 4000 - 2000);
		e.summonedflag = static_cast<uint8_t>((seed * 829) % 256 - 0);
		e.tradeskills = static_cast<int32_t>((seed * 836) % 4000 - 2000);
		e.favor = static_cast<int32_t>((seed * 843) % 4000 - 2000);
		e.weight = static_cast<int32_t>((seed * 850) % 4000 - 2000);
		e.UNK012 = static_cast<int32_t>((seed * 857) % 4000 - 2000);
		e.UNK013 = static_cast<int32_t>((seed * 864) % 4000 - 2000);
		e.benefitflag = static_cast<int32_t>((seed * 871) % 4000 - 2000);
		e.UNK054 = static_cast<int32_t>((seed * 878) % 4000 - 2000);
		e.UNK059 = static_cast<int32_t>((seed * 885) % 4000 - 2000);
		e.booktype = static_cast<int32_t>((seed * 892) % 4000 - 2000);
		e.recastdelay = static_cast<int32_t>((seed * 899) % 4000 - 2000);
		e.recasttype = static_cast<int32_t>((seed * 906) % 4000 - 2000);
		e.guildfavor = static_cast<int32_t>((seed * 913) % 4000 - 2000);
		e.UNK123 = static_cast<int32_t>((seed * 920) % 4000 - 2000);
		e.UNK124 = static_cast<int32_t>((seed * 927) % 4000 - 2000);
		e.attuneable = static_cast<int32_t>((seed * 934) % 4000 - 2000);
		e.nopet = static_cast<int32_t>((seed * 941) % 4000 - 2000);
		e.updated = static_cast<time_t>(seed) * 135;
		e.comment = "comment" + std::to_string(seed + 136) + std::string(seed % 300, 'x');
		e.UNK127 = static_cast<int32_t>((seed * 962) % 4000 - 2000);
		e.pointtype = static_cast<int32_t>((seed * 969) % 4000 - 2000);
		e.potionbelt = static_cast<int32_t>((seed * 976) % 4000 - 2000);
		e.potionbeltslots = static_cast<int32_t>((seed * 983) % 4000 - 2000);
		e.stacksize = static_cast<int32_t>((seed * 990) % 4000 - 2000);
		e.notransfer = static_cast<int32_t>((seed * 997) % 4000 - 2000);
		e.stackable = static_cast<int32_t>((seed * 1004) % 4000 - 2000);
		e.UNK134 = "UNK134" + std::to_string(seed + 144) + std::string(seed % 300, 'x');
		e.UNK137 = static_cast<int32_t>((seed * 1018) % 4000 - 2000);
		e.proceffect = static_cast<int32_t>((seed * 1025) % 4000 - 2000);
		e.proctype = static_cast<int32_t>((seed * 1032) % 4000 - 2000);
		e.proclevel2 = static_cast<int32_t>((seed * 1039) % 4000 - 2000);
		e.proclevel = static_cast<int32_t>((seed * 1046) % 4000 - 2000);
		e.UNK142 = static_cast<int32_t>((seed * 1053) % 4000 - 2000);
		e.worneffect = static_cast<int32_t>((seed * 1060) % 4000 - 2000);
		e.worntype = static_cast<int32_t>((seed * 1067) % 4000 - 2000);
		e.wornlevel2 = static_cast<int32_t>((seed * 1074) % 4000 - 2000);
		e.wornlevel = static_cast<int32_t>((seed * 1081) % 4000 - 2000);
		e.UNK147 = static_cast<int32_t>((seed * 1088) % 4000 - 2000);
		e.focustype = static_cast<int32_t>((seed * 1095) % 4000 - 2000);
		e.focuslevel2 = static_cast<int32_t>((seed * 1102) % 4000 - 2000);
		e.focuslevel = static_cast<int32_t>((seed * 1109) % 4000 - 2000);
		e.UNK152 = static_cast<int32_t>((seed * 1116) % 4000 - 2000);
		e.scrolleffect = static_cast<int32_t>((seed * 1123) % 4000 - 2000);
		e.scrolltype = static_cast<int32_t>((seed * 1130) % 4000 - 2000);
		e.scrolllevel2 = static_cast<int32_t>((seed * 1137) % 4000 - 2000);
		e.scrolllevel = static_cast<int32_t>((seed * 1144) % 4000 - 2000);
		e.UNK157 = static_cast<int32_t>((seed * 1151) % 4000 - 2000);
		e.serialized = static_cast<time_t>(seed) * 165;
		e.verified = static_cast<time_t>(seed) * 166;
		e.serialization = "serialization" + std::to_string(seed + 167) + std::string(seed % 300, 'x');
		e.source = "source" + std::to_string(seed + 168) + std::string(seed % 300, 'x');
		e.UNK033 = static_cast<int32_t>((seed * 1186) % 4000 - 2000);
		e.lorefile = "lorefile" + std::to_string(seed + 170) + std::string(seed % 300, 'x');
		e.UNK014 = static_cast<int32_t>((seed * 1200) % 4000 - 2000);
		e.svcorruption = static_cast<int32_t>((seed * 1207) % 4000 - 2000);
		e.skillmodmax = static_cast<int32_t>((seed * 1214) % 4000 - 2000);
		e.UNK060 = static_cast<int32_t>((seed * 1221) % 4000 - 2000);
		e.augslot1unk2 = static_cast<int32_t>((seed * 1228) % 4000 - 2000);
		e.augslot2unk2 = static_cast<int32_t>((seed * 1235) % 4000 - 2000);
		e.augslot3unk2 = static_cast<int32_t>((seed * 1242) % 4000 - 2000);
		e.augslot4unk2 = static_cast<int32_t>((seed * 1249) % 4000 - 2000);
		e.augslot5unk2 = static_cast<int32_t>((seed * 1256) % 4000 - 2000);
		e.augslot6unk2 = static_cast<int32_t>((seed * 1263) % 4000 - 2000);
		e.UNK120 = static_cast<int32_t>((seed * 1270) % 4000 - 2000);
		e.UNK121 = static_cast<int32_t>((seed * 1277) % 4000 - 2000);
		e.questitemflag = static_cast<int32_t>((seed * 1284) % 4000 - 2000);
		e.UNK132 = "UNK132" + std::to_string(seed + 184) + std::string(seed % 300, 'x');
		e.clickunk5 = static_cast<int32_t>((seed * 1298) % 4000 - 2000);
		e.clickunk6 = "clickunk6" + std::to_string(seed + 186) + std::string(seed % 300, 'x');
		e.clickunk7 = static_cast<int32_t>((seed * 1312) % 4000 - 2000);
		e.procunk1 = static_cast<int32_t>((seed * 1319) % 4000 - 2000);
		e.procunk2 = static_cast<int32_t>((seed * 1326) % 4000 - 2000);
		e.procunk3 = static_cast<int32_t>((seed * 1333) % 4000 - 2000);
		e.procunk4 = static_cast<int32_t>((seed * 1340) % 4000 - 2000);
		e.procunk6 = "procunk6" + std::to_string(seed + 192) + std::string(seed % 300, 'x');
		e.procunk7 = static_cast<int32_t>((seed * 1354) % 4000 - 2000);
		e.wornunk1 = static_cast<int32_t>((seed * 1361) % 4000 - 2000);
		e.wornunk2 = static_cast<int32_t>((seed * 1368) % 4000 - 2000);
		e.wornunk3 = static_cast<int32_t>((seed * 1375) % 4000 - 2000);
		e.wornunk4 = static_cast<int32_t>((seed * 1382) % 4000 - 2000);
		e.wornunk5 = static_cast<int32_t>((seed * 1389) % 4000 - 2000);
		e.wornunk6 = "wornunk6" + std::to_string(seed + 199) + std::string(seed % 300, 'x');
		e.wornunk7 = static_cast<int32_t>((seed * 1403) % 4000 - 2000);
		e.focusunk1 = static_cast<int32_t>((seed * 1410) % 4000 - 2000);
		e.focusunk2 = static_cast<int32_t>((seed * 1417) % 4000 - 2000);
		e.focusunk3 = static_cast<int32_t>((seed * 1424) % 4000 - 2000);
		e.focusunk4 = static_cast<int32_t>((seed * 1431) % 4000 - 2000);
		e.focusunk5 = static_cast<int32_t>((seed * 1438) % 4000 - 2000);
		e.focusunk6 = "focusunk6" + std::to_string(seed + 206) + std::string(seed % 300, 'x');
		e.focusunk7 = static_cast<int32_t>((seed * 1452) % 4000 - 2000);
		e.scrollunk1 = static_cast<uint32_t>((seed * 1459) % 1048576 - 0);
		e.scrollunk2 = static_cast<int32_t>((seed * 1466) % 4000 - 2000);
		e.scrollunk3 = static_cast<int32_t>((seed * 1473) % 4000 - 2000);
		e.scrollunk4 = static_cast<int32_t>((seed * 1480) % 4000 - 2000);
		e.scrollunk5 = static_cast<int32_t>((seed * 1487) % 4000 - 2000);
		e.scrollunk6 = "scrollunk6" + std::to_string(seed + 213) + std::string(seed % 300, 'x');
		e.scrollunk7 = static_cast<int32_t>((seed * 1501) % 4000 - 2000);
		e.UNK193 = static_cast<int32_t>((seed * 1508) % 4000 - 2000);
		e.purity = static_cast<int32_t>((seed * 1515) % 4000 - 2000);
		e.evoitem = static_cast<int32_t>((seed * 1522) % 4000 - 2000);
		e.evoid = static_cast<int32_t>((seed * 1529) % 4000 - 2000);
		e.evolvinglevel = static_cast<int32_t>((seed * 1536) % 4000 - 2000);
		e.evomax = static_cast<int32_t>((seed * 1543) % 4000 - 2000);
		e.clickname = "clickname" + std::to_string(seed + 221) + std::string(seed % 300, 'x');
		e.procname = "procname" + std::to_string(seed + 222) + std::string(seed % 300, 'x');
		e.wornname = "wornname" + std::to_string(seed + 223) + std::string(seed % 300, 'x');
		e.focusname = "focusname" + std::to_string(seed + 224) + std::string(seed % 300, 'x');
		e.scrollname = "scrollname" + std::to_string(seed + 225) + std::string(seed % 300, 'x');
		e.dsmitigation = static_cast<int16_t>((seed * 1585) % 65536 - 32768);
		e.heroic_str = static_cast<int16_t>((seed * 1592) % 65536 - 32768);
		e.heroic_int = static_cast<int16_t>((seed * 1599) % 65536 - 32768);
		e.heroic_wis = static_cast<int16_t>((seed * 1606) % 65536 - 32768);
		e.heroic_agi = static_cast<int16_t>((seed * 1613) % 65536 - 32768);
		e.heroic_dex = static_cast<int16_t>((seed * 1620) % 65536 - 32768);
		e.heroic_sta = static_cast<int16_t>((seed * 1627) % 65536 - 32768);
		e.heroic_cha = static_cast<int16_t>((seed * 1634) % 65536 - 32768);
		e.heroic_pr = static_cast<int16_t>((seed * 1641) % 65536 - 32768);
		e.heroic_dr = static_cast<int16_t>((seed * 1648) % 65536 - 32768);
		e.heroic_fr = static_cast<int16_t>((seed * 1655) % 65536 - 32768);
		e.heroic_cr = static_cast<int16_t>((seed * 1662) % 65536 - 32768);
		e.heroic_mr = static_cast<int16_t>((seed * 1669) % 65536 - 32768);
		e.heroic_svcorrup = static_cast<int16_t>((seed * 1676) % 65536 - 32768);
		e.healamt = static_cast<int16_t>((seed * 1683) % 65536 - 32768);
		e.spelldmg = static_cast<int16_t>((seed * 1690) % 65536 - 32768);
		e.clairvoyance = static_cast<int16_t>((seed * 1697) % 65536 - 32768);
		e.backstabdmg = static_cast<int16_t>((seed * 1704) % 65536 - 32768);
		e.created = "created" + std::to_string(seed + 244) + std::string(seed % 300, 'x');
		e.elitematerial = static_cast<int16_t>((seed * 1718) % 65536 - 32768);
		e.ldonsellbackrate = static_cast<int16_t>((seed * 1725) % 65536 - 32768);
		e.scriptfileid = static_cast<int32_t>((seed * 1732) % 4000 - 2000);
		e.expendablearrow = static_cast<int16_t>((seed * 1739) % 65536 - 32768);
		e.powersourcecapacity = static_cast<int32_t>((seed * 1746) % 4000 - 2000);
		e.bardeffect = static_cast<int32_t>((seed * 1753) % 4000 - 2000);
		e.bardeffecttype = static_cast<int16_t>((seed * 1760) % 65536 - 32768);
		e.bardlevel2 = static_cast<int16_t>((seed * 1767) % 65536 - 32768);
		e.bardlevel = static_cast<int16_t>((seed * 1774) % 65536 - 32768);
		e.bardunk1 = static_cast<int16_t>((seed * 1781) % 65536 - 32768);
		e.bardunk2 = static_cast<int16_t>((seed * 1788) % 65536 - 32768);
		e.bardunk3 = static_cast<int16_t>((seed * 1795) % 65536 - 32768);
		e.bardunk4 = static_cast<int16_t>((seed * 1802) % 65536 - 32768);
		e.bardunk5 = static_cast<int16_t>((seed * 1809) % 65536 - 32768);
		e.bardname = "bardname" + std::to_string(seed + 259) + std::string(seed % 300, 'x');
		e.bardunk7 = static_cast<int16_t>((seed * 1823) % 65536 - 32768);
		e.UNK214 = static_cast<int16_t>((seed * 1830) % 65536 - 32768);
		e.subtype = static_cast<int32_t>((seed * 1837) % 4000 - 2000);
		e.UNK220 = static_cast<int32_t>((seed * 1844) % 4000 - 2000);
		e.UNK221 = static_cast<int32_t>((seed * 1851) % 4000 - 2000);
		e.heirloom = static_cast<int32_t>((seed * 1858) % 4000 - 2000);
		e.UNK223 = static_cast<int32_t>((seed * 1865) % 4000 - 2000);
		e.UNK224 = static_cast<int32_t>((seed * 1872) % 4000 - 2000);
		e.UNK225 = static_cast<int32_t>((seed * 1879) % 4000 - 2000);
		e.UNK226 = static_cast<int32_t>((seed * 1886) % 4000 - 2000);
		e.UNK227 = static_cast<int32_t>((seed * 1893) % 4000 - 2000);
		e.UNK228 = static_cast<int32_t>((seed * 1900) % 4000 - 2000);
		e.UNK229 = static_cast<int32_t>((seed * 1907) % 4000 - 2000);
		e.UNK230 = static_cast<int32_t>((seed * 1914) % 4000 - 2000);
		e.UNK231 = static_cast<int32_t>((seed * 1921) % 4000 - 2000);
		e.UNK232 = static_cast<int32_t>((seed * 1928) % 4000 - 2000);
		e.UNK233 = static_cast<int32_t>((seed * 1935) % 4000 - 2000);
		e.UNK234 = static_cast<int32_t>((seed * 1942) % 4000 - 2000);
		e.placeable = static_cast<int32_t>((seed * 1949) % 4000 - 2000);
		e.UNK236 = static_cast<int32_t>((seed * 1956) % 4000 - 2000);
		e.UNK237 = static_cast<int32_t>((seed * 1963) % 4000 - 2000);
		e.UNK238 = static_cast<int32_t>((seed * 1970) % 4000 - 2000);
		e.UNK239 = static_cast<int32_t>((seed * 1977) % 4000 - 2000);
		e.UNK240 = static_cast<int32_t>((seed * 1984) % 4000 - 2000);
		e.UNK241 = static_cast<int32_t>((seed * 1991) % 4000 - 2000);
		e.epicitem = static_cast<int32_t>((seed * 1998) % 4000 - 2000);
	return e;
}

} // namespace content_build_test

class ContentBuildTest : public Test::Suite {
public:
	ContentBuildTest()
	{
		TEST_ADD(ContentBuildTest::BuildItemTest);
		TEST_ADD(ContentBuildTest::BuildSpellTest);
		TEST_ADD(ContentBuildTest::BaseImageTest);
		TEST_ADD(ContentBuildTest::SpellTableTest);
	}

	~ContentBuildTest() override
	{
		std::error_code ec;
		std::filesystem::remove_all(Root(), ec);
	}

private:
	using OldFlags = content_build_test::OldFlags;

	static std::string Root()
	{
#ifndef _WIN32
		const auto pid = static_cast<long>(::getpid());
#else
		const long pid = 0;
#endif
		return (std::filesystem::temp_directory_path() / ("hs_content_build_test_" + std::to_string(pid))).string();
	}

	static OldFlags Flags(const hs::content::ItemBuildRules& r)
	{
		OldFlags f;
		f.disable_attuneable          = r.disable_attuneable;
		f.disable_bard_focus_effects  = r.disable_bard_focus_effects;
		f.disable_lore                = r.disable_lore;
		f.disable_no_drop             = r.disable_no_drop;
		f.disable_no_pet              = r.disable_no_pet;
		f.disable_no_rent             = r.disable_no_rent;
		f.disable_no_transfer         = r.disable_no_transfer;
		f.disable_potion_belt         = r.disable_potion_belt;
		f.disable_spell_focus_effects = r.disable_spell_focus_effects;
		return f;
	}

	static hs::content::ItemBuildRules AllRules()
	{
		hs::content::ItemBuildRules r;
		r.disable_attuneable = r.disable_bard_focus_effects = r.disable_lore = r.disable_no_drop = r.disable_no_pet =
			r.disable_no_rent = r.disable_no_transfer = r.disable_potion_belt = r.disable_spell_focus_effects = true;
		return r;
	}

	// The record the old loop made, in a zeroed buffer like the old (zeroed) item it reused.
	static EQ::ItemData Old(const ItemsRepository::Items& e, const hs::content::ItemBuildRules& r)
	{
		EQ::ItemData item;
		std::memset(&item, 0x5a, sizeof(item)); // the old loop memsets first; garbage must not survive
		content_build_test::OldItemLoop(e, Flags(r), item);
		return item;
	}

	// What BuildItem made; a refusal or a problem (none with legacy strictness) counts in m_build_failures.
	EQ::ItemData New(const ItemsRepository::Items& e, const hs::content::ItemBuildRules& r)
	{
		EQ::ItemData item;
		std::memset(&item, 0xa5, sizeof(item));
		std::vector<hs::content::Problem> problems;
		if (!hs::content::BuildItem(e, r, hs::content::Strictness::kLegacy, item, problems) || !problems.empty()) {
			++m_build_failures;
		}
		return item;
	}

	int m_build_failures = 0;

	// A spells_new row of `columns` fields with distinct values; the string columns get text, and a few columns
	// are NULL.
	static std::vector<std::string> SpellValues(int id, int columns)
	{
		std::vector<std::string> v(columns);
		for (int i = 0; i < columns; ++i) {
			if (i == 0) {
				v[i] = std::to_string(id);
			}
			else if (i <= 8) {
				v[i] = "text" + std::to_string(i) + "_" + std::to_string(id) + std::string(70, 'q'); // cut by strn0cpy
			}
			else if (i % 11 == 0) {
				v[i] = std::to_string(i) + ".25";
			}
			else if (i % 7 == 0) {
				v[i] = "-" + std::to_string(i * 3 + id);
			}
			else {
				v[i] = std::to_string((i * 13 + id) % 400);
			}
		}
		return v;
	}

	static std::vector<const char*> Pointers(const std::vector<std::string>& v, const std::vector<int>& nulls)
	{
		std::vector<const char*> p;
		for (const auto& s : v) {
			p.push_back(s.c_str());
		}
		for (int n : nulls) {
			p[n] = nullptr;
		}
		return p;
	}

	static SPDat_Spell_Struct OldSpell(const std::vector<const char*>& row, int id, uint8 dst)
	{
		SPDat_Spell_Struct s;
		std::memset(&s, 0, sizeof(s)); // shared_memory's file was zeroed
		content_build_test::OldSpellRow(s, content_build_test::OldRowFields{row}, id);
		s.damage_shield_type = dst; // LoadDamageShieldTypes afterwards
		return s;
	}

	SPDat_Spell_Struct NewSpell(const std::vector<const char*>& row, int id, uint8 dst)
	{
		std::string              line = hs::content::FileLine(row); // the feed's payload
		std::vector<const char*> fields;
		hs::content::SplitSpellLine(line, fields);
		SPDat_Spell_Struct s;
		std::memset(&s, 0xee, sizeof(s));
		if (!hs::content::BuildSpell(fields, id, dst, s)) {
			++m_build_failures;
		}
		return s;
	}

	static bool ReadFile(const std::string& path, std::string& out)
	{
		std::ifstream in(path, std::ios::binary);
		if (!in) {
			return false;
		}
		out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		return true;
	}

	static hs::content::BootSource Source(int item_count, int spell_max)
	{
		hs::content::BootSource src;
		for (int i = 0; i < item_count; ++i) {
			src.items.push_back(content_build_test::MakeRow(1001 + i * 3, i + 1));
		}
		for (int id = 0; id <= spell_max; id += 2) {
			auto v = SpellValues(id, 237);
			src.spell_lines.emplace_back(id, hs::content::FileLine(Pointers(v, {})));
		}
		src.damage_shields.emplace_back(4, 7);
		src.damage_shields.emplace_back(999999, 3); // a spell id that does not exist: ignored
		hs::content::AaData::Ability a;
		a.id      = 7;
		a.name    = "Innate Strength";
		a.enabled = 1;
		src.aa.abilities.push_back(a);
		src.aa.ranks.push_back({100, 0, 0, 0, 0, 2, 51, 0, 0, 0, 0, -1, -1});
		return src;
	}

	void BuildItemTest()
	{
		for (int seed : {1, 2, 3, 17, 255, 1000}) {
			const auto row = content_build_test::MakeRow(1000 + seed, seed);
			for (const auto& rules : {hs::content::ItemBuildRules{}, AllRules()}) {
				const auto a = Old(row, rules);
				const auto b = New(row, rules);
				TEST_ASSERT(std::memcmp(&a, &b, sizeof(a)) == 0);
			}
		}

		// the rules apply
		auto row       = content_build_test::MakeRow(1001, 5);
		row.loregroup  = 12;
		row.nodrop     = 0;
		row.focuseffect = 98;
		row.attuneable = 1;
		auto plain     = New(row, {});
		TEST_ASSERT_EQUALS(plain.LoreGroup, 12);
		TEST_ASSERT(plain.LoreFlag);
		TEST_ASSERT_EQUALS(plain.NoDrop, 0);
		TEST_ASSERT_EQUALS(plain.Focus.Effect, 98);
		TEST_ASSERT(plain.Attuneable);
		auto ruled = New(row, AllRules());
		TEST_ASSERT_EQUALS(ruled.LoreGroup, 0);
		TEST_ASSERT(!ruled.LoreFlag);
		TEST_ASSERT_EQUALS(ruled.NoDrop, std::numeric_limits<uint8>::max());
		TEST_ASSERT_EQUALS(ruled.Focus.Effect, 0);
		TEST_ASSERT(!ruled.Attuneable);

		// clamps, parsed strings, cut strings
		row.astr          = 400;
		row.cr            = -900;
		row.combateffects = "300";
		row.bagslots      = static_cast<int32>(EQ::invbag::SLOT_COUNT) + 50;
		row.Name          = std::string(200, 'z');
		auto clamped      = New(row, {});
		TEST_ASSERT_EQUALS(clamped.AStr, 127);
		TEST_ASSERT_EQUALS(clamped.CR, -128);
		TEST_ASSERT_EQUALS(clamped.CombatEffects, 127);
		TEST_ASSERT_EQUALS(static_cast<int>(clamped.BagSlots), static_cast<int>(EQ::invbag::SLOT_COUNT));
		TEST_ASSERT_EQUALS(std::strlen(clamped.Name), sizeof(clamped.Name) - 1);

		// the build hash follows the rules and nothing else
		const auto h0 = hs::content::BuildHash({});
		TEST_ASSERT_EQUALS(h0, hs::content::BuildHash({}));
		hs::content::ItemBuildRules one;
		one.disable_no_pet = true;
		TEST_ASSERT(h0 != hs::content::BuildHash(one));
		TEST_ASSERT(hs::content::BuildHash(one) != hs::content::BuildHash(AllRules()));

		// slice D5-2b: and the content layout hash. A layout changed with equal sizes (another layout hash) gives
		// another build hash under every rule set, and LayoutReads takes this layout's under any rules only
		TEST_ASSERT_EQUALS(hs::content::ContentLayoutHash(), hs::content::kContentLayoutHash); // no HS_CONTENT_LAYOUT
		TEST_ASSERT_EQUALS(h0, hs::content::BuildHash({}, hs::content::kContentLayoutHash));
		const uint64 moved = hs::content::kContentLayoutHash ^ 1;
		TEST_ASSERT(hs::content::BuildHash({}, moved) != h0);
		TEST_ASSERT(hs::content::BuildHash(one, moved) != hs::content::BuildHash(one));
		TEST_ASSERT(hs::content::LayoutReads(h0));
		TEST_ASSERT(hs::content::LayoutReads(hs::content::BuildHash(one)));
		TEST_ASSERT(hs::content::LayoutReads(hs::content::BuildHash(AllRules())));
		TEST_ASSERT(!hs::content::LayoutReads(hs::content::BuildHash({}, moved)));
		TEST_ASSERT(!hs::content::LayoutReads(hs::content::BuildHash(AllRules(), moved)));
		TEST_ASSERT(!hs::content::LayoutReads(0));
		TEST_ASSERT(hs::content::LayoutReads(hs::content::BuildHash(one, moved), moved));
		TEST_ASSERT(!hs::content::LayoutReads(h0, moved));
		uint64 parsed = 0;
		TEST_ASSERT(hs::content::ParseLayoutHash("0x00000000000000ab", parsed) && parsed == 0xab);
		TEST_ASSERT(hs::content::ParseLayoutHash("2ee3c1347f00c572", parsed) && parsed == 0x2ee3c1347f00c572ull);
		TEST_ASSERT(!hs::content::ParseLayoutHash("0000000000000000", parsed));
		TEST_ASSERT(!hs::content::ParseLayoutHash("abc", parsed));
		TEST_ASSERT(!hs::content::ParseLayoutHash("2ee3c1347f00c57z", parsed));
		TEST_ASSERT_EQUALS(m_build_failures, 0);
	}

	void BuildSpellTest()
	{
		for (int id : {2, 13, 4567}) {
			const auto values = SpellValues(id, 237);
			for (const auto& nulls : {std::vector<int>{}, std::vector<int>{3, 9, 20, 100, 232}}) {
				const auto row = Pointers(values, nulls);
				for (uint8 dst : {uint8(0), uint8(9)}) {
					const auto a = OldSpell(row, id, dst);
					const auto b = NewSpell(row, id, dst);
					TEST_ASSERT(std::memcmp(&a, &b, sizeof(a)) == 0);
				}
			}
			// extra columns past the ones the server reads (a table newer than the code) change nothing
			const auto wide = SpellValues(id, 250);
			const auto a    = OldSpell(Pointers(wide, {}), id, 0);
			const auto b    = NewSpell(Pointers(wide, {}), id, 0);
			TEST_ASSERT(std::memcmp(&a, &b, sizeof(a)) == 0);
		}

		// too few columns: refused, record zeroed
		const auto               shortrow = SpellValues(5, SPELL_LOAD_FIELD_COUNT);
		std::string              line     = hs::content::FileLine(Pointers(shortrow, {}));
		std::vector<const char*> fields;
		hs::content::SplitSpellLine(line, fields);
		TEST_ASSERT_EQUALS(static_cast<int>(fields.size()), SPELL_LOAD_FIELD_COUNT);
		SPDat_Spell_Struct s;
		std::memset(&s, 0xee, sizeof(s));
		TEST_ASSERT(!hs::content::BuildSpell(fields, 5, 0, s));
		SPDat_Spell_Struct zero;
		std::memset(&zero, 0, sizeof(zero));
		TEST_ASSERT(std::memcmp(&s, &zero, sizeof(s)) == 0);

		// a whole line splits into the repository's columns; '^' inside a text field adds fields and is refused
		const auto  whole_values = SpellValues(9, 237);
		std::string whole        = hs::content::FileLine(Pointers(whole_values, {}));
		TEST_ASSERT(hs::content::SplitSpellLine(whole, fields));
		auto caret_values = whole_values;
		caret_values[6]   = "a ^ in a message";
		std::string caret = hs::content::FileLine(Pointers(caret_values, {}));
		TEST_ASSERT(!hs::content::SplitSpellLine(caret, fields));
		TEST_ASSERT_EQUALS(static_cast<int>(fields.size()), hs::content::kSpellLineFields + 1);

		// splitting keeps empty fields
		std::string two = "a^^b^";
		TEST_ASSERT(!hs::content::SplitSpellLine(two, fields));
		TEST_ASSERT_EQUALS(fields.size(), static_cast<size_t>(4));
		TEST_ASSERT_EQUALS(std::string(fields[0]), std::string("a"));
		TEST_ASSERT_EQUALS(std::string(fields[1]), std::string(""));
		TEST_ASSERT_EQUALS(std::string(fields[2]), std::string("b"));
		TEST_ASSERT_EQUALS(std::string(fields[3]), std::string(""));
		TEST_ASSERT_EQUALS(m_build_failures, 0);
	}

	void BaseImageTest()
	{
		const std::string root = Root() + "/image";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		auto               src   = Source(40, 30);
		const auto         rules = hs::content::ItemBuildRules{};
		hs::content::BootReport report;
		std::string        error;
		TEST_ASSERT_MSG(hs::content::PublishBootVersion(root, rules, src, report, error), error.c_str());
		TEST_ASSERT_EQUALS(report.items, 40u);
		TEST_ASSERT_EQUALS(report.max_item_id, static_cast<uint32>(1001 + 39 * 3));
		TEST_ASSERT_EQUALS(report.spell_count, 31u);
		TEST_ASSERT_EQUALS(report.spells, 16u);
		TEST_ASSERT_EQUALS(report.build_hash, hs::content::BuildHash(rules));

		// the image shared_memory wrote for the same rows: estimated_size(count, max id), zeroed, the old loop's
		// records inserted in row order
		const uint32 max_id = report.max_item_id;
		const size_t size   = EQ::FixedMemoryHashSet<EQ::ItemData>::estimated_size(40, max_id);
		std::string  old(size, '\0');
		{
			EQ::FixedMemoryHashSet<EQ::ItemData> hash(reinterpret_cast<uint8*>(old.data()), size, 40, max_id);
			for (const auto& e : src.items) {
				const auto item = Old(e, rules);
				hash.insert(item.ID, item);
			}
		}

		const std::string dir = root + "/" + hs::content::SetDirName(0);
		std::string       file;
		TEST_ASSERT(ReadFile(dir + "/" + hs::content::SegmentName(hs::content::kSegmentItemsBase, 0, report.build_hash), file));
		TEST_ASSERT(file.size() >= hs::content::kSegmentHeaderSize + size);
		TEST_ASSERT(std::memcmp(file.data() + hs::content::kSegmentHeaderSize, old.data(), size) == 0);
		for (size_t i = hs::content::kSegmentHeaderSize + size; i < file.size(); ++i) {
			TEST_ASSERT(file[i] == '\0'); // padding, no retired ids
		}

		// "current" (and since D5-2b current.<build>) names set 0, version 0, this build; a registry maps it
		uint64      r2_build = 0;
		std::string current;
		std::string own_current;
		TEST_ASSERT(ReadFile(root + "/" + hs::content::CurrentName(report.build_hash), own_current));
		TEST_ASSERT(ReadFile(root + "/current", current));
		hs::content::CurrentLine c;
		TEST_ASSERT(hs::content::ParseCurrent(current, c, error));
		TEST_ASSERT_EQUALS(c.set_id, 0ull);
		TEST_ASSERT_EQUALS(c.version, 0u);
		TEST_ASSERT_EQUALS(c.build_hash, report.build_hash);
		TEST_ASSERT_EQUALS(own_current, current);

		{
			hs::content::Registry reg(root);
			TEST_ASSERT_MSG(reg.OpenCurrent(std::chrono::seconds(0), error), error.c_str());
			const auto v = reg.Current();
			for (const auto& e : src.items) {
				const auto* item = v->Item(static_cast<uint32>(e.id));
				TEST_ASSERT(item != nullptr);
				const auto want = Old(e, rules);
				TEST_ASSERT(std::memcmp(item, &want, sizeof(want)) == 0);
			}
			TEST_ASSERT(v->Item(1002) == nullptr);
			TEST_ASSERT_EQUALS(v->SpellCount(), 31);
			const auto row4 = SpellValues(4, 237);
			const auto want = OldSpell(Pointers(row4, {}), 4, 7); // damage shield type from damageshieldtypes
			TEST_ASSERT(std::memcmp(&v->Spell(4), &want, sizeof(want)) == 0);
			TEST_ASSERT_EQUALS(v->Spell(3).id, 0); // a gap is a zeroed record
			TEST_ASSERT_EQUALS(v->Aa().abilities.size(), static_cast<size_t>(1));
			TEST_ASSERT_EQUALS(v->Aa().ranks.size(), static_cast<size_t>(1));

			// published again at the next boot: an edited row shows (no stale reuse), other builds' files go
			const std::string old_name = v->Item(1001)->Name;
			src.items[0].Name = "Renamed";
			hs::content::ItemBuildRules other;
			other.disable_lore = true;
			hs::content::BootReport r2;
			TEST_ASSERT_MSG(hs::content::PublishBootVersion(root, other, src, r2, error), error.c_str());
			TEST_ASSERT(r2.build_hash != report.build_hash);
			r2_build = r2.build_hash;
			TEST_ASSERT_EQUALS(std::string(v->Item(1001)->Name), old_name); // the mapped old version is untouched
			TEST_ASSERT(!std::filesystem::exists(dir + "/" + hs::content::ManifestName(0, report.build_hash)));
			TEST_ASSERT(!std::filesystem::exists(
				dir + "/" + hs::content::SegmentName(hs::content::kSegmentItemsBase, 0, report.build_hash)));

			hs::content::Registry again(root);
			TEST_ASSERT_MSG(again.OpenCurrent(std::chrono::seconds(0), error), error.c_str());
			TEST_ASSERT_EQUALS(again.Current()->BuildHash(), r2.build_hash);
			TEST_ASSERT_EQUALS(std::string(again.Current()->Item(1001)->Name), std::string("Renamed"));
			TEST_ASSERT_EQUALS(again.Current()->Item(1004)->LoreGroup, 0); // the new build's rules
		}

		// world's first step at boot: "current" and version 0's manifests go, so no zone maps the last boot's build.
		// Since D5-2b only this layout's (any item rules): another release's "current" and manifest stay
		const auto       mine    = [](uint64 b) { return hs::content::LayoutReads(b); };
		const uint64     foreign = hs::content::BuildHash({}, hs::content::ContentLayoutHash() ^ 0x5a5a);
		TEST_ASSERT(!mine(foreign));
		TEST_ASSERT(std::filesystem::exists(root + "/" + hs::content::CurrentName(report.build_hash))); // earlier boot
		TEST_ASSERT(std::filesystem::exists(root + "/" + hs::content::CurrentName(r2_build)));
		TEST_ASSERT(hs::content::SegmentWriter::WriteCurrent(root, {0, 0, foreign}, error, /*legacy*/ false));
		TEST_ASSERT(hs::content::WriteFileAtomic(dir + "/" + hs::content::ManifestName(0, foreign), "x", false, error));
		TEST_ASSERT_MSG(hs::content::WithdrawBootVersion(root, mine, error), error.c_str());
		TEST_ASSERT(!std::filesystem::exists(root + "/current"));
		TEST_ASSERT(!std::filesystem::exists(root + "/" + hs::content::CurrentName(report.build_hash)));
		TEST_ASSERT(!std::filesystem::exists(root + "/" + hs::content::CurrentName(r2_build)));
		TEST_ASSERT(std::filesystem::exists(root + "/" + hs::content::CurrentName(foreign)));
		TEST_ASSERT(std::filesystem::exists(dir + "/" + hs::content::ManifestName(0, foreign)));
		bool manifests = false;
		for (const auto& entry : std::filesystem::directory_iterator(dir)) {
			manifests = manifests || (entry.path().extension() == ".manifest" &&
				entry.path().filename().string() != hs::content::ManifestName(0, foreign));
		}
		TEST_ASSERT(!manifests);
		{
			hs::content::Registry reg(root);
			TEST_ASSERT(!reg.OpenCurrent(std::chrono::seconds(0), error));
			hs::content::Registry own(root);
			own.SetBuild(report.build_hash, mine);
			TEST_ASSERT(!own.OpenCurrent(std::chrono::seconds(0), error)); // the foreign one is never taken
			TEST_ASSERT(error.find("another layout") != std::string::npos);
		}
		// retiring that release's layout (D5-6's commit or rollback, `world content:retire-layout`): its "current"
		// files (any item rules) and version 0 manifests go; this layout's are never retired
		{
			const uint64 layout = hs::content::ContentLayoutHash() ^ 0x5a5a;
			hs::content::ItemBuildRules lore;
			lore.disable_lore         = true;
			const uint64 foreign_lore = hs::content::BuildHash(lore, layout);
			TEST_ASSERT(hs::content::SegmentWriter::WriteCurrent(root, {0, 0, foreign_lore}, error, /*legacy*/ true));
			TEST_ASSERT(hs::content::SegmentWriter::WriteCurrent(root, {0, 0, r2_build}, error, /*legacy*/ false));
			TEST_ASSERT(!hs::content::RetireLayout(root, hs::content::ContentLayoutHash(), false, error));
			TEST_ASSERT(error.find("own") != std::string::npos);
			TEST_ASSERT(!hs::content::RetireLayout(root, 0, true, error));
			TEST_ASSERT_MSG(hs::content::RetireLayout(root, layout, false, error), error.c_str());
			TEST_ASSERT(!std::filesystem::exists(root + "/" + hs::content::CurrentName(foreign)));
			TEST_ASSERT(!std::filesystem::exists(root + "/" + hs::content::CurrentName(foreign_lore)));
			TEST_ASSERT(!std::filesystem::exists(root + "/current")); // it named the retired layout
			TEST_ASSERT(!std::filesystem::exists(dir + "/" + hs::content::ManifestName(0, foreign)));
			TEST_ASSERT(std::filesystem::exists(root + "/" + hs::content::CurrentName(r2_build))); // this layout's stays
			// the retired release's own binary retires its own layout with `own`
			TEST_ASSERT_MSG(hs::content::RetireLayout(root, hs::content::ContentLayoutHash(), true, error), error.c_str());
			TEST_ASSERT(!std::filesystem::exists(root + "/" + hs::content::CurrentName(r2_build)));
		}
		TEST_ASSERT_MSG(hs::content::WithdrawBootVersion(root + "/absent", mine, error), error.c_str());

		// a negative item id is skipped with a warning; an empty spell table is refused
		auto bad = Source(2, 4);
		bad.items.push_back(content_build_test::MakeRow(-5, 9));
		hs::content::BootReport r3;
		TEST_ASSERT_MSG(hs::content::PublishBootVersion(root, rules, bad, r3, error), error.c_str());
		TEST_ASSERT_EQUALS(r3.items, 2u);
		TEST_ASSERT_EQUALS(r3.warnings.size(), static_cast<size_t>(1));

		// a text field holding '^' would shift every later column: the row is skipped with a warning, not built
		// shifted, and the other spells build as before
		auto caret        = Source(2, 4);
		auto row2         = SpellValues(2, 237);
		row2[5]           = "You feel ^empowered^";
		caret.spell_lines[1] = {2, hs::content::FileLine(Pointers(row2, {}))};
		hs::content::BootReport r4;
		const bool published = hs::content::PublishBootVersion(root, rules, caret, r4, error);
		TEST_ASSERT_MSG(published, error.c_str());
		if (!published) return;
		TEST_ASSERT_EQUALS(r4.spells, 2u); // 0 and 4 of 0, 2, 4
		TEST_ASSERT_EQUALS(r4.spell_count, 5u);
		TEST_ASSERT_EQUALS(r4.warnings.size(), static_cast<size_t>(1));
		TEST_ASSERT(!r4.warnings.empty() && r4.warnings.front().find("spell 2 skipped") != std::string::npos);
		{
			hs::content::Registry reg(root);
			TEST_ASSERT_MSG(reg.OpenCurrent(std::chrono::seconds(0), error), error.c_str());
			const auto v = reg.Current();
			SPDat_Spell_Struct zero;
			std::memset(&zero, 0, sizeof(zero));
			TEST_ASSERT(std::memcmp(&v->Spell(2), &zero, sizeof(zero)) == 0);
			const auto row4 = SpellValues(4, 237);
			const auto want = OldSpell(Pointers(row4, {}), 4, 7);
			TEST_ASSERT(std::memcmp(&v->Spell(4), &want, sizeof(want)) == 0);
		}

		bad.spell_lines.clear();
		TEST_ASSERT(!hs::content::PublishBootVersion(root, rules, bad, r3, error));
	}

	// spells[] reads the version (the R2 overlay is gone with slice R3c: spells change through registry versions)
	void SpellTableTest()
	{
		const std::string root = Root() + "/overlay";
		std::error_code   ec;
		std::filesystem::remove_all(root, ec);

		hs::content::BootReport report;
		std::string             error;
		TEST_ASSERT_MSG(
			hs::content::PublishBootVersion(root, {}, Source(1, 10), report, error), error.c_str());
		hs::content::Registry reg(root);
		TEST_ASSERT_MSG(reg.OpenCurrent(std::chrono::seconds(0), error), error.c_str());
		const auto v = reg.Current();

		hs::content::SpellTable table;
		table.SetSource(v.get());
		TEST_ASSERT_EQUALS(table.Count(), 11);
		TEST_ASSERT(&table[4] == &v->Spell(4));
		TEST_ASSERT_EQUALS(table[-1].id, 0);
		TEST_ASSERT_EQUALS(table[500].id, 0);
		table.SetSource(nullptr);

		// the process table reads Now(): the instance registry, which no test swaps, holds no spells
		TEST_ASSERT_EQUALS(SPDAT_RECORDS, hs::content::Now().SpellCount());
		TEST_ASSERT_EQUALS(spells.Count(), SPDAT_RECORDS);
	}
};
