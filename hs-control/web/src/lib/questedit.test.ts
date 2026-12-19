import { describe, expect, it } from 'vitest';
import { dataScript, deletedSinceDrafted, draftRowOf, historyPath, loadDocument, questDeletePut, questPut, questRebasePut, questSavePut } from './questedit';
import { parseQuest } from './questdoc';
import type { ChangeSet } from './api-types';
import tillin from './fixtures/quests/tillin.json?raw';
import looseIn from './fixtures/quests/loose.in.json?raw';
import loose from './fixtures/quests/loose.json?raw';

describe('quest change set rows (hs_quest, Q9 document descriptor)', () => {
	const hash = 'ab'.repeat(32);

	it('puts the canonical document, an update on its base or an insert', () => {
		const q = parseQuest(looseIn);
		expect(questPut(q, hash, true)).toEqual({ table: 'hs_quest', key: { name: 'test/M9_Loose' }, op: 'update', base_hash: hash, row: { document: loose } });
		expect(questPut(q, hash, false)).toMatchObject({ op: 'insert', base_hash: null });
		expect(questRebasePut(q, hash)).toMatchObject({ op: 'update', base_hash: hash, rebase: true });
		expect(questDeletePut('a/b', hash)).toEqual({ table: 'hs_quest', key: { name: 'a/b' }, op: 'delete', base_hash: hash });
	});

	it('saves after "Take theirs" over a drafted row as a rebase onto theirs', () => {
		const q = parseQuest(looseIn);
		const theirs = 'cd'.repeat(32);
		// a plain put on a drafted update keeps the drafted base server-side (cc::ChooseBase): it must rebase
		expect(questSavePut(q, { baseHash: theirs, exists: true, draftOp: 'update', rebase: true })).toMatchObject({ op: 'update', base_hash: theirs, rebase: true });
		expect(questSavePut(q, { baseHash: theirs, exists: true, draftOp: 'delete', rebase: true })).toMatchObject({ op: 'update', rebase: true });
		// a drafted insert that someone else created meanwhile: rebased as an update of their row
		expect(questSavePut(q, { baseHash: theirs, exists: true, draftOp: 'insert', rebase: true })).toMatchObject({ op: 'update', base_hash: theirs, rebase: true });
		// no drafted row (a new draft takes it): a plain update on theirs
		const plain = questSavePut(q, { baseHash: theirs, exists: true, draftOp: null, rebase: true });
		expect(plain).toMatchObject({ op: 'update', base_hash: theirs });
		expect(plain).not.toHaveProperty('rebase');
		// an ordinary save
		const ordinary = questSavePut(q, { baseHash: hash, exists: true, draftOp: 'update', rebase: false });
		expect(ordinary).toMatchObject({ op: 'update', base_hash: hash });
		expect(ordinary).not.toHaveProperty('rebase');
		expect(questSavePut(q, { baseHash: null, exists: false, draftOp: null, rebase: false })).toMatchObject({ op: 'insert', base_hash: null });
		expect(questSavePut(q, { baseHash: null, exists: false, draftOp: 'insert', rebase: false })).toMatchObject({ op: 'insert' });
	});

	it('refuses to re-create a quest deleted after it was drafted (no quiet insert)', () => {
		const q = parseQuest(looseIn);
		expect(deletedSinceDrafted({ exists: false, draftOp: 'update' })).toBe(true);
		expect(deletedSinceDrafted({ exists: false, draftOp: 'delete' })).toBe(true);
		expect(deletedSinceDrafted({ exists: false, draftOp: 'insert' })).toBe(false);
		expect(deletedSinceDrafted({ exists: false, draftOp: null })).toBe(false);
		expect(deletedSinceDrafted({ exists: true, draftOp: 'update' })).toBe(false);
		expect(questSavePut(q, { baseHash: hash, exists: false, draftOp: 'update', rebase: false })).toBeNull();
		expect(questSavePut(q, { baseHash: hash, exists: false, draftOp: 'update', rebase: true })).toBeNull();
	});

	it('reads a row\'s document, and says when a draft is broken', () => {
		expect(loadDocument({ document: tillin }).doc?.name).toBe('qeynos/Captain_Tillin');
		const b = loadDocument({ document: '{"broken":"rule 2 has no event","name":"a/b"}' });
		expect(b.doc).toBeNull();
		expect(b.broken).toContain('rule 2 has no event');
		expect(loadDocument({ document: '{"format": 9, "name": "x"}' }).broken).toContain('not a known format');
		expect(loadDocument(null).broken).not.toBe('');
	});

	it('finds the quest\'s row in a change set', () => {
		const set = { rows: [{ table: 'quest_scripts', key: { path: 'a/b.lua' } }, { table: 'hs_quest', key: { name: 'a/b' }, op: 'update' }] } as unknown as ChangeSet;
		expect(draftRowOf(set, 'a/b')?.op).toBe('update');
		expect(draftRowOf(set, 'a/c')).toBeNull();
		expect(draftRowOf(null, 'a/b')).toBeNull();
	});

	it('writes the one-line script and the history path', () => {
		expect(dataScript('qeynos2/Aenia')).toBe('-- say and trade are quest data qeynos2/Aenia (quest_data/qeynos2/Aenia.json)\nquest.data("qeynos2/Aenia")\n');
		expect(historyPath('a/b')).toBe('quest_data/a/b.json');
	});
});
