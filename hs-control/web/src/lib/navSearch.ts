export interface NavEntry {
	path: string;
	label: string;
}

export function searchNav(entries: readonly NavEntry[], query: string): NavEntry[] {
	const trimmed = query.trim().toLowerCase();
	if (!trimmed) return [...entries];
	return entries.filter((entry) =>
		entry.label.toLowerCase().includes(trimmed) || entry.path.toLowerCase().includes(trimmed),
	);
}

export function isTextEntryTarget(target: EventTarget | null): boolean {
	if (!target || typeof target !== 'object') return false;
	const element = target as unknown as {
		tagName?: unknown;
		isContentEditable?: unknown;
		getAttribute?: (name: string) => string | null;
	};
	const tag = typeof element.tagName === 'string' ? element.tagName.toUpperCase() : '';
	if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT') return true;
	if (element.isContentEditable === true) return true;
	if (typeof element.getAttribute !== 'function') return false;
	const editable = element.getAttribute('contenteditable')?.toLowerCase();
	return editable === '' || editable === 'true' || editable === 'plaintext-only' ||
		['textbox', 'searchbox', 'combobox'].includes(element.getAttribute('role')?.toLowerCase() ?? '');
}
