<script lang="ts">
	// A rule's conditions or actions as typed rows (quest-data.md 9): the kind, its form, its arguments drawn from the
	// kind registry (quest-data:schema), pickers for ids that name content, a reply editor for replies, and each
	// row's problems as the compiler would report them. Changes go up through `onchange` (the page owns the quest).
	import RefPicker from './RefPicker.svelte';
	import ReplyEditor from './ReplyEditor.svelte';
	import { argsShown, findKind, newStep, stepProblems, withForm, type QuestSchema } from '../lib/questkinds';
	import { stepLine, type Step } from '../lib/questdoc';

	let {
		steps,
		condition,
		schema,
		readonly = false,
		max,
		onchange,
	}: { steps: Step[]; condition: boolean; schema: QuestSchema; readonly?: boolean; max: number; onchange: (s: Step[]) => void } = $props();

	const kinds = $derived(condition ? schema.conditions : schema.actions);
	let adding = $state('');

	function set(i: number, s: Step) {
		const next = [...steps];
		next[i] = s;
		onchange(next);
	}

	function arg(i: number, name: string, v: unknown) {
		const s: Step = { ...steps[i] };
		if (v === undefined) delete s[name];
		else s[name] = v;
		set(i, s);
	}

	function move(i: number, d: number) {
		const next = [...steps];
		const [s] = next.splice(i, 1);
		next.splice(i + d, 0, s);
		onchange(next);
	}

	function remove(i: number) {
		onchange(steps.filter((_, j) => j !== i));
	}

	function add() {
		const k = findKind(schema, condition, adding || kinds[0]?.name);
		if (k) onchange([...steps, newStep(k)]);
	}

	function changeKind(i: number, name: string) {
		const k = findKind(schema, condition, name);
		if (k) set(i, newStep(k));
	}

	function numberOf(s: string): number | undefined {
		const t = s.trim();
		return t === '' ? undefined : Number(t);
	}

	function scalar(v: unknown, s: string): unknown {
		// keeps the value's type: a whole number stays a number when it still reads as one
		if (typeof v === 'number' && /^-?\d+$/.test(s.trim())) return Number(s.trim());
		return s;
	}

	function rawEdit(i: number, text: string) {
		try {
			const v = JSON.parse(text);
			if (v && typeof v === 'object' && typeof v.kind === 'string') set(i, v as Step);
		} catch {
			// kept until it parses
		}
	}
</script>

