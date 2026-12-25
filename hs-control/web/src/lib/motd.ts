import { utf8Bytes } from './columns';
import type { MotdState } from './api-types';

export function motdProblem(value: string) {
	if (utf8Bytes(value) > 512) return 'The message exceeds 512 UTF-8 bytes.';
	if (/[\x00-\x08\x0b-\x1f\x7f-\x9f]/.test(value)) return 'Only tabs and line breaks are allowed as control characters.';
	return '';
}

export function motdChange(snapshot: MotdState, value: string, reason: string) {
	return { id: snapshot.id, before: snapshot.stored, value, reason: reason.trim() };
}
