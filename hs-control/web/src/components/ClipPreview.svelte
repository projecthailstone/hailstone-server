<script lang="ts">
	import { onMount } from 'svelte';
	import { clipBlob, previewStart } from '../lib/clipViewer';

	let { file, start, playing }: { file: File; start: number; playing: boolean } = $props();
	let viewport: HTMLSpanElement;
	let video = $state<HTMLVideoElement>();
	let visible = $state(false);
	let ready = $state(false);
	let failed = $state(false);
	let url = $state('');

	onMount(() => {
		const observer = new IntersectionObserver(([entry]) => { visible = entry.isIntersecting; });
		observer.observe(viewport);
		return () => observer.disconnect();
	});

	// Only visible cards need a decoder or a URL. Ignore late reads after scrolling away.
	$effect(() => {
		if (!visible) return;
		let active = true;
		let local = '';
		failed = ready = false;
		void clipBlob(file).then(blob => {
			if (active) url = local = URL.createObjectURL(blob);
		}).catch(() => { if (active) failed = true; });
		return () => {
			active = false;
			if (local) URL.revokeObjectURL(local);
			url = '';
		};
	});

	$effect(() => {
		if (!video || !ready) return;
		video.currentTime = previewStart(start, video.duration);
	});
	$effect(() => {
		if (!video || !ready) return;
		if (playing) void video.play().catch(() => { /* Native controls remain available in the dialog. */ });
		else video.pause();
	});
</script>

<span class="viewport" bind:this={viewport}>
	{#if failed}
		Preview unavailable
	{:else if visible && url}
		<video src={url} muted loop playsinline preload="metadata" aria-hidden="true"
			bind:this={video} onloadedmetadata={() => ready = true} onerror={() => failed = true}></video>
	{/if}
</span>

<style>
	.viewport { display: grid; place-items: center; width: 100%; height: 10rem; }
	video { width: 100%; height: 10rem; object-fit: contain; }
</style>
