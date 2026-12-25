import { utf8Bytes } from './columns';

export const namedFields = [
	{ field: 'class', key: 'classes', label: 'NPC class' },
	{ field: 'race', key: 'races', label: 'NPC race' },
	{ field: 'bodytype', key: 'bodytypes', label: 'NPC body type' },
] as const;

export const assignments = [
	{ field: 'loottable_id', label: 'Loot table', count: 'Loot entries' },
	{ field: 'merchant_id', label: 'Merchant', count: 'Inventory slots' },
	{ field: 'npc_faction_id', label: 'Faction list', count: 'Faction entries' },
	{ field: 'npc_spells_id', label: 'Spell list', count: 'Direct spells' },
	{ field: 'npc_spells_effects_id', label: 'Spell effects', count: 'Direct effects' },
	{ field: 'alt_currency_id', label: 'Alternate currency', count: 'Resolved items' },
] as const;

export type AssignmentField = typeof assignments[number]['field'];
export type Choices = { total: number; items: { id: string; name: string; count: string }[] };
export const choiceLimit = 25;

export function choiceQuery(field: AssignmentField, input: string, offset: number) {
	const q = input.trim();
	if (utf8Bytes(q) > 80 || (/^\d+$/.test(q) && Number(q) > 4294967295)) return null;
	return { field, q, offset: String(offset), limit: String(choiceLimit) };
}
