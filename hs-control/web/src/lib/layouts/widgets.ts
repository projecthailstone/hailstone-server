/** A stored mask with one bit set or cleared; null when the text is not an unsigned 32-bit number. */
export function toggleFlag(stored: string, bit: number, on: boolean): string | null {
	if (!/^\d+$/.test(stored) || Number(stored) > 0xffffffff) return null;
	const mask = BigInt(stored);
	return String(on ? mask | BigInt(bit) : mask & ~BigInt(bit));
}

export function hasFlag(stored: string, bit: number): boolean {
	return /^\d+$/.test(stored) && (BigInt(stored) & BigInt(bit)) === BigInt(bit);
}
