// The quest script editor: CodeMirror 6 with the Lua mode of @codemirror/legacy-modes (management.md, "The GUI's
// Quests page"). Lines with check problems are marked; the editor can be made read-only (no quests.edit). The
// conflict view (a newer publish than the one the script was read from) is @codemirror/merge's side-by-side view.
//
// hs-control's CSP has no style-src, so `<style>` elements are refused. CodeMirror's style-mod adds one to a document
// but uses a constructed stylesheet (adoptedStyleSheets, which CSP does not cover) in a shadow root, so both views
// are mounted in a shadow root of their own. The page's CSS does not reach in there: every editor style is a theme.
import { defaultKeymap, history, historyKeymap, indentWithTab } from '@codemirror/commands';
import { StreamLanguage, bracketMatching, defaultHighlightStyle, indentOnInput, syntaxHighlighting } from '@codemirror/language';
import { lua } from '@codemirror/legacy-modes/mode/lua';
import { MergeView } from '@codemirror/merge';
import { highlightSelectionMatches, search, searchKeymap } from '@codemirror/search';
import { Compartment, EditorState, RangeSetBuilder, StateEffect, StateField } from '@codemirror/state';
import {
	Decoration,
	type DecorationSet,
	EditorView,
	drawSelection,
	highlightActiveLine,
	highlightActiveLineGutter,
	keymap,
	lineNumbers,
} from '@codemirror/view';
import type { Problem } from './api-types';

const setProblems = StateEffect.define<Problem[]>();

const errorLine = Decoration.line({ class: 'cm-problem-error' });
const warnLine = Decoration.line({ class: 'cm-problem-warning' });

const problemField = StateField.define<DecorationSet>({
	create: () => Decoration.none,
	update(deco, tr) {
		deco = deco.map(tr.changes);
		for (const e of tr.effects) {
			if (!e.is(setProblems)) continue;
			const lines = new Map<number, boolean>();
			for (const p of e.value) {
				if (p.line > 0 && p.line <= tr.state.doc.lines) lines.set(p.line, (lines.get(p.line) ?? false) || p.error);
			}
			const b = new RangeSetBuilder<Decoration>();
			for (const n of [...lines.keys()].sort((x, y) => x - y)) {
				b.add(tr.state.doc.line(n).from, tr.state.doc.line(n).from, lines.get(n) ? errorLine : warnLine);
			}
			deco = b.finish();
		}
		return deco;
	},
	provide: (f) => EditorView.decorations.from(f),
});

function base(readOnly: Compartment, ro: boolean) {
	return [
		lineNumbers(),
		highlightActiveLineGutter(),
		history(),
		drawSelection(),
		indentOnInput(),
		bracketMatching(),
		highlightActiveLine(),
		highlightSelectionMatches(),
		search({ top: true }),
		StreamLanguage.define(lua),
		syntaxHighlighting(defaultHighlightStyle, { fallback: true }),
		keymap.of([...defaultKeymap, ...historyKeymap, ...searchKeymap, indentWithTab]),
		readOnly.of([EditorState.readOnly.of(ro), EditorView.editable.of(!ro)]),
		problemField,
		theme,
	];
}

const theme = EditorView.theme({
	'&': { height: '100%', fontSize: '13px' },
	'.cm-scroller': { fontFamily: 'ui-monospace, monospace' },
	'.cm-problem-error': { background: '#fdecea' },
	'.cm-problem-warning': { background: '#fff6d6' },
});

/** A shadow root in a new child of `parent`, filling it; the editor goes in `mount`. */
function shadowMount(parent: HTMLElement): { root: ShadowRoot; mount: HTMLElement; remove(): void } {
	const host = document.createElement('div');
	host.className = 'cm-host';
	parent.appendChild(host);
	const root = host.attachShadow({ mode: 'open' });
	const mount = document.createElement('div');
	mount.className = 'cm-mount';
	root.appendChild(mount);
	const sheet = new CSSStyleSheet();
	sheet.replaceSync(':host { display: block; height: 100%; } .cm-mount { height: 100%; }');
	root.adoptedStyleSheets = [...root.adoptedStyleSheets, sheet];
	return { root, mount, remove: () => host.remove() };
}

export interface LuaEditor {
	view: EditorView;
	text(): string;
	setText(text: string): void;
	setReadOnly(ro: boolean): void;
	showProblems(p: Problem[]): void;
	goToLine(n: number): void;
	destroy(): void;
}

export function createLuaEditor(parent: HTMLElement, doc: string, ro: boolean, onChange: (text: string) => void): LuaEditor {
	const readOnly = new Compartment();
	const shadow = shadowMount(parent);
	const view = new EditorView({
		parent: shadow.mount,
		root: shadow.root,
		state: EditorState.create({
			doc,
			extensions: [
				base(readOnly, ro),
				EditorView.updateListener.of((u) => {
					if (u.docChanged) onChange(u.state.doc.toString());
				}),
			],
		}),
	});
	return {
		view,
		text: () => view.state.doc.toString(),
		setText(text) {
			view.dispatch({ changes: { from: 0, to: view.state.doc.length, insert: text } });
		},
		setReadOnly(r) {
			view.dispatch({ effects: readOnly.reconfigure([EditorState.readOnly.of(r), EditorView.editable.of(!r)]) });
		},
		showProblems(p) {
			view.dispatch({ effects: setProblems.of(p) });
		},
		goToLine(n) {
			if (n < 1 || n > view.state.doc.lines) return;
			const line = view.state.doc.line(n);
			view.dispatch({ selection: { anchor: line.from }, scrollIntoView: true });
			view.focus();
		},
		destroy() {
			view.destroy();
			shadow.remove();
		},
	};
}

/** Side by side: `theirs` (published now, read-only) and `mine` (editable). Returns mine's text on demand. */
export function createMergeView(parent: HTMLElement, theirs: string, mine: string) {
	const ro = new Compartment();
	const lang = [StreamLanguage.define(lua), syntaxHighlighting(defaultHighlightStyle, { fallback: true }), lineNumbers(), theme];
	const shadow = shadowMount(parent);
	const mv = new MergeView({
		parent: shadow.mount,
		root: shadow.root,
		a: { doc: theirs, extensions: [...lang, EditorState.readOnly.of(true), EditorView.editable.of(false)] },
		b: { doc: mine, extensions: [...lang, history(), keymap.of([...defaultKeymap, ...historyKeymap]), ro.of([])] },
		revertControls: 'a-to-b',
		highlightChanges: true,
		gutter: true,
	});
	return {
		mine: () => mv.b.state.doc.toString(),
		destroy() {
			mv.destroy();
			shadow.remove();
		},
	};
}
