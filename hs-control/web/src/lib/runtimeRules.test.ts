import { expect, it } from 'vitest';
import { editableType, ruleChange, ruleFilters, ruleNames, ruleProblem } from './runtimeRules';
import { href, parseHash } from './router';
import type { RuntimeRules } from './api-types';

const rules: RuntimeRules = { id: 2, name: 'Demo', values: { enabled: 'true', count: '1', other: 'hidden' },
	stored: { count: '9' }, types: { enabled: 'bool', count: 'int' } };

it('searches names and compiled notes literally without exposing unrelated stored keys or values', () => {
	const data = { ...rules, notes: { count: 'Maximum [NPC] count', extra: 'NPC' }, stored: { ...rules.stored, extra: '1' } };
	expect(ruleNames(data, ruleFilters({search: '  [npc]  '}))).toEqual(['count']);
	expect(ruleNames(data, ruleFilters({search: 'NPC'}))).toEqual(['count']);
	expect(ruleNames(rules, ruleFilters({search: 'ABLE'}))).toEqual(['enabled']);
	expect(ruleNames(rules, ruleFilters({search: 'hidden'}))).toEqual([]);
	expect(ruleNames(rules, ruleFilters({}))).toEqual(['count', 'enabled', 'other']);
});

it('restores rule links and intersects text search with stored differences', () => {
	const data = { ...rules, stored: { count: '01', enabled: 'true' }, notes: { count: 'Rate + %', enabled: 'Rate + %' } };
	const link = href('/rules', { search: 'Rate + %', different: '1' });
	const filters = ruleFilters(parseHash(link).query);
	expect(filters).toEqual({ search: 'Rate + %', different: true });
	expect(ruleNames(data, filters)).toEqual(['count']);
	expect(ruleNames(data, ruleFilters({different: '1'}))).toEqual(['count']);
	expect(ruleNames(data, filters, 'enabled')).toEqual(['count', 'enabled']);
	expect(ruleNames(data, filters, 'missing')).toEqual(['count']);
	expect(ruleFilters({search: 'x'.repeat(300), different: 'other'})).toEqual({search: 'x'.repeat(200), different: false});
});

it('validates booleans, signed integers and finite single-precision reals', () => {
	for (const value of ['true', 'false']) expect(ruleProblem('bool', value)).toBe('');
	expect(ruleProblem('bool', '1')).toBeTruthy();
	for (const value of ['2147483647', '-2147483648']) expect(ruleProblem('int', value)).toBe('');
	for (const value of ['2147483648', '-2147483649', '1.5', '1e5']) expect(ruleProblem('int', value)).toBeTruthy();
	for (const value of ['-5.5', '0', '1e-3']) expect(ruleProblem('real', value)).toBe('');
	for (const value of ['1e50', '1e-50', '0'.repeat(49), 'NaN', 'Infinity', '0xa', '']) expect(ruleProblem('real', value)).toBeTruthy();
});

it('edits compiled string rules within the database TEXT and control-character bounds', () => {
	const stringRules: RuntimeRules = {
		id: 1, name: 'default', values: {}, stored: {}, types: { 'World:MOTD': 'string' },
	};
	expect(editableType(stringRules, 'World:MOTD')).toBe('string');
	expect(ruleNames(stringRules, ruleFilters({}))).toEqual(['World:MOTD']);
	expect(ruleProblem('string', 'Welcome\ntraveler')).toBe('');
	expect(ruleProblem('string', 'x'.repeat(65535))).toBe('');
	expect(ruleProblem('string', 'x'.repeat(65536))).toBeTruthy();
	expect(ruleProblem('string', 'bad\0value')).toBeTruthy();
	expect(ruleChange(stringRules, 'World:MOTD', 'Welcome|traveler', 'operator update'))
		.toEqual({ id: 1, name: 'World:MOTD', before: null, value: 'Welcome|traveler', reason: 'operator update' });
});

it('uses the stored override baseline and excludes unknown or untyped rules', () => {
	expect(ruleChange(rules, 'count', '12', ' update ')).toEqual({ id: 2, name: 'count', value: '12', before: '9', reason: 'update' });
	expect(ruleChange(rules, 'enabled', 'false', 'toggle').before).toBeNull();
	expect(editableType({ ...rules, types: undefined }, 'count')).toBeUndefined();
	expect(() => ruleChange(rules, 'other', 'anything', 'edit')).toThrow();
	expect(() => ruleChange(rules, 'missing', '1', 'edit')).toThrow();
});
