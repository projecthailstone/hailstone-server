import type { Field, Layout } from './types';
import { spellEffects } from './spellEffects';

// Values from common/spdat.h, common/skills.h, common/skills.cpp, common/classes.h,
// common/deity.h, common/emu_constants.h, common/eq_constants.h, zone/common.h and zone/spells.cpp.

export const spellGoodEffects: Record<string, string> = {
	0: 'Detrimental',
	1: 'Beneficial',
	2: 'Beneficial (group only)',
};

export const spellResistTypes: Record<string, string> = {
	0: 'None (unresistable)',
	1: 'Magic',
	2: 'Fire',
	3: 'Cold',
	4: 'Poison',
	5: 'Disease',
	6: 'Chromatic (lowest)',
	7: 'Prismatic (average)',
	8: 'Physical',
	9: 'Corruption',
};

export const spellTargetTypes: Record<string, string> = {
	1: 'Target optional',
	2: 'AE client v1',
	3: 'Group teleport',
	4: 'AE caster (PBAE)',
	5: 'Single target',
	6: 'Self',
	8: 'AE target',
	9: 'Animal',
	10: 'Undead',
	11: 'Summoned',
	13: 'Lifetap',
	14: 'Pet',
	15: 'Corpse',
	16: 'Plant',
	17: 'Giant',
	18: 'Dragon',
	20: 'Target AE lifetap',
	24: 'Undead AE',
	25: 'Summoned AE',
	32: 'AE target hate list',
	33: 'Hate list',
	34: 'LDoN chest (cursed)',
	35: 'Muramite',
	36: 'Area (client only)',
	37: 'Area (NPC only)',
	38: 'Summoned pet',
	39: 'Group (no pets)',
	40: 'AE bard',
	41: 'Group',
	42: 'Directional cone',
	43: 'Group (client and pet)',
	44: 'Beam',
	45: 'Ring',
	46: "Target's target",
	47: 'Pet master',
	50: 'Target AE (no player pets)',
};

export const spellSkills: Record<string, string> = {
	0: '1H Blunt',
	1: '1H Slashing',
	2: '2H Blunt',
	3: '2H Slashing',
	4: 'Abjuration',
	5: 'Alteration',
	6: 'Apply Poison',
	7: 'Archery',
	8: 'Backstab',
	9: 'Bind Wound',
	10: 'Bash',
	11: 'Block',
	12: 'Brass Instruments',
	13: 'Channeling',
	14: 'Conjuration',
	15: 'Defense',
	16: 'Disarm',
	17: 'Disarm Traps',
	18: 'Divination',
	19: 'Dodge',
	20: 'Double Attack',
	21: 'Dragon Punch',
	22: 'Dual Wield',
	23: 'Eagle Strike',
	24: 'Evocation',
	25: 'Feign Death',
	26: 'Flying Kick',
	27: 'Forage',
	28: 'Hand to Hand',
	29: 'Hide',
	30: 'Kick',
	31: 'Meditate',
	32: 'Mend',
	33: 'Offense',
	34: 'Parry',
	35: 'Pick Lock',
	36: '1H Piercing',
	37: 'Riposte',
	38: 'Round Kick',
	39: 'Safe Fall',
	40: 'Sense Heading',
	41: 'Singing',
	42: 'Sneak',
	43: 'Specialize Abjuration',
	44: 'Specialize Alteration',
	45: 'Specialize Conjuration',
	46: 'Specialize Divination',
	47: 'Specialize Evocation',
	48: 'Pick Pockets',
	49: 'Stringed Instruments',
	50: 'Swimming',
	51: 'Throwing',
	52: 'Tiger Claw',
	53: 'Tracking',
	54: 'Wind Instruments',
	55: 'Fishing',
	56: 'Make Poison',
	57: 'Tinkering',
	58: 'Research',
	59: 'Alchemy',
	60: 'Baking',
	61: 'Tailoring',
	62: 'Sense Traps',
	63: 'Blacksmithing',
	64: 'Fletching',
	65: 'Brewing',
	66: 'Alcohol Tolerance',
	67: 'Begging',
	68: 'Jewelry Making',
	69: 'Pottery',
	70: 'Percussion Instruments',
	71: 'Intimidation',
	72: 'Berserking',
	73: 'Taunt',
	74: 'Frenzy',
	75: 'Remove Traps',
	76: 'Triple Attack',
	77: '2H Piercing',
};

