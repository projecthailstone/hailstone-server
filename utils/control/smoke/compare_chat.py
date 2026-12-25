"""Compare two isolated chat fixtures. No network or credential handling here.

Pass authenticated test adapters that return JSON dictionaries and check the
expected HTTP status. api(path, payload=None, status=200) uses GET without a
payload and POST otherwise. beta(method, path, body=None, status=200) uses
paths relative to chat-administration/. See the parity report for fixture data.
compare_stale and compare_other_stale write. Keep UCS stopped and use only
disposable schemas. Run the read-only checks first.
"""

from urllib.parse import quote, urlencode


def check(ok, label):
    if not ok:
        raise AssertionError(label)
    print("PASS", label)


def flag(value):
    return {1: True, 0: False, "1": True, "0": False}[value]


def norm(row, protected_key):
    return (row["name"], row["owner"], int(row["minstatus"]), flag(row[protected_key]))


def compare_chat_admin(api, beta):
    list_route, validate_route, owners_route = "chat", "chat/validate", "chat/owner-accounts"

    def get(path, params):
        return api(path + "?" + urlencode(params))
    expected = {
        "Dualamber": ("Dualamber", "Dualtester", 80, True),
        "Dualblue": ("Dualblue", "*System*", 0, False),
        "Dualcedar": ("Dualcedar", "*System*", 100, False),
    }
    filters = {
        "all": ("Dualamber", "Dualblue", "Dualcedar"),
        "secured": ("Dualamber",),
        "open": ("Dualblue", "Dualcedar"),
        "system": ("Dualblue", "Dualcedar"),
        "player": ("Dualamber",),
        "staff": ("Dualamber", "Dualcedar"),
    }
    ids = {}

    for flt, names in filters.items():
        go = beta("GET", "channels?" + urlencode({"q": "Dual", "filter": "" if flt=="all" else flt}))
        cpp = get(list_route, {"mode": "channels", "q": "Dual", "filter": "" if flt=="all" else flt})
        go_rows = sorted((int(r["id"]), norm(r, "has_password")) for r in go["data"])
        cpp_rows = sorted((int(r["id"]), norm(r, "protected")) for r in cpp["rows"])
        want = [expected[n] for n in names]
        check(sorted(r for _, r in go_rows) == want, f"list.{flt}.go")
        check(cpp_rows == go_rows, f"list.{flt}.parity")
        check(int(go["total"]) == int(cpp["total"]) == len(names), f"list.{flt}.total")
        if flt == "all":
            ids = {row[0]: cid for cid, row in go_rows}

    for name, cid in ids.items():
        go = beta("GET", f"channel/{cid}")
        cpp = get(list_route, {"mode": "channels", "exactId": str(cid)})
        check(int(go["id"]) == cid and norm(go, "has_password") == expected[name],
              f"reload.{name}.go")
        check([(int(r["id"]), norm(r, "protected")) for r in cpp["rows"]]
              == [(cid, expected[name])], f"reload.{name}.worker")

    cases = []
    for name, cid in ids.items():
        owner = expected[name][1]
        cases.append((f"{name}.conflict", name, owner, None, 1, True))
        cases.append((f"{name}.exclude_self", name, owner, cid, 0, True))
    cases.append(("missing_owner", "Dualunused", "Dualnobody", None, 0, False))

    for label, name, owner, exclude, count, valid in cases:
        query = {"name": name, "owner": owner}
        payload = {"mode": "channels", "name": name, "owner": owner}
        if exclude is not None:
            query["exclude_channel_id"] = exclude
            payload["id"] = str(exclude)
        go = beta("GET", "validate?" + urlencode(query))
        cpp = get(validate_route, payload)
        check((go["channel_name_count"], go["reserved_name_count"], go["owner_exists"])
              == (count, int(name == "Dualcedar"), valid), f"validate.{label}.go")
        check((cpp["channels"], cpp["reserved"], cpp["ownerValid"])
              == (count, int(name == "Dualcedar"), valid), f"validate.{label}.worker")

    owner_ids = []
    for label, term in (("character", "Dualtester"), ("account", "dualacct")):
        go = beta("GET", "owners?" + urlencode({"q": term}))["data"]
        cpp = get(owners_route, {"q": term})
        rows = cpp["rows"]
        check([(r["name"], r["context"]) for r in go]
              == [("Dualtester", "Account dualacct")], f"owners.{label}.go")
        check([(r["name"], r["accountName"]) for r in rows]
              == [("Dualtester", "dualacct")] and cpp["more"] is False,
              f"owners.{label}.worker")
        check(int(go[0]["id"]) == int(rows[0]["id"]), f"owners.{label}.parity")
        owner_ids.append(int(go[0]["id"]))
    check(owner_ids[0] == owner_ids[1], "owners.same_character")


