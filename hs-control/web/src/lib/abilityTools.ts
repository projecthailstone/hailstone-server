// common/emu_constants.h SpecialAbility and zone/mob.cpp ProcessSpecialAbilities.
export type Ability = { id: number; level: string; params: string[] };

export const abilityNames: Record<number, string> = {
	1: 'Summon',
	2: 'Enrage',
	3: 'Rampage',
	4: 'Area Rampage',
	5: 'Flurry',
	6: 'Triple Attack',
	7: 'Quadruple Attack',
	8: 'Dual Wield',
	9: 'Bane Attack',
	10: 'Magical Attack',
	11: 'Ranged Attack',
	12: 'Immune to Slow',
	13: 'Immune to Mesmerize',
	14: 'Immune to Charm',
	15: 'Immune to Stun',
	16: 'Immune to Snare',
	17: 'Immune to Fear',
	18: 'Immune to Dispel',
	19: 'Immune to Melee',
	20: 'Immune to Magic',
	21: 'Immune to Fleeing',
	22: 'Immune to Melee except Bane',
	23: 'Immune to Non-Magical Melee',
	24: 'Immune to Aggro',
	25: 'Immune to Being Aggro',
	26: 'Immune to Ranged Spells',
	27: 'Immune to Feign Death',
	28: 'Immune to Taunt',
	29: 'Tunnel Vision',
	30: 'Does Not Heal or Buff Allies',
	31: 'Immune to Pacify',
	32: 'Leashed',
	33: 'Tethered',
	34: 'Destructible Object',
	35: 'Immune to Harm from Client',
	36: 'Always Flees',
	37: 'Flee Percentage',
	38: 'Allows Beneficial Spells',
	39: 'Melee is Disabled',
	40: 'Chase Distance',
	41: 'Allowed to Tank',
	42: 'Ignores Root Aggro',
	43: 'Casting Resist Difficulty',
	44: 'Counter Damage Avoidance',
	45: 'Proximity Aggro',
	46: 'Immune to Ranged Attacks',
	47: 'Immune to Client Damage',
	48: 'Immune to NPC Damage',
	49: 'Immune to Client Aggro',
	50: 'Immune to NPC Aggro',
	51: 'Modify Damage Avoidance',
	52: 'Immune to Memory Fades',
	53: 'Immune to Open',
	54: 'Immune to Assassinate',
	55: 'Immune to Headshot',
	56: 'Immune to Bot Aggro',
	57: 'Immune to Bot Damage',
};

const ids = Object.keys(abilityNames).map(Number);
const combat = ids.filter(id => id <= 11 || id === 39);
const resistances = [12, 13, 14, 15, 16, 17, 43, 44, 51];
const behavior = [24, 25, 29, 30, 32, 33, 34, 35, 36, 37, 38, 40, 41, 42, 45];
export const abilityGroups = [
	{ name: 'Combat', ids: combat },
	{ name: 'Immunities', ids: ids.filter(id => !combat.includes(id) && !behavior.includes(id) && !resistances.includes(id)) },
	{ name: 'Behavior', ids: behavior },
	{ name: 'Resistances', ids: resistances },
];

const damage = ['damage (%)', 'flat damage bonus', 'armor ignored (%)', 'flat armor ignored',
	'critical chance (%)', 'flat critical chance bonus'];
const avoidance = ['all (%)', 'riposte (%)', 'block (%)', 'parry (%)', 'dodge (%)'];

export const parameterNames: Record<number, string[]> = {
	1: ['cooldown (ms)', 'HP threshold (%)'],
	2: ['HP threshold (%)', 'duration (ms)', 'cooldown (ms)'],
	3: ['chance (%)', 'targets', ...damage],
	4: ['chance (%)', 'targets', ...damage, 'range (%)'],
	5: ['chance (%)', 'attacks', ...damage],
	11: ['attacks', 'maximum range', 'hit chance (%)', 'damage (%)', 'minimum range'],
	29: ['non-tank aggro modifier (%)'],
	32: ['range'],
	33: ['range'],
	37: ['health percentage', 'chance (%)'],
	40: ['maximum distance', 'minimum distance', 'ignore line of sight (0 or 1)'],
	41: ['allow NPC to take aggro over client'],
	43: ['resist modifier'],
	44: avoidance,
	51: avoidance,
};

export const maxParameters = 9;
export const maxCodeLength = 511; // zone/zonedb.cpp copies into a 512-byte buffer.

export function isAbilityActive(row: Pick<Ability, 'id' | 'level'>): boolean {
	if (!/^-?\d+$/.test(row.level)) return false;
	const level = Number(row.level);
	if (!Number.isSafeInteger(level) || level < -2147483648 || level > 2147483647) return false;
	if (!Object.hasOwn(abilityNames, row.id)) return false;
	if (row.id === 1) return level === 1 || level === 2;
	if (row.id === 37) return level > 0;
	return level !== 0;
}

export function effectiveActiveAbilityIds(rows: Ability[]): Set<number> {
	const active = new Set<number>();
	for (const row of rows) {
		if (isAbilityActive(row)) active.add(row.id);
		else active.delete(row.id);
		// ProcessSpecialAbilities enables Triple Attack for positive Quadruple
		// Attack entries. A later Triple Attack entry can then override it.
		if (row.id === 7 && isAbilityActive(row) && Number(row.level) > 0) active.add(6);
	}
	return active;
}

function validate(rows: Ability[]): void {
	const seen = new Set<number>();
	for (const { id, level, params } of rows) {
		if (!Object.hasOwn(abilityNames, id)) throw new Error('Unknown ability ID. Use 1 through 57.');
		if (seen.has(id)) throw new Error('Duplicate ability ID ' + id + '. Keep one entry per ability.');
		seen.add(id);
		if (params.length > maxParameters) throw new Error(abilityNames[id] + ' exceeds nine parameters.');
		for (const [index, value] of [level, ...params].entries()) {
			if (!/^-?\d+$/.test(value) || Number(value) < -2147483648 || Number(value) > 2147483647) {
				const field = index ? 'parameter ' + index : 'level';
				throw new Error(abilityNames[id] + ' ' + field + ' must be a signed 32-bit integer.');
			}
		}
		if (id === 1 && ![0, 1, 2].includes(Number(level))) throw new Error('Summon level must be 0, 1 or 2.');
	}
}

function checkLength(code: string) {
	if (code.length > maxCodeLength) throw new Error('Ability code exceeds 511 characters.');
}

export function parseAbilities(code: string): Ability[] {
	if (!code) return [];
	checkLength(code);
	const rows = code.split('^').map((part) => {
		const [key, level, ...params] = part.split(',');
		if (!/^[1-9]\d*$/.test(key) || level === undefined) throw new Error('Expected ID,level for each ability.');
		return { id: Number(key), level, params };
	});
	validate(rows);
	return rows;
}

export function encodeAbilities(rows: Ability[]): string {
	validate(rows);
	// Quadruple Attack sets Triple Attack when processed, so order matters.
	const code = rows.map(({ id, level, params }) => [id, level, ...params].join(',')).join('^');
	checkLength(code);
	return code;
}

export function setParameter(row: Ability, index: number, value: string) {
	if (!Number.isInteger(index) || index < 0 || index >= maxParameters) throw new Error('Invalid parameter index.');
	if (!value && index >= row.params.length - 1) {
		row.params.splice(index);
		return;
	}
	while (row.params.length < index) row.params.push('0');
	row.params[index] = value || '0';
}
