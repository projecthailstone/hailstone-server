// The kind registry as the editors use it (quest-data.md section 9: "world quest-data:schema prints it as JSON
// Schema; the GUI draws the forms from it"). readSchema turns GET quest-data/schema (common/quest_data_kinds.cpp
// SchemaJson) into one entry per condition and action kind: its label, forms (the default first), and arguments with
// their types, ranges, references and the forms they belong to. stepProblems checks a step against it as the
// compiler does (types, ranges, required and refused arguments, unknown ones); the server still decides.
import type { Step } from './questdoc';
import { ARG_KEY_ORDER, utf8Bytes } from './questdoc';

export type ArgType = 'integer' | 'number' | 'boolean' | 'string' | 'name' | 'template' | 'enum' | 'scalar' | 'intlist' | 'target';

/** When an argument is required or refused: by the step's form (x-forms) or, for qglobal, by its op. */
interface ArgRule {
	on: string; // "form" or "op"
	values: string[];
	whenIn: 'required' | 'refused' | 'optional';
	whenOut: 'required' | 'refused' | 'optional';
}

export interface ArgDesc {
	name: string;
	label: string;
	type: ArgType;
	min?: number;
	max?: number;
	minLength?: number;
	maxLength?: number;
	values?: string[];
	ref?: string; // item, faction, spell, task, npc_type
	forms?: string[];
	countMin?: number;
	countMax?: number;
	required: boolean; // in the kind's required list
	rules: ArgRule[];
}

export interface KindDesc {
	name: string;
	condition: boolean;
	label: string;
	forms: string[]; // the default first; [] when the kind has none
	args: ArgDesc[]; // in ARG_KEY_ORDER
}

export interface QuestSchema {
	conditions: KindDesc[];
	actions: KindDesc[];
	templateHelp: string;
}

type J = Record<string, unknown>;

function obj(v: unknown): J {
	return typeof v === 'object' && v !== null && !Array.isArray(v) ? (v as J) : {};
}

function strings(v: unknown): string[] {
	return Array.isArray(v) ? v.filter((x): x is string => typeof x === 'string') : [];
}

function argOf(name: string, s: J, required: boolean): ArgDesc {
	const a: ArgDesc = { name, label: String(s['x-label'] ?? name), type: 'string', required, rules: [] };
	if (typeof s['x-ref'] === 'string') a.ref = s['x-ref'];
	if (Array.isArray(s['x-forms'])) a.forms = strings(s['x-forms']);
	const one = Array.isArray(s.oneOf) ? (s.oneOf as unknown[]).map(obj) : null;
	if (s.$ref === '#/$defs/template') a.type = 'template';
	else if (Array.isArray(s.enum)) {
		a.type = 'enum';
		a.values = strings(s.enum);
	} else if (one && one.some((o) => o.const === 'self')) {
		a.type = 'target';
		const id = one.find((o) => o.type === 'integer') ?? {};
		a.min = id.minimum as number;
		a.max = id.maximum as number;
	} else if (one) {
		a.type = 'scalar';
		const st = one.find((o) => o.type === 'string') ?? {};
		const it = one.find((o) => o.type === 'integer') ?? {};
		a.maxLength = st.maxLength as number;
		a.min = it.minimum as number;
		a.max = it.maximum as number;
	} else if (s.type === 'integer' || s.type === 'number') {
		a.type = s.type;
		a.min = s.minimum as number;
		a.max = s.maximum as number;
	} else if (s.type === 'boolean') a.type = 'boolean';
	else if (s.type === 'array') {
		a.type = 'intlist';
		a.countMin = s.minItems as number;
		a.countMax = s.maxItems as number;
		const it = obj(s.items);
		a.min = it.minimum as number;
		a.max = it.maximum as number;
	} else if (typeof s.pattern === 'string') a.type = 'name';
	else {
		a.type = 'string';
		a.minLength = s.minLength as number;
		a.maxLength = s.maxLength as number;
	}
	return a;
}

function rank(name: string): number {
	const i = ARG_KEY_ORDER.indexOf(name);
	return i < 0 ? ARG_KEY_ORDER.length : i;
}

