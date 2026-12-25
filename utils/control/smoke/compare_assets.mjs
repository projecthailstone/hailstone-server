// node --experimental-strip-types utils/control/smoke/compare_assets.mjs /path/to/spire-source
// Metadata only. No network, media reads, or execution of code from the checkout.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { indexPreviews } from '../../../hs-control/web/src/lib/assetViewer.ts';
import { calculators, toggleMask } from '../../../hs-control/web/src/lib/bitmasks.ts';
import { clipSettings, isNimbus, matchesClip, previewStart } from '../../../hs-control/web/src/lib/clipViewer.ts';
import { parseModelMap } from '../../../hs-control/web/src/lib/itemModelGroups.ts';
import { matchingRaces, modelLocation, raceAliases, raceInventory, raceZones, scopeInventory, withAliases } from '../../../hs-control/web/src/lib/raceInventory.ts';
import { spellNames } from '../../../hs-control/web/src/lib/spellNames.ts';

if (process.argv.length !== 3) throw new Error('Provide the extracted Spire source directory.');
const source = path => readFileSync(join(process.argv[2], path), 'utf8');
const read = name => JSON.parse(source('internal/http/staticmaps/' + name + '.json'));
const constants = name => JSON.parse(source('frontend/src/constants/' + name + '.json'));
const sorted = values => [...values].sort((a, b) => a - b);
const ids = rows => rows.map(row => row.id);
const previews = {};
let total = 0;
for (const [kind, map] of Object.entries({
	item: 'objects-map', race: 'npc-models-map', player: 'player-animations',
	spell: 'spell-animations-map', emitter: 'emitters'
})) {
	const files = read(map)[0].contents.map(row => ({ name: row.name.split('/').at(-1), size: 1 }));
	assert.ok(files.length, 'empty ' + kind + ' manifest');
	const { rows, skipped } = indexPreviews(kind, files);
	assert.equal(skipped, 0, kind + ' missing or duplicate previews');
	previews[kind] = rows;
	total += rows.length;
	console.log(kind, rows.length, 'indexed');
	// EqAssets extracts the final path component and sorts clip IDs numerically.
	if (['player', 'spell', 'emitter'].includes(kind)) {
		assert.deepEqual(ids(rows), sorted(files.map(f => parseInt(f.name, 10))));
		assert.ok(rows.every(row => matchesClip(row.search, '', String(row.id))));
	}
}

// SpellAnimationViewer uses the animation column, drops absent clips and
// de-duplicates IDs even when many spells use the same animation.
const tuples = read('spell-icon-anim-name-map');
const spells = spellNames(tuples);
const clips = new Set(ids(previews.spell));
const expectedNames = new Map();
for (const [name, , animation] of tuples) {
	if (!expectedNames.has(animation)) expectedNames.set(animation, []);
	expectedNames.get(animation).push(name.toLowerCase());
}
assert.equal(spells.size, expectedNames.size);
for (const [id, names] of expectedNames) assert.equal(spells.get(id), names.join('\n'), 'animation ' + id);
const queries = ['fire', 'ICE', 'sHaDoW', 'of the', 'greater heal', 'zzzzz absent'];
for (const query of queries) {
	const expected = new Set(tuples.filter(([name, , id]) =>
		clips.has(id) && name.trim().toLowerCase().includes(query.toLowerCase())).map(row => row[2]));
	const actual = previews.spell.filter(row => matchesClip(row.search, spells.get(row.id) ?? '', query));
	assert.deepEqual(ids(actual), sorted(expected), 'spell search ' + query);
}
const literal = source('frontend/src/app/constants/eq-spell-constants.ts')
	.match(/export const SPELL_NIMBUSES\s*=\s*(\[[\s\d,]+\])/);
