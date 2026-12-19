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
