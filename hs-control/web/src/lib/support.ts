import type { Petition, PetitionDetail, SupportStaff } from './api-types';
import { validReason } from './definitions';

export const categories = ['item', 'corpse', 'location', 'quest', 'conduct', 'bug', 'account', 'other'];
export const actions = {
	assign: 'Assign', takeover: 'Take over',
	claim: 'Claim', release: 'Release', wait: 'Wait', escalate: 'Escalate', reopen: 'Reopen', note: 'Add note', category: 'Set category',
};
export type Action = keyof typeof actions;

export function ageLabel(sent: string, now: number) {
	const elapsed = now - Number(sent);
	if (!(Number(sent) > 0) || !Number.isFinite(elapsed) || elapsed < 0) return 'Unknown';
	const minutes = Math.floor(elapsed / 60);
	const duration = minutes < 60 ? minutes + ' min' : Math.floor(minutes / 60) + ' h ' + (minutes % 60) + ' min';
	return (minutes >= 120 ? 'Overdue · ' : minutes >= 30 ? 'Aging · ' : '') + duration;
}

export function canTriage(row: Petition, actor: string, action: Action, category: string, assignee?: SupportStaff) {
	if (!actor || row.ischeckedout !== '0') return false;
	if (action === 'claim') return row.owner === '';
	if (action === 'takeover') return !!row.owner && row.owner !== actor;
	if (action === 'assign') return (!row.owner || row.owner === actor) && !!assignee?.id && assignee.name !== row.owner;
	if (row.owner !== actor) return false;
	switch (action) {
		case 'release':
		case 'note': return true;
		case 'wait': return row.state !== 'waiting';
		case 'escalate': return row.state !== 'escalated';
		case 'reopen': return row.state !== 'open';
		case 'category': return categories.includes(category) && row.category !== category;
	}
}

export function supportChange(before: PetitionDetail, actor: string, action: Action, reason: string, category: string, assignee?: SupportStaff) {
	if (!canTriage(before, actor, action, category, assignee) || !validReason(reason)) throw new Error('Review the selected petition and reason.');
	return {
		before, action, reason: reason.trim(),
		...(action === 'category' ? { category } : {}),
		...(action === 'assign' ? { assignee: assignee!.id } : {}),
	};
}
