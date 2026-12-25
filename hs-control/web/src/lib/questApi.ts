export interface EventExport {
	entity: string;
	event: string;
	fields: string[];
}
export interface QuestEntry {
	kind: string;
	scope: string;
	name: string;
	signature: string;
	returnType?: string;
	events?: EventExport[];
}

export const perPage = 50;
export const globalScope = '__global__';

// Legacy explorer labels are accepted on input only. Lua uses zone/lua_parser.cpp.
const legacyEvents = new Map([
	['event_aa_gained', 'event_aa_gain'],
	['event_aa_exp_gained', 'event_aa_exp_gain'],
	['event_read', 'event_read_item'],
]);

export function questMatches(entries: readonly QuestEntry[], input: string, kind: string, scope: string, entity = '', callback = '') {
	const terms = input.trim().toLowerCase().split(/\s+/).filter(Boolean);
	const eventTerms = terms.map(term => legacyEvents.get(term) ?? term);
	return entries.filter(entry => {
		if (kind && entry.kind !== kind) return false;
		if (scope && (entry.scope || globalScope) !== scope) return false;
		if (callback && (entry.kind !== 'event' || entry.name !== callback)) return false;
		const exports = entity ? entry.events?.filter(row => row.entity === entity) : entry.events;
		if (entity && !exports?.length) return false;
		if (!terms.length) return true;
		const metadata = exports?.map(row => [row.entity, row.event, ...row.fields.map(field => 'e.' + field)].join(' ')) ?? [];
		const text = [entry.kind, entry.scope || 'Global', entry.name, entry.signature, entry.returnType, ...metadata].join(' ').toLowerCase();
		return (entry.kind === 'event' ? eventTerms : terms).every(term => text.includes(term));
	});
}

export function questPage(matches: readonly QuestEntry[], requested: number) {
	const total = Math.max(1, Math.ceil(matches.length / perPage));
	const current = Math.max(1, Math.min(total, requested));
	const start = (current - 1) * perPage;
	return { current, total, rows: matches.slice(start, start + perPage) };
}

export function eventHandler(name: string, info: EventExport) {
	const lines = ['function ' + name + '(e)', '    -- ' + info.entity + ' · ' + info.event];
	for (const field of info.fields) {
		// Nested trade fields are optional, so document their access without dereferencing a nil table.
		if (/^trade\.\w+$/.test(field)) {
			lines.push('    -- e.' + field);
		} else if (/^[a-zA-Z_]\w*$/.test(field) && !/^(and|break|do|else|elseif|end|false|for|function|goto|if|in|local|nil|not|or|repeat|return|then|true|until|while|e)$/.test(field)) {
			lines.push('    local ' + field + ' = e.' + field);
		} else {
			lines.push('    -- e[' + JSON.stringify(field) + ']');
		}
	}
	return [...lines, 'end'].join('\n');
}

// Older links combine the entity and callback, e.g. NPC-event_say.
export function eventFilter(params: Record<string, string>, entities: string[], callbacks: string[]) {
	const [first, second] = (params.event ?? '').split('-', 2);
	const entity = params.entity || (second ? first : '');
	const callback = legacyEvents.get(second || first) ?? (second || first);
	return {
		entity: entities.find(value => value.toLowerCase() === entity.toLowerCase()) ?? '',
		callback: callbacks.includes(callback) ? callback : '',
	};
}

export function exampleTerm(entry: QuestEntry) {
	if (entry.kind === 'rule') return entry.signature.split('"')[1] || entry.name;
	if (entry.kind === 'constant') return entry.signature;
	if (entry.kind === 'property') return '.' + entry.name;
	return entry.kind === 'event' ? entry.name : entry.name + '(';
}

export function exampleLines(body: string, term: string) {
	const lines = body.split(/\r?\n/);
	const needle = term.toLowerCase();
	const results: { number: number; text: string }[] = [];
	for (let i = 0; i < lines.length && results.length < 50; i++) {
		if (!lines[i].toLowerCase().includes(needle)) continue;
		const text = lines.slice(Math.max(0, i - 1), i + 3).map(line => line.length > 512 ? line.slice(0, 512) + '…' : line).join('\n');
		results.push({ number: i + 1, text });
	}
	return results;
}
