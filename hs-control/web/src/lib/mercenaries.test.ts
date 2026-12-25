import { expect, it, vi } from 'vitest';
import { inspectMercenary, mercenaryGender, mercenaryState, pageStats, type Mercenary } from './mercenaries';

const row: Mercenary = { id: '81', mercenary: 'Alder', owner: '41', ownerName: 'Finch', ownerState: 'active', buffs: '1', suspended: '1' };
const model = { id: '81', mercenary: 'Alder', face: '1' };
const buff = { id: '72', merc: '81', mercenary: 'Alder', spell: '31' };
const owner = { id: '41', name: 'Finch', more: false };

it('uses page totals and retains unrecognized codes', () => {
	expect(pageStats({ rows: [row, { ...row, suspended: '0', buffs: '23' }], more: true, total: 40 })).toEqual({ active: 1, buffs: 24 });
	expect(mercenaryState('1')).toBe('Suspended');
	expect(mercenaryState('99')).toBe('Unknown (99)');
	expect(mercenaryGender('1')).toBe('Female (1)');
	expect(mercenaryGender('99')).toBe('Unknown (99)');
});

it('combines the selected mercenary only, even when its buffs start on another page', async () => {
	const load = vi.fn(async (mode: string, _: string, offset: number) => {
		if (mode === 'merc-models') return { ...owner, rows: [model] };
		return offset ? { ...owner, rows: [buff] } : { ...owner, more: true,
			rows: Array.from({ length: 50 }, (_, i) => ({ ...buff, id: String(i + 1), merc: '43' })) };
	});
	expect(await inspectMercenary(row, load, () => true)).toEqual({ appearance: model, buffs: [buff] });
	expect(load).toHaveBeenLastCalledWith('merc-buffs', '41', 50);
});

it('refuses changed names, IDs, buff counts, duplicates, missing owners and stale responses', async () => {
	for (const invalid of [{ name: 'New' }, { id: '2' }, { rows: [] }, { rows: [model, model] }, { rows: [{ ...model, mercenary: 'Other' }] }]) {
		await expect(inspectMercenary(row, async () => ({ ...owner, rows: [model], ...invalid }), () => true)).rejects.toThrow('records changed');
	}
	const load = vi.fn(async () => ({ ...owner, rows: [model] }));
	await expect(inspectMercenary({ ...row, ownerState: 'missing' }, load, () => true)).rejects.toThrow('active owner');
	expect(load).not.toHaveBeenCalled();
	await expect(inspectMercenary(row, load, () => load.mock.calls.length === 0)).resolves.toBeUndefined();
	expect(load).toHaveBeenCalledOnce();
	await expect(inspectMercenary(row, load, () => true)).rejects.toThrow('records changed');
});
