import { describe, expect, it } from 'vitest';
import { newQuest, newSayRule, parseQuest, type QuestDoc } from './questdoc';
import {
	conversationGraph,
	countReply,
	deadLinks,
	hooksUsed,
	lint,
	neverFires,
	parseTemplate,
	replyFindings,
	scriptHooks,
	templateMaxBytes,
	unlinked,
} from './questlint';
import tillin from './fixtures/quests/tillin.json?raw';

function say(form: string, text: string) {
	return { kind: 'say', form, text };
}

function quest(rules: [string[], string][]): QuestDoc {
	const q = newQuest('test/Lint');
	for (const [kws, reply] of rules) {
		const r = newSayRule();
		r.keywords = kws.map((k) => ({ match: 'contains' as const, text: k }));
		r.actions = [say('say', reply)];
		q.say.push(r);
	}
	return q;
}

describe('byte counter', () => {
	it('counts literal text in UTF-8 bytes', () => {
		expect(countReply('Hello', 'say')).toMatchObject({ bytes: 5, limit: 999, over: false, error: '' });
		expect(countReply('é', 'say').bytes).toBe(2);
	});

	it('counts each token at its maximum (quest-data.md 3.6)', () => {
		expect(countReply('{name}', 'say').bytes).toBe(64);
		expect(countReply('{cleanname}{npc}', 'say').bytes).toBe(128);
		expect(countReply('{race}{class}', 'say').bytes).toBe(64);
		expect(countReply('{link:abc}', 'say').bytes).toBe(2 * 3 + 64);
		expect(countReply('{link:abc|label}', 'say').bytes).toBe(3 + 5 + 64);
		expect(countReply('{silent:abc|xy}', 'say').bytes).toBe(3 + 2 + 64);
		expect(countReply('{{}}', 'say').bytes).toBe(2);
	});

	it('holds each form to its limit: 999 bytes, 4,095 for message', () => {
		expect(countReply('a'.repeat(999), 'say').over).toBe(false);
		expect(countReply('a'.repeat(1000), 'say').over).toBe(true);
		expect(countReply('a'.repeat(1000), 'quest_say').over).toBe(true);
		expect(countReply('a'.repeat(1000), 'emote').over).toBe(true);
		expect(countReply('a'.repeat(1000), 'message')).toMatchObject({ over: false, limit: 4095 });
		expect(countReply('a'.repeat(4096), 'message').over).toBe(true);
		expect(countReply('a'.repeat(936) + '{name}', 'say')).toMatchObject({ bytes: 1000, over: true });
	});

	it('reports template errors as the compiler does', () => {
		expect(countReply('a } b', 'say').error).toContain('a lone } at byte 3');
		expect(countReply('{name', 'say').error).toContain('an unclosed { at byte 1');
		expect(countReply('{bogus}', 'say').error).toBe('unknown token {bogus}');
		expect(countReply('{link:a|b|c}', 'say').error).toContain('a second |');
		expect(countReply('{link:}', 'say').error).toBe('{link:} has no text');
		expect(countReply('{link:' + 'x'.repeat(65) + '}', 'say').error).toContain('more than the 64');
		expect(countReply('', 'say').error).toBe('the reply is empty');
		expect(parseTemplate('é}').error).toContain('at byte 3');
	});

	it('marks replies over the limit as errors of the quest', () => {
		const q = quest([[['hail'], 'a'.repeat(1000)]]);
		const f = replyFindings(q);
		expect(f).toHaveLength(1);
		expect(f[0]).toMatchObject({ kind: 'too-long', error: true, rule: 0, action: 0 });
		expect(templateMaxBytes(parseTemplate('{name}!').pieces)).toBe(65);
	});
});

