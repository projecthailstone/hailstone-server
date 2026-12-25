import { afterEach, expect, it, vi } from 'vitest';
import { ApiError } from './api';
import { clientFiles, downloadFile, exportError } from './clientFiles';

afterEach(() => {
	vi.useRealTimers();
	vi.restoreAllMocks();
	vi.unstubAllGlobals();
});

it('keeps the exact four exporter filenames and request types', () => {
	expect(clientFiles.map(file => [file.type, file.name])).toEqual([
		['spells', 'spells_us.txt'], ['skills', 'SkillCaps.txt'], ['basedata', 'BaseData.txt'], ['dbstring', 'dbstr_us.txt'],
	]);
});

it('uses the original blob, removes the temporary link and releases its URL', () => {
	vi.useFakeTimers();
	const link = { href: '', download: '', click: vi.fn(), remove: vi.fn() };
	vi.stubGlobal('document', { createElement: () => link, body: { append: vi.fn() } });
	const create = vi.spyOn(URL, 'createObjectURL').mockReturnValue('blob:fixture');
	const release = vi.spyOn(URL, 'revokeObjectURL').mockImplementation(() => {});
	const blob = new Blob(['42^1^Été^0\r\n']);
	downloadFile(clientFiles[3], blob);
	expect(create.mock.calls[0][0]).toBe(blob);
	expect(link.download).toBe('dbstr_us.txt');
	expect(link.href).toBe('blob:fixture');
	expect(link.click).toHaveBeenCalledOnce();
	expect(link.remove).toHaveBeenCalledOnce();
	vi.runAllTimers();
	expect(release).toHaveBeenCalledWith('blob:fixture');
});

it('blocks oversized responses before constructing a link and never echoes raw errors', () => {
	const blob = new Blob();
	expect(() => downloadFile(clientFiles[0], blob)).toThrow(ApiError);
	expect(exportError(new ApiError(404, 'empty', 'private'))).toContain('No published records');
	Object.defineProperty(blob, 'size', { value: 64 * 1024 * 1024 + 1 });
	expect(() => downloadFile(clientFiles[0], blob)).toThrow(ApiError);
	expect(exportError(new ApiError(422, 'invalid', 'private'))).toContain('legacy format');
	expect(exportError(new ApiError(413, 'size', 'private'))).toContain('64 MiB');
	expect(exportError(new Error('private'))).not.toContain('private');
});
