import { expect, it } from 'vitest';
import { actions, latest, ready, type Run } from './deploy';
import { parseHash } from './router';
const row = { id: 1, from: 'r', to: 't', state: 'running', active: true, dry_run: false };
const live = { active: true, paused: false, rolling_back: false, state: 'running', message: '', steps: [],
	current: { phase: 'observe', state: 'running', target: '' } };
it('routes to Deploy and keeps an active job visible across dry runs', () => {
	expect(parseHash('#/deploy').name).toBe('deploy');
	expect(latest([{ ...row, active: false, dry_run: true }, row])).toEqual(row);
});
it('requires a matching, staged, startable plan', () => {
	const p = {plan: {from: 'r', to: 't', verdict: 'ok', startable: true, rows: []}, stage: {ok: true}};
	expect(ready(p, 'r', 't')).toBe(true);
	expect(ready(p, 'r', 'x')).toBe(false);
	expect(ready({...p, stage: {ok: false}}, 'r', 't')).toBe(false);
	expect(ready({...p, plan: {...p.plan, startable: false}}, 'r', 't')).toBe(false);
});
it('restricts rollback, resume and early commit to the applicable live phases', () => {
	const run: Run = {...row, live};
	expect(actions(run, false)).toEqual(['pause','commit']);
	expect(actions({...row, live: {...live, paused:true}}, true)).toEqual(['resume','rollback']);
	expect(actions({...row, live: {...live, rolling_back:true}}, true)).toEqual([]);
	expect(actions(row, true)).toEqual([]);
});