def compare_extra(api, beta):
    def check(ok, label):
        if not ok:
            raise AssertionError(label)

    def body(response):
        if hasattr(response, "raise_for_status"):
            response.raise_for_status()
        return response.json() if hasattr(response, "json") else response

    def row(record, key):
        return int(record["id"]), record[key]

    def page(response, key):
        result = body(response)
        return sorted(row(r, key) for r in (result["data"] if "data" in result else result["rows"])), int(result["total"])

    def hs(mode, q="", filter_="", exact_id=None):
        path = f"chat?mode={mode}&q={q}&filter={filter_}&offset="
        if exact_id is not None:
            path += f"&exactId={exact_id}"
        return api(path)

    cases = (
        ("reserved-names", "reserved", "name", "active", "conflicts",
         ["Dualcedar", "Dualhold"], ["Dualcedar"]),
        ("saylinks", "saylinks", "phrase", "duplicates", "duplicates",
         ["Dualphrase", "Dualphrase", "Dualsingle"], ["Dualphrase", "Dualphrase"]),
    )

    for path, mode, key, beta_filter, hs_filter, names, filtered_names in cases:
        full_rows = []
        for bf, hf, expected in (("", "", names), (beta_filter, hs_filter, filtered_names)):
            beta_rows, beta_total = page(beta("GET", f"{path}?q=Dual&filter={bf}"), key)
            hs_rows, hs_total = page(hs(mode, "Dual", hf), key)
            label = f"{mode} {hf or 'search'}"

            check(beta_rows == hs_rows, f"{label}: row mismatch")
            check(sorted(name for _, name in beta_rows) == expected, f"{label}: wrong names")
            check(beta_total == hs_total == len(expected), f"{label}: wrong total")
            check(len({rid for rid, _ in beta_rows}) == len(beta_rows), f"{label}: repeated id")

            if not bf:
                full_rows = beta_rows
            else:
                check(set(beta_rows) <= set(full_rows), f"{label}: id/name changed")

        for expected_row in full_rows:
            rid = expected_row[0]
            beta_row = row(body(beta("GET", f"{path[:-1]}/{rid}")), key)
            hs_rows, hs_total = page(hs(mode, exact_id=rid), key)

            check(beta_row == expected_row, f"{mode}: beta reload mismatch")
            check(hs_rows == [expected_row] and hs_total == 1, f"{mode}: HS reload mismatch")


