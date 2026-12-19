// Svelte's own settings (svelte-check reads them too).
export default {
	compilerOptions: {
		// no inline styles or scripts: the page runs under hs-control's CSP (default-src 'self')
		css: 'external',
	},
};
