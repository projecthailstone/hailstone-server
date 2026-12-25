import { describe, expect, it } from 'vitest';
import { isTextEntryTarget, searchNav, type NavEntry } from './navSearch';

const entries: NavEntry[] = [
	{ path: '/status', label: 'Status' },
	{ path: '/reports/annual', label: 'Annual Report' },
	{ path: '/client-files', label: 'Client Files' },
	{ path: '/logs', label: 'Logs' },
];

describe('searchNav', () => {
	it('returns a copy of all permission-filtered entries for an empty query', () => {
		const result = searchNav(entries, '');
		expect(result).toEqual(entries);
		expect(result).not.toBe(entries);
	});

	it('returns all entries for a whitespace-only query', () => {
		expect(searchNav(entries, '   ')).toEqual(entries);
	});

	it('matches labels and paths without case sensitivity', () => {
		expect(searchNav(entries, 'annual')).toEqual([entries[1]]);
		expect(searchNav(entries, 'CLIENT-FILES')).toEqual([entries[2]]);
	});

	it('trims the query and preserves entry order', () => {
		expect(searchNav(entries, '  l  ')).toEqual([entries[1], entries[2], entries[3]]);
	});

	it('returns no entries when there is no match', () => {
		expect(searchNav(entries, 'not-here')).toEqual([]);
	});
});

describe('isTextEntryTarget', () => {
	const target = (attributes: Record<string, string | boolean | undefined>) => ({
		tagName: attributes.tagName,
		isContentEditable: attributes.isContentEditable,
		getAttribute: (name: string) => {
			const value = attributes[name];
			return typeof value === 'string' ? value : null;
		},
	}) as unknown as EventTarget;

	it('returns false without an element target', () => {
		expect(isTextEntryTarget(null)).toBe(false);
		expect(isTextEntryTarget({} as EventTarget)).toBe(false);
	});

	it.each(['INPUT', 'TEXTAREA', 'SELECT'])('recognizes %s controls', (tagName) => {
		expect(isTextEntryTarget(target({ tagName }))).toBe(true);
	});

	it('recognizes inherited and declared contenteditable targets', () => {
		expect(isTextEntryTarget(target({ tagName: 'DIV', isContentEditable: true }))).toBe(true);
		expect(isTextEntryTarget(target({ tagName: 'DIV', contenteditable: 'plaintext-only' }))).toBe(true);
	});

	it.each(['textbox', 'searchbox', 'combobox'])('recognizes role=%s and ignores ordinary elements', (role) => {
		expect(isTextEntryTarget(target({ tagName: 'DIV', role }))).toBe(true);
	});

	it('ignores ordinary elements', () => {
		expect(isTextEntryTarget(target({ tagName: 'DIV' }))).toBe(false);
	});
});