export const spellZoneTypes: Record<string, string> = {
	'-1': 'Any',
	1: 'Outdoors',
	2: 'Dungeons',
};

export const spellTimeOfDay: Record<string, string> = {
	0: 'No restriction',
	1: 'Day',
	2: 'Night',
};

export const spellPcNpcOnly: Record<string, string> = {
	0: 'Any',
	1: 'PCs (and mercs / bots)',
	2: 'NPCs only',
};

export const spellNumHitTypes: Record<string, string> = {
	0: 'None',
	1: 'Incoming melee attempts',
	2: 'Outgoing melee attempts',
	3: 'Incoming detrimental spells',
	4: 'Outgoing detrimental spells',
	5: 'Outgoing melee hits',
	6: 'Incoming melee hits',
	7: 'Matching focus spells',
	8: 'Incoming spell or melee damage',
	9: 'Reflected spells',
	10: 'Defensive spell procs',
	11: 'Offensive spell procs',
};

export const spellDurationFormulas: Record<string, string> = {
	0: 'Instant (no duration)',
	1: 'Level / 2 (min 1)',
	2: 'Level / 2 + 5 (min 6)',
	3: '30 × level',
	4: '50 ticks',
	5: '2 ticks',
	6: 'Level / 2 + 2',
	7: 'Level',
	8: 'Level + 10',
	9: '2 × level + 10',
	10: '3 × level + 10',
	11: '30 × (level + 3)',
	12: 'Level / 4 (min 1)',
	13: '4 × level + 10',
	14: '5 × (level + 2)',
	15: '10 × (level + 10)',
	50: 'Permanent',
	51: 'Aura (permanent in range)',
};

export const spellAffectIndices: Record<string, string> = {
	'-1': 'Summon mount / unclassified',
	0: 'Direct damage',
	1: 'Heal / cure',
	2: 'AC buff',
	3: 'AE damage',
	4: 'Summon',
	5: 'Sight',
	6: 'Mana regen / resist song',
	7: 'Stat buff',
	9: 'Vanish (invis / gate / port)',
	10: 'Appearance (illusion / size)',
	11: 'Enchanter pet',
	12: 'Calm (lull / alliance)',
	13: 'Fear',
	14: 'Dispel / sight',
	15: 'Stun',
	16: 'Haste / run speed',
	17: 'Combat slow',
	18: 'Damage shield',
	19: 'Cannibalize / weapon proc',
	20: 'Weaken',
	21: 'Banish',
	22: 'Blind / poison',
	23: 'Cold DD',
	24: 'Poison / disease DD',
	25: 'Fire DD',
	27: 'Memory blur',
	28: 'Gravity fling',
	29: 'Suffocate',
	30: 'Lifetap over time',
	31: 'Fire AE',
	33: 'Cold AE',
	34: 'Poison / disease AE',
	40: 'Teleport',
	41: 'Direct damage song',
	42: 'Combat buff song',
	43: 'Calm song',
	45: 'Firework',
	46: 'Firework AE',
	47: 'Weather rocket',
	50: 'Convert vitals',
	60: 'NPC special 60',
	61: 'NPC special 61',
	62: 'NPC special 62',
	63: 'NPC special 63',
	70: 'NPC special 70',
	71: 'NPC special 71',
	80: 'NPC special 80',
	88: 'Trap / lock',
};

const playerClasses = [
	'Warrior', 'Cleric', 'Paladin', 'Ranger', 'Shadow Knight', 'Druid', 'Monk', 'Bard',
	'Rogue', 'Shaman', 'Necromancer', 'Wizard', 'Magician', 'Enchanter', 'Beastlord', 'Berserker',
];

