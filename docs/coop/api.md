# Multiplayer: Lua API, console and settings

## 1. `sh.coop`

Available to the menu scripts (`gamedata/menus/`) and the game scripts. The lobby of the title (`gamedata/menus/multiplayer.lua`) is built only from these calls, so a mod can replace it. A call that acts answers `true`, or `nil` and a text that says why not. The full list with signatures is in [../modding/lua-api.md](../modding/lua-api.md).

| Function | What |
| --- | --- |
| `sh.coop.status()` | the session: `state` (`off`, `connecting`, `lobby`, `mods`, `playing`, `failed`), `host`, `code`, `address`, `path` (`direct 192.168.1.5`, `relay <address>`), `error` (a text key, then `|` and a detail), `ping_ms`, `difficulty`, `story`, `max_players`, `public`, `cheats`, `relay`, `master` (a master server is configured), `room_name`, `locked` (the room has a password), `save` (the host's picked save, or empty), `sent`, `received`, `players` (`index`, `name`, `character`, `ready`, `local`, `alive`, `ping_ms` (his round trip to the host, the same on every machine; -1 for the host and while unknown), `map`, `path`: how this game reaches him, `direct`, `relay <address>` or `via host`), `closed` (the host's room takes no new players), `banned` (the names of the players the host banned), `skip_mode` (`host` or `anyone`: who skips a scene every player watches), `friendly_fire`, `lost` (the room came back to its lobby from a game everyone lost), `checkpoint` (the host's: the session's last save point a lost game continues from, `""` none); for a joiner whose mods differ (`mods`) `mods` (the host's in load order: `id`, `version`, `bytes`, `have`, `received`: the bytes of it downloaded so far), `mods_stage` (`""` until the list came, `offer`, `download`, `restart`, `manual`), `mods_bytes`, `mods_received`; `session_mods`: this start runs a session's mods from `multiplayer/` |
| `sh.coop.active()` | a session is open |
| `sh.coop.host([listed])` | host from the title with the defaults; `listed` puts the lobby in the master's list |
| `sh.coop.host_room{name, public, password, max_players, relay, story, difficulty, save}` | host as *Create* does: the room's name (32 characters), public (listed, an optional password of 1–64 bytes) or private (an invitation code), 2–16 players (up to `coop.json`'s `max_players`), the relay to prefer (`"auto"` the lowest ping, or a relay's id; every session gets the TURN of two relays whatever is chosen, `""` is taken as `"auto"`), and `save`, a save's number to begin from |
| `sh.coop.join(target)` | `"address[:port] code"`, `"lan:<n> code"`, `"public:<n>"`, or a code alone through the master |
| `sh.coop.join_room(target[, secret])`, `sh.coop.join_code(code)`, `sh.coop.join_address(address[, password])` | join a room of the browser by its `target` (with its password when it has one), a private room by its invitation code through the master, a host by its address directly, without a code (the password only when the room has one) |
| `sh.coop.browse(source[, query])`, `sh.coop.browser()`, `sh.coop.stop_browsing()` | the room browser: `source` `internet` (the master's list, refreshed) or `lan`, `query` a part of the name; its state: `source`, `state` (`off`, `no_master`, `connecting`, `ready`, `failed`), `error` (why the master could not be reached; a refusal with a text of its own, the master's per-address limits, as `key\|detail`), `lan_ok` |
| `sh.coop.relays()`, `sh.coop.measure_relays()` | the master's relays (`id`, `name`, `region`, `load`, `ping_ms`: the STUN round trip this game measured, -1 before, `measuring`) and a new measurement |
| `sh.coop.pick_save()`, `sh.coop.picked_save()`, `sh.coop.clear_picked_save()` | open the game's own load screen to pick the save a room begins from (the menu comes back to `multiplayer.create`), the number picked (`""` none) |
| `sh.coop.nickname()` | the name the others see now (the setting, else the character's name) |
| `sh.coop.setting(key)`, `sh.coop.set_setting(key, value)` | the settings of Multiplayer > Settings: `nickname`, `master_url`, `relay_only`, `port` (and, read-only, `default_master_url`: the build's master server, and `room_name`: the name the host last gave a room, which *Create* offers); a value is checked and cleaned, then saved to `config.cfg` |
| `sh.coop.clear_error()` | forgets why the last session ended or failed (`status().error`): the browser clears it when it opens and on Refresh, so only the action of this visit that failed shows in red |
| `sh.coop.leave()` | leave (a host ends the session) |
| `sh.coop.download_mods()` | state `mods`, stage `offer`: fetch the host's mods into `multiplayer/`, restart with exactly them and join again ([architecture.md](architecture.md), section 5.1) |
| `sh.coop.ready(on)`, `sh.coop.character(id)` | the lobby: ready, the character |
| `sh.coop.difficulty(-1..1)`, `sh.coop.story([id])`, `sh.coop.cheats(on)`, `sh.coop.start()` | the host's lobby choices |
| `sh.coop.saves()`, `sh.coop.start_save(slot)` | the host's saves a session can begin from (`slot`: `q1`..`q10` for a quick save, else the save's number; `location`, a text key; `minutes`, `difficulty`, `story`), and the start from one of them ([architecture.md](architecture.md), section 5) |
| `sh.coop.continue_game()` | after a game everyone lost (`status().lost`), the host starts again from the session's last save point (`status().checkpoint`), or a new game without one ([rules.md](rules.md)) |
| `sh.coop.search()`, `sh.coop.games()` | look for games (LAN and the master's list) and read what was found (with a browser open, its rooms): `where`, `name`, `target`, `players`, `max_players`, `version`, `lobby`, `full`, `started`, `locked`, `map`, `story`, `difficulty`, `relay`, `relay_name`, `ping_ms`, `host_ping_ms`, `roster` (`name`, `character`), `mods` (`id`, `version`, `have`). `ping_ms` (-1 unknown) is the round trip to the host as far as it is known: on the LAN measured to the host itself (a small UDP ping to the port its announcement came from, every two seconds); for a public room this game's STUN ping to the room's relay (the lowest of the relays for `auto`) plus the host's own ping to it (`host_ping_ms`, which the host measures and reports to the master), the time a relayed link takes; a direct link is usually faster |
| `sh.coop.characters()` | `id`, `label`, `taken` of each character of `coop.json` |
| `sh.coop.relay([choice])`, `sh.coop.regions()` | the relay of the next session: `""` none, `"auto"`, or a region id; the regions the master offers (`id`, `name`, `online`) |
| `sh.coop.stories()` | the stories of the active mods (`id`, `title`) |
| `sh.coop.give(item[, count])`, `sh.coop.can_give(item)` | hand an item to the nearest partner within `hand_over_radius_m` |
| `sh.coop.give_offer()`, `sh.coop.give_to(index, count)`, `sh.coop.close_give()` | the inventory's Give window (`multiplayer.give`, hosted over the inventory by `src/features/coop/coop_give.cpp`): `item` (`""` while none is open), `label`, `max` (how many may go at once), `players` (`index`, `name`, `character`: the partners within reach, the nearest first); the hand-over to one of them; the window's end |
| `sh.coop.playing()`, `sh.coop.local_player()` | a shared game is being played (not alone, not in a lobby); this game's player in it (0 the host, 1.. the joiners) |
| `sh.coop.scene_shared()`, `sh.coop.skip_scene()` | the running event is a scene every player watches; skip it for everyone, as the skip button does: the host's skip goes to all, a joiner's asks the host when the room lets anyone skip (else it does nothing). A joiner's `sh.input_action("skip")` is true once the skip came and his script reached the step it was skipped at; his open text boxes of the scene close. Movies follow the same skip |
| `sh.coop.set_skip_mode(mode)`, `sh.coop.set_friendly_fire(on)` | the host's lobby choices (also during the game): `host` (only the host skips scenes, for everyone; the default) or `anyone` (any player's skip ends a scene for everyone); friendly fire, off by default (a stray shot or swing that passes through a partner hurts him; aiming never takes a partner for a target) |
| `sh.coop.set_friendly_fire_percent(percent)`, `sh.coop.set_monster_health(percent)`, `sh.coop.set_revive_health(percent)` | the host's room percents, among the steps of coop.json (the nearest one): the share of an attack's power a partner loses with friendly fire on (10 by default; also during the game) the monsters' and bosses' health (100 by default; in the lobby only) and the health a revived player gets up with (`revive.health_percent`, 50 by default; in the lobby only). `status()` has `friendly_fire_percent`, `monster_health_percent`, `revive_health_percent`, `friendly_fire_steps`, `monster_health_steps` and `revive_health_steps`, and what a new room starts with: `friendly_fire_default`, `monster_health_default`, `revive_health_default` (the lobby marks it among the steps) |
| `sh.coop.all_players_near(radius)`, `sh.coop.gather(radius[, message])` | the story's gates ([rules.md](rules.md), section 3): whether every living player stands on this map within `radius` metres of this player (true alone); `gather` also tells this player now and then that the others are awaited (`message`, a text key; by default `events.wait_message`) |
| `sh.coop.partners_long_gun_ammo()` | how many living partners on this map carry a gun with ammunition for it (the handgun counts, as in Harry's own test), by the inventories they last sent (0 alone): the final boss's timer runs only while neither this player nor any of them does ([rules.md](rules.md), section 4) |
| `sh.coop.set_event_play(name[, play])` | how a script's own event plays in this session, by handler name or `"<mod id>:<name>"`: `local`, `gather` or `door`; without `play` the data's rule applies again |
| `sh.coop.clipboard()`, `sh.coop.copy(text)` | the system clipboard (the code and address are shared through it) |
| `sh.coop.voices()`, `sh.coop.set_voice(name, volume, muted)` | in a game of a session: every other player's voice here (`index`, `name`, `character`, `volume` in percent 0–200, `muted`, `talking`), kept by his name in `coop_voices.txt`; its change |
| `sh.coop.lobby_closed()`, `sh.coop.set_lobby_closed(closed)` | the host's room closed to new players (off the lists, joiners refused), in the lobby or during the game, and its change |
| `sh.coop.rename_room(name)`, `sh.coop.kick(index[, ban])`, `sh.coop.unban(name)` | the host's Lobby Settings: a new name for the room (in the master's list, on the LAN and in the joiners' lobby; kept as `coop_room_name`), a player sent away, and with `ban` kept out while the room lasts ([security.md](security.md), section 3); `unban` lets a banned player (by his name in `status().banned`) come back |

In a build without multiplayer every call that acts answers `nil, "this build has no multiplayer"` and `status().state` is `off`.

## 2. Console commands

| Command | What |
| --- | --- |
| `coop_host [listed] [code]` | host; `code` fixes the room code (scripted tests) |
| `coop_join <address[:port] code \| lan:<n> code \| public:<n> \| code>` | join |
| `coop_leave` | leave |
| `coop_download` | fetch the host's mods it offered on joining, then restart with them and join again |
| `coop_status` | players, pings, the path to each player (`direct`, `relay <address>:<port>`, or `via host` for a joiner's partner without a mesh link), traffic, checksum counters; on the host the states relayed and those the mesh spared; in play each player's map, place (metres), health and whom a player who is out watches, and the flags' checksums: this game's, the host's (a joiner) or each joiner's (the host) |
| `coop_ready [0\|1]`, `coop_character <id>` | the lobby |
| `coop_portrait <type> <file.png>` | draw a character's inventory portrait from his `as_player` model into a PNG (rules.md, section 5), to see how it looks; no session needed |
| `coop_difficulty <easy\|normal\|hard>`, `coop_story [id]`, `coop_cheats <0\|1>`, `coop_skip <host\|anyone>`, `coop_friendly_fire <0\|1> [percent]`, `coop_monster_health <percent>`, `coop_revive_health <percent>` | the host's choices (a percent between the steps of coop.json takes the nearest; monster health in the lobby only) |
| `coop_start [map]` | start; another first map only with `coop_cheats 1` (tests) |
| `coop_continue` | after a game everyone lost, the host starts again from the session's last save point (none: a new game) when every player is back and ready |
| `coop_start_save [slot]` | without a slot, list the saves a session can begin from; with one (`q1`, or a save's number), start from it |
| `coop_search` | look for games |
| `coop_room <public 0\|1> <max> <password\|-> [name]` | host as *Create* does |
| `coop_browse <internet\|lan> [search]` | open the room browser and list its rooms |
| `coop_join_room <target\|#row> [secret]` | join a room of the browser (its target, or `#1` for its first row) with its password or a LAN host's code |
| `coop_join_code <code>` | join a private room by its invitation code |
| `coop_join_address <address> [password]` | join a host by its address, without an invitation code |
| `coop_relays [1]` | the master's relays and their pings; `1` measures again |
| `coop_give <item> [count]` | hand an item to the nearest partner, as the Give window does; `coop_give <player> <item> [n]` is a cheat ([section 5](#5-debug-commands)) |
| `coop_give_window <item>` | with the inventory open, select the item and open its Give window (scripted tests) |
| `coop_nickname [name]` | set `coop_player_name`; in a lobby the new name shows at once for everyone (`Rename`, [protocol.md](protocol.md)) |
| `coop_say <text>` | send a line to the chat |
| `coop_voice_test [seconds]` | send a tone in place of the microphone (default 3 s); the others hear it and `coop_status` counts it on both sides |
| `coop_voice_volume <name> <0-200> [muted]` | a partner's voice here, kept by his name in `coop_voices.txt` beside the game |
| `coop_kick <player>`, `coop_ban <player>`, `coop_unban <name>` | the host sends a player (by his index in `coop_status`) away; `coop_ban` keeps him out while the room lasts; `coop_unban` lets him back |
| `coop_rename <name>` | the host gives the room a new name |
| `coop_lobby <0\|1>` | the host closes (0) or opens (1) the lobby to new players |
| `coop_pause` | open the session's pause menu, as the pause button does |

While a session runs, the console's cheats, the debug menu and the editor work only when the host allowed cheats.

## 3. Settings (`config.cfg`)

| Key | Default | What |
| --- | --- | --- |
| `show_multiplayer` | 1 | the title's MULTIPLAYER entry (Options > Interface > Show Multiplayer) |
| `coop_player_name` | empty (the character's name) | the nickname the others see (Multiplayer > Settings and Options > Interface, 20 characters; changed in a session, the others see it at once); equal names get numbers: `Harry 1`, `Harry 2` |
| `coop_master_url` | empty | the master server (`https://master.example.org`); empty means the build's default (`SH_COOP_MASTER_URL`, the project's `https://shpcmasterserver.trustcrypt.com`), `off` means none: no public games and no joining by code alone |
| `coop_stun_server` | empty | the STUN server (`host:port`) of a session whose master names none (a master's relays all answer STUN and are used first) or that has no master; empty is `stun.cloudflare.com:3478`, `off` none |
| `coop_room_name` | empty | the name the host last gave a room; *Create* offers it again |
| `coop_player_id` | empty (made at the first session) | this game's random id in sessions (32 hex digits); a host's ban holds on to it |
| `coop_port` | 37017 | the TCP port a host listens on for direct and LAN joins; LAN announcements use UDP 37018 |
| `coop_relay_only` | 0 | 1 sends everything through a TURN relay, never directly (hides the players' addresses from each other) |
| `coop_debug_delay_ms`, `coop_debug_jitter_ms`, `coop_debug_loss_percent` | 0 | test only: delay, jitter and loss added to everything this game sends |

Two environment variables exist for tests of the relays on one machine and are read when a session opens: `SH_COOP_TEST_BLOCK_DIRECT=1` offers and takes only relayed ICE candidates (as `coop_relay_only`, but every candidate is still gathered: a firewall that lets nothing in directly), and `SH_COOP_TEST_BIND=<address>` makes the ICE agent send from that one local address (for example `127.0.0.11`), so that games on the machine that runs the relay do not share its address. `SH_COOP_TRACE_ENEMIES=1` logs every monster each frame of play (`[COOP] trace <chara> slot <n> own|copy x z health state clip report`), as its owner runs it and as each copy shows it, so the delay of a copy behind its owner can be measured from the logs of games on one machine.
| `coop_voice` | `off` | the voice chat: `off` (the others are still heard), `activation` (the microphone sends while you speak), `push_to_talk`; Multiplayer > Settings and Options > Audio |
| `coop_voice_device` | empty | the microphone by its name; empty is the system's default |
| `coop_voice_threshold` | -42 | dB of full scale that voice activation needs, -70 to -10 |
| `action_coop_chat`, `pad_coop_chat` | `T`, none | open the chat line (Enter sends, Esc cancels); Options > Controls |
| `action_coop_talk`, `pad_coop_talk` | `B`, none | push to talk (a mouse button works too) |
| `action_coop_mute`, `pad_coop_mute` | none, none | the microphone on/off: switches `coop_voice` between `off` and the mode it had, with a message *Microphone off* / *on* |

## 4. Voice, chat and the pause menu

Nothing of them runs outside a session: no microphone, no sound of their own, no keys taken. The waiting lobby has the voice and a chat of its own: the Chat button of its bar opens the chat window (every line, scrolling, and a line to type; the lines carry on into the game), and blinks green and white while lines came since it was last open. Voice activation sends while the microphone is louder than `coop_voice_threshold` and 500 ms after, so speech is not chopped. Multiplayer > Settings, Options > Audio (its Voice chat group, the same rows) and the session's Options > Voice Chat show the microphone's level live over the threshold's scale (white while activation would send, gold below), in a session or not: the page opens the microphone while it shows. The voice is Opus at 16 kHz mono, 20 ms frames at about 20 kbit/s, on the unreliable channel; each partner has a jitter buffer of 60 ms and losses are concealed by the decoder. The decoded voice is mixed into the game's sound after its own mix, at the volume set for that partner. While the microphone sends, a speaker shows at the lower right; a partner who is heard gets a speaker beside his name marker. On a phone, `coop_voice` other than `off` asks for the microphone once; without a microphone or the permission the voice stays off with one log line. Touch screens get a chat button and, in push to talk, a talk button.

The chat key opens a line at the lower left (on a phone the system keyboard); the game gets no keys while it is open. Lines show for nine seconds with the sender's name in his character's colour, and the last ones show again while typing. The line edits as a text field: Left/Right, Home/End, Backspace/Delete, Ctrl with an arrow or Backspace/Delete by words, Shift to select, Ctrl+A/C/X/V; held keys repeat. A touch screen's line has a Paste button. The pause menu's Chat opens the lobby's chat window over the game.

A joiner sees his own ping at the lower left; the list of partners at the upper left gives each one's ping and a speaker beside a partner who is heard. The session's messages (joined, left, errors) are the game's toasts. In the inventory's Give window the count has ◀◀ ◀ ▶ ▶▶ (−10, −1, +1, +10) to click or tap; L1/R1 step by 10, and a held left or right repeats faster the longer it is held. The inventory shows what was given or received at once. The debug commands `pointer <x|off> [y] [up|down]` (the pointer at fractions of the window) and `keypress <key> [ctrl] [shift]` or `keypress text <text>` drive them in scripted tests.

The pause button opens the session's own menu over the running game: the menu `multiplayer.pause` of `gamedata/menus/multiplayer.lua`, in the look of the single player's pause menu (`src/features/coop/coop_pause.cpp` only hosts it over the game, so the world is never paused). Its rows: Continue, Controls (the controls reference), Chat (the chat window), the host's Lobby Settings (Close / Open the game to new players, a small dialog), Options and Leave the game (asked again). Options opens the game's Options screen as the inventory's Option does, the world going on under it, and the menu comes back when it closes; while a game is played its *Voice Chat* page holds each other player's voice volume (0–200 %) and mute, and the microphone's rows (as on Options > Audio, which links that page too while a game is played). Keyboard, controller, mouse and touch all work.

## 5. Debug commands

Cheats for testing a session from the console (`src/features/coop/coop_debug.cpp`, group `coop_debug`; `help coop_debug` lists them in the game). While a session runs they work only when the host allowed cheats (*Allow cheats* in the room's settings, `coop_cheats 1`); otherwise each answers that the room does not allow cheats, like the console's other cheats. A command that changes another player's game sends him a `Cheat` ([protocol.md](protocol.md), message 42) through the host; a game whose session allows no cheats drops it, so a modified game cannot force one on the others. A player is named by his index or his shown name (any case) as `coop_status` lists them; `all` is every other player.

| Command | What |
| --- | --- |
| `coop_tp <player>` | go to the player's place; only on the same map (moving between maps would load a map for one player only) |
| `coop_bring <player\|all>` | bring the player to this player's place; a player on another map or out stays where he is |
| `coop_kill <player\|all>` | strike the player down (this player too), as the console's `kill` does to Harry |
| `coop_revive <player\|all>` | revive a player who is out, at this player's place as a save point does (`Revive`); this player himself gets up where he fell |
| `coop_hp <player\|all> <1-100>` | set the player's health |
| `coop_give <player\|all> <item> [n]` | an item from nowhere, as the console's `give` gives it (a gun comes with its rounds) |
| `coop_spectate <player>` | a player who is out watches that partner (as left and right pick one) |
| `coop_flags_diff` | the flags' checksums; a joiner also asks the host's whole set, which repairs his, and the next `coop_flags_diff` names every flag that differed (as the host has it now) |
| `coop_event [handler]` | start an event of this map by its handler's name or slot as its trigger would, through the session's rules (a gathered scene starts for everyone); without one, list the map's handlers |
| `coop_enemy_info` | the monsters within 50 m: slot, type, distance, health, the player whose game runs it and whom it goes for (the same player), and who hurt it last (the host) |

`spawn <character>` puts a monster in front of Harry under the same gate, but in this game only: the other games have no monster of that slot. Not made, as too costly for what they give: moving a player to another map, and dummy local players (bots).

A phone is driven with `tools/android/shdbg.sh` ([DEVELOPMENT.md](../DEVELOPMENT.md)): `shdbg.sh -s <serial> cmd "coop_status"` runs a command in the game on the phone and prints its reply.

