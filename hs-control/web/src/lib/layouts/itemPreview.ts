// Pure summary logic for the read-only item preview card.
import type { RowValues } from '../api-types';
import {
	bagTypes,
	baneBodyTypes,
	classBits,
	deityBits,
	elemDamageTypes,
	itemClasses,
	itemEffectTypes,
	itemSizes,
	itemTypes,
	raceBits,
	slotBits,
} from './items';

export interface StatEntry {
	label: string;
	value: string;
	heroic?: string;
}

export interface EffectEntry {
	kind: string;
	spellId: string;
	type: string | null;
	name: string | null;
	detail: string | null;
}

export interface CombatSummary {
	damage: number;
	delay: number;
	ratio: string | null;
	range: number;
	backstab: number;
	elem: string | null;
	bane: string[];
}

export interface ContainerSummary {
	slots: number;
	size: string;
	wr: number;
	bagType: string;
}

export interface ItemSummary {
	name: string;
	id: string;
	lore: string | null;
	itemClass: string | null;
	itemType: string | null;
	flags: string[];
	slots: string | null;
	classes: string | null;
	races: string | null;
	deities: string | null;
	levels: string[];
	combat: CombatSummary | null;
	vitals: StatEntry[];
	stats: StatEntry[];
	resists: StatEntry[];
	mods: StatEntry[];
	effects: EffectEntry[];
	container: ContainerSummary | null;
	weight: string | null;
	size: string | null;
	value: string | null;
	stack: string | null;
}

function intOf(v: string | null | undefined): number {
	if (!v || !/^-?\d+$/.test(v.trim())) return 0;
	return Number(v.trim());
}

function uintMaskOf(v: string | null | undefined): bigint | null {
	if (!v || !/^\d+$/.test(v.trim())) return null;
	const n = BigInt(v.trim());
	return n <= 0xffffffffn ? n : null;
}

function signed(n: number, suffix = ''): string {
	return (n > 0 ? '+' : '') + n + suffix;
}

function maskList(
	raw: string | null | undefined,
	bits: { label: string; value: number }[],
	allMask?: bigint,
): string | null {
	const mask = uintMaskOf(raw);
	if (mask === null || mask === 0n) return null;
	if (allMask !== undefined && (mask & allMask) === allMask) return 'ALL';
	const matched = bits.filter((b) => (mask & BigInt(b.value)) === BigInt(b.value)).map((b) => b.label);
	return matched.length ? matched.join(', ') : `Mask ${mask}`;
}

/** Format copper price as compact pp/gp/sp/cp text. */
export function formatCopper(raw: string | null | undefined): string | null {
	if (!raw || !/^\d+$/.test(raw.trim())) return null;
	const total = BigInt(raw.trim());
	if (total === 0n) return '0 cp';
	const pp = total / 1000n;
	const gp = (total / 100n) % 10n;
	const sp = (total / 10n) % 10n;
	const cp = total % 10n;
	const parts: string[] = [];
	if (pp > 0n) parts.push(`${pp} pp`);
	if (gp > 0n) parts.push(`${gp} gp`);
	if (sp > 0n) parts.push(`${sp} sp`);
	if (cp > 0n) parts.push(`${cp} cp`);
	return parts.join(' ');
}

/** Format tenths-of-a-stone weight (e.g. 25 -> "2.5"). */
export function formatWeight(raw: string | null | undefined): string | null {
	if (!raw || !/^-?\d+$/.test(raw.trim())) return null;
	return (Number(raw.trim()) / 10).toFixed(1);
}

function collectPairedStats(
	row: RowValues,
	specs: [string, string, string][],
): StatEntry[] {
	const out: StatEntry[] = [];
	for (const [label, baseCol, heroicCol] of specs) {
		const base = intOf(row[baseCol]);
		const heroic = intOf(row[heroicCol]);
		if (base === 0 && heroic === 0) continue;
		const entry: StatEntry = { label, value: signed(base) };
		if (heroic !== 0) entry.heroic = signed(heroic);
		out.push(entry);
	}
	return out;
}

