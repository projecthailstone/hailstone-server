#!/usr/bin/env python3
"""Value limits inventory for hailstone-server (read-only).

Lists every field of every struct in the wire, internal and servertalk headers and in
the DB repository structs, with type width and a category tag. Maps structs to opcodes
from the RoF2 translator and from packet builders/handlers in zone, world and common.
Writes a CSV (every field) and a markdown register (flagged fields only).

usage: value_limits.py <server root> <out dir>
"""
import csv, os, re, sys, collections

ROOT, OUT = sys.argv[1], sys.argv[2]

WIDTH = {
    'uint8': 8, 'int8': 8, 'uint8_t': 8, 'int8_t': 8, 'char': 8, 'bool': 8, 'signed char': 8, 'unsigned char': 8,
    'uint16': 16, 'int16': 16, 'uint16_t': 16, 'int16_t': 16, 'short': 16, 'unsigned short': 16,
    'uint32': 32, 'int32': 32, 'uint32_t': 32, 'int32_t': 32, 'int': 32, 'unsigned int': 32, 'unsigned': 32,
    'long': 64, 'unsigned long': 64, 'time_t': 64,
    'uint64': 64, 'int64': 64, 'uint64_t': 64, 'int64_t': 64, 'long long': 64, 'unsigned long long': 64,
    'float': 32, 'double': 64,
}
SIGNED = {t for t in WIDTH if not (t.startswith('u') or t.startswith('unsigned'))} - {'float', 'double', 'bool', 'char'}
FLOAT = {'float', 'double'}

CATS = [  # (category, regex on field name); first match wins
    ('money', r'(price|(?<!mana)(?<!endur)(?<!_mana)cost|(?<!tem)plat|gold|silver|copper|money|coin|cash|(?:^|_)fees?(?:$|_)|tribute_?amount|merchant_?value|sell_?value|buy_?value|bank_?amount|bid|payment)'),
    ('points', r'(points|currency|ldon|radiant|ebon|crystal|token|favor|tribute|aapoints|aa_?spent|aa_?points)'),
    ('exp', r'(^|_)(exp|xp|experience|aaexp|aa_?exp|exp_?pct)'),
    ('count', r'(quantity|qty|count|charges|stack|amount|num_|number|_num$|^num)'),
    ('spell_id', r'(spell_?id|spellid|^spell$|spell_?num|buff_?id)'),
    ('entity_id', r'(spawn_?id|entity_?id|entityid|npc_?id|player_?id|target_?id|mob_?id|ent_?id|^target$|^source$|owner_?id|pet_?id|corpse_?id|merchant_?id|trader_?id)'),
    ('time', r'(time|timer|timestamp|expire|duration|date|seconds|stamp|remaining|cooldown|recast)'),
    ('vitals', r'(^hp|_hp|cur_hp|max_hp|mana|endurance|damage|dmg|heal)'),
]
CAT_RE = [(c, re.compile(p, re.I)) for c, p in CATS]

def category(name, typ='', arr=''):
    if typ == 'char' and arr:
        return ''
    for c, r in CAT_RE:
        if r.search(name):
            return c
    return ''

def risk(cat, width, typ):
    if typ in FLOAT or width == 0:
        return ''
    if cat == 'money' and width <= 32: return 'HIGH'
    if cat in ('points', 'exp') and width <= 32: return 'MEDIUM'
    if cat in ('count', 'spell_id', 'entity_id') and width <= 16: return 'MEDIUM'
    if cat == 'time' and width <= 32: return 'CHECK'
    if cat == 'vitals' and width <= 16: return 'MEDIUM'
    if cat in ('count', 'vitals', 'points', 'exp') and width == 32: return 'LOW'
    return ''

FIELD_RE = re.compile(
    r'^\s*(?:/\*[^*]*\*/\s*)*'
    r'((?:unsigned\s+|signed\s+)?(?:long\s+long|long|short|int|char|[A-Za-z_][\w:]*))'
    r'\s*\*?\s+\*?([A-Za-z_]\w*)\s*((?:\[[^\]]*\])*)\s*(?::\s*(\d+))?\s*(?:=[^;]*)?;')
