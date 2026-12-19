<script lang="ts">
	// A reply (quest-data.md 3.6): the text with token buttons, a preview that shows the links, and the byte counter
	// against its form's limit (tokens at their maximum length, before saylink injection).
	import { countReply, parseTemplate } from '../lib/questlint';

	let {
		text,
		form,
		readonly = false,
		help = '',
		onchange,
	}: { text: string; form: string | undefined; readonly?: boolean; help?: string; onchange: (t: string) => void } = $props();

	let area = $state<HTMLTextAreaElement | null>(null);
	const count = $derived(countReply(text, form));
	const pieces = $derived(parseTemplate(text).pieces);

	const TOKENS = ['{name}', '{cleanname}', '{race}', '{class}', '{npc}'];

	function insert(token: string) {
		const el = area;
		const at = el ? el.selectionStart : text.length;
		const end = el ? el.selectionEnd : text.length;
		const next = text.slice(0, at) + token + text.slice(end);
		onchange(next);
		queueMicrotask(() => {
			if (!el) return;
			el.focus();
			el.selectionStart = el.selectionEnd = at + token.length;
		});
	}

	function link() {
		const el = area;
		const sel = el ? text.slice(el.selectionStart, el.selectionEnd) : '';
		const phrase = sel || 'topic';
		insert(`{link:${phrase.replace(/([{}|])/g, '$1$1')}}`);
	}
</script>

<div class="reply">
	<textarea
		bind:this={area}
		rows="3"
		value={text}
		oninput={(e) => onchange((e.currentTarget as HTMLTextAreaElement).value)}
		{readonly}
		aria-label="reply"
		title={help}
	></textarea>
	{#if !readonly}
		<div class="row tokens">
			{#each TOKENS as t (t)}<button class="link" onclick={() => insert(t)}>{t}</button>{/each}
			<button class="link" onclick={link} title="a saylink: the player clicks it to say its text">{'{link:...}'}</button>
			<button class="link" onclick={() => insert('[')} title="[text] in a reply becomes a saylink when the server injects them">[ ]</button>
		</div>
	{/if}
	<div class="reply-meta">
		<span class={count.error || count.over ? 'bad' : 'muted'} data-testid="byte-counter">
			{#if count.error}
				{count.error}
			{:else}
				{count.bytes} / {count.limit} bytes{count.bytes !== count.literal ? ` (tokens at their longest; ${count.literal} as written)` : ''}{count.over ? ': too long' : ''}
			{/if}
		</span>
	</div>
	{#if !count.error && pieces.length}
		<div class="preview" aria-label="preview">
			{#each pieces as p, i (i)}
				{#if !p.token}{p.text}{:else if p.token === 'link' || p.token === 'silent'}<span class="saylink" title={`says "${p.text}"${p.token === 'silent' ? ' (silently)' : ''}`}>[{p.hasLabel ? p.label : p.text}]</span>{:else}<span class="token">&lt;{p.token}&gt;</span>{/if}
			{/each}
		</div>
	{/if}
</div>
