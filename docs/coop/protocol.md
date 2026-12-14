# Multiplayer: protocol

Two protocols: the game's own between the players (sections 1–4), and the master server's API (section 5), with the invitation codes and room passwords (section 6). The code is in `src/net/protocol/` and `server/master/shmaster/app.py`.

## 1. Channels

Every pair of linked peers (each joiner and the host; in a master session also every two joiners, [architecture.md](architecture.md) section 3) shares one WebRTC peer connection (libdatachannel) with two negotiated data channels:

| Channel | Delivery | Largest message | Carries |
| --- | --- | --- | --- |
| `reliable` | ordered, reliable | 64 KiB | the handshake, the lobby, flags, events, items, death and revival, checksums, blobs (in 16 KiB chunks) |
| `unreliable` | unordered, no retransmission | 1200 bytes | `PlayerState`, `EnemyStates`, `Voice`, `CameraView` |

On the unreliable channel each message type keeps the newest sequence number it accepted; anything older (at most half the 16-bit range behind) is dropped, so a late pose never replaces a newer one. A message that comes on the wrong channel, is larger than its channel allows or does not decode is dropped and logged; it never reaches the game.

## 2. Encoding

`protocol/wire.h`: every value is written field by field, little-endian, with fixed widths or LEB128 varints (signed ones zigzag-coded); strings and byte runs carry their length first. Nothing is copied from memory as a structure and no float is sent: positions are Q12 metres, angles Q12 turns, bone rotations quaternions in Q14. Strings have hard limits (names 32 bytes, ids 96, texts 240).

A message is a header — type (1 byte), sequence (2), simulation tick (4) — and the body of its type. `HostChallenge` and `Hello` begin with the magic `SHMP`. The decoder checks sizes, ranges and the shape of every field; what a field names (an item, a flag, a map) is checked by the receiver against its game data. `kProtocolVersion` (19) changes with any change of the format; peers with another number refuse each other.

## 3. Messages

