#!/usr/bin/env node

import { resolve } from 'node:path';

const args = process.argv.slice(2);

if (args.length !== 1 || !args[0]) {
  process.stderr.write('Usage: export-quest-api.mjs <zone-directory>\n');
  process.exit(1);
}

try {
  const { questApiIndex } = await import('./quest-api.mjs');
  const zoneDir = resolve(args[0]);
  const entries = await questApiIndex(zoneDir);

  if (!Array.isArray(entries)) {
    process.stderr.write('Error: incompatible checkout or corrupt index\n');
    process.exit(1);
  }

  if (entries.length === 0) {
    process.stderr.write('Error: no quest entries found in specified zone\n');
    process.exit(1);
  }

  if (entries.length > 20000) {
    process.stderr.write('Error: entry count exceeds 20000 limit\n');
    process.exit(1);
  }

  const json = JSON.stringify(entries) + '\n';

  if (Buffer.byteLength(json, 'utf8') > 4 * 1024 * 1024) {
    process.stderr.write('Error: output exceeds 4 MiB limit\n');
    process.exit(1);
  }

  process.stdout.write(json);
} catch {
  process.stderr.write('Error: failed to export quest API index\n');
  process.exit(1);
}
