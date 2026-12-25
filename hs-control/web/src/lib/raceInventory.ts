export type Availability = '' | 'Global' | 'Local' | 'Imported';
type Location = { id: number; kind: 'Local' | 'Imported'; label: string; search: string };
type Code = { code: string; gender: string };
type Source = { models: Code[]; archive: string; global: boolean; codes: string[]; zones: Location[] };
export type Race = { playable: boolean; models: Code[]; name: string; codes: string[]; sources: Source[] };

function check(valid: unknown): asserts valid {
	if (!valid) throw new Error('Invalid race inventory.');
}

function object(value: unknown) {
	check(value && typeof value === 'object' && !Array.isArray(value));
	return value as Record<string, unknown>;
}

function list(value: unknown, limit: number): unknown[] {
	check(Array.isArray(value) && value.length <= limit);
	return value;
}

function text(value: unknown) {
	check(typeof value === 'string' && value.length <= 128 && !/\p{Cc}/u.test(value));
	return value.trim();
}

function id(value: unknown) {
	check(typeof value === 'number' && Number.isSafeInteger(value) && value >= 0);
	return value;
}

function source(value: unknown): Source {
	const row = object(value);
	const archive = text(row.source_file);
	check(archive && typeof row.is_global === 'boolean');
	const models = list(row.models ?? [], 32).map(entry => {
		const model = object(entry);
		const gender = ['Male','Female','Neutral'][id(model.gender ?? 3)] ?? 'Unspecified';
		return { gender, code: text(model.code) };
	}).filter(m => m.code);
	const codes = models.map(m => m.code);
	const zones = list(row.zones ?? [], 512).map((entry): Location => {
		const zone = object(entry);
		const kind = zone.import_type;
		check(kind === 'Local' || kind === 'Imported');
		const long = text(zone.long_name);
		const short = text(zone.short_name);
		return { id: id(zone.id), kind, label: long + ' (' + short + ', ' + id(zone.id) + ')', search: long + ' ' + short };
	});
	return { models, archive, global: row.is_global, codes: [...new Set(codes)], zones };
}

// Keep only display fields. The caller limits the file to 8 MiB before parsing.
export function raceInventory(input: unknown) {
	const inventory = new Map<number, Race>();
	for (const entry of list(object(input).races, 10000)) {
		const row = object(entry);
		const key = id(row.race_id);
		const name = text(row.description);
		check(name && !inventory.has(key));
		const models = ['Male', 'Female', 'Neutral'].map(gender => ({
			gender, code: text(row[gender.toLowerCase() + '_gender_model_code'] ?? ''),
		})).filter(m => m.code);
		const codes = models.map(m => m.code);
		const sources = list(row.sources ?? [], 128).map(source);
		inventory.set(key, { playable: row.is_playable === true, models, name: name === 'N/A' ? 'Unknown race' : name,
			codes: [...new Set(codes)], sources });
	}
	check(inventory.size);
	return inventory;
}

// Read a local eq-race-constants.ts as a bounded table of plain text.
// Accept only the single static declaration, never evaluate TypeScript.
export function raceAliases(input: string): Map<number, string> {
	check(input.length <= 256 * 1024);
	const lines = input.trim().split(/\r?\n/);
	check(lines.length >= 3 && lines.length <= 10002 && lines[0] === 'export const RACES = {' && lines.at(-1) === '};');
	const aliases = new Map<number, string>();
	for (let i = 1; i < lines.length - 1; i++) {
		const match = /^'(0|[1-9]\d{0,15})':\s*'([^'\\]{1,128})'(,?)$/.exec(lines[i].trim());
		check(match && (match[3] || i === lines.length - 2));
		const key = id(Number(match[1]));
		const name = text(match[2]);
		check(name && !aliases.has(key));
		aliases.set(key, name);
	}
	return aliases;
}

export function withAliases(inventory: Map<number, Race>, aliases: Map<number, string>) {
	if (!aliases.size) return inventory;
	const result = new Map(inventory);
	for (const [key, alias] of aliases) {
		const race = inventory.get(key);
		if (!race || race.name.toLowerCase() === alias.toLowerCase()) continue;
		const name = race.name === 'Unknown race' ? alias : race.name + ' · ' + alias;
		result.set(key, { ...race, name });
	}
	return result;
}

// An archive can be local to one zone and imported in another.
export function scopeInventory(inventory: Map<number, Race>, filter: Availability) {
	const index = new Map<number, Race & { search: string }>();
	for (const [key, race] of inventory) {
		const sources = filter ? race.sources.map(s => ({
			...s, zones: s.zones.filter(z => z.kind === filter),
		})).filter(s => filter === 'Global' ? s.global : s.zones.length) : race.sources;
		if (filter && !sources.length) continue;
		const terms = [race.name, ...race.codes];
		for (const s of sources) {
			terms.push(s.archive, ...s.codes);
			for (const z of s.zones) terms.push(z.label);
		}
		index.set(key, { ...race, sources, search: terms.join(' ').toLowerCase() });
	}
	return index;
}

export function raceZones(inventory: Map<number, Race>) {
	const zones = new Map<number, { id: number; label: string; count: number }>();
	for (const race of inventory.values()) {
		const seen = new Set<number>();
		for (const source of race.sources) for (const {id, label} of source.zones) {
			if (seen.has(id)) continue;
			seen.add(id);
			const entry = zones.get(id) ?? { id, label, count: 0 };
			entry.count++;
			zones.set(id, entry);
		}
	}
	return [...zones.values()].sort((a, b) => a.label.localeCompare(b.label) || a.id - b.id);
}

export function matchingRaces(inventory: Map<number, Race>, query: string, zone: number, global: boolean) {
	const terms = query.toLowerCase().trim().split(/\s+/).filter(Boolean);
	const result: number[] = [];
	for (const [key, race] of inventory) {
		if (zone && !race.sources.some(source => (global && source.global) || source.zones.some(z => z.id === zone))) continue;
		if (terms.length) {
			const text = [String(key), race.name, ...race.codes];
			for (const source of race.sources) {
				text.push(source.archive, ...source.codes);
				for (const z of source.zones) text.push(z.search);
			}
			const search = text.join(' ').toLowerCase();
			if (!terms.every(term => search.includes(term))) continue;
		}
		result.push(key);
	}
	return result.sort((a, b) => a - b);
}

export function modelLocation(code: string, archive: string) {
	return code + ',' + archive.replace(/\.(s3d|eqg)$/i, '');
}
