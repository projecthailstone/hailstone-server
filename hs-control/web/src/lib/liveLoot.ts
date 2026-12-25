export function liveLootChargeEdit(value: unknown, original: number): { valid: boolean; charges?: number } {
	const text = String(value ?? '');
	if (text === String(original)) return { valid: true };
	if (!text.trim()) return { valid: false };
	const charges = Number(text);
	return Number.isSafeInteger(charges) && charges >= 0 && charges <= 32766
		? { valid: true, charges }
		: { valid: false };
}
