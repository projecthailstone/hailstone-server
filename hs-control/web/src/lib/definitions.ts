import type { Definition, DefinitionKind } from './api-types';
import { utf8Bytes } from './columns';

export const titleFields: Record<string, string> = {
	class: 'Base class', gender: 'Base gender', status: 'Minimum account status',
	char_id: 'Character ID', item_id: 'Required item ID', title_set: 'Title set',
	min_aa_points: 'Minimum spent AA', max_aa_points: 'Maximum spent AA',
	skill_id: 'Skill ID', min_skill_value: 'Minimum raw skill', max_skill_value: 'Maximum raw skill',
};

export const classes = ['Warrior', 'Cleric', 'Paladin', 'Ranger', 'Shadow Knight', 'Druid', 'Monk', 'Bard', 'Rogue',
	'Shaman', 'Necromancer', 'Wizard', 'Magician', 'Enchanter', 'Beastlord', 'Berserker'];
export const genders = ['Male', 'Female', 'Neuter'];

export function newDefinition(kind: DefinitionKind): Definition {
	if (kind === 'flags') return { id: '0', flag_name: '', enabled: '0', notes: '' };
	return { ...Object.fromEntries(Object.keys(titleFields).map((key) => [key, '-1'])),
		id: '0', prefix: '', suffix: '', title_set: '0' };
}

export function titlePreview(row: Definition) {
	return [row.prefix, 'Player', row.suffix].filter(Boolean).join(' ');
}

export function validReason(text: string) {
	return !!text.trim() && utf8Bytes(text.trim()) <= 200 && !/[\x00-\x1f\x7f]/.test(text.trim());
}

export function definitionProblem(kind: DefinitionKind, row: Definition): string {
	if (kind === 'flags') {
		if (/[\x00-\x1f\x7f]/.test(row.notes)) return 'Use a single line for notes.';
		if (!/^[A-Za-z0-9_-]{1,64}$/.test(row.flag_name)) return 'Use 1–64 ASCII letters, digits, underscores or dashes.';
		if (utf8Bytes(row.notes) > 255) return 'Notes exceed 255 UTF-8 bytes.';
		return '';
	}
	if (/[\x00-\x1f\x7f]/.test(row.prefix + row.suffix)) return 'Title parts cannot contain control characters.';
	if (!row.prefix.trim() && !row.suffix.trim()) return 'Enter a prefix or suffix.';
	if (utf8Bytes(row.prefix) > 31 || utf8Bytes(row.suffix) > 31) return 'Each title part can use up to 31 UTF-8 bytes.';
	for (const [field, label] of Object.entries(titleFields)) {
		const max = ({ class: 16, gender: 2, status: 255, skill_id: 77 } as Record<string, number>)[field] ?? 2147483647;
		const min = field === 'title_set' ? 0 : -1;
		const value = Number(row[field]);
		if (String(value) !== row[field] || !/^-?\d+$/.test(row[field]) || value < min || value > max) return label + ' must be an integer from ' + min + ' to ' + max + '.';
		if (value === 0 && (field === 'class' || field === 'char_id')) return label + ' must be positive or −1.';
	}
	if (Number(row.skill_id) === -1 && (Number(row.min_skill_value) >= 0 || Number(row.max_skill_value) >= 0))
		return 'Select a skill before setting skill bounds.';
	for (const column of ['skill_value', 'aa_points']) {
		const max = Number(row['max_' + column]);
		if (max >= 0 && Number(row['min_' + column]) > max) return titleFields['max_' + column] + ' is below the minimum.';
	}
	return '';
}

export function copyFlag(source: Definition): Definition {
	return { ...newDefinition('flags'), enabled: source.enabled, notes: source.notes };
}

export function lastOffset(total: number, size = 50) {
	return Math.max(0, Math.ceil(total / size) - 1) * size;
}
