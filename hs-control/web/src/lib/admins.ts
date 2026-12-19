// The Admins page's rules (management.md "Roles", admins.manage): an owner manages every account, an admin manages
// gm, content_developer and read_only accounts. A copy of hs-control's CanManage / CanAssign (auth/roles.cpp),
// which still decides; the page only offers what will work. Nobody changes their own role or disables themselves,
// and the last enabled owner cannot be demoted or disabled (the server answers 409).
import type { Account, Role } from './api-types';

export const ROLES: Role[] = ['owner', 'admin', 'gm', 'content_developer', 'read_only'];

export function canManage(actor: Role, target: Role): boolean {
	if (actor === 'owner') return true;
	if (actor === 'admin') return target === 'gm' || target === 'content_developer' || target === 'read_only';
	return false;
}

/** The roles `actor` may give. */
export function assignable(actor: Role): Role[] {
	return ROLES.filter((r) => canManage(actor, r));
}

export interface AccountOffer {
	manage: boolean; // reset, disable, role
	roles: Role[]; // the role select's choices (the account's own role first)
	disable: boolean;
	why: string; // why not, when it cannot be managed
}

export function accountOffer(actor: { id: number; role: Role }, a: Account): AccountOffer {
	const self = actor.id === a.id;
	if (!canManage(actor.role, a.role)) return { manage: false, roles: [a.role], disable: false, why: `a ${actor.role} cannot manage a ${a.role} account` };
	if (self) return { manage: false, roles: [a.role], disable: false, why: 'your own account: change your password and TOTP on Account' };
	const roles = [a.role, ...assignable(actor.role).filter((r) => r !== a.role)];
	return { manage: true, roles, disable: true, why: '' };
}

/** A new account name as the server checks it (auth::ValidName). */
export function nameProblem(name: string): string {
	return /^[A-Za-z0-9_.-]{1,64}$/.test(name) ? '' : 'a name is 1 to 64 of A-Z a-z 0-9 _ . -';
}
