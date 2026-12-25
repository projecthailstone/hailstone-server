import { expect, test } from 'vitest';
import { readSummaries, releaseNotes, releaseRange } from './releaseNotes';

test('release notes group commit subjects and retain distinct commits and issue references', () => {
	const result = releaseNotes('2026-12-20\tabcdef0\t[Zone] Fix zoning (#42)\r\n' +
		'2026-12-20\tabcdef0\tduplicate\n2026-12-19\t1112223\tControl: Add guide\n');
	expect(result.count).toBe(2);
	expect(result.notes).toBe('Control\n- Add guide (2026-12-19, 1112223)\n\nZone\n- Fix zoning (#42) (2026-12-20, abcdef0)');
});

test('release notes reject invalid or excessive input without echoing it', () => {
	expect(() => releaseNotes('private')).toThrow('line 1');
	expect(() => releaseNotes('x'.repeat(1048577))).toThrow('1 MiB');
	expect(releaseNotes('').count).toBe(0);
});

test('categorized notes normalize related labels and omit prior and repeated changes', () => {
	const input = ['[Fix] Zoning (#1)', '[Bug Fix] Zoning (#2)', '[Bot] Attack', '[Release] Tag',
		'[Command] Help', 'Uncategorized', '[HotFix] Camping'].map((title, i) =>
		'2026-12-20\tabcdef' + i + '\t' + title).join('\n');
	const result = releaseNotes(input, true, 'Earlier notes include Attack');
	expect(result.count).toBe(3);
	expect(result.notes).toBe('Commands\n- Help (2026-12-20, abcdef4)\n\nFixes\n- Camping (2026-12-20, abcdef6)\n- Zoning (#1) (2026-12-20, abcdef0)');
	expect(releaseNotes(input).count).toBe(7);
});

test('limits generated ranges to committed and locally available Git revisions', () => {
	const [base, target, missing, broken] = ['a', 'b', 'c', 'd'].map(value => value.repeat(40));
	const releases = [base, target, missing, broken, 'label', 'a; echo example', 'HEAD'].map(release =>
		({ release, local: release !== missing, error: release === broken ? 'invalid manifest' : undefined }));
	const inventory = { current: base, releases };
	expect(releaseRange(inventory, 'HEAD')).toBe(base + '..HEAD');
	expect(releaseRange(inventory, target)).toBe(base + '..' + target);
	for (const value of [base, missing, broken, 'label', 'a; echo example', '-x', ''])
		expect(releaseRange(inventory, value)).toBeNull();
	expect(releaseRange({ ...inventory, current: null }, target)).toBeNull();
	expect(releaseRange({ ...inventory, current: 'HEAD' }, target)).toBeNull();
});

test('supports older release inventories and full or abbreviated clean worktree build IDs', () => {
	const base = 'a'.repeat(40), target = 'b'.repeat(40);
	const old = {release:base, local:true};
	for (const build_id of [target, target.slice(0,12)]) {
		const current = {release:target, local:true, dev:false, sha:target, build_id};
		const inventory = {current:base, releases:[old,current]};
		expect(releaseRange(inventory, target)).toBe(base + '..' + target);
		expect(releaseRange({...inventory,current:target}, base)).toBe(target + '..' + base);
	}
});

test('withholds range suggestions for development, dirty, unknown or contradictory releases on either end', () => {
	const base = 'a'.repeat(40), target = 'b'.repeat(40);
	for (const metadata of [{dev:true}, {sha:base}, {sha:''}, {build_id:'unknown'}, {build_id:''},
		{build_id:base}, {build_id:target.slice(0,12) + '-dirty'}, {release:target + '-dev-20261220'}]) {
		const suspect = {release:target, local:true, ...metadata};
		const releases = [{release:base, local:true}, suspect];
		expect(releaseRange({current:base, releases}, suspect.release)).toBeNull();
		expect(releaseRange({current:suspect.release, releases}, 'HEAD')).toBeNull();
	}
});

test('release Markdown groups embedded tags, links pull requests and credits explicit public handles', () => {
	const input = [
		'2026-12-20\tabcdef0\t[Rule] Zone limits (#12)\t@sample-author',
		'2026-12-20\tabcdef1\t[Fix] Prior change (#13)',
		'2026-12-19\tabcdef2\t[Rule] Zone limits (#10)',
		'2026-12-18\tabcdef3\t[Release] Tag',
		'2026-12-17\tabcdef4\t[Rule] Update timers',
		'2026-12-16\tabcdef5\tChange [Bot]defaults',
		'2026-12-15\tabcdef6\tUncategorized',
	].join('\r\n');
	const result = releaseNotes(input, true, 'Prior change', true);
	expect(result.count).toBe(3);
	expect(result.notes).toBe('### Bots\n\n* Change defaults 2026-12-16\n\n### Rules\n\n* Update timers 2026-12-17\n' +
		'* Zone limits ([#12](https://github.com/projecthailstone/hailstone-server/pull/12)) @sample-author 2026-12-20');
	expect(releaseNotes(input, true, result.notes + '\nPrior change', true).count).toBe(0);
});

test('uncategorized Markdown keeps ordinary summaries, neutralizes embedded mentions and handles previous escaped titles', () => {
	const input = '2026-12-20\tabcdef0\tTest @team [label](example)\\file';
	expect(releaseNotes(input, false, '', true).notes).toBe('### Other\n\n* Test &#64;team \\[label\\](example)\\\\file 2026-12-20');
	const change = '2026-12-20\tabcdef1\t[Zone] limit_player_count';
	const first = releaseNotes(change, true, '', true);
	expect(releaseNotes(change, true, first.notes, true).count).toBe(0);
});

test('rejects invalid handles and never accepts extra columns in plain text', () => {
	const line = '2026-12-20\tabcdef0\tSubject\t';
	for (const handle of ['@-sample', '@sample-', '@sample--team', 'private@example.invalid', '@example\tother', '@' + 'x'.repeat(40)])
		expect(() => releaseNotes(line + handle, false, '', true)).toThrow('line 1');
	expect(() => releaseNotes(line + '@example')).toThrow('line 1');
});

test('local imports enforce the byte cap and reject empty or invalid UTF-8 data', async () => {
	const input = '2026-12-20\tabcdef0\tCafé\r\n';
	await expect(readSummaries(new File([input], 'summaries.tsv'))).resolves.toBe(input);
	await expect(readSummaries(new File(['é'.repeat(524289)], 'large.txt'))).rejects.toThrow('1 MiB');
	await expect(readSummaries(new File(['  '], 'empty.txt'))).rejects.toThrow('no summaries');
	await expect(readSummaries(new File([new Uint8Array([0xff])], 'binary.txt'))).rejects.toThrow();
});
