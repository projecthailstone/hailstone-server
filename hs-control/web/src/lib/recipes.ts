import type { ChangeSetRow, ContentItem, RowValues } from './api-types';

export const skills: Record<string, string> = {
	55: 'Fishing', 56: 'Make poison', 57: 'Tinkering', 58: 'Research', 59: 'Alchemy', 60: 'Baking',
	61: 'Tailoring', 63: 'Blacksmithing', 64: 'Fletching', 65: 'Brewing', 68: 'Jewelry making',
	69: 'Pottery', 75: 'Quest combines',
};

export const roles = {
	iscontainer: 'Container', componentcount: 'Component', successcount: 'Success',
	failcount: 'Failure', salvagecount: 'Salvage',
};
export const roleKeys = Object.keys(roles) as (keyof typeof roles)[];

export function entryDefaults(recipe: string, role: string) {
	const row: RowValues = { recipe_id: recipe };
	for (const key of roleKeys) row[key] = key === role ? '1' : '0';
	return row;
}

export function recipeProblems(table: string, row: RowValues) {
	const problems: Record<string, string> = {};
	function range(key: string, low: number, high: number) {
		const value = row[key] ?? '';
		if (!/^\d{1,19}$/.test(value) || Number(value) < low || Number(value) > high)
			problems[key] = `Enter a whole number from ${low} to ${high}.`;
	}
	range('id', 1, 2147483647);
	if (table === 'tradeskill_recipe') {
		if (!row.name?.trim()) problems.name = 'Enter a recipe name.';
		if ('tradeskill' in row && !Object.hasOwn(skills, row.tradeskill ?? '')) problems.tradeskill = 'Choose a tradeskill.';
		if ('must_learn' in row) {
			range('must_learn', 0, 63);
			if (![0,1,2,5,6].includes(Number(row.must_learn) & 15)) problems.must_learn = 'Unsupported learning flags.';
		}
		if ('learned_by_item_id' in row) range('learned_by_item_id', 0, 2147483647);
		for (const key of ['enabled', 'quest', 'replace_container', 'nofail']) if (key in row) range(key, 0, 1);
	} else {
		const container = Number(row.iscontainer) === 1;
		range('recipe_id', 1, 2147483647);
		range('item_id', container ? 0 : 1, 2147483647);
		for (const key of roleKeys) range(key, 0, key === 'iscontainer' ? 1 : key === 'componentcount' ? 10 : 127);
		const quantity = roleKeys.some((k) => k !== 'iscontainer' && Number(row[k]) > 0);
		if (container && quantity) problems.iscontainer = 'Put components and results on separate rows.';
		if (!container && !quantity) problems.componentcount ??= 'Enter a quantity or select a container.';
	}
	return problems;
}

// Overlay only the selected draft. A move must disappear from its old recipe and appear on its new one.
export function recipeEntries(recipe: string, published: ContentItem[], changes: ChangeSetRow[]) {
	const rows = new Map<string, ContentItem>();
	for (const item of published) if (item.key.id) rows.set(item.key.id, item);
	for (const change of changes) {
		const id = change.key.id;
		if (change.table !== 'tradeskill_recipe_entries' || !id) continue;
		rows.delete(id);
		const row = change.after;
		if (!row || Number(row.recipe_id) !== Number(recipe)) continue;
		rows.set(id, { ...row, key: change.key, label: row.item_id, draft: true });
	}
	return [...rows.values()];
}

export function describeEntry(row: ContentItem) {
	return roleKeys.filter((key) => Number(row[key]) > 0)
		.map((key) => key === 'iscontainer' ? roles[key] : `${roles[key]} × ${row[key]}`).join(', ');
}
