<script lang="ts">
	import { onMount } from 'svelte';
	import { api } from './state.svelte';
	import { ApiError } from './api';
	import { errorText } from './format';
	import { terrainPickRay } from './liveTerrain';

	let { host, zone, instance = 0, canPlace = false, actionBusy = false, placeKey = '', placementMode = false, onPlace }: {
		host: string; zone: string; instance?: number; canPlace?: boolean; actionBusy?: boolean; placeKey?: string; placementMode?: boolean;
		onPlace?: (position: {x: number; y: number; z: number}) => void | Promise<void>;
	} = $props();
	let canvas: HTMLCanvasElement;
	let status = $state('Terrain is not loaded.');
	let busy = $state(false);
	let triangles = $state(0);
	let gl: WebGLRenderingContext | null = null;
	let program: WebGLProgram | null = null;
	let buffer: WebGLBuffer | null = null;
	let loaded = $state(false);
	let vertexCount = 0;
	let center = [0, 0, 0];
	let radius = 0;
	let yaw = 0.72;
	let pitch = 0.65;
	let distance = 1200;
	let dragging = false;
	let lastX = 0;
	let lastY = 0;
	let dragOriginX = 0;
	let dragOriginY = 0;
	let dragPointerId: number | null = null;
	let dragMoved = false;
	let disposed = false;
	let contextGeneration = 0;

	function compile(type: number, source: string) {
		if (!gl) return null;
		const shader = gl.createShader(type);
		if (!shader) return null;
		gl.shaderSource(shader, source);
		gl.compileShader(shader);
		if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) { gl.deleteShader(shader); return null; }
		return shader;
	}

	function initialize() {
		gl = canvas.getContext('webgl', {antialias: true, alpha: false});
		if (!gl) { status = 'This browser does not provide WebGL for terrain preview.'; return; }
		const vs = compile(gl.VERTEX_SHADER, `
			attribute vec3 a_position;
			uniform vec3 u_center;
			uniform float u_yaw, u_pitch, u_distance, u_aspect, u_radius;
			varying float v_height;
			void main() {
				vec3 d = a_position - u_center;
				v_height = clamp(0.5 + 0.5 * d.z / max(u_radius, 1.0), 0.0, 1.0);
				vec3 right = vec3(-sin(u_yaw), cos(u_yaw), 0.0);
				vec3 eye = vec3(cos(u_pitch)*cos(u_yaw), cos(u_pitch)*sin(u_yaw), sin(u_pitch));
				vec3 up = vec3(-sin(u_pitch)*cos(u_yaw), -sin(u_pitch)*sin(u_yaw), cos(u_pitch));
				float x = dot(d, right), y = dot(d, up), z = u_distance - dot(d, eye);
				float n = max(1.0, u_distance - u_radius - 1.0), f = max(10000.0, u_distance + u_radius + 1.0), scale = 1.25;
				gl_Position = vec4(x*scale/u_aspect, y*scale, ((f+n)/(f-n))*z - (2.0*f*n)/(f-n), z);
			}`);
		const fs = compile(gl.FRAGMENT_SHADER, 'precision mediump float; varying float v_height; void main(){ gl_FragColor=vec4(vec3(0.42,0.58,0.46)*(0.45+v_height),1.0); }');
		if (!vs || !fs) { status = 'The terrain preview renderer could not compile.'; return; }
		program = gl.createProgram();
		if (!program) { status = 'The terrain preview renderer could not initialize.'; return; }
		gl.attachShader(program, vs); gl.attachShader(program, fs); gl.linkProgram(program);
		gl.deleteShader(vs); gl.deleteShader(fs);
		if (!gl.getProgramParameter(program, gl.LINK_STATUS)) { status = 'The terrain preview renderer could not link.'; program = null; return; }
		buffer = gl.createBuffer(); gl.enable(gl.DEPTH_TEST); gl.depthFunc(gl.LEQUAL); gl.disable(gl.CULL_FACE);
	}

	function draw() {
		if (!gl || gl.isContextLost() || !program || !buffer || !loaded) return;
		const w = Math.max(1, Math.floor(canvas.clientWidth * devicePixelRatio));
		const h = Math.max(1, Math.floor(canvas.clientHeight * devicePixelRatio));
		if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; }
		gl.viewport(0, 0, w, h); gl.clearColor(0.075, 0.09, 0.11, 1); gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
		gl.useProgram(program); gl.bindBuffer(gl.ARRAY_BUFFER, buffer);
		const attribute = gl.getAttribLocation(program, 'a_position'); gl.enableVertexAttribArray(attribute); gl.vertexAttribPointer(attribute, 3, gl.FLOAT, false, 0, 0);
		gl.uniform3f(gl.getUniformLocation(program, 'u_center'), center[0], center[1], center[2]);
		gl.uniform1f(gl.getUniformLocation(program, 'u_yaw'), yaw); gl.uniform1f(gl.getUniformLocation(program, 'u_pitch'), pitch);
		gl.uniform1f(gl.getUniformLocation(program, 'u_distance'), distance); gl.uniform1f(gl.getUniformLocation(program, 'u_aspect'), w / h);
		gl.uniform1f(gl.getUniformLocation(program, 'u_radius'), radius);
		gl.drawArrays(gl.TRIANGLES, 0, vertexCount);
	}

	async function load() {
		if (busy || loaded) return;
		if (!gl || gl.isContextLost() || !program || !buffer) { status = 'This browser could not initialize the terrain preview renderer.'; return; }
		const target = { host, zone, instance_id: String(instance) };
		busy = true; status = 'Reading collision terrain from the selected running zone…';
		const generation = contextGeneration;
		try {
			let offset = 0, total = -1;
			let minX = Infinity, minY = Infinity, minZ = Infinity, maxX = -Infinity, maxY = -Infinity, maxZ = -Infinity;
			while (!disposed && (total < 0 || offset < total)) {
				const requestCount = total < 0 ? 3000 : Math.min(3000, total - offset);
				let page: {offset:number;total:number;vertices:number[]} | null = null;
				for (let attempt = 0; attempt < 5 && !page && !disposed; attempt++) {
					try {
						page = await api.call<{offset:number;total:number;vertices:number[]}>('GET live/map-geometry', {
							query: {...target, offset: String(offset), count: String(requestCount)},
						});
					} catch (error) {
						if (!(error instanceof ApiError) || error.status !== 409 || error.code !== 'busy' || attempt === 4) throw error;
						await new Promise(resolve => setTimeout(resolve, 100 * (attempt + 1)));
					}
				}
				if (disposed) return;
				if (generation !== contextGeneration || !gl || gl.isContextLost())
					throw new Error('The graphics context was lost while loading terrain.');
				if (!page) throw new Error('The zone did not return a collision chunk.');
				if (page.offset !== offset || !Number.isSafeInteger(page.total) || page.total <= offset ||
					!Array.isArray(page.vertices) || page.vertices.length === 0 || page.vertices.length % 9 !== 0)
					throw new Error('The zone returned an invalid or incomplete collision chunk.');
				if (total < 0) {
					total = page.total;
					vertexCount = total * 3;
					gl.bindBuffer(gl.ARRAY_BUFFER, buffer);
					if (gl.isContextLost()) throw new Error('The graphics context was lost while loading terrain.');
					gl.getError();
					gl.bufferData(gl.ARRAY_BUFFER, total * 9 * Float32Array.BYTES_PER_ELEMENT, gl.STATIC_DRAW);
					if (gl.isContextLost() || gl.getError() !== gl.NO_ERROR) throw new Error('The terrain is too large for this browser graphics device.');
				}
				if (page.total !== total) throw new Error('The collision map changed before all chunks arrived.');
				const vertices = new Float32Array(page.vertices);
				gl.bindBuffer(gl.ARRAY_BUFFER, buffer);
				gl.bufferSubData(gl.ARRAY_BUFFER, offset * 9 * Float32Array.BYTES_PER_ELEMENT, vertices);
				if (gl.isContextLost() || gl.getError() !== gl.NO_ERROR) throw new Error('The browser graphics device could not upload the next terrain chunk.');
				for (let i = 0; i < vertices.length; i += 3) {
					minX = Math.min(minX, vertices[i]); maxX = Math.max(maxX, vertices[i]);
					minY = Math.min(minY, vertices[i + 1]); maxY = Math.max(maxY, vertices[i + 1]);
					minZ = Math.min(minZ, vertices[i + 2]); maxZ = Math.max(maxZ, vertices[i + 2]);
				}
				offset += vertices.length / 9; triangles = offset;
				status = `Loaded ${offset.toLocaleString()} of ${total.toLocaleString()} collision triangles…`;
			}
			center = [(minX + maxX) / 2, (minY + maxY) / 2, (minZ + maxZ) / 2];
			radius = Math.hypot(maxX - minX, maxY - minY, maxZ - minZ) / 2;
			distance = Math.max(100, Math.hypot(maxX - minX, maxY - minY, maxZ - minZ) * 1.35);
			if (generation !== contextGeneration || !gl || gl.isContextLost())
				throw new Error('The graphics context was lost while loading terrain.');
			if (disposed) return;
			loaded = true;
			status = `Terrain loaded: ${triangles.toLocaleString()} collision triangles. Drag to orbit; scroll to zoom.`;
			draw();
		} catch (error) {
			if (disposed) return;
			loaded = false; vertexCount = 0; triangles = 0; status = errorText(error);
		}
		finally { busy = false; }
	}

	function pointerDown(event: PointerEvent) {
		if (event.button !== 0 || !event.isPrimary) return;
		dragging = true; dragMoved = false; lastX = dragOriginX = event.clientX; lastY = dragOriginY = event.clientY;
		dragPointerId = event.pointerId;
		canvas.setPointerCapture(event.pointerId);
	}
	function pointerMove(event: PointerEvent) {
		if (!dragging || event.pointerId !== dragPointerId) return;
		if (Math.hypot(event.clientX - dragOriginX, event.clientY - dragOriginY) > 3) dragMoved = true;
		yaw += (event.clientX - lastX) * 0.008; pitch = Math.max(0.08, Math.min(1.48, pitch - (event.clientY - lastY) * 0.008));
		lastX = event.clientX; lastY = event.clientY; draw();
	}
	async function pointerUp(event: PointerEvent) {
		if (!dragging || event.pointerId !== dragPointerId) return;
		const click = !dragMoved && Math.hypot(event.clientX - dragOriginX, event.clientY - dragOriginY) <= 3;
		dragging = false; dragPointerId = null;
		if (!click || !loaded || !canPlace || busy) return;
		if (actionBusy) { status = 'A live NPC action is still in progress. Wait for it to finish before placing another move.'; return; }
		const selectedKey = placeKey;
		const rect = canvas.getBoundingClientRect();
		const ray = terrainPickRay(event.clientX, event.clientY, rect, center, yaw, pitch, distance, radius);
		if (!ray) { status = 'Could not form a valid terrain-pick ray.'; return; }
		busy = true; status = 'Picking the collision surface…';
		try {
			let result: {position:number[]} | null = null;
			for (let attempt = 0; attempt < 5 && !result; attempt++) {
				if (disposed) return;
				if (actionBusy) { status = 'A live NPC action started while the terrain point was being picked. Wait for it to finish.'; return; }
				if (!canPlace || selectedKey !== placeKey) { status = 'The selected NPC changed. Select it again before placing.'; return; }
				try {
					result = await api.call<{position:number[]}>('POST live/map-pick', {
						body: {host, zone, instance_id: instance, ...ray},
					});
				} catch (error) {
					if (!(error instanceof ApiError) || error.status !== 409 || error.code !== 'busy' || attempt === 4) throw error;
					await new Promise(resolve => setTimeout(resolve, 100 * (attempt + 1)));
				}
			}
			if (disposed) return;
			if (actionBusy) { status = 'A live NPC action started while the terrain point was being picked. Wait for it to finish.'; return; }
			if (!canPlace || selectedKey !== placeKey) { status = 'The selected NPC changed. Select it again before placing.'; return; }
			if (!result || !Array.isArray(result.position) || result.position.length !== 3 || !result.position.every(Number.isFinite))
				throw new Error('The zone returned an invalid terrain point.');
			const position = {x: result.position[0], y: result.position[1], z: result.position[2]};
			status = `Terrain point X ${position.x.toFixed(2)}, Y ${position.y.toFixed(2)}, Z ${position.z.toFixed(2)} selected.`;
			await onPlace?.(position);
		} catch (error) {
			if (!disposed) status = errorText(error);
		} finally { busy = false; }
	}
	function wheel(event: WheelEvent) { if (!loaded) return; event.preventDefault(); distance = Math.max(40, Math.min(200000, distance * Math.exp(event.deltaY * 0.001))); draw(); }

	onMount(() => {
		initialize();
		const observer = new ResizeObserver(draw);
		observer.observe(canvas);
		const lost = (event: Event) => {
			event.preventDefault(); contextGeneration++;
			loaded = false; vertexCount = 0; triangles = 0;
			status = 'The graphics context was lost. Waiting for it to return…';
		};
		const restored = () => {
			contextGeneration++; program = null; buffer = null; initialize();
			status = gl && program && buffer ? 'Terrain is not loaded.' : 'The terrain preview renderer could not be restored.';
		};
		canvas.addEventListener('webglcontextlost', lost);
		canvas.addEventListener('webglcontextrestored', restored);
		return () => {
			disposed = true; observer.disconnect();
			canvas.removeEventListener('webglcontextlost', lost);
			canvas.removeEventListener('webglcontextrestored', restored);
			if (gl && buffer) gl.deleteBuffer(buffer); if (gl && program) gl.deleteProgram(program);
		};
	});
</script>

<section class="terrain" aria-label="Live 3D collision terrain">
	<div class="tools"><button onclick={load} disabled={busy || loaded}>{busy ? 'Working…' : loaded ? 'Terrain loaded' : 'Load 3D collision terrain'}</button><span role="status">{status}</span></div>
	{#if loaded && canPlace}<p class="hint">{placementMode ? 'Click the terrain to set the draft placement coordinates.' : 'Click the terrain to move the selected live NPC.'} Drag to orbit.</p>{/if}
	<canvas bind:this={canvas} aria-label="3D zone collision terrain" onpointerdown={pointerDown} onpointermove={pointerMove} onpointerup={pointerUp} onpointercancel={() => { dragging = false; dragPointerId = null; }} onwheel={wheel}></canvas>
</section>

<style>
	.terrain { margin: 1rem 0; border: 1px solid var(--line); border-radius: 0.5rem; overflow: hidden; }
	.tools { display: flex; align-items: center; gap: 0.8rem; padding: 0.6rem; flex-wrap: wrap; }
	.tools span { color: var(--muted); }
	canvas { display: block; width: 100%; height: min(65vh, 620px); touch-action: none; background: var(--map); }
</style>
