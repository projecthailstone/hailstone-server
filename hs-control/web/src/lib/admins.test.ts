import { describe, expect, it } from 'vitest';
import type { Account, Role } from './api-types';
import { accountOffer, assignable, canManage, nameProblem } from './admins';

const account = (id: number, role: Role): Account => ({
	id,
	name: `a${id}`,
	role,
	grants: [],
	disabled: false,
	must_change_password: false,
	totp_enrolled: true,
	locked_until: null,
	created_at: null,
	created_by: '',
	last_login_at: null,
});

describe('admins.ts (the Admins page)', () => {
	it('follows the role table: owner manages all, admin the three lower roles', () => {
		expect(assignable('owner')).toEqual(['owner', 'admin', 'gm', 'content_developer', 'read_only']);
		expect(assignable('admin')).toEqual(['gm', 'content_developer', 'read_only']);
		expect(assignable('gm')).toEqual([]);
		expect(canManage('admin', 'admin')).toBe(false);
		expect(canManage('admin', 'owner')).toBe(false);
		expect(canManage('content_developer', 'read_only')).toBe(false);
	});

	it('offers what the server will accept for each account', () => {
		const owner = { id: 1, role: 'owner' as Role };
		const admin = { id: 2, role: 'admin' as Role };
		expect(accountOffer(owner, account(5, 'admin'))).toMatchObject({ manage: true, disable: true });
		expect(accountOffer(owner, account(5, 'admin')).roles[0]).toBe('admin');
		expect(accountOffer(admin, account(5, 'admin'))).toMatchObject({ manage: false, why: 'a admin cannot manage a admin account' });
		expect(accountOffer(admin, account(6, 'gm')).roles).toEqual(['gm', 'content_developer', 'read_only']);
		// never your own role or account state
		expect(accountOffer(owner, account(1, 'owner'))).toMatchObject({ manage: false, disable: false });
	});

	it('checks a new account name', () => {
		expect(nameProblem('dev.one-2_x')).toBe('');
		expect(nameProblem('')).not.toBe('');
		expect(nameProblem('has space')).not.toBe('');
		expect(nameProblem('x'.repeat(65))).not.toBe('');
	});
});