<ol class="steps">
	{#each steps as s, i (i)}
		{@const k = findKind(schema, condition, s.kind)}
		{@const problems = stepProblems(schema, condition, s)}
		<li class="step" class:has-problem={problems.length > 0}>
			<div class="row">
				<select value={s.kind} onchange={(e) => changeKind(i, (e.currentTarget as HTMLSelectElement).value)} disabled={readonly} aria-label="kind">
					{#if !k}<option value={s.kind}>{s.kind} (unknown)</option>{/if}
					{#each kinds as kd (kd.name)}<option value={kd.name}>{kd.label}</option>{/each}
				</select>
				{#if k && k.forms.length}
					<select
						value={String(s.form ?? '')}
						onchange={(e) => set(i, withForm(k, s, (e.currentTarget as HTMLSelectElement).value))}
						disabled={readonly}
						aria-label="form"
					>
						{#each k.forms as f (f)}<option value={f}>{f}</option>{/each}
					</select>
				{/if}
				{#if condition}
					<label><input type="checkbox" checked={s.not === true} onchange={(e) => arg(i, 'not', (e.currentTarget as HTMLInputElement).checked || undefined)} disabled={readonly} /> not</label>
				{/if}
				<span class="grow"></span>
				{#if !readonly}
					<button class="link" onclick={() => move(i, -1)} disabled={i === 0} title="earlier">up</button>
					<button class="link" onclick={() => move(i, 1)} disabled={i === steps.length - 1} title="later">down</button>
					<button class="link" onclick={() => remove(i)}>remove</button>
				{/if}
			</div>
			{#if k}
				<div class="args">
					{#each argsShown(k, s) as a (a.name)}
						<label class="arg" class:wide={a.type === 'template'}>
							<span class="muted">{a.label}</span>
							{#if a.type === 'template'}
								<ReplyEditor
									text={typeof s[a.name] === 'string' ? (s[a.name] as string) : ''}
									form={s.form as string | undefined}
									{readonly}
									help={schema.templateHelp}
									onchange={(t) => arg(i, a.name, t)}
								/>
							{:else if a.ref && a.type === 'integer'}
								<RefPicker value={s[a.name]} ref={a.ref} label={a.label} {readonly} onchange={(v) => arg(i, a.name, v)} />
							{:else if a.type === 'integer' || a.type === 'number'}
								<input
									type="number"
									step={a.type === 'number' ? 'any' : '1'}
									value={typeof s[a.name] === 'number' ? String(s[a.name]) : ''}
									oninput={(e) => arg(i, a.name, numberOf((e.currentTarget as HTMLInputElement).value))}
									{readonly}
								/>
							{:else if a.type === 'boolean'}
								<input type="checkbox" checked={s[a.name] === true} onchange={(e) => arg(i, a.name, (e.currentTarget as HTMLInputElement).checked)} disabled={readonly} />
							{:else if a.type === 'enum'}
								<select value={String(s[a.name] ?? '')} onchange={(e) => arg(i, a.name, (e.currentTarget as HTMLSelectElement).value)} disabled={readonly}>
									{#each a.values ?? [] as v (v)}<option value={v}>{v}</option>{/each}
								</select>
							{:else if a.type === 'intlist'}
								<input
									value={Array.isArray(s[a.name]) ? (s[a.name] as unknown[]).join(', ') : ''}
									oninput={(e) => arg(i, a.name, (e.currentTarget as HTMLInputElement).value.split(/[\s,]+/).filter(Boolean).map(Number))}
									placeholder={`${a.countMin}-${a.countMax} ${a.ref ?? ''} ids, comma separated`}
									{readonly}
								/>
							{:else if a.type === 'target'}
								<input
									value={s[a.name] === undefined ? '' : String(s[a.name])}
									oninput={(e) => {
										const t = (e.currentTarget as HTMLInputElement).value.trim();
										arg(i, a.name, t === 'self' || t === '' || !/^\d+$/.test(t) ? t || undefined : Number(t));
									}}
									placeholder="self or an id"
									{readonly}
								/>
							{:else if a.type === 'scalar'}
								<span class="row">
									<input value={s[a.name] === undefined ? '' : String(s[a.name])} oninput={(e) => arg(i, a.name, scalar(s[a.name], (e.currentTarget as HTMLInputElement).value))} {readonly} />
									<select
										aria-label="value type"
										value={typeof s[a.name] === 'number' ? 'number' : 'text'}
										onchange={(e) => {
											const v = s[a.name];
											arg(i, a.name, (e.currentTarget as HTMLSelectElement).value === 'number' ? Number(v ?? 0) || 0 : String(v ?? ''));
										}}
										disabled={readonly}
									>
										<option value="text">text</option>
										<option value="number">number</option>
									</select>
								</span>
							{:else}
								<input
									value={typeof s[a.name] === 'string' ? (s[a.name] as string) : ''}
									oninput={(e) => arg(i, a.name, (e.currentTarget as HTMLInputElement).value)}
									maxlength={a.maxLength}
									{readonly}
								/>
							{/if}
						</label>
					{/each}
				</div>
			{:else}
				<textarea class="mono" rows="2" value={stepLine(s)} onchange={(e) => rawEdit(i, (e.currentTarget as HTMLTextAreaElement).value)} {readonly} aria-label="step JSON"></textarea>
			{/if}
			{#each problems as p (p)}<p class="bad problem">{p}</p>{/each}
		</li>
	{/each}
</ol>
{#if !readonly}
	<div class="row">
		<select bind:value={adding} aria-label={condition ? 'condition kind' : 'action kind'}>
			{#each kinds as kd (kd.name)}<option value={kd.name}>{kd.label}</option>{/each}
		</select>
		<button onclick={add} disabled={steps.length >= max}>Add {condition ? 'condition' : 'action'}</button>
		{#if steps.length >= max}<span class="muted">at most {max}</span>{/if}
	</div>
{/if}
