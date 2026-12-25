import type { RowValues } from './api-types';

// Spire beta's suggested starting values, independent of runtime NPC scaling.
export function npcSuggestions(raw: string | null) {
	const level = Math.max(1, Number(raw));
	if (!raw || !/^\d+$/.test(raw) || level > 255) return null;
	const combat = {
		mindmg: Math.round(level * 1.2),
		maxdmg: Math.round(level * 2.5),
		attack_delay: Math.max(20, Math.round(40 - level / 4)),
		attack_speed: 0,
		attack_count: level >= 60 ? 2 : 1,
	};
	return {
		level, combat,
		all: { ...combat, hp: Math.round(level * level * 0.9), AC: Math.round(level * 3.5) },
	};
}

export function combatEstimate(values: RowValues) {
	const read = (key: string) => parseInt(values[key] ?? '', 10) || 0;
	const mean = (read('mindmg') + read('maxdmg')) / 2;
	const delay = (read('attack_delay') || 30) * (100 + read('attack_speed')) / 100;
	const count = Math.max(1, read('attack_count'));
	return {
		average: Math.round(mean),
		delay: Math.max(0.1, delay / 10).toFixed(2) + 's',
		hits: delay <= 0 ? '∞' : (count * 10 / delay).toFixed(2),
		dps: delay <= 0 ? '∞' : String(Math.round(mean * count * 10 / delay)),
	};
}

// zone/zonedb.cpp defaults assist to the effective aggro radius.
export function npcRanges(values: RowValues) {
	const positive = (v: string | null) => Number.isFinite(Number(v)) && Number(v) > 0 ? Number(v) : 0;
	const aggro = positive(values.aggroradius) || 70;
	const assist = positive(values.assistradius) || aggro;
	return { aggro, assist, scale: 92 / Math.max(100, aggro, assist) };
}
