# Playing

The details the [README](../README.md) leaves out: first start, controls, touch controls, settings, renderers, differences from the original, troubleshooting.

## First start

On Windows and Linux:

1. Unpack the package anywhere you can write to.
2. Put your disc image (`.cue` and `.bin`, or a `.zip` of them) beside the executable or into a `data/` folder beside it, or pass its path with `--image`.
3. Start `SilentHillPC-ue.exe` (Windows) or `./SilentHillPC-ue` (Linux).

On macOS:

1. Open the `.dmg` and drag *Silent Hill PC* to *Applications*.
2. Start it. The app is not notarized, so the first start is refused once: open *System Settings > Privacy & Security* and press *Open Anyway* (or, in the Terminal, `xattr -dr com.apple.quarantine "/Applications/Silent Hill PC.app"`).
3. The import window asks for the disc image: press Browse or drop the `.cue` onto it. The game keeps its data, settings and saves in `~/Library/Application Support/Silent Hill PC/` (put mods into `mods/` there).

On Android: install the APK from the Releases page (`universal` fits any device) and start it; the import screen's Browse opens the system file picker. Choose a `.zip` holding the `.cue` and `.bin` (a lone `.bin` works too; a `.cue` cannot name its `.bin` through the picker). The game keeps its data, settings and saves in the app's own folder, `Android/data/<app id>/files/` on the shared storage. The back key is Esc.

