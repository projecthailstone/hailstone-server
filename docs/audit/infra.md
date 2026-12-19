# Audit: infra (world / login / UCS / network / test-server)

Server at d89f58d1f (branch hailstorm), base 8fd083b95. Client: hailstone-client src/net.

### infra-1: World crashes on an empty or short OP_EnterWorld / OP_ApproveName / OP_DeleteCharacter
- Severity: critical
- Category: memory
- Where: world/client.cpp:807-808 (HandleEnterWorldPacket), world/client.cpp:573-577 (HandleNameApprovalPacket), world/client.cpp:1085-1088 (HandleDeleteCharacterPacket)   [upstream]
- Confidence: confirmed
- Trigger: any logged-in account (with `auto_create_accounts: true` in login.json that means anyone who can reach the login port) sends one of these opcodes with no payload. EQStream::PopPacket (common/net/eqstream.cpp:153) builds the app packet with length 0, BasePacket (common/base_packet.cpp:24-36) leaves `pBuffer == nullptr`, and RoF2 has no decoder for these three opcodes (common/patches/rof2.cpp only decodes OP_CharacterCreate/OP_ZoneChange of the world set), so the raw packet reaches the handler. None of the three checks `app->size`:
  - EnterWorld: `strn0cpy(char_name, ew->name, 64)` with `ew == nullptr`: segfault.
  - ApproveName: `strn0cpy(char_name, n->name, ...)` / `strlen(n->name)` on null: segfault.
  - DeleteCharacter: `GetAccountIDByChar((char*)nullptr)` builds a `std::string` from null: libstdc++ throws (uncaught) or strlen(nullptr) segfaults.
  The world process dies, which drops every zone, UCS and login link. A 1-byte packet instead gives a heap over-read (64-byte name copy, then `tutorial` / `return_home` at +64/+68, and `race_id` / `class_id` for ApproveName).
- Fix: check `app->size == sizeof(EnterWorld_Struct)` / `sizeof(NameApproval_Struct)` before casting, and for DeleteCharacter require `size > 0` and copy into a bounded, terminated buffer (strn0cpy to 64 bytes) before use.

### infra-2: The LAN-exposed Spire, plus read-write mounts of the host repo, lets a container compromise become code execution on the host

Keep administrative interfaces private and restrict runtime access to source and Git metadata.

### infra-3: The login server auto-creates accounts for any username and password from the LAN

Disable automatic account creation on shared systems and restrict world registration.

### infra-4: The OP_CharInacessable refusal reason never reaches the player; it shows as a link-dead "lost the connection"
- Severity: low
- Category: protocol
- Where: world/client.cpp:776-781, 818-822, 845-849 (SendEnterWorldRefusal followed by `eqs->Close()`), and the client's src/net/game_connection.cpp:942-950 (reject_zone_admission) and 498-507
- Confidence: confirmed
- Trigger: entering the world with a name that doesn't exist or belongs to another account. Hailstone gets the empty 0x099e (layout matches: empty on both sides), and reject_zone_admission moves it to CharacterSelect with "That character is inaccessible." World then closes the stream. The client treats a world disconnect in CharacterSelect as unexpected and calls `fail("lost the connection to the world server")`, which overwrites `error_` and sets `link_death_`. OP_WorldLoginFailed (0x7fd2, empty) works: the client calls fail() itself first, so the later disconnect is "expected". OP_WorldLogout (0x2414, empty, client→server) matches the server handler (world/client.cpp:1188).
- Fix: don't Close() after CharInacessable (the character-select session stays valid), or have the client treat a world drop right after a 0x099e as expected.

### infra-5: The server container's environment holds every secret in .env, and the runtime configs with the DB password and world key are world-readable

Pass only required credentials to each service and limit access to generated configuration files.

### infra-6: Test-server scripts interpolate arguments and env values into a shell and SQL
- Severity: low
- Category: config
- Where: test-server/scripts/hst-build-bg:6 (`bash -c "hst-build $* ..."`), test-server/scripts/hst-setup:113 (`login_accounts where account_name='$TEST_ACCOUNT'`)
- Confidence: confirmed
- Trigger: only the operator controls these values (CLI args, .env), so there's no remote path today. A target name with `;` or a TEST_ACCOUNT with `'` breaks or injects. The containers run as `ubuntu` (uid 1000) with no sudo, not as root.
- Fix: pass the args as `"$@"` through `docker exec ... hst-build "$@"` (with the log redirect done by a wrapper), and quote or validate TEST_ACCOUNT.

## Checked and clean
- world/zoneserver.cpp new ServerOP cases: WorldUptime (exact size; zone terminates name, zone/worldserver.cpp:927-933), HousingGuildRelay (exact size both sides; result write at 0x88+4 <= 140), CZAchievementStateUpdateRequest (deserialize + IsValidRequest), FellowshipUpdate (relayed; zone checks exact size and clamps count to 13), SharedTaskMonsterRelay (size checked in world and zone), GuildTrophyTribute (size checked in world and zone), GuildAchievement (world checks size bounds, name termination, link-data termination and an embedded NUL).
- world/trophy_tribute.cpp: numeric-only SQL, edit lock and favor payment logic; the zone side gates on guild permission before relaying.
- world/achievement_state_update_manager.cpp: numeric-only SQL inside a transaction, bounded retry queue (1024), batch scan.
- world/main.cpp RecoverAbandonedPetitionCheckouts: escaped `lastgm`, guarded UPDATE.
- world/wguild_mgr.cpp trophy timer, and world/client.cpp TOB guild-list gating.
- Login→world handoff: CheckAuth needs the LSID and the 10-char key (world/cliententry.cpp:323); no packet besides OP_SendLoginInfo is accepted before auth (world/client.cpp:1130); OP_SendLoginInfo is size-checked.
- Character create: exact size check; the name is reserved before create; char_name is cleared on a rejected approval. Character delete has an account-ownership check (crash aside, infra-1).
- loginserver fork changes (TOB reply structs, static_assert sizes, key copy bounded, SessionReady size check, server list serialization, OP_SystemFingerprint ignored), and the OP_Login, ServerListRequest and PlayEverquestRequest size checks.
- ucs: the fork changes only CMakeLists.
- Quest APIs the fork added that take strings (Open/Show/Hide/ToggleServerWindow, SendMercUpgradePrompt, getspellstat/GetSpellStat, MakePet/MakeTempPet signature changes, the achievement methods): none reach SQL or the shell; the window names are length-checked (zone/client_hailstone_notices.cpp:177,192); the merc text uses strn0cpy. No fork-added system()/popen.
- World packets vs the client: WorldLoginFailed 0x7fd2, CharInacessable 0x099e and WorldLogout 0x2414 are empty on both sides with matching opcodes (utils/patches/patch_RoF2.conf:53-56 and world_packets.h:284-294). The only issue is the behavior in infra-4.
- Container user: uid 1000 `ubuntu`, no sudo binary, not privileged.
