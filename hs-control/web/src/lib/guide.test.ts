import { expect, test } from 'vitest';
import topics from 'virtual:operator-guide';

test('the operator guide packages public chapters with stable links', () => {
	expect(topics.find(t => t.slug === 'quest-attachments')?.body).toContain('quest.npc');
	expect(topics.find(t => t.slug === 'queue-a-balance-adjustment')?.body).toContain('currency_delivery');
	expect(new Set(topics.map(t => t.slug)).size).toBe(topics.length);
	expect(topics.some(t => t.title === 'Architecture')).toBe(false);
	expect(topics.find(t => t.slug === 'zone-map')?.body).toContain('grid:number');
	expect(topics.find(t => t.slug === 'zone-crash-alerts')?.body).toContain('crash_alerts.py');
	for (const {body} of topics) expect(body).not.toMatch(/^## /m);
});
