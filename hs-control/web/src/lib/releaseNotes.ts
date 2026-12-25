import { utf8Bytes } from './columns';
import type { Releases } from './deploy';

// Older inventories may only have a folder name. Check all metadata the
// server does supply. hs-release also accepts clean 12-character build IDs.
export function cleanRevision(row: Releases['releases'][number]) {
	const id = row.release;
	return row.local === true && !row.error && typeof id === 'string' && /^[a-f0-9]{40}$/.test(id) &&
		(row.dev === undefined || row.dev === false) &&
		(row.sha === undefined || row.sha === id) &&
		(row.build_id === undefined || row.build_id === id || row.build_id === id.slice(0, 12));
}

export function releaseRange(inventory: Releases, target: string) {
	const valid = (id: string) => inventory.releases.some(r => r.release === id && cleanRevision(r));
	const base = inventory.current;
	if (!base || !valid(base) || base === target || (target !== 'HEAD' && !valid(target))) return null;
	return base + '..' + target;
}

// Local git log --no-merges --format="%cs%x09%h%x09%s" BASE..HEAD.
// No commit bodies, email addresses or repository remotes are needed.
const aliases = new Map([
	['Cleanup', 'Code'], ['Code Cleanup', 'Code'], ['Bot', 'Bots'], ['Command', 'Commands'],
	['Repository', 'Repositories'], ['Rule', 'Rules'], ['Bug Fix', 'Fixes'], ['Fix', 'Fixes'],
	['Hotfox', 'Fixes'], ['HotFix', 'Fixes'], ['Hotfix', 'Fixes'], ['INT64', 'int64'],
	['Quest', 'Quest API'], ['Bots/Mercs', 'Bots & Mercenaries'], ['Bots & Mercs', 'Bots & Mercenaries'],
]);

export async function readSummaries(file: File) {
	if (file.size > 1024 * 1024) throw new Error('Choose a file up to 1 MiB.');
	const bytes = await file.arrayBuffer();
	const text = new TextDecoder('utf-8', { fatal: true }).decode(bytes);
	if (!text.trim()) throw new Error('The selected file contains no summaries.');
	return text;
}

// Only operator-supplied public handles and numeric PR references generate markup.
function literal(text: string) {
	return text.replace(/([\\\x60*_[\]<>|~])/g, '\\$1').replaceAll('@', '&#64;');
}

export function releaseNotes(text: string, categorized = false, previous = '', markdown = false) {
	if (utf8Bytes(previous) > 1024 * 1024) throw new Error('Enter up to 1 MiB of previous notes.');
	const titles = new Set<string>();
	let count = 0;
	if (utf8Bytes(text) > 1024 * 1024) throw new Error('Enter up to 1 MiB of commit summaries.');
	const seen = new Set<string>();
	const groups = new Map<string, string[]>();
	for (const [index, line] of text.split(/\r?\n/).entries()) {
		if (!line.trim()) continue;
		const parts = /^(\d{4}-\d{2}-\d{2})\t([a-f0-9]{7,64})\t([^\p{Cc}]{1,1024})(?:\t(@[a-zA-Z0-9-]{1,39}))?$/u.exec(line);
		if (!parts || !parts[3].trim() || (parts[4] && (!markdown || /@-|--|-$/.test(parts[4]))))
			throw new Error('Check the date, revision, subject and optional public handle on line ' + (index + 1) + '.');
		const [, date, revision, title, handle] = parts;
		if (seen.has(revision)) continue;
		seen.add(revision);
		const subject = title.trim();
		const bracket = markdown && categorized ? /\[([^\]]{1,19})\]/.exec(subject) : null;
		const category = bracket ?? /^\[([^\]]{1,40})\]\s+(.+)$/.exec(subject) ?? /^([\w -]{1,40}):\s+(.+)$/.exec(subject);
		let key = category?.[1].trim() || 'Other';
		const message = bracket ? subject.replace(bracket[0], '').trim() : category?.[2] || subject;
		const pr = markdown ? /\(#[1-9]\d{0,9}\)/.exec(message)?.[0] : undefined;
		const body = pr ? message.replace(pr, '').trim() : message;
		if (categorized) {
			if (!category || key.includes('Release')) continue;
			const summary = markdown ? body : message.replace(/\s*\(#\d+\)$/, '').trim();
			if (!summary || titles.has(summary) || previous.includes(summary) || (markdown && previous.includes(literal(summary)))) continue;
			titles.add(summary);
			key = aliases.get(key) ?? key;
		}
		count++;
		const lines = groups.get(key) ?? [];
		if (markdown) {
			const id = pr?.slice(2, -1);
			const link = id ? '([#' + id + '](https://github.com/projecthailstone/hailstone-server/pull/' + id + '))' : '';
			lines.push(['*', literal(body), link, handle, date].filter(Boolean).join(' '));
		} else lines.push('- ' + message + ' (' + date + ', ' + revision + ')');
		groups.set(key, lines);
	}
	if (categorized) for (const lines of groups.values()) lines.sort();
	const notes = [...groups.keys()].sort().map(key =>
		(markdown ? '### ' + literal(key) + '\n\n' : key + '\n') + groups.get(key)!.join('\n')).join('\n\n');
	return { count, notes };
}
