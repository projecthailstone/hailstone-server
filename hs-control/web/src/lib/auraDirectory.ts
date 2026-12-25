import type { RowValues } from './api-types';
import { auraTypes } from './auras';
import { addIcons, maxIcons } from './itemIcons';

export type AuraSummary = RowValues & { type: string; name: string; aura_type: string };
export const auraGroups = { all: 'All groups', support: 'Support', world: 'World', scripted: 'Scripted' };
export function matchesAura(row: AuraSummary, q: string, group: string, behavior: string) {
	if (behavior && row.aura_type !== behavior) return false;
	const index = Number(row.aura_type);
	if (group !== 'all' && group !== (index <= 2 ? 'support' : index <= 5 ? 'world' : 'scripted')) return false;
	const needle = q.trim().toLowerCase();
	return !needle || [row.type, row.name, row.casting_name, row.spell_id, row.spell_name, row.npc_type, row.npc_name,
		auraTypes[index], index === 2 ? 'Group pets' : index === 4 ? 'Enter trap' : '']
		.some(part => part?.toLowerCase().includes(needle));
}

export function persistent(row: RowValues) {
	const effects = Array.from({ length: 12 }, (_, index) => row['effectid' + (index + 1)]);
	if (effects.includes('351')) return '1';
	return effects.every(e => e != null) ? '0' : null;
}

export function effectiveIcon(row: RowValues, linked: string | null | undefined) {
	const icon = row.icon === '-1' ? linked : row.icon;
	return icon && /^\d+$/.test(icon) ? icon : '';
}

export function spellIcons(files: File[], canceled: () => boolean) {
	if (files.length > maxIcons) throw new Error('Choose up to ' + maxIcons + ' icons.');
	// Share the PNG decoder, bounds and duplicate detection with the item icon browser.
	const pngs = files.map(file => {
		const id = /^(\d{1,10})\.png$/i.exec(file.name)?.[1];
		if (!id || Number(id) > 2147483647) throw new Error('Choose numbered spell icon PNGs such as 123.png.');
		return new File([file], 'item_' + id + '.png', { type: 'image/png' });
	});
	return addIcons(pngs, new Map(), canceled);
}
