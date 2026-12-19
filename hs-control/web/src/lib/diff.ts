// Line diffs for the change set page and the history view (Myers' O((N+M)D) algorithm, after trimming the common
// head and tail; a diff over `limit` edits gives up and shows the two texts as one removal and one addition).

export interface DiffLine {
	kind: 'same' | 'add' | 'del';
	text: string;
	a?: number; // line number in the old text (1-based)
	b?: number; // line number in the new text
}

export function splitLines(text: string): string[] {
	if (text === '') return [];
	const lines = text.split('\n');
	if (lines[lines.length - 1] === '') lines.pop();
	return lines;
}

export function diffLines(oldText: string, newText: string, limit = 20000): DiffLine[] {
	const a = splitLines(oldText);
	const b = splitLines(newText);
	let head = 0;
	while (head < a.length && head < b.length && a[head] === b[head]) head++;
	let tail = 0;
	while (tail < a.length - head && tail < b.length - head && a[a.length - 1 - tail] === b[b.length - 1 - tail]) tail++;
	const out: DiffLine[] = [];
	for (let i = 0; i < head; i++) out.push({ kind: 'same', text: a[i], a: i + 1, b: i + 1 });
	const midA = a.slice(head, a.length - tail);
	const midB = b.slice(head, b.length - tail);
	const mid = myers(midA, midB, limit);
	let ia = head;
	let ib = head;
	if (mid) {
		for (const op of mid) {
			if (op === '=') out.push({ kind: 'same', text: a[ia], a: ++ia, b: ++ib });
			else if (op === '-') out.push({ kind: 'del', text: a[ia], a: ++ia });
			else out.push({ kind: 'add', text: b[ib], b: ++ib });
		}
	} else {
		for (const t of midA) out.push({ kind: 'del', text: t, a: ++ia });
		for (const t of midB) out.push({ kind: 'add', text: t, b: ++ib });
	}
	for (let i = 0; i < tail; i++) {
		out.push({ kind: 'same', text: a[ia], a: ++ia, b: ++ib });
	}
	return out;
}

// The edit script: '=' keep, '-' delete from a, '+' insert from b. null when it needs more than `limit` edits.
function myers(a: string[], b: string[], limit: number): string[] | null {
	const n = a.length;
	const m = b.length;
	const max = Math.min(n + m, limit);
	const off = max + 1;
	const v = new Int32Array(2 * max + 3);
	const trace: Int32Array[] = [];
	for (let d = 0; d <= max; d++) {
		trace.push(v.slice());
		for (let k = -d; k <= d; k += 2) {
			let x: number;
			if (k === -d || (k !== d && v[off + k - 1] < v[off + k + 1])) x = v[off + k + 1];
			else x = v[off + k - 1] + 1;
			let y = x - k;
			while (x < n && y < m && a[x] === b[y]) {
				x++;
				y++;
			}
			v[off + k] = x;
			if (x >= n && y >= m) return backtrack(trace, a.length, b.length, d, off);
		}
	}
	return null;
}

function backtrack(trace: Int32Array[], n: number, m: number, dEnd: number, off: number): string[] {
	const ops: string[] = [];
	let x = n;
	let y = m;
	for (let d = dEnd; d > 0; d--) {
		const v = trace[d];
		const k = x - y;
		const prevK = k === -d || (k !== d && v[off + k - 1] < v[off + k + 1]) ? k + 1 : k - 1;
		const prevX = v[off + prevK];
		const prevY = prevX - prevK;
		while (x > prevX && y > prevY) {
			ops.push('=');
			x--;
			y--;
		}
		ops.push(x === prevX ? '+' : '-');
		x = prevX;
		y = prevY;
	}
	while (x > 0 && y > 0) {
		ops.push('=');
		x--;
		y--;
	}
	return ops.reverse();
}

/** The kind of a line of `git diff` output, for colouring. */
export function gitDiffKind(line: string): 'add' | 'del' | 'hunk' | 'meta' | 'same' {
	if (line.startsWith('+++') || line.startsWith('---') || line.startsWith('diff ') || line.startsWith('index '))
		return 'meta';
	if (line.startsWith('@@')) return 'hunk';
	if (line.startsWith('+')) return 'add';
	if (line.startsWith('-')) return 'del';
	return 'same';
}
