// The quest data editors' change set rows (management.md slice M9; quest-data.md section 9): one quest is one
// hs_quest row, keyed by name, holding the canonical document ({"document": "..."}), based on the base_hash it was
// read with. A put on a stale base is refused (409) by the server; the editor then offers theirs or a rebase.
import type { ChangeSet, ChangeSetRow, PutRow, RowValues } from './api-types';
import { canonical, parseQuest, type QuestDoc } from './questdoc';

export const QUEST_TABLE = 'hs_quest';

/** The put of a quest's document into a change set: an insert for a new quest, else an update on `baseHash`. */
export function questPut(doc: QuestDoc, baseHash: string | null, exists: boolean): PutRow {
	return {
		table: QUEST_TABLE,
		key: { name: doc.name },
		op: exists ? 'update' : 'insert',
		base_hash: exists ? baseHash : null,
		row: { document: canonical(doc) },
	};
}

/** Taking theirs, reapplying mine: the same document, moved onto the quest as it is now (`rebase`). */
export function questRebasePut(doc: QuestDoc, theirHash: string): PutRow {
	return { ...questPut(doc, theirHash, true), rebase: true };
}

/** What the editor knows when it saves: the base it holds, whether the quest is stored now, this quest's row in the
 * header's draft (its op, if any), and whether the form holds "theirs" taken over a drafted row (`rebase`). */
export interface SaveState {
	baseHash: string | null;
	exists: boolean;
	draftOp: string | null;
	rebase: boolean;
}

/** The quest was deleted (published) after the draft's update or delete of it was made: saving must not quietly
 * re-create it as an insert (the Q9 stale-copy refusal); the editor shows the conflict instead. */
export function deletedSinceDrafted(s: Pick<SaveState, 'exists' | 'draftOp'>): boolean {
	return !s.exists && (s.draftOp === 'update' || s.draftOp === 'delete');
}

/**
 * The put a save sends, or null when the quest was deleted since it was drafted (deletedSinceDrafted).
 * After "Take theirs" over a drafted row, the save is a rebase onto theirs: a plain put keeps the row's drafted base
 * (cc::ChooseBase), so the change set would still conflict at publish.
 */
export function questSavePut(doc: QuestDoc, s: SaveState): PutRow | null {
	if (deletedSinceDrafted(s)) return null;
	if (s.rebase && s.draftOp && s.exists && s.baseHash) return questRebasePut(doc, s.baseHash);
	return questPut(doc, s.baseHash, s.exists);
}

export function questDeletePut(name: string, baseHash: string | null): PutRow {
	return { table: QUEST_TABLE, key: { name }, op: 'delete', base_hash: baseHash };
}

/** The change set's row for this quest, if it holds one. */
export function draftRowOf(set: ChangeSet | null, name: string): ChangeSetRow | null {
	return set?.rows?.find((r) => r.table === QUEST_TABLE && r.key.name === name) ?? null;
}

export interface Loaded {
	doc: QuestDoc | null;
	text: string; // the document as stored (canonical)
	broken: string; // a broken draft's reason, or a document this page cannot read
}

/** A row's document (GET content/hs_quest/row, or a change set row's after) as the form model. */
export function loadDocument(row: RowValues | null | undefined): Loaded {
	const text = row?.document ?? '';
	if (!text) return { doc: null, text, broken: 'the row has no document' };
	try {
		const raw = JSON.parse(text) as { broken?: unknown };
		if (raw && typeof raw === 'object' && typeof raw.broken === 'string')
			return { doc: null, text, broken: `the draft is broken: ${raw.broken}. Replace it (edit the JSON) or delete it.` };
		return { doc: parseQuest(text), text, broken: '' };
	} catch (e) {
		return { doc: null, text, broken: (e as Error).message };
	}
}

/** The one-line script of a data-only quest (quest-data.md 3.8): it attaches by its own path and names the data. */
export function dataScript(name: string): string {
	return `-- say and trade are quest data ${name} (quest_data/${name}.json)\nquest.data("${name}")\n`;
}

/** The script path a new data-only quest gets by default: its name plus .lua. */
export function defaultScriptPath(name: string): string {
	return `${name}.lua`;
}

/** The git path of a quest's document in the quests repository (its history). */
export function historyPath(name: string): string {
	return `quest_data/${name}.json`;
}
