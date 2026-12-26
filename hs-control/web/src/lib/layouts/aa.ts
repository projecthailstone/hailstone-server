import { calculators } from '../bitmasks';
import { spellEffects } from './spellEffects';
import type { Layout } from './types';

// common/races.h RaceBitmask, common/classes.h player_class_bitmasks, common/deity.h Deity::Bitmask.
// aa_ability.classes stores bit (class - 1) (common/content_aa.h kAaClassBits = 0xFFFF); zone/aa_build.cpp shifts it
// left by one bit when loading into zone memory.
const raceBits = calculators[0].bits;
const classBits = calculators[1].bits;
const deityBits = calculators[2].bits;

// zone/aa.h namespace AACategory
export const aaCategories: Record<string, string> = {
	'-1': 'None',
	'1': 'Passive',
	'2': 'Progression',
	'3': 'Shroud Passive',
	'4': 'Shroud Active',
	'5': 'Veteran Reward',
	'6': 'Tradeskill',
	'7': 'Expendable',
	'8': 'Racial Innate',
	'9': 'EverQuest',
};

// common/emu_constants.h namespace AccountStatus / account_status_names
export const accountStatuses: Record<string, string> = {
	'0': 'Player',
	'10': 'Steward',
	'20': 'Apprentice Guide',
	'50': 'Guide',
	'80': 'Quest Troupe',
	'81': 'Senior Guide',
	'85': 'GM Tester',
	'90': 'EQ Support',
	'95': 'GM Staff',
	'100': 'GM Admin',
	'150': 'GM Lead Admin',
	'160': 'Quest Master',
	'170': 'GM Areas',
	'180': 'GM Coder',
	'200': 'GM Mgmt',
	'250': 'GM Impossible',
	'255': 'GM Max',
};

// common/emu_versions.h EQ::expansions::Expansion and common/emu_versions.cpp ExpansionName
export const aaExpansions: Record<string, string> = {
	'0': 'EverQuest',
	'1': 'The Ruins of Kunark',
	'2': 'The Scars of Velious',
	'3': 'The Shadows of Luclin',
	'4': 'The Planes of Power',
	'5': 'The Legacy of Ykesha',
	'6': 'Lost Dungeons of Norrath',
	'7': 'Gates of Discord',
	'8': 'Omens of War',
	'9': 'Dragons of Norrath',
	'10': 'Depths of Darkhollow',
	'11': 'Prophecy of Ro',
	'12': "The Serpent's Spine",
	'13': 'The Buried Sea',
	'14': 'Secrets of Faydwer',
	'15': 'Seeds of Destruction',
	'16': 'Underfoot',
	'17': 'House of Thule',
	'18': 'Veil of Alaris',
	'19': 'Rain of Fear',
	'20': 'Call of the Forsaken',
	'21': 'The Darkened Sea',
	'22': 'The Broken Mirror',
	'23': 'Empires of Kunark',
	'24': 'Ring of Scale',
	'25': 'The Burning Lands',
	'26': 'Torment of Velious',
	'27': 'Claws of Veeshan',
	'28': 'Terror of Luclin',
	'29': 'Night of Shadows',
	'30': "Laurion's Song",
	'31': 'The Outer Brood',
};

export const aaAbilityLayout: Layout = {
	sections: [
		{ title: 'Identity', columns: ['name', 'enabled', 'category', 'type', 'first_rank_id'] },
		{ title: 'Eligibility', columns: ['classes', 'races', 'deities', 'drakkin_heritage', 'status'] },
		{ title: 'Behavior', columns: ['charges', 'grant_only', 'auto_grant_enabled', 'reset_on_death'] },
	],
	fields: {
		name: { label: 'Name', hint: 'Ability name.' },
		enabled: {
			label: 'Enabled',
			hint: 'Only abilities with enabled = 1 are built by zones. Disable instead of deleting an applied ability.',
			widget: { kind: 'toggle' },
		},
		category: {
			label: 'Category',
			hint: 'AACategory in zone/aa.h. Shroud categories require a Spirit Shroud or Monster Mission.',
			widget: { kind: 'select', options: aaCategories },
		},
		first_rank_id: { label: 'First rank', hint: 'ID of the first aa_ranks row in this ability’s chain.' },
		classes: {
			label: 'Classes',
			hint: 'Bit c − 1 for classes 1–16 (max 65535). Zones shift left by 1 bit when loading.',
			widget: { kind: 'flags', bits: classBits },
		},
		races: {
			label: 'Races',
			hint: 'Allowed playable races (RaceBitmask; 65535 for all).',
			widget: { kind: 'flags', bits: raceBits },
		},
		deities: {
			label: 'Deities',
			hint: 'Allowed deities (Deity::Bitmask; 131071 for all listed deities).',
			widget: { kind: 'flags', bits: deityBits },
		},
		drakkin_heritage: {
			label: 'Drakkin heritage',
			hint: 'Bitmask (1 << heritage, values 0–7). Checked for Drakkin characters only.',
		},
		status: {
			label: 'Minimum status',
			hint: 'Minimum account status required to see and use this ability.',
			widget: { kind: 'select', options: accountStatuses },
		},
		charges: { label: 'Charges', hint: 'Expendable AA charges (0 for non-expendable abilities).' },
		grant_only: {
			label: 'Grant only',
			hint: 'Cannot be purchased with AA points; must be granted. Excluded from refunds and auto-grant.',
			widget: { kind: 'toggle' },
		},
		auto_grant_enabled: {
			label: 'Auto-grant',
			hint: 'Eligible for automatic AA granting when expansion and level requirements are met.',
			widget: { kind: 'toggle' },
		},
		reset_on_death: {
			label: 'Reset on death',
			hint: 'Clears this ability’s recast timer when the character dies.',
			widget: { kind: 'toggle' },
		},
	},
};

