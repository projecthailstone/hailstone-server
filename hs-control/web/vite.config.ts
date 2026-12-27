import operatorGuide from './tools/operator-guide.mjs';
import questApi from './tools/quest-api.mjs';
import serverDir from './tools/server-dir.mjs';
import { svelte } from '@sveltejs/vite-plugin-svelte';
import { defineConfig } from 'vitest/config';

// hs-control serves index.html and assets/ (management.md, "Web GUI"); the build output directory is given by the
// CMake build (tools/build.cmake). Everything is bundled: the GUI works through a tunnel with no internet.
export default defineConfig({
	plugins: [operatorGuide(), questApi(), svelte()],
	resolve: { alias: { '@server': serverDir } },
	base: '/',
	build: {
		assetsDir: 'assets',
		sourcemap: false,
		target: 'es2022',
		// no inline <script> or data: URLs: hs-control's CSP is script-src 'self'
		modulePreload: { polyfill: false },
		assetsInlineLimit: 0,
	},
	test: {
		environment: 'node',
		include: ['src/**/*.test.ts'],
		css: { include: /palettes\.css/ }, // theme.test.ts reads it
	},
});
