# Data: what a mod's files do

[Back to the guide](README.md)

A mod repeats the paths of `gamedata/`. What a file of a mod does depends on its kind:

- it **replaces**: the file of the last mod in the load order is taken, the others are not read;
- it **patches**: the files of all mods are applied in order over the game's, the later one has the last word;
- it **merges**: JSON data files — the game's file plus each mod's patch in load order, by fields and by record keys ([merging JSON](#merging-json-data)).

## Layout of a mod

| Kind | Path in the mod | How it applies | More |
| --- | --- | --- | --- |
| Pictures | `convert/textures/<FOLDER>/<NAME>.png` (or `.dds`), `<NAME>.pNN.png` | replaces a picture or one palette row; any size | [assets.md](assets.md#textures) |
| Models | `convert/models/**/*.glb` | replaces a model | [assets.md](assets.md#character-models) |
| Disc files | the disc's path in the mod's root: `CHARA/HERO.ILM`, `BG/*.TIM`, `ITEM/*.TMD`, `ANIM/*.ANM`, `XA/...` | replaces the disc file for everything that reads its bytes | [assets.md](assets.md#disc-files) |
| Animations | `convert/anim/ANIM/<name>.anim.json`; clip tables `tables/anim/<table>.json` | the first replaces, the second merges (records by `index`); changing timings is gameplay | [assets.md](assets.md#animations) |
| Map data | `maps/<map>/*.json` | merges | [maps](#maps) |
| Map scripts | `maps/<map>/events.lua`, `world_objects.lua`, `hooks.lua`; `scripts/map_hooks.lua`, `scripts/map_rooms.lua` | a layer over the game's file | [scripting.md](scripting.md#script-layers) |
| Map geometry | `maps/areas/*.glb` | replaces | — |
| Items | `items/<Name>.json`; another mod's: `items/<mod>/<Name>.json` | patches an item of the game or adds `<mod>:<Name>` | [items and weapons](#items-and-weapons) |
| Weapons | `weapons/<Name>.json`, `weapons/<mod>/<Name>.json` | patches (an attack row by its `input`) or adds | [items and weapons](#items-and-weapons) |
| Characters | `chara/<Name>/character.json`; Lua: `chara/<Name>/behavior.lua`, `actions.lua`, `fallback_ai.lua`, the shared `chara/common.lua`, `combat.lua`, `fallbacks.lua` | `character.json` patches by keys (`null` removes a key) or adds a character; `state.json`, `part_variants.json` merge; Lua is a layer | [characters](#characters) |
| Co-op characters | `chara/<Name>/character.json` with `as_player`, an entry in `config/coop.json` `characters` | merges (`characters` by `id`) | [co-op characters](#co-op-characters) |
| Event flags | `flags.json`, `flags/*.json` | patches descriptions of the game's flags, adds flags `<mod>:<name>` | [flags](#flags) |
| Sound names | `sounds/<any>.json` | patches the sound registry | [assets.md](assets.md#sound) |
| Sound files | `convert/audio/...` | replaces a file | [assets.md](assets.md#sound) |
| Surfaces (footsteps) | `world/surfaces.json`; `maps/<map>/footsteps.json` | patches; merges (by `name`) | [assets.md](assets.md#an-example-footsteps) |
| Text | `text/<language>/**/*.json` | patches by keys; new keys are added; `text/<language>/messages.json` holds messages a script shows on any map | [assets.md](assets.md#text) |
| A language | `text/<code>/lang.json` and the translation beside it | adds a language to *Options > Language* | [translation.md](translation.md) |
| Menus | `menus/*.lua` (needs `"scripts": true`) | run after the game's menus | [scripting.md](scripting.md#menus-and-option-pages) |
| The mod's script | `scripts/main.lua` (needs `"scripts": true`) | the mod's own script in its own environment | [scripting.md](scripting.md) |
| Game settings | `config/*.json` | merges; gameplay, except `title_fog.json` | [game settings](#game-settings) |
| Harry's drawn map | `config/drawn_map.json`, `maps/<map>/drawn_map.json`, the paper picture | patches by keys; a picture replaces | [Harry's drawn map](#harrys-drawn-map) |
| The game manifest | `game.json` | merges (`maps` by `name`) | [game settings](#game-settings) |
| Shaders | `shaders/<file>` | replaces the built-in shader of that name | [assets.md](assets.md#shaders) |
| Screens | `menu/*.json` (`staff_roll.json`, `menu_style.json`, `text_style.json`, `options.json`, `boot_logos.json`, `movies.json`, `title_menu.json`, `map_screen.json`, ...) | merges | each file's `description` |
| Effects | `effects/*.json`, `npc/rules.json` | merges | each file's `description` |
| Movies | `FMV/<name>.avi`, `FMV/<name>.mp4` | replaces a movie whole | [assets.md](assets.md#movies) |
| Glyphs of the game font | `font/glyphs/<name>.glyphs` | patches: a mod's glyph replaces the font's, new ones are added | [assets.md](assets.md#fonts) |
| Fonts for other characters | `font/*.ttf`, `*.otf`, `*.ttc`, `*.shbf` | adds | [assets.md](assets.md#fonts) |

Every JSON file of `gamedata/` may carry a top-level `"description"`: an explanation for modders of what the file is, what its fields mean and in which units. Loaders do not read it, and a mod may write its own.

## Merging JSON data

Several mods can change one JSON data file. The game takes its own file and lays the file of every active mod over it in load order. A mod's file is a patch: it holds only what the mod changes.

- **Objects** merge by key, recursively. A new key is added; `null` removes a key.
- **Arrays of objects** merge by the record's key field: the file's key from the table below, else the first of `id` and `name` that every record of the patch has. A record with a key the base has merges into it; a new one is appended, or placed with `"$after": <key>` / `"$before": <key>` (which also moves an existing record); `"$remove": true` removes a record. An array whose records have no key is replaced whole.
- **Arrays of values** (numbers, strings) are replaced whole. To extend one write `{"$append": [...]}` or `{"$prepend": [...]}`; to take values out, `{"$remove": [...]}`.
- **Pairs of a readable value and its fixed-point twin** (`speed` / `speed_q12`, `x` / `x_q12`): when a patch sets one of the pair and not the other, the base's other one is dropped, so the old copy cannot hide the change.
- **`"$replace": true`** in a nested object: that object replaces the base's whole. At the root of the file it replaces the whole file, and only when the file's path is in the `"replace"` list of `mod.json`; otherwise it is a warning and the file merges as a patch. Two mods replacing one path conflict ([load order, rule 7](mod-json.md#the-load-order)).
- **`"$keys": {"path": "field"}`** at the root of a patch names the key of an array the table does not have.
- Keys beginning with `$` never reach the result; an unknown directive is a warning.
- A broken file of a mod is skipped with a warning and the others apply.

The log says what happened: `[MODS] mod X: maps/map0_s01/world_objects.json: modified 2, added 1, removed 0`.

Array keys other than `id` / `name`:

| File | Array | Key |
| --- | --- | --- |
| `maps/<map>/world_objects.json` | `objects` | `name` |
| `maps/<map>/handlers.json` | `handlers` | `index` |
| `maps/<map>/tables.json` | `symbols`, `functions`, `variables` | `symbol` |
| `maps/<map>/footsteps.json` | `places` | `name` |
| `maps/<map>/spawn_overrides.json` | `spawn_overrides`; `spawn_variants.variants` | `id` (a record without one is appended); `name` |
| `maps/<map>/map.json` | `points`, `cameras`, `collision_triggers`; `spawns` | `index`; `group,slot` |
| `maps/<map>/points.json`, `events.json`, `cameras.json`, `collision.json` | `points`, `events`, `cameras`, `triggers` | `index` |
| `tables/anim/*.json` | `entries` | `index` |
| `config/difficulties.json` | `difficulties` | `label` |
| `config/pickups.json` | `pickups` | `item` |
| `game.json` | `maps` | `name` |

Lists that work by "first match" (`particles.json` `init` / `update`, `spawn_variants.choices`) and positional tables (`config/sound_tables.json`) have no key and are replaced whole.

## Names and namespaces

There are no numeric ids in the data. An item, weapon, character, flag, sound, message or menu is named, and numbers are the engine's private business.

**Form.** An identifier is `namespace:Name`. The name is PascalCase: letters, digits and `_`, not starting with a digit. The base game's namespace is `silenthill`; a mod's is its `id` from `mod.json`, not the folder name. The identifier comes from where the file is, not from a field inside it: `gamedata/items/HealthDrink.json` is `silenthill:HealthDrink`, `gamedata/chara/Harry/` is `silenthill:Harry`.

**Short names.** A name without `:` is resolved like this:

1. in the namespace of whoever writes it (a mod's data and scripts: the mod's namespace; the base: `silenthill`);
2. else `silenthill:<Name>`;
3. else the only namespace that has such a name.

So a mod's script may write `"done"` for its own flag `mymod:done` and `"HealthDrink"` for the game's item. When a name exists in several mods and no rule picks one, it is an error and the full name is needed.

**Adding and changing.**

- `mods/<mod>/items/<Name>.json`: when the base has `silenthill:<Name>` the file patches it; otherwise it is a new thing, `<mod id>:<Name>`. The same holds for `weapons/` and `chara/<Name>/character.json`.
- `mods/<mod>/items/<namespace>/<Name>.json` (and `weapons/<namespace>/`) patches a thing of another namespace.
- A mod never "overrides" a base thing with its own namespace: `mods/m/items/HealthDrink.json` is always a patch of `silenthill:HealthDrink`.
- Two mods with a thing of the same name do not conflict: they are `a:Crowbar` and `b:Crowbar`.

**Numbers.** The engine gives a new thing of a mod a free internal number at load, deterministically: the same set of mods gets the same numbers. Saves hold names, so a save with a mod's item is read after the mod set changes (when the item is gone the log warns). The few limits that numbers still impose:

- an item whose number is above 255 exists in the inventory, the save and Lua, but cannot be written into the byte tables of a map (the item of an event in `events.json`);
- a character whose number is above 127 cannot be put into a map's byte spawn table, only spawned through `spawn_overrides.json`, `charas.json` or Lua.

**Where names are written.** In data (`"item"`, `"ammo"` of a weapon; `"required_item"`, `"required_flag"`, `"complete_flag"` of a map event), in scripts (`sh.item.give("HealthDrink")`, `sh.flag.get("M1S03_ShotgunShells0")`, `sh.entity.spawn{chara = "Groaner"}`), in text keys (`item.HealthDrink.name`) and in saves. Files of the game are named by their disc path (`"TIM/LIBRBOOK.TIM"`), so a name is right on a disc of any region.

## Items and weapons

One file per thing: `gamedata/items/<Name>.json` and `gamedata/weapons/<Name>.json`. The file name is the identifier.

**An item** (`items/<Name>.json`):

- `group`: `health`, `keys`, `puzzle`, `melee`, `guns`, `ammo` or `portable`;
- `pickup_count`: how many one pickup gives (handgun bullets 15, shells 6; default 1);
- `world_model`: the model lying on the ground (`AIDKIT_N`, `DRINK_NE`, ...);
- `inventory`: the item's rules on the inventory screen — `order`, `stack_limit`, `keep_when_empty`, `command`, `command_in_hand`, `pickup` (`item` / `special`), `pickup_once`, `name_tag`, `usable_ammo`, `selectable`, `examine_picture`, `heal` (a row of `health_items` in `config/gameplay.json`) and others; the shipped files of `gamedata/items/` show each of them in use.

The name and the description are text, not item data: the keys `item.<Name>.name` and `item.<Name>.desc` in `text/<language>/items.json`.

**A weapon** (`weapons/<Name>.json`):

- `class`: `melee` or `gun`; `item`: the item the weapon is carried as; `clip`: the magazine (`null` is unlimited); `ammo`: the ammunition item;
- `attacks`: the rows `tap`, `hold` and `multitap` with damage (`power`), reach, the hit window (`keyframe_start`, `keyframe_length`) and more; a shot is the `tap` row of a `gun`, and `pellets` makes it a shotgun blast;
- `rig`: Harry's animation block for the weapon.
- `muzzle_light`: a gun's muzzle flash as a light of the modern lighting (colour, intensity, range, fade); rendering only.
- `muzzle`: the end of a gun's barrel, `{"position": [x, y, z], "flash_size": 1.25}`: `position` in metres in the held model's own axes (the axes of its file in `convert/models/ITEM/`, as `config/held_items.json` puts it on the hand bone; z points along the barrel), `flash_size` how much larger than the original's the flash's blades are drawn (0.25 .. 4, default 1). The shot's muzzle flash and the light of `muzzle_light` are drawn there, carried by the hand bone every frame, the flash in front of the gun and the hand so the barrel does not cut it; the Hyper Blaster's beam starts there too. Rendering only: the effect itself and the gun smoke keep the point of the gun's entry in `effects/combat_effects.json` "guns", where a gun without `muzzle` also draws its flash. A weapon that `extends` a gun inherits it, and a mod's gun with only `like` takes that gun's. The base guns: Handgun `[-0.0117, 0.0469, 0.2852]`, Shotgun `[-0.0156, 0.0703, 0.4336]`, HuntingRifle `[0.0117, 0.1406, 0.8711]` (each with `flash_size` 1.25), HyperBlaster `[0, 0.1523, 0.3398]`.
- `reload_on_raise`: a gun is filled from the ammo carried as it comes up, as the original does with the option *Auto Reload* at its default (`true`); `false` leaves the magazine as it is, so the gun is reloaded only by the reload button, the inventory's Reload or a shot with the magazine empty (with the option at 1 or 2).
- `touch_icon`: the picture of the touch screen's attack button while the weapon is in hand, a file of `gamedata/ui/touch/` without `.svg` (`attack_pistol`, `attack_shotgun`, `attack_rifle`, `attack_blaster`, `attack_blade`, `attack_blunt`, `attack_axe`, `attack_chainsaw`, `attack_drill`, or a mod's own); without it a gun shows `attack_pistol`, a melee weapon `attack_blunt`.

What a mod's file does:

```json
{ "pickup_count": 2 }
```

as `mods/<mod>/items/HealthDrink.json` patches the base item: only the named fields change.

```json
{ "clip": 30, "attacks": [ { "input": "tap", "power": 150 } ] }
```

as `mods/<mod>/weapons/Handgun.json` patches the weapon: the attack row is found by its `input`.

A file with a name the base does not have is a new item or weapon of the mod. A mod that changes `items/` or `weapons/` declares `"gameplay": true`.

### A new weapon

The example [`examples/mods/frontier_arms/`](../../examples/mods/frontier_arms/) adds a gun and a melee weapon. A new weapon needs:

- `weapons/<Name>.json` with `class`, `item`, `attacks` and `rig`. The simplest `rig` is a copy of a base weapon's of the same kind: the handgun's for a gun, the axe's or the pipe's for a melee weapon;
- `items/<Name>.json` of the group `guns` or `melee`, and for a gun its ammunition (`ammo`, `clip`) as one more item;
- its sounds in `rig.sounds`: `attack`, `reload`, `out_of_ammo` are names of the sound registry, which the mod declares in `sounds/<any>.json` ([assets.md](assets.md#sound));
- what it looks like in Harry's hand: an entry of `config/held_items.json` for its item (`{"items": {"<mod>:<Name>": {"model": "ITEM/HANDGUN.PLM"}}}` in the mod's file adds it to the game's table), a model of the game by its disc path or a `.glb` of the mod's own `convert/models/` (`"<mod>/<file>.glb"`, in the hand bone's space: metres, the grip about (-0.012, 0.06, 0.107), the length along +y like the kitchen knife's); a model made otherwise is put in the hand with `rotation` (degrees about the file's x, then y, then z), `scale` and `offset` (metres in the file's axes, after the turn); without an entry nothing is drawn in the hand;
- optionally `"like": "<base weapon>"`: the base weapon it stands for wherever the game knows only its own weapons. It takes the details hard-wired in Harry's script (the shape of the blade's tip, the step speed while turning with the weapon raised); the sound bank loaded as it comes into the hand is that weapon's, so `rig.sounds` that name the game's weapon sounds (`handgun_shot`, `handgun_reload`, ...) play the sounds of the weapon it is like; and a gun's shot draws that gun's muzzle flash, smoke and puffs (its entry of `effects/combat_effects.json` "guns") unless the mod's own `effects/combat_effects.json` gives the weapon an entry of its own under its name, with the weapon's own `muzzle_light` when it has one. The default is `SteelPipe` for a melee weapon and `Handgun` for a gun; a `like` that is not a weapon of the base game gives none of these.

In the game: `give <Name>`, `equip <Name>`, `spawn Groaner`, and the damage shows in the enemy's health (`health` in the console).

### A thing built on another: "extends"

A mod's new item or weapon can be built on one that exists, so its file holds only what differs: `"extends": "<Name>"` (a thing of the base game, or the mod's own; `"<mod>:<Name>"` for another mod's) in `items/<Name>.json` or `weapons/<Name>.json` takes the data of that thing (its file and every change mods made to it before) and lays this file on top of it:

- a key the file gives replaces the base's; a key it leaves out is the base's;
- an object merges key by key (`inventory`, `muzzle_light`, `rig`, `rig.sounds`, ...);
- the rows of `attacks` merge by their `input` (`tap`, `hold`, `multitap`): a row names only what differs, a row of an input the base lacks is added;
- any other list of objects merges element by element, the n-th over the n-th (the rig's `clips` in their places: `{}` for a clip that stays as it is), elements past the base's end are added; a list of numbers or names replaces the base's;
- `description` is the file's own, never the base's.

```json
{
  "extends": "Handgun",
  "item": "PolicePistol",
  "attacks": [{"input": "tap", "power": 115, "spread_q12": 40}],
  "reload_on_raise": false
}
```

A weapon built this way names its own `item` (the base's would be the base's item). A chain is followed (a thing that extends one that extends another), also to a file of the mod that comes later. A thing that does not exist, or a chain that comes back to itself, leaves the file out with a line in the log that says why (`"extends": there is no weapon silenthill:Handgn`, `"extends" goes round in a circle: mymod:A -> mymod:B -> mymod:A`). `extends` makes a new thing: in a file that changes a thing of the game (a file of the same name) it is ignored with a warning. Without `extends` a file is read as before.

## Characters

A folder per character: `chara/<Name>/character.json` (`Harry`, `Cheryl`, `Groaner`, `AirScreamer`, ...). A mod's file patches the character with only the keys it holds; a folder with a name the base does not have is a new character, `<mod>:<Name>`.

- **Files**: `model` (`"models/CHARA/DOG.glb"`, a path from `convert/`), `animations` (`"anim/ANIM/DOG.anim.json"`), `textures` (a list of PNGs).
- **Look**: `blend_mode` (`average`, `additive`, `subtractive`), `shadow`, `camera_anchor`, `camera_offset_y`.
- **Sounds**: `{"sounds": {"death": "groaner_damage"}}` — names of the sound registry; footsteps by surface: `{"footsteps": {"grass": "footstep_concrete"}}`.
- **The rest**: `params`, `anims`, `controls`, `spawn`, `harry_reactions`, and the type properties below.
- **Lua**: `behavior.lua` (the behaviour), `actions.lua` (action hooks: `on_footstep`, `on_damage`, `on_death`, `on_attack`, `on_sound`), `fallback_ai.lua`. A mod's files are layers over the game's ([scripting.md](scripting.md#script-layers)).

A patch of looks only (`model`, `textures`, `shadow`, `blend_mode`, `description`) changes no rule and needs no `"gameplay": true`. Any other key does.

### Another model for a character of the game

```json
{ "model": "models/my_mod/HERO.glb" }
```

as `mods/<mod>/chara/Harry/character.json` points the character at another glb. It is drawn from that file as long as a manifest `<FILE>.model.json` lies beside the glb and names, in `source.path`, the same skeleton file the character has (`CHARA/HERO.ILM`; a manifest that `"extends"` another may take it from there, [assets.md](assets.md#a-model-of-the-import-on-another-skeleton)): the engine still reads the parts and bones from it. The file is looked up in all active mods, so models can live in one library mod and the patches in mods that depend on it. Making such a glb from your own model: [rig-transfer.md](rig-transfer.md); the rules a model must follow: [assets.md](assets.md#character-models).

### Type properties

The engine does not branch on a particular character: everything that depends on the type is a key of `character.json`. A mod's character sets only what differs from the defaults; `null` restores a default.

| Key | Default | Meaning |
| --- | --- | --- |
| `blood` | `"Default"` | the blood of a hit: a name of `effects/blood.json`; `"None"` for none |
| `blood_at_zero_health` | `false` | blood still comes at exactly 0 health (Harry) |
| `blood_strength` | — | blood strength instead of the weapon row's |
| `blood_follows_body` | `true` | the splatter follows the body |
| `blood_depth_bias` | `32` | depth offset of the splatter |
| `impact_sound` | — | the sound of a melee hit instead of the weapon's |
| `is_player` | `false` | the player's character |
| `enemy` | `false` | an ordinary enemy: aim assistance targets it |
| `is_boss` | `false` | while alive it is a boss fight and quick saving is refused |
| `single_clip_table` | `false` | every clip table number gives the first table |
| `state_layout` | the behaviour's folder | whose `state.json` lays out the behaviour's variables |
| `pool` | whether `spawn` exists | the character pool loads the type on demand, so it can be spawned on any map |
| `pool_files` | — | disc files the pool loads instead of the file table's row: `{"model", "texture", "anim"}` |
| `preview` | — | the view in the spawn menu's preview: `{"rotate": [x, y, z], "zoom": 1, "lift": 0}` |
| `acid_attack` | `0` | the attack by which Harry receives this type's acid |
| `portrait` | — | the picture this type shows as the player's portrait on the inventory screen (`"convert/textures/ITEM/HEROPIC2.png"` for Harry), so it can be swapped. A portrait is stored as Harry's: 104 × 152 (or a multiple), half as wide as it is seen, since the inventory draws a texel two units wide; it shows columns 16–100 and rows 0–134 of it, and the menus show it the same way |
| `as_player` | — | how the player wears this type (`sh.player.set_character`): `{"model": "models/<mod>/<NAME>.glb", "portrait": "<file in the mod>", "animations": {...}}`; the model is bound to the player's skeleton ([assets.md](assets.md#a-model-of-the-import-on-another-skeleton)); `animations` is optional ([own animations](#own-animations-of-a-worn-character)) |


## Co-op characters

A mod adds a character players can pick in the multiplayer lobby the way the game adds its own (Cybil, Dahlia, Kaufmann, Lisa, the doctor): a character type with an `as_player` model and an entry in `characters` of `config/coop.json` ([docs/coop/rules.md](../coop/rules.md#5-characters-of-a-mod)). Nothing else is needed, and the engine treats the mod's character like the game's. A minimal mod with the import's bloodied Lisa as a player, `mods/nurse_player/`:

`mod.json`:

```json
{ "id": "nurse_player", "name": "Nurse in multiplayer", "version": "1.0.0" }
```

`chara/Nurse/character.json`, the new type `nurse_player:Nurse` (only what multiplayer needs: it is never spawned as a monster or an actor):

```json
{
  "description": "The bloodied nurse, only as a multiplayer player.",
  "as_player": { "model": "models/nurse_player/NURSE.glb" }
}
```

`convert/models/nurse_player/NURSE.model.json`, the import's model on the player's skeleton ([assets.md](assets.md#a-model-of-the-import-on-another-skeleton)); a glb of the mod's own, bound to Harry's bones, works the same way:

```json
{
  "format": "sh-model/1",
  "source": { "path": "CHARA/HERO.ILM", "kind": "ilm" },
  "derive": {
    "from": "CHARA/BLISA.glb",
    "proportions": "model",
    "rigid_bones": [18, 19, 20],
    "parts": { "06LHAND": ["06LHAND", "06LHAND2"], "10RHAND": ["10RHAND", "10RHAND2", "10RHAND3", "10RHAND4"] }
  }
}
```

`config/coop.json`, a patch that holds only the new entry (`characters` merges by `id`: it is appended to the game's list, `"$after": "Lisa"` places it elsewhere):

```json
{
  "characters": [
    { "id": "nurse_player:Nurse", "chara": "nurse_player:Nurse", "label": "nurse_player.character.nurse", "map_hue": 330 }
  ]
}
```

`text/en/nurse_player.json` (and the other languages the mod speaks):

```json
{ "format": "sh-text", "version": 1, "lang": "en", "strings": { "nurse_player.character.nurse": "Bloodied nurse" } }
```

- `id` is what the lobby, the network and the host's save keep: write it with the mod's namespace so it never meets another mod's. `chara` names the type in full. `as_player` may also name a `portrait` for the inventory screen ([type properties](#type-properties)); without one, the game draws the character's head and shoulders from the model he wears in his place (in a multiplayer game, once a run, kept in memory only; a character with a portrait of his own, Harry included, shows that one). `map_hue` turns the colour of the player's arrow and name (0: Harry's blue), `unique: true` lets only one player pick it.
- The character moves with Harry's animations: the derive manifest keeps its own bone lengths (`"proportions": "model"`) and the game's clips turn them. Some of Harry's clips can be replaced by the character's own ([own animations](#own-animations-of-a-worn-character)); Harry's controls, sounds and hit boxes stay.
- **A model of the mod's own** is a glb with a skin whose joints are named `bone00` … `bone17` (or carry `"extras": {"bone": N}`), the player's 18 bones in his hierarchy, and `"asset": {"extras": {"proportions": "model"}}`, so the joints' places in the file are the character's own bone lengths. Each vertex is taken into its joint's frame by the joint's inverse bind matrix, and the game turns that frame as Harry's clips turn the bone: the arms run along +z from the shoulder, the legs down along -y, the face and the right toes look along +z, the hips and the left leg are turned half a circle (the left toes look along -z). Each mesh node names the player's part it is with `"extras": {"part_index": N}` (0 the chest, 1 the head, 2 the neck, 3–8 the arms, 9–10 the hips, 11–16 the legs and feet, 17–18 the left hand, 19–22 the right hand's grips); the game shows a part when Harry shows his.
- The file changes no rule of the game alone, so such a mod needs no `"gameplay": true`; with `"requires_restart": false` in its `mod.json` it is switched on and off without a restart, and a joiner who downloads it from the host plays with it at once. In a session every joiner plays with the host's mods (he downloads them, [docs/coop/architecture.md](../coop/architecture.md)); a game that still cannot read the character's model (an import without the file `from` names) draws Harry in its place.
- An entry of the game can be patched the same way (`{"characters": [{"id": "Lisa", "map_hue": 90}]}`) or taken out (`{"id": "Lisa", "$remove": true}`).

### Own animations of a worn character

A character the player wears (a multiplayer character, `sh.player.set_character`) may bring clips of its own for some of Harry's base clips: a walk, a run, the way it stands. `as_player.animations` names a file of keyframes and which of Harry's clips it replaces:

```json
{
  "as_player": {
    "model": "models/nurse_player/NURSE.glb",
    "animations": {
      "file": "anim/nurse_player/NURSE.anim.json",
      "clips": { "walk_forward": [0, 22], "run_forward": [23, 41], "still": [42, 42], "transition_to_still": [42, 42] }
    }
  }
}
```

- `file` is a path below `convert/` (the mod's `convert/anim/nurse_player/NURSE.anim.json`), an `sh-anim/1` file of the engine's own format, the format of the import's `convert/anim/ANIM/*.anim.json` (`"kind": "anm"`), in the layout of Harry's base file `ANIM/HB_BASE.ANM`: the same bones, tracks and scale (18 bones, 17 rotation and 1 translation tracks, `scale_log2` 2). A file in another layout is refused with a line in the log, and Harry's clips play.
- `clips` maps a name of Harry's base clips (the `anim` names of `gamedata/chara/Harry/base_clips.json`, the first 56 rows: `still`, `transition_to_still`, `walk_forward`, `run_forward`, `walk_backward`, `sidestep_left`, `turn_left`, `quick_turn_right`, `idle`, `fall_forward`, `kick`, ...) to the first and last keyframe of the file that play in its place. Harry's keyframes of that clip are spread evenly over them, so the clip may be shorter or longer than Harry's; its speed, its loop and what follows it stay Harry's. A name that is not one of those clips, or a range past the file's end, is skipped with a line in the log; every clip not named is Harry's.
- Some of Harry's clips share a keyframe (the standing pose `still` is the first keyframe of `walk_forward`); there the shorter clip's own keyframe wins. Harry stands in `transition_to_still` when he stops and goes on to `idle` while he waits (`still` between clips), so a standing pose of its own names all three.
- Weapon clips (aiming, shooting, reloading: the rig of `weapons/<Name>.json`) and the clips a map or a scene plays are Harry's and cannot be replaced this way.
- The partners see the clips without the mod's file: each game sends the others the pose its player stands in, not the clip. The file is the mod's own work, never a copy of the game's.
- `"animations": null` in a patch takes a character's clips away.

## Maps

Every map is data in `gamedata/maps/<map>/`: `overlay.json`, `tables.json`, `handlers.json`, `rooms.json`, `map_vars.json`, `events.lua`, `hooks.lua`, `world_objects.json` and `.lua`, `charas.json`, `particles.json`, `footsteps.json`, `spawn_overrides.json`, plus what the import writes from the disc (`map.json`, `events.json`, `points.json`, the geometry). A mod changes any of these with a patch or a Lua layer. Each file states its fields in its `description`.

- **Conditional spawns** without Lua, `maps/<map>/spawn_overrides.json`:

  ```json
  {
    "spawn_overrides": [
      { "when": { "difficulty": "easy" },
        "set": [ { "chara": "GreyChild", "slot": 10, "flags": ["none"] } ] }
    ]
  }
  ```

  `when` also takes `{"flags_set": [...], "flags_clear": [...]}` and `{"difficulty_min": "normal"}`; whole spawn tables by condition are `spawn_variants`. Event-driven spawns are `sh.entity.spawn` in a script.
- **World objects**, `maps/<map>/world_objects.json`: a patch adds, removes or moves models and changes their cells and flag conditions; motion is `world_objects.lua`. Keep the names of objects the map's variables refer to and their `"script": true`. An object can be drawn from a mod's own model: `"item_model": {"file": "<mod>/<name>.glb", "scale": 1.0}` names a glb below the mod's `convert/models/` ([assets.md](assets.md#world-objects-from-a-mods-model)); while the file is missing the object is simply not drawn. Or from a model of another map: `"map_model": {"map": "map3_s00", "model": "TRUNK_HI"}` ([assets.md](assets.md#world-objects-from-another-maps-models)). `"collision": [{"offset": [x, y, z], "radius": r, "height": h}]` (metres, from the object's position) makes an object solid for characters while it is drawn.
- **Map events** call the function of `events.lua` named by the `name` of the slot in `handlers.json` (`MapEvent_CafeCutscene`, ...). A mod wraps one with `extend` or adds a new one ([scripting.md](scripting.md#script-layers)); it can also cancel one through the event `map.event` ([events.md](events.md)).
- **Events of a mod's own**, `maps/<map>/mod_events.json` (merged by `id`, `"gameplay": true`). The game's event list of a map has a fixed length, so a mod does not re-point one of the game's events (that would take it from the game's story): it declares its own, which the map load puts after the map's events. They trigger like the game's — the same gates, shapes and activations — and are listed by name in the editor's overlay ([editor.md](editor.md)):

  ```json
  {
    "events": [
      { "id": "mymod:gate_cut", "point": 14, "shape": "facing_segment", "trigger": "item",
        "item": "mymod:BoltCutters", "required_flag": "mymod:my_story", "forbidden_flag": "mymod:gate_open",
        "once": true, "handler": "MyModGateCut" }
    ]
  }
  ```

  | Key | What it is |
  | --- | --- |
  | `id` | the event's name, `<mod id>:<name>` (`event_<n>` names the map's own events) |
  | `point` | a point of the map (`map.json` `points`): the event takes its place and its shape bytes |
  | `x`, `z` | instead of `point`, a point of its own (metres), with the shape bytes as a point has them: `half_x_q2`, `half_z_q2` (1/4 m, each side) for `box`; `heading_q8` (256 a turn, 0 faces +Z), `half_width_q4` (1/16 m) for `facing_segment` and `oriented_box` |
  | `shape` | `box` (Harry inside the box), `facing_point` (near the point and facing it), `facing_segment` (his facing crosses the segment through the point), `oriented_box`, `always` (whenever the flags allow; trigger `walk_in`) |
  | `trigger` | `action` (the action button), `item` (the `item` used from the inventory there; anywhere else the inventory says the game's "Can't use it here"), `walk_in` (being inside is enough: shut it with `forbidden_flag`, or it starts again on every free frame) |
  | `item` | the item an `item` event waits for (an item of the game or of a mod) |
  | `required_flag`, `forbidden_flag` | the event works only while the first is set and the second is clear (event flags of the game or of a mod; a paper map mark as `forbidden_flag` shuts only a `walk_in` event, as in the game) |
  | `once` | `true`: the event sets its `forbidden_flag` as it starts |
  | `handler` | optional: a function of the map's `events.lua` layers, run every tick of the event as a handler of `handlers.json` (until it calls `sh.state_set(0)`); without one the event runs for one tick and ends |

  Every run sends the event `map.event` with `event` = the id ([events.md](events.md)): a mod's `main.lua` answers an event without a `handler` there, or cancels it. An item used up on an event (`used_up_on_event` of the item) leaves the inventory as the game's keys do; a script gives it back when it is to stay. The event keeps no state of its own: what it changes lives in flags, saved by name. A broken file is logged (`[MAPDATA] ...mod_events.json: line …`) and the map gets none of its events.
- **Camera zones of a mod's own**, `maps/<map>/mod_cameras.json`: zones added to the map's, or standing in for one of them, by story and flags ([below](#camera-zones-of-a-mod)).
- **Blood pools on the ground**, `maps/<map>/blood_pools.json`: the game's blood pool laid where the data says, for good ([below](#blood-pools-on-the-ground)).
- **Rooms of a mod's own**, `maps/<map>/rooms.json`: `"areas": [{"name": "my_hall", "room": 37, "min_x": 90, "max_x": 110, "min_z": -281, "max_z": -270}]` (metres; min inclusive, max exclusive) gives a rectangle of the map a room number (1..255) before the map's own zones and grid are asked: a room a mod builds in an empty part of the map is then the room it is made of, with what the game ties to that room (the snow and rain of `particles.json` it hides, its sounds). Where the weather is to differ from the room's, a weather zone says so ([below](#weather-zones)): the zone decides the weather, the room number the rest.
- **Floors and walls of a mod's own**, `maps/<map>/mod_collision.json` (merged by `id`, `"gameplay": true`): collision for rooms a mod builds where the map's area has none, such as a house or a yard made of its own world objects (`item_model`) in an empty part of the map. `{"solids": [{"id": "mymod:hall", "floor": [x0, z0, x1, z1], "y": 0.0, "ground": 8}, {"id": "mymod:hall_walls", "wall": [[x, z], [x, z], ...], "top": -2.5}]}`, metres in the game's axes: a floor is a flat rectangle at height `y` (y grows downwards) with the footstep material `ground` (`material` of `world/surfaces.json`, 0 by default; on a floor of material 0 the player keeps the height he had, as on the game's own, so a floor that is to lift him, a ramp above all, names a material from 1 to 11), and may give the room's ceiling over it, `"ceiling": -2.95` (above `y`), which the third-person camera's eye stays under, since rays meet walls only; with `"slope": [sx, sz]` (the height it gains per metre along x and along z, each within 4; y grows downwards, so a ramp that rises towards +x has a negative `sx`) the floor is a ramp, `y` being its height at the corner `(x0, z0)`, the way the game's own stairs are sloped floors, and unlike a flat floor, which covers every 1 m square it touches, a ramp gives ground only inside its rectangle; a floor of any outline is `"outline": [[x, y, z], ...]` in place of `floor`, `y` and `slope`: 3 to 32 corners in order round it (either way), each with its own height, so a floor may be a triangle, an L, a ramp turned any way or a warped patch (it is cut into triangles, each a sloped floor that gives ground only inside itself; `floor` is then worked out from the corners), and `"edges": ["step", "drop", "closed", ...]`, one word per corner for the edge from that corner to the next, says what the edge is to a walker: `step` (the default) adds nothing, `drop` adds a wall as high as the edge itself, so that he walks off it and falls but is not lifted onto it from below, `closed` adds a wall 2.5 m above it that nobody passes either way ([map-editor.md](map-editor.md#collision) has the rules of steps and falls); a wall is a line of up to 64 points that blocks from both sides up to `top` (2.5 m up by default), for walking and for every ray (the third-person camera, a shot, a monster's sight). `{"id": "mymod:tree_1", "glow": [x, y, z], "kind": 0}` is no collision: it gives the cell the leaves the game's cells give their trees, the crown of sprites a TREE02 trunk has in the game's yards (`kind` 0; 1 is a bush), drawn round that point (y up to the crown's middle, about -1.5 m over a trunk) as the area's own. They are built into cells like the area's own, one per 40 m map cell they reach (a cell holds any number of walls and floors and none is left out or cut; each is listed in the 1 m squares it reaches, so a step or a ray looks only at what is near and thousands of pieces in one 40 m square cost no more than a few. Two numbers of a cell do have an end: a height is kept within 128 m above or below the map's zero and a slope within 8 m of height a metre; one beyond is held at that and named in the log and in the map editor's status bar), which movement, the ground under characters and rays walk like the map's cells; where the area has a cell the ground is still the area's. They are there in every story: put them where only the mod's own story goes. The log counts them on the map's load (`[MAPDATA] mod added collision: ...`) and names what did not fit a cell.
- **Hidden pieces of the game's map**, `maps/<map>/hidden_pieces.json` (merged by `id`, `"gameplay": true`): `{"pieces": [{"id": "mymod:lawn", "piece": "THR0001/GRASS2_N#0"}]}` takes a model the area's file places in a cell out of the picture on this map, so a model of the mod's own can stand in its place. `piece` is `<CELL>/<MODEL>#<n>`: the n-th placement of that model in that cell, counted from 0 in the file's order — the name the map editor shows for a piece of the game ([map-editor.md](map-editor.md#changing-a-piece-of-the-game-a-lawn-a-fence-a-wall)). Only the drawing goes: the cell's collision stays, and so do the leaves a cell draws round a tree. A name that matches nothing is ignored.
- **Lights**, `maps/<map>/lights.json` (rendering only, no `"gameplay"` needed): point and spot lights for the modern lighting, patched light by light (`name`). Positions are metres in the game's axes (y grows downwards), colour is linear 0..1:

  ```json
  {
    "lights": [
      { "name": "BasementLamp", "extra": true, "position": [140.5, -2.8, -20.6],
        "color": [1.0, 0.85, 0.6], "intensity": 0.8, "range": 4.0,
        "when": "flag:M3S01_GeneratorOn" }
    ]
  }
  ```

  `when` switches a light with the story: one condition or a list that must all hold, `"flag:<name>"` (the event flag is set) or `"!flag:<name>"` (it is clear), and a condition may join alternatives with `|` (`"!flag:M2S00_DarknessFell|flag:M1S06_WokeUpAfterBoss"`: the first is clear or the second is set); it is checked every frame, so a light goes on or off the moment a script sets the flag (the older `flags_set` / `flags_clear` lists still work, and the sun takes `when` too; whatever its `when`, the sun and the sky are out while the game's environment is a dark one, the darkness in which the game lets the flashlight be used: the streets at night, the school at night, the dark buildings). `"extra": true` marks a lamp placed by hand where the room shows a lit fixture: it shines only with the Extra Lights setting (`extra_lights`), on every renderer; other lights follow the map lights settings (`map_lights`, `rt_lights`). Other keys: `type` (`point` or `spot` with `direction` and `cone`), `radius`, `casts_shadows`, `gi`, `bone` / `while_effect` / `flicker` ([RENDER.md](../RENDER.md), 2.2b and 7.16). `"shadow_map": true` gives a light its shadows also without ray tracing: while the flashlight is off, the first such light takes the flashlight's shadow map (the `shadows` setting), looking from a light on Harry's bone through his body, so his shadow falls away from the flame (the match of the opening alley; RENDER.md 7.9).
- **Fire light**, `effects/fire_lights.json`: how much light each fire effect gives (colour, intensity at `full`, range, `flicker`, `lift`, and `cluster` / `lights`: flames farther apart than `cluster` metres are lights of their own, at most `lights` of them); the light follows the effect's own flames, so a mod's fire made with the same effects lights the scene by itself. A gun of a story character without a weapon file takes `muzzle_light` from its entry in `effects/combat_effects.json` "guns".
- **Map variables** that the map's scripts read with `sh.map.get` and `sh.map.set` are declared in `maps/<map>/map_vars.json` (shared ones in `config/map_vars.json`). Most live only while the game runs. A `storage` variable of a number type (`s8` `u8` `s16` `u16` `s32` `u32`) with `"saved": true` is part of the save: `{"vars": {"zone_state": {"storage": "mymod:zone_state", "type": "u8", "count": 4, "saved": true, "default": 0}}}`. The save keeps it by its `storage` key with the value of every element; a new game sets every element to `default` (0 when absent); a save that names a variable no data declares any more loads without it (one line in the log). The key is global, so the value stays when the player leaves the map and comes back, while `sh.map.get`/`sh.map.set` reach it only where it is declared (two maps that declare the same key share the value). Name the key as flags are named: the base game's keys are `<map>/<name>` (`map2_s00/eclipse_darkness`), a mod's start with its id and a colon. `saved` on a `symbol` or `object` variable, on a `layout` or with a `count` over 4096 is refused with a `[SCRIPT]` line in the log, and the variable stays an unsaved one. In a multiplayer game a saved variable is shared: the host's value is the truth, a joiner's `sh.map.set` goes to the host and comes back to everyone, a joiner or a late joiner takes all the host's values ([docs/coop/rules.md](../coop/rules.md#4-arrows-on-the-map-joining-late-the-hosts-save-shared-play)). The base game saves none of its variables.

A mod that changes map data declares `"gameplay": true`.

### Camera zones of a mod

The camera of the game runs on the map's camera zones (`cameras` of `map.json`, or `cameras.json`): a zone engages while the character stands in its `switch_area`, and the camera travels inside its `road_area`. A patch of that list changes the camera for every story played on the map. `maps/<map>/mod_cameras.json` (merged by `id`, `"gameplay": true`) gives a map zones that belong to one story or one moment of it: each entry is on only while its condition holds, and the condition is checked on every camera update, so a flag a script sets switches a zone at once, without a map reload. Without such a file, or while no entry is on, the camera is the map's own.

```json
{
  "cameras": [
    { "id": "mymod:yard", "kind": "fixed", "story": "mymod:main",
      "switch_area": [-61.6, -55.0, 9.4, 14.7],
      "position": [-56.6, -4.4, 14.0], "look_at": [-61.0, -0.7, 13.9], "follow": 0.75,
      "projection": 288, "cut": true },
    { "id": "mymod:hall_low", "kind": "zone", "replaces": 5, "required_flags": ["mymod:lights_out"],
      "road_max_y": -1.5, "road_min_y": -2.5 },
    { "id": "mymod:no_rail", "kind": "off", "replaces": 7, "story": "mymod:main" }
  ]
}
```

| Key | What it is |
| --- | --- |
| `id` | the zone's name, `<mod id>:<name>`; scripts and the editor's overlay name it so |
| `kind` | `zone`: a record as the map's own, with the keys of a `cameras.json` record (`switch_area`, `road_area`, `flags`, `area_size`, `road_type`, `move_y`, `camera_move`, `road_max_y`, `road_min_y`, `watch_offset_y`, `lens_flare`, `fix_angle_x`, `fix_angle_y`; metres, the `_q4` twins work too). `fixed`: the camera stands at `position` and turns to the character. `off`: the map's zone named by `replaces` does not engage |
| `replaces` | the index of one of the map's own zones: while the entry is on it stands in that zone's place, and the keys it does not name are that zone's (a `zone` entry may change only `camera_move`, or only the heights). Without it the entry is one more zone, and needs a `switch_area`. When several entries that are on replace one zone, the last in load order wins |
| `story` | the entry is on only in that story: a story's id (`mymod:main`, [mod-json.md](mod-json.md#stories)), or `silenthill:main` for the game's own. Without it, in every story |
| `required_flags`, `forbidden_flags` | a flag name or a list: every required flag set and every forbidden one clear (flags of the game or of a mod, written in full) |
| `enabled` | `false`: off until a script calls `sh.camera.zone_enable` (default `true`) |
| `switch_area` | `[min x, max x, min z, max z]` in metres: where the character stands for the zone to engage |
| `road_type` | which zone wins where several engage: `2` (an event zone) goes before the roads (`0`) as soon as the character is inside its box. A `fixed` camera of its own is an event zone unless the entry says otherwise; a `zone` is a road |
| `flags` | the zone's flag byte as in `cameras.json` (2 and 4 cut the camera in and out, 32 and 64 ask for no enemy or an enemy near, ...) |
| `position` | `fixed`: where the camera stands, `[x, y, z]` in metres (y grows downwards: 4 m above the ground is `-4`). Check in the editor (F2) that it is inside the room and nothing stands in its view |
| `look_at`, `follow` | `fixed`: without them the camera aims at the character. With `look_at` (`[x, y, z]`) it aims at the point `follow` of the way from `look_at` to the character (0 the point itself, 1 the character, default 0.5), so the thing at `look_at` stays in the picture while the camera turns with the character; the character is kept inside the screen in any case |
| `watch_offset_y` | the height of the point of the character the camera aims at, from the feet (default −1 m for a `fixed` camera) |
| `projection` | `fixed`: the projection distance in the zone (the game's is 224; larger zooms in), reached and left in steps |
| `cut` | `fixed`: `true` cuts to the camera and back (the zone's flags 2 and 4), for a place where a glide would pass through a wall. Without it the camera travels there and back with the follow camera's own motion, as between two zones of the game |

A `fixed` camera is a zone like the others: the game's zone selection picks it, the view button's self view works in it, and a cutscene or a script that takes the camera (`sh.camera.position`, `sh.camera_pos`) has it until `sh.camera.auto_return`. Scripts switch the zones of the file and add zones of their own for as long as the map runs — `sh.camera.zone_enable`, `sh.camera.zone_add`, `sh.camera.zone_remove`, `sh.camera.zones` ([scripting.md](scripting.md#the-camera-in-play)). The editor's *Camera zones* overlay draws them with a `[mod]` tag (`[script]` for a script's), orange while on, grey while off, with a cross where a fixed camera stands. The map editor draws and tunes these zones in place, with presets and a preview through the game's camera ([map-editor.md](map-editor.md#cameras)). A broken file is logged (`[MAPDATA] ...mod_cameras.json: line …`) and the map gets none of its zones; an entry whose `replaces` names a zone the map does not have is logged and left out.

### Weather zones

`maps/<map>/weather_zones.json` (merged by `id`) says where the snow and the rain of the map are seen, flake by flake, over what its rooms say (`particles.json` hides them in the rooms of `hidden_rooms`): a house a mod builds in the street keeps the snow out, a yard it builds inside an interior room has it, and through a window the snow outside is still seen.

```json
{
  "zones": [
    { "id": "mymod:house", "kind": "none", "area": [92.0, -276.0, 107.6, -269.3], "height": [-3.5, 0.5],
      "openings": [[[97.0, -269.3], [98.6, -269.3]]] },
    { "id": "mymod:yard", "kind": "snow", "area": [15.5, -287.6, 35.5, -253.7], "disabled_when": "mymod:roof_mended" }
  ]
}
```

| Key | Meaning |
|---|---|
| `id` | the zone's name, `<mod id>:<name>` |
| `area` | `[x0, z0, x1, z1]`, metres, the low corner first; a zone is a box on the ground |
| `height` | `[top, bottom]` in metres (y grows downwards, so the top is the smaller number); without it the zone has every height |
| `kind` | `none` (the default): no snow and no rain inside. `snow`, `rain`, `weather` (both): that weather falls inside whatever the room hides, and no other. A zone makes no weather of its own: it shows or hides the map's (`particles.json`), so `rain` does something only on a map that has rain |
| `enabled` | `false` lists the zone as off until a script or a flag switches it on (default `true`). A zone that is off decides nothing |
| `enabled_when`, `disabled_when` | an event flag's full name or a list of names: the zone is on only while every flag of the first is set and every flag of the second is clear, so it follows the story with no script |
| `openings` | lines `[[x, z], [x, z]]` on the zone's walls: a window, an open door. From inside a `none` zone the weather outside is drawn only where the line of sight to it passes over an opening; without openings none is seen from inside |

Where zones overlap, the last listed one a place is in speaks for it (a house inside a yard is listed after the yard). Where no zone is, the map's rooms decide as they always did, and a map without the file is untouched.

A zone's state while the game runs is event flags, so a save keeps it and a multiplayer game shares it like every other flag. Each zone of a mod declares its own by being listed, no `flags.json` line needed: `<mod>:weather_<name>_off` (set: a zone listed as on is off), `<mod>:weather_<name>_on` (set: a zone listed with `"enabled": false` is on) and `<mod>:weather_<name>_none`, `_snow`, `_rain`, `_weather` (set: the zone has that kind instead of its file's; the first set in that order counts). Scripts write them through `sh.weather.zone_set_enabled(name, on)` and `sh.weather.zone_set_kind(name, kind)` and read the zones with `sh.weather.zone(name)`, `sh.weather.zone_enabled(name)`, `sh.weather.zones()` and `sh.weather.zone_at(x, y, z)` ([lua-api.md](lua-api.md#shweather)); `sh.flag.set("mymod:weather_yard_off", true)` or the console's `flag set mymod:weather_yard_off` does the same as the call. The game sends no event when the player walks into a zone: a script that needs one asks `sh.weather.zone_at` with his position on `game.tick`. The map editor draws zones and their openings by clicks ([map-editor.md](map-editor.md#room-areas-and-weather-zones)).

### Blood pools on the ground

`maps/<map>/blood_pools.json` (merged by `id`, `"gameplay": true`) lays the game's own blood pool — the one a wounded monster leaves — on the ground of a map: a trail to follow, the place of something that happened before the player came. A pool of the file is the wound pool fully spread: the same picture and outline, the same blending, so it looks as a monster's pool looks at that place (dark in the dark, red where the flashlight or the day reaches it, under the fog as the ground is). Each of its points takes the height of the ground drawn under it, so it follows a slope or uneven grass and neither floats nor sinks. The pools are not effect slots: a map may have as many as it needs, they cost nothing in fights, and they are there on every visit and after a load because they are data.

```json
{
  "pools": [
    { "id": "mymod:trail_01", "x": -59.81, "z": 12.96, "radius": 0.42, "rotation": 25, "shape": 0,
      "story": "mymod:main" },
    { "id": "mymod:trail_02", "x": -58.27, "z": 11.86, "radius": 0.16, "forbidden_flags": ["mymod:rain_came"] }
  ]
}
```

| Key | What it is |
| --- | --- |
| `id` | the pool's name, `<mod id>:<name>` |
| `x`, `z` | its middle, metres; the height is the ground's |
| `radius` | half of the pool's side, 0.02 to 4 m (a monster's wound pool is about 0.28) |
| `rotation` | degrees about the vertical (default 0): turn neighbours differently so a row does not repeat |
| `shape` | 0 to 3, one of the pool's four outlines (default 0) |
| `blood` | a kind of `effects/blood.json` (`Groaner`, `Harry`, ...): the pool's colour, with the player's blood colour option, as that creature's blood has it. Default: the common blood |
| `story`, `required_flags`, `forbidden_flags` | when the pool is there, as for a [camera zone](#camera-zones-of-a-mod); checked every frame |

A pool lies on ground the map has under it: where a point is past a ledge or on a step more than 0.3 m from the middle's height, that point stays level with the middle. Rendering only: a pool changes nothing in the game's state.

### Harry's drawn map

With the option `drawn_map` (a `GAMEPLAY CHANGE` of `config.cfg`, off by default; *Options > Gameplay > Harry Draws the Map*) Harry draws a map himself where the game gives him none: the map button and MAP in the inventory show his drawing on a sheet of paper instead of the message "I don't have the map for this place". With the option off, nothing of it runs and the game is the original.

A map takes part when it has `maps/<map>/drawn_map.json` with `"enabled": true`; the base data turns it on for Nowhere (`map7_s00`, `map7_s01`, `map7_s02`) and the amusement park (`map6_s04`). A mod gives its own map a drawn map with the same file, or patches the game's. Nothing in the engine knows a particular map: the drawing comes from the map's collision, the doors from its events.

How it is drawn:

- The walls come from the map's collision: an edge with a floor on one side only. An edge lower than `rooms.furniture_height` above the ground beyond it is furniture (a bench, a counter); a border between floors at least `rooms.drop_height` apart that rises only a little over the higher floor is that floor's broken edge; any other edge is a wall to the ceiling. The floor is cut into rooms where the walls divide it (a raster of `rooms.grid` metres). Pillars are small circles.
- A room has a straight outline. The rooms of the game are boxes; what makes their collision crooked is what stands in them. So the outline is squared off: a step of it no deeper than `rooms.notch` metres (a locker along a wall, a pilaster, a bulge of the wall, a pit by the wall) is taken into the room, and each straight run of the outline lies on the line of the collision's wall there. The outline is drawn in the firm pencil of walls. Everything inside it is drawn light and thin (`style.furniture`): furniture, lockers and shelves as tall as a wall, the faces of a pilaster, a niche of the wall the outline closed, a partition the map's file calls furniture (a line from wall to wall). The rim of a hole in the floor is a drop (a zigzag line hatched on the side of the drop, `style.edge_*`), and so is the outline itself where the room ends in a drop and goes on past it (a bridge over a pit, its walls given by `walls` of the map's file); a floor that just stops short of its walls ends in a plain wall. A map of open ground, whose walls run any way, sets `"straight": false`: its walls are drawn as the collision has them.
- Harry sees the room he is in, whatever stands in the way: a room no longer than `reveal.whole_room` metres either way is drawn whole as soon as he steps in, walls, doors and all; of a longer one (a park) what lies within `reveal.radius` metres. What he has seen stays drawn. Only play counts: a scene that puts Harry somewhere for a moment (a lift's ride, a helper room of a cutscene) draws nothing.
- Each room has its own place on the sheet. A room Harry walks into keeps the place of the room he came from. A room he enters through a door (a jump of more than `doors.teleport` metres across the door's load) is turned and moved so its door meets the door he left by, wall to wall; the doors stand on the straight outlines, so the rooms meet square. The door he left by is the wall he faced; the one he came in by stands where the door's event puts him (a scene behind the door may walk him on across the room before he can move), else at the wall nearest to where he lands; turns within `rooms.turn_snap` degrees of a quarter turn are quarter turns. A room load whose door sound set opens no door (Nowhere's stairs that go on a floor below) is a passage: the new room goes on from where he stood, unturned, and no door is drawn at either end. A load of another map with such a sound set is an open way too (stairs that lead out of the map): no door is drawn where he walks out.
- Rooms that lie far apart in the world, as in Nowhere, may meet door to door over a room already drawn. Such a room is not forced in: it starts an island of its own in the nearest free space by its door (`rooms.island_gap` metres off everything drawn), and its door is paired with the one he came through by a red dashed line: a smooth curve that leaves both doors straight out of their rooms and goes round the rooms between them (through them only where a door has no free way out). A corridor (a room at least `rooms.corridor_length` long and `rooms.corridor_aspect` times as long as wide) behind a corridor's door is set apart the same way, so long corridors are not chained end to end. Rooms that share no floor never show together and may lie over each other; two paired doors on different floors get no line. Places never change once given, and the save keeps them.
- Floors: every room lies on a floor (0 is the ground floor, -1 the one below). The floor is the height of the ground Harry stands on, a storey (`rooms.floor_height` metres) a floor, whatever way he came: a room reaches every floor he stands on in it, and where he walks from one floor to another stairs are drawn (up on the lower floor, down on the upper); a door or a scene that puts him on another floor draws none. A flight of stairs is drawn as one wherever the ground of a room slopes (at least a metre in all, a little every half metre: a table or a ledge is a jump and no flight, and the side of a bed or a chest, where the ground rises once and is level again, is none either): its steps across it (`style.flight_tread` apart) and an arrow along the middle, pointing up, or the way the flight leads when a passage of the room is at one of its ends. Such a room gets no stairs sign. A room the map's file gives `floor` or `floors` keeps them: where he first stands in it he is on the floor he came from (the nearest of them), and a storey up or down from there is the next floor. A room on several floors whose ground is level (a lift: the collision has it once, at one height) is on the floor he comes in from, every time: the map opened in the lift shows that floor. The sheet shows one floor at a time, the one Harry is on first, named in the top left corner (`style.floor_above`, `style.floor_below`) when there is more than one; up and down on the map screen turn to the floor above or below.
- The doors are openings in the outline, a hatched bar along it across the gap: the doors he went through, and the doors the map's events show (events that load a room or another map, and events whose handler is one of `doors.handlers`) once their wall is seen, so a room drawn whole shows all its doors at once. A pit in a room's floor is no room behind a door: a door in the wall by a pit's rim is the door of the room around the pit. A door he went through gets a red arrow across its bar, a head at both ends, as the game's own maps mark one. Where two rooms meet at their doors it is one door: one bar, one arrow. A way through a wall goes through the door the events show there, wherever by it he stood. An event that starts on its own (a scene's move) is no door, and a place a scene or a door puts him at counts once he takes a step there: the room a map starts its scenes from is never drawn.
- A door Harry tried is marked in red pencil: a cross for a jammed door, red hatching over the bar of a locked one. The mark comes from the handler of the event he triggered: `doors.handlers` maps the start of a handler's name to `jammed`, `locked` or `door` (`MapEvent_DoorJammed`, `MapEvent_DoorLocked`, `MapEvent_DoorUnlocked` in the base data); a door marked `door` later (unlocked, or gone through) loses the mark. A door is marked only after he tried it. A message can mark a door too (`messages` of the map's file): reading it at an event near the door marks that door.

`maps/<map>/drawn_map.json` (every key optional; points are `[x, z]` in metres of the world, as the console's `pos` prints them; a room is named by a point inside it; turns are degrees in quarter turns):

| Key | Meaning |
| --- | --- |
| `enabled` | the map has a drawn map (default `false`) |
| `straight` | the rooms have straight outlines (default `true`); `false` for a map of open ground: its walls are drawn as the collision has them, low ones as furniture |
| `sheet` | the name of the sheet (default: the map's name). Maps with the same sheet draw on one paper; only maps built on the same cells may share one |
| `reveal_radius`, `min_scale`, `max_scale` | the map's own sight radius in metres and its scale range in paper pixels a metre |
| `islands` | `[{"name", "offset": [x, z], "turn"}]`: pieces of the sheet laid out by hand. Their rooms are placed within the island, then the island is turned by `turn` and moved by `offset` |
| `rooms` | `[{"at": [x, z], "island", "offset": [x, z], "turn", "floor" \| "floors": [lowest, highest], "label"}]`: the room at `at`. With `island`, `offset` or `turn` it gets that place (turned, then moved; within its island when it names one) the moment it is first drawn, whatever way Harry came; `floor` or `floors` put it on those floors whatever his height says (a room with stairs inside spans two); `label` is a text key written in it |
| `links` | `[{"from": [x, z], "to": [x, z], "draw": "joined" \| "dashed" \| "arrow"}]`: two doors that belong together. `joined` draws nothing more (the rooms meet there, door on door); `dashed` joins them with a dashed curve once both rooms are drawn, when they share a floor; `arrow` draws one long red arrow along that curve instead, a head inside each room, and the two doors get no arrows of their own (for a room set a little apart from its door, where two doors with two arrows would read as two ways) |
| `marks` | `[{"at": [x, z], "mark": "door" \| "jammed" \| "locked"}]`: the mark of the door at that point, whatever Harry did (a door's mark takes no `floor`: the door is found by its point, and a `floor` there is an error); `{"at", "mark": "stairs_up" \| "stairs_down" \| "lift" \| "power", "floor"}` draws that sign on that floor once its room is drawn: stairs (the sign stands for the stairs Harry found nearby), a lift, a bolt of lightning for electric power (a generator) |
| `walls` | `[{"at": [x, z], "line": [[x, z], ...], "doors": [[x, z], ...]}]`: walls the collision lacks (a room whose collision stops at a broken floor's edge), walls of the room at `at` seen as its other walls are, opened by `doors` |
| `hidden_rooms` | `[[x, z], ...]`: rooms never drawn (a helper room of a scene, a block nobody sees): no door places them and Harry standing in one draws nothing; while he stands in one he has no map at all, as where the game gives him none (the base data hides the park's merry-go-round) |
| `hidden_areas` | boxes `[min_x, min_z, max_x, max_z]` or polygons `[[x, z], ...]`: the same for a part of the map, whatever room it is |
| `doors` | doors to draw that no event shows |
| `hide_doors` | doors not to draw (an event that is no door: a lift's call button beside its door). What Harry learns at such an event is marked on the nearest door |
| `messages` | `{"<message key>": "locked" \| "jammed" \| "door"}`: once Harry has read that message of the map, the door of the event that shows it gets the mark (the base data locks Nowhere's lift door by "The elevator doesn't appear to be working") |
| `no_link` | doors that do not place the room behind them: the room starts where Harry stood, unturned |
| `ignore` | boxes `[min_x, min_z, max_x, max_z]` whose collision is not drawn and cuts no rooms |
| `furniture` | boxes `[min_x, min_z, max_x, max_z]` whose collision is furniture whatever its height: a light line that cuts no room. The straight outline takes most such things in by itself; the key is for what it cannot tell (lockers all along a wall, with the room's wall behind them) |
| `pencil` | `[{"at": [x, z], "line": [[x, z], ...]}]`: thin furniture lines of the map's own in the room at `at`, for what the collision does not outline or outlines too roughly (two machines it has as one box; with `ignore`, a table whose edge a chair hides). They cut and block nothing |
| `labels` | `[{"at": [x, z], "text": "<text key>"}]`: words written in the room at that point, in its place |

A layout may be partial: what the file declares wins, every other room is placed by its door as above. The base maps declare all of theirs, so their sheets look the same whatever order Harry explores in.

Making a layout for a map:

1. Turn the option on and play the map until every room is drawn. Walk it: a console `tp` is no way Harry goes, and the sheet it leaves is not the one he draws.
2. `drawn_map_export [file]` writes the sheet as a `drawn_map.json` (by default `drawn_map_<map>.json` beside the executable): an island per piece of the sheet, every room Harry has been in with its island, offset, turn and floors (its `description` gives where it lies in the world and the height of its ground), every door pair with how it is drawn, the stairs he found as `marks`, and the rest of the map's own file as it is (`hidden_rooms` and `hidden_areas` are written even when empty). Beside it go pictures of the sheet, one a floor: `<file without .json>_<floor>.png`, the floor named as on the sheet (`drawn_map_map7_s02_1F.png`).
3. Correct the places: move rooms within their island, move or turn whole islands, put a room on another floor, hide what is never seen. Draw flush (`joined`) what fits door on door, and leave room by a door whose pair is `dashed` so the curve has a way out. `freecam at x y z heading tilt` with `collision on` and `sky_color r g b` give a top-down view of the real rooms to compare with.
4. Put the file in the mod as `maps/<map>/drawn_map.json`. When the map is first played, the layout is checked against the map: a room or a door where there is none, an island no room names, two rooms of one floor over each other, a `joined` pair whose doors do not meet (the line says how far to move the second room) are each one `[DRAWNMAP]` line of the log.

`config/drawn_map.json` holds the rules (`reveal`, `rooms`, `doors`) and the look (`style`: the paper picture `ui/drawn_map/paper.png` and its size, the area of the paper the plan may fill, the scale range, the pencil colours and widths, how much a line wavers and overshoots its corners, the door bars, the dashed links, the floor edges, the stairs and lift signs, the arrows on doors, the sizes of the labels and the floor's name); its `description` explains every key. A mod's copy patches it by keys; a mod's `ui/drawn_map/paper.png` replaces the paper.

The drawing of a sheet is kept in the save by the sheet's name (see [saves](#saves)).

## Credits of a mod

A mod's own end credits are a data file of any name (`menu/credits.json`) that a script rolls with `sh.credits.start(file)` ([scripting.md](scripting.md#a-story-mod-playing-as-another-character)). It is not the game's staff roll (`menu/staff_roll.json`, the console's font on its clock, which mods patch as before) but a veil roll: an outline font drawn at the screen's own resolution, rising without steps, fading in through a soft band at the bottom and out through one at the top, every line swaying and breathing a little on its own phase. Parts of the game's movies can play behind the lines, silent. Only `lines` is required; an unknown key is an error.

| Key | Default | What it is |
|---|---|---|
| `lines` | | The text, top to bottom. A string is a line (UTF-8, drawn as written; `""` is a gap); an object `{"text", "size", "color"}` gives a line its own size in line heights and its own `[r, g, b]` |
| `font` | `font/Oswald-Regular.ttf` | A TrueType or OpenType file of the game data or of a mod |
| `duration` | | Seconds the roll takes. Left out: as long as its backgrounds run, 90 without any. `sh.credits.start(file, {duration = s})` replaces it |
| `end_clear` | 0 | The last line has left the top this many seconds before the roll ends, so the end of the last background is seen without text |
| `line_height` | 0.05 | Height of a size 1 line, as a part of the picture's height |
| `spacing` | 1.6 | From one line's top to the next, in the line's own heights |
| `tracking` | 0.06 | Extra room between letters, in line heights |
| `edge` | 0.24 | Height of the soft band at the top and at the bottom, as a part of the picture's height |
| `color` | `[214, 214, 208]` | The lines' colour |
| `shadow` | 0.6 | The dark edge under the letters that keeps them readable over a picture, 0..1 |
| `drift` | | `sway` (0.006: how far a line drifts sideways, part of the picture's width), `sway_period` (13 s), `breath` (0.18: how much of its brightness a line loses and regains), `breath_period` (8 s) |
| `backdrop` | `true` | Black under the roll; `false` leaves the game's picture behind the lines |
| `veil` | | The fog drifting behind the lines: `color` (`[150, 160, 170]`), `strength` (0.10; 0 is none), `period` (47 s of one drift there and back). It thins over a background |
| `backgrounds` | `[]` | Parts of the game's movies behind the lines, see below |
| `background` | | How the backgrounds are laid out: `shuffle` (`false`), `lead` (0 s of black before the first), `gap` (0 s of black between two), `dim` (0.6: their brightness, 0..1) |

A background is `{"movie": "XA/C1_20670", "from": 49.43, "to": 54.30, "fade_in": 0.9, "fade_out": 0.9}`: a movie of `config/movie_files.json` and the part of it in seconds (the disc's movies run at 15 frames a second); without `from` and `to` it is the whole movie, up to where the game stops it. The part fades in and out through the black inside its own time (1 s each by default), so two parts never cut into each other. The backgrounds play once, one after another: first the ones without `"tail": true`, in the file's order or, with `"shuffle": true`, in a new order every time the roll starts (drawn from the machine's randomness, never from the game's random numbers, so nothing of the game depends on it); then the `tail` ones in the file's order, so the roll always ends on the same pictures. They are read from the disc's movie itself, picture by picture and without its sound (a mod's replacement movie file is not used here); the music is whatever the script plays. In a wider picture than the movie's 4:3 its sides run out into the black.

## Flags

A flag is one yes-or-no fact of the story that the save keeps: an item taken, a door opened, a mark drawn on the map. A flag is its name; the engine gives it a save bit at load.

The game declares its flags in `gamedata/flags/<area>.json` with a description each. Their names are readable: `M1S03_ShotgunShells0` (a flag of one map), `MapMark_OldTown_SchoolCircle` (a mark of the paper map), `SeenSaveScreen` (shared by several maps).

A mod declares its own in `flags.json` (or `flags/*.json`):

```json
{
  "format": "sh-flags",
  "version": 1,
  "flags": {
    "door_opened": { "description": "The cellar door of my mod was opened." }
  }
}
```

A short name that is a flag of the base patches its description; any other name is a new flag, `<mod id>:door_opened`. Scripts read and write it by name — `sh.flag.get("door_opened")`, `sh.flag.set("door_opened", true)`, `sh.flag.clear("door_opened")` — and data names it the same way (`"required_flag"`, `"complete_flag"`, `"flags_set"`). An unknown name is a Lua error, `unknown flag`. The bit is stored nowhere: the save writes flags by name.

A mod may declare as many flags as it needs (thousands are fine). The base game's flags keep the bits of the original save layout; every flag of a mod gets an internal number past that layout when the game starts, a different one if the set of mods changes. That number is never written anywhere, so a mod can add, rename or drop flags between versions: what a save keeps is the flag's name. A flag a script sets once (a monster killed, a pickup taken, a beat of a story reached) is the way to make something stay done after a load.


## Game settings

Files of `config/*.json` merge. A mod that changes them declares `"gameplay": true` (except `title_fog.json`).

- `config/gameplay.json`: the player's maximum health, how much each health item heals (`health_items`), how many presses free Harry from a grab.
- `config/difficulties.json`: the difficulty list of the New Game menu. An entry is `{"label": "NIGHTMARE", "base_difficulty": 1}`; `base_difficulty` (−1, 0, 1) is the difficulty the game's mechanics run on, `"default": true` preselects an entry, `"start_map"` starts another map.
- `config/quick_actions.json`, `config/give_kits.json`, `config/pickups.json`, `door_sounds.json`, `game_over_tips.json` and the rest are described by their own `"description"`.

Save points: `menu/save_screen.json` `location_keys` lists the text key of every save point name by its number (0..24 the game's). A mod appends its own with `{"location_keys": {"$append": ["mymod:save.tower"]}}`; they get the numbers after the game's in load order, the save keeps the number, and a script opens the save screen at one with `sh.map_event_set(9, number, 0)`.

`game.json` holds the movies of the intro (`intro_file`, `opening_file`), the map of a new game (`new_game_map`), the map of `--skip-title` (`start_map`) and the list of maps (`maps`, each a `name`; a map's number is its place in the list). A mod's `game.json` is a patch: a new map is appended or placed with `"$after"` / `"$before"`.

## Saves

Mods do not touch saves. They are files in `.savegames/` beside the game, one per slot, and they store the names of things and flags, not numbers.

Since engine 1.3.0 a save (file format 3, game state `"sh-savegame/2"`) lists the set event flags by name only (`"flags"`); `"flag_bits"` holds only set bits of the original layout that have no name. A save made with a mod that is no longer installed loads: the flags nobody declares any more are dropped with a log line (`the save has event flag <name>, which no installed data has; it is dropped`), the rest of the game loads as saved. A game of a mod's story ([mod-json.md](mod-json.md#stories)) also has `"story": "<mod>:<name>"` in its game state and its META; a game of the game's own story has no such key. A save whose story no enabled mod declares any more still loads and keeps the story's name.

A save also records the mods it was made with: the descriptive `META` chunk (format `"sh-save-meta/3"`) lists every active mod with its `id`, `name`, `version` and whether it is a `gameplay` change. A save without this list (an older build's) loads as before, with no note. The save list compares the list with the mods of the run: a save made with a mod that is not installed, switched off or at an older version now gets a red `!` beside its name and a line under the list (`Mods: Cybil: The Other Side (not enabled)`), and loading it asks first (*Load anyway?*). A newer version of the same mod, or a story (`gameplay`) mod active now that the save was made without, gives a grey line only. The log says what differs when such a save loads (`save N was made with other mods: ...`).

A save records the version of the game that made it: `"game_version": "1.3.0"` in `META` (the engine version of the `VERSION` file). A save made by a newer version of the game than the one running is not loaded: what a later version adds to a save an older one would drop or misread. In the save list such a save has a red `!` beside its name and a line under the list (`Version 1.4.0: newer than this game (1.3.0)`), and choosing it answers *This save is from a newer version of the game and cannot be loaded.*; CONTINUE on the title takes the newest save that loads (and is not offered when none does), a quick load and the load of a state dump refuse the same way, and the log names the two versions (`save save_0012.sav was made with version 1.4.0, newer than this game (1.3.0): not loaded`). The older game never rewrites such a file (the conversion of old formats skips it); it can be deleted, and saved over when the player confirms. Versions compare by their numbers (`1.10.0` is after `1.9.0`); whatever follows the numbers (`-beta`, `+build`) is not compared; a `game_version` that is not such a text counts as newer. A save without the key (every save made before it existed) is older than every version and loads; a rewrite of a save - the conversion of an old format - keeps the version the save had and adds none. A file in a save format later than this build reads is listed as *Newer version data* instead of *Damaged data* and left alone.

With the option `drawn_map`, a save also keeps Harry's drawings in the game state's `"drawn_maps"`: per sheet name the wall pieces he has seen, the place of every room on the sheet with its floors, its island and the doors that placed it, the doors with their marks and the way he went through them, and the stairs he found. The key is written only when there is a drawing, so a save made with the option off is the same as before; a save without it loads with no drawing, and a damaged drawing is dropped with a log line while the rest of the save loads.

Saves of older builds (file formats 1 and 2) are converted once when the game starts: each old file is first copied to `.savegames/old_format_backup/`, then written in the current format, with the date it was made, and read back; if the new file does not give the same game state, the old one is put back and the log says so. The log has one `conversion:` line per file. The reader of the old formats and this conversion are deprecated and will be removed in a future version.