const deityNames = [
	'Agnostic', 'Bertoxxulous', 'Brell Serilis', 'Cazic-Thule', 'Erollisi Marr', 'Bristlebane',
	'Innoruuk', 'Karana', 'Mithaniel Marr', 'Prexus', 'Quellious', 'Rallos Zek', 'Rodcet Nife',
	'Solusek Ro', 'The Tribunal', 'Tunare', 'Veeshan',
];

const effectSlotColumns: string[] = [];
const effectSlotFields: Record<string, Field> = {};
for (let i = 1; i <= 12; i++) {
	effectSlotColumns.push(
		`effectid${i}`,
		`effect_base_value${i}`,
		`effect_limit_value${i}`,
		`max${i}`,
		`formula${i}`,
	);
	effectSlotFields[`effectid${i}`] = {
		label: `Slot ${i} effect`,
		hint: '254 is blank (unused)',
		widget: { kind: 'select', options: spellEffects },
	};
	effectSlotFields[`effect_base_value${i}`] = { label: `Slot ${i} base` };
	effectSlotFields[`effect_limit_value${i}`] = { label: `Slot ${i} limit` };
	effectSlotFields[`max${i}`] = { label: `Slot ${i} max` };
	effectSlotFields[`formula${i}`] = { label: `Slot ${i} formula` };
}

const reagentColumns: string[] = [];
const reagentFields: Record<string, Field> = {};
for (let i = 1; i <= 4; i++) {
	reagentColumns.push(`components${i}`, `component_counts${i}`, `NoexpendReagent${i}`);
	reagentFields[`components${i}`] = {
		label: `Reagent ${i} item`,
		hint: 'Item ID consumed on cast; −1 for none',
	};
	reagentFields[`component_counts${i}`] = {
		label: `Reagent ${i} count`,
		hint: 'Quantity consumed',
	};
	reagentFields[`NoexpendReagent${i}`] = {
		label: `Focus reagent ${i}`,
		hint: '1–4 marks reagent slot as non-expended, item ID requires item, −1 for none',
	};
}

const classColumns: string[] = [];
const classFields: Record<string, Field> = {};
for (let i = 0; i < playerClasses.length; i++) {
	const col = `classes${i + 1}`;
	classColumns.push(col);
	classFields[col] = {
		label: playerClasses[i],
		hint: 'Minimum level; 255 means not usable',
	};
}

const deityColumns: string[] = [];
const deityFields: Record<string, Field> = {};
for (let i = 0; i < deityNames.length; i++) {
	const col = `deities${i}`;
	deityColumns.push(col);
	deityFields[col] = {
		label: `Deity: ${deityNames[i]}`,
		hint: '0 = no restriction, −1 = restrict to deity',
	};
}