assert.ok(literal, 'missing beta nimbus list');
const nimbus = new Set(JSON.parse(literal[1]));
for (const id of new Set([...clips, ...nimbus])) assert.equal(isNimbus(id), nimbus.has(id), 'nimbus ' + id);
assert.equal(clipSettings({ kind: 'spell', nimbus: 'true' }).nimbus, true);
for (const time of [0, 3]) {
	const { start } = clipSettings({ kind: 'spell', startVideoTime: String(time) });
	assert.equal(previewStart(start, 10), time);
}
console.log('spell', tuples.length, 'tuples,', [...clips].filter(id => spells.has(id)).length,
	'named clips,', [...clips].filter(isNimbus).length, 'available nimbuses,', queries.length, 'searches');

// Compare local static mappings. The installed Content DB may differ.
const slot = calculators.find(c => c.name === 'Inventory slot bitmask');
const masks = new Set(slot.bits.map(bit => toggleMask(bit.value, slot.linked)));
assert.deepEqual(masks, new Set(Object.values(constants('item-slots')).map(row => row[1])));
const models = new Set(ids(previews.item));
const betaModels = new Set([...models].filter(id => id <= 100000));
for (const map of ['item-slot-idfile-mapping', 'item-type-model-mapping']) {
	const raw = constants(map);
	const categories = Object.entries(raw);
	const groups = parseModelMap(map.startsWith('item-slot') ? 'slot' : 'type', raw);
	assert.equal(groups.size, categories.length);
	let references = 0;
	let normalized = 0;
	for (const [category, refs] of categories) {
		if (map.startsWith('item-slot')) assert.ok(masks.has(Number(category)));
		else assert.ok(Number(category) >= 0 && Number(category) <= 255);
		const beta = new Set(refs.map(ref => ref.replace('IT', '')).filter(id =>
			String(Number(id)) === id && betaModels.has(Number(id))).map(Number));
		const mapped = groups.get(category);
		assert.deepEqual(mapped, new Set(refs.filter(ref => ref !== 'IT').map(ref => Number(ref.slice(2)))));
		const hits = new Set(ids(previews.item.filter(row => mapped.has(row.id))));
		for (const id of beta) assert.ok(hits.has(id), map + ' category ' + category + ' missing model ' + id);
		references += beta.size;
		normalized += hits.size - beta.size;
	}
	console.log(map, categories.length, 'categories,', references, 'available references,', normalized, 'additional matches');
}
console.log('item', models.size - betaModels.size, 'extra previews above beta model ID limit');

// Check every race, including those without images, and every archive's
// zone-specific availability. Local and imported can overlap for a race.
const inventory = read('race-inventory-map');
const aliasFile = source('frontend/src/app/constants/eq-race-constants.ts');
const parsedAliases = raceAliases(aliasFile);
const races = withAliases(raceInventory(inventory), parsedAliases);
const pictured = new Set(ids(previews.race));
assert.equal(races.size, inventory.races.length);
for (const row of previews.race) {
	const [race, gender, texture, helm] = row.file.name.slice(4, -4).split('_').map(Number);
	assert.equal(row.id, race);
	assert.ok(races.has(race), 'unmapped race ' + race);
	const genderName = ['Male', 'Female', 'Neutral'][gender] ?? 'Gender ' + gender;
	assert.equal(row.label, 'Race ' + race + ' · ' + genderName + ' · Texture ' + texture + ' · Helm ' + helm);
}
for (const scope of ['', 'Global', 'Local', 'Imported']) {
	const actual = scopeInventory(races, scope);
	for (const race of inventory.races) {
		const sources = race.sources.filter(s => !scope || (scope === 'Global'
			? s.is_global : s.zones?.some(z => z.import_type === scope)));
		const model = actual.get(race.race_id);
		assert.equal(Boolean(model), !scope || !!sources.length, scope + ' race ' + race.race_id);
		if (!model) continue;
		assert.deepEqual(model.sources.map(s => s.archive), sources.map(s => s.source_file.trim()));
		const tokens = [race.description === 'N/A' ? parsedAliases.get(race.race_id) || 'Unknown race' : race.description,
			parsedAliases.get(race.race_id), race.male_gender_model_code, race.female_gender_model_code, race.neutral_gender_model_code];
		for (const s of sources) {
			tokens.push(s.source_file, ...(s.models ?? []).map(m => m.code));
			for (const z of s.zones ?? []) if (!scope || z.import_type === scope) tokens.push(z.long_name, z.short_name);
		}
		for (const term of tokens.filter(Boolean)) {
			assert.ok(model.search.includes(term.trim().toLowerCase()), 'missing race search term ' + race.race_id);
		}
	}
	console.log(scope || 'All', actual.size, 'races,', [...actual.keys()].filter(id => !pictured.has(id)).length, 'without images');
}
// Build memberships directly from the beta records. Count a race once
// even when multiple archives contain a model for the same zone.
const byZone = new Map();
const globals = new Set();
const searchText = new Map();
const names = new Map([...aliasFile
	.matchAll(/^\s*'(\d+)': '(.+?)',?$/gm)].map(([, id, name]) => [Number(id), name.replaceAll("\\'", "'")]));