STRUCT_RE = re.compile(r'^\s*(?:typedef\s+)?(struct|union)\s*([A-Za-z_]\w*)?\s*(?::[^{]*)?\{')

def parse_structs(path, label):
    out = []
    try:
        lines = open(path, encoding='latin-1').read().split('\n')
    except FileNotFoundError:
        return out
    stack = []  # struct names by depth
    depth = 0
    in_comment = False
    for ln, raw in enumerate(lines, 1):
        line = raw
        if in_comment:
            if '*/' in line:
                line = line.split('*/', 1)[1]; in_comment = False
            else:
                continue
        line = re.sub(r'//.*', '', line)
        m = STRUCT_RE.match(line)
        if m:
            name = m.group(2) or (stack[-1] + '::<anon>' if stack else '<anon>')
            stack.append(name)
            depth += 1
            rest = line[line.index('{') + 1:]
            if '}' in rest:
                stack.pop(); depth -= 1
            continue
        if stack:
            fm = FIELD_RE.match(line)
            if fm and not line.strip().startswith(('return', 'if', 'for', 'while')):
                typ = re.sub(r'\s+', ' ', fm.group(1)).replace('std::', '')
                name, arr, bits = fm.group(2), fm.group(3), fm.group(4)
                width = int(bits) if bits else WIDTH.get(typ, 0)
                top = stack[0]
                out.append(dict(file=label, line=ln, struct=top, inner=stack[-1] if len(stack) > 1 else '',
                                field=name, type=typ + (f':{bits}' if bits else ''), array=arr, width=width,
                                signed='yes' if typ in SIGNED else ''))
            opens, closes = line.count('{'), line.count('}')
            for _ in range(closes - opens):
                if stack: stack.pop()
                depth -= 1
        if '/*' in line and '*/' not in line.split('/*', 1)[1]:
            in_comment = True
    return out

def read(path):
    try:
        return open(path, encoding='latin-1').read()
    except FileNotFoundError:
        return ''

def all_sources(dirs):
    for d in dirs:
        for dp, _, fs in os.walk(os.path.join(ROOT, d)):
            for f in fs:
                if f.endswith(('.cpp', '.h')):
                    yield os.path.join(dp, f)

def opcode_map(known_structs):
    """struct name -> set of opcodes"""
    m = collections.defaultdict(set)
    known = set(known_structs)
    # 1. RoF2 translator: ENCODE/DECODE(OP_X) blocks
    src = read(os.path.join(ROOT, 'common/patches/rof2.cpp'))
    blocks = re.split(r'\n\s*(?=(?:ENCODE|DECODE)\(OP_)', src)
    for b in blocks:
        mo = re.match(r'(?:ENCODE|DECODE)\((OP_\w+)\)', b)
        if not mo: continue
        body = b[:6000]
        for s in set(re.findall(r'\b([A-Za-z_]\w*_Struct)\b', body)):
            if s in known: m[s].add(mo.group(1))
    # 2. builders and handlers everywhere
    for p in all_sources(['zone', 'world', 'common', 'ucs', 'loginserver', 'queryserv']):
        text = read(p)
        for op, s in re.findall(r'(?:EQApplicationPacket|ServerPacket)\s*\(\s*(\w*OP_\w+)\s*,\s*sizeof\s*\(\s*(\w+)\s*\)', text):
            if s in known: m[s].add(op)
        for op, body in re.findall(r'Handle_(OP_\w+)\s*\([^)]*\)\s*\{(.{0,3000}?)\n\}', text, re.S):
            for s in set(re.findall(r'\(\s*(\w+_Struct)\s*\*\s*\)|<\s*(?:const\s+)?(\w+_Struct)\s*\*\s*>', body)):
                for x in s:
                    if x in known: m[x].add(op)
        # case ServerOP_X: ... (Y_Struct*)pack->pBuffer
        for op, body in re.findall(r'case\s+(ServerOP_\w+)\s*:(.{0,1500}?)break;', text, re.S):
            for s in set(re.findall(r'\b(\w+_Struct)\s*\*', body)):
                if s in known: m[s].add(op)
    return m

