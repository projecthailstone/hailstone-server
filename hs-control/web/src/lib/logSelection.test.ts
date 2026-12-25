import { describe, expect, it } from 'vitest';
import { selectedLogs } from './logSelection';

describe('local log selection', () => {
	const logs = ['World.log', 'zonehost.log.3', 'zone_crashes.log', 'QueryServER.log', 'query_server.log']
		.map((name, id) => ({id, name, size:0, modified:0, file:new File([], name)}));
	it('filters rotated files by type and literal name without including crashes under zone', () => {
		expect(selectedLogs(logs, 'zone', '')).toEqual([logs[1]]);
		expect(selectedLogs(logs, 'zone', ' .LOG.3 ')).toEqual([logs[1]]);
		expect(selectedLogs(logs, 'zone', '.*')).toEqual([]);
		expect(selectedLogs(logs, 'crash', 'zone')).toEqual([logs[2]]);
	});
	it('preserves inventory order and stable IDs for the selected subset', () => {
		expect(selectedLogs(logs, '', '')).toEqual(logs);
		expect(selectedLogs(logs, 'query_server', '')).toEqual(logs.slice(3));
		expect(selectedLogs(logs, '', 'world')).toEqual([logs[0]]);
	});
});
