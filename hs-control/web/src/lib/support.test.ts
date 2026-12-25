import { expect, it } from 'vitest';
import { actions, ageLabel, canTriage, supportChange, type Action } from './support';
import type { PetitionDetail } from './api-types';

const row: PetitionDetail = { dib: '10', petid: '87', charname: 'Finch', senttime: '10', zone: '7', urgency: '0',
	ischeckedout: '0', checkouts: '1', revision: '3', owner: 'staff', state: 'open', category: 'item',
	petitiontext: 'Missing item', gmtext: 'Reviewing' };

it('marks aging and overdue petitions at the full minute thresholds', () => {
	expect(ageLabel('10', 1809)).toBe('29 min');
	expect(ageLabel('10', 1810)).toContain('Aging');
	expect(ageLabel('10', 7209)).toContain('Aging');
	expect(ageLabel('10', 7210)).toContain('Overdue');
	expect(ageLabel('0', 7210)).toBe('Unknown');
});

it('checks ownership and in-game checkout for every action', () => {
	for (const action of Object.keys(actions) as Action[]) {
		expect(canTriage({ ...row, owner: '' }, 'staff', action, 'quest')).toBe(action === 'claim');
		expect(canTriage(row, 'other', action, 'quest')).toBe(action === 'takeover');
		expect(canTriage({ ...row, ischeckedout: '1' }, 'staff', action, 'quest')).toBe(false);
		expect(canTriage(row, 'staff', action, 'quest')).toBe(!['claim', 'reopen', 'assign', 'takeover'].includes(action));
	}
	expect(canTriage({ ...row, state: 'waiting' }, 'staff', 'wait', '')).toBe(false);
	expect(canTriage({ ...row, state: 'escalated' }, 'staff', 'escalate', '')).toBe(false);
});

it('preserves the entire baseline, requires a reason and only changes a category explicitly', () => {
	expect(supportChange(row, 'staff', 'note', ' check ', 'quest')).toEqual({ before: row, action: 'note', reason: 'check' });
	expect(supportChange(row, 'staff', 'category', 'check', 'quest').category).toBe('quest');
	for (const reason of [' ', 'é'.repeat(101), 'line\nbreak']) expect(() => supportChange(row, 'staff', 'note', reason, '')).toThrow();
	for (const category of ['item', 'unknown', '']) expect(() => supportChange(row, 'staff', 'category', 'check', category)).toThrow();
});

it('assigns only unowned or self-owned petitions, and keeps takeover payloads separate', () => {
	const target = { id: '25', name: 'other' };
	for (const before of [row, { ...row, owner: '' }]) {
		expect(supportChange(before, 'staff', 'assign', ' hand off ', 'quest', target))
			.toEqual({ before, action: 'assign', reason: 'hand off', assignee: '25' });
		expect(() => supportChange(before, 'staff', 'takeover', 'urgent', '', target)).toThrow();
	}
	expect(supportChange(row, 'other', 'takeover', 'urgent', '', target))
		.toEqual({ before: row, action: 'takeover', reason: 'urgent' });
	expect(() => supportChange(row, 'other', 'takeover', '', '', target)).toThrow();
	expect(() => supportChange(row, 'other', 'assign', 'handoff', '', target)).toThrow();
	expect(() => supportChange(row, 'staff', 'assign', 'handoff', '')).toThrow();
	expect(canTriage(row, 'staff', 'assign', '', { id: '1', name: 'staff' })).toBe(false);
	for (const action of ['takeover', 'assign'] as const) {
		const actor = action === 'takeover' ? 'other' : 'staff';
		expect(canTriage({ ...row, ischeckedout: '1' }, actor, action, '', target)).toBe(false);
	}
});