| # | Type | Direction | What |
| --- | --- | --- | --- |
| 1 | `HostChallenge` | host → joiner | protocol, game version, lobby id, host nonce, host DTLS fingerprint |
| 2 | `Hello` | joiner → host | protocol, game version, base-data hash, name, character, platform, player id (`coop_player_id`, what a ban holds on to), nonce, own fingerprint, mods (id, version, hash), MAC |
| 3 | `Welcome` | host → joiner | player index, max players, character, `mods_only` (a guest who may only fetch the host's mods; index 0), MAC |
| 4 | `Refuse` | host → joiner | reason (protocol, version, bad key, full, in progress, data, mods, character taken, malformed, kicked, closed: the host closed the lobby, password required: a join by address without the room's password, its detail the password's salt, banned: the host banned this player for the room's life) and a detail |
| 5 | `Lobby` | host → all | players (index, name, character, ready, ping: his round trip to the host as the host measures it, 65535 not known yet; sent every 2 s, in play too, so every game shows the same pings), difficulty, story, started, cheats allowed, the room's name (the host may rename it), who skips scenes (`host` or `anyone`), friendly fire, the room's friendly fire share and monster health in percent (1 to 1000; since protocol 14), the health a revived player gets up with in percent (1 to 100; since protocol 16), the host's pace: up to 16 pairs of a config.cfg key and its value as the file writes it, which a joiner takes for the session only and only for the keys of `sh::coop::pace_keys` ([rules.md](rules.md) section 4; since protocol 15) |
| 6 | `Ready` | joiner → host | ready or not |
| 7 | `PickCharacter` | joiner → host | character id |
| 8, 9 | `BlobBegin`, `BlobChunk` | host → joiner | a large payload (a snapshot, a mod file: its path inside the mod) with its size and SHA-256, then its bytes in chunks of at most 16 KiB, in order |
| 10 | `Start` | host → all | snapshot blob (0, or the `Snapshot` blob sent just before: the JSON of the host's save the session begins from), random seed, difficulty, story, cheats allowed, first map (another than the story's only with cheats); `late` with the place the host chose for him (x, z, heading), a kit of at most 40 items (name, count), the host's event flag words (his own pickups of weapons and tools cleared) and the numbers of those own flags, for one player who joins a game in progress |
| 11 | `PlayerState` | each → host → others (and over mesh links) | map, position, heading, health, flags (visible, down, flashlight, aiming, in scene, in menu, running, held: in a reaction to a monster, which keeps him as its target), up to 18 bone poses, the item in his hands (a weapon's name, `""` none), the paper map page he stands on (255 none: others draw his arrow on that page only; since protocol 17) |
| 12 | `Flags` | both | single flag changes (number, value, `own`: a flag each player keeps for himself, the pickup of a weapon or tool, whose value the receiver does not take), or `full` words from the host (a repair) followed by the host's own flags; and the paper map pages the sender holds (a bit per page: the receiver adds them to his); the monsters killed for good, per map, as the save's words of living monsters with the dead bits set (at most 256 words; the receiver clears them in his own save, so a monster killed by anyone does not come back on a room load; since protocol 17); the saved map variables' elements that changed (variable by its place in the sorted list of saved variables, element, value; with `full` every element, so a joiner and a late joiner take the host's values; the host takes a joiner's change and sends it to everyone, the sender too; since protocol 19) |
| 13 | `Give` | both | from, to, item, count, back (what a full inventory could not take, returned to the giver) |
| 14 | `MapChange` | host → all | map, snapshot blob, where to stand |
| 15, 16 | `EventStart`, `EventEnd` | host → all | a held event begins for everyone (map, index, handler, who started it; the others on that map are pulled in where he stands) and where it left the host; a joiner's request for a map the host is not on is passed to everyone, and the players of that map play it |
| 17 | `EnemyStates` | owner → others | map and up to 24 characters: slot, type, position, heading, health, the owner's behaviour state (control state, its step, the clip as a packed status and the time in it; since protocol 13), target, alert (its AI saw or heard its player in the last 3 s: a game the monster passes to has it find that game's player at once, so a hunting monster goes on hunting the next player); a joiner whose copy of a monster died while the owner's report still gives it health sends that copy's entry with himself as the target, and the host gives him the monster (it dies everywhere) |
| 18 | `EnemyHit` | each → host → all | a player's hit on a monster as his game landed it: slot, type, damage (Q12), attack, the player, where it struck, its knock-back, the map. Every other game lands it on its copy (the impact sound, the blood, the monster's reaction and death); the owner's copy is the one that counts. The host sets the player from the link a joiner's came on and remembers who hurt the monster last |
| 19 | `PlayerHit` | shooter → host → player | friendly fire: the player hit, the damage (Q12), the attack, the attacker's index (the host sets it from the link a joiner's came on), where it struck him; taken only while the room has friendly fire on. He takes it as a monster's blow: through his damage script (the flinch, the cry, the difficulty's share), with the blood and the impact sound of the attacker's weapon. With damage 0 it is a monster's hit on the sender in his own game (struck player → host → everyone else; the host names the player): the others show the blood and the impact sound of the monster's attack where it struck him, whatever the room's friendly fire |
| 20 | `PlayerDown` | each → all | a player died |
| 21 | `Revive` | both | a player revived, where he stands |
| 22 | `Checksum` | host → all; joiner → host | CRC32 per part (flags, map, monsters); a joiner in play answers each with his own flags' sum, which the host shows in `coop_status` |
| 23 | `RepairRequest` | joiner → host | the parts that differ |
| 24, 25 | `Ping`, `Pong` | both | once a second; the round trip is the ping shown |
| 26 | `Leave` | both | quit, host closed, timeout, error, kicked, banned (the host sent the player away; banned: for the room's life) |
| 27 | `ModRequest` | guest → host | a mod of the host's `ModList` by id; the host answers with its files ([architecture.md](architecture.md), section 5.1) |
| 28 | `Pickup` | each → host → all | a pickup of an item taken once: the player, the item, its flag, the stage (`holds`: his question is open, the others draw a ghost of the item where it lies, on the map and at the place named; `took`, `left`); the host answers a joiner's `holds` to him alone: `granted` (his question opens) or `refused` (another player, named, holds it or took it first: his pickup ends without it). The host relays only a granted `holds` |
| 29 | `Voice` | each → host → all (and over mesh links) | unreliable: the speaker's index, his own 16-bit voice sequence, whether it ends a run, and one Opus packet (20 ms, 16 kHz mono, 16 kbit/s, with the encoder's coarse copy of the frame before it, from which a receiver restores a packet lost on the way; at most 400 bytes; empty only on the end of a run). The host relays it with the speaker's index set by the link it came on |
| 30 | `Chat` | each → host → all | the sender's index and a line of at most 120 bytes of UTF-8 with no control characters (refused at decode otherwise); the host relays it with the sender's index set by the link it came on, and the receiver strips bidirectional controls and draws no markup |
| 31 | `Inventory` | each → host → others | whose it is, a player's health and items (name, count; at most 40). Every player sends his own when it changes: the host keeps the joiners' for his save and passes each on, so a player who is out can look at the inventory of the one he watches; the host sends one with `restore` when a loaded save gives a player back what he carried |
| 32 | `ModList` | host → guest | the host's active mods in load order (at most 64): id, version, hash, number of files, bytes |
| 33 | `MeshPeers` | host → joiners | master sessions: each player's index and his id on the master (at most 16, ids of at most 32 bytes); a joiner links to every other joiner named and drops links to those no longer named |
| 34 | `MeshLinks` | joiner → host | the players this joiner has a working mesh link with (one bit per index); the host stops relaying a pair's `PlayerState` and `Voice` when both ends name each other |
| 35 | `SceneSkip` | host → all; joiner → host | a scene every player watches (map, event index, the step of the sender's script then, page). Page 0: the host skipped it; each game gives the skip to its own script at once, wherever that is (a script that cannot skip at its step yet gets it again on the next steps, until it jumps or reaches the host's step), and its open text boxes of the scene close. Page above 0: its text goes on, every game's to that page (the pages turned in the scene, counted alike in every game); a game behind turns its pages until it is there, and a player's own press turns nothing by itself. With skip by `anyone`, or in a scene on a map the host is not on, a joiner's skip or page goes to the host, who passes it to everyone; else only the host's count |
| 36 | `Effects` | each → host → all | what a player's body did since his last frame (at most 32), with the sound bank of his weapon (its sounds are tones of that bank, loaded as a guest bank when the receiving game holds another for its own weapon): a sound of his (its number, volume, pitch, placement flags, whether it is a footstep), his gun's flash (the attack and the aim) and a bullet's mark on a wall (point, direction and origin, Q12). The others play them where they draw his body; a door the player opened, by the name of its open sound (each game plays it where his body is, at full volume within `door_sound.full_m` of this player and fading to nothing at `silent_m`; since protocol 18) |
| 37 | `Rename` | joiner → host | the player's new name (at most 32 bytes, not empty), sent when he changes `coop_player_name` in the lobby; the host cleans it and sends the lobby again |
| 38 | `Spectate` | joiner → host | whom a player who is out watches now (a player index, 255 no one), sent when it changes; the host keeps the host's own |
| 39 | `Watchers` | host → joiner | the players who watch this one (one bit per index), sent when it changes; a player sends his view only while it is not 0 |
| 40 | `CameraView` | watched → watchers (host relays) | unreliable: the view the watched player's game drew ([architecture.md](architecture.md) section 4.1): the player, the sender's clock (ms, 32 bits), the eye (3 × Q12 world), the eye's rotation (a quaternion, 4 × Q14, w ≥ 0), the projection distance (above 0) and the kind of view (bits 0–1 the camera style 0 classic, 1 third person, 2 first person; bit 2 a fixed-angle shot; bit 3 his head is not drawn: the eye is in it; other bits refused), and the scene every player watches whose text he shows (its event number on his map, 65535 none) with the pages his text turned in it, which a watcher's text follows page by page. 39 bytes with the header, at most about 15 a second and only while it moves |
| 41 | `CameraCut` | watched → watchers (host relays) | the same as `CameraView`, reliably and at once, when the view jumps (another of the room's cameras, a door, another kind of view, a new watcher) or a page of the scene's text turned |
| 42 | `Cheat` | each → host → the player | a console cheat of a session that allows cheats ([api.md](api.md) section 5): kind (0 bring, 1 strike down, 2 health, 3 give), from, to, map, x, y, z (Q12), yaw, amount (health in Q12, or the count of a give, 1–65535) and item. Bring needs a map, health an amount above 0, give an item and a count; the host passes it to `to` (its `from` set from the link), and a game whose session allows no cheats drops it |
| 43 | `Drops` | joiner → host (`request`); host → all | what a fallen player left where he fell: map, x, y, z (Q12) and up to 64 items (name, count, flag). A joiner's own death sends them as a request without flags; the host gives each a free `CoopDrop` flag (gamedata/flags/game.json), clears it if it was taken before, and sends the drops to everyone; a late joiner gets those not taken yet. Taking one sets its flag, which reaches everyone as any flag does (since protocol 17) |

Over a mesh link (joiner ↔ joiner) only `PlayerState`, `Voice`, `CameraView`, `CameraCut`, `Ping`, `Pong`, `Leave` and the handshake are taken; anything else is dropped. The receiver takes the sender's index from the link, never from the message.

## 4. Handshake

1. Signaling (section 5, or the host's own WebSocket on `coop_port`) exchanges the SDP offer and answer and the ICE candidates; DTLS sets up the channels.
2. The host sends `HostChallenge`. The joiner checks the protocol and version and answers `Hello`, with `mac = HMAC-SHA256(room key, "client" ‖ transcript)`; the transcript is every field of both messages, both fingerprints included.
3. The host checks the MAC, the protocol, the version, the base-data hash, the mods, the free places and the character, and answers `Welcome` with `HMAC-SHA256(room key, "host" ‖ transcript ‖ player index ‖ mods_only)`, or `Refuse`. Different mods give a `Welcome` with `mods_only` and the host's `ModList`, not a refusal.
4. The joiner checks the host's MAC. Either side that sees a wrong MAC closes the connection. The handshake must end within 20 s; a peer silent for 10 s afterwards is dropped.

The room key is `HKDF-SHA256(code, salt = lobby id)`; a session without a master uses the lobby id `direct`. See [security.md](security.md).

**Mesh links** use the same three messages; the joiner with the lower index plays the host's part (`HostChallenge`, then `Welcome` with his own index), the higher one offers and sends `Hello`. Their MACs use the labels `mesh client` and `mesh host` instead of `client` and `host`, and the transcript is followed by the challenger's and the offerer's index, so a mesh handshake can stand neither for a handshake with the host nor for another pair's. Each side checks that the index it was told by the host (`MeshPeers`) is the one in the MAC.

**A link made again** (architecture section 6) runs the handshake again on the new connection: the same messages, labels and checks as the first time, the `Hello` with a fresh nonce and the new certificate's fingerprint. The host takes it only for the player that route already belongs to (same name) and answers with his index; the old link carries on until the new one passed.

**Signaling texts** (`{"t":"offer"|"answer","sdp":...}`, `{"t":"cand","c":...,"mid":...}`) carry `"g":n` from the second link between two peers on: the generation of the link they belong to. An offer of a newer generation than any seen makes the answering side open a new link; texts of older generations are dropped.

**A signaling route made again.** A joiner's first text to the host is `{"t":"route","id":<token>}`, 32 random hex digits. When his signaling connection breaks (a phone's Wi-Fi gone for a while closes its sockets), he connects again every 2 s for up to 30 s — directly to the host's port, or to the master with `hello` and `join` of the same lobby with his `seat` (section 5.1: a new member id in his old place, at once even in a full room) — and sends `{"t":"resume","id":<token>}` first; the host's end of the route takes the new connection (and, through the master, the new id) instead of a new joiner, and the joiner then makes the link again as above. Meanwhile neither side drops the other for silence. `{"t":"bye"}` ends a route on purpose (a player leaves, the host closes): its other end waits for nothing. The `Inventory` a host sends with `restore` has the health -1 for a player who left while down: he comes back down.

## 5. The master server's API

`wss://<master>/api/v1/ws` (plain `ws://127.0.0.1:22898` behind nginx, [deployment.md](deployment.md)), one JSON object per text frame of at most 32 KiB, `op` names it. The first message must be `hello`. The master pings the socket every 20 s (WebSocket ping frames, answered by the library); the game also sends `{"op":"ping"}` at least every 60 s, as Cloudflare drops connections idle for 100 s. A socket that closes takes the rooms it hosts with it; the game reconnects and hosts again.

### 5.1 Messages

| Client sends | Answer | Notes |
| --- | --- | --- |
| `{"op":"hello","version","protocol"}` | `welcome {regions, relays, ice:{stun}, max_players}` | `protocol` is the master's own (1), not the game's; a wrong one is refused with `protocol`. `version` (at most 32 bytes) is the game's: rooms are joined only between equal versions; `list` without `version` lists every version (the game greys the others) |
| `{"op":"create", lookup, listed, name, max_players[, code][, password_salt, password_verifier][, room fields]}` | `created {lobby, room, ice, regions, relays}` | a private room (`listed` false) is known by `lookup` alone; a public one also sends `code` (8–32 of `0-9A-Z`; the game sends its 8-symbol invitation code, section 6) and, with a password, its salt and verifier (section 6). `max_players` is clamped to 2–16 |
| `{"op":"update"[, players][, started][, closed][, room fields]}` | — or `error bad_room` | the host's room for the browser; a key left out keeps its value; an update with a bad field changes nothing. `closed` (the host closed it from the pause menu) takes it off the list and refuses `join` with `closed` |
| `{"op":"find","lookup"}` | `found {lobby, room}` or `error` `not_found` (with `left`), `locked`, `busy`, `rate_limited` | a private room by its invitation code (section 6) |
| `{"op":"join","lobby"[,"password_verifier"][,"seat"]}` | `joined {lobby, room, ice, regions, relays, peers, seat[, code]}`; the host gets `peer {peer}` | `code` only for a public room; `peers` are the other joiners' ids. A room with a password answers `password_required {password_salt}` without the verifier and `bad_password {left}` with a wrong one. `seat` (32 hex digits) is the joiner's place in the room, new with each `joined`: a join that shows it (his signaling connection made again after it broke, or his game started again after it stopped without leaving: [architecture.md](architecture.md) section 6) takes that place at once, even in a full room whose master has not yet seen his old socket die; the host gets `peer_left` for the old id, then `peer` for the new one, and the old socket is closed. A seat is dropped when its member leaves |
| `{"op":"signal","to","data"}` | the target gets `signal {from, data}` | between members of one room only: a joiner and the host (`"host"`), or two joiners (the mesh); `from` is set by the master; `data` at most 16 KiB |
| `{"op":"list"[,"version"][,"q"]}` | `lobbies {items, relays, regions}` | the public rooms of that version (`""` any) whose name contains `q` (case-insensitive) |
| `{"op":"relays"}` | `relays {relays}` | the online relays, to refresh their pings |
| `{"op":"leave"}`, `{"op":"ping"}` | —, `pong` | |

**Room fields** (in `create` and `update`; every one optional):

| Field | Form | Shown as |
| --- | --- | --- |
| `name` | text, cleaned: control, format and bidirectional characters removed, spaces collapsed, at most 32 characters; empty gives `Silent Hill` on `create` and keeps the old name on `update` | the room's name (the host's Lobby Settings rename it) |
| `map` | a data name (`silenthill:Cafe`; letters, digits, `_ . : -`, at most 96) or `""` | the map, when the game runs |
| `story` | a data name or `""` | the story |
| `difficulty` | `-1`, `0`, `1` or `easy`, `normal`, `hard` | `easy`, `normal`, `hard` |
| `mods` | at most 64 of `{id, version, hash}`: `id` a plain folder name (letters, digits, `_ - .`, not starting with `.`, at most 64), `version` text of at most 32, `hash` lower-case hex (8–64 digits) | the mods and whether the player has them |
| `relay` | `""` (none), `"auto"` or a relay id (`r-` and 12 hex digits) | with `relay_name` from the master's registry |
| `roster` | at most `max_players` of `{name, character}` (name cleaned as above, at most 32; character a data name) | the players in the room dialog; sets `players` |
| `players` | a number (ignored when `roster` is given) | |
| `started` | bool | `state`: `waiting` or `in_game` |
| `ping` | `-1` (unknown) or `0`–`9999` | the host's round trip to the room's relay in ms, as it measured it (the STUN ping below); the browser adds the joiner's own ping to that relay for the room's ping |

