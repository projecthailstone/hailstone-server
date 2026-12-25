export type Step = { phase: string; target: string; state: string };
export type Run = {
	id: number; from: string; to: string; state: string; active: boolean; dry_run: boolean;
	steps?: Step[];
	live?: { state: string; active: boolean; paused: boolean; rolling_back: boolean;
		current?: Step; message: string; steps: Step[] };
};
export type Releases = { current: string | null; releases: {
	release: string; local: boolean; error?: string; sha?: string; dev?: boolean; build_id?: string;
}[] };
export type SourceStatus = {
	configured: boolean; available: boolean; detached: boolean; dirty: boolean; branch: string; sha: string;
};
export type SourceBranches = {
	configured: boolean; available: boolean; detached: boolean; dirty: boolean; busy: boolean;
	branch: string; branches: string[];
};
export type Preview = {
	plan: { from: string; to: string; verdict: string; startable: boolean;
		rows: { check: string; result: string; detail: string }[] };
	stage: { ok: boolean };
};
export type Action = 'pause' | 'resume' | 'rollback' | 'commit';

export function latest(rows: Run[]) {
	return rows.find(r => r.active) ?? rows.find(r => !r.dry_run);
}

export function actions(run: Run, rollback: boolean): Action[] {
	const live = run.live;
	if (!live?.active || live.rolling_back) return [];
	const choices: Action[] = [live.paused ? 'resume' : 'pause'];
	if (rollback) choices.push('rollback');
	if (!live.paused && live.current?.phase === 'observe' && live.current.state === 'running') choices.push('commit');
	return choices;
}

export function ready(p: Preview | null, from: string, to: string) {
	return !!p?.plan.startable && p.stage.ok && p.plan.from === from && p.plan.to === to;
}