def compare_stale(api, beta):
    def check(ok, label):
        if not ok:
            raise AssertionError(label)

    def beta_get(cid):
        result = beta('GET', f'channel/{cid}')
        result = result.get('data', result)
        return result[0] if isinstance(result, list) else result

    def hs_get(hid):
        return api(f'chat?mode=channels&exactId={hid}')['rows'][0]

    def state(row, protected_key):
        return row['name'], row['owner'], int(row['minstatus']), row[protected_key]

    def snapshot(row):
        return {k: v for k, v in row.items() if k != 'ownerId'}

    def beta_put(cid, old, value, status=200):
        return beta('PATCH', f'channel/{cid}', {
            'expected': {k: old[k] for k in ('name', 'owner', 'minstatus', 'has_password')},
            'channel': {'id': cid, 'name': old['name'], 'owner': old['owner'],
                        'minstatus': value, 'password_mode': 'keep',
                        'reason': 'stale comparison test'},
            'allow_system_channel': True,
        }, status=status)

    def hs_put(hid, old, value, status=200):
        return api('chat', {
            'mode': 'channels', 'reason': 'stale comparison test',
            'before': snapshot(old),
            'after': {'name': str(old['name']), 'owner': str(old['owner']),
                      'minstatus': str(value)},
        }, status=status)

    b0 = beta('GET', 'channels?q=Dualblue')['data'][0]
    h0 = api('chat?mode=channels&q=Dualblue')['rows'][0]
    bid, hid = b0['id'], h0['id']
    original = ('Dualblue', '*System*', 0, False)
    changed = ('Dualblue', '*System*', 7, False)
    retried = ('Dualblue', '*System*', 8, False)
    check(state(b0, 'has_password') == original, 'beta original mismatch')
    check(state(h0, 'protected') == original, 'HS original mismatch')

    try:
        beta_put(bid, b0, 7)
        hs_put(hid, h0, 7)
        beta_put(bid, b0, 8, status=409)
        current = hs_put(hid, h0, 8, status=409)['error']['details']['current']

        b7, h7 = beta_get(bid), hs_get(hid)
        check(state(b7, 'has_password') == changed, 'beta stale write changed data')
        check(state(h7, 'protected') == changed, 'HS stale write changed data')
        check(snapshot(current) == snapshot(h7), 'HS current differs from reload')
        check(state(current, 'protected') == state(b7, 'has_password'),
              'HS current differs from beta latest')

        beta_put(bid, b7, 8)
        hs_put(hid, current, 8)
        check(state(beta_get(bid), 'has_password') == retried, 'beta retry mismatch')
        check(state(hs_get(hid), 'protected') == retried, 'HS retry mismatch')
    finally:
        try:
            row = beta_get(bid)
            if int(row['minstatus']) != 0:
                beta_put(bid, row, 0)
        finally:
            row = hs_get(hid)
            if int(row['minstatus']) != 0:
                hs_put(hid, row, 0)

    check(state(beta_get(bid), 'has_password') == original, 'beta restore mismatch')
    check(state(hs_get(hid), 'protected') == original, 'HS restore mismatch')


def compare_patterns(api, beta, max_pages=200):
    fixtures = {
        "channels": ("name", {"Dualamber": 1, "Dualblue": 1, "Dualcedar": 1}),
        "reserved-names": ("name", {"Dualhold": 1, "Dualcedar": 1}),
        "saylinks": ("phrase", {"Dualphrase": 2, "Dualsingle": 1}),
    }
    sides = ("api", "beta")
    checks = {}

    def fetch(side, resource, q):
        rows, offset = {}, 0
        sizes = []
        for page in range(1, max_pages + 1):
            params = {"q": q}
            if resource == "reserved-names":
                params["mode"] = "reserved"
            params.update({"offset": offset} if side == "api"
                          else {"page": page, "limit": 50})
            path = f"{resource}?{urlencode(params, quote_via=quote)}"
            if side == "api":
                params["mode"] = "reserved" if resource == "reserved-names" else resource
                response = api("chat?" + urlencode(params))
                batch = response["rows"]
            else:
                response = beta("GET", path)
                batch = response["data"]
            sizes.append(len(batch))
            if not isinstance(batch, list):
                raise TypeError(f"{side} {resource}: expected a row list")
            before = len(rows)
            rows.update((int(r["id"]), r) for r in batch)
            if len(rows) - before != len(batch):
                raise AssertionError("duplicate id across pages")
            if len(batch) < 50:
                if q == "Pageprobe":
                    check(sizes == [50, 1], f"{side} two page sizes")
                if len(rows) != int(response["total"]):
                    raise AssertionError("filtered total mismatch")
                return rows
            offset += len(batch)
        raise RuntimeError(f"{side} {resource}: page cap reached")

    for resource, (field, wanted) in fixtures.items():
        expected = set()
        for text, count in wanted.items():
            a, b = (fetch(s, resource, text) for s in sides)
            checks[f"{resource}:{text}"] = (
                a.keys() == b.keys() and len(a) == count
                and all(r.get(field) == text for rows in (a, b) for r in rows.values()))
            expected |= a.keys() | b.keys()
        for side in sides:
            checks[f"{side}:{resource}:no-match"] = not fetch(side, resource, "Nomatchzz")

        complete = len(expected) == sum(wanted.values())
        for q in ("Dual%", "Du_l"):  # %Du_l% matches every Dual fixture
            for side in sides:
                got = fetch(side, resource, q)
                checks[f"{side}:{resource}:{q}"] = complete and expected == got.keys()

        long_ids = [i for i in expected if i >= 10]
        checks[f"{resource}:has-multidigit-id"] = len(long_ids) == len(expected) > 0
        for n, i in enumerate(long_ids):
            for side in sides:
                got = fetch(side, resource, str(i)[:-1])
                checks[f"{side}:{resource}:partial-id-{n}"] = i in got

    both = [fetch(side, "reserved-names", "Pageprobe") for side in sides]
    check(both[0].keys() == both[1].keys() and len(both[0]) == 51, "two pages of IDs")
    check(all(both[0][i]["name"] == both[1][i]["name"] for i in both[0]), "two pages of names")
    print("PASS 51 matching reservation ids and names over two pages")
    for label, passed in checks.items():
        check(passed, label)


