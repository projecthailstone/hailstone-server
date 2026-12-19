// The quest data editor's form model, for gui_quest_data_live.sh (docs/server/management.md slice M9): it makes
// the edit the Conversation tab makes, with the GUI's own model (hs-control/web/src/lib/questdoc.ts, run by Node's
// type stripping: Node 22.18 or newer), so the document put is the one the editor would put.
//
//   node gui_quest_data_live.mjs edit  < document   the edited document (canonical), on stdout
//   node gui_quest_data_live.mjs plain < document   a literal piece of the greeting's reply to expect in game
//
// edit: the first say rule answering "hail" with a say action gets " (GUI M9) Ask me about the {link:m9 topic}."
// after its reply text; a new say rule (keyword "m9 topic", a say action "GUI M9 topic answer.") goes first, so no
// rule before it can answer the topic instead. Exits 1 when there is no such greeting.
import fs from 'node:fs';
import { canonical, newSayRule, parseQuest } from '../../../hs-control/web/src/lib/questdoc.ts';

const MARK = ' (GUI M9) Ask me about the {link:m9 topic}.';
const doc = parseQuest(fs.readFileSync(0, 'utf8'));
const greeting = doc.say.find((r) => (r.keywords.length === 0 || r.keywords.some((k) => k.match === 'contains' && /hail/i.test(k.text))) && r.actions.some((a) => a.kind === 'say' && typeof a.text === 'string'));
if (!greeting) {
	console.error(`${doc.name} has no say rule answering "hail" with a say action`);
	process.exit(1);
}
const reply = greeting.actions.find((a) => a.kind === 'say' && typeof a.text === 'string');
const mode = process.argv[2];
if (mode === 'plain') {
	// the longest piece of the reply with no token and no [bracket] (saylinks change those in the chat line)
	const pieces = String(reply.text).split(/\{[^}]*\}|\[[^\]]*\]|[{}[\]]/).map((p) => p.replace(/^[^A-Za-z0-9]+/, '').trim());
	const best = pieces.sort((a, b) => b.length - a.length)[0] ?? '';
	if (best.length < 4) {
		console.error(`the greeting's reply has no literal piece to expect: ${reply.text}`);
		process.exit(1);
	}
	process.stdout.write(best.slice(0, 40).trim() + '\n');
} else if (mode === 'edit') {
	if (String(reply.text).includes('(GUI M9)')) {
		console.error('the greeting carries (GUI M9) already: an earlier run was not reverted');
		process.exit(1);
	}
	reply.text = String(reply.text) + MARK;
	const topic = newSayRule('m9 topic');
	topic.note = 'gui_quest_data_live.sh';
	topic.actions.push({ kind: 'say', form: 'say', text: 'GUI M9 topic answer.' });
	doc.say.unshift(topic);
	process.stdout.write(canonical(doc));
} else {
	console.error('usage: node gui_quest_data_live.mjs edit|plain < document');
	process.exit(2);
}
