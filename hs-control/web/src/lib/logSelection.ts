import type { LocalLog } from './localLogs';

export const fileTypes = [
	['world', 'World'], ['zone', 'Zone'], ['ucs', 'UCS'], ['login', 'Login'],
	['query_server', 'Query server'], ['crash', 'Crashes']
] as const;

export function selectedLogs(logs: LocalLog[], type: string, name: string) {
	const needle = name.trim().toLowerCase();
	return logs.filter(log => {
		const lower = log.name.toLowerCase();
		if (!lower.includes(needle)) return false;
		if (!type) return true;
		if (lower.includes('crash')) return type === 'crash';
		return type === 'query_server' ? /query[_-]?server/.test(lower) : lower.includes(type);
	});
}
