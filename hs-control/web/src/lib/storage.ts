import type { StoragePage } from './api-types';

export const currencyTab = { mode: 'currency', label: 'Alternate currency', keys: ['currency', 'amount'] } as const;

export const storageTabs = [
	{ mode: 'inventory', label: 'Inventory', keys: ['slot', 'item', 'name', 'charges', 'augments'] },
	{ mode: 'snapshots', label: 'Snapshots', keys: ['time', 'slot', 'item', 'name', 'charges', 'augments'] },
	{ mode: 'keyring', label: 'Keyring', keys: ['id', 'item', 'name'] },
	{ mode: 'parcels', label: 'Parcels', keys: ['id', 'slot', 'item', 'name', 'quantity', 'sent', 'augments'] },
	{ mode: 'contents', label: 'Parcel contents', keys: ['parcel', 'slot', 'item', 'name', 'quantity', 'augments'] },
	{ mode: 'mail', label: 'Mail', keys: ['id', 'time', 'status'] },
	currencyTab,
] as const;

export const achievementTabs = [
	{ mode: 'completed', label: 'Completed', keys: ['achievement', 'name', 'version', 'completed'] },
	{ mode: 'progress', label: 'Progress', keys: ['achievement', 'name', 'version', 'type', 'sequence', 'component', 'count', 'completed', 'updated'] },
	{ mode: 'rewards', label: 'Rewards', keys: ['achievement', 'name', 'reward', 'status', 'attempts', 'granted', 'attempted'] },
	{ mode: 'selections', label: 'Selections', keys: ['achievement', 'name', 'set', 'option', 'status', 'attempts', 'claimed', 'attempted'] },
	{ mode: 'pending', label: 'Pending', keys: ['id', 'achievement', 'name', 'version', 'operation', 'type', 'component', 'value', 'status', 'attempts', 'created', 'attempted'] },
] as const;

export const mercenaryTabs = [
	{ mode: 'mercs', label: 'Roster', keys: ['id', 'slot', 'mercenary', 'template', 'suspended', 'timer', 'stance', 'hp', 'mana', 'endurance'] },
	{ mode: 'merc-models', label: 'Appearance', keys: ['id', 'mercenary', 'gender', 'size', 'face', 'hair', 'hairColor', 'eye1', 'eye2', 'beard', 'beardColor', 'heritage', 'tattoo', 'details'] },
	{ mode: 'merc-buffs', label: 'Buffs', keys: ['id', 'merc', 'mercenary', 'spell', 'spellName', 'level', 'ticks', 'duration', 'persistent', 'poison', 'disease', 'curse', 'corruption'] },
] as const;

export const storageGroups = [
	{ label: 'Storage', tabs: storageTabs },
	{ label: 'Achievements', tabs: achievementTabs },
	{ label: 'Mercenaries', tabs: mercenaryTabs },
] as const;

export type StorageTab = typeof storageGroups[number]['tabs'][number];
type StorageKey = StorageTab['keys'][number];

export const storageLabels: Record<StorageKey, string> = {
	currency: 'Currency ID', amount: 'Amount',
	id: 'ID', slot: 'Slot', item: 'Item ID', name: 'Item name', charges: 'Charges', augments: 'Augment IDs',
	time: 'Time (UTC)', sent: 'Sent (UTC)', parcel: 'Parcel ID', quantity: 'Quantity', status: 'Status',
	achievement: 'Achievement ID', version: 'Version', completed: 'Completed (UTC)', type: 'Component type',
	sequence: 'Sequence', component: 'Component ID', count: 'Count', updated: 'Updated (UTC)',
	reward: 'Reward ID', attempts: 'Attempts', granted: 'Granted (UTC)', attempted: 'Last attempt (UTC)',
	set: 'Reward set ID', option: 'Option ID', claimed: 'Claimed (UTC)', operation: 'Operation',
	value: 'Requested value', created: 'Created (UTC)',
	mercenary: 'Mercenary', template: 'Template ID', suspended: 'Suspended', timer: 'Timer (ms)',
	stance: 'Stance', hp: 'HP', mana: 'Mana', endurance: 'Endurance', gender: 'Gender', size: 'Size',
	face: 'Face', hair: 'Hair style', hairColor: 'Hair color', eye1: 'Eye 1 color', eye2: 'Eye 2 color',
	beard: 'Beard', beardColor: 'Beard color', heritage: 'Heritage', tattoo: 'Tattoo', details: 'Details',
	merc: 'Mercenary ID', spell: 'Spell ID', spellName: 'Spell name', level: 'Caster level',
	ticks: 'Ticks left', duration: 'Initial duration', persistent: 'Persistent', poison: 'Poison',
	disease: 'Disease', curse: 'Curse', corruption: 'Corruption',
};

