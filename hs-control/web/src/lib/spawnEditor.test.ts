import { expect, it } from 'vitest';
import { spawnId, spawnMap, spawnQuery, spawnRow, verifyGroups } from './spawnEditor';
import { parseHash } from './router';

const row = { spawngroupID: '7001', npcID: '7', chance: '70' };
const point = { id: '7101', zone: 'east', version: '0', spawngroupID: '7001' };
const card = { group: { id: '7001' }, entries: [{ row, name: null }], points: [point] };

it('keeps the exact composite entry key, point ID, copy key and map version zero', () => {
	expect(parseHash('#/spawn-editor?group=7001').name).toBe('spawn-editor');
	expect(parseHash(spawnRow('spawnentry', row)).query.key).toBe('{"spawngroupID":"7001","npcID":"7"}');
	expect(parseHash(spawnRow('spawn2', point)).query.key).toBe('{"id":"7101"}');
	expect(parseHash(spawnRow('spawn2', point, true)).query).toEqual({ new: '1', like: '{"id":"7101"}' });
	expect(parseHash(spawnMap(point)).query).toEqual({ q: 'east', version: '0', spawn: '7101' });
});

it('combines case-normalized zone filters and preserves the include-unassigned option', () => {
	expect(spawnQuery(' Guard ', ' East,west,EAST ', true, 25)).toEqual({ q: 'Guard', zones: 'east,west', spawned: '0', offset: 25, limit: 25 });
	expect(spawnQuery('', '', false, 0).spawned).toBe('1');
	for (const zones of ['a,,b', 'zone name', 'a'.repeat(33), Array.from({length: 33}, (_, n) => 'z' + n).join(',')])
		expect(() => spawnQuery('', zones, true, 0)).toThrow();
	expect(() => spawnQuery('é'.repeat(41), '', true, 0)).toThrow();
	expect(() => spawnQuery('', '', true, -1)).toThrow();
});

it('rejects invalid IDs and mismatched groups or nested rows', () => {
	expect(['0','01','7','2147483647','2147483648'].map(spawnId)).toEqual([false,false,true,true,false]);
	expect(verifyGroups({ npc: '7' }, [card])).toEqual([card]);
	expect(verifyGroups({ group: '7001' }, [card])).toEqual([card]);
	expect(() => verifyGroups({ npc: '8' }, [card])).toThrow();
	expect(() => verifyGroups({ group: '1' }, [card])).toThrow();
	expect(() => verifyGroups({ group: '7001' }, [{ ...card, points: [{ ...point, spawngroupID: '2' }] }])).toThrow();
});
