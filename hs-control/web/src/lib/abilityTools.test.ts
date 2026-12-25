import { expect, it } from 'vitest';
import { abilityGroups, abilityNames, effectiveActiveAbilityIds, encodeAbilities, isAbilityActive, parameterNames, parseAbilities, setParameter } from './abilityTools';

it('round-trips every Hailstone ability and preserves ordering, signed values and explicit zeros', () => {
	expect(Object.keys(abilityNames)).toHaveLength(57);
	const all = Array.from({ length: 57 }, (_, i) => (i + 1) + ',1').join('^');
	for (const code of ['', all, '7,1^6,0^1,2,6000,97^4,1,25,-1,100,0,0,0,0,0,17^11,1,1,200,90,80,0',
		'43,1,-2147483648^37,20^42,2147483647']) {
		expect(encodeAbilities(parseAbilities(code))).toBe(code);
	}
	expect(parameterNames[4][8]).toBe('range (%)');
	expect(parameterNames[11][4]).toBe('minimum range');
	expect(parameterNames[37]).toEqual(['health percentage', 'chance (%)']);
});

it('edits slots without shifting subsequent values or dropping explicit trailing zeros', () => {
	const rows = parseAbilities('1,2,6000,97^4,1,25,-1,100,0,0,0,0,0,17');
	setParameter(rows[0], 0, '9000');
	expect(encodeAbilities(rows)).toBe('1,2,9000,97^4,1,25,-1,100,0,0,0,0,0,17');
	setParameter(rows[1], 8, '');
	expect(encodeAbilities(rows)).toContain('4,1,25,-1,100,0,0,0,0,0');
	const row = parseAbilities('11,1')[0];
	setParameter(row, 4, '15');
	expect(encodeAbilities([row])).toBe('11,1,0,0,0,0,15');
	expect(() => setParameter(row, 9, '1')).toThrow();
});

it('rejects malformed, duplicate or out of range entries on import and edit', () => {
	for (const code of ['0,1', '58,1', '1,1^1,2', '1,3', '3', '4,', '5,1,', '5,1,,1', '2,1^',
		'2,1,-2147483649', '2,1,2147483648', '2,1,1e3', '2,1,1.5', '4,1,1,2,3,4,5,6,7,8,9,10']) {
		expect(() => parseAbilities(code)).toThrow();
	}
	const rows = parseAbilities('4,1');
	rows[0].params.push('1^7,1');
	expect(() => encodeAbilities(rows)).toThrow();
});

it('refuses output that the server would truncate', () => {
	const rows = Array.from({ length: 6 }, (_, i) => ({ id: i + 1, level: '1', params: Array(9).fill('123456789') }));
	expect(() => encodeAbilities(rows)).toThrow(/511/);
	expect(() => parseAbilities('2,1,' + '0'.repeat(508))).toThrow(/511/);
});

it('covers every ability once in the four categories and follows Hailstone parameter ordering', () => {
	const grouped = abilityGroups.flatMap(group => group.ids).sort((a,b) => a-b);
	expect(grouped).toEqual(Object.keys(abilityNames).map(Number));
	expect(abilityGroups.find(group => group.name === 'Resistances')!.ids).toContain(51);
	expect(parameterNames[51].slice(2, 4)).toEqual(['block (%)', 'parry (%)']);
	expect(parameterNames[11][0]).toBe('attacks');
	expect(encodeAbilities(parseAbilities('37,25^41,1'))).toBe('37,25^41,1');
});

it('names and round-trips ability 37 level plus both stored parameters', () => {
	expect(parameterNames[37]).toEqual(['health percentage', 'chance (%)']);
	const code = '37,20,75,42';
	const [row] = parseAbilities(code);
	expect(row.id).toBe(37);
	expect(row.level).toBe('20');
	expect(row.params).toEqual(['75', '42']);
	expect(parameterNames[row.id]).toHaveLength(row.params.length);
	expect(encodeAbilities([row])).toBe(code);
	expect(encodeAbilities(parseAbilities(code))).toBe(code);
});

it('names and preserves beta ability 41 parameter without conflating its level flag', () => {
	expect(parameterNames[41]).toEqual(['allow NPC to take aggro over client']);
	const code = '41,1,1';
	const [row] = parseAbilities(code);
	expect(row.level).toBe('1');
	expect(row.params).toEqual(['1']);
	setParameter(row, 0, '0');
	expect(row.level).toBe('1');
	expect(encodeAbilities([row])).toBe('41,1,0');
	expect(encodeAbilities(parseAbilities(code))).toBe(code);
});

it('matches nonzero boolean levels, summon modes and flee thresholds', () => {
	for (const id of Object.keys(abilityNames).map(Number).filter(id => id !== 1 && id !== 37)) {
		expect(isAbilityActive({ id, level: '-1' })).toBe(true);
		expect(isAbilityActive({ id, level: '0' })).toBe(false);
		expect(isAbilityActive({ id, level: '1' })).toBe(true);
	}
	for (const level of ['0', '-1', '3', '2147483647', '-2147483648']) {
		expect(isAbilityActive({ id: 1, level })).toBe(false);
	}
	for (const level of ['1', '2']) expect(isAbilityActive({ id: 1, level })).toBe(true);
	expect(isAbilityActive({ id: 37, level: '-1' })).toBe(false);
	expect(isAbilityActive({ id: 37, level: '0' })).toBe(false);
	expect(isAbilityActive({ id: 37, level: '1' })).toBe(true);
	for (const level of ['not-an-integer', '', '+1', '1.5', '1e3', '2147483648']) {
		expect(isAbilityActive({ id: 41, level })).toBe(false);
		expect(isAbilityActive({ id: 37, level })).toBe(false);
	}
});

it('counts effective Triple Attack after Quadruple Attack in server entry order', () => {
	const active = (code: string) => effectiveActiveAbilityIds(parseAbilities(code));
	expect([...active('6,0^7,1')].sort((a, b) => a - b)).toEqual([6, 7]);
	expect([...active('7,1^6,0')]).toEqual([7]);
	expect([...active('6,-1^7,0')].sort((a, b) => a - b)).toEqual([6]);
	expect([...active('7,-1')]).toEqual([7]);
	expect([...active('6,0^7,-1')]).toEqual([7]);
	for (const level of ['1.5', '+1', '1e3', '2147483648']) {
		expect(effectiveActiveAbilityIds([{ id: 7, level, params: [] }])).toEqual(new Set());
	}
});
