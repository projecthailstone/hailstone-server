import { describe, expect, it } from 'vitest';
import { formatCopper, formatWeight, summarizeItem } from './itemPreview';

describe('itemPreview', () => {
	it('formats copper values and tenths-of-stone weights', () => {
		expect(formatCopper('0')).toBe('0 cp');
		expect(formatCopper('12345')).toBe('12 pp 3 gp 4 sp 5 cp');
		expect(formatCopper('5000')).toBe('5 pp');
		expect(formatCopper('-1')).toBeNull();
		expect(formatCopper('')).toBeNull();

		expect(formatWeight('25')).toBe('2.5');
		expect(formatWeight('0')).toBe('0.0');
		expect(formatWeight('bad')).toBeNull();
	});

	it('summarizes a weapon with inverted flags, stats, heroics and effects', () => {
		const summary = summarizeItem({
			id: '1001',
			Name: 'Blade of Testing',
			lore: 'A sharp test blade',
			itemclass: '0',
			itemtype: '0',
			magic: '1',
			loregroup: '-1',
			nodrop: '0',
			norent: '255',
			attuneable: '1',
			slots: String(8192 + 16384), // Primary + Secondary
			classes: String(1 + 4), // Warrior + Paladin
			races: '65535',
			deity: '1', // Agnostic
			reqlevel: '65',
			reclevel: '70',
			damage: '40',
			delay: '20',
			elemdmgtype: '2',
			elemdmgamt: '5',
			banedmgbody: '3',
			banedmgamt: '10',
			ac: '25',
			hp: '150',
			mana: '100',
			haste: '36',
			astr: '15',
			heroic_str: '5',
			heroic_dex: '3',
			fr: '20',
			heroic_fr: '4',
			healamt: '8',
			clickeffect: '500',
			clicktype: '4',
			clickname: 'Test Click',
			clicklevel2: '60',
			casttime: '1500',
			maxcharges: '-1',
			recastdelay: '30',
			proceffect: '600',
			proctype: '0',
			procrate: '25',
			worneffect: '-1',
			focuseffect: '0',
			weight: '35',
			size: '2',
			price: '2540',
		});

		expect(summary.name).toBe('Blade of Testing');
		expect(summary.id).toBe('1001');
		expect(summary.itemClass).toBe('Common');
		expect(summary.itemType).toBe('1H Slash');
		expect(summary.flags).toEqual(['MAGIC', 'LORE', 'NO TRADE', 'ATTUNEABLE']);
		expect(summary.slots).toBe('Primary, Secondary');
		expect(summary.classes).toBe('Warrior, Paladin');
		expect(summary.races).toBe('ALL');
		expect(summary.deities).toBe('Agnostic');
		expect(summary.levels).toEqual(['Req level 65', 'Rec level 70']);
		expect(summary.combat).toEqual({
			damage: 40,
			delay: 20,
			ratio: '2.00',
			range: 0,
			backstab: 0,
			elem: '+5 Fire',
			bane: ['+10 vs Undead'],
		});
		expect(summary.vitals).toEqual([
			{ label: 'AC', value: '25' },
			{ label: 'HP', value: '+150' },
			{ label: 'Mana', value: '+100' },
			{ label: 'Haste', value: '+36%' },
		]);
		expect(summary.stats).toEqual([
			{ label: 'STR', value: '+15', heroic: '+5' },
			{ label: 'DEX', value: '0', heroic: '+3' },
		]);
		expect(summary.resists).toEqual([{ label: 'FR', value: '+20', heroic: '+4' }]);
		expect(summary.mods).toEqual([{ label: 'Heal Amt', value: '+8' }]);
		expect(summary.effects).toEqual([
			{
				kind: 'Click',
				spellId: '500',
				type: 'Equip Click',
				name: 'Test Click',
				detail: '1.5s cast · Unlimited · 30s recast · Req lvl 60',
			},
			{
				kind: 'Proc',
				spellId: '600',
				type: 'Combat Proc',
				name: null,
				detail: '+25% rate',
			},
		]);
		expect(summary.weight).toBe('3.5');
		expect(summary.size).toBe('Medium');
		expect(summary.value).toBe('2 pp 5 gp 4 sp');
	});

	it('summarizes a container and handles temporary norent=0', () => {
		const summary = summarizeItem({
			Name: 'Traveler Pack',
			itemclass: '1',
			nodrop: '1',
			norent: '0',
			bagtype: '5',
			bagslots: '10',
			bagsize: '4',
			bagwr: '80',
			stackable: '1',
			stacksize: '20',
		});
		expect(summary.flags).toEqual(['TEMPORARY']);
		expect(summary.container).toEqual({
			slots: 10,
			size: 'Giant',
			wr: 80,
			bagType: 'Backpack',
		});
		expect(summary.stack).toBe('Stackable ×20');
	});

	it('handles empty rows safely', () => {
		const summary = summarizeItem({});
		expect(summary.name).toBe('Unnamed item');
		expect(summary.flags).toEqual([]);
		expect(summary.combat).toBeNull();
		expect(summary.container).toBeNull();
		expect(summary.effects).toEqual([]);
	});
});