**A room** (`room` in answers, each entry of `items`): `{"lobby", "name", "players", "max_players", "full", "version", "started", "state", "locked", "map", "story", "difficulty", "mods", "relay", "relay_name", "ping", "roster"}`, and `password_salt` when `locked`. The list holds at most 500 rooms, those with a free place first, then by players, then by name; closed and private rooms are never in it, and neither is any code.

**A relay** (`relays`): `{"id", "name", "region", "stun", "load"}`, online approved relays only, least loaded first. `stun` is `host:port` (an IPv6 address in brackets): the game sends a STUN binding request there and shows the round trip as the relay's ping; *Automatic* takes the lowest.

`ice` is `{"stun":[urls], "turn":[{"url","username","credential","region","relay"}]}`, the TURN entries ordered by the relays' load, with credentials valid for `SH_MASTER_TURN_TTL` seconds. The user name is `<expiry>:<the player's master id>`: coturn counts its per-user quota by the part after the colon, so each player has a quota of his own. The game takes the entry of the relay chosen and one more: a link made again after one relay died goes through the other.

### 5.2 Errors and limits

Errors are `{"op":"error","code","message"}`, some with more keys:

| Code | When |
| --- | --- |
| `protocol`, `hello_first` | a wrong master protocol; anything before `hello` |
| `bad_json`, `unknown_op` | |
| `rate_limited` | more than 40 messages a second on one socket, 6 creates or 20 finds a minute from one address; more than 30 connects a minute from one address (`retry_s`, then the socket closes) |
| `too_many_connections` | the address has 8 sockets open already (`limit`); the socket closes after it |
| `not_found` | no such room; for `find` also `left`: failed lookups or passwords this address may still make |
| `locked` | this address made 10 failed code lookups or wrong passwords within 15 minutes and is locked out of both for an hour; `retry_s` says how long. While locked, even a right code is not looked up |
| `busy` | the server saw more than 600 failed lookups in the last minute from everyone together: every lookup waits (`retry_s`) |
| `password_required` (`password_salt`), `bad_password` (`left`) | joining a room with a password; also `bad_password` when creating with a malformed salt or verifier, or a password on a private room |
| `bad_room` | a room field of the wrong form (`message` names it) |
| `bad_lookup`, `bad_code`, `lookup_taken` | create: the lookup value is not 64 hex digits, a public room's code is not 8–32 of `0-9A-Z`, another room has that code (the host draws another) |
| `full`, `closed`, `version`, `server_full`, `already_in_lobby` | join and create |
| `bad_signal`, `no_route` | a signal too long or not a string; to nobody of the room |

A member who leaves is announced as `peer_left {peer}`; the host leaving is announced as `peer_left {"peer":"host"}` and closes the room. A socket whose peer vanished without closing it (a phone that lost its network) is seen dead by the master's pings within about 40 s; meanwhile it keeps its member's place, which his `seat` takes back at once. Oversized frames close the socket (1009); a blocked address is closed at once (1008). More than 8 sockets or 30 connects a minute from one address are answered with an error first and then closed (1008): `too_many_connections {limit}` and `rate_limited {retry_s}`; the game shows the first as "too many connections from your address" (`ui.coop.error.too_many_connections`). Every limit is per client address (an IPv6 /64 counts as one) and set in the master's `.env` ([deployment.md](deployment.md)).

### 5.3 HTTP

`GET /api/v1/health`, `GET /api/v1/whoami` (`{"ip"}`), `GET /api/v1/lobbies?version=&q=` (`{"items","relays","regions"}`, as `list`), `GET /api/v1/relays` (`{"relays"}`), `GET /api/v1/regions`; the relay agent's `POST /api/v1/relays/register` and `POST /api/v1/relays/heartbeat`; the admin endpoints under `/api/v1/admin/` ([relay.md](relay.md), section 6). 120 requests a minute per address.

## 6. Invitation codes and room passwords

### 6.1 The invitation code

A private room's code is **8 symbols** from the alphabet `23456789ABCDEFGHJKMNPQRSTUVWXYZ` (31 symbols: no `0`, `O`, `1`, `I`, `L`), drawn uniformly from the system's random source (a random byte below 248 gives the symbol `byte % 31`, others are drawn again): 31⁸ ≈ 8.5 × 10¹¹ codes, about 39.6 bits. It is shown as `ABCD-EFGH`. Typing is case-insensitive; spaces and `-` are ignored; anything else, or another length, is not a code. The canonical form is the 8 upper-case symbols.

From the canonical code (ASCII bytes), with HKDF-SHA256 (RFC 5869, 32 bytes of output):

- **lookup value** = lower-case hex of `HKDF(ikm = code, salt = "silent-hill-pc multiplayer lobby lookup v1", info = "lookup")`. The host sends it in `create`, a joiner in `find`.
- **room key** = `HKDF(ikm = code, salt = lobby id, info = "silent-hill-pc multiplayer room key v1")`, the lobby id being the master's (`l-…`), or `direct` without a master. The handshake's MACs use it (section 4).

The derivations are those of the 20-symbol codes before; only the code is shorter. A public room's code is an invitation code like a private one's: the host draws 8 symbols, sends the code in `create` with its lookup value, and the master hands it to whoever joins from the list; a friend may also type it (`find`). The master still accepts 8 to 32 symbols for the hosts of older versions, which drew 20.

### 6.2 A public room's password

A password is a separate secret, never sent to the master in clear. With `p` = the password as UTF-8 bytes, leading and trailing spaces removed (1–64 bytes), and `salt` = 32 lower-case hex digits the host draws at random for the room:

- **verifier** = lower-case hex of `PBKDF2-HMAC-SHA256(p, salt = "silent-hill-pc room password verifier v1:" + salt, 100000 iterations, 32 bytes)`. The host sends `password_salt` and `password_verifier` in `create`; the master keeps only the SHA-256 of the verifier. A joiner gets the salt from the room's `password_salt` (or from `password_required`), computes the verifier from what he typed and sends it in `join`. The master answers `joined` with the code only for the right one.
- **password key** = `PBKDF2-HMAC-SHA256(p, salt = "silent-hill-pc room password key v1:" + salt, 100000 iterations, 32 bytes)`, never sent anywhere.
- **room key** of a room with a password = `HKDF(ikm = code ‖ password key, salt = lobby id, info = "silent-hill-pc multiplayer room key v1")` (the code's ASCII bytes followed by the 32 bytes of the key). So the master, which knows the code of a public room, still cannot complete a handshake without the password.

A player who types a wrong password is refused by the master (`bad_password`); one who got past it some other way fails the handshake (`Refuse` with bad key).

### 6.3 Test vectors

Salt `00112233445566778899aabbccddeeff`, password `hunter2`, code `ABCD2345`, lobby id `l-0123456789abcdef`:

| Value | Result |
| --- | --- |
| verifier | `5a4a20951aeecd1018e769f21f27c716ec9a4b6064bcc88b93f62eb458648a84` |
| password key | `00e36b7741d5cd39dddcacc300c9597812ad58ae6484f6a17e36b5584a0cdea1` |
| lookup value | `d7e7d6967e46fd995ba124d41ab6876152aa13243d26109f03404c1aaf481e2a` |
| room key | `54191fc39f0d9af142368b761ab1c25dab7dc7d8491bc981f047c7f89a39ab2d` |
| room key with the password | `6c9246244301db8c29d59d498e745517a3eecd3dc03ecdf79e9f686c6679c118` |

`server/master/tests/test_rooms.py` checks them; the verifier and lookup value were also checked with `openssl kdf`.