def main():
    os.makedirs(OUT, exist_ok=True)
    rows = []
    rows += parse_structs(os.path.join(ROOT, 'common/patches/rof2_structs.h'), 'wire:rof2_structs.h')
    rows += parse_structs(os.path.join(ROOT, 'common/eq_packet_structs.h'), 'internal:eq_packet_structs.h')
    rows += parse_structs(os.path.join(ROOT, 'common/servertalk.h'), 'servertalk:servertalk.h')
    for f in sorted(os.listdir(os.path.join(ROOT, 'common/repositories/base'))):
        if f.endswith('.h'):
            tbl = f.replace('base_', '').replace('_repository.h', '')
            for r in parse_structs(os.path.join(ROOT, 'common/repositories/base', f), 'db:' + tbl):
                r['struct'] = tbl
                rows.append(r)
    names = {r['struct'] for r in rows} | {r['inner'].split('::')[0] for r in rows if r['inner']}
    om = opcode_map(names)
    for r in rows:
        r['category'] = category(r['field'], r['type'], r['array'])
        r['risk'] = risk(r['category'], r['width'], r['type'].split(':')[0])
        r['opcodes'] = ' '.join(sorted(set(om.get(r['struct'], ())) | set(om.get(r['inner'], ()))))
    cols = ['risk', 'category', 'file', 'struct', 'inner', 'field', 'type', 'width', 'signed', 'array', 'opcodes', 'line']
    with open(os.path.join(OUT, 'value-limits-all-fields.csv'), 'w', newline='') as fh:
        w = csv.DictWriter(fh, fieldnames=cols)
        w.writeheader()
        for r in rows:
            w.writerow({k: r.get(k, '') for k in cols})
    # summary
    order = {'HIGH': 0, 'MEDIUM': 1, 'CHECK': 2, 'LOW': 3}
    flagged = [r for r in rows if r['risk'] in ('HIGH', 'MEDIUM', 'CHECK')]
    flagged.sort(key=lambda r: (order[r['risk']], r['category'], r['file'], r['struct'], r['field']))
    cnt = collections.Counter((r['risk'], r['category'], r['file'].split(':')[0]) for r in flagged)
    with open(os.path.join(OUT, 'value-limits-register.md'), 'w') as fh:
        fh.write('# Value limits register (generated)\n\n')
        fh.write(f'Fields parsed: {len(rows)} in {len({(r["file"], r["struct"]) for r in rows})} structs/tables. '
                 f'Flagged: {len(flagged)}. Generated by value_limits.py from the server source; tags come from field '
                 'names, so every row needs a human check.\n\n')
        fh.write('Risk: HIGH = money in 32 bits or less; MEDIUM = points/exp in 32 bits, or counts, spell ids, '
                 'entity ids, vitals in 16 bits or less; CHECK = times in 32 bits (ms wrap at 49.7 days, '
                 'signed seconds fail in 2038).\n\n')
        fh.write('## Counts\n\n| Risk | Category | Layer | Fields |\n| --- | --- | --- | --- |\n')
        for (rk, c, layer), n in sorted(cnt.items(), key=lambda x: (order[x[0][0]], x[0][1], x[0][2])):
            fh.write(f'| {rk} | {c} | {layer} | {n} |\n')
        fh.write('\n## Flagged fields\n\n| Risk | Category | Layer | Struct / table | Field | Type | Opcodes | Line |\n'
                 '| --- | --- | --- | --- | --- | --- | --- | --- |\n')
        for r in flagged:
            st = r['struct'] + (f' ({r["inner"]})' if r['inner'] and r['inner'] != r['struct'] else '')
            ops = r['opcodes'] if len(r['opcodes']) < 120 else r['opcodes'][:117] + '...'
            fh.write(f'| {r["risk"]} | {r["category"]} | {r["file"]} | {st} | {r["field"]}{r["array"]} | '
                     f'{r["type"]} | {ops} | {r["line"]} |\n')
    print(len(rows), 'fields;', len(flagged), 'flagged')
    for k, v in sorted(cnt.items(), key=lambda x: (order[x[0][0]], x[0][1], x[0][2])):
        print(k, v)

main()