The first start opens a quick setup before anything else: the language, the renderer (OpenGL, close to the original and light enough for any machine, or Vulkan with HDR, volumetric fog, ray tracing and upscaling), a graphics preset, on Windows with Vulkan who scales the picture up (the game itself, NVIDIA DLSS or AMD FSR, with a button that downloads what the last two need; [below](#nvidia-dlss-and-amd-fsr)) and the display, each preselected from the detected graphics card. *Apply* writes them into `config.cfg`; everything else is in the in-game *Options*, where *Run Quick Setup* brings the screen back (so does `--setup`).

Then the game imports the disc image into `gamedata/` and shows a progress window; this takes from half a minute to a few minutes and happens once. After that the disc image is no longer read. A newer release that needs a new import does it by itself from the same image; when that image is gone, the window asks for it again (*Update*), and *Skip* plays with the data already imported until the next start asks again. When no image is found, the window asks for it: press Browse, type the path or drop the file onto the window, then Import; the path is remembered in `config.cfg` (`import_image`).

### Updating

Unpack the new release over the old folder. Your settings (`config.cfg`; the package carries the defaults as `config.default.cfg`), saves (`.savegames/`), mods (`mods/`), the imported data and the AI upscaling cache (`gamedata/cache/`) stay. If you prefer a fresh folder, copy those over from the old one.

### Command line

`SilentHillPC-ue --help` lists all options. The useful ones:

| Option | Meaning |
| --- | --- |
| `--image <path>` | the disc image to import |
| `--reimport` | import again, replacing the imported data |
| `--quit-after-import` | import if needed, then exit |
| `--setup` | show the quick setup (language, renderer, graphics, upscaling, display) before the game |
| `--data-dir <dir>` | use another imported-data folder |
| `--renderer gl\|vulkan\|sdlgpu` | override the renderer of the config for this run ([Renderers](#renderers)) |
| `--version` | print the engine version |

### Linux: menu entry and icon

Nothing is installed by itself. If you want the game in your applications menu, run **one** of

```sh
./SilentHillPC-ue --install-desktop
./install-desktop.sh
```

Either writes `~/.local/share/applications/silent-hill-pc.desktop` (with the absolute path of the executable, so run it again after moving the folder) and the icon sizes into `~/.local/share/icons/hicolor/`. Remove them with `./SilentHillPC-ue --uninstall-desktop` or `./install-desktop.sh --uninstall`. Nothing outside your home directory is touched.

## Controls

Defaults; everything can be rebound in *Options > Controls*. A controller uses the original PlayStation layout, with the buttons in the places of the PlayStation's (East is Circle, West is Square): Cross acts and confirms, Circle turns the flashlight on and off, Square runs while held, Triangle opens the map, Select the inventory, Start pauses and skips, R2 readies the weapon, L2 looks, L1 and R1 side step (both together turn round); Circle, Square and Triangle cancel on the menu screens.

| Action | Keyboard and mouse |
| --- | --- |
| Move / turn | arrow keys or W A S D |
| Side step | Q, E |
| Run (hold) | Shift |
| Interact, confirm | Space, Enter |
| Ready weapon (hold) / attack | Right mouse button or Z / left mouse button or Left Ctrl |
| Flashlight / reload | F / R |
| Inventory / map | Tab or I / M |
| Look (search view) | V |
| Pause, back | Pause / Esc |
| Quick save / quick load (when enabled) | F6 / F8 |
| Multiplayer: chat / push to talk (hold) / microphone on/off | T / B / unbound (*Options > Controls*) |
| Fullscreen | F11 or Alt+Enter |
| Console | `` ` `` |
| Modding tools (when enabled) | F2 |

The controller mapping and the control styles are in *Options > Controls*. The multiplayer nickname is also in *Options > Interface* and the voice chat (on or off, voice activation or push to talk, the microphone, its level and threshold) in *Options > Audio*, the same settings as *Multiplayer > Settings*, also from the pause menu of a session, where they apply at once; a phone in push to talk has a talk button on screen. In play Esc opens the pause menu (Continue, Save, Load, Options, Exit); *Options > Gameplay* has rows for it (*Pause Menu on Back*, and *Pause Menu*, a gameplay change that gives the Pause button the same menu and stops the clock). The last row of *Options* is *Return to Title* (in play).

### Touch controls

On a phone or tablet (Android) the game is played by touch; a controller works too, and while one is in use the on-screen controls step aside.

- **Stick**: put a thumb anywhere in the left part of the screen and push; a light push walks, pushing forward to the rim runs.
- **D-pad** (instead of the stick, *Options > Controls > Movement*): a cross of four arrows in the lower left with four smaller diagonal arrows between them, held with one finger as the d-pad of the original's pad; the arrow under the finger is pressed, a diagonal one presses the two beside it (up-right: forward and right, to run and turn at once), and the finger slides from arrow to arrow without lifting. With it a **Run** button shows: a tap turns running on (the button is lit) and the next tap turns it off.
- **Action**: appears when Harry can act on something in reach (take an item, read a note, open a door, check something); its picture says which.
- **Aim** (shown while a weapon is in hand) raises the weapon (a tap, the next tap lowers it); **Attack** appears while the weapon is up, its picture the weapon's kind, and with a boot while a downed enemy lies in front of Harry (a tap kicks it, a held press stomps it).
- **Struggle**: a large button while a monster holds Harry or he lies on the floor; tap it again and again (or flick the stick back and forth) to break free.
- **Look**: with the Third Person or First Person camera (*Options > Gameplay > Camera*) a finger dragged over the free part of the screen turns the view and the aim, together with the stick under the other thumb; a tap there does nothing. *Options > Controls > Look Sensitivity* (`touch_look_sensitivity`) sets the degrees of a drag across the whole screen, and *Camera Turn Speed* (`look_speed`, also on a desktop) scales it with the mouse and the stick.
- **Camera**, **Map**, **Inventory** and **Pause** sit along the top; Camera is the View button (V on a keyboard), shown with the Classic camera only.
- **Menus, inventory, save screen**: tap to choose, drag to scroll (a flick glides on). A row of several values opens the list of them to tap one; a bar is set where it is tapped (hold and drag to slide it). The **Back** button in the top left corner does what Esc does; a tap on a message or a scene's text goes on to the next line. In the save and load list a long press on a save, or the **Delete** button (a bin, top right) for the highlighted one, asks whether to delete it.
- **Map**: like a page in a browser: pinch to zoom about the fingers, drag to move it (a flick glides on, the edges spring back), double-tap to zoom in at a point and again to see the whole page; with the whole page shown, swipe up or down to turn the page. **Back** closes it.
- **Skip** (top right) appears where the original lets the player skip: the logos, movies and skippable scenes.

*Options > Controls > Touch Controls* edits the layout (drag a control to move it, pinch it to resize it; the check mark saves), sets size and opacity, whether the action button shows only when needed or always, whether the aim button toggles, the stick or the d-pad (`touch_movement`, on a phone), the d-pad's directions (`touch_dpad_directions`: 8, the four arrows and the diagonals between them, or 4, the arrows alone), and whether the stick's rim runs. The keys are `touch_*` in `config.cfg`; `touch_controls = on` shows the controls on a desktop too, with the mouse as the finger. While no controller with motors is in use, the game's rumble (running into a wall, hits, shots, the heartbeat at low health) plays on the phone's own vibrator: *Options > Controls > Vibration* turns it on or off as on a pad, *Phone Vibration* (`phone_vibration`) sets its strength. *Options > Interface > Performance Overlay* shows the frame rate or the profiler.

## Settings

Most settings are in the in-game *Options* screens. All of them, with explanations, are in `config.cfg` beside the executable (the defaults are [assets/config.cfg](../assets/config.cfg)): `graphics_preset`, `renderer`, `fullscreen`, `width` / `height`, `vsync`, `fps_cap`, `language`, key bindings, the import options, and the `GAMEPLAY CHANGE` switches. The package carries them as `config.default.cfg`, which the first start copies to `config.cfg`, so a new release unpacked over an old one keeps your settings; deleting `config.cfg` restores the defaults.

Languages: *Options > Language* on the title screen, or `language = <code>` in `config.cfg` (`auto`, the default, is English): `ar de en es fr it ja ko pl pt ru tr zh zh-Hant`. Letters come from the game's own font and the glyph sheets in `gamedata/font/`; a character it lacks is drawn from a bundled or system font. A mod can add a language or replace any line.

Updates: *Options > Interface > Check for Updates* (`check_updates`, on by default) asks GitHub once per start, when the title screen first shows, for the latest release, sending only the game's version; when it is newer, the title offers to open its page in the browser. Without a network nothing is shown, only a line in the log.

### Renderers

The renderer is chosen in *Options > Graphics* (the change applies after a restart) or with `renderer` in `config.cfg`; `--renderer` on the command line overrides it for one run. If Vulkan cannot start, the game falls back to SDL3 GPU and then to OpenGL.

| | OpenGL | SDL3 GPU | Vulkan |
|---|---|---|---|
| What it is | the long-tested path | SDL3's GPU layer (Vulkan, Direct3D 12 or Metal underneath) | the engine's own backend, directly on Vulkan 1.3 |
| Without a GPU | runs on the CPU through Mesa llvmpipe | no | no |
| Base picture (fog, flashlight and its shadows, post-processing) | yes | yes | yes |
| HDR, TAA / TAAU, ambient occlusion, volumetric fog, sun | no | no | yes |
| NVIDIA DLSS / DLAA | no | no | yes, on Windows with an RTX card and NVIDIA's files (below) |
| AMD FSR | no | no | yes, on Windows with AMD's files (below) |
| Ray tracing (shadows, reflections, bounce light; `ultra_rtx`) | no | no | yes, on a GPU with ray queries |
| Model upscaling (experimental) | no | no | yes |
| Texture upscaling (experimental; the upscaler itself needs a Vulkan GPU) | yes | yes | yes |
| Map, fire and gun flash lights | without shadows | without shadows | shadows with ray tracing |

Vulkan is the choice for any current GPU: all the newer graphics need it. OpenGL is for old or weak machines and for running without a GPU. SDL3 GPU is mainly the fallback when the Vulkan backend cannot start.

### NVIDIA DLSS and AMD FSR

Both draw the world smaller (*Upscale Quality* says how much) and rebuild the full picture, or smooth a full-size one: DLSS and DLAA need a GeForce RTX card; FSR runs on any card, as FSR 4 on a Radeon RX 6000 or newer with AMD's driver 26.10.1 or newer and as FSR 3.1 elsewhere. The game's log names the version that runs. Both need Windows and the Vulkan renderer.

Their libraries belong to NVIDIA and AMD, so no package of this project contains them. The quick setup downloads them: choose DLSS or FSR on its *Upscaling* page, then *Download*. To see the page again later use *Options > Run Quick Setup* or start the game with `--setup`. The files come from the makers' own pages (32 MB from NVIDIA, 36 MB from AMD), are checked against the checksums the game carries before any is put in place, and go into a folder `dlss` or `fsr` in the game's folder with their licence. The request names only the program, nothing of you or your PC.

By hand: `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll` and `nvngx_dlss.dll` from the folder `bin/x64` of a [Streamline SDK](https://github.com/NVIDIA-RTX/Streamline/releases) release (2.14 or newer) into `dlss`; `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll` from `Kits/FidelityFX/signedbin` of the [AMD FSR SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) (2.4 or newer) into `fsr`. Restart the game after adding them.

*Options > Graphics > AA and Upscaling* switches between them in the game. In `config.cfg` the values are `upscaler = 4` (DLSS), `5` (DLAA), `6` (FSR) and `7` (FSR at full size). When one does not appear, the log has a line `DLSS unavailable:` or `FSR unavailable:` with the reason; TAAU or TAA runs in its place. They do not run with MSAA, which the quick setup switches off with them.

## Differences from the original

The game follows the original "about 1:1". What differs by default:

- **Frame rate**: 60 fps by default (`fps_cap`); the simulation keeps the original's rules by measuring time in scanlines, and above 60 fps it keeps the 60 Hz step. A slow frame is caught up by several normal steps, so results do not depend on the machine.
- **Loading is instant** (`cd_fast_load`); `cd_speed_ps1 = 1` restores the console's disc pace. All map cells are loaded at once; collision for logic still covers the original's window of cells.
- **Widescreen, resolution, graphics presets, controls and camera styles** are options of the PC version; `original` and the classic control style give the console's picture and controls.

Every change of rules, balance or story is an option marked `GAMEPLAY CHANGE` in `config.cfg`, off by default, with a note saying which value is the original: a pause menu, saving anywhere, instant quick save and load, enemies' bodies that remain, fixes of the original's bugs (the nurse's grab, slopes), stick and melee changes and others. One is on by default by the project's decision: `aim_resume_after_inventory` (Options > Gameplay). The Nowhere newspaper the US release lost through a bug is always restored, as in the PAL release.

## Troubleshooting

- **"No disc image found"**: put the `.cue` and `.bin` beside the executable or in `data/`, or start with `--image <path>`. Check that it is the NTSC USA v1.1 disc and a full-sector image (see the README's *What you need*).
- **The import fails or the game data looks wrong**: start once with `--reimport`.
- **Black window or a crash at start**: try another renderer: `--renderer gl`, `--renderer vulkan` or `--renderer sdlgpu`; update the GPU driver.
- **No sound on Linux**: the bundled OpenAL Soft opens PipeWire, PulseAudio or ALSA at run time; one of them must be running.
- **A mod stopped the game from starting**: move it out of `mods/`. Why a mod was not loaded is shown in *Options > Mods* and by the console command `mods`.
- **Low frame rate or stutter at a place**: open the console (`` ` ``) and type `perfrec start town`, play through the place, then `perfrec stop` (or set `perf_record = 1` in `config.cfg` to record from the start until you quit). Send the three files of `perfrec/` beside the game; `python3 tools/scripts/perf_report.py perfrec/town.csv` shows the hitches and the most expensive graphics passes and places.
- **Reporting a problem**: set `log_file = 1` in `config.cfg`, reproduce it and attach the newest file of `logs/`. The first lines name the engine version and the commit.
