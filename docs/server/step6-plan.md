# Step 6 management

Work starts on `phase2/step6-management` from `e97dc6f69`. All 18 scheduled
Step 5 waves are integrated. On 2026-12-18 the owner deferred the
[remaining verification](step5-closeout.md#remaining-verification) and the
unresolved world leadership incident to continue development. Keep the
2 ms capture target and seven lost reconnects visible in release decisions.
Spire remains available during the transition. See the [Valorith Spire beta comparison](spire-parity.md) for remaining gaps.

## Live ops, first slice

Open `#/live` with `cluster.read`. Search by zone short name or instance
suffix such as `@5`. Population comes from `GET cluster`. Rows stay separate
during handover and a disconnected host has no current player count.
Reconnect reports come from `GET cluster/resume`. The two views refresh
every ten seconds and either can work when the other endpoint fails.

Refusals count attempts, including retries. A rise in superseded attempts
alone cannot tell you how many players disconnected. New refusals compare
two successive polls only when server ID, zone, instance and boot time match,
report time advances and the counter does not decrease. A report older
than 35 seconds is marked stale using world's receipt clock. The page
introduces no game-account data, player commands or permission changes.

## Player and account operations

Owners and admins receive all six new permissions. GMs also receive
`players.read`. Aggregate cluster access alone grants none of them.

* `#/players` lists up to 50 characters per page by character ID. Search by
  name, then verify zone and instance. GMs can view the roster. With
  `players.manage`, select an ordinary in-zone player to message or kick.
  World issues a selection tied to the character, session, zone, instance
  and hosting zone server. It expires after 60 seconds without refresh.
  World consumes it on use and the zone checks again before acting.
  Refresh after a move, reconnect or timeout. Check the player's current
  state before retrying an action whose outcome is unknown.
* `#/accounts` requires `accounts.read`. With `accounts.manage`, block future
  logins for an ordinary account or remove a block applied here. The tool
  excludes linked administrators and staff. Use the separate roster kick
  for an existing session. These actions write audit results. They do
  not relocate offline characters or change administrator links.
* `#/rules` requires `rules.read`. It compares world’s active numeric and
  boolean rules to stored values for the active ruleset. Formatting can
  differ. String settings are excluded. Verify other processes separately
  after a reload or restart. Client feed policy remains a separate editor.
* `#/logs` requires `logs.read`. Search process lifecycle events by process
  and time window in pages of 50. The API omits raw log text and details.

## In-game review

The server advertises support in the management snapshot. Compatible
clients show **Content drafts** in Server Management. Linked staff with change edit and submit permissions
can submit an NPC name replacement by type ID or replace one exact
occurrence of text in an existing Lua quest by path. Quest editing also
requires `quests.edit`. Check the receipt for the change set number.

The new draft action always submits for review. It records the current row
hash and cannot approve or publish. In the web dashboard a different
authorized reviewer checks the diff and approves or rejects it. Publication
is a separate web action. Existing policy saves keep their previous behavior.

## Verification on December 18, 2026

Chromium exercised the dashboard with mocks and with an occupied zone on a
disposable Hailstone Server database. Two moves between hosts resumed in 193 and
202 ms. Pre-move selections were refused both times. The probe received
the GM message and a fresh kick disconnected the test player. Checked
account protections, duplicate requests, role denials, audit results,
1,111 runtime rules and process filtering.

The game probe submitted both draft types. The stored proposals contained
the replacements and both source rows stayed unchanged. A stale original
was rejected and the author received HTTP 403 on both self-approval attempts.
No draft was published. These checks do not close the deferred Step 5 gates.

All 1,761 server tests passed with a disposable schema. The web checks
passed with 136 unit tests and 68 mocked browser checks. After restoring
the signed release, all seven services were running. Login, the original
resume setting and camp passed. The original database had 12 logins, 12
accounts, 14 characters, zero online characters and zero linked admins.
The temporary database and private test files were removed.
