import { describe, expect, it } from 'vitest';
import { diffLines, gitDiffKind, splitLines } from './diff';

const apply = (lines: ReturnType<typeof diffLines>, side: 'old' | 'new') =>
	lines.filter((l) => l.kind === 'same' || l.kind === (side === 'old' ? 'del' : 'add')).map((l) => l.text);

describe('diff.ts', () => {
	it('splits lines without a phantom last one', () => {
		expect(splitLines('')).toEqual([]);
		expect(splitLines('a\nb\n')).toEqual(['a', 'b']);
		expect(splitLines('a\nb')).toEqual(['a', 'b']);
	});

	it('finds the changed lines and keeps both texts', () => {
		const a = 'function event_say(e)\n  e.self:Say("Hail")\nend\n';
		const b = 'function event_say(e)\n  e.self:Say("Hello")\n  e.self:Emote("waves")\nend\n';
		const d = diffLines(a, b);
		expect(d.filter((l) => l.kind === 'del').map((l) => l.text)).toEqual(['  e.self:Say("Hail")']);
		expect(d.filter((l) => l.kind === 'add').map((l) => l.text)).toEqual(['  e.self:Say("Hello")', '  e.self:Emote("waves")']);
		expect(apply(d, 'old')).toEqual(splitLines(a));
		expect(apply(d, 'new')).toEqual(splitLines(b));
		expect(d.find((l) => l.kind === 'add')?.b).toBe(2);
	});

	it('handles inserts, deletes and whole replacements', () => {
		for (const [a, b] of [
			['', 'x\ny'],
			['x\ny', ''],
			['a\nb\nc\nd', 'a\nc\nd\ne'],
			['1\n2\n3\n4\n5\n6', '6\n5\n4\n3\n2\n1'],
		]) {
			const d = diffLines(a, b);
			expect(apply(d, 'old')).toEqual(splitLines(a));
			expect(apply(d, 'new')).toEqual(splitLines(b));
		}
		expect(diffLines('same\n', 'same\n').every((l) => l.kind === 'same')).toBe(true);
	});

	it('gives up past the limit and still shows both texts', () => {
		const d = diffLines('a\nb\nc', 'x\ny\nz', 1);
		expect(apply(d, 'old')).toEqual(['a', 'b', 'c']);
		expect(apply(d, 'new')).toEqual(['x', 'y', 'z']);
	});

	it('colours git diff output', () => {
		expect(gitDiffKind('+++ b/x.lua')).toBe('meta');
		expect(gitDiffKind('@@ -1 +1 @@')).toBe('hunk');
		expect(gitDiffKind('+new')).toBe('add');
		expect(gitDiffKind('-old')).toBe('del');
		expect(gitDiffKind(' ctx')).toBe('same');
	});
});
