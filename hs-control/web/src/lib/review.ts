// The review rule as the change set page sees it (owner's answer 33): content developers submit, an admin or owner
// approves and publishes, and admins and owners may publish their own change sets directly. `decide` is a copy of
// hs-control's rule (Decide in common/content_changes.cpp), which still decides every request: the page only uses it
// to offer the buttons that will work, and to say why the others are missing.
import type { ChangeSetState } from './api-types';

export type Action = 'edit' | 'submit' | 'approve' | 'reject' | 'publish' | 'abandon' | 'revert';

export interface Who {
	id: number;
	edit: boolean; // changes.edit
	submit: boolean; // changes.submit
	publish: boolean; // changes.publish: their own change sets go live directly
	approve: boolean; // changes.approve
	quests_edit: boolean; // quests.edit
}

export interface SetInfo {
	state: ChangeSetState;
	created_by: number;
	scripts: boolean; // holds quest_scripts rows
}

export interface Decision {
	allowed: boolean;
	status?: 403 | 409;
	message: string;
	next?: ChangeSetState;
	review?: boolean; // a publish that is a submit for review
}

export function whoFrom(me: { id: number; permissions: readonly string[] } | null | undefined): Who {
	const p = new Set(me?.permissions ?? []);
	return {
		id: me?.id ?? 0,
		edit: p.has('changes.edit'),
		submit: p.has('changes.submit'),
		publish: p.has('changes.publish'),
		approve: p.has('changes.approve'),
		quests_edit: p.has('quests.edit'),
	};
}

const SCRIPTS_NEED = 'it holds quest scripts: quests.edit (owner and admin until the step 5 Lua sandbox)';

export function decide(a: Action, set: SetInfo, who: Who): Decision {
	const deny = (message: string): Decision => ({ allowed: false, status: 403, message });
	const conflict = (message: string): Decision => ({ allowed: false, status: 409, message });
	const allow = (next: ChangeSetState, review = false): Decision => ({ allowed: true, message: '', next, review });
	const author = who.id !== 0 && who.id === set.created_by;
	const editable = set.state === 'draft' || set.state === 'failed' || set.state === 'rejected';
	const state = set.state;

	switch (a) {
		case 'edit':
			if (!who.edit) return deny('editing change sets needs changes.edit');
			if (set.scripts && !who.quests_edit) return deny(`editing it needs ${SCRIPTS_NEED}`);
			if (!author && !who.approve) return deny('only its author or an approver edits a change set');
			if (!editable) return conflict(`a ${state} change set cannot be edited`);
			return allow('draft');
		case 'submit':
			if (!who.submit) return deny('submitting needs changes.submit');
			if (!author) return deny('only its author submits a change set');
			if (!editable) return conflict(`a ${state} change set cannot be submitted`);
			return allow('submitted');
		case 'approve':
			if (!who.approve) return deny('approving needs changes.approve (admin or owner)');
			if (set.scripts && !who.quests_edit) return deny(`approving it needs ${SCRIPTS_NEED}`);
			if (author) return deny('a change set is approved by someone other than its author (publish your own directly)');
			if (state !== 'submitted') return conflict(`only a submitted change set can be approved (this one is ${state})`);
			return allow('approved');
		case 'reject':
			if (!who.approve) return deny('rejecting needs changes.approve (admin or owner)');
			if (author) return deny('a change set is rejected by someone other than its author (abandon your own)');
			if (state !== 'submitted' && state !== 'approved')
				return conflict(`only a submitted or approved change set can be rejected (this one is ${state})`);
			return allow('rejected');
		case 'publish':
			if (state === 'approved') {
				if (!who.approve) return deny('publishing an approved change set needs changes.approve (admin or owner)');
				if (set.scripts && !who.quests_edit) return deny(`publishing it needs ${SCRIPTS_NEED}`);
				return allow('published');
			}
			if (state === 'submitted') return conflict('the change set waits for review: an admin or owner approves it first');
			if (!editable) return conflict(`a ${state} change set cannot be published`);
			if (!author) return deny('only its author publishes a draft; others review it once it is submitted');
			if (set.scripts && !who.quests_edit) return deny(`publishing it needs ${SCRIPTS_NEED}`);
			if (who.publish) return allow('published');
			if (who.submit) return allow('submitted', true);
			return deny('publishing needs changes.publish or changes.submit');
		case 'abandon':
			if (!who.edit) return deny('abandoning needs changes.edit');
			if (!author && !who.approve) return deny('only its author or an approver abandons a change set');
			if (state === 'published' || state === 'abandoned') return conflict(`a ${state} change set cannot be abandoned`);
			return allow('abandoned');
		case 'revert':
			if (!who.edit) return deny('a revert is a new draft: it needs changes.edit');
			if (set.scripts && !who.quests_edit) return deny(`reverting it needs ${SCRIPTS_NEED}`);
			if (state !== 'published') return conflict(`only a published change set can be reverted (this one is ${state})`);
			return allow('draft');
	}
}

export type ButtonId =
	| 'validate'
	| 'publish'
	| 'submit-review' // a publish that the server turns into a submit (content developers)
	| 'submit' // an explicit submit by someone who could publish directly
	| 'approve-publish'
	| 'approve'
	| 'publish-approved'
	| 'reject'
	| 'abandon'
	| 'revert';

export interface Offer {
	id: ButtonId;
	label: string;
	kind?: 'primary' | 'danger';
}

/** The buttons the change set page offers this caller, in order; and a line saying what it waits for, if anything. */
export function offers(set: SetInfo, who: Who): { buttons: Offer[]; waiting: string } {
	const out: Offer[] = [];
	const can = (a: Action) => decide(a, set, who);
	if (who.edit && set.state !== 'published' && set.state !== 'abandoned') out.push({ id: 'validate', label: 'Validate' });
	if (set.state === 'approved') {
		if (can('publish').allowed) out.push({ id: 'publish-approved', label: 'Publish', kind: 'primary' });
	} else {
		const p = can('publish');
		if (p.allowed) out.push(p.review ? { id: 'submit-review', label: 'Submit for review', kind: 'primary' } : { id: 'publish', label: 'Publish', kind: 'primary' });
		if (p.allowed && !p.review && can('submit').allowed) out.push({ id: 'submit', label: 'Submit for review' });
	}
	if (can('approve').allowed) {
		out.push({ id: 'approve-publish', label: 'Approve and publish', kind: 'primary' });
		out.push({ id: 'approve', label: 'Approve' });
	}
	if (can('reject').allowed) out.push({ id: 'reject', label: 'Reject', kind: 'danger' });
	if (can('abandon').allowed) out.push({ id: 'abandon', label: 'Abandon', kind: 'danger' });
	if (can('revert').allowed) out.push({ id: 'revert', label: 'Revert (a new draft)' });

	let waiting = '';
	const author = who.id !== 0 && who.id === set.created_by;
	if (set.state === 'submitted') {
		waiting = author || !who.approve ? 'Waiting for an admin or owner other than its author to review it.' : '';
		if (who.approve && set.scripts && !who.quests_edit) waiting = 'It holds scripts: only an owner or admin (quests.edit) reviews it.';
	} else if (set.state === 'approved' && !who.approve) {
		waiting = 'Approved: an admin or owner publishes it.';
	}
	return { buttons: out, waiting };
}
