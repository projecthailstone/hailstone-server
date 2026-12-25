import { expect, it } from 'vitest';
import { clipBlob, clipSettings, isNimbus, matchesClip, previewStart } from './clipViewer';

it('restores only the supported clip modes, query length and spell options', () => {
	expect(clipSettings({ kind: 'spell', q: 'frost', nimbus: 'true' }))
		.toEqual({ kind: 'spell', query: 'frost', nimbus: true, start: 3 });
	expect(clipSettings({ kind: 'spell', startVideoTime: '0' }).start).toBe(0);
	for (const kind of ['player', 'emitter']) {
		expect(clipSettings({ kind, q: '42', nimbus: 'true', startVideoTime: '3' }))
			.toEqual({ kind, query: '42', nimbus: false, start: 0 });
	}
	expect(clipSettings({ kind: 'bad', q: 'secret' }).kind).toBe('item');
	expect(clipSettings({ kind: 'spell', q: 'a'.repeat(150) }).query).toHaveLength(100);
});

it('recognizes all 146 nimbus IDs without filling gaps', () => {
	expect(Array.from({ length: 1000 }, (_, i) => i).filter(isNimbus)).toHaveLength(146);
	expect([368, 369, 550, 673].every(isNimbus)).toBe(true);
	expect([42, 370, 549, 551, 674].some(isNimbus)).toBe(false);
});

it('matches complete spell name phrases, IDs and clip labels', () => {
	const names = 'winter frost\nsolar flare';
	expect(matchesClip('spell animation 42', names, ' WINTER FRO ')).toBe(true);
	expect(matchesClip('spell animation 42', names, 'frost solar')).toBe(false);
	expect(matchesClip('player animation 42', '', 'player 42')).toBe(true);
	expect(matchesClip('emitter 42', '', '42')).toBe(true);
});

it('never seeks to or beyond the end of a short clip', () => {
	for (const seconds of [0, 2, 3, NaN, Infinity]) expect(previewStart(3, seconds)).toBe(0);
	expect(previewStart(3, 3.1)).toBe(3);
	expect(previewStart(0, 12)).toBe(0);
});

it('checks MP4 type bytes before exposing a local video blob', async () => {
	await expect(clipBlob(new File(['invalid'], '42.mp4'))).rejects.toThrow('Cannot read');
	const file = new File(['0000ftypisom'], '42.mp4');
	expect((await clipBlob(file)).type).toBe('video/mp4');
});