assert.ok(names.size, 'missing beta race names');
assert.deepEqual(parsedAliases, names);
let locations = 0;
const probes = new Set(['Unknown race', '18', '2255']);
for (const race of inventory.races) {
	const id = race.race_id;
	const terms = [id, race.description === 'N/A' ? names.get(id) || 'Unknown race' : race.description,
		names.get(id), race.male_gender_model_code, race.female_gender_model_code, race.neutral_gender_model_code];
	const found = races.get(id);
	for (const [index, archive] of race.sources.entries()) {
		if (archive.is_global) globals.add(id);
		terms.push(archive.source_file);
		const codes = (archive.models ?? []).map(model => model.code).filter(Boolean);
		const original = archive.source_file.replace(/\.(s3d|eqg)$/i, '');
		assert.deepEqual(found.sources[index].models.map(model => modelLocation(model.code, found.sources[index].archive)),
			codes.map(code => code + ',' + original), 'model location ' + id);
		locations += codes.length;
		terms.push(...codes);
		if (codes.length && id % 50 === 0) probes.add(codes[0].toUpperCase() + '  ' + archive.source_file.toLowerCase());
		for (const zone of archive.zones ?? []) {
			if (!byZone.has(zone.id)) byZone.set(zone.id, new Set());
			byZone.get(zone.id).add(id);
			terms.push(zone.short_name, zone.long_name);
		}
	}
	searchText.set(id, terms.join(' ').toLowerCase());
}
const zones = raceZones(races);
assert.deepEqual(sorted(ids(zones)), sorted(byZone.keys()));
for (const { id, count } of zones) {
	const members = byZone.get(id);
	assert.equal(count, members.size, 'zone count ' + id);
	assert.deepEqual(matchingRaces(races, '', id, false), sorted(members), 'zone ' + id);
	assert.deepEqual(matchingRaces(races, '', id, true), sorted(new Set([...members, ...globals])), 'zone + global ' + id);
}
for (const includeGlobal of [false, true]) {
	assert.deepEqual(matchingRaces(races, '', 0, includeGlobal), sorted(searchText.keys()));
}
assert.ok(probes.size, 'no race search probes');
for (const query of probes) {
	const words = query.toLowerCase().split(/\s+/);
	const expected = [...searchText].filter(([, text]) => words.every(word => text.includes(word))).map(([id]) => id);
	assert.ok(expected.length);
	assert.deepEqual(matchingRaces(races, query, 0, false), sorted(expected), 'race search ' + query);
}
console.log(zones.length, 'zones with and without global races,', locations, 'model locations,', probes.size, 'race searches');
const aliases = [...names].filter(([id]) => races.has(id));
for (const [id, name] of aliases) {
	const words = name.toLowerCase().split(/\s+/);
	const expected = [...searchText].filter(([, text]) => words.every(word => text.includes(word))).map(([id]) => id);
	assert.ok(expected.includes(id));
	assert.deepEqual(matchingRaces(races, name, 0, false), sorted(expected), 'race alias ' + id);
}
console.log(aliases.length, 'beta race name searches matched');
console.log(total, 'previews checked against beta metadata');
