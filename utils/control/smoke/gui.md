# hs-control GUI checklist (slices 7, 8 and 9)

You check these by hand in a browser, through an SSH tunnel to the test server
(docs/server/management.md, slices 7 to 9). Sections 1 to 8 are part one (slice 7); section 9 is part two
(slice 8: Content, the row form, the change set page's diffs and conflicts, Policy and Admins); section 10 is part
three (slice 9: the quest data editors, conversations and turn-ins). Write PASS or FAIL
beside each item and add a note for each FAIL.

## Before you start

1. **Node in the build image (once).** Node must be in the image. The image's Dockerfile lives in the
   hailstone-test-server repo. Add these two lines to it:

   ```
   COPY eqemu/hs-control/web/tools/install-node.sh /tmp/install-node.sh
   RUN /tmp/install-node.sh && rm /tmp/install-node.sh
   ```

   If the image is not rebuilt yet, run the script as root in the running container instead, from the worktree
   that holds it: `docker exec -u 0 hailstorm-server /src/.worktrees/<name>/hs-control/web/tools/install-node.sh`. The script installs Node 26.15.0 into /usr/local and checks its sha256. It needs network access once.
   With `NODE_TARBALL=/path/node-v26.15.0-linux-x64.tar.xz` it installs offline. After that the GUI builds with no
   network, because its npm packages are vendored in `hs-control/web/vendor`.
2. **Build with a build id.** In a container worktree build, git cannot see the checkout, so hs-control's build id
   reads `unknown`, and with that id hs-control matches no GUI. Pass the id in:

   ```
   docker exec -e HAILSTORM_BUILD_ID=$(git -C <checkout> rev-parse --short=12 HEAD) -e BUILD_JOBS=4 \
       hailstorm-server hst-build-wt <name> hs-control hsctl hs_control_web
   ```

   The `hs_control_web` target runs `svelte-check`, vitest and `vite build`. Its output goes to
   `build/bin/hs-control-web`, with `manifest.json` written there.
3. **Install the GUI** into hs-control's `web_root` (default `hs-control/web` under the server folder):
   `docker exec hailstorm-server sh -c 'rm -rf /server/hs-control/web && cp -r <build>/bin/hs-control-web /server/hs-control/web'`.
   Then put the new `hs-control` and `hsctl` in `/server/bin` and restart hs-control.
4. **Run the HTTP checks:** `utils/control/smoke/gui_http.sh`. Every line must say PASS. The script needs the owner
   from `auth.sh`, plus Node 22 or newer on the host. Since slice 8 it also checks the content, policy, change set
   and admins endpoints the new pages use (a draft is made and abandoned; nothing is published).
   Then the in-game check of part two: `PLAYPROBE=<playprobe> EQ_GAME_DIR=<dir>
   utils/control/smoke/gui_content_live.sh HOST[:PORT] USER PASS CHAR` (a spell renamed through the GUI's requests,
   a conflict rebased, reviewed, published, seen in game, reverted).
   Since slice 9 gui_http.sh also checks the quest data endpoints (quest-data, quest-data/schema, quest-data/check, an
   hs_quest put in a draft that is abandoned), and part three's in-game check is `PLAYPROBE=<playprobe>
   EQ_GAME_DIR=<dir> utils/control/smoke/gui_quest_data_live.sh HOST[:PORT] USER PASS CHAR` (Captain_Tillin's
   greeting edited with the GUI's form model, a new topic added, reviewed, published, hail and the topic seen in game,
   reverted; M9_QUEST, M9_NPC and M9_ZONE pick another quest).
   Optional, no server needed: the headless walk of the built GUI against a mock API,
   `node hs-control/web/walk/mock.mjs build/bin/hs-control-web 3105 &` then
   `PLAYWRIGHT_CORE=<a playwright-core folder, e.g. from the npx cache> node hs-control/web/walk/walk.cjs`.
5. **Accounts.** You need an owner (`probe_owner` from `auth.sh`), and either the content developer from
   `m4b_env.sh` (`probe_m4b_dev`) or one made with `hsctl admin add NAME content_developer`. Keep `oathtool` ready
   for the TOTP codes.
6. **Open the tunnel and the GUI.** Run `ssh -L 3005:127.0.0.1:3005 <test-server>`, then open
   http://127.0.0.1:3005/ in a private window. Keep devtools open (Application, Network with WS, and Console).

## 1. Login and session

- [ ] The page opens on Login. The console shows no CSP errors, here or anywhere below.
- [ ] A wrong password shows the server's message. A wrong TOTP code shows "wrong code". The right one lands on
      Status.
- [ ] First login of a new account (`hsctl admin add`, then log in): the enroll screen shows the secret and the
      otpauth URI. The code from `oathtool --totp -b SECRET` is accepted. The recovery codes are shown, and the
      GUI moves on only after you press "I have saved them". The GUI then asks for the temporary password to be
      changed, and nothing else opens until it is.
- [ ] Devtools, Application: **Cookies for 127.0.0.1 is empty**. Session Storage has `hs-control.session`, and Local
      Storage has nothing from hs-control. In Network, no request carries a `Cookie` header. API requests carry
      `Authorization: Bearer`.
- [ ] Close the tab and open the GUI again: you are logged out, because the session lived in sessionStorage only.
- [ ] Network, WS: one socket to `/api/v1/ws?ticket=...` with status 101. Its first frame is a `subscribe`.

## 2. Status

- [ ] Status shows the build, world connected, the zone servers with players, and the content feed's version.
- [ ] Restart a zone (or let one boot). Within a few seconds a "Live events" line appears ("world connected, N zone
      servers"), without a reload.
- [ ] "Reload quests" (owner or admin) answers "Quests reloaded on N zone servers". The audit shows `quests.reload`.

## 3. Quests

- [ ] Quests shows the folder tree, and search narrows it. "New script" opens an editor with the header template.
- [ ] Open a script. CodeMirror shows Lua highlighting and line numbers.
- [ ] Type a syntax error. Within about a second, Check lists it, the line is marked red, and "line N" jumps to it.
      Save is disabled. Undo it.
- [ ] **Save to draft** creates a change set ("Saved to draft change set #N"). The URL gains `changeset=N`, and the
      draft selector shows it.
- [ ] **Test** (or "Save to draft and test"): the job's output streams in below without a reload. WS frames on
      `jobs/<id>` end with `finished: true`, and the result shows. Stop the socket mid-job (devtools, Network,
      Offline for 5 s): the output continues from where it stopped (GET `jobs/<id>?after=N` while the socket is
      down, then `from` on resubscribe). It does not start over.
- [ ] **Non-ASCII output.** Test a draft whose test prints `Café – €5 𝄞` a few times (or any quest text with a curly
      apostrophe). The output shows those characters exactly (no U+FFFD), nothing is doubled, and the job ends with
      its result. Repeat with the socket offline mid-job (polling from the byte offset): the same.
- [ ] **Save and publish** as the owner: "Published as content version V". The Status page and other open tabs see
      the new version (`content.version` event).
- [ ] **In game.** Run `utils/control/smoke/quest_live.sh` as usual, or by hand:
      `playprobe --quest` on a `.quest` that hails the NPC whose script you published, with `expect-chat` on the new
      line. It passes.
- [ ] **409 merge.** Open the same script in two tabs. Publish an edit in tab A. In tab B, edit and Save. Tab B
      shows "someone published this script after you opened it", then the side-by-side view (theirs left, yours
      right). Copy a line with the arrow, press "Use my side", then Save again: it succeeds, and the change set
      row's base is the newer publish. Repeat with "Take theirs, drop mine": the editor shows theirs.
- [ ] **History** lists the git versions (when `quests_git` is set; otherwise it says why it does not). Clicking a
      sha shows its body and diff. "Restore this version" makes a change set and opens it.
- [ ] As a content developer (no `quests.edit`), the editor is read-only and says so. Save and Publish are hidden.
      Test still works on the published script.

## 4. Change sets and the review step

- [ ] Change Sets lists the sets with a state filter, and "waiting for review" filters to submitted. Creating a set
      opens it.
- [ ] **Content developer:** edit a content row (section 9's row form, hsctl, or a quest-data draft). Validate
      shows the problems and warnings. The button reads "Submit for review" instead of Publish. Press it: the
      state becomes `submitted`. The owner's open Change Sets page updates on its own (the `changesets` event).
- [ ] **Owner or admin:** on the submitted set, **Reject** with a note: the state is `rejected` and the note shows.
      The developer edits and submits again. **Approve and publish**: the state is `published`, then `live` once
      world adopts (`live_state` updates without a reload). The audit has `changeset.submit`, `.reject`,
      `.approve` and `.publish` rows.
- [ ] A row's diff: a script shows a line diff, and a table row shows a before/after column table. "Remove from the
      draft" removes the row.
- [ ] **Revert** on a published set makes a new draft that undoes it. **Abandon** on a draft ends it.

## 5. Audit

- [ ] Audit lists the latest rows. Filters by actor, action (`changeset.*`), target and since all work. "Older"
      pages back. A row expands to its before and after.
- [ ] Leave Audit open and do something in another tab. "N new rows" appears within about 5 s, and "Show them"
      loads them.
- [ ] As owner, "Verify the chain" says ok with a count.

## 6. Account and tokens

- [ ] Account shows the name, role, permissions, TOTP state and the number of recovery codes left.
- [ ] Changing the password works: the old one is refused, the new one works at the next login.
- [ ] TOTP re-enroll shows a new secret. Confirming with a code shows new recovery codes, and the old ones no
      longer work.
- [ ] Tokens: a new token is shown once ("shown once, copy it now") and never again. `curl -H "Authorization: Bearer TOKEN"
      http://127.0.0.1:3005/api/v1/auth/me` works. After **Revoke** it answers 401. "Show revoked" lists it.

## 7. Logout and the socket

- [ ] **Log out**: you are back at Login, sessionStorage is empty, and the socket closed with code **4401** (devtools
      WS frames). The old token in another tab now gets 401, and that tab goes to Login with "Your session ended".
- [ ] Each tab has its own session (sessionStorage is per tab), so logging out in one tab leaves the other logged
      in.
- [ ] Leave a GUI tab open and quiet for over a minute: the socket stays open (hs-control pings every 30 s and the
      browser answers by itself). Suspend the SSH tunnel's process (`kill -STOP`) for 2 minutes, then resume it:
      the old socket was dropped by hs-control (75 s with nothing heard) and the GUI reconnected with a new ticket.
- [ ] Disable the logged-in account from another owner session (`hsctl admin disable NAME`). Its open GUI's socket
      closes with 4401 within 15 s (the re-check), and its next request lands on Login.

## 8. Host and Origin

- [ ] `curl -H 'Host: evil.example' http://127.0.0.1:3005/api/v1/health` answers 403 `host_refused`.
- [ ] `curl -X POST -H 'Origin: http://evil.example' http://127.0.0.1:3005/api/v1/auth/login -d '{}'` answers 403
      `origin_refused`. `gui_http.sh` covers the same for the socket.

## 9. Content, Policy and Admins (slice 8)

Log in as the owner in one tab and as the content developer in another (each tab has its own session).

- [ ] The header shows **Draft** with "a new one at the first edit" and the open drafts you can edit (yours; an
      owner or admin sees others' too). "open" goes to the chosen change set. The choice is per tab.
- [ ] **Content** lists the tables by section (NPCs, Spells, Items, AAs, Fellowship, Loot, Merchants, Factions,
      Tasks, Spawns, Client policy). `spells_new` carries the "affects running buffs" badge. A table the database lacks
      says so; a read-only one gives its reason.
- [ ] A table page: search by name and by id, the zone filter on `spawn2`, a column filter (`?level=10` on
      `npc_types`), "More" pages on. The URL follows the search (reload keeps it).
- [ ] A row (an `npc_types` row): the form is grouped Key, Name and search, References, Columns, Kept by the server.
      Key and server columns are read-only. Each column shows its type and limits.
- [ ] **Checked as you type:** `level` 300 on a `tinyint unsigned` says "300 is above 255" under the field and Save is
      disabled; letters in a number, a too-long name, an enum value not in the list, likewise. NULL is a checkbox on
      nullable columns only.
- [ ] A reference (`loottable_id`) shows "open loottable", which opens that row. "Refers to this row" lists the
      spawn entries naming this NPC (with "all" when there are more than 100).
- [ ] **Save** with no draft chosen: "Saved to change set #N (a new draft)", and the header now shows #N. Only the
      changed columns are sent (devtools: the PUT body's `row` holds them, with `partial: true` and `base_hash`).
      Change one more column and save: the same change set, one row.
- [ ] A **spell** row shows the note that running buffs keep the data they were cast with.
- [ ] **Copy as a new row** opens a new-row form with the values and an empty key; saving inserts it in the draft.
      **Delete in the draft** adds a delete; "take it out of the draft" removes the row again.
- [ ] **Stale form:** open a row, publish a change of it from another tab, then save here: the page says someone
      published a newer version, and **Rebase my edits** reads it again and keeps your changed columns (a column both
      changed is marked). Saving then succeeds.
- [ ] **Change set page:** each content row shows "N of M columns changed", a Before/After table of the changed
      columns ("show unchanged columns" shows all), long text as a line diff, and links to the row page.
- [ ] **Conflict:** draft a change of a row, then publish another change of the same row from another tab. Validate:
      the row is marked "Conflict: changed since it was drafted". **Compare with the row now** shows the draft's base,
      theirs, mine and the result. **Take theirs, reapply mine** (devtools: a PUT with `rebase: true` and the current
      `base_hash`) and Validate passes. An insert whose key now exists offers "Make it an update of that row" (devtools: one PUT with `op: update`,
      `rebase: true` and the row's `base_hash`, no DELETE; if the row moved again it answers 409 and the drafted
      insert is still in the draft with every column); a
      row that no longer exists offers "Take it out of the draft".
- [ ] **Spawns:** a change set with `spawn2`/`spawngroup`/`spawnentry` rows shows the "spawn points" choice; "repop the
      zones now" shows the warning; Validate names the zones.
- [ ] **Review rule, content developer:** the buttons are Validate, **Submit for review** and Abandon; never Publish
      or Approve. Submitted, the page says it waits for an admin or owner. The developer cannot open another
      developer's draft for editing (no Save on its rows, not in the header's list).
- [ ] **Review rule, owner:** on the developer's submitted set: Approve and publish, Approve, Reject (with the note),
      Abandon. On the owner's own draft: Publish and Submit for review; its own submitted set offers no Approve
      ("Waiting for an admin or owner other than its author"). An approved set offers Publish. A published set
      offers Revert only.
- [ ] **Policy** lists `[qol]`, `[client]` and the other known sections with each key's kind, the server keys marked,
      the value now and with the draft. Editing a value and **Save** puts it in the draft; the "With the draft" column
      and the client form's diff show it; "undo in draft" takes it out. A key Hailstone does not know (Add a key) is
      kept with a warning. A value with a line break is refused before sending. The size line shows the client form
      against 16,384 bytes; an invalid draft shows the validator's errors.
- [ ] **Publish the policy draft** (owner): a bit-1 Hailstone client gets the change live (`policy_live.sh` covers it
      with a probe).
- [ ] **Admins** (owner): every account with role, state, TOTP and last login. **New account** shows the temporary
      password once. A role change asks first and shows "NAME is now ROLE". Disable asks and says sessions end and
      tokens are revoked; Enable undoes it. Reset shows a new temporary password. Your own row says to use Account.
- [ ] **Admins** (an admin account): only gm, content developer and read-only accounts can be changed; owner and
      admin rows say why not; the role list offers only those three. A content developer has no Admins link.
- [ ] **In game:** `gui_content_live.sh` passes (a spell renamed through the GUI's requests is seen by the probe).
      Or by hand: rename spell 3 on its row page, publish (or submit and approve), and `playprobe --quest` with
      `expect-spell-name 3 <new name>` passes; then Revert the change set and publish the revert.

## 10. Quest data editors (slice 9)

Quest data is the say and trade rules a script runs with `quest.data("NAME")` (docs/server/quest-data.md). Use
`qeynos/Captain_Tillin` (or any published quest data that a published script runs). Open it from **Quest data**.

- [ ] **The list** shows each quest with its title, its say and trade rule counts and who changed it last; the search
      narrows it. **New quest** refuses a bad name before opening (spaces, `..`, more than 64 bytes) and opens an
      empty quest; a name that exists opens that quest instead and says so.
- [ ] **Conversation tab:** each say rule shows its keyword chips (× removes, Enter adds; "advanced" shows the match
      kind: contains, Lua pattern, regex), stop, the note, up/down/remove rule, its conditions and actions as forms
      from the kind registry (labels, a select for enums and forms, item, faction, spell, task and NPC pickers that
      search the content tables). The greeting rule (it answers "hail") is marked.
- [ ] **Edit Tillin's hail reply:** add `{link:m9 topic}` with the `{link:...}` button. The preview shows `[m9 topic]`
      as a link and `{name}` as `<name>`. The byte counter reads "N / 999 bytes (tokens at their longest; M as
      written)"; pasting text past 999 bytes turns it red with "too long" and Save and publish waits. For a `message`
      form the limit is 4095.
- [ ] **Dead links:** the rule shows "[m9 topic] matches no say rule (a dead link)" and the Check panel lists it.
      **Add say rule**, keyword `m9 topic`, **Add action** "Say, emote or message" with text `GUI M9 topic answer.`:
      the warning goes, the new rule says "Linked from: rule 1", and the **Links** tab shows rule 1 leading to it. A
      rule no reply links to (other than the greeting) is noted as unlinked; a rule after a stopping rule with the same
      keyword says it can never fire.
- [ ] **Steps:** a step missing a required argument (an item with no item) is marked and its problem named; changing
      a say's form to `message` shows the color argument, back to `say` hides it again. A kind the GUI does not know
      shows as JSON and is kept as it is.
- [ ] **Turn-ins tab:** a rule's hand-in (up to 4 items, each with its count, the item picker shows the name), money,
      conditions before or after the hand-in check, return items, rewards; a 5th item is refused.
- [ ] **Quest and JSON tabs:** title, enabled and notes; the JSON tab shows the canonical document (tab indent, one
      step per line); a hand edit there and **Apply JSON to the form** takes it, or names the problem; a document
      naming another quest is refused.
- [ ] **Server check:** after typing stops, "Server check: compiles, references found (N bytes compiled)"; an item id
      that does not exist is named as an error.
- [ ] **Save to draft** puts the quest in the header's draft (or a new one, which becomes the header's draft); the
      change set page shows the hs_quest row with a line diff of the document and an "edit" link back to the editor.
- [ ] **Conflict:** with the quest open, change it elsewhere (hsctl `cs doc` or a second browser) and publish that;
      then Save: the page says it changed since you opened it, shows theirs (−) against yours (+), and offers **Keep
      mine, based on theirs** (your document, now based on theirs: their change is gone unless you redo it) and
      **Take theirs, drop mine** (their version in the form).
- [ ] **Review rule:** as the content developer the button says **Save and submit for review** and the set is
      submitted; the owner approves and publishes it on the change set page. As the owner, **Save and publish**
      publishes directly ("Published as content version N").
- [ ] **Test:** **Test** (or "Save to draft and test") runs the test runner over the scripts naming the quest with
      the draft's document in place, and streams its output.
- [ ] **History** lists the commits of `quest_data/NAME.json` in the content repository.
- [ ] **In game:** `gui_quest_data_live.sh` passes. Or by hand: publish the edit above, then in game hail
      Captain_Tillin (the reply carries "(GUI M9)" and a `[m9 topic]` link), click it or say `m9 topic` (he answers
      "GUI M9 topic answer."); then Revert the change set, publish the revert, and hail again (the old greeting).
- [ ] **Delete quest** puts a deletion in the draft (asks first; the page then offers "Take it out of the draft").
      Take it out again; do not publish it.

## 11. Deploy (D5-7)

- Sign in without deploy.read and check that Deploy is hidden. With read access only, view the current deployment and confirm the controls are disabled or absent.
- With deploy.run, choose two staged releases, select Zones only and click Plan and verify. Check the plan rows and stage result. Change a release or toggle Zones only and confirm Start deployment is disabled until the new plan passes.
- Start a test deployment. Compare the current step with hsctl deploy status, pause and resume. Verify the rollback control requires deploy.rollback. Cancel the confirmation once and check that the run continues.
- Roll back during observation and check the recorded reason. Refresh releases, repeat and commit during observation. Confirm the release and final deployment state after reloading the page.

## Record

| Date | Build | Who | Result | Notes |
| ---- | ----- | --- | ------ | ----- |
|      |       |     |        |       |

## NPC search acceptance check

On matching disposable content, collect the beta `npc_types` projection
and all HS Control `npc-search` pages in ascending ID order. Use the format
in [compare_npc_search.py](compare_npc_search.py) and compare six named
queries across the two APIs. Include a literal substring, numeric ID,
level range, class and race selections, body type and two combined column
predicates. Verify sorting in both directions with repeated values and
explicit zeros. Change a pending filter on page two and try **Next**.
Reopen the saved hash URL. Check reader, editor and denied sessions.

Copy a synthetic NPC, set a fresh ID and name, and publish after review.
Confirm the copy appears, edit one statistic, publish again and verify
the new value. Delete the unreferenced copy through a third reviewed draft.
Compare the entire original row with its initial snapshot.

## Zone NPC and template acceptance checks

1. Use the private beta snapshot from the spawn editor check. Collect
   every page of NPC search IDs as decimal strings in a JSON object
   keyed by query string, for example `zone=qeynos&version=0`. Include a
   second version, shared version -1, empty results, name and level filters.
   Run `python3 compare_zone_npcs.py beta.json searches.json` from this
   directory. Check uppercase grouping separately in the dashboard.
2. Select a version populated with disposable templates only. Preview
   a random range and a 150 percent HP edit. Stage the percentage edit,
   check rounded values and confirm published rows are unchanged. Use
   separate reviewer and publisher accounts and compare every changed
   value. Review and publish a revert and check the original rows.
3. Open a disposable template. Check combat suggestions, radius display,
   special ability 24 and linked loot counts against the database.
   Load authorized local face, race and equipment sheets and the race
   inventory. Verify that selection updates the intended fields and
   sends no assets over the network. Check color preservation for a
   style without a color layer.
4. Stage and publish the appearance and combat changes. Spawn a fresh
   copy next to a synthetic character. Use a disposable zone quest to
   report level, race, gender, face, hair and beard styles and colors,
   both eye colors, aggro and assist radii, attack delay, ability 24
   and max HP to that client. Compare with the published values.
   Revert through review and compare the complete row.
5. Compare assignment counts with independent database queries. Try
   empty searches, missing IDs and matching numeric IDs in spell and
   spell effect lists. Assign one record per selector, publish together
   and read back all six references and their targets. Review and publish
   the revert and compare the full template with its original snapshot.

## Task editor acceptance check

Use two isolated copies of the same content and synthetic roles. Capture
the raw beta tasks, activities, set links and class support. Capture HS
Control pages, details for every task and filtered results as described
in `compare_tasks.py`. Run `python3 utils/control/smoke/compare_tasks.py BETA CONTROL`.

1. Open a task as a reader. Complete its first simulated objective, check
   the next unlocks and reset the preview. Verify no draft was written.
2. As an editor, stage a quest with two required script-driven activities,
   the second requiring activity zero, and a single ordinary item reward.
   Validate and submit. Have another operator approve and publish.
3. Assign it to a fresh test character. Advance activity zero once.
   Publish a title change with the character connected. After the Tasks
   reload, verify the new title and the original first activity counter.
4. Advance the final objective twice. Confirm one completion, one item
   and no active copy after disconnect. Revert the title. Validate a
   revert of the original creation and expect rejection for saved history.
   Publish and revert a second unused copy and verify its children are gone.
5. In disposable single and split databases test a cyclic prerequisite,
   an absent prerequisite, a zoning lease and existing solo and shared
   progress. Confirm all rejected changes leave published rows intact.

## Faction acceptance check

1. Export both beta faction editor directories, raw faction definition
   tables, task rewards, item modifiers and NPC assignments. Compare with
   the two HS Control directories, filtered pages and details using
   `python3 compare_factions.py beta.json hs.json`. Keep exports private.
2. Inspect modifiers, bounds, standing reaction signs and temporary versus
   silent changes. Check the first and last pages on a template with
   thousands of NPCs, then search across pages and stage a move with
   hidden selections. Check stale responses, incomplete lists and the
   500 selection limit. Use synthetic characters only for standing tests.
3. In a disposable cluster publish a faction with base 100, bounds
   −900 to 1200, class 1 modifier +20 and race 1 modifier +7. Publish an
   NPC template naming it as primary and as a standing entry. Assign the
   template to a test NPC. Spawn a fresh copy for each measurement.
4. On one connected race 1, class 1 character with no prior standing,
   use a local quest to report the template, primary faction,
   `GetCharacterFactionLevel` and `GetModCharacterFactionLevel`. Increase
   base to 200, then revert the base and finally the initial publication.
   Wait for each reviewed change to go live before spawning and sampling.
   Expect raw standing zero throughout, adjusted standing 127, 227, 127,
   zero and both NPC IDs cleared on the final sample.

## Loot acceptance check

1. Export the beta lists named in [compare_loot.py](compare_loot.py)
   from the disposable content database through the beta API. Keep full
   table, link, drop and item-entry columns. Include ID and name for
   NPCs and items, NPC loot table IDs, item icons and global loot table
   assignments. Save HS summaries from every `loot-tables` page under
   `all`, search and `loot-choices` pages keyed by query string under
   `searches` and `choices`, and full `loot-table` records keyed by ID
   under `details`. Include shared drops, empty tables, paginated and
   empty searches, and filters on both a drop and an item.
   Run `python3 compare_loot.py beta.json hs.json` privately.
2. Clone a table, then clone a drop. Check shared versus independent
   links. Inspect add, unlink and remove previews, stale selection,
   missing items, oversized charges and a weight above 100. Confirm
   that global references prevent removal. Check published rows before
   and after staging and verify that every draft has the intended keys.
3. Assign a new table to a synthetic NPC with one linked drop containing
   one item. Set link probability and item chance to 100, multipliers,
   minimum and limit to 1. Review and publish, verify the Loot reload
   and spawn a fresh NPC. Use the kill, loot and inventory steps of
   [content_live.quest](content_live.quest). Revert through review and
   verify that all four records are gone and the NPC is restored.
4. Publish a new table with no links. Set minimum, maximum and average
   cash to 1234. Assign it to the same test NPC. Spawn it on its own.
   Have a local quest report the table ID and copper total from
   `GetCopper() + 10 * GetSilver() + 100 * GetGold() + 1000 * GetPlatinum()`.
   Confirm the client receives 1234. Publish a reviewed revert and
   verify the table is gone and the original assignment is restored.

## Merchant acceptance check

1. In two disposable installations with the same fixture, export all
   beta `merchantlists`, NPC IDs, names and merchant IDs, plus item IDs,
   names, base prices, icons and stack sizes. Use the beta spawn snapshot
   from the next check. Keep raw files private. From HS Control concatenate
   all `GET merchants` pages into `all`, map filter queries to responses
   under `searches`, and map every merchant ID to `GET merchant?id=`
   under `details`. Include NPC name, inventory ID, item name and ID,
   zone version 0 and -1, literal wildcards, empty results and paging.
   Run `python3 compare_merchants.py beta.json spawns.json hs.json`.
2. Open **Merchant lists**. Check linked NPCs and zones. Verify that
   missing items and slot zero remain visible and blocked from editing,
   swaps and deletion. Check stale selections before creating a draft.
3. Use an unused merchant ID on a synthetic class 41 NPC. Publish
   slots 1 and 2 containing a torch (13002) and iron ration (13005).
   Open the shop with a funded level-one character using playprobe
   `--shop NAME --shop-fallback 0 --buy Torch`. Confirm delivery and cost
   with `python3 check_merchant_shop.py before.log 1=13002 2=13005 --bought 13002`.
4. Swap the two entries and set the ration's minimum level to ten in
   the same draft. Confirm published rows have not changed. Validate,
   review and publish, then check the Merchants reload. Reopen with the
   same character, omitting the purchase flag. Use
   `python3 check_merchant_shop.py restricted.log 2=13002`. Revert through
   review and compare all fields and the two original slots.
5. Remove the entire list through review. Reopen the shop and run
   `python3 check_merchant_shop.py empty.log`. Revert the removal,
   verify both rows and revert the initial creation. Keep all client
   logs and operator configuration outside the repository.

## Spawn editor acceptance check

1. On matching disposable installations, use the four beta collections
   listed in [compare_spawns.py](compare_spawns.py). Collect HS Control
   `spawn-npcs` searches for name, ID, assigned and unassigned templates,
   multiple zones, offsets and empty results. Collect `spawn-groups` by
   group and NPC, including siblings, missing groups and shared points.
   Compare both private files with the script.
2. Use new IDs with no Runtime overrides. In one draft add a passive
   synthetic NPC named `HsSpawnBeacon`, a spell list and entry, a group,
   a membership with chance 100 and condition filter 1, and a version 0
   point near a test character. Validate and check the affected zone.
3. In that isolated zone, use a GM client to check
   `expect-no-spawn HsSpawnBeacon`. Publish after independent approval
   with repop. Verify the group and zone in the published effects, live
   delivery, `expect-spawn HsSpawnBeacon`, and the point ID and coordinates
   with `#show spawn_status POINT_ID`. Check the spawn holds for three
   seconds. Revert through review with repop. Check absence, zero matching
   points and removal of the test rows.
4. Reapply the test draft. Verify a developer cannot change Runtime status.
   Disable instance 0 as a publisher, reject a stale update, explicitly
   enable instance 33 and confirm 34 still inherits disabled. Reset 33.
   Verify the current NPC stays loaded. Run `#repop` in the disposable
   zone and verify absence. Reset the base, repop and confirm the NPC
   returns. Verify both overrides are gone before reverting the test draft.
5. In a separate disposable group create 513 distinct synthetic zone
   short names on its points. Request a repop when publishing a group
   edit. Confirm refusal and an unchanged group. Discard the fixture.

## NPC spell list acceptance check

Collect matching private snapshots using the keys in
[compare_npc_spells.py](compare_npc_spells.py). Read all pages in ID order
from the beta's `npc_spells`, `npc_spells_entries`, `npc_types` and
`spells_news` collections and HS Control's `npc-spell-lists` and
`content/npc_spells_entries`. Include name fragments, exact IDs and
empty results. Compare offline. Check links for an unspawned NPC and
one with multiple spawn zones. Create, edit and remove a separate
synthetic list with an entry in each tool. Verify the baseline.

In a disposable zone spawn Amberwisp (level 1) and Cedarwisp (level 2).
Give both the same child list. Use the following rows with maximum level
255 and no content filters.

| List | Spell ID | Type | Minimum level | Priority |
| --- | --- | --- | --- | --- |
| Parent | 6 | 256 | 1 | 1 |
| Parent | 9 | 2 | 1 | 2 |
| Child | 6 | 256 | 2 | 3 |
| Child | 12 | 2 | 1 | 4 |

Target each in order and issue `#show spells_list`. Publish a reviewed
edit of child spell 6 to minimum level 1 and priority 7. Repeat both
queries after the live reload, then again after a reviewed revert.
Stay in the same zone throughout. Run
`python3 utils/control/smoke/check_npc_spell_reload.py PRIVATE_LOG`
on the client transcript. The three pairs of counts should be 2/3,
3/3 and 2/3. The script also checks every spell ID, type and priority.

## NPC emote acceptance check

Use a disposable database with synthetic NPCs and accounts. Run matching
builds of the dashboard, controller and zones. Keep Spire available.

1. Give two NPC types the same nonzero emote group with one **Hailed**
   line and a separate **On spawn** line. Spawn both types. Record the
   original lines and the content version.
2. Search for the group, **Hailed** and **Say** together. Verify the zero
   delivery code is present in the request and the spawn line is excluded.
   Inspect the published group and confirm both NPCs and both lines appear.
3. With only content read access, verify the save controls are unavailable.
   Send a direct row PUT to a draft and expect 403. Confirm no row changed.
   With edit access, send an invalid event (9), delivery (4), group (0)
   and oversized text as separate requests. Expect 422 on each.
4. Draft a hail line containing `100% ready, $name. Greetings to all $classp!`.
   Verify both NPCs still use the old line. Submit a second change against
   the original row in a separate draft to exercise stale validation later.
5. Review the affected NPCs in the first change set. Approve and publish.
   Verify the audit entry and the NPCEmotes reload. Hail both NPCs without
   respawning them. Check the literal percent sign, target name and plural
   class. Confirm the spawn line is unchanged.
6. Validate the stale draft and check the conflict. Abandon it. Revert the
   first publication through a new reviewed change set. Verify the old hail
   line on both NPCs and after a zone restart. Discard the test installation.

## Queued currency acceptance check

Use a fresh disposable cluster with migration 42, one synthetic character,
a published currency and no other writers. Follow the setup in
[Currency lookup](../../../docs/server/management.md#currency-lookup).
Never enable strict admission for the first time on a running cluster.

1. With delivery disabled, confirm the existing login path still works.
   Stop all hosts. Enable delivery and the two enforcement rules on all
   hosts. Confirm a login and camp. In a separate negative run, start a
   host with delivery enabled but a missing enforcement rule. Entry must
   fail without touching the balance.
2. Grant the three read permissions. Check history, then post an adjustment
   without `players.manage` and expect 403. With management access, look up
   the character's zero balance. Enter 37, an exact name and a reason.
   Drop the successful response and retry the identical request. Verify one
   receipt and one audit entry, and a saved balance of zero before entry.
3. Log in again and camp. Verify the saved amount is 37, history says
   applied and replay returns the existing receipt. Post a fresh request
   with the original zero expectation and expect 409.
4. Queue a subtraction of 12, reconnect and verify 25. Set zero and
   reconnect again. Verify the saved row disappeared and all three receipts
   remain visible. Compare those amounts and stale refusal with the beta.

## Mercenary copy

Repeat with a suspended source carrying a future deadline and an active
source. Confirm the first copy retains the deadline and the second has
zero. Both copies must be suspended. Check their names and free slots
against the previews, then verify that removing a source buff leaves the
copy unchanged.

Use the same disposable owner and saved buff fixture as the persistence
check. Stop supervision and run the controller in offline maintenance.
Confirm the ordinary service rejects the action and a read-only token
gets 403. As a player manager, preview the first free slot. Try a short
reason, an embedded tab and a changed spell ID in the submitted snapshot.
Check for 400, 400 and 409 respectively. Submit the original preview with
a valid reason and verify the suspended copy and independent saved buff
IDs. Compare durations, counters and instrument modifiers. Check the
audit record by new mercenary ID. Replay the request and expect 409.
Force an audit insert error on the next copy in the disposable database.
Compare all parent and child rows before and after and remove the error
trigger. A subsequent preview should offer the same unoccupied slot.

## Mercenary activation and names

With a suspended copy, verify a future suspension deadline blocks a switch
and leaves the original active. Test mismatched confirmation, reader access
and a stale preview. Activate the copy after the timer expires. Check
exactly one active row, then suspend and reactivate it. Verify the three
audit records. Restart, log in, check the active ID and fade a copied buff.
After camp, compare the stored name including spaces and confirm the original
buff is unchanged. With unrestricted renames disabled, grant one scripted
rename, submit it through the client and reconnect. Submit another name
without a grant. Verify the first name persists and the grant is consumed.

## Mercenary creation

For a smoke test, use a disposable offline database with an empty roster
and confirm that reasons `éééa` (7 bytes) and `éééé` (8 bytes) are
rejected and accepted respectively. Also check that 100 `é` characters
(200 bytes) pass and adding `a` fails. Preview and create once, then
verify the returned ID, suspended state, 1 HP, no buffs and exactly one
audit record. Try a reader account, occupied slot, altered preview, replay
and forced audit failure, comparing mercenaries and saved buffs before and
after each. Finally, record current and maximum HP, activate, log in
headlessly and check grouping, HP percentage and every preserved camp
field.

## Mercenary saved fields

Suspend a disposable mercenary copy and record its values. Save valid
changes, including resources and timer, and verify them. Test reasons at
7, 8, 200 and 201 bytes. Expect read-only, invalid and stale requests to
fail. Restore the original. Force audit failure and confirm mercs and buffs
remain byte-identical.

Verify that an unknown legacy stance survives an unrelated edit. Choose a
template with stats, armor and weapons for the owner’s level. Set a
supported stance and confirm the diff. After login, check the owner,
template and stance IDs and saved spell with Lua. Camp and compare the
stored values. Reject an unknown template, an out-of-range stance and a
stale replay.

## Mercenary transfers

In offline maintenance, suspend the mercenary first. For a slot change, the destination
character ID defaults to the current owner. Choose a zero-based slot below
the smallest configured cap. Select **Review move**, then verify both names,
both IDs, and the buff count. Type the exact mercenary name and a reason
of 8 to 200 bytes, then select **Move mercenary**.

Create a disposable cluster and record the suspended mercenary's spell 269
duration from its buff snapshot. Save the original quest, transfer the
mercenary through HS Control, and activate it for the new owner in slot
zero. Install the probe in the disposable cluster’s active quest store.
Log in with the headless game client and verify grouping, then repeat the
login with the database probe. Use Lua to match the receiving owner ID and
mercenary ID, capture the live spell 269 ticks, and require a positive
value no greater than the snapshot value. Camp, then require exactly one
saved buff for spell 269 under the same owner and slot, with positive
ticks no greater than the live reading. Restore the original quest even if
an assertion fails.

## Mercenary suspension deadline

For smoke testing, use only a disposable fixture and record its original
state and timers. With the fixture suspended, save a known future deadline
after checking all three previews, name and reason. Confirm that the value
persists, the mercenary remains suspended and any existing owner-wide
cooldown remains. Log in and camp with no other mercenaries, then return
to offline maintenance. Clear the deadline and confirm that the separate
cooldown survives. Finally, remove only the exact test timer and restore
the recorded original state.

## Mercenary history

Use an account with storage and audit permissions. Check a copy under
its source ID and its own ID. Delete the copy and load its ID manually.
Verify that both events remain visible. Alternate suspension and activation
on a disposable owner until there are more than 25 events. Follow the
cursor and compare the combined IDs, reasons and count with the audit
table. Switch IDs while loading and confirm a late answer cannot append
to the new history. Check an ID without records and a reader without
audit permission.

## Mercenary deletion

Use only the disposable copy. Compare the source and copy rows, including
saved buffs, before attempting deletion. Check denial for a reader, a
wrong-case confirmation, a short reason and a changed snapshot. Reject
an audit insert and verify that all rows survive. Remove the test trigger
and confirm the exact name. Verify the copy and its buffs are gone, the
source is unchanged and the audit log has one successful deletion.
Replay the original request and check for a conflict. In the mock browser
walk, interrupt a delete response. Check the refreshed roster and the
warning about an uncertain outcome.

## Mercenary reference search

For a smoke test, start creating a mercenary and select an owner with
**Find new owner**. Start a transfer and select a destination with **Find
destination owner**. In both add and edit buff forms, use **Find buff
spell** and confirm that the chosen spell sets SpellId. Check once with
DurationFormula at zero to confirm it is filled, and once with a nonzero
value to confirm it stays unchanged.

## Saved buff editing

For a smoke test, create a disposable offline mercenary, save spell 269
with 180 TicsRemaining, 360 InitialDuration and synthetic values
elsewhere, then edit and save its TicsRemaining. Add a second valid buff
and delete it using its exact spell ID. Confirm that an invalid SpellId
and reasons of 7 or 201 bytes are rejected without changing saved data.
Log in, verify that only spell 269 loads with the edited duration,
allowing for elapsed ticks, and confirm that its saved entry was consumed.
Camp, check the newly persisted remaining and initial durations, then
clean up the disposable data.

## Mercenary buff persistence

Use the [failed save procedure](mercenary-save.md) to check atomicity when a buff insert fails during camp.

Use one synthetic owner and one mercenary. Record two saved buffs in
MercBuffId order and inspect active slots on login. Fade the first,
camp and inspect saved rows. Log in, fade the remaining buff, camp and
check the empty save. Log in again to check for resurrected buffs.

Test rejected activation on the same disposable owner. Use one valid
spell followed by spell zero, then one more valid row than the effective
`Spells:MaxTotalSlotsNPC` setting permits. Finally reject deletion with a
temporary database trigger on the isolated buff table. For each case
confirm the mercenary stays inactive and compare all saved fields in
MercBuffId order before login and after camp. Remove the trigger and
retest the same valid row to demonstrate recovery.

For full snapshots run `python3 -B utils/control/smoke/test_mercenary_buffs.py FILE`.
Use a private JSON array ordered saved, resumed, faded, reloaded, cleared,
final. Each observation has phase, merc_id, active and buffs. Each buff
has spell_id, remaining and initial. Use integer IDs and durations and a
boolean active flag. Capture initial durations directly for full evidence.
A probe reporting only remaining ticks supports a separate partial check.

## Whole recipe comparison

On matching private fixtures run
`python3 utils/control/smoke/compare_recipes.py BETA CONTROL`. Capture
the complete directory, skill counts, filtered pages and a sample spanning
all roles, nullable fields, missing references, learning books and world
containers. The script describes both JSON layouts.

1. As a reader, open the dedicated editor and inspect linked items. As an
   editor, clone a recipe. Compare every field and child row, including
   learning bits and zero expansion bounds. Verify fresh IDs, a disabled
   copy and a separate draft. Review the diff before publication.
2. Try enabling an identical copy. Verify rejection. Give the copy a
   distinct ingredient and enable it. Use a non-GM character with one
   portable tradeskill bag, single nonstacking inputs and an empty cursor.
   Set never fail, keep the bag and use a normal item reward.
3. Combine twice across a reconnect. Save the first product off the cursor
   before repeating. Verify two consumed ingredients, exactly two products,
   the retained bag and a made count of two. An acknowledgement alone
   cannot establish success.
4. Check an unmatched input remains in the bag. Test a high-trivial
   recipe with never fail cleared until a failed attempt occurs. Check
   the configured failure item and no increase in made count on failure.
5. Revert activation and combine the original. Validate deletion of the
   learned recipe and expect refusal. Revert a separate unused clone
   and verify no child rows remain.

## Tradeskill and currency acceptance check

Use a disposable schema with synthetic items, two recipes, a test NPC, a
task and a currency definition. Record the starting content version.

1. Find the currency by item name. Check the item link and the two usage
   lists against the seeded NPC and task. Try a direct definition update
   as an administrator. Expect 403 and an unchanged draft.
   With only content access, confirm that the holder list and replacement
   preview are absent and both direct API reads return 403. Add player and
   log read access. Seed 51 balances including deleted and missing owners.
   Compare both pages with SQL, filter by name and exact ID and verify the
   totals stay fixed. Follow an active holder to Player storage and back.
   Seed a second currency so one combined amount equals 4,294,967,295 and
   one exceeds it. Preview the replacement. Check only the second appears
   as overflow and neither balance changed. Switch targets and verify that
   the previous results disappear.
2. As a reader, try adding a recipe entry to a draft. Expect 403. As an
   editor, try a component count of 11 and expect 422.
3. Move the only component of an enabled recipe to the other recipe.
   Validate the draft. Expect the original recipe to fail validation and
   both stored recipes to remain unchanged. Repeat with a missing item.
4. Create a quest recipe, a world container and ten components in the same
   draft. Validate without a success product. Add an eleventh component on
   another row. Verify validation rejects the aggregate and leaves no new
   recipe or entry in the published tables.
5. Stage the same ingredient in two independent drafts. Publish one,
   verify the other conflicts and check the live combine in a test zone.
   Verify ingredient consumption, rewards and failure returns separately.
   Revert the published change and verify the original recipe works again.
   Check the audit trail and discard the installation.

### Bot spell acceptance check

For the five-phase regression use a fresh level-one cleric named Skyward,
a grouped owner and a synthetic Lua marker that reports
`BOT_PRESENT_` followed by the bot entity ID. In each phase print the marker,
target the owner and use `^hold byname Skyward` followed by
`^cast 1 byname Skyward` for a help response even when healing is possible.
Use `^hold clear byname Skyward` before `^cast spellid 205 byname Skyward`.
Allow the bot enough mana and time to finish other casts. Confirm each
reload is live before requesting the next phase.

Record a baseline, then publish an immediate parent containing True North
and change Minor Healing's minimum to two. Publish a level-ten direct
override for True North. Revert each publication separately in reverse
order. Check all five phases with
`python3 utils/control/smoke/check_bot_spell_reload.py PRIVATE_LOG`.
Keep client logs private.

Additional coverage for installations with custom bot settings follows.

1. Use a disposable content database with migrated bot tables. Seed a cleric
   header (3002), a custom parent and spells with distinct names. Load one
   bot in each of two test zones and look up a missing list to cache a miss.
2. Under **Content → Bot spells**, filter by Cleric and Regular Heal. Check
   spell names, levels and priority. Follow the header link and expand
   **Preview bot spells**. Verify a child entry suppresses the same parent
   spell, and deleting it in the draft restores the inherited entry.
   Confirm that a reader can inspect entries and cannot stage an edit.
3. In a draft add an entry with the spell picker, then try reversed levels,
   HP over 100, type 58 and a partial bucket condition. Check the server
   refuses each invalid edit. Try a missing header or spell and verify
   validation fails with published rows unchanged.
4. Publish valid changes to a general list, its parent and the previously
   missing list. Confirm both zones receive the reload. Check fresh bots
   at both ends of the level range, including a child overriding a parent,
   a bucket gate and a player setting disabling a spell. Compare already
   spawned bots with respawned bots and check commanded spell availability.
5. Revert, verify the audit history, respawn and restart on the fixture.
   Confirm original choices and priorities return and player settings persist.

### Spire restart snapshot acceptance check

1. With `cluster.read` open **Cluster → Check Spire restart schedules**.
   Choose a synthetic version 1 schedule file. Verify the saved UTC instant,
   local time, zone, Sunday numbering, warning duration and result history.
2. Load a disabled one-time schedule with a countdown and cancellation
   requested. Confirm the active warning appears even with zero enabled.
3. Give that snapshot a malformed history entry. Verify the report warns
   about the active record and displays no stale schedule list. Choose a
   future file version and verify the status stays unknown.
4. Close and reopen the panel. Verify the report cleared, no snapshot
   content was sent to the server or saved in browser storage, and no
   process action or announcement ran.
5. With manage permission, verify **Copy to paused draft** is absent for
   an active snapshot. Load an inactive snapshot and copy a recurring
   entry. Confirm the weekdays, zone, time and warning length match.
   Verify the target is blank and enabling is disabled. Close without
   saving and check the request log. Repeat with a one-time deadline and
   verify UTC conversion. Choose a fixture target, save and verify the new
   schedule is paused. Remove the test entry.

### Scheduled zone host restart acceptance check

Use an isolated cluster with synthetic accounts and two zone hosts. Disable
any overlapping automation on the fixture. Keep the primary game server
and any shared installation out of this exercise.

1. Under **Cluster → Scheduled restarts** save a paused one-time schedule.
   Check that a viewer with `cluster.read` can see it, a caller without that
   permission cannot read it, and only `cluster.manage` can mutate it.
   Try cancelling a stale run ID and saving an old revision.
2. Enable a future UTC deadline for host A with two minutes of warnings.
   Check global chat and marquee on both clients. Cancel after the first
   warning. Check the cancellation notice, audit and history. Neither host
   should restart. Confirm a one-time schedule remains paused.
3. Schedule another test. During the countdown check that manual process
   actions conflict. Restart HS Control during the countdown and verify
   the original deadline remains. At dispatch check that cancellation is
   closed. Verify a single replacement PID, zone readiness, reconnect and
   saved player state. Host B, world, login and UCS should remain up.
4. Repeat with a stopped host, a replaced PID, an old node and a lost
   acknowledgement. Verify no fallback restart. Check a missed occurrence
   is skipped and a claimed run does not repeat after recovery.
5. Test a weekly schedule across both daylight saving transitions with the
   simulated clock. Verify overlapping countdowns consume only one active
   slot. Pause and delete test schedules and confirm no outstanding restart.

6. On the isolated single-node fixture, leave a spare host stopped. Select
   **Whole game server**, check the listed processes and dismiss the
   confirmation. Verify nothing changed. Enable it again and confirm.
   Check all zones save before world stops, all selected game processes
   get new PIDs, and control, node and unrelated helpers keep their PIDs.
   The spare must remain stopped. Verify world and zone links, client
   reconnects and saved state before accepting the result.
7. Repeat with a changed secondary world during countdown. Verify the
   entire run is skipped. Simulate a lost world link after replacement
   and verify a readiness timeout without a second restart. Remove the
   test schedules.

### Aura acceptance check

Run `compare_auras.py BETA_JSON CONTROL_JSON` on private exports using
the fields in the script header. Inspect missing item links and differing
stage metadata. Publish a temporary XP threshold for an equipped, activated
item. Boot fresh zones, grant XP once, inspect both item records, revert
and reconnect. Check the successor persisted exactly once.

Use synthetic data on a disposable installation with an aura-creating spell,
an effect spell, an NPC template and two clients.

1. In **Content → Auras**, search for each linked name and filter for
   **All friendlies**. Confirm the zero-valued filter survives navigation.
   Check that read-only users can inspect the row and cannot edit it.
2. Copy the row, choose another casting spell and change the effect spell.
   Verify the key stays fixed when editing an existing definition. Try a
   radius of 46,341 and a missing NPC. Verify the draft or publication
   fails and the published definition stays unchanged.
3. Publish a group aura and cast it. Confirm its name, visibility, icon,
   range and timed repeats on a member and a nonmember. Change the radius
   and recast. Verify the existing instance retained its original settings.
4. Revert and recast. Delete the test definition through a reviewed change
   set and confirm the linked spells and NPC still exist.

### Definitions, runtime state and player events

Use an isolated world with synthetic characters and a disposable database.
Build and run `definitions_api_test` offline. Run `definitions_db_test --disposable-fixture`
only in an isolated network with a fresh local MariaDB database named `fixture`.
The fixture creates tables and a trigger that deliberately rejects audit inserts.

* Create a title with an item requirement and a set. Grant it, reload and check
  the title in game. Verify a duplicate grant and removal of the final granted
  definition fail. Revoke, delete and repeat with a deleted character.
* Add a flag used in both positive and negative content lists. Inspect usage,
  try a rename and deletion, toggle it and reload. Confirm visibility on fresh
  spawns. Repeat with a separate content connection and a read-only account.
* Capture the isolated `status`, `cluster`, `processes` and `players`
  GET responses locally after the roster settles. Keep raw snapshots private.
  Run `python3 -B utils/control/smoke/compare_cluster.py PRIVATE_DIRECTORY`
  with the endpoint names as JSON filenames. Check occupied and empty zones,
  process restarts, missing samples and roster permissions separately.
  On updated Linux nodes allow two ten-second samples. The `nodes_with_*`
  counts include only fresh CPU, memory, disk and network readings.
  Zero throughput counts as an available measurement.
* Under Rules, search a compiled description and restore the filter link.
  Open Stored rules and check a different ruleset, visible database notes,
  search, pagination and hidden values. Confirm catalog use makes no writes.
* Compare a runtime rule with its override, save a change, try another save from
  a stale tab, reload Rules and restore the original. Check a startup-only rule
  after restart. Inspect a login with the greeting rule empty and with it set.
* Enable a synthetic player event, reload Logs, generate one event and check the
  UTC bounds and ID filters. Verify metadata only. Exercise cleanup with expired
  test rows and restore the original settings. Confirm a logs-only reader is denied.
* Start the disposable hosts with no zones. Use synthetic speech only.
  Enable collection and ETL, reload Logs, then enter the first zone. Verify
  the host refreshed the global Logs generation before boot. Speak
  once and confirm the base event links to the matching speech row. Disable
  ETL, verify the cleanup warning and reload. Speak again and confirm the
  new event has no link. Verify the first detail still exists, restore both
  settings and reload. Repeat on QueryServ when it handles player events.
* Check that a scheduled restart blocks conflicting reloads. Disconnect world
  after a reload request and verify the request appears once in audit history.

### Evolving items, logging and tools

* On a synthetic chain, stage two consecutive levels with matching items.
  Check the merged preview, validate, publish and boot a fresh zone thread.
  Verify advancement by XP and by kills, including race and zone filters.
  Attempt duplicate stages and a missing middle stage. Check persisted state,
  revert the valid change and reboot the test zone.
* Equip 8 starter items on a disposable non-GM player with synthetic stages for
  type 2 levels 2 and 3, type 3 race lists `9.36` and `136`, type 4 zone lists
  `1.45` and `145`, and type 2 minimum zero active and inactive. Set each
  threshold to 10. Wait 35 seconds after login, credit one level 2 race 36 kill
  in zone 45, then camp. Verify amount and progression are 1 and 10% for
  eligible active items and both zero otherwise. Publish a threshold of 2 on the
  matching race stage, restart the zone and repeat the kill. Revert the
  threshold, restart and reconnect. Check that one successor replaced the old
  item.
* Preserve a legacy Detail output while changing another log destination.
  Check denied, cancelled and stale edits. Reload Logs and confirm the intended
  console, file and GM say outputs. Confirm Discord forwarding stays unchanged.
* Follow a reference in both directions and compare expansion counts with a
  grouped query on the disposable content database. Test a zero minimum, an
  unrestricted row and an empty table.
* Round-trip each calculator with known high bits and unlisted bits. Check
  RoF2, the power source slot and a two-entry NPC code with signed parameters.
  Verify that opening the calculators and changing values produces no writes.

### Zone dashboard and world lock

Set `BETA_SOURCE` to the root of the extracted Valorith beta source and
`PLAYWRIGHT_CORE` to the local Playwright Core module. This script starts
its own loopback mock with synthetic players and hosts. It checks the
beta filters, paged roster, that world reports do not clear process or host
telemetry, and world lock responses including a lost acknowledgement. Stale
metric aging is covered by the dashboard unit test. No running game is needed.

```sh
build/node/bin/node utils/control/smoke/compare_dashboard_browser.mjs "$BETA_SOURCE" build/bin/hs-control-web
```

### Process logs, categories and local log files

Use only the packaged walk mock and synthetic accounts for this check.
From the repository root, start the mock in one terminal and leave it
running for the duration of the test.

```sh
build/node/bin/node hs-control/web/walk/mock.mjs build/bin/hs-control-web 33108
```

In a second terminal, set `PLAYWRIGHT_CORE` to the local Playwright Core
module with its matching Chromium installed. If you changed the mock port,
set `LOG_MOCK_PORT` to match. Stop the mock with Ctrl+C when finished.

```sh
build/node/bin/node utils/control/smoke/compare_log_browser.mjs
build/node/bin/node utils/control/smoke/compare_player_events_browser.mjs
```

The second script uses the same loopback mock. For a custom port set
`PLAYER_EVENTS_MOCK_PORT`. It tests UTC filters in a non-UTC browser,
pagination, collection and retention edits, conflicts, role checks and
a separate Logs reload with cancellation and a lost response.

* Process logs checks window selection, process search, paging and empty
  results. Synthetic events include extra message and argument fields to
  check that the table shows only lifecycle information.
* Log categories checks lazy loading, filtering, required reasons, a stale
  save, refresh and retry, preserving a legacy level and read-only access.
  Playwright intercepts category reads and saves in memory. Verify backend
  permissions, auditing and reloads separately on a disposable cluster.
* Review local logs uses synthetic files and a simulated file handle. It
  checks search, masking, reset, pause and resume, partial lines, rotation,
  truncation, lost access, recovery, manual copy and clearing the session.
  HTTP requests and outgoing WebSocket frames during local review fail the
  test. The test reads no host logs and uses no system clipboard.

These checks cover lifecycle events and local review. They do not establish
parity with Spire beta's remote log file browsing and deletion or its live
zone log stream.

### Client files, icons and configuration

* Use synthetic records and generate all four files with the standalone
  exporter and the dashboard against the same revision. Compare the bytes,
  filenames and ordering. Include empty spell fields, two string types for
  the same ID and enough rows to cross a 512-row boundary. Introduce a
  duplicate key on that boundary, a multiline string and a file over 64 MiB
  separately. Expect an error in each case and no partial file.
* In an unchanged spell or string row, open a valid local file and inspect
  the proposed differences. Check a missing key, duplicate key, wrong field
  count, bad string trailer, invalid UTF-8 and another string type with
  the same ID. Apply one change to the form. Verify the database is
  unchanged until the usual draft review and publication. Check for a stale
  draft if another operator publishes first. Revert in the test environment.
* Supply synthetic PNG icons. Check ID sorting, missing images, duplicate IDs,
  malformed headers, the 512-pixel limit and independent page navigation.
  Inspect network requests during local file selection. Check slot bit zero
  and ammo, item type zero and multiple items sharing an icon. Leave and
  return to the page and check that the local files are gone.
* Use only synthetic configuration. Check the startup lock setting after
  changing the live lock. Inventory an unused, blank, marked-deleted and
  out-of-range webhook and an orphaned event reference. Check that disabled
  routes are included, neither destination nor name appears in the response,
  and no delivery takes place. Disable inventory access and verify startup
  settings still load.

### Spire bucket history

#### Before projection
- [ ] Fixture run on an empty disposable database returns `9 3 0 0 0 0 0`

      mariadb --abort-source-on-error fixture < utils/control/smoke/spire_bucket_history.sql

- [ ] Source is the private restored Spire copy and is backed up
- [ ] Connection ID is verified

#### Projection and import
- [ ] Projection completes without error
- [ ] Row count and sample records match the source for that connection ID
- [ ] Actors are numeric and there are no snapshots or Spire users
- [ ] Reasons are at most 255 characters and reviewed for secrets
- [ ] Dump contains only `hs_spire_bucket_history`, with no drop statements or triggers
- [ ] Staging is authorized, offline, fresh and backed up, and the table is absent
- [ ] Import completes without overwriting anything

#### Application
- [ ] Open Player buckets > Bucket history, enter an ID and select Load Spire history
- [ ] History loads without error
- [ ] Sample entries match `hs_spire_bucket_history`
- [ ] Runtime buckets hide Load Spire history

#### Disposable beta regression

- [ ] Use Valorith beta v5.11.0 on a new, empty, disposable Spire
- [ ] Use isolated MariaDB with synthetic minimal tables and the fixture account
- [ ] Skip the preview asset check and use no game server
- [ ] PUT a global fixture_bucket with value marker_v1 and reason fixture create
- [ ] GET confirms ID 1, key fixture_bucket and value marker_v1
- [ ] PATCH with expected v1, confirm true and value marker_v2 with reason fixture update
- [ ] GET confirms marker_v2
- [ ] DELETE with expected v2, confirm true and reason fixture delete
- [ ] GET on the deleted bucket returns not found
- [ ] Audit total and event count are both 3 with distinct event names
- [ ] Audit actions are delete, update, create in that order
- [ ] Run spire_bucket_history.sql with connection 0 on the same synthetic Spire DB
- [ ] Projection shows exactly three matching DATA_BUCKET verbs, newest first
- [ ] Projected reasons are fixture delete, fixture update and fixture create
- [ ] Source data_buckets table is empty

Use [compare_bucket_history.py](compare_bucket_history.py) with the fixture
adapters described in its module docstring. Run `capture(beta)` once on a new
fixture for the write sequence above. Keep the returned rows for comparison.
After importing only the projected table into separate disposable staging,
sign in with a synthetic owner session and call `verify(api, rows)`. Check
that bucket 1 returns the three matching events and bucket 2 returns none.

On separate disposable staging with an empty runtime bucket table, run
`exercise_control(api, rows)` with the same beta capture. The adapter must
check HTTP status on GET and POST. Both systems should reject a stale
write with 409 and unconfirmed deletion with 400, preserve the updated
value, then remove the bucket on confirmation. Compare the three write
actions and reasons separately from the inspection events.

### Spire chat history

#### Before projection
- [ ] Fixture run on an empty disposable database returns `9 9 0 0 0 0 0`

      mariadb --abort-source-on-error fixture < utils/control/smoke/spire_chat_history.sql

- [ ] Source is the private restored Spire copy and is backed up
- [ ] Connection ID is verified

#### Projection and import
- [ ] Projection completes without error
- [ ] Row count and sample records match the source for that connection ID
- [ ] Actors are numeric and there are no snapshots or Spire users
- [ ] Reasons are at most 255 characters and reviewed for secrets
- [ ] Dump contains only `hs_spire_chat_history`, with no drop statements or triggers
- [ ] Staging is authorized, offline, fresh and backed up, and the table is absent
- [ ] Import completes without overwriting anything

#### Application
- [ ] Load Spire history succeeds
- [ ] Missing and mixed archives fail
- [ ] GET requires `players.read`, `logs.read` and `audit.read`
- [ ] Pager and record ID match HS Control

### Channel join regression

Use a disposable system-owned channel named `Fixturehall` and a normal
character with no channel privileges. Keep synthetic playprobe logs private
because the client echoes command arguments. Stop UCS before each change
in HS Control and restart it before joining.

1. Set a unique synthetic password. Try a bare join, then a keyed join.
   List members and operators and camp.
2. Replace the password with a different synthetic value. Repeat the checks.
3. Clear the password. Join once without a password, list members and
   operators and camp.
4. Run `python3 -I utils/control/smoke/check_chat_joins.py SET_LOG REPLACE_LOG CLEAR_LOG`.
   Expect `PASS`. Use regular UTF-8 files under 1 MiB. Check the separate UCS
   and supervisor logs for both synthetic markers without printing matching
   lines. Neither marker should appear.

### Reload a chat record in the browser mock

1. Filter by staff, search "Guides", and edit Guides (status 80).
2. Change Minimum status to 95, click Reload record, then Cancel in the confirmation. The draft stays 95 and no reload request is sent.
3. Click Reload record again and accept. One GET with exactId=2 reloads the saved value (80 unless changed elsewhere).
4. Click the editor's Cancel, then Refresh directory. The search and filter stay the same.
5. Edit Guides again. It shows 80, and the network log shows no POST during these steps.

### Chat, storage and quest state

Use a disposable Hailstone installation and synthetic characters. Run
`definitions_db_test` with each fixture option on a fresh database. Confirm
denied routes send no data. Check an expired session and a fresh login.

* Compare **Show totals** with stored counts. Apply every channel filter
  alongside a search. Seed a deleted owner, a mixed-case reservation conflict
  and duplicate phrases. Check that active owner lookup excludes the deleted
  character. Check a draft, change its owner, and confirm that the previous
  result disappears. Try a conflicting save after another operator's edit.
* Search for an owner with and without `accounts.read` while keeping the three
  chat management permissions. Confirm that only the permitted search calls
  `GET chat/owner-accounts` and shows account details, and confirm that a
  direct request to that route without the permission is denied.
* With `audit.read`, load history for a deleted record and page through 26
  changes. Check that ID 1 excludes ID 11 and that no snapshots are returned.
  Without `audit.read`, confirm the history control is absent and the endpoint
  rejects access even for a chat reader.
* Make a channel draft stale with a password replacement selected. Confirm the
  comparison appears and **Use current** loads the stored values without
  saving. Repeat with **Keep draft** and confirm the draft and reason remain
  without saving. After each choice, confirm the password selection and
  entered password are cleared and must be supplied again for any password
  change.
* With UCS stopped, set a synthetic channel password, replace it without
  changing metadata, edit the minimum status and then clear the password.
  Check for four successful audit entries and no password values. Confirm
  a stale metadata selection fails. Restart UCS between changes to test
  the new join policy, stopping it again before each write.
* Stop UCS. Create a channel, change its owner and minimum status, reserve
  a mixed-case name and try to reuse that name. Start UCS. Try joining as
  the owner, a lower-status character and an eligible character. Try the
  reserved name in different cases. Confirm the result after another restart.
  Change an owner in game while a previous selection is open and check
  that saving it fails. Check for password disclosure in the response,
  audit and UCS logs. Test a disposable saylink before and after a phrase
  change. Verify all nine create, edit and delete actions in the audit.
* Compare two characters with different inventory, augment slots, snapshots,
  keys, container parcels and mail. Use a parcel ID equal to the other
  character's ID. Verify parent ownership, UTC timestamps, missing item
  definitions and pagination. Change the character during a slow lookup.
  Confirm the earlier response cannot replace the new selection.
* Compare achievement criteria, reward selections and pending updates with
  the game, including an ambiguous delivery and a missing definition. Check
  distinct IDs above 2^53. Review the mercenary roster and saved buffs before
  and after loading the mercenary. Verify no action sends rewards or changes
  saved appearance. Repeat lookups with different names in the Player and
  Content schemas and confirm the Content definitions are shown.
* Compare Player and Runtime buckets with identical IDs. Search for a
  literal percent sign. Check composite scope, a large character ID, and
  active, permanent and expired records. Verify NULL and zero quest global
  expiry separately. Confirm no value text or write requests in the browser.
* Delay draft loading while opening strings with identical IDs and different
  types. Check that fields remain hidden until the draft arrives and that
  editing one type and deleting another preserves the first change.

### Support queue and quest reference

* Use custom expand migration 40 in a disposable database. Run the database
  test on separate fresh instances with `--disposable-fixture` and
  `--disposable-split-fixture`. The second creates separate Runtime, Logs and Content schemas.
  Confirm a disabled or read-only administrator is absent from the assignment
  options. Try a stale assignment, cancel a takeover, then take over and
  inspect the recorded owner. Test that a missing audit insert rolls back
  the action. Check that notes stay out of the general audit log.
* Have a synthetic player petition in game. Open it in Support and check it
  out with a GM in game. Attempt to claim the stale selection, check the
  petition back in, refresh and try again. Verify staff edits leave the
  in-game list unchanged. Clear the test petition in game. Check that a new
  submission cannot inherit that player's previous notes.
* Under Quests open the API browser. Search for `event_say`, `Event.say`,
  `Client:AccountID()` and both overloads of `quest.spawnbotcount`. Verify
  paging, filters and copying with no administrative API requests. Compare
  the results against the matching zone build and a synthetic NPC script.

Offline HS Control verification performs static checks on an extracted beta without
a server by running `node utils/control/smoke/compare_quest_api.mjs
/path/to/extracted-beta` from the repo root. Live verification is for a disposable
server only. Before zone startup, install `quest_api_player.lua` as
`ZONE/player.lua` and `quest_api_npc.lua` as `ZONE/NPCID.lua` in the active quest
store. Use a synthetic account with the minimum status for `#goto` (the hail step
uses it), replace `FIXTURENPC` with a unique nearby NPC name in a private copy of
`quest_api_runtime.quest`, and run `playprobe --quest` on the matching zone build.
Require both `HSPLAYER OK` and `HSNPC OK` with no failed steps, then restore the
account and discard the fixture. The 15 player and 6 NPC assertions only sample
signatures and are not exhaustive.

### Strings database

Run `compare_strings.py BETA_JSON CONTROL_JSON --legacy EXPORT_FILE`
against private snapshots and the unmodified dbstring download. Check
literal newlines separately if the source has none.

* Seed one ID in two types. Search by ID, filter by type, preview a multiline
  value, edit, publish and revert. Verify the other type stays unchanged.
  Check the `type:id` journal key and confirm the update on a feed client.
* Leave a gap between two IDs of one type and occupy it in another. Check
  Suggest ID, then stage two drafts for that gap and confirm the second
  publish conflicts. Try ID zero and an unknown type. Reject leading zeros,
  numeric overflow, a caret and a 60,001-byte UTF-8 string.

### Zone map

* Seed two versions of a zone, a second zone and an empty zone. Check
  expansion zero, each zone type, minimum-level boundaries, bind, combat,
  outdoor-casting and hotzone filters, paging and empty results. Confirm that
  clearing filters restores the complete list and that invalid values are
  rejected by both the controls and the route. Compare the displayed bind,
  combat, levitation and outdoor flags with the beta rows.
* Compare the map with each version's stored spawns, doors, traps and
  exits. Include version -1 and verify only exact versions for traps.
  Check wildcard coordinates stay off the plot and remain inspectable.
* Pan, tilt and zoom. Follow each point to the right row. Load shared
  paths in both versions and compare waypoint order and grid separation.
  Verify the truncation warning with 5,001 rows. Continue inside a grid
  across a page boundary. Verify stable selection, no duplicates or gaps
  and no further button after the final page. Switch zones during a
  delayed path request and check the old response cannot change the view.
* Remove `content.read` and verify direct requests and navigation are denied.
* With the live feed enabled, select a player, NPC, pet, NPC corpse and player
  corpse. Check current coordinates, level, race and appearance fields, NPC
  type/spawn point, engagement state for clients and living NPCs, and distinct
  corpse labels. Remove an actor while selected and verify the detail panel
  clears after the next delta. These snapshot details are read-only; verify
  denied roles cannot connect to the live feed.

### Item gallery

Run the packaged dashboard mock on loopback port 33108. With
`PLAYWRIGHT_CORE` pointing at the local Chromium driver, run
`node utils/control/smoke/compare_icons.mjs BETA_SOURCE CLIENT_UI_DEFAULT`.
Supply an authorized client directory with `dragitemN.dds` sheets. This
checks all pages and compares slot and type membership against the local
beta mappings. Keep artwork, local paths and production data out of reports.
Also check the regular browser walk with synthetic files for cancellation,
overlapping PNG and DDS IDs, denied reads, gallery navigation and item uses.

### Local assets and crash previews

* Load synthetic item and race PNG files. Mix wrong names, large dimensions
  and duplicate variants with valid images. Check model filtering by item
  name, ID, slot and type. Reset filters. Verify changing type releases files.
* Compare model groups with the beta slot and type maps. Check combined
  published filters, type zero, clearing a group and replacing the files.
* Load a race inventory before loading images. Check local, imported and
  global sources, alternate names, numeric zone links and copy locations.
  Add appearances, then reset the directory and inspect the image gallery.
  Compare archive, zone and code searches against the selected availability.
* Run `node --experimental-strip-types utils/control/smoke/compare_assets.mjs BETA_SOURCE`
  from the checkout with the build Node runtime to compare all metadata.
* With the matching packaged mock on loopback port 33108, run the
  following scripts from the repository root. Use a build Node runtime
  and point `PLAYWRIGHT_CORE` at the local module. Use the beta preview
  release's extracted assets directory. Keep all preview media private.

  ```sh
  node utils/control/smoke/compare_guide_browser.mjs
  node utils/control/smoke/compare_quest_api.mjs BETA_SOURCE
  node utils/control/smoke/compare_race_browser.mjs BETA_SOURCE
  node utils/control/smoke/compare_model_browser.mjs BETA_SOURCE ASSETS_DIRECTORY
  CHROMIUM_PATH=/usr/bin/chromium node utils/control/smoke/compare_clips.mjs BETA_SOURCE ASSETS_DIRECTORY
  ```

  Use a Chromium build with H.264 support for playback.
* Load a short synthetic clip in each MP4 category. Check playback, pause,
  loop, dismissal and invalid media. Load spell tuples sharing a single
  animation and compare name searches. Check browser network requests.
  Only explicit item filters should reach the server.
* Under Configuration, preview a synthetic zone crash record. Check incomplete
  lines, invalid signals, oversized files, unknown threads and clearing.
  Compare the preview with the local command on an eligible record. Check
  that neither preview contacts a webhook or includes raw record text.

### Crash triage

1. In an isolated test installation, seed process events of kinds `start`,
   `exit`, `restart`, `crash` and `give_up`. Include a test release ID,
   malformed metadata and a synthetic private field. Apply custom expand
   migration 41 twice. Check that only abnormal exits are listed and that
   the HTTP response omits raw details.
2. Check process search, release prefix, paging, repeat counts and state.
   Confirm a user with log access alone cannot view crashes. A user with
   log and cluster read permissions can review them but cannot resolve one.
3. Resolve an open crash with a reason. Verify the latest decision,
   administrator and audit record. Retry the old selection, then reopen
   from a fresh selection. Reject writes for removed events. Restart the
   controller and verify both revisions remain. Confirm the supervisor
   process state and zone recovery policy did not change.
4. Compare two synthetic traces containing the same source file basenames
   and lines in order but different paths and arguments. Change a line.
   Check that empty or truncated traces cannot match. Confirm no network
   requests were generated by the file selection.

### Supervisor stack groups

Use a disposable node only. Set it to launch `stack_key_test --fixture-exit <variant>`.
Run each variant once with a fresh stack file.

1. `gdb` exits 1 and appears in a stack group. Note its key.
2. `clean` exits 0 and adds no crash to any group.
3. `win` exits 1 and gets a key. Verify that it matches `gdb`.
4. `changed` exits 1 and gets a different key from `gdb`.
5. `missing` exits 1 with no key and no group.
6. Resolve the matching `win` and `gdb` group. Restart and run both variants
   again. Resolve the group again and verify only the two new events change.
7. Reopen the group. Confirm all four events are open and the separate
   `changed` event has no decisions.

Verify no handoff files remain in the state directory. Stop the disposable node.

### Linux debugger frames

After building `stack_key_test` at `build/bin`, run `bash
utils/control/smoke/native_frames.sh` from the repository root on Linux with Bash,
`g++`, GDB and permission to trace an owned child process. The script launches a
temporary C++ program three times, expecting SIGABRT each time, and passes each
backtrace through the production stack parser and handoff writer. Success is exit
status 0 with no success message, while a failed script check prints `FAIL` with a
reason. This smoke test does not attach to a running game or validate native Windows.

### Operator reference

Open Guide and check search, topic links, table formatting and no-result
behavior without internet access. Open Deploy with only release read access.
Generate operator notes from an approved list of commit summaries. Confirm
that editing and clearing text cannot start a deployment or send a request.
