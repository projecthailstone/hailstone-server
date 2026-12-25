import type { MapPoint } from './zoneMap';

export interface LiveFrame {
	seq: number;
	full: boolean;
	changes: unknown[];
	removed: number[];
}

export type LiveNpcAction = 'heal' | 'kill' | 'depop' | 'move' | 'remove';

export function npcActionRequest(point: MapPoint | null, host: string, zone: string, action: LiveNpcAction, position?: {x: number; y: number; z: number}) {
	const live = point?.version === 'Live' ? point.live : undefined;
	const kind = live?.rawKind;
	if (!point || !live || (kind !== 1 && kind !== 2 && kind !== 3) ||
		(kind === 1 && action === 'remove') || (kind === 3 && action !== 'move' && action !== 'remove') || !live.token ||
		(kind === 2 && action !== 'heal') ||
		!Number.isSafeInteger(Number(point.id)) || Number(point.id) < 1 || Number(point.id) > 65535 || !host || !zone) return null;
	if (action === 'move' && (!position || ![position.x, position.y, position.z].every(Number.isFinite))) return null;
	return { host, zone, instance_id: 0, id: Number(point.id), kind, token: live.token, name: live.name, action, ...(action === 'move' ? {position} : {}) };
}

export function parseLiveFrame(value: unknown): LiveFrame | null {
	if (!value || typeof value !== 'object') return null;
	const frame = value as Record<string, unknown>;
	if (frame.status !== 'ok' || !Number.isSafeInteger(frame.seq) || Number(frame.seq) < 1 ||
		typeof frame.full !== 'boolean' || !Array.isArray(frame.changes) || !Array.isArray(frame.removed)) return null;
	if (frame.full && frame.removed.length) return null;
	if (frame.removed.some((id) => !Number.isSafeInteger(id) || Number(id) < 1)) return null;
	const removed = frame.removed as number[];
	return { seq: Number(frame.seq), full: frame.full, changes: frame.changes, removed };
}

/** Hailstone's bounded actor tuple: id, kind, x/y/z, heading, name, ..., level, ..., engaged. */
export function actorPoint(value: unknown): MapPoint | null {
	if (!Array.isArray(value) || value.length < 17 || value.length > 19) return null;
	const [id, rawKind, x, y, z, heading, name, npcType, spawn, race, gender, texture, size, zOffset, level, rawToken] = value;
	let engaged: unknown;
	let rawHealth: unknown;
	if (value.length === 18) {
		if (value[17] === 0 || value[17] === 1) engaged = value[17];
		else rawHealth = value[17];
	}
	if (value.length === 19) {
		engaged = value[17];
		rawHealth = value[18];
	}
	if (!Number.isSafeInteger(id) || Number(id) < 1 || !Number.isInteger(rawKind) ||
		![0, 1, 2, 3, 4].includes(Number(rawKind)) ||
		![x, y, z, heading].every((n) => typeof n === 'number' && Number.isFinite(n)) || typeof name !== 'string' ||
		![npcType, spawn, race, gender, texture, level].every((n) => Number.isSafeInteger(n) && Number(n) >= 0) ||
		!Number.isSafeInteger(rawToken) || Number(rawToken) < 0 ||
		![size, zOffset].every((n) => typeof n === 'number' && Number.isFinite(n)) ||
		(value.length === 19 && engaged !== 0 && engaged !== 1)) return null;
	if (rawHealth !== undefined && rawHealth !== null) {
		if (!rawHealth || typeof rawHealth !== 'object' || Array.isArray(rawHealth)) return null;
		const health = rawHealth as Record<string, unknown>;
		if ((Number(rawKind) !== 1 && Number(rawKind) !== 2) || Object.keys(health).length !== 2 ||
			!Object.hasOwn(health, 'current') || !Object.hasOwn(health, 'maximum') ||
			!Number.isSafeInteger(health.current) || Number(health.current) < 0 ||
			!Number.isSafeInteger(health.maximum) || Number(health.maximum) < Number(health.current)) return null;
	}
	const kind = Number(rawKind) === 0 ? 'player' : Number(rawKind) === 2 ? 'pet' : Number(rawKind) >= 3 ? 'corpse' : 'npc';
	return {
		kind, id: String(id), version: 'Live', x: String(x), y: String(y), z: String(z), heading: String(heading),
		live: { rawKind: Number(rawKind), name, npcTypeId: Number(npcType), spawnId: Number(spawn), race: Number(race),
			gender: Number(gender), texture: Number(texture), size: Number(size), zOffset: Number(zOffset),
			level: Number(level), ...(Number(rawToken) > 0 && Number(rawKind) >= 1 && Number(rawKind) <= 3 ? { token: Number(rawToken) } : {}),
			...(engaged === 0 || engaged === 1 ? { engaged: engaged === 1 } : {}),
			...(rawHealth && typeof rawHealth === 'object' && !Array.isArray(rawHealth) ? { health: { current: Number((rawHealth as Record<string, unknown>).current), maximum: Number((rawHealth as Record<string, unknown>).maximum) } } : {}) },
		label: (Number(rawKind) === 3 ? 'NPC corpse · ' : Number(rawKind) === 4 ? 'Player corpse · ' : '') + name +
			(Number(rawKind) === 1 && Number.isSafeInteger(npcType) ? ` · NPC ${npcType}` : '') +
			(Number.isSafeInteger(spawn) && Number(spawn) ? ` · Spawn ${spawn}` : '') +
			(Number.isSafeInteger(level) && Number(level) ? ` · Level ${level}` : '') +
			(engaged === 1 ? ' · Engaged' : ''),
	};
}

export function applyLiveFrame(previous: Map<number, MapPoint>, seq: number, value: unknown): { seq: number; rows: Map<number, MapPoint> } | null {
	const frame = parseLiveFrame(value);
	if (!frame || (!frame.full && (!seq || (frame.changes.length || frame.removed.length ? frame.seq !== seq + 1 : frame.seq !== seq)))) return null;
	const rows = frame.full ? new Map<number, MapPoint>() : new Map(previous);
	for (const id of frame.removed) if (!rows.delete(id) && !frame.full) return null;
	for (const raw of frame.changes) {
		const point = actorPoint(raw);
		if (!point || !Number.isSafeInteger(Number(point.id))) return null;
		rows.set(Number(point.id), point);
	}
	return { seq: frame.seq, rows };
}
