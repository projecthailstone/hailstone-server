import type { RowValues } from './api-types';

type StatusRow = { id: string; disabled: boolean } | null;
export type PointStatus = {
	point: string; instance: string; zone: string; version: string; group: string;
	base: StatusRow; override: StatusRow; enabled: boolean;
};
export const statusActions = { enable: 'Enable point', disable: 'Disable point', reset: 'Reset override' };
export type StatusAction = keyof typeof statusActions;

export function validInstance(value: string) {
	return /^(0|[1-9]\d*)$/.test(value) && Number(value) <= 65535;
}

function validRow(row: StatusRow) {
	return row === null || (!!row && typeof row.id === 'string' && /^[1-9]\d*$/.test(row.id) && typeof row.disabled === 'boolean');
}

export function matchesPoint(status: PointStatus, point: RowValues, instance: string) {
	return status.point === point.id && status.instance === instance && status.zone === point.zone &&
		status.version === point.version && status.group === point.spawngroupID &&
		validRow(status.base) && validRow(status.override) &&
		(instance !== '0' || (status.base?.id === status.override?.id && status.base?.disabled === status.override?.disabled)) &&
		status.enabled === !(status.override ?? status.base)?.disabled;
}

export function statusLabel(row: StatusRow) {
	return row ? (row.disabled ? 'Disabled' : 'Enabled') + ' (#' + row.id + ')' : 'Default enabled';
}

export function resetState(status: PointStatus) {
	return status.instance === '0' || !status.base?.disabled ? 'Enabled' : 'Disabled';
}

export function canChange(status: PointStatus, action: StatusAction) {
	if (action === 'reset') return status.override !== null;
	return status.override === null || status.override.disabled !== (action === 'disable');
}
