import { expect, it } from 'vitest';
import { canChange, matchesPoint, resetState, validInstance } from './spawnStatus';

const point = { id: '7101', zone: 'east', version: '0', spawngroupID: '7001' };
const base = { id: '80', disabled: true };
const inherited = { point: '7101', zone: 'east', group: '7001', version: '0', instance: '33', base, override: null, enabled: false };

it('requires canonical instance IDs, including the default instance', () => {
	expect(['', '00', '-1', '0', '1', '65535', '65536'].map(validInstance)).toEqual([false,false,false,true,true,true,false]);
});

it('distinguishes inherited and explicit settings, including pinning the inherited state', () => {
	expect(matchesPoint(inherited, point, '33')).toBe(true);
	expect(canChange(inherited, 'enable')).toBe(true);
	expect(canChange(inherited, 'disable')).toBe(true);
	expect(canChange(inherited, 'reset')).toBe(false);
	const pinned = { ...inherited, override: { id: '81', disabled: false }, enabled: true };
	expect(matchesPoint(pinned, point, '33')).toBe(true);
	expect(canChange(pinned, 'enable')).toBe(false);
	expect(canChange(pinned, 'disable')).toBe(true);
	expect(canChange(pinned, 'reset')).toBe(true);
	expect(resetState(pinned)).toBe('Disabled');
});

it('handles default instance reset and rejects inconsistent or stale snapshots', () => {
	const zero = { ...inherited, instance: '0', override: base };
	expect(matchesPoint(zero, point, '0')).toBe(true);
	expect(resetState(zero)).toBe('Enabled');
	expect(matchesPoint({ ...zero, override: null }, point, '0')).toBe(false);
	expect(matchesPoint({ ...zero, override: null, base: null, enabled: true }, point, '0')).toBe(true);
	for (const field of ['point','instance','zone','group','version'])
		expect(matchesPoint({ ...inherited, [field]: '999' }, point, '33')).toBe(false);
	expect(matchesPoint({ ...inherited, enabled: true }, point, '33')).toBe(false);
});
