import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';

// Public, documentation-only sections. Do not package arbitrary files from the
// server, build directory, private runbooks or user-supplied Markdown.
const topics = [
	'Scheduled restarts', 'Live zone dashboard', 'Operator release notes', 'Spire restart snapshot', 'Zone map', 'Asset viewer', 'Item icons',
	'Client files', 'Chat administration', 'Player storage', 'Achievements', 'Mercenaries',
	'Quest state', 'Petition triage', 'Startup settings and webhooks', 'Crash triage', 'Zone crash alerts',
	'Titles and flags', 'Rules and MOTD', 'Log categories', 'Local log review', 'Player events', 'Server reloads',
	'Lua quest reference', 'Lua check', 'Tools', 'String editing', 'Evolution stages',
	'Aura editing', 'Bot spell editing', 'Recipe editing', 'Currency lookup', 'Queue a balance adjustment', 'NPC emotes',
	'Quest attachments', 'Quest conversations and hand-ins', 'Quest testing and recovery',
	'Lua event fields and returns', 'Dialogue windows', 'Prepared statements',
	'Access for operators', 'Review an audit entry', 'Resolve a change conflict', 'Drain a zone host', 'Verify a deployment plan',
];

export default function operatorGuide() {
	const file = resolve(process.env.HS_OPERATOR_MANUAL || '../../docs/server/management.md');
	const id = 'virtual:operator-guide';
	return {
		name: 'hailstone-operator-guide',
		resolveId(source) { if (source === id) return '\0' + id; },
		load(source) {
			if (source !== '\0' + id) return;
			const reference = resolve(file, '../control-reference.md');
			this.addWatchFile(file);
			this.addWatchFile(reference);
			const sections = new Map();
			let heading = '', fence = false;
			for (const line of [file, reference].flatMap(path => readFileSync(path, 'utf8').split(/\r?\n/))) {
				if (line.startsWith('```')) fence = !fence;
				const title = !fence && line.match(/^#{1,6} (.+)$/);
				if (title) {
					heading = title[1].trim();
					if (topics.includes(heading)) {
						if (sections.has(heading)) throw new Error('Duplicate operator topic ' + heading);
						sections.set(heading, []);
					}
				} else sections.get(heading)?.push(line);
			}
			const result = topics.map(title => {
				const body = sections.get(title)?.join('\n').trim();
				if (!body) throw new Error('Missing operator topic ' + title);
				return { title, slug: title.toLowerCase().replaceAll(' ', '-'), body };
			});
			return 'export default ' + JSON.stringify(result);
		},
	};
}
