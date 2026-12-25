import { modelLinks } from './modelLinks';

// Follow each branch independently. Include the edge that returns to an ancestor
// table, but stop there. Distinct paths can reach the same table through siblings.
export function modelPaths(name: string): string[] {
	const paths: string[] = [];
	const ancestors = new Set<string>();

	function visit(model: string, prefix: string) {
		if (!Object.hasOwn(modelLinks, model)) return;
		const { table, links } = modelLinks[model];
		if (ancestors.has(table)) return;
		ancestors.add(table);
		for (const [edge, target] of Object.entries(links)) {
			const path = prefix + edge;
			paths.push(path);
			visit(target, path + '.');
		}
		ancestors.delete(table);
	}

	visit(name, '');
	return paths.sort();
}
