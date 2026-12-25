import type { RuleType, RuntimeRules } from './api-types';
import { utf8Bytes } from './columns';

export type RuleFilters = { search: string; different: boolean };

export function ruleFilters(query: Record<string, string>): RuleFilters {
	return { search: (query.search ?? '').slice(0, 200), different: query.different === '1' };
}

export function ruleNames(rules: RuntimeRules, filters: RuleFilters, editing = '') {
	const term = filters.search.trim().toLowerCase();
	const stringNames = Object.entries(rules.types ?? {}).filter(([, type]) => type === 'string').map(([name]) => name);
	return [...new Set([...Object.keys(rules.values), ...stringNames])].filter(name => {
		// A same-page link can change the search while a draft is open.
		if (name === editing) return true;
		if (filters.different && (rules.stored[name] === undefined || rules.stored[name] === rules.values[name])) return false;
		return name.toLowerCase().includes(term) || (rules.notes?.[name] ?? '').toLowerCase().includes(term);
	}).sort();
}

export function editableType(rules: RuntimeRules, name: string) {
	const type = rules.types?.[name];
	return type === 'bool' || type === 'int' || type === 'real' || type === 'string' ? type : undefined;
}

export function ruleProblem(type: RuleType, value: string) {
	if (type === 'string') {
		if (utf8Bytes(value) > 65535) return 'Use at most 65,535 UTF-8 bytes.';
		return /[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]/.test(value) ? 'Remove unsupported control characters.' : '';
	}
	if (utf8Bytes(value) > 48) return 'Use at most 48 UTF-8 bytes.';
	if (type === 'bool') return value === 'true' || value === 'false' ? '' : 'Choose true or false.';
	if (type === 'int') {
		return /^-?\d+$/.test(value) && Number(value) >= -2147483648 && Number(value) <= 2147483647
			? '' : 'Enter a signed 32-bit integer.';
	}
	if (!/^-?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$/.test(value) || !Number.isFinite(Math.fround(Number(value))))
		return 'Enter a finite floating-point number.';
	if (Math.fround(Number(value)) === 0 && /[1-9]/.test(value.split(/[eE]/)[0]))
		return 'This number is too small for single precision.';
	return '';
}

export function ruleChange(rules: RuntimeRules, name: string, value: string, reason: string) {
	const type = editableType(rules, name);
	if (!type || (type !== 'string' && !Object.hasOwn(rules.values, name))) throw new Error('This rule cannot be edited.');
	const problem = ruleProblem(type, value);
	if (problem) throw new Error(problem);
	return { id: rules.id, name, before: rules.stored[name] ?? null, value, reason: reason.trim() };
}
