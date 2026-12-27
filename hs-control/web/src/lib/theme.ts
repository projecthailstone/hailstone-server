// The dashboard's colour palette: Hailstone client's (src/palettes.css), picked per browser. Only the palette's name
// is stored, and only once one is picked.
export const themes = [
	{ id: 'midnight', label: 'Midnight' },
	{ id: 'charcoal', label: 'Charcoal' },
	{ id: 'daylight', label: 'Daylight' },
	{ id: 'contrast', label: 'High contrast' },
	{ id: 'ember', label: 'Ember' },
	{ id: 'verdant', label: 'Verdant' },
	{ id: 'amethyst', label: 'Amethyst' },
	{ id: 'rose', label: 'Rose' },
] as const;

const key = 'hs-control.theme';

export function knownTheme(id: string | null | undefined): string {
	return themes.find((t) => t.id === id)?.id ?? themes[0].id;
}

export function readTheme(): string {
	try {
		return knownTheme(localStorage.getItem(key));
	} catch {
		return themes[0].id; // storage refused
	}
}

export function applyTheme(id: string): void {
	document.documentElement.dataset.theme = knownTheme(id);
}

export function pickTheme(id: string): void {
	applyTheme(id);
	try {
		localStorage.setItem(key, knownTheme(id));
	} catch {
		// it lasts until the page is reloaded
	}
}