function collectEffects(row: RowValues): EffectEntry[] {
	const out: EffectEntry[] = [];
	const push = (
		kind: string,
		effectCol: string,
		typeCol: string,
		nameCol: string,
		level2Col: string,
		extra: string[] = [],
	) => {
		const id = intOf(row[effectCol]);
		if (id <= 0) return;
		const typeVal = row[typeCol]?.trim() ?? '';
		const type = typeVal && typeVal in itemEffectTypes ? itemEffectTypes[typeVal] : null;
		const name = row[nameCol]?.trim() || null;
		const details = [...extra];
		const req = intOf(row[level2Col]);
		if (req > 0) details.push(`Req lvl ${req}`);
		out.push({
			kind,
			spellId: String(id),
			type,
			name,
			detail: details.length ? details.join(' · ') : null,
		});
	};

	const clickExtra: string[] = [];
	const castMs = intOf(row.casttime);
	if (castMs > 0) clickExtra.push(`${(castMs / 1000).toFixed(1)}s cast`);
	else if (row.casttime === '0') clickExtra.push('Instant');
	const charges = intOf(row.maxcharges);
	if (charges === -1) clickExtra.push('Unlimited');
	else if (charges > 0) clickExtra.push(`${charges} charges`);
	const recast = intOf(row.recastdelay);
	if (recast > 0) clickExtra.push(`${recast}s recast`);
	push('Click', 'clickeffect', 'clicktype', 'clickname', 'clicklevel2', clickExtra);

	const procExtra: string[] = [];
	const procRate = intOf(row.procrate);
	if (procRate !== 0) procExtra.push(`${signed(procRate, '%')} rate`);
	push('Proc', 'proceffect', 'proctype', 'procname', 'proclevel2', procExtra);

	push('Worn', 'worneffect', 'worntype', 'wornname', 'wornlevel2');
	push('Focus', 'focuseffect', 'focustype', 'focusname', 'focuslevel2');
	push('Scroll', 'scrolleffect', 'scrolltype', 'scrollname', 'scrolllevel2');
	push('Bard', 'bardeffect', 'bardeffecttype', 'bardname', 'bardlevel2');

	return out;
}