function kindOf(name: string, condition: boolean, s: J): KindDesc {
	const props = obj(s.properties);
	const required = strings(s.required);
	const form = obj(props.form);
	const forms = strings(form.enum);
	const def = typeof form.default === 'string' ? form.default : forms[0];
	const ordered = def ? [def, ...forms.filter((f) => f !== def)] : forms;
	const args: ArgDesc[] = [];
	for (const [k, v] of Object.entries(props)) {
		if (k === 'kind' || k === 'form' || k === 'not') continue;
		args.push(argOf(k, obj(v), required.includes(k)));
	}
	// allOf: {if: {properties: {form|op: {enum}}}, then: {required}|{not: {required}}, else: ...}
	for (const r of Array.isArray(s.allOf) ? (s.allOf as unknown[]).map(obj) : []) {
		const ifp = obj(obj(r.if).properties);
		const on = Object.keys(ifp)[0];
		if (!on) continue;
		const values = strings(obj(ifp[on]).enum);
		const effect = (branch: J, arg: string): ArgRule['whenIn'] | null => {
			if (strings(branch.required).includes(arg)) return 'required';
			if (strings(obj(branch.not).required).includes(arg)) return 'refused';
			return null;
		};
		const names = new Set([...strings(obj(r.then).required), ...strings(obj(obj(r.then).not).required), ...strings(obj(r.else).required), ...strings(obj(obj(r.else).not).required)]);
		for (const n of names) {
			const a = args.find((x) => x.name === n);
			if (!a) continue;
			a.rules.push({ on, values, whenIn: effect(obj(r.then), n) ?? 'optional', whenOut: effect(obj(r.else), n) ?? 'optional' });
		}
	}
	args.sort((a, b) => rank(a.name) - rank(b.name) || (a.name < b.name ? -1 : 1));
	return { name, condition, label: String(s['x-label'] ?? name), forms: ordered, args };
}

/** GET quest-data/schema as the editors' kind table (kinds in registry order). */
export function readSchema(schema: unknown): QuestSchema {
	const defs = obj(obj(schema).$defs);
	const list = (which: 'condition' | 'action') =>
		(Array.isArray(obj(defs[which]).oneOf) ? (obj(defs[which]).oneOf as unknown[]) : [])
			.map((r) => String(obj(r).$ref ?? '').replace('#/$defs/', ''))
			.filter((id) => id.startsWith(`${which}.`) && id in defs)
			.map((id) => kindOf(id.slice(which.length + 1), which === 'condition', obj(defs[id])));
	return { conditions: list('condition'), actions: list('action'), templateHelp: String(obj(defs.template)['x-label'] ?? '') };
}

export function findKind(schema: QuestSchema, condition: boolean, name: string): KindDesc | undefined {
	return (condition ? schema.conditions : schema.actions).find((k) => k.name === name);
}

/** Whether an argument is required, optional or refused for this step (its form, its op). */
export function argState(a: ArgDesc, step: Step): 'required' | 'optional' | 'refused' {
	let state: 'required' | 'optional' | 'refused' = a.required ? 'required' : 'optional';
	for (const r of a.rules) {
		const v = step[r.on];
		const s = typeof v === 'string' && r.values.includes(v) ? r.whenIn : r.whenOut;
		if (s === 'refused') return 'refused';
		if (s === 'required') state = 'required';
	}
	return state;
}

/** The arguments a step shows in its form: every one not refused by its form or op. */
export function argsShown(k: KindDesc, step: Step): ArgDesc[] {
	return k.args.filter((a) => argState(a, step) !== 'refused');
}

function initial(a: ArgDesc): unknown {
	switch (a.type) {
		case 'integer':
		case 'number':
			// 0 when the range holds it, else the bound nearest to it
			return a.min !== undefined && a.min > 0 ? a.min : a.max !== undefined && a.max < 0 ? a.max : 0;
		case 'boolean':
			return true;
		case 'enum':
			return a.values?.[0] ?? '';
		case 'target':
			return 'self';
		case 'intlist':
			return [];
		default:
			return '';
	}
}

/** A new step of a kind: its default form, and its required arguments with a starting value. */
export function newStep(k: KindDesc, form?: string): Step {
	const s: Step = { kind: k.name };
	if (k.forms.length) s.form = form && k.forms.includes(form) ? form : k.forms[0];
	for (const a of k.args) if (argState(a, s) === 'required') s[a.name] = initial(a);
	return s;
}

/** The step after a form change: arguments the new form refuses are dropped, ones it requires are added. */
export function withForm(k: KindDesc, step: Step, form: string): Step {
	const s: Step = { ...step, form };
	for (const a of k.args) {
		const st = argState(a, s);
		if (st === 'refused') delete s[a.name];
		else if (st === 'required' && s[a.name] === undefined) s[a.name] = initial(a);
	}
	return s;
}

