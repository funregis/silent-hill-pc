# The map editor

The map editor builds what a mod adds to a map of the game: it places models (of any map, or the mod's own `.glb` files), lays collision floors and walls, copies pieces of the game's own maps into the mod, and writes all of it as the mod's ordinary data files, the same ones [data.md](data.md) and [assets.md](assets.md) describe. It is the modding tools' editor ([tools.md](tools.md)) started for this one job: the game is held, no event, monster or story runs, the fog and the darkness are off and a free camera flies.

It also edits meshes of the mod: new shapes, points, edges and faces, pictures and their coordinates, and editable copies of the game's own geometry. Camera zones of the mod are made and edited whole ([Cameras](#cameras)); doors are a later stage; rooms of the mod are shown and their rectangles can be dragged.

## Starting

```
./SilentHillPC-ue --mapeditor --map map2_s00 --mod my_mod
```

- `--mapeditor` starts the game straight in the editor (the title screen and the story are passed by). It needs no setting: the modding tools are on for this run.
- `--map <name>` is the map to open (`map2_s00`; the names are the folders of `gamedata/maps/`). Without it the game starts on its first map, and the *map* list of the editor opens any other.
- `--mod <id or folder>` is the mod to edit. An id is looked up in the mods folders; a folder with a `mod.json` is taken as it is, wherever it lies, and alone: the folders beside it are not read, and when a mod of the mods folders has the same id the folder named here is the one loaded. The mod is switched on for this run only (the saved load order does not change).
- `--story <id>` is optional: the story the map is held in (`my_mod:main`, or `main` for the game's own). Without it the editor takes the mod's own story when the mod declares exactly one, else the game's ([The mod's story](#the-mods-story)).
- `--list-mods` prints every mod found and leaves: its id, name, folder, whether it is switched on, its stories and (with `--map`) whether it has data for that map. The *mod* list of the editor shows the same.
- `--mapeditor` alone opens the mod and the map of the last run.
- `--mapeditor-mcp[=port]` also starts the automation server ([below](#automation-an-assistant-drives-the-editor)); it is off without the argument.
- The usual arguments work beside these (`--mods-dir`, `--console-script`, ...).

The editor is also reachable in a running game: F2 opens the tools, and *Panels > Map editor* has the same panels.

### Choosing the mod, and editing without one

The *mod* list of the *Map editor* panel shows every mod found in the mods folders: its id, its name, whether it has data for the loaded map and stories of its own, and (in the tooltip) its folder. Choosing one that is switched off switches it on for this run: the game reads the mods and the map again and the editor opens on it. A mod must say `"gameplay": true`, since data of a map is a change of the game.

Started without `--mod`, the editor shows the game's own story and plans a **new mod**: `new_mod` (`new_mod_2`, ... when taken) in the first mods folder. Nothing is written until the first edit: that edit makes the folder with a valid `mod.json` (name "New mod", `gameplay` true), the status bar says so, and everything is saved there; the first save switches the mod on for the run. The editor never writes into the game's own `gamedata/`. *the mod's id and name* in the panel renames it, before the first edit (only the plan changes) or after a save: `mod.json`, the folder, and the ids the editor wrote into the mod's files (`"<id>:name"`, the model files `"<id>/name.glb"`) follow the new id. A mod with scripts keeps its id (its scripts name its things by it); its name can be changed.

### The mod's story

A mod with a story of its own (`stories` in its `mod.json`) is edited in that story: the mod's hooks run on the map, the marks its scripts set show in *What scripts react to*, and *Play from here* plays the mod's game. No argument is needed: with exactly one story the editor takes it; with several or none it takes the game's own, and the *story* list of the *Map editor* panel changes it (the choice is kept by mod in `map_editor.json`).

A story whose scripts wait for a state of the game (a flag its own start sets) says how to reach it in its `mod.json`: `"editor_start"` in the story's entry is a line of console commands (`;` between them) the editor runs once the map stands in the story, for example a chapter command of the mod ([mod-json.md](mod-json.md#stories)). The *commands* field of the panel overrides it for one's own machine.

*Play: the map's own events stay off* (on by default) keeps the map's entry events from running when *Play from here* starts, so the game begins where the player was put and not with the map's opening scene.

## The window

The editor shows the map alone: the player and the other characters are not drawn, the weather is hidden, and the camera is free of them. *Play from here* is what puts the player in.

- **The tool strip** (left edge): a button for every tool, with a picture; the chosen tool is lit. Hold the pointer over a button for its name, its key and what it expects. The groups: *Tool* (select, move, rotate, scale), *Parts* (whole things, or the points, edges or faces of a mesh), *Mesh* (draw polygon, extrude, cut, paint, eyedropper, delete), *Add* (quad, box, plane, stairs, wall strip), *Collision* (floor, wall), *View* (measure, grid, layers, help).
- **The status line** (bottom): what the chosen tool expects of the next click, how much is selected, the snapping step and the point under the last click. For a few seconds after an action it says what the action did instead — what a click took, or why it took nothing (*the click is on nothing*, a piece too far away) — whichever panel is open; the same lines go to the log as `[MAPEDIT] status: ...`, the trail to send along when something goes wrong.
- **Map editor** (right): the mod and the map, *Save*, *Reload*, *Undo*, *Redo*, *Play from here*, *?* (the help), the snapping, the views, the picked point, paste, and the backups.
- **Scene** (left, top): everything the mod adds to this map, by kind: placed models, floors, walls, foliage, camera zones, rooms, the patches the mod makes to the game's own objects (listed, kept as they are) and the game's own pieces near the camera (read only). Under the list are the numbers of the selected thing.
- **Models** (left, bottom): every model of every map, and the mod's own `.glb` models.
- **Layers**, **Mesh**, **Textures** and the help open when they are needed (the strip's *layers* and *?* buttons, Tab on a mesh, the eyedropper) and from *Panels > Map editor*.

- **Rooms** (the strip's *rooms* button): the rooms of the map; see [Rooms](#rooms).

**Docking.** Every panel can stand at the left, the right or the bottom edge of the window, or float freely. Drag a panel by its title (or its tab) and drop it on one of the marks that appear at the edges and on other panels: it docks there. Several panels at one edge are tabs of one area; drag a tab out to make the panel float again, drag the line between two areas to size them. The picture keeps the space between the docked panels, the tool strip and the status line. At the first start the *Scene* and *Models* panels are tabs at the left, and *Map editor*, *Mesh*, *Textures*, *Layers* and *Rooms* are tabs at the right; a panel that opens when it is needed (Tab on a mesh opens *Mesh*) comes to the front of its tabs. *Panels > Reset layout* in the menu bar (or *windows to their places* in the *Map editor* panel) puts everything back.

**What is remembered between runs**, beside the game and never in the mod: the whole layout — which edge each panel is docked to, the sizes, the order of the tabs, the places of the floating panels — in `editor_layout.ini`; and in `map_editor.json` which panels are open, the layers and their opacity, the snapping and its steps, the pulse of the selection, the compact layout, *pieces can be selected*, the last mod and map, and by mod the second folder of *sync*. The interface scale is `editor_ui_scale` of `config.cfg`. *Panels* in the menu bar brings a closed panel back; F1 or *?* opens the help: every tool, key and colour in one window.

**The view fits what the panels leave.** The 3D picture is centred in the free rectangle between the docked panels, at the same lens: the handles, the picking, the rectangle selection and the top, front and side views all work in that rectangle, and nothing of the middle of the view lies under a panel.

**Compact layout.** On a large interface scale (1.25 and more) or a low screen the editor starts compact, so the panels do not cover the picture: the *Models* panel stays closed until asked for, the lists are narrower, and the sections of the *Map editor* panel (snapping, view, point, add, backups) are headers that open on a click. The *compact* box of that panel switches it; the choice is kept.

**The selection cannot be missed.** A selected model or mesh pulses as itself: its own surface, with its picture, lightens and dims about once a second (and so do the selected faces inside a mesh), with only a thin box around it. *The selected model pulses* in the *View* section of the *Map editor* panel, and the same rows in *Layers*, choose *brightness* (lightened), *tint* (lightened towards yellow) or *off* (a pulsing box instead), and the speed. The lightening is drawn over the picture, so a selected model also shows faintly through what stands in front of it. Things without a surface — a floor, a wall, a zone, an event, a mark of a script — are drawn in yellow, their outline and a tint over them fading in and out (*outlines pulse too*). The row of the selection in the *Scene* panel pulses with it; a thing selected in the picture opens its list there and scrolls to its row. A click on a row only selects; **F** flies the view to the selection.

## Layers and colours

The *Layers* panel switches each kind of line drawn over the picture by itself, with the colour it is drawn in, and has one *opacity* for all of them. *show models* hides the placed models of the mod, so that the floors, walls, zones and cameras under them can be worked on; the status line says so while they are hidden. What a layer hides is not caught in the picture: not by a click, a rectangle, Ctrl+A, the knife, snapping or the list by distance. The *Scene* list by kind still selects it, drawn while it is selected, and the *Selection* panel then says that its layer is hidden and offers to show it. The game's own map is not a layer.

| Colour | What it is |
| --- | --- |
| orange | a collision wall of the mod: a line on the ground where nobody passes, and a low band (0.5 m) over it. Only the selected wall is drawn to its true top; the *Scene* panel shows the number |
| green | a collision floor of the mod, and the foliage marks |
| teal | the ceiling height a floor's record gives |
| purple | a room rectangle (`rooms.json`) |
| blue | a camera zone and its camera (`mod_cameras.json`) |
| yellow | the selection and its handles; the thin box of a selected model (*selection bounds*), whose own surface pulses |
| light blue | a selected piece of the game's own map |
| white over dark | the edges of the mesh being edited (*mesh lines*) |
| grey | the grid of the snapping step (G), fading with distance; every fourth line is stronger (*a stronger line every*), the world's x axis is red and its z axis blue |

**Hidden behind the world.** The grid, the collision lines, the rooms, the zones and the marks are hidden where a surface of the map or of a model stands before them, as in any 3D editor: a grid under a floor is not seen through the floor. What is selected shows through faintly (*selected shows through*), and so do the marks of the map and the scripts; a selected model's pulse does not shine through what stands before it. *overlays through walls* (off by default) brings the old look back: everything drawn over the picture.

**An open mesh shows what is seen.** The edges, points and face marks of a mesh being edited are drawn where they are seen: not on the faces turned away from the view, and not behind the mesh's own near faces or another model. A click takes the nearest part under the pointer, never one behind a surface. *an open mesh shows through itself* (View, off by default) draws and takes everything, as an x-ray.

**Back faces.** A face is drawn from its front only, as in the game, so a room is looked into through its near walls. *show back faces* (View: *no*, *of the open mesh*, *of every model*) draws the faces from behind too, with their pictures as they look from there, and lets a click take them from behind. It changes the editor's picture only and nothing in the mod. What the game shows is set face by face: *two sides* and *one side* in the *Shape* section of the *Mesh* panel.

**Where the handles stand.** *handles at* (View) puts the arrows, the ring and the size knobs of a selection at *the middle of the box* of what is selected (the default), at *the model's origin* (the point its record stores, which for many of the game's models is on the floor far below them) or at *the foot* (the middle of the bottom of the box). Rotate and scale turn and size about that point; the stored position is corrected so that the model stays where the handle is.

**The right-click menu.** The right button held turns the view. Pressed and let go at once, without a turn, it opens a menu of what is done most with the selection: duplicate, separate into a new model, merge into another mesh, combine, delete, mirror, texture, copy and paste of faces, rename. While the right button is held the letters only fly the camera: no hotkey fires, also not for a letter still held when the button is let go.

**The highlight of what is selected** (the pulse of a selected model, the fill of selected faces) ends exactly where something stands before it: it is cut by the cells of the depth picture (two pixels), not by whole triangles.

**The 3D cursor.** An ordinary click, a drag or a handle leaves no mark in the picture. Shift and the right button put the 3D cursor at the point under the pointer and show it (*show the 3D cursor*, View, off at the start); *Mirror > about the 3D cursor* uses it. Without a cursor a paste goes to the last clicked point or, with none, in place, and a mirror is made about the middle of the selection.

**The grid's height.** The grid stands under the selection (at its lowest point), or at the last point clicked when nothing is selected. *the grid stands under the selection* off fixes it at *grid height* (y, up is negative: a floor 1.1 m up is -1.1); *at the clicked point* and *at the selection's floor* put it there.

Below them are the game's own layers: *pieces can be selected* (on at the start: a click on a road, a house or a prop of the game's map selects that piece), and, off at the start, the game's collision, rooms, camera zones, events, doors and cell bounds; the switches of the picture (*fog*, *darkness*, *flashlight*, *weather*, *wireframe*); and *player figure*: the player's model put into the map to judge the size of a door or a window by, with a button that stands it at the clicked point.

The weather is off in the editor because the game keeps its flakes in a small volume in front of its own camera: seen from the free camera they are a clump hanging in one place. The same holds for the F2 tools outside the map editor.

## Moving around

| Input | What it does |
| --- | --- |
| right mouse button held | look around; W A S D fly, Q down, E up — the keys fly only while the button is held |
| wheel | the flight speed |
| Shift | while the right button is held: the flight is fast. With the button up it is the selection's key (Shift+click) and moves nothing |
| Ctrl, Alt | never move the camera: they belong to the editing keys (Ctrl+C), so no chord flies it and nothing flies while a field is typed in. The keys fly whenever the right button is held, whichever panel was clicked last |
| Alt + left drag | orbit around the selection (or the last picked point) |
| F | the camera goes to the selection |
| *top*, *front*, *side* | an axis view of the selection through a long lens (x8): far away and flat, close to a drawing; *free* returns the game's lens |
| *lens* | the length of the lens, x1 to x16 |

The projection of the engine is a perspective one, so an axis view is a view from far away through a long lens, not a true parallel projection: at x8 and more the difference is small.

## Selecting

- A click selects the thing of the mod under the pointer: a model by its mesh, a floor by its rectangle, a wall by its face. Shift + click adds to the selection or takes from it. A click on nothing clears it.
- A drag that starts on nothing draws a rectangle and selects what stands in it (Shift adds).
- A row of the *Scene* list selects too, as rows are selected everywhere: a click takes the row alone, Ctrl+click adds it or takes it away, Shift+click takes every row from the one clicked before to this one (Ctrl+Shift+click adds that range to what is selected). A double click also flies the camera there. Ctrl+A selects everything of the mod on the map.
- With *pick the game's own pieces* on, a click and the rectangle also take the models the game's cells are built of. They are read only: they can be copied, not changed.
- Esc clears the selection.
- **Leaves of a tree.** The crown a mod gives a tree (a foliage entry of `mod_collision.json`) is selected by a click on its leaves and is moved, duplicated and deleted like a model, drawn where it is being dragged; it has a place and a kind only, so turning or sizing it changes nothing. With *leaves with their tree* on (the *Map editor* panel, on at first) a click on a trunk takes the leaves over it too, and they move, copy and go together; off, the trunk is taken alone.
- **The list by distance.** *by distance* over the *Scene* list turns it into one list of everything (models, floors, walls, foliage, cameras, events, and with *game pieces* the game's own models), the nearest to the camera first with the metres in each row, kept up to date while flying. *within, m* leaves what is that near. The Up and Down keys and the *< nearer* and *farther >* buttons step through it, selecting each thing in turn.
- **Keys of the lists.** After a click on a row the list has the keyboard: Up and Down go to the row before and after, PageUp and PageDown jump a page, Home and End go to the ends, and the list scrolls to keep the row in view. The chosen thing follows: the *Scene* lists select it in the picture, *Models* previews it and takes it for *place with a click*, *Textures* takes the picture, *Rooms* flies there, the unused files window previews the file. Enter is the list's main action: *Scene* flies to the selection, *Models* places the model at the point last clicked. In *Models*, *Textures* and the unused files window letters typed quickly jump to the first row that starts with them (or holds them). The keys are the list's only while it has the keyboard: a click in the picture gives PageUp, PageDown and the arrows back to the view (the rooms, the list by distance), and nothing is read while flying with the right button. The drop-down lists of the top bar (mod, map) are not walked by keys.

## Editing

The tool is chosen on the strip or with its key.

| Tool | Key | What it does |
| --- | --- | --- |
| select | 1 | a click selects; no handles |
| move | 2 | three arrows move along x (red), up and down (green) and z (blue), grabbed by the ball at the end or anywhere along the shaft; the yellow knob in the middle moves over the ground plane; a corner of the selection dragged by itself lands on what the pointer finds ([Snapping to geometry](#snapping-to-geometry)) |
| move the picture | U | slides, turns and sizes the picture on the selected faces ([Moving the picture by hand](#moving-the-picture-by-hand)) |
| rotate | 3 | three rings about the selection's middle: the green one turns everything about the vertical, the red and the blue one tilt the placed models about x and z (collision, cameras and rooms stay level and are left as they are). The model in the view follows the drag, a typed number, an undo and a redo at once. Parts of a mesh turn about the axis chosen in the *Mesh* panel |
| scale | 4 | the white knob sizes it: a model's `scale`, the points of a floor or a wall about their middle (parts of a mesh: the coloured boxes size along one axis) |
| draw polygon | P (Shift+P inside a mesh with faces selected, where P separates them) | click the corners; Enter, a double click or a click on the first corner closes it |
| extrude | E | drag the arrow: the selected faces or edges of a mesh move out on new points |
| knife | K | adds points and splits by clicking: a click on an edge puts a point there (every face of the edge gets it), a click inside a face puts a point there and cuts the face about it, a click on a point takes it; each next click cuts every face along the straight line from the click before, with a point on each edge crossed. A yellow dot shows where the click would land (quarters of an edge with snapping on) and an orange line the cut it would make. Texture coordinates are interpolated, the picture does not move; a click is one step of the undo list. Enter, Esc or a click of the right button ends the line. On a model that is not open the first click opens it (asking the mesh's name when it is not editable yet). On a collision floor (select the floor first where a model lies under it): two clicks cut the floor in two along the line through them (a floor is a rectangle, so the cut runs along x or z, whichever the two points run along), Enter after one click cuts across the longer side |
| paint | B | a click on a face lays the brush's picture on it |
| eyedropper | I | a click on any face, the game's or the mod's, takes its picture, the part of the page it shows and its texels a metre as the brush |
| add quad, box, plane, stairs, wall strip | | a click (plane: two; wall strip: a line, then Enter) adds the shape to the open mesh, or makes a new mesh there |
| collision floor | | two clicks: the corners |
| collision wall | | click the line on the ground, then Enter or a double click |
| measure | R | two clicks: the distance, level and in height |

Snapping (on by default) keeps moves on a grid of *step* metres and turns on a grid of *deg* degrees; holding Ctrl while dragging turns it the other way round. The step shows in Q12 units too. The tools of several clicks snap to the grid and to the points of the open mesh; Backspace takes the last point back, Esc drops them.

A floor, a camera zone or a room shows its four corners as knobs (drag one: the opposite corner stays) and its sides as smaller knobs (drag one: that side moves). A wall shows its points, and a small knob in the middle of every segment that inserts a point there.

| Key | What it does |
| --- | --- |
| Ctrl+Z, Ctrl+Y (or Ctrl+Shift+Z) | undo, redo: every edit is a step, a whole drag is one step. Inside a mesh they are the mesh's own steps; an edit that changes both a mesh and the map's things (separate, join, making a piece of the game editable) is one step |
| Delete | deletes the selection |
| Ctrl+D | duplicates it one step aside; inside a mesh: the selected faces, in place |
| M, Shift+M, Alt+M | mirrors the selection left-right (across x), front-back (across z) or up-down (across y): see *Mirror* below |
| Ctrl+C, Ctrl+X, Ctrl+V | copy, cut; paste at the last picked point (with no point picked the copies stand where the copied things stand). Inside a mesh they take the selected faces (see [Meshes](#meshes)); what was copied last is what a paste puts down |
| Tab | into the selected model's faces and back; 5, 6, 7: its points, edges, faces |
| Ctrl+S | save |
| G, F1 | the grid, the help |

The keys do nothing while the right mouse button is held: then they fly the camera.

**Shift carries a copy.** With the move, rotate or scale tool, a handle grabbed with Shift held leaves the original where it is and drags a copy of the selection from the same place: things of the map, and in a mesh the selected faces (as Ctrl+D). The copy and its move are one step of the undo list. Shift speeds the flight only while the right button is held, and Shift + click on a thing (not on a handle) still adds to the selection.

### Snapping to geometry

Besides the grid a move snaps to the geometry under the pointer: the **corners**, the **edges** (the nearest point, and the middle when the pointer is near it) and the **surfaces** of everything that is not being moved — the mod's meshes and models, the mod's collision, and the game's own pieces (which are only a place to snap to). The four switches are in *Snapping* of the *Map editor* panel, in the *Mesh* panel and on the tool strip (*Snap*); any of them may be on together. The pointer has to come within the *reach* (pixels) of the place; a mark shows it and says what it is: a square for a corner, a triangle for the middle of an edge, a circle for an edge or a surface.

- The **grabbed corner** lands there: of what is moved, the corner nearest to where the drag began. With the Move tool a corner of the selection can be dragged by itself; dragged by the yellow knob or an arrow, the corner nearest to the pointer at that moment is taken. An arrow moves along its axis only, as far as the place is.
- The coordinates are the place's own, not a sum of steps: a corner laid on a corner has the same numbers. (The game rounds a placed model's position to 1/4096 m when it loads it, a quarter of a millimetre at most.)
**Mirror.** *Editor > Mirror* (or M, Shift+M, Alt+M, or the automation tool `mirror` with `axis` and `about`) makes the selection its mirror image as one step of the undo list: models, collision floors and walls, foliage, camera zones with their cameras, rooms and the mod's events together, about the middle of them all or, with *about the clicked point* ticked, about the last clicked point. A model of a map changes its `"mirror"` key, its place and its rotation, so what is drawn is the true mirror image and the walls and collision mirrored with it still stand on it; an editable mesh of the mod has its points and the winding of its faces turned round. Up-down exists only for meshes: a model of a map is made an editable mesh by it. Mirrored twice, everything is number for number what it was. A mesh placed more than once is flipped for all its places.

**The menu.** *Editor* in the menu bar has what the keys do, each with its key beside it and greyed when it has nothing to work on: Save (Ctrl+S), Undo and Redo with the name of the step (Ctrl+Z, Ctrl+Y or Ctrl+Shift+Z), Cut, Copy, Paste at the clicked point, Copy into the mod where it stands (the game's pieces of the selection), Duplicate, Delete (Ctrl+X, Ctrl+C, Ctrl+V, Ctrl+D, Del), Select all and Select nothing (Ctrl+A, Esc), Mirror. In a mesh they work on its selected parts.

- **V** held during a drag turns the geometry snapping round for that drag (off when modes are on; corners and edges when none is). **Ctrl** does the same for the grid's step.
- Points of a collision floor or wall snap the same way.
- *weld a point laid on a point of its own mesh* joins the two when the button is let go.
- **drop to the floor** moves each selected thing straight down until its lowest corner meets the first surface below.
- **line up to the last selected**: the low side, the centre or the high side of each selected thing on x, y or z is put where the last selected thing's is.
- **lay the selected edge on an edge** (*Mesh* panel, one edge selected): the next click names an edge of another thing, and the whole mesh is turned and moved so the two edges lie on each other.
- **show seams and gaps**: of the mesh being edited or the selected model, the open edges in pink, the border points that sit exactly on a point of something else in green, and in red those nearer than the *tolerance* and yet not on it. A piece joined corner to corner shows green there and no red.

## Meshes

A mesh of the mod is two files side by side in `convert/models/<mod>/`: `<name>.glb`, which the game draws, and `<name>.mesh.json`, the editable source the editor writes the glb from (it keeps the polygons whole). A placed model whose glb has such a source is an editable mesh; any other model is not, until it is made one.

- **A new mesh**: choose an *Add* tool or *draw polygon* and click: with no mesh open, a new one is made there and opened. Or *new mesh at the clicked point* in the *Mesh* panel.
- **Any model is edited where it stands.** Select a model — one the mod placed from the game's maps, a `.glb` of the mod, or a piece of the game's own map (by a click, or by a double click with *pieces can be selected* off) — and press Tab, or 5, 6, 7, or a *Parts* button of the strip, or double-click it: its points, edges and faces are open at once. The editor makes the editable copy by itself, in the same place and as one step of the undo list, and says so in the *Map editor* panel's status. A placed model of the mod keeps its record (its name, cells and flags) and draws a mesh of the mod made of what it drew, its scale and mirror put into the points, so it looks the same. A `.glb` of the mod without a `.mesh.json` (one a generator wrote) gets its source built from the glb; it is written with the next save. A piece of the game's map gets a copy of the mod's in its place and is hidden through `hidden_pieces.json`. When something cannot be edited — a floor, a zone, a model whose file cannot be read — the status says why. The copy is geometry and names of pictures, not picture files: the game's pictures stay in the game's data.
- **Leaving**: Tab again, or Esc with nothing selected.

Inside a mesh a click selects points (5), edges (6) or faces (7); Shift adds, Ctrl takes away, a drag draws a rectangle. Changing the kind of part carries the selection over, and only parts of the chosen kind are ever selected: faces give their points or their edges; points give the edges between them and the faces all of whose points are selected; edges give their points, and the faces all of whose edges are selected. The status line says what became of it. Ctrl+A selects all (the bare A is the flight's "left"), L everything joined to the selection, + one step wider. The move, rotate, scale and extrude tools work on the selected parts with the same handles as on whole things, and the *Mesh* panel does the same by numbers. Also there: delete (Del), flip (N: the face is seen from its other side), *two sides*, merge (M: the selected points become one), *split edges*, *connect* (cuts a face between two selected points), *weld* (merges points nearer than a distance).

**More geometry inside a model.** *subdivide* (Ctrl+U) cuts each selected face into smaller ones, with the number of cuts beside the button: a quad becomes a grid, a triangle four triangles a cut; the neighbours get the new points on the shared edges, so no gap opens. *loop cut* (Ctrl+R) with one edge selected cuts through the ring of quads across it, with two edges selected only between them. The *cut* tool puts a point on an edge it is clicked on, joins the points clicked one after another across a face, and clicked inside a face puts a point there and cuts the face about it. The texture coordinates of every new point are taken from where it lies on the old face: the picture does not change.

**Coordinates of the selection.** With something selected in a mesh, the *Mesh* panel shows *Coordinates of the selection*: for one point its x, y, z; for several points, an edge or faces the middle of them, *the size* of their box and, up to 16 points, a row for *each point*. *world* shows metres of the map, *the model's own* the mesh's own space; the Q12 values stand beside. A number is dragged like a slider or double-clicked and typed: a new middle moves everything selected by the difference, a new size sizes it along that axis about the middle, a point's row moves that point alone. One touch of a field is one step of the undo list, and *keep the texture in place* holds here too.

**Moving parts without stretching the picture.** *keep the texture in place* (the *Shape* section, on by default) holds the picture where it is in the world while points, edges and faces are dragged: each touched face is laid on its picture anew from the density of texels it had, so a wall pulled longer shows more of the picture instead of a stretched one. Off, the coordinates stay with the points. *texture of the selected faces (U)* opens the picture tool on the selected faces (move, turn, size, *fit*, *reset*).

**Faces between meshes.** With faces selected, Ctrl+C copies them with their pictures and texture coordinates and Ctrl+X cuts them. Ctrl+V puts the copied faces down as a **new model of the mod**, not inside the mesh they came from: exactly where they were copied (or with their middle at the 3D cursor, when one is shown), with the same pictures and coordinates, its origin and handles in the middle of the faces. The name window comes first, with a suggestion like `<source>_part_1`; Esc there gives the paste up. The mesh is then left and the new model is selected with the move tool: it is moved, turned and sized as a thing at once, also on another map. *combine* (Ctrl+J) or *merge into another mesh* joins it to a mesh again. Ctrl+D duplicates the selected faces in place, with their pictures and coordinates, selects the copy and takes the move tool: drag it away by the arrows or the yellow knob (with the vertex snap its nearest point goes onto the point of another model the pointer is at). *merge into another mesh* (Ctrl+M, then a click on the other model; or the list beside the button) moves the selected faces into the mesh of another placed model, where they stand: their points within the weld distance of the target's points become those points, the target gains the pictures it lacks and keeps its name, and a model left without faces is removed. One step of the undo list. **Separate into a new model** (P; the button at the top of the *Mesh* panel while faces are selected; *Editor* menu; the right-click menu) takes the selected faces out of the mesh as a model of their own, standing exactly where they are: it asks for the name, then the mesh is left and the new model is selected with the move tool. *combine into one model* (Ctrl+J, *Editor* menu, or the button of the *Selection* with two or more models selected) makes one editable mesh of them: the place, turn, mirror and size of each are put into the points, the pictures are kept, points within the weld distance are sewn and the other models are removed. One step of the undo list; the picture does not change.

**Combining with a main model.** *Combine* (Ctrl+J, the *Editor* menu, the right-click menu, the button of the *Selection* panel) with two or more models selected opens a window that lists them: the one chosen there is the **main model** the others are glued to — by default the one clicked last. It keeps its name, mesh file, model id, its record (name, zones, flags) and its origin; the others are baked into it where they stand and removed. *a new mesh named* makes a new mesh under the typed name instead, in the place and with the record of the model clicked last. Enter combines, Esc gives it up; it is one step of the undo list.

**Copies that share a mesh.** A duplicate of a model draws the same mesh file as its original, so editing the points of one changes them all. Where several objects draw one mesh the *Scene* panel's selection and the *Mesh* panel say *this mesh is used by N objects*, with *select them* beside it. *make this copy its own mesh* (the same panels, *Editor > Make its own mesh*, the right-click menu, or the automation tool `make_unique`) gives the selected object a copy of the mesh under a new name (`<mesh>_2` is suggested) and leaves the others on the old one; with several selected the window asks for one new mesh they share or a separate one for each. Nothing moves in the picture, it is one step of the undo list, and the new files are written with the next save. Entering the faces of such an object (Tab) asks once: *edit all N copies* or *make this one its own mesh*; *remember my choice* keeps the answer, which *a mesh other copies draw* in the *Map editor* panel changes back.

**Names.** A mesh of the mod has one name: its two files and, cut to the engine's eight characters, the model id of the records that draw it (`house_one_room` gives `ROOM_1`). Whenever a new mesh is made — a model made editable, models combined, faces separated, a copy of a piece of the game — a small window asks for the name first, with a readable suggestion made of the object's and the model's names: Enter takes it, Esc gives the action up. *ask the name of a new mesh* (View, or the box in the window) off takes the suggestion at once. The *Selection* and the *Mesh* panel show the object's name, the model id and the mesh file, and *rename* gives the mesh another name at any time: every model that drew it draws the new file under a new id as one step of the undo list, and with the next save the old files go and every other `.json` of the mod that named the file names the new one (the old ones are in the backup). A name holds small latin letters, digits and `_`; a name another mesh has is refused. Ids with a `~` written by earlier versions still load and go with a rename.

**Crop.** The same section cuts the open mesh. *crop to the box* deletes what is outside a box given in world metres (*fit to the selection* takes the box of the selected points; it is drawn in light blue) and cuts the faces its sides cross, their pictures cut with them. *cut away* does the same with one plane through the last picked point, across x, y or z: the smaller side goes, or the larger with *the other side*.

A face is seen from one side, like the game's own; a polygon drawn with the tools looks at the camera that drew it. A face without a picture is drawn plain white.

**Weld close points** (the *Mesh* group of the toolbar) makes one point of points that lie in each other, so that faces brought together point to point become joined and the seam between them is gone. With the tool chosen, every place where two or more points of the open mesh lie within the weld distance is marked red with the number of points there, and the status line counts the places; with several points selected only the places that hold one of them are marked. A click on a mark welds that place, **Enter** or *weld all* welds them all, each as one step of the undo list. The *Mesh* panel (*Shape*) has the distance (0.001 m by default; *exact*, 1 mm, 1 cm and 5 cm as buttons) and where the points meet: in their middle, or where the first of them stood. The pictures do not change: texture coordinates belong to the corners of faces, not to points. A face left with fewer than three points is removed, and so is a face that became a copy of another (a duplicate laid exactly on its original). The *weld* button of *Shape* does the same without the marks. The tool works inside one mesh: with several models selected it opens the Combine window (Ctrl+J) first.

## Textures

The *Textures* panel holds the brush: a picture, the part of it a face shows, and its scale in texels a metre.

- The **eyedropper** takes all three from a face under the pointer. Taken from the game's wall beside the new one, the brush gives the new surface the same picture at the same grain.
- The list shows the pictures the loaded map uses, as thumbnails, then (after *list every picture of the game*) every picture file of the game's data and the mod by name; *filter* narrows both. A click makes the picture the brush. Drag on the brush's picture to choose the part.
- **Paint** lays the brush on the faces clicked; *lay on the selected faces* on the selection. New shapes take the brush as they are made.
- *fit the part to each face* stretches the chosen part over each face, as the game's own geometry uses its pages. *tile at the density* repeats the whole picture at the brush's texels a metre: right for a picture that is one material; a page made of many small parts repeats as a whole page.
- For the selected faces: *fit*, *lay flat* (at the brush's density), *turn* (a quarter), *mirror u*, *mirror v*, and the arrows that shift the picture a texel.

### Moving the picture by hand

The **Move the picture** tool (**U**, or its button on the strip) slides a picture that stands unevenly. With a model selected, U opens its faces (the model becomes an editable mesh of the mod in its place, as with Tab) and selects all of them; in a mesh it works on the selected faces, and pressing on a face that is not selected selects it.

- **Drag on a face**: the picture slides under the pointer, on all the selected faces together. It moves by whole texels while snapping is on (V held turns that round), or by the *texels a step* of the panel (8, 16, 32, 64: the cells of a picture made of squares).
- **Shift+drag** turns the picture about the point under the pointer (by the angle step), **Ctrl+drag** sizes it about that point.
- The **arrow keys** move it a texel, with Shift eight.
- A drag is one undo step, and the view shows it as it goes.

*The selected faces on their picture* in the *Textures* panel shows the picture with the outlines of the selected faces (the face touched last in yellow). The outline is dragged there the same way (drag: move; Shift: turn; Ctrl: size). Below it: *texels u, v*, *degrees* and *times* with **apply** for an exact amount, **continue across the seam** (the other selected faces take up the picture where the yellow face ends, across the edges they share and on from face to face, so the pattern runs over the seam unbroken) and **reset** (each face straight on its own part of the picture). The part of the picture the brush lays is chosen by dragging on the brush's picture above. The panel shows the texels a metre of the selected face.

The game's map geometry has no colours of its own at the points (it is lit by the map's lights and the flashlight), and neither has a mesh of the mod.

## Models

The *Models* panel lists the models of a map's area file by `<root>/<model>`: choose the map, type a part of a name in the filter, click a model and the Model viewer panel shows it. *place with a click* then puts it where the next click meets the world (Shift keeps placing, Esc stops); *place at the point* puts it on the last picked point. The mod's own models are the `.glb` files of `<mod>/convert/models/` ([assets.md](assets.md)).

A placed model is an entry of the mod's `maps/<map>/world_objects.json` with a `map_model` (a model of a map) or an `item_model` (a file of the mod), exactly as [data.md](data.md) describes; the editor names the object after the model and keeps the short `model` name the engine needs.

## What scripts react to

Under the mod's own lists the *Scene* panel shows **what the map and its scripts react to**, as the running game holds it — the game's data and every active mod's together. Each kind is a layer with a colour (the *Layers* panel has the legend and the switches; the box before a list switches it too) and each thing has a label in the picture:

| Layer | What it shows | Label |
| --- | --- | --- |
| doors and warps (orange) | the trigger of every door and map transition, with a line to where a door of this map puts the player | the event's number and its target map and point |
| event triggers (yellow) | the map's event table: where each event triggers and the shape of the trigger (box, facing point, segment, oriented box) | the handler's name; `[mod]` for an event of `mod_events.json` |
| map points and arrivals (light blue) | every point of the map with an arrow along its heading: the way the player faces when a door puts him there | `point N`, and the doors of this map that lead to it |
| spawn points (red) | where the map's monsters and people start, with their facing | the character and the spawn row |
| scripts: pickups, marks, characters (purple) | what scripts made while the map runs: pickups (`sh.world.pickup_create`), the places a script marked (`sh.world.mark`: its own doors, trigger zones, save points) and the characters in the world | the mark's label and kind |
| camera zones of the map (blue) | the game's camera zones and fixed cameras with their look line, and a mod's as the game runs them | the zone's number and kind |
| collision triggers, rooms of the game, world objects of the map | the boxes that switch collision, the rooms around the camera with their numbers, the map's own objects | |

Doors, events and the scripts' things are on when the editor opens; *within, m* in *Layers* sets how far from the camera they are drawn. A click near a mark selects it (a mark wins over a model standing behind it), as does its row; the *Scene* panel then shows its data — the handler, the flags and the item that gate it, the trigger's shape, the file it comes from and its key there, for a script's mark the script file and line of the call that made it — with *copy point* in both forms and, for a zone, *copy area*.

**What can be changed here.** The things of the mod's own data files are edited like everything else and saved: its camera zones and fixed cameras (`mod_cameras.json`), its rooms (`rooms.json`), its collision, and an event of `mod_events.json` that has a place of its own (`x`, `z`; one that stands at a map point is listed, not moved). The game's own events, doors, points and spawns are read only: a mod changes them with a patch of the map's data ([data.md](data.md#maps)), by hand.

**Places that live in a script.** A story mod often keeps its doors and zones as tables of numbers in `scripts/main.lua`. The editor cannot read a script, but it shows whatever the script tells the engine: a place the script marks with `sh.world.mark(id, {x, z, r, label, kind})` appears in the *scripts* layer when the map loads, with the file and line of the call. Such a mark is read only: with the move tool drag its knob and the mark is shown where it would stand; *copy as Lua* gives the new `x`, `z` (metres, or Q12) to paste into the script. The script is never rewritten. A place the script only compares coordinates with, without marking it, cannot be shown at all: mark it. (The *Placement editor* of the F2 tools, which can also write a moved place back into the script's line, is switched off while the map editor runs, so that the two do not take the same click; *Overlays* brings it back.)

## Rooms

The top bar's room arrows, **PageDown** and **PageUp**, and the *Rooms* panel (the strip's *rooms* button) step through the rooms of the map: the list has every room by number with the map point that stands for it, and the mod's own room rectangles; a click flies the view there. *all rooms* (the default) draws the inside of every room of the map at once, wherever the view is, so the view flies from one to another and a piece of any room can be selected and copied; *only this room* hides the mod's things, the marks and the list rows of every other room and draws the insides as the game does, by the room the player is in. Pieces of the game are selected up to 200 m from the view; a click that selects nothing says why in the status line.

*room* in *Add at the point* makes a rectangle of the map count as a room (`rooms.json`): what the game ties to that room number holds in it — the snow and rain its `particles.json` hides indoors, its sounds, its footsteps. This is how a room built in an empty part of a map gets the atmosphere of the room it is made of; the fog and darkness of a map are the map's own and not set by room.

### Room areas and weather zones

*room* asks the new area's name (`<mod>:<name>`) and its room in a list that says each room of the map in words: its number, where the game has it, and whether it is an interior without snow and rain (`particles.json`) or outdoors; over a building of the mod the list starts at the interior nearest. The selected area's rows in the *Selection* panel rename it, change its room and its four edges; its corners and edges are dragged by their knobs with the snapping in force. Areas are drawn as translucent boxes with their name and number. *no weather here* gives the area a weather zone over the same rectangle.

A **weather zone** (`weather_zones.json`, [data.md](data.md#weather-zones)) decides the weather of a box of the map whatever its room is, and the room number keeps deciding the sounds and footsteps. *weather zone* in *Add at the point* takes two clicks, the zone's opposite corners, and then asks its name and kind: *no weather inside*, *snow here*, *rain here*, *snow and rain here*. The selected zone's rows rename it and set the kind, the edges, the two heights it holds between, whether it is on when the map loads, and the flags it follows (*on while flag set*, *off while flag set*). *add an opening* takes two clicks on the model, the two ends of a window or a door on the zone's wall: from inside a zone without weather the snow outside is seen through its openings and nowhere else. Zones are drawn as boxes in the colour of their kind with their name, openings as yellow frames; the *weather zones* layer hides them. With the weather shown in the editor (the *weather* switch) the zones act at once, before a save.

## Cameras

The game's camera does not follow the player's hand: the map says, place by place, how it behaves. This section first says how that works, with the keys of the mod's file (`maps/<map>/mod_cameras.json`, [data.md](data.md#camera-zones-of-a-mod)), then how the editor's tool sets it up.

### How the game's camera works

A map has a list of **camera zones**. A zone is one record: a rectangle of ground, a box for the camera, and the numbers of its behaviour. While the character stands on a zone's ground, that zone's behaviour is the camera's.

- **The ground the character stands on: `switch_area`**, `[min x, max x, min z, max z]` in metres. The zone engages while the character is on it. It has no height: a zone covers every floor above and below.
- **The box the camera may move in: `road_area`**, the same four numbers. The camera's place is kept inside it, one metre from its sides; a box narrower than two metres holds the camera on its middle line. So a box that is a line is a **rail** the camera rides, and a box that is a point is a **place the camera stands at**. Without the key the box is the zone's own ground.
- **The behaviour: `camera_move`.**
  - `0`, follows behind: the camera keeps behind the character's back, 1.8 m away with `area_size` 0, 2 m with 1 and 2.5 m with 2 or 3, swings round behind him when he turns (a full turn takes a second), and comes closer when he walks out of the box. The streets of the game are such zones.
  - `1`, turns to the character: the camera stays inside its box and looks at him. Its turn is kept between the two directions `fix_angle_x` and `fix_angle_y` (here both are turns about the vertical); the same number twice holds one direction. Inside the box it keeps behind him like a follow camera. With a point for a box this is a camera in a corner of a room that follows him with its look; with a line it rides a rail behind him.
  - `2`, keeps one direction: the camera looks along `fix_angle_y` (the turn about the vertical) tilted by `fix_angle_x` (minus looks down) and never turns. It tries to stand 1.5 m from the character on the side the shot comes from, and is then brought into its box: on a rail it rides along beside or behind him, at a point it is a still picture he walks through.
  - `3` and `4` are the look over the shoulder (the view button) and the camera of a doorway; the game switches to them by itself.
  - Angles are whole numbers, 256 to a full turn (one step is 1.4 degrees): 0 looks towards +z, 64 towards +x, −64 towards −x.
- **The height: `move_y`, `road_min_y`, `road_max_y`**, heights of the world in metres, where up is minus: `road_min_y` is the highest the camera goes and `road_max_y` the lowest. `move_y` `0` keeps the camera about as high as the character's head, inside those two; `1` gives one height that goes from `road_max_y` when he is 7 m away to `road_min_y` when he is next to the camera; `2` is the reverse; `3` lets the camera be anywhere between the two, and with the two equal it is exactly that high.
- **The aim: `watch_offset_y`**, the height of the point of the character the camera looks at, measured from his feet (minus is up).
- **A camera that stands still: `"kind": "fixed"`**, a kind only mods have. It stands at `position` and turns to the character, or with `look_at` to the point the share `follow` of the way from `look_at` to him (0 the point, 1 the character); `projection` is its lens, `cut` makes it cut in and out.
- **Priority where zones overlap: `road_type`.** `2` (an event zone) wins as soon as the character is on its ground, then `1` (an effect zone), then `0` (a road). Among equals the zone whose ground is nearest to him wins, and the zone already in force keeps a small advantage (0.35 m for roads, 0.15 m for events), so the camera does not flicker on a border.
- **Outside every zone** the engine's own follow camera works: behind the character at 2.5 m, as on a wide street.
- **The switch between zones** is a glide: the camera travels from where it is to where the new zone wants it, at the follow camera's speed. `flags` 2 makes the camera cut when the zone engages and 4 when it is left (a fixed camera's `cut` is both); use the cuts where a glide would pass through a wall. The other switches of `flags`: 8 a follow camera never comes round in front of the character, 16 the aim does not rise over the zone's top, 32 the zone engages only with no enemy near, 64 only with an enemy near, 128 neighbouring zones of one kind work as one road.
- **When a zone exists: `story`, `required_flags`, `forbidden_flags`, `enabled`.** A zone with `replaces` stands in the place of one of the map's own zones while its condition holds; `"kind": "off"` switches that zone off.

Camera zones belong to the classic camera. With the third person or first person control style (`control_style` of `config.cfg`) the player turns the camera himself and the zones are not used.

### The tool

Everything is in the *Camera zones* group of the *Map editor* panel and in the rows of a selected zone (*Selection*).

- **A new zone.** *draw a camera zone*, then click two opposite corners of the ground the character stands on (they snap as a floor's corners do; Esc cancels). A window asks the name and the behaviour, one of four presets: *street: follows behind*; *room: from a corner* (the camera stands in the corner of the zone nearest to the view and turns to the character, lower when he is far, higher when he is near); *corridor: along a rail* (a line along the middle of the zone: the camera rides it two metres behind him and looks at him); *fixed shot* (the camera stands where the view is and looks where the view looks, so fly to the picture first). The presets write plain numbers, heights measured from the ground that was clicked; every one of them is in the rows afterwards. *fixed camera* of *Add at the point* makes a zone of the kind `fixed` in one press.
- **The rows** of a selected zone have every key of its record, each with a line saying what it does: the name (rename), the kind, *make it...* (gives the zone a preset's behaviour and keeps its name, ground and conditions), the ground (`switch_area`), the camera's box (`road_area`, *a box of its own*), *take the shot from the view* (the camera stands where the view is), `camera_move`, `area_size`, `move_y` with the two heights and how high over the ground they are, the angles in degrees, `watch_offset_y`, `road_type`, the switches of `flags`, `lens_flare`, `enabled`, `story`; for a fixed camera `position`, `look_at`, `follow`, `projection`, `cut`. A number that is not in the file is shown with the value the game uses. If a record is one the game would refuse, the status line says why at once and the row says so.
- **Handles.** The white knobs are the corners and sides of the ground. The orange ones are the camera's box: corners, sides, and the middle, which moves the box whole (the way to move a rail or a camera's place). The pink knob at the end of the arrow is the direction of a shot: drag it round, hold Ctrl to tilt it. A fixed camera has a pink knob where it stands and an orange one at the point it keeps in the picture; Ctrl drags them up and down. The move, rotate, mirror and duplicate of the editor work on a zone with its box, its camera and its direction, so zones go along with the houses they belong to.
- **What is drawn.** A zone's ground is a blue rectangle with its name, its behaviour and its priority; its camera box is orange, on the ground and at the heights the camera keeps; the shot's direction is a pink arrow. Where two zones of the mod share ground, the shared part is outlined in red with the name of the one that wins there, and the rows list every zone, the map's own too, that covers the selected one's ground. *camera zones* of *Layers* hides them; the *Scene* panel lists them under *Camera zones*.
- **Look through this camera** (in the rows). The player's figure is put on the zone (at the last point clicked inside it, else its middle), the game runs for a moment and the view goes where the game's camera settles: this is the game's own camera code on the zones as they are on screen, saved or not. Click the map to move the figure and see the shot change; *character faces* turns him (a follow camera goes behind his back). The status line names the zone in force, so a zone that loses to another is seen at once. *back to my view* ends it. *Play from here* pressed while it is on starts the game with the character at that place facing that way, so the game opens on the same picture.
- **Copy a zone of the game.** *the game's zones* draws the map's own camera zones (the layer *camera zones* of the map, off at the start); a click on one, or the list under the button, chooses it; the list names each by its number, behaviour, priority, room and place. *copy it to the point* makes a zone of the mod with every number of it, its middle at the last clicked point and its heights moved with the ground; *copy it in place* copies it where it is, for changing the game's own camera with a zone of higher priority. The copy is a zone of the mod like any other.

## Copying from the game's maps

The game's own maps are built of cells, and each cell places models. With *pick the game's own pieces* on they can be selected like the mod's things (a click, the rectangle, or the *game's pieces* list of the Scene panel), and copied:

- *copy into the mod here* makes the selected pieces placed models of the mod, where they stand: the mod's copies can then be moved, turned and sized.
- Ctrl+C takes them into the editor's clipboard; Ctrl+V pastes the group around the last picked point. The clipboard stays while another map is opened, so a piece of one map goes to another: open the first map (the *map* list), copy, open the second, paste. Things of the mod are copied between maps the same way.

A copy is a reference to the game's model (`map_model`), not a file: no game data enters the mod. A piece the cell leans or sizes is pasted upright at size 1.

### Copying a piece of the game into the mod

With the select tool a click on the game's own geometry — a road, a house, a prop — selects that piece: it is outlined, the *Selection* shows its cell and model (`THR00FD/THR7903`), and the status line names it. Shift or Ctrl with the click adds more; a rectangle dragged over the game's map alone takes the pieces in it (one that holds things of the mod takes those). The piece itself is read only. Ctrl+C then Ctrl+V at a clicked point puts a placed model of the mod there; *copy into the mod here* of the *Selection* and *Editor > Copy into the mod where it stands* put the copy exactly where the piece stands. The copy is a thing of the mod like any other: move, turn and size it, and *Faces* (7) makes it the mod's own mesh. Pieces farther than 60 m from the camera are not taken: fly closer.

### Changing a piece of the game: a lawn, a fence, a wall

The game's cells are read only, so a piece of them is changed by putting a copy of the mod's in its place:

1. Click the piece (or take it from *The game's pieces* in the *Scene* panel); *pieces can be selected* of *Layers* is on unless it was switched off.
2. Press *make an editable copy and hide the original*. The piece becomes an editable mesh of the mod standing exactly where the original stands, and the original is put on the mod's list of hidden pieces.
3. Edit the copy ([Meshes](#meshes)) and save. After the save the original is no longer drawn, on this map, in the editor and in the game.

*hide the original only* takes a piece out without a copy. The hidden pieces are the list *Hidden pieces* of the *Scene* panel; deleting an entry shows the piece again after the next save. They are saved to the mod's `maps/<map>/hidden_pieces.json` ([data.md](data.md#maps)). Only the drawing goes: the cell's collision is the game's and stays (add floors and walls of the mod where the copy needs others), and so do the leaves of a tree, which a cell draws apart from its trunk.

## Collision

The *collision floor* tool makes a floor from two clicked corners (a level rectangle the characters stand on, at the height of the first click); the *collision wall* tool makes a wall along the clicked line (nobody crosses it; its `top` is 2.5 m over the lowest clicked point). *foliage glow at the point* in the *Map editor* panel adds the glow of a tree or a bush. Floors are drawn green; a wall is an orange line on the ground with a low band, and stands to its true top only while it is selected.

- Drag the whole thing with the move tool, or its points and edges with the knobs; with snapping or, holding Ctrl, without.
- The *Scene* panel edits the numbers: a floor's height and ground material, a wall's top and each point; `+` adds a point after a row, `x` deletes it.
- A floor is drawn as a translucent surface with its height written on it, and a click on it selects it. Floors, walls and leaves act on the map at once, before a save: what is drawn is what a character would walk on.
- **Ramps.** A floor may slope: its four *corner heights* in the *Scene* panel are edited as numbers (three of them make the plane, the fourth follows; *make level* flattens it). Stairs get one ramp through the edges of their steps, as the game's own stairs are sloped floors. Such a ramp is a rectangle along the world's axes; a ramp turned any other way is a floor of an outline (below).
- **Sides.** Under the corner heights the *Scene* panel has the four *sides* of the selected floor, each the height of the side's middle: dragging one lifts that side and leaves the opposite one, which makes a slope. With *floors that touch the side follow* on, a floor that ends at that side (the other half of a floor cut with the knife) is lifted there by the same amount, so the two stay joined: cut a floor twice and lift the sides between for a step or a slope.
- **The ground probe.** *ground probe* (the *Map editor* panel) shows, round the pointer, a dot every 0.25 m at the height the game gives a character there and a red cross where there is no ground, with the height under the pointer in metres: holes and steps are seen without playing. The automation tool `ground_at` reads the same heights along a line.
- **Floors of any outline.** With the *collision floor* tool, two clicks and **Enter** make a rectangle; three or more clicks and **Enter** (or a click on the first corner, or a double click) make a floor with exactly those corners, each at the height of the point clicked on the model (with snapping on, a vertex, an edge or the surface). Corners that are not level ask once: level at the lowest, the highest or the average, or a ramp through them; the *Collision* panel can fix the answer. A floor that is turned with the rotate tool becomes such a floor too.
- **The Collision panel** (the *Collision* group of the toolbar opens it) has the selected floor's corners and edges. A corner is a white knob: drag it along the ground, or by its green arrow up and down; several are chosen with Shift. The rows set a corner's height as a number, raise and lower the chosen corners by the grid step, take the *height from a clicked point* of the model, add a corner in the middle of an edge (`+`, or the knife **K** on the edge), delete corners, *split* the floor between two chosen corners and *merge* two selected floors that share an edge; *level the whole floor* flattens it, *free its corners* turns a rectangle into an outline. The *material* row names the footstep material from the game's list (a new floor takes the material of the ground under it).
- **A ramp between two edges.** The *Ramp between two edges* tool takes two clicks on edges of the model, the bottom edge of the stairs and then the top one, and lays a ramp from one to the other, whatever way the stairs are turned. Its two side edges are made what *sides of a new ramp* in the *Collision* panel says, *drop* unless changed (*step* leaves them open, *closed* walls them); the ramp made from the faces of stairs (*one ramp (stairs)*) takes the same choice.
- **The game's own stairs.** In the game's cells collision is stored apart from the picture (the `SH_collision` data of `maps/areas/<AREA>.glb`): floor planes with a height and a slope, wall edges that name the floor on either side, and round pillars. A staircase there is one sloped floor plane whose side edges have a floor on one side only, so they are walls for whoever comes from beside the stairs and nothing for whoever walks off them. A ramp with *drop* sides is the same thing: lay one ramp under the treads and leave its two ends *step*.
- **Skirt walls.** A wall that stands under an edge of a floor, from the ground up to that edge, is the *drop* kind of the edge: the engine builds a wall along it whose top follows the edge's two corners (sloped under a ramp's side), stops whoever stands lower and lets the one on the floor walk off. It is the floor's own data, so it moves with the corners. A separate wall is not made for this because the engine's walls have a top only and reach down without end: a wall with a bottom would block nothing more. *skirt walls* in the panel makes the sides of the selected ramp *drop*, and of a level floor the edges that have ground more than a step (0.5 m) lower beside them (the free edges of a landing).
- **Collision snaps to collision.** A corner (or an edge's middle knob) of a floor dragged near a corner or an edge of another floor of the mod goes onto it in x, z and height, and near a point of a wall in x and z; a cyan knob names what took it. This does not need the snapping modes; hold **Alt** to drag without it. *sit on the floor below* gives the chosen corners (with none chosen: the lower end of the ramp) the height of the other floor under each, and *match heights with the neighbour* gives them the height of another floor's border within 25 cm (a corner within 5 cm of the neighbour's corner goes onto it), so a ramp starts and ends exactly level.
- **Small mismatches.** With the ground probe on, every floor corner that almost meets another floor is marked pink with the step and the gap in millimetres (a step under 5 cm, a gap under 3 cm): the places where two floors were meant to meet and do not. A corner that floats or sinks less than 5 cm at the floor it stands on (the foot of a ramp not quite on the ground) is marked the same way.
- **Edges: step, drop, closed.** Every edge of an outline floor has a kind in the panel, drawn on the floor: *step* (plain), *drop* (orange, with ticks pointing down) and *closed* (red, drawn standing). A drop is an edge a character walks off and falls from, but is not lifted onto from below; a closed edge lets nobody through either way.
- **Walls.** A wall is a chain of points, each a knob. The knife **K** on its line adds a bend; *extend from its end* (or *its start*) continues the chain by further clicks until **Enter**; a row's `x` deletes a point, *split here* cuts the chain in two, *join with another wall* joins it to the wall whose end is clicked next. An end dragged onto another wall's end snaps to it and the two then share the point: dragging it moves both. The *Meet* tool moves a whole thing (a wall, a floor, a model) so that a clicked corner of it lands on a clicked corner of another. A wall has a `top` and reaches down without end; it blocks from both sides.
- *Walk here* plays from the clicked place, to try a floor at once.
- They are saved to the mod's `maps/<map>/mod_collision.json`.

How a character meets floors and walls: only walls stop him; a floor never does. Of the floors under him the highest counts. A floor up to 0.5 m higher than where he stands is a step he walks onto, and one up to 2 m higher still lifts him onto it; above 2 m it is ignored, so an upper storey over his head does not pull him up. That is why a platform he is not to climb from below needs a *drop* or *closed* edge, which puts a wall there.

Walking off an edge he keeps going: when the floor beyond is less than 0.65 m below he just steps down, and when it is lower he falls and lands on it. A wall stops whoever stands at or below its top, so a wall whose top is at the upper floor's height (what *drop* makes) stops only the one below: a ledge to jump down from. The engine has no wall that starts above the ground and no edge that is climbed with an animation.
- **Collision from the model.** Select a placed model (or several) and press *collision from the model...* in *Selection*: floors, stairs, walls and columns are found on its faces and shown on the model before anything is made, and you choose which of them become collision. Everything found is drawn in colour by kind - floors green, ramps and stairs blue (their *drop* edges orange), walls pink, columns yellow - with a dot in the middle of each piece. The *Collision* panel lists the pieces by kind with their size and height. A click on a piece in the picture - anywhere on a floor's or ramp's polygon, on a wall's line or the strip under it, on a column, or on the dot - switches it off and on; with pieces behind one another the nearest to the camera is taken, the piece under the pointer is lit (its row in the list too) and a piece switched off stays, in grey, to be clicked on again. Held and swept, the left button gives every piece it passes the state the first one took. While the preview is open a left click selects nothing and starts no drag (Alt still turns the view, the right button still flies). A tick per kind switches a whole kind, *select all*, *deselect all* and *floors only* are one click, and a tick in a row switches one piece (the row under the pointer is lit in the picture), and *will be made* counts what is ticked (the game takes any number of pieces). *make the collision* makes only the ticked pieces, in one undo step, as ordinary floors and walls that are selected and edited like the ones drawn by hand; *cancel* drops the preview. No numbers are needed; *fine tuning* holds them for the model the defaults do not fit (*tolerance*: how far an outline or a wall line may leave the faces, more gives fewer pieces; *steepest ground*; *least floor*; *join thin walls*: one line for the two faces of a partition; *a flight of steps as one ramp*; the *drop* edges; floors no walk reaches). In the mesh editor the same works on a part: select faces and press *find floors and walls...* under *Collision of the selected faces* - only those faces are read. How the faces are read: faces a walker can stand on are joined into flat pieces, each a floor with the outline of the piece and the heights of its corners; a sloped piece that climbs more than a step is a ramp; a flight of at least three steps of a regular rise becomes one ramp that joins the two floors it connects: its foot is the foot of the first riser at the height of the floor below, its head the top of the last riser on the edge of the floor above, at that floor's height, so there is no step left at either end (the count shown is the risers; the plane passes under the front of each tread and over its back by a riser at most, as the game's own stairs do; with no floor of the same model at the foot the first riser is taken to be like the others, and with nothing higher behind the last tread that tread stays a floor and the ramp ends at its front); the sides of ramps and the edges of raised floors over lower ground are *drop*. Walls are found by cutting the model level a step (0.5 m) over each floor: what stands higher than a step beside a floor becomes a wall line with the top of the faces it came from, a column a short closed line, while a riser between two treads, a kerb and the beam over a doorway are left out, and so are tiny pieces, undersides (a face with another close over it) and floors no walk from the largest floor reaches (roofs, table tops). The things are named after the model (`<model>_auto_floor_1`, `..._auto_stairs_1`, `..._auto_wall_1`, `..._auto_column_1`): *update the collision of this model* finds them again and makes the same choice as the last time (the kinds and the pieces switched off are remembered while the editor runs; after a restart the kinds are taken from what the model has) in place of the earlier set; made from selected faces, only the earlier pieces lying where the new ones lie are replaced. A floor or wall with *keep it on update* pressed in the *Collision* panel (its name turns to `<model>_kept_...`) stays as edited, with no new one made in its place. The engine does not collide with the model's triangles themselves: its movement, ground and ray code works on the cells' floors and wall lines in fixed point, the same on every player's machine, so collision stays this data; a cell holds as many floors and wall lines as are made. A wall has no bottom, so a wall of an upper storey also stops whoever walks under it: make two-storey models floor by floor.
- **From a mesh.** With faces of a mesh selected, *Collision of the selected faces* in the *Mesh* panel makes collision of them: *one ramp (stairs)* lays one sloped floor under the selected treads (or the whole staircase), from the floor at the foot of the first step to the landing at the top, as the game's own stairs are (a character does not step up onto a lip, so a ramp over the step edges, or a level floor per step, could not be walked); *a floor per level face* makes a level floor from every level face (a rectangle over the face's box, at its height); *walls from upright faces* makes a wall along every upright face, as tall as the face; *make floors and walls* does the last two at once. They are ordinary floors and walls of the mod afterwards: the mesh and its collision are not tied, so after reshaping the mesh delete them and make them again.

## Saving and backups

*Save* (Ctrl+S) writes the files that changed, of every map edited in this session, and reads them into the running map (the map loads again in place and the editor comes back with the camera where it was). The files are the mod's own, in the engine's formats: `maps/<map>/world_objects.json`, `mod_collision.json`, `mod_cameras.json`, `rooms.json`, `hidden_pieces.json` and `mod_events.json`. Keys the editor does not know, `description` keys and the order of the records are kept as the author wrote them.

**Nothing is overwritten without a copy.** Before a save writes, every file it is about to replace is copied to `<mod>/.editor_backups/<date_time>/` with its path below the mod kept. The newest 20 backups stay (the *kept* field of the *Backups* section changes the number). *Backups* lists them; *Restore* puts a backup's files back, after backing up what they replace, so a restore can itself be taken back. The mod loader, the mod importer and the multiplayer mod packer pass by folders whose name starts with a dot, so the backups are never loaded or sent.

A changed mesh is saved with the rest: its `.glb` and its `.mesh.json` in `convert/models/<mod>/`, the files they replace copied to the backup first like any other.

**Meshes nothing uses any more.** A combine, a separation or a rename can leave a mesh's files without a model. A save moves such files — meshes the editor made (they have a `.mesh.json`) that no file of the mod names and no map being edited places — to `<mod>/.editor_backups/<date_time>/unused/`, and does the same in the *Sync to* folder; they are never deleted and such a backup is never pruned. *Unused files...* (the *Map editor* panel, the *Editor* menu) lists every model file below `convert/models/` that nothing names — no map's objects, no item or character data, no script, not `mod.json` — with its size, date and the reason; a click on a row shows the model in the *Model viewer*. The editor's leftovers are checked; files the editor did not make, or whose name a script could build or a generator of the mod makes, are listed apart as *not sure* and unchecked. *clean the checked* moves the checked ones to the same `unused` folder; *Backups*, *restore* puts them back where they were.

*Reload* drops the unsaved edits and reads the mod's files again.

### Where a save goes

The *Map editor* panel shows the full path of the folder being saved to. It is the folder the game loaded the mod from: started with `--mod my_mod` that is the copy in the game's `mods/`, started with `--mod /path/to/my_mod` it is that folder, wherever it is.

**Sync to.** When the mod is worked on in one folder and played from another (a working copy in a repository, an installed copy in `mods/`), write the other folder into *sync to*: after every save the files just written are also copied there, with their paths below the mod kept, and what they replace there is first copied to that folder's own `.editor_backups/`. The path is remembered by mod in the editor's settings (`map_editor.json` beside the game), not in the mod. Only what a save writes is copied; the rest of the two folders is not compared.

**Files a generator writes.** A mod may build some of its files with a script of its own (a house assembled by a Python script, say). An edit of such a file is lost the next time the script runs, so the script should mark what it writes, and the editor then warns: *"<file> is generated by <script>; regenerating will overwrite your edits"*. The mark is the top-level key `"generated_by": "<the script's path>"` in a JSON file, and for any other file (a `.glb`) a one-line text file beside it named `<file>.generated_by` holding the script's path. *detach* takes the mark out (the key with the next save, the side file at once, backed up first): the file is the editor's from then on, and the generator must no longer write it — the editor does not change the script.

## Play from here

*Play from here* saves what is not saved, puts the player on the last picked point (or under the camera), facing the way the editor's camera looked, and lets the game run on the map as it is on the screen: collision, objects, meshes, cameras, rooms and weather zones. The status bar says what was started (`playing from x y z with N floor(s), M wall(s) of the mod`). Where the point has no floor the game is not started and the status bar says so, instead of playing from somewhere else. While *look through this camera* is on ([Cameras](#cameras)) the play starts with its character instead: at the previewed place, facing the previewed way. There is no limit on how much collision a place holds. Only a height further than 128 m from the map's zero or a slope over 8 m a metre is held at that, and named there in capitals (*COLLISION NOT AS DRAWN*), on *Save* too. F2 comes back to the editor.

## Console

`mapedit <tool> [key=value ...]` runs one of the automation tools from the console or a `--console-script`: `mapedit place_model map=map1_s00 cell=SC0103 model=BOX1_FAR position=17,-0.15,57.5`, `mapedit add_wall points=16,55/19,55/19,58 top=-2.65`, `mapedit save`. A value is a number, a word, a list (`1,0,2`) or a list of points (`0,0/1,0`). The answer goes to the log.

## Automation: an assistant drives the editor

`--mapeditor-mcp` starts a [Model Context Protocol](https://modelcontextprotocol.io) server inside the editor, so an AI assistant (or any program) can look at the scene and edit it through the same actions as the panels: what it does is on the same undo list, is saved by the same save and gets the same backups.

- The server listens on `127.0.0.1` only (port 8765, or `--mapeditor-mcp=<port>`), at `http://127.0.0.1:8765/mcp` (the protocol's Streamable HTTP transport: one JSON-RPC message a POST). It is off unless the argument is given, refuses a request whose `Origin` is not a local page, and is not reachable from another machine.
- Its tools read and write nothing but the chosen mod's files, through the editor's save, and the picture of the view in `<mod>/.editor_work/`.
- Both shapes of the protocol are served: revision 2026-07-28 (no handshake, every request names its version) and the earlier ones that open with `initialize`.

A client is configured with the URL. For Claude Code:

```
claude mcp add --transport http silent-hill-map-editor http://127.0.0.1:8765/mcp
```

or in a client's JSON configuration:

```json
{
  "mcpServers": {
    "silent-hill-map-editor": { "type": "http", "url": "http://127.0.0.1:8765/mcp" }
  }
}
```

Start the game with `--mapeditor --mod <mod> --mapeditor-mcp` first: the server lives as long as the game runs.

| Tool | What it does |
| --- | --- |
| `get_scene` | the map, the mod, every thing of the mod on the map with its key, the selection |
| `list_maps`, `open_map` | the maps; loads another one |
| `choose_mod` | the mod to edit |
| `list_models` | the models of a map (`filter`, `limit`) |
| `list_pieces` | the game's own pieces of the loaded map (`near`, `radius`, `filter`) |
| `place_model` | a new placed model: `map` + `model` (+ `cell`), or `file`; `position`, `rotation`, `scale`, `mirror` |
| `set_transform`, `translate`, `rotate`, `scale`, `mirror`, `duplicate`, `delete` | edits of things by their keys (or of the selection) |
| `copy`, `paste` | the editor's clipboard, across maps |
| `add_floor`, `add_wall`, `set_points`, `set_number` | collision: a floor, a wall, their points and numbers |
| `select`, `get_bounds`, `raycast` | the selection, the boxes of things, where a ray meets the map (a floor's height at a place) |
| `set_camera`, `set_view_options`, `screenshot` | the view: a position or an axis view, the switches, a picture of the view as an image |
| `save`, `undo`, `redo`, `list_backups`, `restore_backup`, `play` | the same as the buttons |
| `make_unique` | the models of `keys` get a copy of the mesh they share with other objects (`name`; `each`: one copy for every key) |
| `unused_files` | the model files nothing in the mod names, each with size, `sure` and the reason; `clean` (files) or `clean_sure` moves them to the backup's `unused` folder |
| `set_tool`, `finish_shape` | the tool of the window; Enter for a tool of several clicks |
| `mesh_new`, `mesh_from_model` | a new editable mesh; an editable copy of a placed model or of a piece of the game's map (`name`: the name of the mesh, a suggested one when left out; `mesh_edit` takes it too) |
| `mesh_edit`, `mesh_get` | opens a mesh and selects parts of it; its points, faces, texture coordinates and pictures |
| `mesh_op` | one change of a mesh: `add_polygon`, `add_quad`, `add_box`, `add_plane`, `add_stairs`, `add_wall_strip`, `translate`, `rotate`, `scale`, `extrude`, `split_edge`, `split_face`, `merge`, `weld`, `subdivide` (`faces` or `all`, `cuts`), `loop_cut` (`edges`, `t`), `poke` (`faces`, `at`), `flip`, `delete`, `double_sided`, `set_texture`, `paint`, `uv_fit`, `uv_planar`, `uv_transform`, `uv_move` (`texels`, `degrees`, `scale`, `about`), `uv_continue` (`from`), `uv_reset`, `undo`, `redo`; parts are named by `faces`, `verts`, `edges` (pairs of points) or `all` |
| `mesh_clip` | faces between meshes and cutting: `copy`, `cut`, `paste` (`at`; with no `key` a new mesh), `duplicate`, `separate`, `merge_into` (`target`: the placed model whose mesh takes the faces), `rename` (`name`), `join` (`keys`); `name` names the mesh `separate`, `join` or a conversion makes, `crop_box` (`lo`, `hi`), `crop_plane` (`point`, `normal`) |
| `list_textures`, `eyedropper`, `set_brush` | the pictures of the map (and of the whole game with `all`); the brush from a surface, or by name |
| `list_markers` | what the map and its scripts react to (`kind`: door, event, point, spawn, live, camera, collision, room, object; `filter`); each with a key `map:<kind>:<n>` that `select` takes, its place, its area or radius, and for a script's mark the call that made it |
| `list_rooms`, `room` | the rooms; fly to the next or the previous (`step`), show one alone (`isolate`, 0 for all) |
| `hide_piece` | takes a piece of the game's cells out of the picture; with `copy: true` an editable mesh stands in its place |
| `add_camera`, `add_room`, `add_event`, `set_triple`, `look_through` | a camera zone or a fixed camera, a room rectangle, an event of the mod; a camera's `position` or `look_at`; the view through a fixed camera |
| `add_camera_zone`, `set_camera_zone`, `list_game_cameras`, `copy_game_camera`, `preview_camera` | a camera zone from a preset (`street`, `room`, `rail`, `shot`) over two corners; any keys of a zone's record (boxes, numbers, `kind`, `cut`, `enabled`, `story`, `clear` takes keys out); the map's own zones; a copy of one in the mod, moved to a point; the look through the game's camera for a character at a point (answers the zone in force, the camera's place, turn and tilt; `end` puts the view back) |
| `collision_from_faces` | collision from faces of a mesh (`key`, `faces` or `all`); `what`: `ramp` (one sloped floor for stairs), `floors`, `walls`, or both when left out |
| `collision_from_model` | collision read off the faces of placed models (`keys`, or the selected ones; `selected_faces: true`: off the faces selected in the open mesh, `all_faces: true` selects them all first): counts and shows it, and with `apply: true` makes it in place of what the model gave before; the kinds made: `floors`, `ramps`, `walls`; `stairs`, `drop_edges`, `unreachable`, `tolerance`, `max_slope`, `min_area`, `thin_walls` |
| `ground_at` | the height of the ground a character gets at `from`, or at `steps` along the line to `to`; a row without `y` has no ground |
| `snap` | the snapping switches (`grid`, `vertex`, `edge`, `face`, `pixels`, `weld`), the seams overlay (`seams`, `tolerance`), the depth of the overlays (`through_walls`, `xray`, `mesh_through`, `back_faces` 0..2), the handles (`handles_at` 0..2), `show_cursor`, `keep_texture` and the grid's height (`grid_y`, `grid_follows`); `op`: `drop_to_floor`, `align` (`axis`, `mode`), `corner_to_corner` (`from`, `to`, `within`), `match_edge` (`key`, `edge`, `a`, `b`), `seams` (the counts for `key`) |
| `mods` | the mods found and the one edited; `action`: `new` (plan a new mod), `rename` (`id`, `name`) |
| `story` | the story the map is held in, the start commands, whether Play holds the map's events |
| `save_target` | the folder saved to, the second folder (`sync_to`), the files a generator writes (`detach`) |

Units are the data's: metres, y down (a point one metre up is `y = -1`), degrees. The points of a mesh are in the mesh's own space: add the position of its placed model for the world. A key is `<kind>:<name>` as `get_scene` gives it (`model:Ed_BOX1_FAR_1`, `wall:my_mod:wall_1`).

## What the editor does not do yet

- Colours at the points of a mesh: the engine's map geometry has none, so there is nothing to edit.
- A bevel and boolean operations. The knife cuts along the straight line between two clicks as the camera sees it; where that line leaves the mesh (a hole, another model) the cut stops.
- A collision floor is a rectangle along the world's axes with one plane: it is not turned, and a floor of another outline is made of several.
- Unwrapping a whole shape onto a picture in one piece: the coordinates are laid face by face (fit, or flat at a density).
- *Layers > the saved view* (`set_view_options saved_view=true`) shows the map's own objects as the game draws the saved files, in place of the document: the way to compare what is edited with what the game will show.
- A mesh with a `scale` other than 1 or a mirrored one is edited as if it had none; keep editable meshes at scale 1 and size their points instead.
- Changing the game's own doors, warps, events, map points, spawns and pickups: they are shown and their data can be copied, but a mod changes them with a patch of the map's data written by hand. The editor makes and moves only what lives in the mod's own files.
- Rewriting a script: a place a script keeps is shown (when the script marks it) and can be dragged for a preview, and the new numbers are copied by hand.
- Paper map marks, and fog or darkness by room.
- Hiding the game's cells outside the isolated room, and hiding a piece's collision or a tree's leaves with the piece.
- The overlays are hidden behind the world by a coarse picture of its surfaces (a cell is four pixels) made of the map's pieces and the mod's models: a line shows a few pixels past an edge, and characters, doors and other moving things hide nothing.
- Snapping to a surface puts the grabbed corner on it and does not turn the moved thing to the surface's normal. Whole things line up by their boxes; points of a mesh are not lined up by a command.
- A lasso; the selection rectangle takes things by their middle point (faces by their middle, edges by both ends).
- At most 960 placed models of the mod are drawn at once, the nearest ones (editable meshes are not counted).
