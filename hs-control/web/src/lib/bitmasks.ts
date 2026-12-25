// Each list follows the server's consecutive bit positions, lowest first.
// Use powers instead of shifting so even bit 31 has an unsigned value.
type Options = { pairs?: [number, number][]; preset?: { label: string; mask: number } };
function calculator(name: string, labels: string[], hint: string, { pairs = [], preset }: Options = {}) {
	const bits = labels.map((label, index) => ({ label, value: 2 ** index }));
	const linked = pairs.map(([left, right]) => bits[left].value + bits[right].value);
	return { name: name + ' bitmask', bits, known: bits.reduce((sum, bit) => sum + bit.value, 0), hint, linked, preset };
}

export const rainOfFearClients = 32 + 64;

export const calculators = [
	// common/races.h RaceBitmask and common/classes.h player_class_bitmasks
	calculator('Race', [
		'Human', 'Barbarian', 'Erudite', 'Wood Elf', 'High Elf', 'Dark Elf', 'Half Elf', 'Dwarf',
		'Troll', 'Ogre', 'Halfling', 'Gnome', 'Iksar', 'Vah Shir', 'Froglok', 'Drakkin',
	], 'Playable race bits use the server’s race order. The full 16-bit mask is 65535.'),
	calculator('Class', [
		'Warrior', 'Cleric', 'Paladin', 'Ranger', 'Shadow Knight', 'Druid', 'Monk', 'Bard',
		'Rogue', 'Shaman', 'Necromancer', 'Wizard', 'Magician', 'Enchanter', 'Beastlord', 'Berserker',
	], 'Player classes 1 through 16 occupy bits 0 through 15.'),
	// common/deity.h Deity::Bitmask
	calculator('Deity', [
		'Agnostic', 'Bertoxxulous', 'Brell Serilis', 'Cazic-Thule', 'Erollisi Marr', 'Bristlebane',
		'Innoruuk', 'Karana', 'Mithaniel Marr', 'Prexus', 'Quellious', 'Rallos Zek', 'Rodcet Nife',
		'Solusek Ro', 'The Tribunal', 'Tunare', 'Veeshan',
	], 'Both agnostic IDs share one bit. The server’s All constant is 4294967295, including unlisted bits.'),
	// common/emu_versions.h ClientVersionBitmask and ExpansionBitmask
	calculator('Client version', [
		'Client 62', 'Titanium', 'Secrets of Faydwer', 'Seeds of Destruction', 'Underfoot', 'RoF', 'RoF2', 'TOB',
	], 'Client 62 is a script placeholder. Rain of Fear (RoF) and RoF2 together give 96. A bit alone does not imply login support.',
	{ preset: { label: 'Through RoF2', mask: 2 ** 7 - 1 } }),
	calculator('Expansion', [
		'The Ruins of Kunark', 'The Scars of Velious', 'The Shadows of Luclin', 'The Planes of Power', 'The Legacy of Ykesha',
		'Lost Dungeons of Norrath', 'Gates of Discord', 'Omens of War', 'Dragons of Norrath', 'Depths of Darkhollow',
		'Prophecy of Ro', 'The Serpent’s Spine', 'The Buried Sea', 'Secrets of Faydwer', 'Seeds of Destruction', 'Underfoot',
		'House of Thule', 'Veil of Alaris', 'Rain of Fear', 'Call of the Forsaken', 'The Darkened Sea', 'The Broken Mirror',
		'Empires of Kunark', 'Ring of Scale', 'The Burning Lands', 'Torment of Velious', 'Claws of Veeshan',
		'Terror of Luclin', 'Night of Shadows', 'Laurion’s Song', 'The Outer Brood',
	], 'Base EverQuest is 0. Each selection adds one expansion independently.',
	{ preset: { label: 'Through Torment of Velious', mask: 2 ** 26 - 1 } }),
	// common/item_data.h AugTypeBit. Keep unnamed slots numbered to preserve the exact positions.
	calculator('Augment type', [
		'General single stat', 'General multiple stats', 'General spell effect', 'Weapon general', 'Weapon elemental damage',
		'Weapon base damage', 'General group', 'General raid', 'Dragon points', 'Crafted common', 'Crafted group',
		'Crafted raid', 'Energeiac group', 'Energeiac raid', 'Emblem', 'Crafted group', 'Crafted raid',
		'Special group', 'Special raid', 'Ornamentation', 'Special ornamentation', 'Luck', '', '', '', '', '', '', '', 'Epic 2.5', 'Test',
	].map((label, i) => 'Type ' + (i + 1) + ' · ' + (label || 'Unspecified')),
	'Types 18, 19 and 22 use the beta labels Special group, Special raid and Luck. Type 31 (Test) is server-specific; the beta lists types 1–30. Entered masks accept the full unsigned 32-bit range.',
	{ preset: { label: 'Types 1–30', mask: 2 ** 30 - 1 } }),
	// common/patches/rof2_limits.h InventorySlots and common/bazaar.cpp
	calculator('Inventory slot', [
		'Charm', 'Ear 1', 'Head', 'Face', 'Ear 2', 'Neck', 'Shoulders', 'Arms', 'Back', 'Wrist 1', 'Wrist 2',
		'Range', 'Hands', 'Primary', 'Secondary', 'Finger 1', 'Finger 2', 'Chest', 'Legs', 'Feet', 'Waist', 'Power source', 'Ammo',
	], 'Equipment slots 0 through 22. Pairing affects checkbox changes only. Entered masks keep each slot’s original bit.',
	{ pairs: [[1, 4], [9, 10], [15, 16]] }),
];

export function toggleMask(bit: number, linked: number[]) {
	return linked.find(pair => (pair & bit) === bit && bit !== 0) ?? bit;
}

export function applyPreset(mask: number, known: number, preset: number) {
	return setBits(setBits(mask, known, false), preset, true);
}

export function parseMask(text: string): number | null {
	if (!/^\d+$/.test(text)) return null;
	const value = Number(text);
	return value <= 0xffffffff ? value : null;
}

// Bitwise operators produce signed int32. Convert the result back to uint32 for display and further edits.
export function setBits(mask: number, bits: number, checked: boolean) {
	return (checked ? mask | bits : mask & ~bits) >>> 0;
}

export function hexMask(mask: number) {
	return '0x' + mask.toString(16).toUpperCase().padStart(8, '0');
}
