// node --experimental-strip-types utils/control/smoke/compare_models.mjs /path/to/models.json
// Supply the JSON response body from the beta's GET /api/v1/models.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { registerHooks } from 'node:module';
import { modelLinks, modelRoots } from '../../../hs-control/web/src/lib/modelLinks.ts';

if (process.argv.length !== 3) throw new Error('Provide the local beta models JSON file.');
const models = JSON.parse(readFileSync(process.argv[2], 'utf8'));
assert.ok(Array.isArray(models), 'Expected a models array');

// Resolve the application's extensionless TypeScript import without a bundler.
const pathsModule = new URL('../../../hs-control/web/src/lib/modelPaths.ts', import.meta.url);
const hooks = registerHooks({
	resolve(specifier, context, next) {
		if (context.parentURL === pathsModule.href && specifier === './modelLinks') specifier += '.ts';
		return next(specifier, context);
	},
});
const { modelPaths } = await import(pathsModule);
hooks.deregister();

const roots = new Map();
for (const { table, model_name: name, relationships } of models) {
	assert.ok(typeof table === 'string' && table && typeof name === 'string' && name, 'Missing model or table name');
	assert.ok(Array.isArray(relationships) && relationships.every(path => typeof path === 'string' && path),
		'Invalid relationships for ' + name);
	if (!relationships.length) continue;
	assert.ok(!roots.has(name), 'Duplicate model ' + name);
	roots.set(name, { table, relationships });
}
assert.ok(roots.size, 'No relationships found');
assert.deepEqual([...modelRoots].sort(), [...roots.keys()].sort(), 'Models with relationships differ');
let count = 0;
for (const [name, { table, relationships }] of roots) {
	assert.equal(modelLinks[name].table, table, 'Table for ' + name);
	const actual = modelPaths(name).sort();
	const expected = relationships.sort();
	assert.equal(actual.length, expected.length, 'Path count for ' + name);
	for (const [i, path] of expected.entries()) assert.equal(actual[i], path, name + ' sorted path ' + i);
	count += actual.length;
}
console.log('Matched ' + roots.size + ' models with relationships and ' + count + ' paths across ' + models.length + ' beta models.');
