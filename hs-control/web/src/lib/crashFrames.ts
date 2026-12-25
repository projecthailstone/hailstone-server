export type Trace = { frames: string[]; truncated: boolean };

// A single source location per line. Keep only the basename and positive line number.
// GDB / sanitizer, StackWalker / Visual Studio, and backward.hpp formats.
const location = /(?:^|[!\s/\\"])([a-z0-9_+-][a-z0-9_.+-]{0,119}\.(?:cpp|cxx|cc|c|hpp|hxx|hh|h|inl))(?::(\d{1,9})(?::\d+)?\s*$|\s*\((\d{1,9})\)(?=\s|:|$)|",\s*line\s+(\d{1,9})(?=,|\s|$)|\s+Line\s+(\d{1,9})(?=\s|$))/i;

export function extractTrace(text: string): Trace {
	const frames: string[] = [];
	let truncated = false;
	let start = 0;
	for (let count = 0; start < text.length; count++) {
		if (count >= 10000) {
			truncated = true;
			break;
		}
		const newline = text.indexOf('\n', start);
		const end = newline < 0 ? text.length : newline;
		const length = end - start;
		const line = length <= 8192 ? text.slice(start, end) : '';
		start = end + 1;
		if (length > 8192) {
			truncated = true;
			continue;
		}
		const found = location.exec(line);
		if (!found) continue;
		const number = Number(found[2] ?? found[3] ?? found[4] ?? found[5]);
		if (!number) continue;
		if (frames.length === 256) {
			truncated = true;
			break;
		}
		frames.push(found[1] + ':' + number);
	}
	return { frames, truncated };
}

export function compareTraces(a: Trace, b: Trace) {
	if (a.truncated || b.truncated || !a.frames.length || !b.frames.length) return 'Comparison unavailable';
	return a.frames.length === b.frames.length && a.frames.every((frame, i) => frame === b.frames[i])
		? 'Stacks match.' : 'Stacks differ.';
}

export type TraceGroup = {
	frames: string[];
	count: number;
	traces: number[];
};

export type BatchResult = {
	groups: TraceGroup[];
	unavailable: number[];
};

export async function readTraces(files: File[]) {
	if (!files.length || files.length > 16 || files.some(file =>
		!/[.](?:log|txt)$/i.test(file.name) || file.size >= 2 * 1024 * 1024)
		|| files.reduce((sum, file) => sum + file.size, 0) > 8 * 1024 * 1024) {
		throw new Error('Invalid trace selection.');
	}
	return Promise.all(files.map(async file => extractTrace(await file.text())));
}

export function groupTraces(traces: Trace[]): BatchResult {
	const unavailable: number[] = [];
	const map = new Map<string, TraceGroup>();
	traces.forEach(({ frames, truncated }, i) => {
		if (truncated || !frames.length) {
			unavailable.push(i + 1);
			return;
		}
		const key = JSON.stringify(frames);
		const group = map.get(key) ?? { frames, count: 0, traces: [] };
		group.count++;
		group.traces.push(i + 1);
		map.set(key, group);
	});
	// Map keeps first-seen order and sort is stable, so ties stay in that order.
	return { groups: [...map.values()].sort((a, b) => b.count - a.count), unavailable };
}

export async function readBatchTraces(files: File[]) {
	return groupTraces(await readTraces(files));
}
