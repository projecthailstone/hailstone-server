import type { StoragePage } from './api-types';
import { sameCharacter, validId } from './storage';

type Row = Record<string, string>;
export interface Mercenary extends Row {
	id: string;
	mercenary: string;
	owner: string;
	ownerName: string;
	ownerState: 'active' | 'deleted' | 'missing';
	buffs: string;
}
export interface MercenaryPage {
	rows: Mercenary[];
	total: number;
	more: boolean;
}

export const pageSize = 30;
export const counterFields: Record<string, string> = {
	hitCount: 'Hits', meleeRune: 'Melee rune', magicRune: 'Magic rune', dotRune: 'DoT rune',
	castX: 'Cast X', castY: 'Cast Y', castZ: 'Cast Z', extraDiChance: 'Extra DI chance',
	durationFormula: 'Duration formula', instrumentMod: 'Instrument modifier',
};

export function pageStats(page: MercenaryPage) {
	return {
		active: page.rows.filter(row => row.suspended === '0').length,
		buffs: page.rows.reduce((sum, row) => sum + Number(row.buffs), 0),
	};
}

export function mercenaryState(code: string) {
	return code === '0' ? 'Active' : code === '1' ? 'Suspended' : 'Unknown (' + code + ')';
}

export function mercenaryGender(code: string) {
	return (['Male', 'Female', 'Neuter'][Number(code)] ?? 'Unknown') + ' (' + code + ')';
}

type Load = (mode: 'merc-models' | 'merc-buffs', character: string, offset: number) => Promise<StoragePage>;

export async function inspectMercenary(row: Mercenary, load: Load, current: () => boolean) {
	if (row.ownerState !== 'active' || !validId(row.owner) || !row.ownerName || !validId(row.id))
		throw new Error('An active owner is required.');
	const owner = { id: row.owner, name: row.ownerName };
	const conflict = 'Mercenary records changed. Search again to refresh the directory.';
	let appearance: Row | undefined;
	const buffs: Row[] = [];
	for (const mode of ['merc-models', 'merc-buffs'] as const) {
		const seen = new Set<string>();
		for (let offset = 0; ; offset += 50) {
			if (!current()) return;
			if (offset >= 1000) throw new Error('Too many records to combine. Use the individual storage tabs.');
			const page = await load(mode, owner.id, offset);
			if (!current()) return;
			if (!sameCharacter(page, owner.id, owner) || (page.more && page.rows.length !== 50))
				throw new Error(conflict);
			for (const r of page.rows) {
				if (seen.has(r.id)) throw new Error(conflict);
				seen.add(r.id);
				if ((mode === 'merc-models' ? r.id : r.merc) !== row.id) continue;
				if (r.mercenary !== row.mercenary) throw new Error(conflict);
				if (mode === 'merc-models') appearance = r;
				else buffs.push(r);
			}
			if (!page.more) break;
		}
	}
	if (!appearance || String(buffs.length) !== row.buffs) throw new Error(conflict);
	return { appearance, buffs };
}