// Custom migration 10 stores different meanings for each table's status codes.
const statusNames: Partial<Record<StorageTab['mode'], string[]>> = {
	rewards: ['In flight', 'Granted', 'Delivery failed'],
	selections: ['Pending', 'Granted', 'Retryable failure', 'Ambiguous delivery'],
	pending: ['Pending', 'Blocked', 'Processing'],
};

export function storageHeading(tab: StorageTab, key: StorageKey) {
	if (key === 'name' && tab.keys.some(field => field === 'achievement')) return 'Achievement name';
	if (key === 'completed' && tab.mode === 'progress') return 'Completed';
	if (key === 'id' && tab.mode === 'merc-buffs') return 'Buff ID';
	if (key === 'id' && (tab.mode === 'mercs' || tab.mode === 'merc-models')) return 'Mercenary ID';
	if (key === 'id' && tab.mode === 'pending') return 'Update ID';
	return storageLabels[key];
}

function codeLabel(code: string, names: string[]) {
	return (names[Number(code)] ?? 'Unknown') + ' (' + code + ')';
}

export function storageCell(mode: StorageTab['mode'], key: StorageKey, value: string) {
	if (!value) return '—';
	if (key === 'time' || key === 'sent') return storageTime(value);
	if ((key === 'completed' && mode === 'progress') || key === 'persistent' || key === 'suspended')
		return codeLabel(value, ['No', 'Yes']);
	// common/emu_constants.h defines two distinct Efficient stance IDs.
	if (key === 'stance') return codeLabel(value, ['Unknown', 'Passive', 'Balanced', 'Efficient', 'Reactive', 'Aggressive', 'Assist', 'Burn', 'Efficient', 'AE Burn']);
	if (['completed', 'updated', 'granted', 'attempted', 'claimed', 'created'].includes(key))
		return value === '0' ? '—' : storageTime(value);
	if (key === 'status' && statusNames[mode]) return codeLabel(value, statusNames[mode]);
	// common/achievement_state_updates.h Operation and ComponentType.
	if (key === 'operation') return codeLabel(value, ['Advance', 'Complete']);
	if (key === 'type') return codeLabel(value, ['Completion', 'Required', 'Optional']);
	// BIGINT identifiers and counts must remain decimal strings.
	return value;
}

export function validId(value: string) {
	return /^[1-9]\d{0,9}$/.test(value) && Number(value) <= 4294967295;
}

export function validCharacter(input: string) {
	return validId(input) || /^[A-Za-z]{1,64}$/.test(input);
}

type Identity = Pick<StoragePage, 'id' | 'name'>;

export function sameCharacter(result: Identity, query: string, previous: Identity | null) {
	if (!validId(result.id) || !result.name) return false;
	if (previous) return result.id === previous.id && result.name === previous.name;
	return validId(query) ? query === result.id : query.toLowerCase() === result.name.toLowerCase();
}

export function storageTime(value: string) {
	const date = new Date(Number(value) * 1000);
	return value && Number.isFinite(date.getTime()) ? date.toISOString().slice(0, 19).replace('T', ' ') : 'Unknown';
}
