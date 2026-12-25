// node --experimental-strip-types utils/control/smoke/compare_calculators.mjs /path/to/spire-source
// Read the beta's literal tables and check its operator shapes without executing third-party code.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { applyPreset, calculators, parseMask, rainOfFearClients, setBits, toggleMask } from '../../../hs-control/web/src/lib/bitmasks.ts';
import { abilityGroups, abilityNames, encodeAbilities, parameterNames, parseAbilities, setParameter } from '../../../hs-control/web/src/lib/abilityTools.ts';

if (process.argv.length !== 3) throw new Error('Provide the extracted Spire source directory.');
const read = path => readFileSync(join(process.argv[2], 'frontend', 'src', path), 'utf8').replaceAll('\r\n', '\n');
const page = read('views/Calculators.vue');
const tools = name => {
	assert.ok(page.includes('components/tools/' + name + '"'), 'Calculator missing from beta view: ' + name);
	return read('components/tools/' + name + '.vue');
};
const sources = [
	['Race', 'RaceBitmask', 'races-constants', 'DB_PLAYER_RACES'],
	['Class', 'ClassBitmask', 'classes-constants', 'DB_PLAYER_CLASSES_ALL'],
	['Deity', 'Deity', 'deities-constants', 'DB_DIETIES_FULL'],
	['Client version', 'ClientVersion', 'client-versions', 'CLIENT_VERSIONS'],
	['Expansion', 'Expansions', 'expansions', 'EXPANSIONS_FULL'],
	['Augment type', 'AugmentType', 'aug-constants', 'AUG_TYPES'],
	['Inventory slot', 'InventorySlot', 'inventory-constants', 'PLAYER_INVENTORY_SLOTS'],
];
assert.equal(page.match(/from ["'][^"']*components\/tools\//g)?.length, sources.length + 1);

function literal(source, name) {
	const block = source.match(new RegExp('(?:^|\\n)export const ' + name + ' = \\{\\n([\\s\\S]*?)\\n\\}'));
	assert.ok(block, 'Missing literal ' + name);
	return block[1].split('\n').map(line => line.trim()).filter(line => line && !line.startsWith('//'));
}

function pairedSlots(source, component) {
	const ids = new Map(literal(source, 'PLAYER_INVENTORY_SLOT').map(line => {
		const [, key, index] = line.match(/^(\w+):\s*(\d+),?$/);
		return [key, Number(index)];
	}));
	const linked = new Map();
	for (const [, a, b] of component.matchAll(/dualUpdates\[PLAYER_INVENTORY_SLOT\.(\w+)\]\s*=\s*PLAYER_INVENTORY_SLOT\.(\w+)/g)) {
		assert.ok(ids.has(a) && ids.has(b));
		linked.set(ids.get(a), ids.get(b));
	}
	assert.equal(linked.size, ids.size);
	for (const [a, b] of linked) assert.equal(linked.get(b), a);
	return linked;
}

// Compare aliases after normalizing punctuation, spelling and duplicate slot numbers.
function labelKey(label) {
	return label.toLowerCase().replace(/[^a-z0-9]/g, '').replace(/^trilogy/, '')
		.replace('erollsi', 'erollisi').replace(/^bracer/, 'wrist').replace(/^ring$/, 'finger')
		.replace(/^(ear|wrist|finger)[12]$/, '$1').replace(/^shoulders$/, 'shoulder')
		.replace(/generalmultiplestats$/, 'generalmultiplestat');
}

// Beta decoding scans keys in descending numeric order, subtracting selected
// masks. Compare only representable masks. HS also retains unknown high bits.
function roundTrip(calc, rows, input) {
	let remaining = input;
	let result = 0;
	const parsed = parseMask(String(input));
	assert.equal(parsed, input);
	for (const { mask } of rows) {
		const selected = remaining >= mask;
		if (selected) remaining -= mask;
		assert.equal((parsed & mask) === mask, selected, calc.name + ' bit ' + mask);
		result = setBits(result, mask, selected);
	}
	assert.equal(remaining, 0);
	assert.equal(result, input);
}

for (const [name, component, file, symbol] of sources) {
	const calc = calculators.find(entry => entry.name === name + ' bitmask');
	assert.ok(calc, 'Missing HS calculator ' + name);
	const vue = tools(component + 'Calculator');
	assert.ok(vue.includes(symbol));
	for (const operation of [/selectAll\(\)\s*\{/, /selectNone\(\)\s*\{/, /Object\.keys\(this\.\w+\)\.reverse\(\)/,
		/>= \w+\.mask/, /-= \w+\.mask/, /bitmask \+= parseInt\(\w+\.mask\)/]) assert.match(vue, operation);
	const source = read('app/constants/eq-' + file + '.ts');
	const paired = name === 'Inventory slot' ? pairedSlots(source, vue) : new Map();
	const rows = literal(source, symbol).map(line => {
		const entry = line.match(/^(\d+):\s*\{.*?\bmask:\s*["']?(\d+)["']?\s*[,}]/);
		assert.ok(entry, 'Unexpected ' + symbol + ' row');
		const label = line.match(/['"]?(?:name|race|class)['"]?:\s*['"](.*?)['"],/)[1];
		return { id: Number(entry[1]), mask: Number(entry[2]), label };
	}).sort((a, b) => a.id - b.id);
	assert.equal(new Set(rows.map(r => r.id)).size, rows.length);
	const positive = rows.filter(row => row.mask);
	assert.ok(positive.length);
	const all = positive.reduce((sum, row) => sum + row.mask, 0);
	assert.equal(calc.preset?.mask ?? calc.known, all, name + ' beta All');
	assert.equal(applyPreset(calc.known, calc.known, all), all);
	assert.equal(setBits(all, calc.known, false), 0);
	const descending = rows.slice().reverse();
	roundTrip(calc, descending, 0);
	roundTrip(calc, descending, all);
	for (const [index, row] of positive.entries()) {
		const { id, mask } = row;
		const grouped = name === 'Client version' && id === 6;
		const expected = grouped ? rainOfFearClients : calc.bits[index]?.value;
		assert.equal(expected, mask, name + ' ID ' + id + ' at position ' + index);
		if (name === 'Augment type') {
			const betaLabelById = { 18: 'Special group', 19: 'Special raid', 22: 'Luck' };
			if (betaLabelById[id]) assert.equal(calc.bits[index].label, `Type ${id} · ${betaLabelById[id]}`);
			if (id === 30) assert.equal(calc.bits[index].label, 'Type 30 · Epic 2.5'); // server metadata; beta leaves blank
		} else if (grouped) {
			assert.deepEqual(calc.bits.filter(bit => mask & bit.value).map(bit => bit.label), ['RoF', 'RoF2']);
		} else {
			assert.equal(labelKey(calc.bits[index].label), labelKey(row.label), name + ' ID ' + id);
		}
		assert.equal(calc.known & mask, mask);
		const other = paired.get(id);
		const toggle = other === undefined ? mask : mask + rows.find(r => r.id === other).mask;
		assert.equal(toggleMask(mask, calc.linked), toggle, name + ' toggle ' + id);
		assert.equal(setBits(0, toggle, true), toggle);
		assert.equal(setBits(all, toggle, false), all - toggle);
		roundTrip(calc, descending, mask);
		roundTrip(calc, descending, all - mask);
		for (const prior of positive.slice(0, index)) roundTrip(calc, descending, prior.mask + mask);
	}
	console.log(name, rows.length, 'entries, All', all, 'None 0, paired toggles', paired.size);
}

// Hailstone has a server-specific Type 31 Test bit that beta v6.0.0 does not list.
const augment = calculators.find(entry => entry.name === 'Augment type bitmask');
assert.equal(augment.bits.length, 31);
assert.equal(augment.bits[30].label, 'Type 31 · Test');
assert.equal(augment.preset?.mask, 2 ** 30 - 1, 'The beta preset covers types 1–30 only');
console.log('Augment Type 31 retained as server-specific; beta preset covers 1–30');

const npc = tools('NpcSpecialAbilities');
assert.match(npc, /abilityValues\.join\(","\)/);
assert.match(npc, /specialAbilities\.join\("\^"\)/);
assert.match(npc, /params\[abilityId\]\[i - 2\]/);
const categories = npc.match(/const CATEGORIES = \[([\s\S]*?)\n\];/)[1];
const groups = [...categories.matchAll(/key: "(\w+)"[^\n]*\n\s*abilities: \[([\s\S]*?)\]/g)];
assert.equal(groups.length, abilityGroups.length);
for (const [, name, entries] of groups) {
	const ids = [...entries.matchAll(/\bid:\s*(\d+),/g)].map(m => Number(m[1]));
	assert.deepEqual(abilityGroups.find(g => g.name.toLowerCase() === name)?.ids, ids, 'NPC category ' + name);
}
const ids = [...categories.matchAll(/\bid:\s*(\d+),/g)].map(m => Number(m[1])).sort((a, b) => a - b);
assert.deepEqual(ids, Object.keys(abilityNames).map(Number));
const parameters = npc.match(/const PARAM_ABILITIES = \{([\s\S]*?)\n\};/)[1];
const counts = new Map();
const betaParameterLabels = new Map();
for (const [, id, fields] of parameters.matchAll(/\n  (\d+): \{[\s\S]*?params: \[([\s\S]*?)\]/g)) {
	const labels = [...fields.matchAll(/\{\s*label:\s*"([^"]+)"/g)].map(([, label]) => label);
	const n = labels.length;
	assert.ok(n && ids.includes(Number(id)));
	counts.set(Number(id), n);
	betaParameterLabels.set(Number(id), labels);
}
assert.equal(counts.size, parameters.match(/\bparams:/g)?.length);
const parameterDeltas = [...new Set([...counts.keys(), ...Object.keys(parameterNames).map(Number)])]
	.sort((a, b) => a - b)
	.map(id => [id, counts.get(id) ?? 0, parameterNames[id]?.length ?? 0])
	.filter(([, betaCount, hsCount]) => betaCount !== hsCount);
assert.deepEqual(parameterDeltas, [[4, 8, 9], [11, 4, 5]],
	'Unexpected beta vs Hailstone NPC ability parameter-count difference');
assert.deepEqual(parameterNames[37], ['health percentage', 'chance (%)'],
	'Hailstone ability 37 exposes both stored parameter labels');
assert.deepEqual(parameterNames[41], ['allow NPC to take aggro over client'],
	'Hailstone ability 41 exposes its stored parameter label');
assert.deepEqual(betaParameterLabels.get(37), ['HP % to flee at', '% chance to flee']);
assert.deepEqual(betaParameterLabels.get(41), ['Allow NPC to take aggro over client']);
assert.deepEqual(betaParameterLabels.get(51), [
	"% add all avoidance", "% add riposte", "% add parry", "% add block", "% add dodge",
]);
assert.deepEqual(parameterNames[51], ['all (%)', 'riposte (%)', 'block (%)', 'parry (%)', 'dodge (%)'],
	'Hailstone ability 51 editor labels changed');
const all = ids.map(id => id + ',1').join('^');
assert.equal(encodeAbilities(parseAbilities(all)), all);
let slots = 0;
for (const [id, count] of counts) {
	const [row] = parseAbilities(id + ',1');
	const values = Array.from({ length: count }, (_, i) => String(i % 2 ? -i : i + 1));
	for (const [index, value] of values.entries()) setParameter(row, index, value);
	const code = [id, 1, ...values].join(',');
	assert.equal(encodeAbilities([row]), code);
	assert.deepEqual(parseAbilities(code)[0].params, values);
	slots += count;
}
console.log('NPC abilities', ids.length, 'IDs,', counts.size, 'parameterized,', slots, 'positional parameters');
console.log('Documented Hailstone parameter deltas', JSON.stringify(parameterDeltas), 'ability 37/41/51 editor labels');