export const aaRanksLayout: Layout = {
	sections: [
		{ title: 'Requirements & cost', columns: ['level_req', 'cost', 'expansion'] },
		{ title: 'Activation & timer', columns: ['spell', 'spell_type', 'recast_time'] },
		{ title: 'Rank chain', columns: ['prev_id', 'next_id'] },
		{ title: 'Client strings', columns: ['title_sid', 'desc_sid', 'upper_hotkey_sid', 'lower_hotkey_sid'] },
	],
	fields: {
		id: { label: 'Rank ID', hint: 'Must be 1 to 49998 (client AA window limit).' },
		level_req: { label: 'Level requirement', hint: 'Minimum character level required to purchase this rank.' },
		cost: { label: 'AA cost', hint: 'AA points required to purchase this rank.' },
		expansion: {
			label: 'Expansion',
			hint: 'Required expansion (0 = EverQuest base).',
			widget: { kind: 'select', options: aaExpansions },
		},
		spell: { label: 'Spell ID', hint: 'Spell cast on activation (0 or −1 for none).' },
		spell_type: { label: 'Recast timer', hint: 'Shared AA recast timer slot (0–99).' },
		recast_time: { label: 'Recast time', hint: 'Cooldown in seconds before cooldown-reduction AA effects.' },
		prev_id: { label: 'Previous rank', hint: 'Previous aa_ranks.id in the chain (−1 for the first rank).' },
		next_id: { label: 'Next rank', hint: 'Next aa_ranks.id in the chain (−1 or 0 ends the chain).' },
		title_sid: { label: 'Title string ID', hint: 'db_str row of type 1 (AA Name); −1 for none.' },
		desc_sid: { label: 'Description string ID', hint: 'db_str row of type 4 (AA Desc); −1 for none.' },
		upper_hotkey_sid: { label: 'Upper hotkey string ID', hint: 'db_str row of type 2 (Hotkey Line 1); −1 for none.' },
		lower_hotkey_sid: { label: 'Lower hotkey string ID', hint: 'db_str row of type 3 (Hotkey Line 2); −1 for none.' },
	},
};

export const aaRankEffectsLayout: Layout = {
	sections: [
		{ title: 'Effect', columns: ['effect_id', 'base1', 'base2'] },
	],
	fields: {
		rank_id: { label: 'Rank ID', hint: 'The aa_ranks.id this effect belongs to.' },
		slot: { label: 'Slot', hint: 'Effect slot number (1 and up; slots below 1 are ignored).' },
		effect_id: {
			label: 'Spell effect',
			hint: 'SpellEffect ID from common/spdat.h.',
			widget: { kind: 'select', options: spellEffects },
		},
		base1: { label: 'Base value', hint: 'Effect base_value.' },
		base2: { label: 'Limit value', hint: 'Effect limit_value.' },
	},
};

export const aaRankPrereqsLayout: Layout = {
	sections: [
		{ title: 'Prerequisite', columns: ['points'] },
	],
	fields: {
		rank_id: { label: 'Rank ID', hint: 'The aa_ranks.id that requires this prerequisite.' },
		aa_id: { label: 'Required ability', hint: 'The aa_ability.id the character must already have (values <= 0 are ignored).' },
		points: { label: 'Required ranks', hint: 'Minimum ranks owned in the required ability (values <= 0 are ignored).' },
	},
};

export const aaLayouts: Record<string, Layout> = {
	aa_ability: aaAbilityLayout,
	aa_ranks: aaRanksLayout,
	aa_rank_effects: aaRankEffectsLayout,
	aa_rank_prereqs: aaRankPrereqsLayout,
};