def compare_other_stale(api, beta):
    def check(ok, label):
        if not ok:
            raise AssertionError(label)

    def run(fixture, mode, path, member, key):
        def by_id(response, rows_key, rid):
            rows = [r for r in response[rows_key] if int(r['id']) == rid]
            check(len(rows) == 1, f'{fixture}: id {rid} missing or duplicated')
            return rows[0]

        def sole(response, rows_key):
            rows = response[rows_key]
            check(int(response['total']) == len(rows) == 1,
                  f'{fixture}: expected exactly one match')
            return rows[0]

        def beta_search():
            return beta('GET', f'{path}s?q={fixture}')

        def hs_search():
            return api(f'chat?mode={mode}&q={fixture}')

        def hs_exact(rid):
            return api(f'chat?mode={mode}&exactId={rid}')

        def beta_put(rid, old, value, status=200):
            return beta('PATCH', f'{path}/{rid}', {
                'expected': {key: old[key]},
                member: {'id': rid, key: value,
                         'reason': 'stale comparison test'},
            }, status=status)

        def hs_put(old, value, status=200):
            return api('chat', {
                'mode': mode,
                'reason': 'stale comparison test',
                'before': {'id': old['id'], key: old[key]},
                'after': {key: value},
            }, status=status)

        b0 = sole(beta_search(), 'data')
        h0 = sole(hs_search(), 'rows')
        rid = int(b0['id'])
        check(int(h0['id']) == rid, f'{fixture}: beta/HS id mismatch')
        check(b0[key] == h0[key] == fixture, f'{fixture}: original mismatch')

        def verify(value):
            b = sole(beta_search(), 'data')
            h = sole(hs_search(), 'rows')
            exact = sole(hs_exact(rid), 'rows')
            check(int(b['id']) == int(h['id']) == int(exact['id']) == rid,
                  f'{fixture}: id changed')
            check(b[key] == h[key] == exact[key] == value,
                  f'{fixture}: expected {value}')
            return b, exact

        value_b, value_c = fixture + 'B', fixture + 'C'

        try:
            beta_put(rid, b0, value_b)
            hs_put(h0, value_b)

            beta_put(rid, b0, value_c, status=409)
            current = hs_put(h0, value_c, status=409)['error']['details']['current']

            b_latest, h_latest = verify(value_b)
            check(current == h_latest, f'{fixture}: HS current differs from reload')

            beta_put(rid, b_latest, value_c)
            hs_put(current, value_c)
            verify(value_c)
        finally:
            try:
                row = by_id(beta_search(), 'data', rid)
                if row[key] != fixture:
                    beta_put(rid, row, fixture)
            finally:
                row = by_id(hs_exact(rid), 'rows', rid)
                if row[key] != fixture:
                    hs_put(row, fixture)

        verify(fixture)

    run('Dualhold', 'reserved', 'reserved-name', 'reserved', 'name')
    run('Dualsingle', 'saylinks', 'saylink', 'saylink', 'phrase')