describe('dead links and unreachable entries', () => {
	it('warns of a [phrase] no say rule answers', () => {
		const q = quest([
			[['hail'], 'Hail! Ask me about [gnolls] or [rats].'],
			[['rats'], 'Rats!'],
		]);
		const d = deadLinks(q);
		expect(d).toHaveLength(1);
		expect(d[0].message).toBe('[gnolls] matches no say rule (a dead link)');
		expect(d[0].where).toBe('say rule 1 action 1');
	});

	it('counts link tokens and replies in trade rules', () => {
		const q = quest([[['hail'], 'Hi {link:secret word|the secret}']]);
		q.trade.push({ ...parseQuest(tillin).trade[0] });
		q.trade[0].actions = [say('say', 'Thanks. Now [go away].')];
		expect(deadLinks(q).map((f) => f.message)).toEqual([
			'[secret word] matches no say rule (a dead link)',
			'[go away] matches no say rule (a dead link)',
		]);
	});

	it('takes contains case-free, regex keywords as JavaScript, and Lua patterns as maybe', () => {
		const q = quest([[['hail'], 'Say [Glistening ROSE], [beers] or [the moon].']]);
		q.say.push({ ...newSayRule(), keywords: [{ match: 'contains', text: 'glistening rose' }] });
		q.say.push({ ...newSayRule(), keywords: [{ match: 'regex', text: '\\bbeers?\\b' }] });
		q.say.push({ ...newSayRule(), keywords: [{ match: 'pattern', text: '^m%a+n$' }] });
		expect(deadLinks(q)).toEqual([]);
	});

	it('says nothing when the say handler is not data', () => {
		const q = newQuest('t/x');
		q.trade.push({ ...parseQuest(tillin).trade[0] });
		q.trade[0].actions = [say('say', '[nothing]')];
		expect(deadLinks(q)).toEqual([]);
	});

	it('finds say rules that can never fire', () => {
		const q = quest([
			[['hail'], 'one'],
			[['hail'], 'two'],
			[['bye'], 'three'],
		]);
		expect(neverFires(q).map((f) => f.where)).toEqual(['say rule 2']);
		q.say[0].stop = false;
		expect(neverFires(q)).toEqual([]);
		q.say[0].stop = true;
		q.say[0].keywords = []; // answers anything first
		expect(neverFires(q).map((f) => f.where)).toEqual(['say rule 2', 'say rule 3']);
	});

	it('lists topics no reply links to', () => {
		const q = quest([
			[['hail'], 'Hi, ask about [rats].'],
			[['rats'], 'Rats.'],
			[['secret'], 'You found it.'],
		]);
		const u = unlinked(q);
		expect(u.map((f) => f.where)).toEqual(['say rule 3']);
		expect(u[0].message).toContain('players must know to say it');
	});

	it('draws the conversation graph', () => {
		const q = quest([
			[['hail'], 'Hi, ask about [rats] or [cats].'],
			[['rats'], 'Rats. And [cats]?'],
			[['cats'], 'Cats.'],
		]);
		const g = conversationGraph(q);
		expect(g[0].greeting).toBe(true);
		expect(g[0].links).toEqual([
			{ phrase: 'rats', targets: [1] },
			{ phrase: 'cats', targets: [2] },
		]);
		expect(g[2].from).toEqual([0, 1]);
		expect(g[1].from).toEqual([0]);
	});

	it('flags hooks the script does not define', () => {
		const q = quest([[['hail'], 'Hi']]);
		q.say[0].conditions = [{ kind: 'hook', name: 'escort_free' }];
		q.say[0].actions.push({ kind: 'hook', name: 'reward' });
		expect(hooksUsed(q)).toEqual(['escort_free', 'reward']);
		const f = lint(q, ['escort_free']);
		expect(f.filter((x) => x.kind === 'hook').map((x) => x.message)).toEqual([
			"hook reward is not defined in the script's quest.data(..., {...}) table",
		]);
	});
});

describe('script hooks', () => {
	it('reads NAME = function inside quest.data(...)', () => {
		const body = `local P = require("hs_perl")
quest.data("eastkarana/Teloa", P.handlers({
	-- a comment with ) in it
	escort_free = function(e) return eq.get_entity_list():GetMobByNpcTypeID(15044) ~= nil end,
	["reward"] = function(e) e.other:Message(15, "(paren)") end,
}))
quest.npc({zone = "eastkarana", file = "Teloa"}, P.handlers({
	signal = function(e) end,
}))
`;
		expect(scriptHooks(body)).toEqual(['escort_free', 'reward']);
		expect(scriptHooks('quest.data("a/b")\n')).toEqual([]);
		expect(scriptHooks('function event_say(e) end\n')).toBeNull();
	});
});
