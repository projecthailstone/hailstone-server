// The GUI's npm packages, vendored (docs/server/management.md, "Web GUI": offline build).
//
//   node tools/vendor.mjs list      the tarballs package-lock.json needs on the build platform (name, file, integrity)
//   node tools/vendor.mjs fetch     downloads them into vendor/ (needs the network; checks every integrity hash) and
//                                   removes tarballs the lock no longer names
//   node tools/vendor.mjs verify    checks that vendor/ holds exactly those tarballs, each with its integrity hash
//   node tools/vendor.mjs cache DIR fills an npm cache at DIR from vendor/ (no network), for `npm ci --offline`
//
// The build platform is linux x64 with glibc (the build image, hailstorm-server:24.04); HS_WEB_PLATFORMS adds others
// ("linux-arm64-glibc,linux-x64-musl"). Optional packages for any other platform are left out: npm ci skips them
// without fetching anything.
import { createHash } from 'node:crypto';
import { execFileSync } from 'node:child_process';
import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const vendorDir = join(root, 'vendor');
const lock = JSON.parse(readFileSync(join(root, 'package-lock.json'), 'utf8'));

const platforms = ['linux-x64-glibc', ...(process.env.HS_WEB_PLATFORMS ?? '').split(',').filter(Boolean)].map((p) => {
	const [os, cpu, libc] = p.split('-');
	return { os, cpu, libc };
});

// npm's own rule for os/cpu/libc lists: a "!x" entry excludes, otherwise the value must be listed.
function allows(list, value) {
	if (!list || list.length === 0 || value === undefined) return true;
	if (list.includes('!' + value)) return false;
	const positive = list.filter((v) => !v.startsWith('!'));
	return positive.length === 0 || positive.includes(value);
}

function needed() {
	const out = [];
	for (const [path, p] of Object.entries(lock.packages)) {
		if (!path || p.link || p.inBundle) continue;
		if (!p.resolved || !p.integrity) throw new Error(`${path} has no resolved URL or integrity in package-lock.json`);
		const fits = platforms.some((t) => allows(p.os, t.os) && allows(p.cpu, t.cpu) && allows(p.libc, t.libc));
		if (!fits) continue;
		const name = path.slice(path.lastIndexOf('node_modules/') + 'node_modules/'.length);
		const file = `${name.replace('/', '__')}-${p.version}.tgz`;
		if (!out.some((e) => e.file === file)) out.push({ name, version: p.version, file, url: p.resolved, integrity: p.integrity });
	}
	return out.sort((a, b) => a.file.localeCompare(b.file));
}

function integrityOk(bytes, integrity) {
	const [algo, want] = integrity.split(' ')[0].split(/-(.*)/s);
	return createHash(algo).update(bytes).digest('base64') === want;
}

const [cmd, arg] = process.argv.slice(2);
const list = needed();
if (cmd === 'list') {
	for (const e of list) console.log(`${e.name}@${e.version} ${e.file} ${e.integrity}`);
} else if (cmd === 'fetch') {
	mkdirSync(vendorDir, { recursive: true });
	for (const e of list) {
		const target = join(vendorDir, e.file);
		if (existsSync(target) && integrityOk(readFileSync(target), e.integrity)) continue;
		const res = await fetch(e.url);
		if (!res.ok) throw new Error(`${e.url}: HTTP ${res.status}`);
		const bytes = Buffer.from(await res.arrayBuffer());
		if (!integrityOk(bytes, e.integrity)) throw new Error(`${e.url}: integrity does not match package-lock.json`);
		writeFileSync(target, bytes);
		console.log(`fetched ${e.file}`);
	}
	const keep = new Set(list.map((e) => e.file));
	for (const f of readdirSync(vendorDir)) {
		if (f.endsWith('.tgz') && !keep.has(f)) {
			rmSync(join(vendorDir, f));
			console.log(`removed ${f}`);
		}
	}
	console.log(`${list.length} tarballs in vendor/`);
} else if (cmd === 'verify' || cmd === 'cache') {
	const problems = [];
	for (const e of list) {
		const target = join(vendorDir, e.file);
		if (!existsSync(target)) problems.push(`missing vendor/${e.file} (${e.name}@${e.version})`);
		else if (!integrityOk(readFileSync(target), e.integrity)) problems.push(`vendor/${e.file} does not match its integrity`);
	}
	const keep = new Set(list.map((e) => e.file));
	for (const f of existsSync(vendorDir) ? readdirSync(vendorDir) : []) {
		if (f.endsWith('.tgz') && !keep.has(f)) problems.push(`vendor/${f} is not in package-lock.json`);
	}
	if (problems.length) {
		console.error(problems.join('\n') + '\nRun `node tools/vendor.mjs fetch` (with the network) and commit vendor/.');
		process.exit(1);
	}
	if (cmd === 'cache') {
		if (!arg) throw new Error('cache needs a directory');
		mkdirSync(arg, { recursive: true });
		// one npm call for every tarball: `npm cache add` stores each by its integrity, which npm ci looks up first
		execFileSync('npm', ['cache', 'add', '--cache', arg, '--offline', ...list.map((e) => join(vendorDir, e.file))], {
			stdio: ['ignore', 'ignore', 'inherit'],
		});
	}
	console.log(`vendor/ holds the ${list.length} tarballs package-lock.json needs`);
} else {
	console.error('usage: node tools/vendor.mjs list|fetch|verify|cache DIR');
	process.exit(2);
}