export function summarizeItem(row: RowValues): ItemSummary {
	const flags: string[] = [];
	if (intOf(row.magic) !== 0) flags.push('MAGIC');
	if (intOf(row.loregroup) !== 0) flags.push('LORE');
	if (row.nodrop?.trim() === '0') flags.push('NO TRADE');
	if (row.norent?.trim() === '0') flags.push('TEMPORARY');
	if (intOf(row.attuneable) !== 0) flags.push('ATTUNEABLE');
	if (intOf(row.notransfer) !== 0) flags.push('NO TRANSFER');
	if (intOf(row.artifactflag) !== 0) flags.push('ARTIFACT');
	if (intOf(row.summonedflag) !== 0) flags.push('SUMMONED');
	if (intOf(row.questitemflag) !== 0) flags.push('QUEST');
	if (intOf(row.tradeskills) !== 0) flags.push('TRADESKILL');
	if (intOf(row.nopet) !== 0) flags.push('NO PET');
	if (intOf(row.placeable) !== 0) flags.push('PLACEABLE');

	const levels: string[] = [];
	const req = intOf(row.reqlevel);
	const rec = intOf(row.reclevel);
	if (req > 0) levels.push(`Req level ${req}`);
	if (rec > 0) levels.push(`Rec level ${rec}`);

	const damage = intOf(row.damage);
	const delay = intOf(row.delay);
	const range = intOf(row.range);
	const backstab = intOf(row.backstabdmg);
	const elemAmt = intOf(row.elemdmgamt);
	const elemType = row.elemdmgtype?.trim() ?? '';
	const elem = elemAmt > 0 && elemType && elemType !== '0'
		? `+${elemAmt} ${elemDamageTypes[elemType] ?? `Elem #${elemType}`}`
		: null;
	const bane: string[] = [];
	const baneAmt = intOf(row.banedmgamt);
	const baneBody = row.banedmgbody?.trim() ?? '';
	if (baneAmt > 0 && baneBody && baneBody !== '0') {
		bane.push(`+${baneAmt} vs ${baneBodyTypes[baneBody] ?? `Body #${baneBody}`}`);
	}
	const baneRaceAmt = intOf(row.banedmgraceamt);
	const baneRace = intOf(row.banedmgrace);
	if (baneRaceAmt > 0 && baneRace > 0) {
		bane.push(`+${baneRaceAmt} vs Race #${baneRace}`);
	}
	const combat: CombatSummary | null =
		damage > 0 || delay > 0 || range > 0 || backstab > 0 || elem !== null || bane.length > 0
			? {
					damage,
					delay,
					ratio: damage > 0 && delay > 0 ? (damage / delay).toFixed(2) : null,
					range,
					backstab,
					elem,
					bane,
				}
			: null;

	const vitals: StatEntry[] = [];
	const addVital = (label: string, col: string, suffix = '') => {
		const n = intOf(row[col]);
		if (n !== 0) vitals.push({ label, value: label === 'AC' ? String(n) : signed(n, suffix) });
	};
	addVital('AC', 'ac');
	addVital('HP', 'hp');
	addVital('Mana', 'mana');
	addVital('Endurance', 'endur');
	addVital('Haste', 'haste', '%');
	addVital('ATK', 'attack');
	addVital('HP Regen', 'regen');
	addVital('Mana Regen', 'manaregen');
	addVital('End Regen', 'enduranceregen');

	const stats = collectPairedStats(row, [
		['STR', 'astr', 'heroic_str'],
		['STA', 'asta', 'heroic_sta'],
		['AGI', 'aagi', 'heroic_agi'],
		['DEX', 'adex', 'heroic_dex'],
		['WIS', 'awis', 'heroic_wis'],
		['INT', 'aint', 'heroic_int'],
		['CHA', 'acha', 'heroic_cha'],
	]);

	const resists = collectPairedStats(row, [
		['MR', 'mr', 'heroic_mr'],
		['FR', 'fr', 'heroic_fr'],
		['CR', 'cr', 'heroic_cr'],
		['DR', 'dr', 'heroic_dr'],
		['PR', 'pr', 'heroic_pr'],
		['Corruption', 'svcorruption', 'heroic_svcorrup'],
	]);

	const mods: StatEntry[] = [];
	const addMod = (label: string, col: string, suffix = '') => {
		const n = intOf(row[col]);
		if (n !== 0) mods.push({ label, value: signed(n, suffix) });
	};
	addMod('Heal Amt', 'healamt');
	addMod('Spell Dmg', 'spelldmg');
	addMod('Clairvoyance', 'clairvoyance');
	addMod('Accuracy', 'accuracy');
	addMod('Avoidance', 'avoidance');
	addMod('Shielding', 'shielding', '%');
	addMod('Spell Shield', 'spellshield', '%');
	addMod('DoT Shield', 'dotshielding', '%');
	addMod('Stun Resist', 'stunresist', '%');
	addMod('Strikethrough', 'strikethrough', '%');
	addMod('Combat Effects', 'combateffects');
	addMod('Damage Shield', 'damageshield');
	addMod('DS Mitigation', 'dsmitigation');

	const bagSlots = intOf(row.bagslots);
	const container: ContainerSummary | null =
		row.itemclass?.trim() === '1' || bagSlots > 0
			? {
					slots: bagSlots,
					size: itemSizes[row.bagsize?.trim() ?? ''] ?? (row.bagsize?.trim() || '—'),
					wr: intOf(row.bagwr),
					bagType: bagTypes[row.bagtype?.trim() ?? ''] ?? 'Container',
				}
			: null;

	const stackable = intOf(row.stackable) !== 0;
	const stackSize = intOf(row.stacksize);
	const stack = stackable ? (stackSize > 1 ? `Stackable ×${stackSize}` : 'Stackable') : null;

	const clsKey = row.itemclass?.trim() ?? '';
	const typeKey = row.itemtype?.trim() ?? '';
	const sizeKey = row.size?.trim() ?? '';

	return {
		name: row.Name?.trim() || 'Unnamed item',
		id: row.id?.trim() || '',
		lore: row.lore?.trim() || null,
		itemClass: clsKey && clsKey in itemClasses ? itemClasses[clsKey] : null,
		itemType: typeKey && typeKey in itemTypes ? itemTypes[typeKey] : null,
		flags,
		slots: maskList(row.slots, slotBits),
		classes: maskList(row.classes, classBits, 65535n),
		races: maskList(row.races, raceBits, 65535n),
		deities: maskList(row.deity, deityBits),
		levels,
		combat,
		vitals,
		stats,
		resists,
		mods,
		effects: collectEffects(row),
		container,
		weight: formatWeight(row.weight),
		size: sizeKey && sizeKey in itemSizes ? itemSizes[sizeKey] : null,
		value: formatCopper(row.price),
		stack,
	};
}
