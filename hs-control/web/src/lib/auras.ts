import type { RowValues } from './api-types';
import { utf8Bytes } from './columns';

// Numeric values follow AuraType, AuraSpawns and AuraMovement in zone/aura.h.
export const auraTypes = ['All friendlies', 'Group members', 'Group members’ pets', 'Totem', 'Entry trap', 'Exit trap', 'Fully scripted'];
export const auraChoices: Record<string, string[]> = {
	aura_type: auraTypes,
	spawn_type: ['Group members', 'Everyone', 'No one'],
	movement: ['Follow caster', 'Stationary', 'Pathing (unimplemented)'],
};

export const auraHints: Record<string, string> = {
	type: 'Aura spell ID (key)', spell_id: 'Effect spell ID', npc_type: 'NPC template ID',
	name: 'Display name, up to 63 UTF-8 bytes', distance: 'Radius in server units',
	duration: 'Lifetime in seconds, 0 disables expiry', cast_time: 'Cast interval in seconds, 0 disables repeats',
	icon: 'Icon ID, −1 uses the effect spell icon', aura_type: 'Effect behavior', spawn_type: 'Entity visibility', movement: 'Movement',
};

export const auraReferences = [
	{ field: 'type', table: 'spells_new', label: 'Aura spell' },
	{ field: 'spell_id', table: 'spells_new', label: 'Effect spell' },
	{ field: 'npc_type', table: 'npc_types', label: 'NPC' },
] as const;

export function auraProblems(row: RowValues) {
	const problems: Record<string, string> = {};
	if (!row.name?.trim() || row.name.includes('\0') || utf8Bytes(row.name) > 63) problems.name = 'Enter a nonblank name of at most 63 UTF-8 bytes.';
	function range(key: string, min: number, max: number) {
		const value = row[key] ?? '';
		if (!/^-?\d+$/.test(value) || Number(value) < min || Number(value) > max)
			problems[key] = 'Enter a whole number from ' + min + ' to ' + max + '.';
	}
	range('type', 2, 2147483647);
	range('spell_id', 2, 2147483647);
	range('npc_type', 1, 2147483647);
	// GetAuraEntry squares the radius and converts seconds to milliseconds in signed 32-bit arithmetic.
	range('distance', 0, 46340);
	range('duration', 0, 2147483);
	range('cast_time', -1, 2147483);
	range('icon', -1, 2147483647);
	for (const [key, labels] of Object.entries(auraChoices)) range(key, 0, labels.length - 1);
	return problems;
}
