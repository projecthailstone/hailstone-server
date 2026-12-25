import { describe, expect, it } from 'vitest';
import { actorPoint, applyLiveFrame, npcActionRequest, parseLiveFrame } from './liveMap';

const actor = (id: number, name: string, x = 10) => [id, 0, x, 20, 3, 128, name, 0, 0, 1, 0, 0, 6, 0, 60, 0, 0, 0];

describe('live zone map frames', () => {
	it('validates and applies a full actor baseline', () => {
		const next = applyLiveFrame(new Map(), 0, { status: 'ok', seq: 1, full: true, changes: [actor(7, 'Aster')], removed: [] });
		expect(next?.rows.get(7)).toMatchObject({ kind: 'player', label: 'Aster · Level 60', x: '10', y: '20',
			live: { rawKind: 0, level: 60, race: 1, gender: 0, texture: 0, size: 6, zOffset: 0, engaged: false } });
		const inCombat = actor(8, 'Beryl');
		inCombat[17] = 1;
		expect(actorPoint(inCombat)?.live?.engaged).toBe(true);
	});

	it('retains NPC identity and appearance details for live inspection', () => {
		const npc = [27, 1, 10, 20, 3, 128, 'A Goblin', 812, 4001, 2, 1, 3, 6, -1, 35, 0, 0, 1];
		npc[15] = 4567;
		const point = actorPoint(npc);
		expect(point).toMatchObject({ kind: 'npc', label: 'A Goblin · NPC 812 · Spawn 4001 · Level 35 · Engaged',
			live: { rawKind: 1, npcTypeId: 812, spawnId: 4001, race: 2, gender: 1, texture: 3,
				size: 6, zOffset: -1, level: 35, token: 4567, engaged: true } });
		expect(actorPoint([...npc.slice(0, 9), 'bad', ...npc.slice(10)])).toBeNull();
		expect(actorPoint([29, 3, 0, 0, 0, 0, 'Goblin corpse', 812, 0, 2, 1, 3, 6, -1, 35, 0, 0, 0])?.label)
			.toContain('NPC corpse');
		expect(actorPoint([30, 4, 0, 0, 0, 0, 'Aster corpse', 0, 0, 1, 0, 0, 6, 0, 60, 0, 0, 0])?.label)
			.toContain('Player corpse');
	});

	it('creates actions only for supported live NPC, pet and corpse incarnations', () => {
		const npc = [27, 1, 10, 20, 3, 128, 'A Goblin', 812, 4001, 2, 1, 3, 6, -1, 35, 4567, 0];
		const point = actorPoint(npc)!;
		const npcCorpse = actorPoint([29, 3, 10, 20, 3, 128, 'Rat corpse', 1, 0, 2, 1, 3, 6, -1, 5, 4569, 0])!;
		const largeNpc = [...npc];
		largeNpc[0] = 65536;
		expect(npcActionRequest(point, 'zonehost-a', 'qeynos', 'heal')).toEqual({ host: 'zonehost-a', zone: 'qeynos', instance_id: 0,
			id: 27, kind: 1, token: 4567, name: 'A Goblin', action: 'heal' });
		expect(npcActionRequest(point, 'zonehost-a', 'qeynos', 'kill')?.action).toBe('kill');
		expect(npcActionRequest(point, 'zonehost-a', 'qeynos', 'depop')?.action).toBe('depop');
		expect(npcActionRequest(point, 'zonehost-a', 'qeynos', 'move', {x: 1, y: 2, z: 3})).toMatchObject({action: 'move', position: {x: 1, y: 2, z: 3}});
		expect(npcActionRequest(point, 'zonehost-a', 'qeynos', 'move')).toBeNull();
		expect(npcActionRequest(actorPoint(actor(28, 'Player'))!, 'zonehost-a', 'qeynos', 'heal')).toBeNull();
		const pet = actorPoint([29, 2, 1, 2, 3, 0, 'Pet', 1, 0, 1, 0, 0, 1, 0, 1, 4568, 0])!;
		expect(npcActionRequest(pet, 'zonehost-a', 'qeynos', 'heal')).toMatchObject({ kind: 2, action: 'heal' });
		expect(npcActionRequest(pet, 'zonehost-a', 'qeynos', 'kill')).toBeNull();
		expect(npcActionRequest(actorPoint(largeNpc)!, 'zonehost-a', 'qeynos', 'heal')).toBeNull();
		expect(npcActionRequest(point, '', 'qeynos', 'heal')).toBeNull();
		expect(npcActionRequest(npcCorpse, 'zonehost-a', 'qeynos', 'move', {x: 3, y: 4, z: 5})).toMatchObject({kind: 3, action: 'move'});
		expect(npcActionRequest(npcCorpse, 'zonehost-a', 'qeynos', 'remove')).toMatchObject({kind: 3, action: 'remove'});
		expect(npcActionRequest(npcCorpse, 'zonehost-a', 'qeynos', 'heal')).toBeNull();
		expect(npcActionRequest(actorPoint([30, 4, 1, 2, 3, 0, 'Aster corpse', 0, 0, 1, 0, 0, 6, 0, 60, 4570, 0])!, 'zonehost-a', 'qeynos', 'remove')).toBeNull();
	});

	it('applies contiguous deltas and removes departed actors', () => {
		const baseline = applyLiveFrame(new Map(), 0, { status: 'ok', seq: 3, full: true, changes: [actor(7, 'Aster'), actor(8, 'Beryl')], removed: [] })!;
		const next = applyLiveFrame(baseline.rows, baseline.seq, { status: 'ok', seq: 4, full: false, changes: [actor(7, 'Aster', 11)], removed: [8] });
		expect(next?.rows.size).toBe(1);
		expect(next?.rows.get(7)?.x).toBe('11');
	});

	it('accepts the optional bounded health extension while preserving older actor rows', () => {
		const npc = [27, 1, 10, 20, 3, 128, 'A Goblin', 812, 4001, 2, 1, 3, 6, -1, 35, 0, 0, 1,
			{ current: 40, maximum: 100 }];
		expect(actorPoint(npc)?.live?.health).toEqual({ current: 40, maximum: 100 });
		expect(actorPoint([...npc.slice(0, 18), { current: 101, maximum: 100 }])).toBeNull();
		expect(actorPoint([...npc.slice(0, 18), { current: 40, maximum: 100, extra: true }])).toBeNull();
		expect(actorPoint([...npc.slice(0, 18), { currentHp: 40, maximumHp: 100 }])).toBeNull();
		expect(actorPoint([...npc, 'unexpected'])).toBeNull();
		const healthOnly = [...npc.slice(0, 17), { current: 40, maximum: 100 }];
		expect(actorPoint(healthOnly)?.live).toMatchObject({ health: { current: 40, maximum: 100 } });
		expect(actorPoint(healthOnly)?.live?.engaged).toBeUndefined();
		expect(actorPoint([...healthOnly.slice(0, 1), 0, ...healthOnly.slice(2)])).toBeNull();
	});

	it('rejects gaps, malformed actors and incomplete removal claims', () => {
		const baseline = applyLiveFrame(new Map(), 0, { status: 'ok', seq: 1, full: true, changes: [actor(7, 'Aster')], removed: [] })!;
		expect(applyLiveFrame(baseline.rows, 1, { status: 'ok', seq: 3, full: false, changes: [], removed: [] })).toBeNull();
		expect(actorPoint([7, 0, NaN, 20, 3, 0, 'Aster'])).toBeNull();
		expect(actorPoint(actor(7, 'Aster').slice(0, 17))?.kind).toBe('player');
		expect(parseLiveFrame({ status: 'ok', seq: 2, full: true, changes: [], removed: [7] })).toBeNull();
		expect(parseLiveFrame({ status: 'ok', seq: 2, full: false, changes: [], removed: ['7'] })).toBeNull();
		expect(parseLiveFrame({ status: 'ok', seq: 2, full: false, changes: [], removed: [true] })).toBeNull();
		expect(applyLiveFrame(baseline.rows, 1, { status: 'ok', seq: 2, full: false, changes: [], removed: [8] })).toBeNull();
	});
});
