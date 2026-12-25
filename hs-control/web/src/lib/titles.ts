import type { Definition, DefinitionPage } from './api-types';
import { classes, genders } from './definitions';

export interface TitlePage extends DefinitionPage {
	total?: number;
	items?: Record<string, string>;
	characters?: Record<string, string>;
	sets?: { id: string; count: string; sample: string }[];
}

// SkillType IDs in common/skills.h. Dragon Punch and Tail Rake share ID 21.
export const skills = [
	'1H Blunt', '1H Slashing', '2H Blunt', '2H Slashing', 'Abjuration',
	'Alteration', 'Apply Poison', 'Archery', 'Backstab', 'Bind Wound',
	'Bash', 'Block', 'Brass Instruments', 'Channeling', 'Conjuration',
	'Defense', 'Disarm', 'Disarm Traps', 'Divination', 'Dodge',
	'Double Attack', 'Dragon Punch / Tail Rake', 'Dual Wield', 'Eagle Strike', 'Evocation',
	'Feign Death', 'Flying Kick', 'Forage', 'Hand to Hand', 'Hide',
	'Kick', 'Meditate', 'Mend', 'Offense', 'Parry',
	'Pick Lock', '1H Piercing', 'Riposte', 'Round Kick', 'Safe Fall',
	'Sense Heading', 'Singing', 'Sneak', 'Specialize Abjure', 'Specialize Alteration',
	'Specialize Conjuration', 'Specialize Divination', 'Specialize Evocation', 'Pick Pockets', 'Stringed Instruments',
	'Swimming', 'Throwing', 'Tiger Claw', 'Tracking', 'Wind Instruments',
	'Fishing', 'Make Poison', 'Tinkering', 'Research', 'Alchemy',
	'Baking', 'Tailoring', 'Sense Traps', 'Blacksmithing', 'Fletching',
	'Brewing', 'Alcohol Tolerance', 'Begging', 'Jewelry Making', 'Pottery',
	'Percussion Instruments', 'Intimidation', 'Berserking', 'Taunt', 'Frenzy',
	'Remove Traps', 'Triple Attack', '2H Piercing',
];

// AccountStatus in common/emu_constants.h. Custom numeric thresholds are valid, too.
export const statuses: Record<string, string> = {
	'-1': 'Any', 0: 'Player', 10: 'Steward', 20: 'Apprentice Guide', 50: 'Guide', 80: 'Quest Troupe',
	81: 'Senior Guide', 85: 'GM Tester', 90: 'EQ Support', 95: 'GM Staff', 100: 'GM Admin',
	150: 'GM Lead Admin', 160: 'Quest Master', 170: 'GM Areas', 180: 'GM Coder',
	200: 'GM Mgmt', 250: 'GM Impossible', 255: 'GM Max',
};

function range(low: string, high: string) {
	if (Number(low) >= 0 && Number(high) >= 0) return low + '–' + high;
	if (Number(low) >= 0) return '≥ ' + low;
	if (Number(high) >= 0) return '≤ ' + high;
	return '';
}

export function requirements(row: Definition) {
	const labels: string[] = [];
	if (Number(row.char_id) >= 0) labels.push('Character #' + row.char_id);
	// zone/titles.cpp ignores item ID 0.
	if (Number(row.item_id) > 0) labels.push('Item #' + row.item_id);
	if (Number(row.title_set) > 0) labels.push('Set #' + row.title_set);
	if (Number(row.class) >= 0) labels.push(classes[Number(row.class) - 1] ?? 'Class #' + row.class);
	if (Number(row.gender) >= 0) labels.push(genders[Number(row.gender)] ?? 'Gender #' + row.gender);
	if (Number(row.status) >= 0) labels.push('Status ≥ ' + row.status + (statuses[row.status] ? ' (' + statuses[row.status] + ')' : ''));
	const aa = range(row.min_aa_points, row.max_aa_points);
	if (aa) labels.push('Spent AA ' + aa);
	if (Number(row.skill_id) >= 0) {
		const bounds = range(row.min_skill_value, row.max_skill_value);
		labels.push((skills[Number(row.skill_id)] ?? 'Skill #' + row.skill_id) + ' ' + (bounds || '(no skill bounds)'));
	}
	return labels.join(' · ') || 'No restrictions';
}

export function setSize(sets: TitlePage['sets'], id: string, original: Definition | null) {
	if (!sets || !/^[1-9]\d*$/.test(id) || Number(id) > 2147483647) return null;
	const count = Number(sets.find(s => s.id === id)?.count ?? 0);
	return count + (original?.title_set === id ? 0 : 1);
}

export function copyTitle(original: Definition): Definition {
	return { ...original, id: '0' };
}
