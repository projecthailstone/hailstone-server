// Test doubles shared by the unit tests (not bundled: only *.test.ts import it).
import type { ColumnDesc, TableDesc } from './api-types';

/** A Storage in memory that records which keys were written. */
export class MemoryStorage implements Storage {
	private m = new Map<string, string>();
	writes: string[] = [];
	get length() {
		return this.m.size;
	}
	clear() {
		this.m.clear();
	}
	getItem(k: string) {
		return this.m.has(k) ? this.m.get(k)! : null;
	}
	key(i: number) {
		return [...this.m.keys()][i] ?? null;
	}
	removeItem(k: string) {
		this.m.delete(k);
	}
	setItem(k: string, v: string) {
		this.writes.push(k);
		this.m.set(k, String(v));
	}
}

export interface Call {
	url: string;
	init: RequestInit;
}

/** A fetch that answers from a list and records the calls. */
export function fakeFetch(answers: { status: number; body?: unknown }[]) {
	const calls: Call[] = [];
	const fn = async (url: string | URL | Request, init?: RequestInit) => {
		calls.push({ url: String(url), init: init ?? {} });
		const a = answers.shift() ?? { status: 500, body: { error: { code: 'none', message: 'no answer left' } } };
		const text = a.body === undefined ? '' : JSON.stringify(a.body);
		return new Response(text, { status: a.status, headers: { 'Content-Type': 'application/json' } });
	};
	return { fetch: fn as typeof fetch, calls };
}


/** A column as GET content/tables describes it (slice M8 tests). */
export function col(name: string, type: string, extra: Partial<ColumnDesc> = {}): ColumnDesc {
	const data_type = type.toLowerCase().replace(/[^a-z].*$/, '');
	const len = /^(?:var)?char\((\d+)\)/i.exec(type);
	return {
		name,
		type,
		data_type,
		nullable: false,
		writable: true,
		hashed: true,
		has_default: false,
		default: null,
		auto_increment: false,
		unsigned: /unsigned/i.test(type),
		utf8: true,
		...(len ? { max_length: Number(len[1]) } : {}),
		...extra,
	};
}

/** npc_types, cut down: key id, label name, a reference, a FLOAT, a server-maintained column. */
export function npcTypes(): TableDesc {
	return {
		name: 'npc_types',
		section: 'npcs',
		key: ['id'],
		label: 'name',
		search: ['name', 'id'],
		refs: [{ column: 'loottable_id', table: 'loottable', target: 'id', zero_is_none: true }],
		live: 'npc_types',
		editable: true,
		loaded: true,
		document: false,
		columns: [
			col('id', 'int(11)', { auto_increment: true }),
			col('name', 'text', { max_length: 65535, octet_length: 65535 }),
			col('level', 'tinyint(2) unsigned', { has_default: true, default: '0' }),
			col('loottable_id', 'int(11) unsigned', { has_default: true, default: '0' }),
			col('runspeed', 'float', { has_default: true, default: '0' }),
			col('lastname', 'varchar(32)', { nullable: true, has_default: true, default: null }),
			col('bodytype', 'enum(\'humanoid\',\'lycanthrope\')', { has_default: true, default: 'humanoid', values: ['humanoid', 'lycanthrope'] }),
			col('updated', 'timestamp', { writable: false, hashed: false }),
		],
	};
}

/** loottable, with a single id key. */
export function lootTable(): TableDesc {
	return { ...npcTypes(), name: 'loottable', section: 'loot', refs: [], live: 'reload', reload: 'loot', columns: [col('id', 'int(11) unsigned'), col('name', 'varchar(255)')] };
}
