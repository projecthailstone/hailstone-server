import { ApiError } from './api';

// Match the exact export names in client_files/export/main.cpp, including case.
export const clientFiles = [
	{ type: 'spells', name: 'spells_us.txt', label: 'Spells' },
	{ type: 'skills', name: 'SkillCaps.txt', label: 'Skill caps' },
	{ type: 'basedata', name: 'BaseData.txt', label: 'Base character data' },
	{ type: 'dbstring', name: 'dbstr_us.txt', label: 'Database strings' },
] as const;

export type ClientFile = typeof clientFiles[number];

export function exportError(error: unknown) {
	if (error instanceof ApiError) {
		if (error.status === 404) return 'No published records are available for this export.';
		if (error.status === 422) return 'A stored field cannot be represented in the legacy format. Check for delimiters or line breaks.';
		if (error.status === 413) return 'This export exceeds the 64 MiB limit.';
		if (error.status === 403) return 'Content read and publish permissions are required.';
	}
	return 'Download unavailable. Try again later.';
}

export function downloadFile(file: ClientFile, blob: Blob) {
	if (!(blob instanceof Blob)) throw new Error('Invalid download.');
	if (!blob.size) throw new ApiError(404, 'empty', 'Empty export.');
	if (blob.size > 64 * 1024 * 1024) throw new ApiError(413, 'too_large', 'Export too large.');
	const anchor = document.createElement('a');
	anchor.download = file.name;
	const url = URL.createObjectURL(blob);
	try {
		anchor.href = url;
		document.body.append(anchor);
		anchor.click();
	} finally {
		anchor.remove();
		// Let the browser begin reading the blob before releasing its local URL.
		setTimeout(() => URL.revokeObjectURL(url), 1000);
	}
}
