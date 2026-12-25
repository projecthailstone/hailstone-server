import { utf8Bytes } from './columns';
import type { RowValues } from './api-types';

// Keep these in the order of EQ::constants::EmoteEventTypes and EmoteTypes.
export const events = ['Leave combat', 'Enter combat', 'On death', 'After death', 'Hailed', 'Killed player', 'Killed NPC', 'On spawn', 'On despawn'];
export const delivery = ['Say', 'Emote', 'Shout', 'Proximity'];

export function choices(column: string) {
	return column === 'event_' ? events : column === 'type' ? delivery : null;
}

export type EmoteIds = { id: string; emoteid: string };

export function suggestedEmoteIds(current: RowValues, suggestions: EmoteIds) {
	const fill: Partial<EmoteIds> = {};
	const missing: string[] = [];
	for (const [key, label, max] of [['id', 'line', 2147483647], ['emoteid', 'group', 4294967295]] as const) {
		if (current[key]) continue;
		const value = suggestions[key];
		if (value === '') missing.push('No available ' + label + ' ID.');
		else if (typeof value === 'string' && /^[1-9]\d*$/.test(value) && Number(value) <= max) fill[key] = value;
		else throw new Error('Invalid emote ID suggestion.');
	}
	return { fill, notice: missing.join(' ') };
}

export function emoteProblems(row: RowValues) {
	const problems: Record<string, string> = {};
	for (const [name, low, high] of [
		['id', 1, 2147483647], ['emoteid', 1, 4294967295], ['event_', 0, events.length - 1], ['type', 0, delivery.length - 1],
	] as const) {
		const value = row[name] ?? '';
		if (!/^[0-9]+$/.test(value) || Number(value) < low || Number(value) > high)
			problems[name] = `Enter a whole number from ${low} to ${high}.`;
	}
	const text = row.text ?? '';
	if (!text.trim() || text.includes('\0') || utf8Bytes(text) > 514)
		problems.text = 'Enter nonblank text up to 514 bytes without NUL.';
	return problems;
}

export function emoteGroups(...rows: (RowValues | null | undefined)[]) {
	const ids = rows.map(r => r?.emoteid).filter((v): v is string =>
		!!v && /^\d+$/.test(v) && Number(v) > 0 && Number(v) <= 4294967295);
	return [...new Set(ids.map(id => String(Number(id))))];
}