export const spellsLayout: Layout = {
	sections: [
		{
			title: 'Identity',
			columns: [
				'name', 'goodEffect', 'skill', 'IsDiscipline', 'spellgroup', 'rank', 'spell_category',
				'player_1', 'teleport_zone', 'RecourseLink', 'descnum', 'typedescnum', 'effectdescnum', 'effectdescnum2',
			],
		},
		{
			title: 'Casting and costs',
			columns: [
				'cast_time', 'recovery_time', 'recast_time', 'mana', 'EndurCost', 'EndurUpkeep', 'EndurTimerIndex',
				'basediff', 'uninterruptable', 'bonushate', 'HateAdded', 'disallow_sit', 'cast_not_standing',
				'allowrest', 'not_extendable', 'songcap',
			],
		},
		{
			title: 'Duration',
			columns: [
				'buffdurationformula', 'buffduration', 'AEDuration', 'short_buff_box',
				'numhitstype', 'numhits', 'dot_stacking_exempt', 'suspendable', 'persistdeath',
				'no_block', 'field232', 'pvp_duration', 'pvp_duration_cap',
			],
		},
		{
			title: 'Targeting and range',
			columns: [
				'targettype', 'range', 'min_range', 'aoerange', 'aemaxtargets', 'pcnpc_only_flag',
				'can_mgb', 'npc_no_los', 'pushback', 'pushup', 'ConeStartAngle', 'ConeStopAngle',
				'min_dist', 'min_dist_mod', 'max_dist', 'max_dist_mod',
			],
		},
		{
			title: 'Resist',
			columns: [
				'resisttype', 'ResistDiff', 'no_partial_resist', 'field209', 'MinResist', 'MaxResist',
				'reflectable', 'field160', 'nodispell', 'pvpresistbase', 'pvpresistcalc', 'pvpresistcap',
			],
		},
		{
			title: 'Effect slots',
			columns: effectSlotColumns,
		},
		{
			title: 'Reagents',
			columns: reagentColumns,
		},
		{
			title: 'Class levels',
			columns: classColumns,
		},
		{
			title: 'Messages',
			columns: ['you_cast', 'other_casts', 'cast_on_you', 'cast_on_other', 'spell_fades'],
		},
		{
			title: 'Icons and animations',
			columns: [
				'new_icon', 'icon', 'memicon', 'CastingAnim', 'TargetAnim', 'TravelType',
				'spellanim', 'SpellAffectIndex', 'nimbuseffect',
			],
		},
		{
			title: 'Restrictions',
			columns: [
				'zonetype', 'EnvironmentType', 'TimeOfDay', 'InCombat', 'OutofCombat',
				'sneaking', 'CastRestriction', 'field220', 'ldon_trap',
			],
		},
		{
			title: 'Advanced',
			collapsed: true,
			columns: [
				'viral_targets', 'viral_timer', 'viral_range', 'field198', 'field217',
				'maxtargets', 'field221', 'field222', ...deityColumns,
			],
		},
	],
	fields: {
		// Identity
		name: { label: 'Spell name' },
		goodEffect: { label: 'Effect polarity', widget: { kind: 'select', options: spellGoodEffects } },
		skill: { label: 'Casting skill', widget: { kind: 'select', options: spellSkills } },
		IsDiscipline: { label: 'Discipline', hint: 'Combat skill / discipline', widget: { kind: 'toggle' } },
		spellgroup: { label: 'Spell group', hint: 'Groups ranks of the same spell line' },
		rank: { label: 'Spell rank', hint: 'Rank within the spell group (e.g. 1, 5, 10)' },
		spell_category: { label: 'Global group', hint: 'Global stacking group (e.g. 46 = Lich)' },
		player_1: { label: 'Actor tag', hint: 'Usually PLAYER_1; required for a valid spell record' },
		teleport_zone: { label: 'Teleport zone / pet name', hint: 'Target zone short name, summoned pet name, or same' },
		RecourseLink: { label: 'Recourse spell', hint: 'Spell ID cast on caster when this spell lands' },
		descnum: { label: 'Description ID', hint: 'db_str spell description ID' },
		typedescnum: { label: 'Primary category ID', hint: 'db_str category description ID' },
		effectdescnum: { label: 'Secondary category 1 ID', hint: 'db_str effect category ID' },
		effectdescnum2: { label: 'Secondary category 2 ID', hint: 'db_str second effect category ID' },

		// Casting and costs
		cast_time: { label: 'Cast time', hint: 'Milliseconds' },
		recovery_time: { label: 'Recovery time', hint: 'Milliseconds' },
		recast_time: { label: 'Recast time', hint: 'Milliseconds' },
		mana: { label: 'Mana cost' },
		EndurCost: { label: 'Endurance cost' },
		EndurUpkeep: { label: 'Endurance upkeep', hint: 'Per tick while active' },
		EndurTimerIndex: { label: 'Linked timer index', hint: 'Shared reuse timer slot (0–19)' },
		basediff: { label: 'Fizzle difficulty', hint: 'Base fizzle adjustment' },
		uninterruptable: { label: 'Uninterruptable', hint: 'Non-zero prevents interruption' },
		bonushate: { label: 'Bonus hate', hint: 'Hate modifier' },
		HateAdded: { label: 'Hate added', hint: 'Flat hate generated' },
		disallow_sit: { label: 'Cancel on sit', hint: 'Fades if target sits or mounts', widget: { kind: 'toggle' } },
		cast_not_standing: { label: 'Cast while incapacitated', hint: 'Allows casting while sitting, stunned, mezzed, or in DA', widget: { kind: 'toggle' } },
		allowrest: { label: 'Allow rest', hint: 'Bypasses out-of-combat regen check', widget: { kind: 'toggle' } },
		not_extendable: { label: 'Not focusable', hint: 'Blocks focus effects from applying', widget: { kind: 'toggle' } },
		songcap: { label: 'Focus cap', hint: 'Base-effects / song focus cap' },

		// Duration
		buffdurationformula: { label: 'Duration formula', hint: 'Values 200+ use that exact tick count', widget: { kind: 'select', options: spellDurationFormulas } },
		buffduration: { label: 'Duration cap', hint: 'Maximum ticks (1 tick = 6 seconds)' },
		AEDuration: { label: 'AE / rain duration', hint: 'Milliseconds (2500+ for rain waves)' },
		short_buff_box: { label: 'Short buff box', hint: 'Places buff in the song / short-duration window', widget: { kind: 'toggle' } },
		numhitstype: { label: 'Hit limit type', widget: { kind: 'select', options: spellNumHitTypes } },
		numhits: { label: 'Hit limit count', hint: 'Number of hits or triggers before buff fades' },
		dot_stacking_exempt: { label: 'Unstackable DoT', hint: 'Prevents multiple casters from stacking this DoT', widget: { kind: 'toggle' } },
		suspendable: { label: 'Suspendable', hint: 'Timer pauses in suspended-buff zones', widget: { kind: 'toggle' } },
		persistdeath: { label: 'Persist through death', hint: 'Buff is not stripped on death', widget: { kind: 'toggle' } },
		no_block: { label: 'Cannot be blocked', hint: 'Ignores blocked-buff lists', widget: { kind: 'toggle' } },
		field232: { label: 'Cannot click off', hint: 'Prevents manual buff removal', widget: { kind: 'toggle' } },
		pvp_duration: { label: 'PvP duration formula', widget: { kind: 'select', options: spellDurationFormulas } },
		pvp_duration_cap: { label: 'PvP duration cap', hint: 'Maximum ticks in PvP' },

		// Targeting and range
		targettype: { label: 'Target type', widget: { kind: 'select', options: spellTargetTypes } },
		range: { label: 'Range', hint: 'Maximum casting distance' },
		min_range: { label: 'Minimum range' },
		aoerange: { label: 'AE range', hint: 'Area-of-effect radius' },
		aemaxtargets: { label: 'AE max targets', hint: '0 for unlimited' },
		pcnpc_only_flag: { label: 'Target PC / NPC filter', widget: { kind: 'select', options: spellPcNpcOnly } },
		can_mgb: { label: 'Mass Group Buff', hint: '0 = no, non-zero (1 or −1) = allowed' },
		npc_no_los: { label: 'Ignore line of sight', hint: 'Skips LoS check for NPCs and directional spells', widget: { kind: 'toggle' } },
		pushback: { label: 'Push back', hint: 'Horizontal knockback force' },
		pushup: { label: 'Push up', hint: 'Vertical knockback force' },
		ConeStartAngle: { label: 'Cone start angle', hint: 'Degrees for directional AE' },
		ConeStopAngle: { label: 'Cone stop angle', hint: 'Degrees for directional AE' },
		min_dist: { label: 'Close distance', hint: 'Distance modifier close threshold' },
		min_dist_mod: { label: 'Close distance mod', hint: 'Power multiplier at close distance' },
		max_dist: { label: 'Far distance', hint: 'Distance modifier far threshold' },
		max_dist_mod: { label: 'Far distance mod', hint: 'Power multiplier at far distance' },

		// Resist
		resisttype: { label: 'Resist type', widget: { kind: 'select', options: spellResistTypes } },
		ResistDiff: { label: 'Resist modifier', hint: 'Negative values are harder to resist' },
		no_partial_resist: { label: 'No partial resist', hint: '0 = allow partials, non-zero (1 or −1) = full resist only' },
		field209: { label: 'Unresistable', hint: 'Non-zero makes spell unresistable and charms unbreakable' },
		MinResist: { label: 'Minimum resist chance', hint: '0 for no floor' },
		MaxResist: { label: 'Maximum resist chance', hint: '0 for no cap' },
		reflectable: { label: 'Reflectable', hint: 'Can be reflected back at the caster', widget: { kind: 'toggle' } },
		field160: { label: 'Feedbackable', hint: 'Triggers spell damage shields on target', widget: { kind: 'toggle' } },
		nodispell: { label: 'Dispel flag', hint: 'Non-zero prevents normal dispels' },
		pvpresistbase: { label: 'PvP resist modifier' },
		pvpresistcalc: { label: 'PvP resist per level' },
		pvpresistcap: { label: 'PvP resist cap' },

		// Effect slots, reagents, class levels
		...effectSlotFields,
		...reagentFields,
		...classFields,

		// Messages
		you_cast: { label: 'You cast' },
		other_casts: { label: 'Other casts' },
		cast_on_you: { label: 'Cast on you' },
		cast_on_other: { label: 'Cast on other' },
		spell_fades: { label: 'Spell fades' },

		// Icons and animations
		new_icon: { label: 'Spell icon', hint: 'Icon index used for spell gems and buff window' },
		icon: { label: 'Legacy icon' },
		memicon: { label: 'Legacy membar icon' },
		CastingAnim: { label: 'Casting animation' },
		TargetAnim: { label: 'Target animation' },
		TravelType: { label: 'Travel type' },
		spellanim: { label: 'Spell animation', hint: 'Particle effect index' },
		SpellAffectIndex: { label: 'Spell affect index', hint: 'Graphical effect category', widget: { kind: 'select', options: spellAffectIndices } },
		nimbuseffect: { label: 'Nimbus effect', hint: 'Duration particle effect ID' },

		// Restrictions
		zonetype: { label: 'Zone type', widget: { kind: 'select', options: spellZoneTypes } },
		EnvironmentType: { label: 'Environment type' },
		TimeOfDay: { label: 'Time of day', widget: { kind: 'select', options: spellTimeOfDay } },
		InCombat: { label: 'In combat', hint: 'Usable while in combat', widget: { kind: 'toggle' } },
		OutofCombat: { label: 'Out of combat', hint: 'Usable while out of combat', widget: { kind: 'toggle' } },
		sneaking: { label: 'Requires sneaking', widget: { kind: 'toggle' } },
		CastRestriction: { label: 'Target restriction ID', hint: 'SpellRestriction ID checked on target' },
		field220: { label: 'Caster requirement ID', hint: 'SpellRestriction ID checked on caster' },
		ldon_trap: { label: 'LDoN trap / chest', hint: 'Affects inanimate LDoN objects', widget: { kind: 'toggle' } },

		// Advanced
		viral_targets: { label: 'Viral min spread time', hint: 'Minimum seconds between viral spreads' },
		viral_timer: { label: 'Viral max spread time', hint: 'Maximum seconds between viral spreads' },
		viral_range: { label: 'Viral spread radius' },
		field198: { label: 'No detrimental aggro', hint: 'Detrimental spell generates no aggro', widget: { kind: 'toggle' } },
		field217: { label: 'Override crit chance', hint: 'Caps maximum critical chance' },
		maxtargets: { label: 'No heal / damage item mod', hint: 'Server reads column 219 as no_heal_damage_item_mod' },
		field221: { label: 'Spell class', hint: 'Spell category for focus limits' },
		field222: { label: 'Spell subclass', hint: 'Spell subcategory for focus limits' },
		...deityFields,
	},
};
