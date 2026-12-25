// The current draft (management.md, "The GUI's Content pages": editing adds the row to the current draft, and a
// selector in the header shows the open change sets). The choice is per tab, in sessionStorage beside the session.
import type { Api } from './api';
import type { ChangeSet, PutRow, PutRowAnswer } from './api-types';
import { decide, type Who } from './review';

export const DRAFT_KEY = 'hs-control.draft';

// The controller allows 20 requests per second per session. Leave room for
// status and session traffic while a multi-row preview or draft is in flight.
export function paceBatch(index: number): Promise<void> {
	return index > 0 && index % 4 === 0
		? new Promise(resolve => setTimeout(resolve, 300))
		: Promise.resolve();
}

/** The change sets this caller can add rows to: drafts, rejected and failed ones it may edit. */
export function openDrafts(items: ChangeSet[], who: Who): ChangeSet[] {
	return items.filter(
		(c) =>
			(c.state === 'draft' || c.state === 'rejected' || c.state === 'failed') &&
			decide('edit', { state: c.state, created_by: c.created_by_id, scripts: !!c.rows?.some((r) => r.table === 'quest_scripts') }, who).allowed,
	);
}

/**
 * Whether the header's selector reloads its list for the current draft: once the list has loaded, the current draft
 * is not in it (a draft a page just made), and no load was started for that draft yet (`askedFor`). Once per draft,
 * so a failing or unhelpful load does not start another one in a loop.
 */
export function reloadForDraft(loaded: boolean, draft: number | null, drafts: Pick<ChangeSet, 'id'>[], askedFor: number | null): boolean {
	return loaded && !!draft && draft !== askedFor && !drafts.some((d) => d.id === draft);
}

export function readDraft(storage: Storage | undefined = globalThis.sessionStorage): number | null {
	const v = storage?.getItem(DRAFT_KEY);
	const n = v ? Number(v) : NaN;
	return Number.isInteger(n) && n > 0 ? n : null;
}

export function writeDraft(id: number | null, storage: Storage | undefined = globalThis.sessionStorage): void {
	if (!storage) return;
	if (id) storage.setItem(DRAFT_KEY, String(id));
	else storage.removeItem(DRAFT_KEY);
}

/**
 * Puts one row into the current draft, or into a new change set titled `title` when there is none (the new one
 * becomes the current draft through `onNew`). Returns the change set's id and the put's answer (its warnings).
 */
export async function putIntoDraft(
	api: Api,
	current: number | null,
	put: PutRow,
	title: string,
	onNew: (id: number) => void,
): Promise<{ id: number; answer: PutRowAnswer; created: boolean }> {
	let id = current;
	let created = false;
	if (!id) {
		id = (await api.createChangeset(title, 'edited in the GUI')).id;
		created = true;
		onNew(id);
	}
	const answer = await api.putRow(id, put);
	return { id, answer, created };
}