function whole(v: unknown): v is number {
	return typeof v === 'number' && Number.isInteger(v);
}

/** One argument's problem ("" when fine), as the compiler would see it. */
export function argProblem(a: ArgDesc, v: unknown): string {
	const range = () => `${a.label} must be from ${a.min} to ${a.max}`;
	switch (a.type) {
		case 'integer':
			if (!whole(v)) return `${a.label} must be a whole number`;
			if ((a.min !== undefined && v < a.min) || (a.max !== undefined && v > a.max)) return range();
			return '';
		case 'number':
			if (typeof v !== 'number' || !Number.isFinite(v)) return `${a.label} must be a number`;
			if ((a.min !== undefined && v < a.min) || (a.max !== undefined && v > a.max)) return range();
			return '';
		case 'boolean':
			return typeof v === 'boolean' ? '' : `${a.label} must be true or false`;
		case 'enum':
			return typeof v === 'string' && (a.values ?? []).includes(v) ? '' : `${a.label} must be one of ${(a.values ?? []).join(', ')}`;
		case 'name':
			return typeof v === 'string' && /^[A-Za-z_][A-Za-z0-9_]{0,63}$/.test(v) ? '' : `${a.label} must be a Lua name (letters, digits, _)`;
		case 'template':
			return typeof v === 'string' && v ? '' : `${a.label} is empty`;
		case 'target':
			if (v === 'self') return '';
			if (!whole(v)) return `${a.label} must be "self" or a whole number`;
			return (a.min !== undefined && v < a.min) || (a.max !== undefined && v > a.max) ? range() : '';
		case 'scalar':
			if (typeof v === 'string') return a.maxLength !== undefined && utf8Bytes(v) > a.maxLength ? `${a.label} is more than ${a.maxLength} bytes` : '';
			if (whole(v)) return v < -2147483648 || v > 2147483647 ? `${a.label} must fit 32 bits` : '';
			return `${a.label} must be text or a whole number`;
		case 'intlist': {
			if (!Array.isArray(v)) return `${a.label} must be a list of ids`;
			if ((a.countMin !== undefined && v.length < a.countMin) || (a.countMax !== undefined && v.length > a.countMax))
				return `${a.label} needs ${a.countMin} to ${a.countMax} entries`;
			const bad = v.find((x) => !whole(x) || (a.min !== undefined && x < a.min) || (a.max !== undefined && x > a.max));
			return bad === undefined ? '' : `${a.label}: ${String(bad)} is not an id from ${a.min} to ${a.max}`;
		}
		default: {
			if (typeof v !== 'string') return `${a.label} must be text`;
			const n = utf8Bytes(v);
			if (a.minLength !== undefined && n < a.minLength) return a.minLength === 1 ? `${a.label} is empty` : `${a.label} is too short`;
			if (a.maxLength !== undefined && n > a.maxLength) return `${a.label} is more than ${a.maxLength} bytes`;
			return '';
		}
	}
}

/** A step's problems against its kind: unknown kind or form, missing, refused, unknown and bad arguments. */
export function stepProblems(schema: QuestSchema, condition: boolean, step: Step): string[] {
	const k = findKind(schema, condition, step.kind);
	if (!k) return [`${step.kind} is not ${condition ? 'a condition' : 'an action'} kind`];
	const out: string[] = [];
	if (k.forms.length) {
		if (typeof step.form !== 'string' || !k.forms.includes(step.form)) out.push(`form must be one of ${k.forms.join(', ')}`);
	} else if ('form' in step) out.push(`${k.name} has no form`);
	if ('not' in step && (!condition || typeof step.not !== 'boolean')) out.push(condition ? 'not must be true or false' : 'an action has no "not"');
	for (const key of Object.keys(step)) {
		if (key === 'kind' || key === 'form' || key === 'not') continue;
		if (!k.args.some((a) => a.name === key)) out.push(`unknown argument "${key}"`);
	}
	for (const a of k.args) {
		const st = argState(a, step);
		const has = step[a.name] !== undefined;
		if (st === 'refused' && has) out.push(`${a.label} does not belong to this form`);
		else if (st === 'required' && !has) out.push(`${a.label} is missing`);
		else if (has) {
			const p = argProblem(a, step[a.name]);
			if (p) out.push(p);
		}
	}
	return out;
}
