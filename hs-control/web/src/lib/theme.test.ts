import { describe, expect, it } from 'vitest';
import css from '../palettes.css?raw';
import { knownTheme, themes } from './theme';

function palette(id: string): Record<string, string> {
	const body = css.match(new RegExp(`data-theme='${id}'\\] \\{([^}]*)\\}`))?.[1] ?? '';
	return Object.fromEntries([...body.matchAll(/--([a-z-]+): (#[0-9a-f]{6});/g)].map((m) => [m[1], m[2]]));
}

function luminance(hex: string): number {
	const [r, g, b] = [1, 3, 5].map((i) => {
		const c = parseInt(hex.slice(i, i + 2), 16) / 255;
		return c <= 0.03928 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4;
	});
	return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

function contrast(a: string, b: string): number {
	const [hi, lo] = [luminance(a), luminance(b)].sort((x, y) => y - x);
	return (hi + 0.05) / (lo + 0.05);
}

describe('palettes', () => {
	it.each(themes.map((t) => t.id))('%s keeps its text readable', (id) => {
		const c = palette(id);
		expect(Object.keys(c)).toHaveLength(17);
		for (const back of ['bg', 'panel']) {
			for (const text of ['text', 'muted', 'heading', 'accent', 'link', 'bad']) {
				expect(contrast(c[text], c[back]), `${text} on ${back}`).toBeGreaterThanOrEqual(4.5);
			}
			for (const text of ['ok', 'warn', 'faint', 'frame-border']) {
				expect(contrast(c[text], c[back]), `${text} on ${back}`).toBeGreaterThanOrEqual(3);
			}
		}
		expect(contrast(c.text, c.frame)).toBeGreaterThanOrEqual(4.5);
		expect(contrast(c['on-accent'], c.accent)).toBeGreaterThanOrEqual(4.5);
	});

	it('falls back to Midnight for an unknown name', () => {
		expect(knownTheme('nope')).toBe('midnight');
		expect(knownTheme(null)).toBe('midnight');
		expect(knownTheme('rose')).toBe('rose');
	});
});
