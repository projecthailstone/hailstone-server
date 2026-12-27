<script lang="ts">
	import { href } from '../lib/router';
	import topics from 'virtual:operator-guide';

	let { slug }: { slug: string } = $props();
	let search = $state('');
	const terms = $derived(search.trim().toLowerCase().split(/\s+/));
	const results = $derived(topics.filter(({title, body}) => {
		const text = (title + ' ' + body).toLowerCase();
		return terms.every(term => text.includes(term));
	}));
	const selected = $derived(results.find(t => t.slug === slug) ?? results[0]);

	// Render an intentionally small subset of Markdown as escaped text.
	function plain(text: string) {
		return text.replace(/\[([^\]]+)\]\([^)]+\)/g, '$1').replaceAll('**', '').replaceAll('`', '');
	}
</script>

<h1>Operator guide</h1>
<p>From the server manual bundled with this build. The running services may use a different version.</p>
<label>Search topics <input type="search" bind:value={search} maxlength="100" /></label>
{#if selected}
	<div class="guide">
		<aside aria-label="Guide topics">
			{#each results as topic}
				<a href={href('/guide', { topic: topic.slug })} aria-current={topic === selected ? 'page' : undefined}>{topic.title}</a>
			{/each}
		</aside>
		<article class="panel">
			<h2>{selected.title}</h2>
			{#each selected.body.split(/^```[^\n]*$/m) as section, index}
				{#if index % 2}
					<pre>{section.trim()}</pre>
				{:else}
					{#each section.trim().split(/\n\s*\n/) as block}
						{#if block.startsWith('|')}
							<table><tbody>
								{#each block.split('\n').filter(line => !/^\|[ |:-]+$/.test(line)) as line, i}
									<tr>
										{#each line.split('|').slice(1, -1) as cell}
											{#if i === 0}<th>{plain(cell.trim())}</th>{:else}<td>{plain(cell.trim())}</td>{/if}
										{/each}
									</tr>
								{/each}
							</tbody></table>
						{:else if block}
							{#each block.split(/\n(?=\* )/) as part}<p>{plain(part)}</p>{/each}
						{/if}
					{/each}
				{/if}
			{/each}
		</article>
	</div>
{:else}
	<p role="status">No matching topics.</p>
{/if}

<style>
	.guide { display: grid; grid-template-columns: minmax(12rem, 1fr) minmax(0, 3fr); gap: 1rem; margin-top: 1rem; }
	aside { display: grid; align-content: start; overflow: auto; max-height: 68vh; }
	aside a { padding: .4rem .6rem; }
	aside a[aria-current] { font-weight: bold; background: var(--selected); color: var(--heading); }
	article { line-height: 1.55; overflow-wrap: anywhere; max-width: 80ch; overflow-x: auto; }
	pre { overflow-x: auto; }
	@media (max-width: 760px) { .guide { grid-template-columns: 100%; } aside { max-height: 25vh; } }
</style>
