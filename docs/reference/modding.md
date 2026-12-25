# Mod packs

Status: format version 1, implemented in `runtime/hle` (`hle/ModPack.h`, `src/ModPack.cpp`) and wired into the game
runtime at startup. Tests: `runtime/hle/tests/mod_test.cpp`. Design background:
[level editor proposal](../proposals/level-editor-and-multiplayer.md) (edits ship as SRSC entry overrides, the ISO is never modified).

A mod pack is a **folder or a `.zip`** that replaces or patches entries of the game's SRSC resource files at load
time. Nothing on the disc image is touched; the packs live beside the game in `mods/` and apply to the player's own disc.

## Pack layout

```
my_mod/                    (or my_mod.zip; a single top-level folder inside the zip is accepted)
  mod.toml                 (or mod.json)
  overrides/
    INTERFCE.TXD/0040_97_0.bin       whole-entry replacement
    LEVEL1A.LVL/0100_12_x.bin
    INTERFCE.XDB/text.ini            localised text patches (type 0x400 entries)
    LEVEL0RO.SDB/subtitles.ini       sound-descriptor subtitle patches (type 0x302)
```

`overrides/<FILE>/<type>_<id>_<sub>.bin` is the same layout as the dev override folder (`DRAKAN_OVERRIDES`,
[ui-prompts.md](ui-prompts.md#2-file-formats)): `FILE` is the resource file name without directories (case-insensitive,
for example `INTERFCE.TXD`, `LEVEL1A.LVL`), `type` is hex, `id` and `sub` are decimal, `sub` may be `x` (any sub id; an
exact sub id wins over `x` within one pack). The file content replaces the entry payload verbatim.

`overrides/<FILE>/text.ini` patches the localised strings of `.XDB` text entries, one `<id>[.<lang>] = text` per line
(`lang` = `en de fr it es` or `*`, default all; `;` and `#` start comments; escapes `\\ \n \r \t`; write the game's
glyph escape `\033` as `\\033`). Same syntax as the dev override folder.

`overrides/<FILE>/subtitles.ini` patches only the text of an SDB sound descriptor (type `0x302`), one
`<id>/<sub> = text` per line (decimal, exact sub id; for example `48/4 = Пора нам покинуть это место.`). It uses the
same comments, escapes and `encoding = utf-8` directive as `text.ini`, and the same pack glyph map. The descriptor's
name, flags, sound fields, id/sub and total size stay unchanged. UTF-8 lines with an embedded NUL, malformed UTF-8 or
an unmapped character are skipped and logged. For the proven descriptor layout (4-aligned text end and exactly 12
bytes of tail), the runtime increases the u16 text capacity by 12 and consumes that tail in place; the entry size and
following data do not change. One byte is reserved for NUL, a cut never splits a `\ooo` glyph escape or a
`\<seconds>` page delay, and every cut is logged. Other layouts are skipped rather than overwritten.

**Translations (issue #9).** By default `text.ini` values are game bytes as written (Windows-1252 / Latin-1). A line
`encoding = utf-8` anywhere in a `text.ini` makes that file UTF-8 (a BOM is fine; `raw`, `cp1252`, `latin-1` keep the old
behaviour; the directive is not a text key, so two packs declaring it do not conflict). Each character is then turned into a
game byte:

1. through the pack's glyph map `overrides/INTERFCE.TXD/glyphs.ini` (next to the font overrides `0040_96_0.bin` /
   `0040_97_0.bin`; one map per pack, it applies to every `text.ini` of the pack and to both fonts, because the same string can be
   drawn with either font and both share the glyph order);
2. else ASCII, Latin-1 `U+00A1..U+00FF` and the Windows-1252 punctuation the fonts have (`U+2019` etc.) map to themselves,
   no-break space becomes a space;
3. else `?` (counted in the log line `override: <FILE>/text.ini: utf-8, N line(s), glyph map M entries, U unmapped, ...`).

A pack may set top-level `menu_language = "russian"` in `mod.toml` (or `mod.json`) to translate the modern host-drawn
title, pause, inventory and save menus. Supported names are `english`, `german`, `french`, `italian`, `spanish` and
`russian`; an empty or unknown name keeps the disc language. Later loaded packs override earlier ones. When a pack also
ships `glyphs.ini`, host screens read guest text back through its inverse map, so item names, objectives and dialogue
shown by the modern UI remain Unicode text instead of raw game bytes.

The result is cut to **255 bytes** (the 256-byte line buffer from the issue; not traced in the guest code), never inside a
`\ooo` escape, and each cut is logged. `glyphs.ini` lines are `<char> = <glyph index>` with `<char>` one UTF-8 character or
`U+XXXX`, for example `U+0416 = 125` or `Ж = 125`. The glyph index is the cell order of the font texture, defined in
[ui-prompts.md section 1.1](ui-prompts.md):
0..93 = `!`..`~`, 94..188 = Latin-1 `0xa1..0xff` (`index + 0x43`), 189..223 = the special table (223 = last button picture;
indices 216..223 exist only in font 97). Index 202 is unreachable and rejected; the control-code glyphs and the backslash glyph
are written as 3-digit escapes automatically (`\027`..`\037`, backslash `\134`). Converting from game bytes: index = byte - 0x21
for `0x21..0x7e`, byte - 0x43 for `0xa1..0xff` (byte `0xC0` = index 125). A font replacement must keep one marker per cell in that order, so a translation
draws its letters into existing cells (Latin-1 accents it does not need, or homoglyphs: Cyrillic `А В Е К М Н О Р С Т Х а е о р с у х`
can point at the Latin cells). Only 224 cells are reachable, so two translations that need different extra letters still compete
for the same cells. SDB subtitle text is not covered by `text.ini`; use `subtitles.ini` as described above.

To place letters without guessing, run `python analysis/scripts/font_cells.py INTERFCE.TXD build/font-cells`
on your extracted file. It writes per-font CSV (`index,x,y,width,stored_y`) and JSON (including raw marker colour,
height/pitch and line counts). It also accepts a raw `0040_96_0.bin` / `0040_97_0.bin` override to verify its layout.
The coordinates are upright; the raw texture rows are bottom-up. See the corrected scan rule and coordinate details in
[ui-prompts.md section 1.1](ui-prompts.md).
The height/pitch ruler is **vertical**, row 0's normal glyphs count, and each row's final marker is only a boundary.

Loading cost: every member of every enabled pack is read once at start-up (in parallel; the log line
`mods: pack files installed in N ms` reports it) and the files a pack replaces or rebuilds stay in memory for the
session (`docs/journal/2026-11-12/perf-loading-hitches.md`). A pack file is only held open during that read.

## Whole files, new entries, custom levels (format 1)

```
my_mod/
  mod.toml                          levels = ["Level 9X - My Map"]     (top-level key, see below)
  files/ENGLISH/LEVELS/LEVEL9AP/LEVEL9AP.LVL    whole file, served as if it were on the disc
  files/ENGLISH/LEVELS/LEVEL9AP/LEVEL9TS.TXD
  overrides/LEVEL1NA.LVL/0020_0_0.bin           entry override of a .LVL (now applied, see below)
  new/RESOURES.ODB/0102_16630_11521.bin         a new SRSC entry added to an existing container
```

* **`files/<disc path>`**: the path after `files/` is mangled like every game path (`Level 9X - My Map` and `LEVEL9AP` are
  the same folder), so long names, `ENGLISH/...` and `/` or `\` separators all work. A path without a language folder lands
  in the running language tree. An existing disc file is **replaced**, an unknown path is **added**; a later pack
  replacing an earlier pack's file is reported as a conflict (`mods: conflict: file ...`) and wins. The bytes live in
  memory (`IsoFs::addMemoryFile`), so the guest sees a normal file: open size, read, seek and its SRSC index parse like on
  disc. Languages are separate trees: pack files for `FRENCH` are ignored in an English run.
* **Checks**: files with an SRSC extension (`.LVL .MOD .TXD .ODB .ADB .SDB .XDB .VDB .SSD .RRC`) must have a valid SRSC
  header and index, else `mods: ...: is not a valid SRSC container ..., file rejected`. Replacing an existing container:
  an entry that is larger than the 0x40800 whole-entry request limit where the original entry was not is rejected
  (`... past the 264192 byte whole-entry limit of the resource loader (original N bytes); file rejected`, the disc file
  stays). New files with such entries log a warning only (level data of that size is streamed in chunks). Pack files over
  256 MiB (`ModLimits::maxWholeFile`) or empty are rejected at load. The guest's 64 file slots count simultaneously open
  files, not files on the disc.
* **`overrides/<FILE>/...` for `.LVL` files** (the editor's export) are now applied. The guest reads `LEVELxx.LVL` with plain
  0x1201 file reads, so the file service rebuilds the container when a pack overrides one of its entries
  (`ModManager::installFiles`, `patchSrsc`): entries that fit are patched in place with the index size updated, larger ones
  are appended and the index is rewritten at the end. Overrides of containers read through 0x1202 (`TXD`, `XDB`, ...) are
  still applied per request.
* **`new/<FILE>/<type hex>_<id>_<sub>.bin`** adds an entry (sub must be exact, no `x`). `FILE` is a file name without
  directory (`RESOURES.ODB`); it is added to the file of that name in the running language tree, which is rebuilt like above.
  The language trees are not identical: `LEVEL1ON.ODB` (Level 1 - Common) has 582 class records in English, 578 in German
  (4 English dialogue classes missing, id 2356 added), 585 in Italian (2352, 2355, 2356 added) and 583 in Spanish (2352
  added); every other ODB matches. A new class id that a language tree already uses loses to that tree's own record, so
  the OotF converter starts new ids 16 above the English maximum (`LANGUAGE_ID_MARGIN`).
  The entry is then an ordinary member of the container for 0x1202 requests. An existing `(type,id,sub)` is replaced.
* **Custom levels**: list the level names in the manifest, `levels = ["Level 9X - My Map"]` (top-level key, also
  `"levels": [...]` in mod.json). A name must be 1 to 80 printable ASCII characters without `\ / : * ? " < > | ;`
  (`validLevelName`; a refused name is skipped with a log line only, and the editor's `validateModMeta` rejects it
  before export). The name is the `LEVELLST.TXT` title: the game opens
  `\Levels\<Name>\<Name>.lvl`, so ship the files with `files/ENGLISH/LEVELS/<mangled name>/<mangled name>.LVL`
  (the mangler keeps 6 characters and the last 2 of an over-long name, `Level 9X - My Map` -> `LEVEL9AP`). The level also
  loads `<Name>_splats.{db,odb,txd,adb,mod,sdb}` -> `LEVEL<first 6>TS`-style names, i.e. `LEVEL9TS.DB` and
  `LEVEL9TS.TXD` for any name that mangles to `LEVEL9..` (the clone test copied Level 1A's `LEVEL1TS.*` under that name;
  missing optional files log `not found` and the game continues). The LVL's dependency table (type 0x0000) decides which
  ODBs the level pulls in, so a clone of an existing level works with no extra files. A level is only registered when
  its LVL exists on the merged disc. `LEVELLST.TXT` is rebuilt (original lines plus one CRLF line per level, no duplicates)
  and served to the game; a list the game reads once at start therefore contains the new level.
* **Level copies** (what the editor's "copy a level" exports): the manifest also carries
  `level_copies = ["City Copy = Level 1D - City of the Damned"]` (`Title = disc level`, top-level key), reported as
  `ExtraLevel::copyOf`. The runtime only uses it to name the copy's exits like the source's (`drakan_levelchange`
  `registerLevelCopy`). The copy's folder must hold the splat files under **both** names: `<copy>TS.*` (6 characters of the
  mangled copy title + `TS`, what the New Game redirect of a play test asks for) and `<source>TS.*` (`LEVEL1TS.*`: the LVL's
  dependency table still says `<source level>_splats`, which is what the game opens when the copy is entered through an
  exit). A missing `.DB`/`.TXD` there crashed the load (journal 2026-11-01/level-copy-campaign.md).
* **Levels shown at their own aspect**: `level_aspect = ["Level title = 4:3"]` (top-level key; `W:H` or a number
  between 1 and 4). While that level is loaded the game renders and shows its world at that aspect instead of the
  window's (pillarboxed when the window is wider; never wider than the player's own setting). For levels whose cut scenes
  frame flat pictures; the OotF converter writes it for the "Ruined Village Book" (`reference/widescreen.md`).
  `"Level title = 4:3 fill"` fills a wider window instead of leaving bars: the level's authored width fills the window and
  the top and bottom of the authored picture are cut, at most down to a 16:9 picture (a quarter of a 4:3 level's height);
  a 21:9 or 32:9 window shows that 16:9 picture with bars. A 4:3 window is the same either way. The OotF converter writes
  plain `4:3` unless it runs with `OOTF_PICTURE_FILL=1`.
* **Wide terrain chunks**: `terrain_chunk_textures = 32` (top-level key, 1 to 32): the pack's terrain chunks list more
  textures than the disc's 9, so the runtime reads chunk records in its wide layout (`drakan_terrain_chunks.cpp`) for
  every start with the pack enabled, whatever `[general] terrain_wide_chunks` says. The OotF converter writes it with
  `DRAKAN_TERRAIN_CHUNKS=wide` ([journal](../journal/2026-11-14/ootf-wide-chunks.md)). An exe without the wide layout
  hangs on such a pack. A pack can mix levels converted with either texture limit. The manifest declares the largest
  limit in use. Wider chunks reduce draw calls on crowded terrain, and they can increase GPU work at the ground texture
  fade distance. See the [Order of the Flame comparison](../journal/2026-11-19/ootf-terrain-performance.md).
* **One-way exits**: `one_way_exits = ["Level title @ x, y, z"]` (top-level key; the exit object's position, matched
  within 64 units). When the level-change save of such an exit is written (the player said yes on its save screen), the
  exit is closed in that save (instance flag `0x4`, what message `0x1002` sets), so the level restored after the next
  one never offers it again; a player who backs out of the save screen keeps it. The runtime's arrival guard is not
  applied to these exits (only scenes and boxes of the pack touch them). The OotF converter writes it for the church
  stair to the Ruined Village Book, whose exit is a point fired by its scenes and a re-offer box at the foot of the stair
  (formats `ootfexitseq.ts`, `drakan_exit_guard.h`, journal 2026-11-13/ootf-book-skip-and-reload.md).
* **Pointing an exit at a copy**: an exit's destination is a level XDB string, `Levels\<name>\<name>.lvl`; override it with
  `overrides/LEVEL1ON.XDB/0400_<id>_1.bin` (text in all language slots) and the game's own transition loads the copy by that
  path, no runtime table involved. The string is shared by every exit that uses it; the editor's exit picker therefore
  offers "Only this exit" (default): it adds a **new string** to the level XDB for that one exit and points the exit
  object's own `Transition To...` parameter at it (string id in the offset half of the dword, length 0, exactly like the
  class default), so the other exits of the class keep the shared string.
* **`ModManager::extraLevels()`** (valid after `installFiles`) returns `std::vector<ExtraLevel>{name, modId, path,
  listIndex}` for menus (std-only API). `ModManager::status()` entries gained `files`, `added`, `levels` counters.
* Order of work in `installFiles`: whole files, then entry patches on the resulting files (so a pack can ship a file and a
  later pack patch it), then `LEVELLST.TXT`.

* **`maps/*.ini`** (directly in `maps/`): multiplayer map and game mode definitions, see netcode.md "Multiplayer maps" and
  "Custom game modes" (`[mode <id>]`: teams and their names / colours, lives and last one standing, score, time and point
  limits, points per kill / death / team kill, respawn delay, spawn protection, pickup respawn, extra starting items, allowed
  weapons, capture / hold objectives). The editor's Multiplayer Map > Modes tab writes them; the game lists a pack's modes on the
  Host page's Game Mode row for every map that can play them. The map list
  is shared by both games: the Multiplayer menu lists the disc's (Drakan 2) maps and every pack's maps together, each with a game tag
  (`game =` key; maps of a pack with `campaign = "ootf"` default to Drakan 1). The editor's Order of the Flame import writes one
  `maps/<level>.ini` per `Multiplayer/*` level (`ootfArenaFromPc`: spawns from the Rynn launch pads, snapped to the terrain).
  The map also carries what an Order of the Flame arena needs to be playable (a Drakan 1 New Game starts with an empty
  inventory): `loadout =` (club and axe, granted at the start) and one `pickup =` (respawning weapon) per PC Weapon Pad.
  **Arena next to a campaign pack (fixed 2026-11-01).** The "dark Relic" (110 actors, Rynn at the default start 32768 200498 32768, a black
  screen) was not a size or count limit of any container. A pack with `campaign = "ootf"` makes `drakan_game::applyBase` redirect the opening
  cut scene file (`Level 0 - Intro`) to the campaign's first level, and that ran **after** the `DRAKAN_START_LEVEL` test aid had redirected the
  same file to the arena level, replacing it: the harness started "Relic" but the guest loaded the campaign's `OotF 00 - Intro` (the world dump
  says `levelName: OotF 00 - Intro`, the scene has 18 layers / 10 water layers instead of Relic's 32 / 0), while the netplay / arena layers
  still believed the level was Relic. Packs without the campaign key (arena alone, with one or two other levels) were lit, which is why the
  correlation with pack size looked real. `applyBase` now leaves an env-started redirect alone. The title-menu route (Multiplayer > map) sets
  its redirect after start-up and was not affected. Container sizes are not limited by anything found: 9.96 MB `RESOURES.MOD`, 26.9 MB
  `RESOURES.TXD`, 8 MB `RESOURES.ADB` (2000 patches), 1779 classes in `RESOURES.ODB` all load (journal `2026-11-01/ootf-dark-relic-cause.md`).
  **`previews/<safe map name>.png`** (<= 8 MiB): the map's picture for the multiplayer menu; the name is the map's display
  name with every character outside letters, digits, `-` and `_` turned into `_`. At startup the game copies it to
  `previews/mods/` next to the exe (`ModManager::previewFiles()`); `previews/<name>.png` there wins over a pack's.

## Manifest (`mod.toml` or `mod.json`)

```toml
format = 1                      # optional, default 1; a pack with a higher number is skipped by older runtimes
id = "example.big-buttons"      # required: 1-64 of letters, digits . _ -  (unique among enabled packs)
name = "Big Buttons"            # optional (default: id)
version = "1.2.0"               # dotted numbers, used for dependency checks
build = "a46d89ce1cbcd218"      # optional save compatibility id, see "Saves and pack builds" (the editor writes it)
author = "someone"
description = "Larger menu button textures."

dependencies = ["example.core>=1.0"]   # top-level key (write it above the tables); must be present and enabled, else
                                       # the pack is skipped; "id>=version" is optional

[target]                        # required: at least one of profile / hash
profile = "pal"                 # "pal", "usa", a list ["pal", "usa"], or "*" for any
hash = "0123456789abcdef"       # optional disc profile hash(es), 16 hex digits (see below)

[load]                          # optional hints; mods.ini order is authoritative, a violated hint only logs a warning
after = ["example.core"]
before = []
```

`mod.json` carries the same keys as nested objects (`{"id": "...", "target": {"profile": "pal"}, "load": {"after": []},
"dependencies": ["a>=1"]}`). The TOML reader understands the subset used above (strings, numbers, single or
multi-line arrays of scalars, `[table]` headers, `#` comments).

### Disc profile and hash

Overrides are byte-level patches of one specific release, so every pack must say which disc it was made for. The runtime
checks `target.profile` against its build's profile id (`pal` = SCES-500.06, `usa` = SCUS-971.28, see
[regions.md](regions.md)) and, when given, `target.hash` against the **disc profile hash**: FNV-1a 64 of
`"<serial>|<saveId>"` (PAL `SCES-50006|BESCES-50006`, USA `SCUS-97128|BASCUS-97128`). The hash identifies the release, not
the disc image bytes. The runtime logs its own value at startup (`[mods] disc profile pal hash <hex>`). A pack that does not
match is **skipped with a message**, the others still load. Entry numbering differs between regions, so use `"*"` only for
packs that do not depend on entry contents (for example text only packs keyed by ids that exist in both).

## The `mods/` folder and `mods.ini`

`mods/` sits in the play folder (`DRAKAN_MODS=<dir>` overrides the location).
Each subfolder and each `*.zip` is one pack. `mods/mods.ini` lists packs by folder name or zip name without `.zip`:

```ini
[mods]
example.core = on
example.big-buttons = on
experimental = off
```

* Order top to bottom is the **load order**; later packs win. `on` / `off` enable or disable (`1 true yes` also mean on).
* Two converted Order of the Flame packs cannot be on together: both replace the same widened `RESOURES.MOD` / `WORLDCON.MOD` files and hand out new class ids from the same ranges. The editor's Play on a converted level therefore installs its own temporary pack `editor-play-ootf.zip`, switches every `ootf*` pack off in `mods.ini` for the session, and puts `mods.ini` back and deletes its zip when the game closes (desktop shell `playpack.rs`; a leftover is cleaned when the editor next starts).
* Packs found on disk but not listed are appended as `<name> = new`: off, and not decided yet. They are never enabled by
  themselves; see "New packs" below. `off` is a decision (the player kept the pack off), `new` is not.
* A listed pack that is missing from the folder (moved, renamed, deleted) is reported and skipped. What happens to its
  line depends on the value:
  * `on`: kept (it is a decision, and the pack may come back). The title's main page names it ("A mod pack enabled in
    mods.ini is missing: <name>."), the Mods page has a **Missing** row and the pack's status reads
    `Skipped: not found in the mods folder`; the log has `[mods] pack '<name>' is enabled in mods.ini but missing from
    the mods folder`. Turning it off on the Mods page (or copying it back) ends the line.
  * `off`: kept and not named anywhere but its Mods page entry: the player does not want it loaded anyway.
  * `new`: the player never decided on it, so there is nothing to remember. `ModManager::load` removes the line from
    mods.ini (temp file + rename, comments and other lines unchanged) and logs
    `mods: new pack '<name>' is no longer in the mods folder: removed from mods.ini`. If the pack is copied back later
    it is found again as `new`.

### New packs (title notice)

A pack copied into `mods/` by hand (an editor zip, a download) used to sit there as `off` with no hint in game, so a
campaign never reached the "Choose your game" card ([issue #2](https://github.com/chrisvjrooyen/Drakan2PC/issues/2)).
Now:

* `ModManager::load` appends a pack it has not seen as `<name> = new` and reports it as `ModStatus::isNew` (also on
  later starts while mods.ini still says `new`). The log says `mods: new pack '<name>' found: off until enabled`.
* The title screen opens a **New mod packs found** card first (before the game card): the pack names, that new packs
  stay off until enabled and apply after a restart, and a line when one of them is a campaign. Buttons: **Enable and
  restart** (turns them `on`, writes mods.ini and restarts the game), **Open Mods menu** (the PC Settings Mods page;
  without the modern pages the F1 overlay's Mods page) and **Keep them off** (writes `off`: not asked again). Esc /
  Back (**Later**) closes the card for this run and leaves `new`, so it comes back on the next start.
* The card is shown at most once per run. The new packs card needs the modern title menu; with an explicit
  `[general] title_menu = native` it is not shown (the Mods page lists the packs).
* Harness runs: not shown while `DRAKAN_INPUT_SCRIPT` drives the input, so recipes keep their title flow.
  `DRAKAN_MODS_NOTICE=1` shows it anyway, `DRAKAN_MODS_NOTICE=0` never shows it.
* **Game choice explained.** When an enabled campaign pack exists but the card is not offered, the title's main page
  shows one line why, the Mods page has a **Game choice** row with the same reason and the log has `[game] ...`:
  `[general] game` (or `DRAKAN_GAME`) is not `ask`; the pack was enabled in this session and loads after a restart;
  the pack is enabled but was skipped (wrong disc, dependency, broken pack); or it loaded but its campaign keys were
  refused (invalid id, duplicate id, start level not one of its levels). The Mods page line adds the loader's reason.
* **Unreadable packs.** A zip or folder in `mods/` whose archive or manifest cannot be read (`ModStatus::readError`,
  kept whether the pack is enabled or not) has no manifest, so the game cannot tell whether it is a campaign. It is
  not offered on the new packs card (enabling it would load nothing); instead, while it is enabled or still `new`,
  the title's main page names the file ("A pack in the mods folder could not be read: broken.zip."), the Mods page
  has an **Unreadable** row and the pack's status line gives the reason, and the log has
  `[mods] pack '<file>' cannot be read (<reason>)`. Turning it off on the Mods page (or fixing / removing the file)
  ends the line. A pack mods.ini enables but the folder lacks gets its own line (see "mods.ini" above).
* **Note plate.** The title's note plate sits in the top left corner of the 16:9 canvas, clear of the logo, the
  campaign plaque and the art's copyright lines; the FPS counter moves to a bottom corner while it shows. Up to three
  notes (game choice, unreadable, missing) share its six lines: each gets an equal share (at most three), lines left
  over go to the notes that need more, in that order, and a note cut short ends in "...". The title's hint row
  (Select / Later / Cancel) moves up beside the art's first copyright line when it is long enough to reach the second
  one (two hints in French, Spanish, Italian and English); see `design::title::kCopyrightLine2Right`.
* The policy is `runtime/settings` `settings/ModDiscovery.h` (`showModNotice`, `modNoticeContent`, `gameChoiceNote`,
  `gameChoiceNoteText`, `unreadablePacks`, `unreadablePacksText`, `missingPacks`, `missingPacksText`) plus
  `ModsModel::undecided / enableUndecided / keepUndecidedOff`; tests in `mods_model_test` (policy, mods.ini values,
  page marks), `mod_test` (`new` in mods.ini, stale `new` lines dropped), `gameui_saveload_test`
  (`testTitleModsNotice`) and `gameui_locale_test` (the card's strings in every menu language). The title strings are
  in the `gameui::menuText` catalogue (German, French, Italian, Spanish); the Mods page stays English like the rest of
  the PC settings.

### The Mods page (in game)

PC Settings (F1) and the modern Options screen have a **Mods** page that lists every pack found at start-up: name,
version, author, target disc, a status line (`Active`, `Disabled`, `New: not enabled yet`, `Skipped: <reason>` for a
wrong disc, a missing dependency, a newer format or a broken pack, `Enabled, loads after restart`), a **Campaign** line
for campaign packs (enable and restart / restart / on the game card / not offered), the overlaps it has with other packs
(`Overrides 'B' on 3 entries (...)`, `Overridden by ...`) and the description in the row help. Per pack: **Enabled**
(toggle) and **Load position** (1..N, Left / Right moves it up or down); plus **Open mods folder** and, once the list
differs from what the game loaded, **Restart game now**. A pack found since the last decision carries `[New]` in its
title and the top section counts them (**New**); a pack whose flag differs from what the game loaded carries
`[Restart pending]`, and the page description then starts with "Restart pending". Every change rewrites `mods/mods.ini` at once (comments and the
`[mods]` header are kept) and **applies after a restart**.

Why not live: the pack overrides are registered on the resource service once, before the first resource request, and
the guest caches what it loaded (textures uploaded to the GS, XDB tables, level data), with no way to drop an override
or invalidate those caches while the game runs, not even at the title screen. A live reload would need an override
table that can be swapped plus a guest-side flush; it was not attempted. Code: `runtime/settings`
(`ModsModel`, `ModsPage`), host glue in `drakan_settings_host.cpp` (`setModManager`).

### Merge rules

1. Every enabled pack is validated in this order: pack opens and has a manifest, format is supported, profile and hash
   match, ids are unique (the earlier pack keeps a duplicate id), dependencies are met (iterated to a fixpoint, so
   dependants of a skipped pack are skipped too). Failures are logged as `mods: skipping '<name>': <reason>`.
2. Entries merge per `(FILE, type, id, sub)`. The later pack wins. Overlaps (same key, or an `x` sub overlapping an exact
   sub) between packs are logged as `mods: conflict: ...` and listed in `ModManager::conflicts()`. Text lines conflict per
   `(FILE, id, lang)`.
3. Registration order in the HLE: mod entries first, then mod texts, then the `DRAKAN_OVERRIDES` dev folder and the
   built-in UI overrides (keyboard prompts, "PC Settings"), so a dev override or the prompt remapping sees and may modify
   what a pack provided.

### Size limits (why oversize entries are rejected)

`RSRCIOP` fails a whole-entry request longer than `0x40800` bytes with status -9
(`ResourceService::MAX_LEN`; [iop-and-io.md](iop-and-io.md) section 3). The guest's own buffer sizes are not known per
resource type, so the runtime does not raise the limit. Policy, enforced when the entry is requested:

* A replacement **larger than 0x40800 where the original entry was not** is rejected and the original entry is kept
  (log: `would grow from N to M bytes, past the 264192 byte whole-entry limit`). Such an entry would turn every request
  into error -9 and stall the game.
* Entries that are already larger than the limit (streamed in chunks with an offset, such as level data) may be replaced
  by larger blobs; the chunked requests apply to the replacement.
* Growth below the limit is allowed and logged (`grows A -> B bytes (guest buffer sizes unverified)`). A request that
  passes an explicit length is clamped to it, so a fixed guest buffer cannot overflow from that path; requests for the
  whole entry rely on the guest sizing its buffer from the original size, which has to be checked per resource type
  before a pack grows it.
* Empty replacement files and files larger than 64 MiB are rejected at load; other files of the pack still load.
* The 64 slot limit of `FileService` concerns simultaneously open game files, not entries or files on the disc; whole-file
  replacements are not affected (see the whole-files section above for their own checks).

### Content files: ODB, XDB, SDB, SSD entries (story editing)

The guest reads `.XDB .SDB .SSD .ADB .MOD .TXD` entries through the 0x1202 resource requests, so `overrides/<FILE>/<type>_<id>_<sub>.bin`
replaces **any single entry** of those files per request. `.ODB` (like `.LVL`) is **not** requested entry by entry (verified in game
2026-10-31), so an ODB override is patched into the rebuilt container at load (`mods: ... SYSTEM.ODB rebuilt with N entry patch(es)`). Both ways replace single entries, not only whole files and `.LVL` entries. The
replacement may be smaller or larger than the original (below the 0x40800 limit, see below); a request with an offset is
served from the replacement. `new/<FILE>/...` adds entries to those files too (the container is rebuilt for the running
language). Both paths are covered by `mod_test` ("content files"). Keys the editor uses:

| What | File | Entry | Ship as |
| --- | --- | --- | --- |
| a string (all five language slots) | `SYSTEM.XDB`, `RESOURES.XDB`, `LEVEL1ON.XDB`, ... | `0400/<string id>/<sub>` (eight `u16 length + text` slots, see level-format.md) | `overrides/` to change, `new/` for a fresh id |
| a quest class (journal text ids, map position, optional flag) | `SYSTEM.ODB` | `0102/<class id>/<group id>` | `overrides/` to change, `new/` for a new class |
| the field lists a new class needs | `SYSTEM.ODB` | `0103/<id>/<sub>` (zlib; one list per class record, in record order) | `overrides/` of the whole entry with the new class's list appended; on a language tree whose container has a different number of own class records the runtime keeps that tree's lists and appends only the pack's last lists, one per class the pack adds (`rebaseFieldLists`) |
| a sound's name and subtitle text | `<LEVEL>.SDB`, `SYSTEM.SDB`, `NPCS.SDB` | `0302/<id>/<sub>` | `overrides/` (the `0304` ADPCM data is a separate entry) |
| a sequence | `<LEVEL>.SSD` | `0311/<id>/<sub>` | `overrides/` or `new/` |

Rules found while testing: a new class id has to lie **inside** the file's existing id range (use a free id below the largest
one; the editor picks one), strings are looked up by id (new ids work when `new/` adds the `0400` entry), and the `0103`
field-list entry must be replaced with the extra list appended when a class is added, otherwise the new class has no field
definitions. The ODB header record `0x0100` holds the class and group counts the guest sizes its tables from; the runtime
raises them when `new/` adds `0x0102` / `0x0101` records (log `mods: ODB header counts updated`), a pack that writes its own
`0100` override keeps it. Without that, 1-2 added classes happened to work and 3 or more corrupted the heap (the level never
loaded); with it 40 appended classes load ([journal](../journal/2026-11-01/ootf-odb-class-count.md)). Builds older than
commit 048b136 also dropped `overrides/<ODB>/0103` (check `rebuilt with N entry patch(es)`: new records + 1).
`text.ini` still only patches strings that exist; adding a string always goes through `new/`.
The editor's Strings and Quests panels write exactly these files (editor-core `story.ts`, `buildStoryPackFiles`).

### Puzzles: doors, levers, plates, timers

Measured in game (2026-11-07, `docs/journal/2026-11-07/door-proof.md`, test aid `DRAKAN_PLAYTEST_WATCH`). The editor's message
names map to the engine as Opens = On (`0x1001`), Closes = Off (`0x1002`), Locks (`0x1101`), Unlocks (`0x1102`).

* A **lever, plate -> counter, counter with two plates, or timer** that sends **Opens** to a door opens it (the door swings
  about its origin, about 100 degrees), and Rynn is blocked by the closed door and walks through the open one.
* A **locked door ignores Opens.** For a lever / plate / timer puzzle leave Locked **off** (and Auto-Open off if it must obey
  only the puzzle). The editor warns about Opens sent to a Locked door.
* **Unlocks only unlocks.** The door then opens by Auto-Open when the player walks up (Locked on + Auto-Open on + a key lock or
  an Unlock lever is the key puzzle), or by an Opens message.
* **A lever is One_Time by default** (Switch Type 0: `One_Time, Toggle, Crank, Reset`): the second press sends nothing. The
  editor's "Lever opens door" template sets Toggle, and then a second press sends Off and the door closes again (measured).
* **Plates:** "Send Message When" Both with On at the bottom and Off at the top (the "held plate" option, one plate straight to
  the door, no counter) is the release-closes form; counters count On.
* **Pressing E on an unlocked door does nothing**; doors open by message or Auto-Open only.
* **Ambush:** a creature with `Wait For Trigger` on stays dormant until it gets a message; a trigger volume sending On wakes it
  and it walks at Rynn (the "Ambush" template makes dormant copies plus the volume). A volume centred on the floor did not fire
  for Rynn walking through; one centred 1000 units higher did, so the templates raise their volumes by 1000.
* **Kill all:** creatures send "I'm Dead" (8) to their counter on death; the counter sends On to an unlocked door (proved by
  Blow Up from a volume killing two creatures: counter `0x1003` twice, door opens).
* Key lock, driven in game (2026-11-07, `puzzle_door_check.py` scenarios `keylock` / `keylock_nokey`, Shadowmire start, open
  ground): the lock (`0x353550`) reacts to message `0x10e4`, sent when Rynn uses the key item from her hand (`0x3195b0`). With a key
  item (class `Hermit Key.`, same `Lock Code` as the lock) 300 units in front of her, tapping E picks it up (state word +0x1c 1 -> 2),
  a further E at the lock (700 units away: she walks to it) uses it, the lock sends Unlock and the Auto-Open door swings (yaw 1.7);
  without a key item in the level the same E taps do nothing and the door stays shut. The key item must carry the lock's `Lock Code`
  (the template places only the lock: add a key of a class that already exists in the level and set its Lock Code). Validation warns
  when a lock has no key with its Lock Code in the level.
* Held plate (On pressed, Off released) and real sword kills for the kill-all gate (AUTOAIM) are proven (`plate_hold`,
  `killall_melee` in `puzzle_door_check.py`).
* Bow kills for the kill-all gate and a plate released by Rynn leaving it are proven too (2026-11-08, `killall_bow` with its
  no-bow control `killall_bow_nobow`, and `plate_walk_off`): with a Bow item picked up and equipped, arrows from 2300 units kill the
  two creatures and the door opens; without the bow it stays shut. See `docs/journal/2026-11-08/editor-leftovers.md`.
* Repeat all of it: `python scripts/harness/puzzle_door_check.py --iso <iso>` (PASS / FAIL per scenario; lever open and toggle,
  blocked and walk-through, plate, two-plate counter, timer, locked / unlock rules, ambush, kill all).

### Shops (vendors)

| What | File | Entry | Note |
| --- | --- | --- | --- |
| a shop's stock list and price modifiers | `<LEVEL>.LVL` | the object list (`0020`), object parameters of the `0x100ac` object | `Objects For Infinite Sale`, `Objects For Sale`, `Item Sale Price Mod`, `Item Buy Price Mod` (the editor's Vendors tab, `docs/reference/level-format.md` section 16) |
| the price of an item (every shop that sells it) | `RESOURES.ODB` / `MAGIC.ODB` | `0102/<item class id>/<group>`, field `Cost to Buy (in Gold)` | in-place patch of one data dword, so the container is rebuilt with the same size |
| a new shop | `<LEVEL>.LVL` | the object list (`0020`): three added objects | a `0x100ac` shop of one of the level's shop classes, a copied `0x1009d` shopkeeper, links shop -> keeper (first) and keeper -> shop, and a trigger box sending On to the keeper (editor: right-click the ground, "Add shop here"; level-format.md section 16) |

**Verified in game** (2026-11-01, `scripts/harness/vendor_shop.py`): with both entries the Surdana blacksmith offers an added Iron Mace
and the Rusty Short Sword costs 7 gold instead of 165 in the shop screen; buying it takes exactly 7 gold. Journal:
`docs/journal/2026-11-01/vendor-shops.md`.
A new shop made with "Add shop here" in Surdana (a copy of the Alchemist and its keeper next to the start) opens when Rynn presses Use
next to the keeper and sells its 4 potions; buying the Health Elixir takes 100 gold (2026-11-02, `docs/journal/2026-11-02/add-shop-here.md`).

### What a pack can add (custom weapons and models)

Evidence and open questions: [mods-custom-content](../journal/2026-10-31/mods-custom-content.md). In short: a new
weapon class (`new/RESOURES.ODB/0102_<free id>_<group>.bin`, a copy of an existing class record), a new model id (`new/
RESOURES.MOD` copies of the five model entries `0200 0203 0204 0211 0207`, with the `0200` header's texture ids at
+32/+36/+40 pointed at new `new/RESOURES.TXD/0040_<id>_0.bin` textures) and instances placed through an `.LVL` object-list
override all resolve in the engine. Use ids inside the existing id range of the target file (an id above the file's
current maximum did not spawn). Authoring the class record fields (damage, grip, animation) is not possible yet: the
0x0102 body is only decoded for the model reference.

## Saves and pack builds

A save restores the level's objects by class id and field layout. A save written with one build of a content pack and
loaded with another (class ids, logic defaults or level data changed between converter versions) does not fail cleanly:
the Volcanic sanctum quicksave of an older OotF pack stalled the restore on the current one (`[memset] bad size` from
`0x405714`, then the allocator spun; journal `2026-11-07/save-pack-builds.md`). So every save remembers which packs it
was made with, and the game refuses a save it cannot vouch for.

* **Pack build.** Every loaded pack that ships content (`files/`, `new/`, `overrides/`; packs with only maps, pictures or
  menu skins do not count) has a build id, `ModStatus::build`: the manifest's top-level `build` (1 to 64 of letters,
  digits, `.`, `_`, `-`; anything else makes the manifest invalid) or, without one, the **content hash** the runtime
  computes itself. The hash is FNV-1a 64 over one line per content file, sorted by lower-case path,
  `<lower-case path>\0<size>\0<crc32 as 8 hex digits>\n`, as 16 hex digits (`hle::mods::packContentHash`, `SaveRecord.h`;
  the zip directory's CRC is used, folder packs are read once). The editor computes the same value
  (`packContentHash` / `packBuildId` in `editor/packages/formats` `packbuild.ts`) and `zipModFiles` writes it into the
  manifest of every pack it zips (the OotF converter, level, story, campaign, arena and menu packs) unless the manifest
  already names a `build`. The manifest, pictures, `maps/` and `ui/` do not count, so a new cover or description keeps
  old saves. Both sides share a test vector (`save_record_test`, `packbuild.test.ts`: `8d3872dfe99031fa`). The log
  says `mods: '<id>' build <id> (from the manifest | content hash)` and `[saves] content pack '<id>' build ...`.
* **Pin it only on purpose.** A hand-made pack may set `build` itself and keep it across updates that leave every save
  valid (new textures or text only). Change it (or leave it out) whenever an update changes level, class or object data.
* **The Russian translation pack skips the build check.** `russian.translation` (named `russian.draft` before 1.0; both
  ids count as the same pack) only ships text, fonts and subtitles, which a save does not store. A save made with any
  build of it loads while the pack is active (`savesIgnoreBuild`, `SaveRecord.cpp`). A missing pack is still refused,
  and so is another build of any other recorded pack. The pack must not start shipping level, class or object data.
* **The OotF converter's build is a save format** (2026-11-16, formats `savelayout.ts`,
  [journal](../journal/2026-11-16/save-compat.md)). A save names classes by `(database, class id)` (the first word of
  each 0x102 record) and level objects by uid (0x24 / 0x21); everything else (models, textures, sounds, music, terrain,
  positions, class defaults) is read from the pack again. Exception: a 0x102 record keeps the object's own parameter
  list (the values the level file set on it) from the pack that wrote the save, so a rebuild that adds an object
  parameter reaches only objects the save lists as untouched; one saved as a record keeps the class default
  ([journal](../journal/2026-11-29/grimstone-crusher-line.md)). The pack's *save layout* is therefore: every class record of
  `new/` and `overrides/` (`class|<ODB>|<id>` -> name, engine class, field count) and every level's database list and
  object table (`obj|<level>|<uid>` -> db:class). The guided builder uses the installed play folder's pack first, even
  if the build cache holds a different copy. The converter accepts this pack as `--previous <zip>` and otherwise uses
  the existing `--out` file. The builder keeps its previous working copy until conversion succeeds. The converter
  * hands its class ids on (`classIdPins`, `ClassIdPinner`: per ODB, name + engine class -> ids; the k-th such class keeps
    the k-th old id, every old id stays reserved, new classes are numbered above them; `planClassMapping`, the map and
    the grown fire classes), so a newly supported class no longer renumbers the others;
  * keeps the previous `build` while the layout is compatible and logs `save build <id> kept`. Adding classes, levels
    or objects preserves compatibility. Splitting one class between models also works when both classes keep the
    original signature and the original class remains at its ID. Untouched objects load by object ID and existing
    saved records can still load by their original class ID.
  * stops conversion before replacing the pack if an existing ID changes meaning or disappears. The log starts
    `Cannot preserve saves of pack build ...` and lists the layout changes. Use `--previous none` with a new output path
    for a separate conversion without a save history.

  Objects the converter adds (exit boxes, door holds, cull boxes ...) are still numbered in feature order after the PC
  ids, so **a converter change must add new synthetic objects after the existing ones** (run its feature last, or give
  the objects ids above every id the level had); otherwise the layout check refuses old saves of that level. Guard:
  `savelayout.test.ts`. Without a previous pack (a fresh install, a private test conversion) the build is the layout
  hash, so two conversions with the same layout agree.
* **Previous Order of the Flame creature layout.** Saves stamped `da1e598e3d3adfdd` can load with pack build
  `493b53de681b8791`. The game translates saved Crimson, Blade and Ice Dragon and Scavenger AnimWay Point records to
  the replacement NPC classes while reading the save. The original file and record stay on disk. The same translation
  applies to saved level states. An older level state without its own record can inherit a build when the saves in its
  slot agree. Saving over that slot records the inherited build beside each earlier level state before changing the
  slot's build. The game keeps checking the builds of other recorded packs.
* **Restored Order of the Flame saves.** The Windows desktop Load Game menu accepts original saves for the known
  creature layout and exact historical saves in the local `save-migrations/ootf` catalog for the installed pack.
  The catalog matches the file name and SHA-256, and supplies the verified converted state and the paired Village
  state for historical Book saves. Before serving migrated state, the restore hook verifies a byte-for-byte backup
  of the original slot under `save-backups/ootf-auto` beside the card. Choosing Save Game writes the current format.
  Opening the load menu only checks eligibility. An unsupported layout stays unavailable with save checks enabled.
* **Ruined Village Book saves.** A numbered Book save can carry a compatible `OotF 01 - Ruined Village.rlt` and its
  `.mods` record beside the `.rsg`. The Book exit restores that Village state from the selected slot, including when
  the active card has a different Village state at its root. The game uses a read-only copy during the transition.
  Consuming that copy leaves the saved companion and any existing card-root state file intact.
* **Spent Order of the Flame Bell Hammer.** The game repairs compatible saves that still carry the hammer after the
  bell. In the daytime Islands, the save must record that the one-shot bell detector was consumed. Rift Crystal and
  the chapters after it are already past that gate. The load uses the repaired inventory after backing up the original
  slot. Saving again records the repaired inventory.
* **Rift Crystal and the Runeblade (story change).** The Rift Crystal is "a part of the Runeblade": the story combines
  the two, and the blade's blue pommel gem is the crystal. The PC game never removes the crystal; no lock uses its
  code. In the converted Volcanic level, picking up the Runeblade takes the crystal from Rynn's inventory. The
  converter adds a disabled, carry-gated Trigger Detector box around each Runeblade pickup with `Remove Item If
  Triggered?` set. The pickup's Timer enables it, because a save keeps the links of a taken pickup's record. Its id
  is 1000 above the PC level's highest object id, because the game numbers carried items from the level's highest
  id up and older saves already use those uids. The game also repairs
  compatible saves: in Volcanic when Rynn carries the Runeblade, and in Rift World always. A save that has the crystal
  selected as the current inventory item, with a second reference to it, is left unchanged. The load uses the
  repaired inventory after backing up the original slot, as for the Bell Hammer.
* **`save_scope = "levels"`** (top-level manifest key; the OotF converter writes it): the pack's saved classes and objects
  only concern its own `levels` (it adds classes and levels and changes no disc class or level). A save of another level
  does not record it, and an older record of it is not checked for such a save (`ActivePacks::levelScoped`), so Drakan 2
  saves no longer depend on OotF rebuilds. A save whose file name is a pack level's title cut short (`OotF 02 - Ruined
  Village .rsg` for "OotF 02 - Ruined Village Book") counts as that level. A missing pack is still reported.
* **`[general] save_pack_check = 0`** (env `DRAKAN_SAVE_PACK_CHECK`): a save of another pack build (or one made before
  records existed) loads anyway, logged `[saves] <file>: different build ..., loaded anyway`; a missing pack or a damaged
  record is still refused. For a player who wants an old save back and accepts that objects whose class id changed may
  misbehave.
* **Save revisions** (2026-11-16, runtime `hle/SaveUpgrade.h`, formats `saverevisions.ts`,
  [journal](../journal/2026-11-16/save-state-fix.md)). A kept build means old saves load, not that they show the new pack:
  a save holds every object it restores, so objects the converter added since are missing (a save lists untouched
  objects by uid and leaves out destroyed, taken and killed ones, so "create every unnamed object" would bring those
  back), and run-time state the old pack produced comes back. The pack therefore counts a top-level `save_revision`
  and lists per revision what changed:

  ```toml
  save_revision = 10
  save_added_objects = ["1 | OotF 01 - Ruined Village | 3353@2855"]                 # rev | level | uid[@needed uid] ...
  save_replaced_effects = ["1 | OotF 01 - Ruined Village | 3a2b 48d5 | 321687 197611"] # rev | level | class inert | x z
  save_reset_togglers = ["1 | OotF 01 - Ruined Village | 2337 2684"]                 # rev | level | toggler ...
  save_reclassed_objects = ["5 | OotF 04 - Grimstone Mines | 2676 | 3f8 8ac"]       # rev | level | uid | class new
  save_restored_npc_weapons = ["7 | OotF 01 - Ruined Village | 1399 | c19 48f9"]    # rev | level | uid | NPC class weapon class
  save_restored_weapon_charges = ["10 | * | 42aa 33 5 590"]                      # rev | any pack level | class field count [min bytes]
  # save_relinked_powerups = ["<rev> | <level> | <dragon> <power-up> ..."]           # read by the game, not written yet
  ```

  The record gets `revision = N` in the pack's section (absent = 0; earlier games ignore the key; the build check does
  not look at it); a `.rlt` level state written by this game gets a record of its own too. When the game opens a `.rsg`
  or a `.rlt` (one without a record takes the lowest revision of the `.rsg` records beside it) of a pack level whose revision is older, the memory card read filter (`setMcReadFilter`,
  `drakan_save_guard.cpp`) serves an upgraded copy; the file on the card is never changed, and the next save writes the
  upgraded state with the current revision. The upgrade (`upgradeSave`) never moves a slot (references between saved
  objects are slot numbers): added uids are appended at the end of the 0x24 table (0x21 total + n, pairs (uid, old total
  + i)), uids the save already names are skipped, and so is a uid whose needed uid the save does not name (the blow-up
  statue prop 3353 only while its generator 2855 exists: an old save written after the generator burst keeps an empty
  pedestal); a spawned record without a uid of the old class at (x, z) +- 64 gets
  the inert twin class (same database, same engine class, no particles or sound: the converter adds `<name> (off)`);
  a dragon record whose power-up list is empty with the "taken" mark gets its power-up slots back; a toggler record's
  saved state word `(state << 16) | 121` gets state 0; the record a pair names for a reclassed uid, when its class id
  is the old one, gets the new class of the same database. An NPC weapon rule supplies a Resources weapon to the named
  NPC record when its class matches and its saved weapon is empty. The converter reads these IDs from the converted
  Ruined Village placement and its `Weapon Object` override. Weapon charge rules apply to melee records in the pack's
  own levels when both saved charge counters are zero. They use the saved object's `# of Secondary Charges` override
  when present and the converted class default otherwise. A nonzero maximum preserves spent charges. The optional
  record length lets a revised rule cover short carried-item records. Legacy rules use a 594-byte minimum. A save the
  loader cannot parse is read as it is (logged). Log: `[saves]
  <file> (pack '<id>' revision 0 < 1): upgraded on load: ...`.

  The converter computes the lists: added objects are the `obj|` layout keys missing from the previous pack (or, when
  the previous pack has no `save_revision` yet, from `--save-baseline <zip>`, the pack the existing saves were made
  with); effect swaps come from the falling-tree Movers whose class "Special Effect" it clears, relinks from every PC
  dragon (engine 28) and the Dragon Power-ups (57) it links (collected, not written: a breathless dragon of an older
  pack is given the fire stand-in by the game itself, `drakan_dragon_breath.cpp`, journal 2026-11-16/breath-old-saves.md), togglers from the zone-culling togglers, the needed uid of a
  blow-up prop from its generator, reclassed uids from the sound objects (engine 6) that now take a PC class default
  Play Mode onto the object: an old record keeps the parameter list its pack wrote and so the PS2 class default (a
  one-shot line looped), and gets a class of the same database and fields whose defaults are the PC values
  (`reclassTarget`; Grimstone's crusher lines 2676 and 2681 become the disc's `Sound FX`). Lines the previous
  pack listed keep their revision. New rules and weapon charge rules that now cover shorter records open revision
  previous + 1 (`save revision N (new)` in the log). A new build (old saves refused) starts again at 0.
* **The record.** When the game writes a save (`<saveId>Slot<n>/<level>.rsg`, manual, quick and level-change saves
  alike, and the level-start save `<card>/<level>.rsg` that a death reloads) while content packs are active, it writes
  `<level>.rsg.mods` beside it (memory card write observer, `drakan_save_guard.cpp`; `[saves] <file>: pack record <id>
  <build>, ...` in the log). Before 2026-11-08 the level-start save had none, so a death in a converted level was
  refused and ended at the title ([report](../journal/2026-11-08/ootf-arokh-flyaway-crash.md)):

  ```ini
  ; Mod packs that were active when this save was written. ...
  format = 1

  [pack ootf-levels]
  name = Order of the Flame levels
  version = 0
  build = a46d89ce1cbcd218
  ```

  A save written with no content pack active removes an old record; a record whose `.rsg` is gone is removed too. The
  `.rsg` itself is never changed (the save editor and the HD preview companions keep working).
* **The load policy** (`hle::mods::checkSave`):

  | Save | Loads when | Otherwise (the player reads) |
  | --- | --- | --- |
  | has a record | every recorded pack is active with the same build (packs added since do not matter; a `save_scope = "levels"` pack is only checked for its own levels) | another build: "This save was made with a different version of the mod pack X. It cannot be loaded with the version installed now."; pack not active: "This save needs the mod pack X. Enable it on the Mods page and restart the game to load it." |
  | record unreadable (no `format = 1`, a pack without `build`) | never | "The list of mod packs stored with this save is damaged. The save cannot be loaded." |
  | no record (stock saves, saves made without content packs, saves of earlier game versions) | unless its level (the `.rsg` name) is registered by an active pack whose manifest declares a `build` | "This save was made with an earlier version of the mod pack X. It cannot be loaded with the version installed now." |

  The last row is how saves made before records existed are caught: such a save of a converted level was written by an
  older game with an unknown build of the pack, and a pack that declares a build was made by the current editor. A pack
  without a declared build cannot tell, so those saves keep loading as before. Stock saves are never refused for a pack
  that only adds levels; a save made with an entry override of a disc level records that pack like any other.
* **Refuse, do not repair.** The decision is made before the native load starts, and a refused save is never loaded:
  there is no safe fallback inside the restore (the bad sizes come from the save's own records, the level is already
  torn down when they are read), and guessing a migration could write a corrupt state into the next save. The save
  stays on the card untouched, so going back to the pack build it was made with loads it again.
* **Where it shows.** The modern Load screen draws such a slot as unavailable (dimmed, `Unavailable`, with its location
  and picture) and its detail panel gives the reason; it cannot be confirmed, and saving over it is allowed (the new save gets a new record).
  Continue stops on the Load screen at that slot. A quick load (F8, in game or on the title) does not start: the reason
  shows for 8 seconds in a band at the top of the screen (`HudSlot::Notice`). The native slot screens
  (`save_menu = native`) mark such a slot on the Load screen the way the native grid marks a slot without room for a
  save: no picture, and in the picture area, in the grid's grey, `Unavailable` and a short reason ("Made with an
  earlier version of a mod pack."; `gameui::savePackSlotNote`, wrapped by `nativeSlotNoteLines`); caption and date
  stay. Confirming it (Enter, Cross, a click) opens the screen's own message box with the game's "Load Failed!" text
  (property `0x105`) and an OK button, and the reason with the pack's name shows in the notice band; OK returns to the
  slot list, the running level or the title is untouched. Stock and same-build saves load as before, and the Save
  screen does not mark the slot (saving over it is allowed). Anything else that loads a save is caught at the native
  save check `0x23f170`, which then answers "not a valid save": the game shows its own "could not be loaded" message
  and opens the title, as for a damaged save. The texts are in the menu catalogue in all five languages
  (`gameui::savePackProblemText`, `savePackSlotNote`).
* Tests: `save_record_test` (hash vector, manifest key, record format, policy, ModManager build ids of zip, folder and
  declared packs), `gameui_saveload_test` (`testPackRefusal`; `testNativePackMarks`: which native rows are marked, the
  card text in five languages, `utf8ToLatin1`), editor `packbuild.test.ts` (formats) and
  `pack-build.test.ts` (editor-core: the stamped manifest).

## Writing a pack by hand

1. Extract the entry with `analysis/scripts/iop_srsc.py` (or the editor) from your own disc.
2. Edit it and save as `mods/<pack>/overrides/<FILE>/<type hex>_<id>_<sub>.bin`.
3. Add `mods/<pack>/mod.toml` with the manifest above.
4. Start the game; `mods/mods.ini` gets `<pack> = new` and the title offers **Enable and restart** (or set it to `on`
   in the file and restart).
5. The log shows `mods: loaded '<id>' ...` plus any skip or conflict messages.

Authoring tools (editor export, `scripts/` helpers) should write exactly this layout.

## Campaign packs (Order of the Flame and custom campaigns)

The editor uses `files/ENGLISH/...` as the portable namespace for converted assets. The runtime also mounts these
pack files in the selected disc language, so a converted campaign registers and loads with German or another menu
language selected. Explicit English paths remain available for generated dependency references. Later packs win;
within one pack, an explicitly localized file wins over its English fallback. Original ISO language paths keep their
normal meaning.

A level's dependency paths are relative to its own folder. A disc level names its own database by its bare name (the
intro's `Level 0 - Intro`), so a level converted on that template looks for `Levels\<level>\Level 0 - Intro.*`. The
runtime serves the sibling folder's database files there (`IsoFs::addAlias`, every extension but `.LVL`, after the
pack's entry patches, in the running language tree) and logs `names the database ... without a folder`; a bare name with
no such folder logs `... which is not on the disc; the level will not load`. The start-level redirect
(`DRAKAN_START_LEVEL`) rewrites only the redirected level's folder and the file names inside it that start with its
name, so such a database keeps its name. The editor's importer no longer offers the intro as a template and puts
Surdana first (`ootfTemplateLevels`). GitHub issue 1: `docs/journal/2026-11-07/issue-1-ootf-intro-template.md`.

A pack whose `levels` are a whole campaign says so in the manifest (top-level keys, above the tables). Two kinds exist:
the converted Drakan: Order of the Flame (`campaign = "ootf"`; the editor's OotF export and
`editor/scripts/ootf-convert.ts --campaign 1` write it) and **custom campaigns** made in the editor (Project Settings >
Campaign, "Make this a campaign"; any other id).

```toml
levels = ["Surdana Copy", "Kragmor Copy"]            # play order (copies or new levels of this pack)
level_copies = ["Surdana Copy = Level 1A - Surdana", "Kragmor Copy = Level 1B - Kragmor"]
campaign = "test-valley"                             # campaign id; "ootf" = Drakan: Order of the Flame
campaign_name = "The Test Valley"                    # optional: the title on the game card (default "Drakan: Order of
                                                     #   the Flame" for ootf, else the id)
campaign_description = "Two valleys, one road."      # optional: one line under the cover on the game card
campaign_start = "Surdana Copy"                      # optional: the level New Game opens (default the first of `levels`)
campaign_saves = "testvalley"                        # optional: memory card folder suffix (default the id)
campaign_title_music = 4                             # optional: PS2MUSIC.SDB sound id the title menu plays while
                                                     #   this campaign is chosen (the pack adds it, see below)
campaign_spells = false                              # optional: the campaign has no spells (default true; see
                                                     #   "Campaigns without spells")
campaign_treasure = false                            # optional: nothing drops gold or trinkets (default true; see
                                                     #   "Campaigns without gold and trinket drops")
campaign_gold_counter = false                        # optional: the screens show no gold amount (default true;
                                                     #   see "Campaigns without a gold counter")
```

Plus, optionally, **`previews/campaign-<id>.png`** in the pack: the cover picture of the game card (PNG, at most 8 MiB, 16:9;
960 x 540 is what the editor writes). It goes through the map picture path (`ModManager::previewFiles()`, copied to
`previews/mods/` next to the exe; `previews/campaign-<id>.png` there wins). Without one the card shows the title on a plain
panel.
The built-in games use the same path: `previews/campaign-d2.png` (or `previews/game-d2.png`) is the cover of The Ancients' Gates and
`previews/campaign-ootf.png` (or `game-ootf.png`) the cover of Order of the Flame, so a pack can replace either picture.
`Build-LocalGame.ps1` writes `previews/game-d2.png` itself (PAL disc): `analysis/scripts/title_cover.py` decodes the title
screen backdrop (six 256 x 256 tiles, ids 72..77 of `INTERFCE.TXD`), crops its top 768 x 432 (logo, heroine and dragon, not the
copyright lines) and scales it to 1280 x 720; the file is a private derivative of the player's disc and is not tracked. There is
no equivalent for Order of the Flame: a Drakan 1 install carries no title picture (the converter's source has only the map,
loading and menu-frame art), so `game-ootf.png` / `campaign-ootf.png` stay hand-supplied and the card shows the plain panel
without one.

A pack can also ship **`previews/pack.png`** (else `previews/campaign-<id>.png`): its picture on the **Mods** page, shown in the
panel beside the list when the pack is selected (PNG, at most 8 MiB, 16:9; 960 x 540 is plenty). It is read for every readable
pack, **enabled or not**, so a pack can be looked at before it is turned on (`ModStatus::cover`; the game writes it to
`previews/mods/pack-<key>.png` next to the exe). Without one the panel says "No preview picture".

Rules (`drakan_overrides.cpp`, logged as `[game] pack ...`): only packs that are **enabled and loaded** count. The id is 1-32
of `a-z 0-9 _ -`, a letter or digit first, not `d1`, `d2`, `drakan` or `ask`; a second pack with the same id is ignored (the
first in load order wins). The start level must be one of the pack's registered levels (`levels`, LVL present), else
`campaign start level ... is not one of its levels` and the pack is not a campaign. `campaign_saves` is 1-32 of letters,
digits, `_ -` (an invalid one falls back to the id). Every valid campaign pack is listed, in load order. Without one the
game behaves as before: no game card, Drakan 2 only. A pack with plain `levels` (single maps, level copies) is never offered
as a game.

**Keep a campaign self-contained.** Packs are installed once at start-up for the whole session, so an entry override of a
disc level (`overrides/LEVEL1NA.LVL/...`, a shared XDB string) changes that level for Drakan 2 too. A campaign's levels
should therefore be copies or new levels, and its exits should use the "Only this exit" destination (a new XDB string plus
the exit's own parameter in the copy's LVL), which adds instead of replacing. The editor's campaign checks warn about both.

What the runtime does with it (`drakan_game.cpp`):

* **Title menu**: when a campaign is installed, the card "Choose your game" opens with the title and again after Back on the
  main page. After Rynn dies, returning to the title opens the current campaign's main menu directly. Esc on the card keeps
  the current game. With `[general] title_menu = native` (Original) the same choice is
  asked first as a plain list in the original menus' style (heading and game names as text over the native title art, no
  panels, covers or descriptions; Up / Down, Enter, mouse, same sounds; Esc keeps the current game), then the game's own
  title menu carries on (`TitleState::classicGameChoice`, `drakan_menu_screens.inl` titleExecute SelectGame).
  The native title art (it names The Ancients' Gates) is hidden while the list is up: the screen is black, or shows the
  focused game's own background, `previews/background-<id>.png` (a pack ships it like `campaign-<id>.png`, in its
  `previews/` folder; the player can put `background-d2.png` / `background-ootf.png` in `previews/` next to the exe; the
  same lookup as the covers, `mapPreviewId`; the build places the tracked 1280 x 720 cover as `background-d2.png`, the same picture as `game-d2.png`), dimmed under the text. The Ancients' Gates is the exception: its entry shows the picture its title menu shows, the texture pack's wide title art `<texture_dir>/wide/screen8_<a>x<b>.png` (picked for the window's shape by the renderer's own rule, centre-cropped to fill like every other background; `titleArtPictureId`, `drakan_title_picture_policy.h`), because the cover is the disc's 768 x 432 art scaled up and looks soft on a large screen. `background-d2.png` stays the fallback when the pack has no wide title art or the file does not decode. `TitleState::Game::background`. Choosing a game keeps its background up for 0.25 s and binds its title art at once (`previewTitleBackdrop`), so the native title never shows a frame of the previous game's art. It lists Drakan, then every campaign (Order of the Flame and the custom
  ones) on the left, and the focused game's cover and description on the right ("Playing" marks the current one; more than
  seven games scroll). The main menu (New Game, Load Game, Continue, Multiplayer, Options ...) then runs for the chosen game;
  the footer names it. Code: `gameui::TitleState::games`, `TitlePage::GameChoice`, `TitleActionKind::SelectGame` (value =
  card index), `drakan_game::select(index)`.
* **Switch Campaigns**: with more than one game installed the main menu has a "Switch Campaigns" button that returns to
  Choose your game without restarting (the same `SelectGame` / `drakan_game::select` path as at start-up, so the pack redirect,
  memory card folder, menu skin, title art and title music follow; Continue / Load Game rescan the other game's saves). Modern:
  a row before Quit (`TitleRow::SwitchCampaigns`, `TitleConfig::showSwitchCampaigns`). Original (the game's own page, which
  the host does not draw): a small button in the top right corner over the native title, pressed with the mouse, G or the
  pad's Back button; it works even when `game` is pinned (`TitleState::forceGameChoice`; `Shared::switchShown` /
  `switchRequest`, `drakan_menu_screens.inl` titleTick). The label and its tooltip are in the `MenuText` tables (five
  languages). Test aid: `DRAKAN_DEBUG_SWITCH_CLICK=<seconds>` presses the Original button once.
* The main menu and the quick save and quick load progress screens use the selected campaign's **title art** from
  `background-<id>.png`, then `campaign-<id>.png` or `game-<id>.png` if the background is absent. When the chosen
  picture is unavailable, the campaign uses a black background. The Ancients' Gates uses its original art.
* **New Game** redirects the disc's opening cut scene level (`Level 0 - Intro`, which New Game opens first, then Level 1A)
  to the campaign start level at the file layer, so the Drakan 2 movie / cut scene never plays and the campaign's own
  first level comes first. The level chain after that is the pack's own exits; exits out of a copy arrive at the source's
  marker (`drakan_levelchange` arrival fallback, journal 2026-11-02/level-copy-direct-play.md).
* **Saves**: each campaign uses its own memory card folder `<card>_<campaign_saves>` (next to `mc0`: `mc0_ootf`,
  `mc0_testvalley`, or `<DRAKAN_MEMCARD_DIR>_<saves>`), created on first use and seeded with a copy of the options
  (`<saveId>Settings`) of the Drakan card, so the games' saves never mix (`[game] memory card folder ...` in the log).
  Continue / Load Game / Save Game / quick save and the save previews all follow the selected game because they use the one
  configured card root.
* **Menus**: a campaign pack's own `ui/*.ini` skin (see "Menus and HUD") applies **only while that campaign is chosen**:
  the game keeps a base skin (`ui.ini`, `DRAKAN_UI_SKIN`, the `ui/*.ini` of packs without `campaign`) and lays the chosen
  campaign's files over it on every switch (`[ui] skin mod <id>: ui/menus.ini (campaign '<id>'): N setting(s)`). The title
  screen is rebuilt on the main page after a switch so the theme colours follow at once; the pause menu and Options read
  the skin when they open.
* **Co-op**: New Game > Co-op hosts/joins on the campaign's start level (`drakan_game::firstLevel()`); the host level list is
  the start level then the campaign's other levels (Order of the Flame: the pack's levels without its arena bases).
* **Multiplayer is shared**: one Multiplayer menu for every game, maps of any game selectable. A multiplayer launch sets its
  own redirect; when it ends the campaign redirect of the chosen game is restored.
* **Settings** `drakan.ini [general] game = ask | d2 | d1 | ootf | <campaign id>` (env `DRAKAN_GAME`): `ask` (default)
  offers the card when a campaign is installed, the others fix the game without a card (headless runs, harness); a game
  that is not installed logs it and starts Drakan 2. A fixed setting next to an installed campaign is explained on the
  title and the Mods page ("New packs", Game choice explained).
  `scripts/harness/ootf_level_run.py --campaign ...` converts the level as a campaign pack and runs with `DRAKAN_GAME=d1`.

### Campaigns on a dedicated server

A dedicated server (`DrakanServer`, docs/reference/netcode.md "Match control") plays a campaign pack in co-op when the
pack sits in its `mods-folder` and `campaign` names the pack's `campaign` id (`campaigns` lists them). The server reads
only the pack's `mod.toml` / `mod.json` (at most 64 KiB, from the zip's central directory; nothing is extracted or run):
`id`, `name`, `version`, `description`, `levels`, `campaign`, `campaign_name`, `campaign_start` and
`campaign_description`. `level` then picks one of the pack's `levels` (by full title, or the code / place part), default
`campaign_start`. The pack's `id` becomes a required mod pack: a player whose game has not loaded a pack with that id
is refused with "Missing mod packs: <id>". The players' games switch their game card to the campaign before the match
starts. `required-mods` also works for packs that are not campaigns (a pack every player must run, such as new
character motions).

### Level objectives

A pack can ship **`story/objectives.ini`** (at most 64 KiB, UTF-8): per level title the objectives the modern map ("M")
and pause screens show (`hle::mods::ModManager::objectiveFiles`, `drakan_level_objectives`, `gameui/Objectives.h`).
Use it for levels whose journal says nothing (converted Order of the Flame levels, custom levels without quest
classes) or to write clearer sentences than the level's own records.

In Order of the Flame, the pause and map lists show quest records from the current level's region. Authored objectives
can still use named records from other regions for their reveal and completion rules.

```ini
; comment
[OotF 04 - Grimstone Mines]
objective = Find Hider in the Grimstone Mines. | reached = Find Hider
objective = Destroy the crystal power generator. | after_seen = Find Hider | reached = Destroy Crystal Power Gen
optional = Free the slaves held in the prisons.
```

* `objective` (main) and `optional` lines, in the order the player meets them: the first open main one is shown as the
  current objective. The sentence ends at the first `|`.
* `done = <name>` completes the objective when the named journal or map record has its completion flag set. Match the
  record's journal text or map caption. Case and a final full stop are ignored. The objective takes over the record's
  map marker and list entry.
* `reached = <name>` completes a discovery objective when the named marker is enabled and links that marker to the entry.
* `after = <name>` reveals the objective when the named record is complete. `after_seen = <name>` reveals it when the
  named record is enabled.
* `key = <code>` completes an acquisition objective while Rynn carries a key with that decimal lock code. It can be
  combined with `done` to recognize a completed record after the key has left her inventory.
* `milestone = enter_lair` and `milestone = release_arokh` follow the built-in Order of the Flame progression. A
  linked journal or map record supplies the marker. The campaign milestone determines the check mark.
  `after_milestone` uses the same values to control when an objective appears.
* The level title is the level's name in the pack's `levels` (the folder and file stem). Lookup order: the current
  campaign's pack, the other enabled packs in load order, then the built-in table of Order of the Flame
  (`runtime/gameui/data/ootf-objectives.ini`, compiled into the game). Mistakes are logged (`[objectives] mod <id>:
  story/objectives.ini line N: ...`) and the line is skipped. The text is shown as written (no translation).

On Islands Night, the arrival timer enables both objective markers and the lair icon. The converted `Succ Lair`
icon appears under Places as `Succubus Lair`. Finding the way completes when the lair loads. Rescue Arokh stays open
through the lair and into Volcanic, where the rune cage scene gives Arokh control again.

Built-in objectives tied to discovery wait for their named records to become enabled. An objective with a reveal
condition also owns its raw journal row while hidden. Levels without usable discovery markers still have entry objectives.

### Campaign title music

`campaign_title_music = <id>` names a PS2MUSIC.SDB sound the pack adds with `new/PS2MUSIC.SDB/0302_<id>_<group>.bin` and
`0304_<id>_<group>.bin` (descriptor and ADPCM, the layout `ps2SoundEntries` writes; flags 0xa for a looping track). While
the campaign is the current game, the runtime serves the disc's title track (PS2MUSIC.SDB 196 "SeaHigh GUI", INTERFCE.ODB
class 1 `Background Music File` = 0x100c4) from that id (`hle::CampaignMusicRedirect`, `ResourceService::setIdRedirect`,
log `[game] campaign '<id>': title music PS2MUSIC.SDB <n>` and `[hle] music: title track 196 -> <n>`). The choice is
latched when the guest reads the track's descriptor, so a play that started for one game finishes with that game's track.
`ootf-convert.ts --campaign 1` and the editor's converter write the rendered Order of the Flame theme ("gui", the PC title
music) there; journal `2026-11-08/ootf-main-music.md`.

### Campaigns without spells

`campaign_spells = false` (a bare TOML word, or a JSON `false`; `0`, `no`, `off` also count; anything else or no key
means spells as on the disc) says the campaign has no spells. Drakan: Order of the Flame is such a game: Rynn's magic
comes from items and from Arokh. The editor's OotF converter and `ootf-convert.ts --campaign 1` write it; a custom
campaign sets it in Project Settings > Campaign > Gameplay > **Spells** (`ProjectCampaign.spells`, `campaignMeta`).

The runtime reads it per campaign (`hle::mods::Manifest::campaignSpells` -> `drakan_game::Campaign::spells`) and follows
the **current game**: `drakan_game::spellsEnabled()` is false only while such a campaign is chosen, so Drakan 2 in the
same session keeps everything and switching games on the title card switches it at once (log `[game] spells off (ootf)`).
Nothing is stored in a save: a save of either game loads into the game it belongs to, and a Drakan 2 save is never
touched. Multiplayer keeps spells (arena characters get every spell). While it is off:

* **Inventory screens**: the Spells section of the native (Original) Tab screen is never entered: a section key, the
  wheel or a tab click that would land on it steps over it, as multiplayer steps over the Journal
  (`drakan_views::skipSectionPreset`), a screen that is on it leaves towards Equipment, and its tab icon (the stars) is
  not drawn (42b308 for record 1). The modern Tab screen has no Spells tab (`gameui::Snapshot::spellsEnabled`,
  `InventoryScreen::visiblePages`) and no mana bar on the Character page. A shop's Spells pane is skipped the same way.
  The four tabs left in the native row stand evenly over the old row (Equipment and Journal stay, Skills moves 2/3 and Map
  1/3 of a slot left, `drakan_views::tabSlotShift`): their icon and ring nodes move after the per-frame tab placement
  42b0a8, so the glow follows, and the menu mouse moves the captured boxes of those two tabs by the same slots
  (`MenuMouse::categorySlotShift`), so a click lands where the icon is drawn and the old spots are empty.
* **Skills**: Magic is not listed. The native Skills section shows and steps through Melee and Archery only: its key
  handler 445898 (Up / Down wrap, Left / Right), its text pass 445b78 and its first-row choice 447150 see a skill count
  of 2 (the Magic row is the last of three), and the third row's level orb and frames are not drawn (446290's draws of
  row+0x148 / +0x16c / +0x190). The empty strip and the faint emblem of that row are painted into the section's page art
  and stay. The modern Skills and Character pages leave Magic out (`gameui::skillShown`), and a point can never be spent
  on it (the modern action and the menu mouse's Skills rows stop at the second row).
* **HUD**: the mana orb does not appear. The right orb of the HUD still slides in when it has arrows or an item's charge
  to show; when it would show mana it stays out of the picture (the OotF PC HUD has no mana either). Nothing is shown in
  its place.
* **Pause menus**: the modern pause menu's status panel has no mana bar; the Original pause menu shows the HUD, which
  has no mana orb.
* **Casting**: Circle with empty hands parries instead of starting a spell (the summon test 38f370 says no), and the
  summon entries (3895c0, 38bd48: the inventory's Summon, the debug console) start nothing. The PC Settings controls page
  calls the Circle action "Parry" (`dsettings::actionLabel`).
* **Texts**: the disc's Skills help box (shown on the first visit, in both Tab screens) and the Circle line of the game's
  own Controls screen (Options > Controls) mention magic; while spells are off they are served with our own wording, in
  all five languages (`dsettings::textWithoutSpells`, PAL `INTERFCE.XDB` ids 150 and 10, an `XdbTextOverride` rule in
  `drakan_overrides.cpp` that asks `drakan_game::spellsEnabled()` each time the game reads the text).
* **Getting spells**: a converted OotF level has no spell scroll and no shop. A spell scroll that a custom campaign still
  places can be picked up and read (it is an ordinary item), but the spell it teaches can never be seen or cast. A mana
  power-up (the converter's stand-in for OotF's Magic Crystal) still raises the hidden mana; nothing uses it.

Code: `drakan_campaign_spells.inl`, `drakan_inventory_views.inl`, `drakan_inventory_views_policy.h`; journals
`docs/journal/2026-11-14/ootf-no-spells.md` and `ootf-no-spells-2.md`.

### Campaigns without gold and trinket drops

`campaign_treasure = false` (same spelling rules as `campaign_spells`) says nothing in the campaign drops gold or
trinkets. Order of the Flame has no shops, so its campaign is such a game. The editor's OotF converter and
`ootf-convert.ts --campaign 1` write it (the importer's "Gold and trinket drops" box and `--treasure 1` keep the drops);
a custom campaign sets it in Project Settings > Campaign > Gameplay > **Drops** (`ProjectCampaign.treasure`,
`campaignMeta` writes `campaignTreasure: false`).

Where the drops come from: a level's Level Properties object has a "Level Gold Distribution" group (`Total amount of
gold to distribute`, allocation sizes, `Types of Treasure Available`: a list of treasure classes `0x1006d`, the Scepter,
Bracelet, Chalice, Crown, Crystal, Diamond, Emerald, Goblet, Necklace, Ring, Ruby and SackoGold of `RESOURES.ODB`). At
level load the gold is shared out among the objects whose class has a `Gold Generation Weight` (NPC classes field 170,
breakables and chests field 0) into the gold generator's table (`0x4fbee0`). When such an object dies, breaks or opens,
`2eeb98(generator, actor, slots)` takes its share, splits it into up to `Number of Gold Slots` pieces and makes a treasure
object for each. Every converted OotF level clones the template's Level Properties (Surdana: 2000 gold and those 12
classes), and the OotF orcs (weight 20), slaves (50), barrels and crates (50) inherit the Drakan 2 class weights, which
is why the converted campaign dropped Drakan 2 treasure. The converted levels place no treasure object and no chest.

The runtime reads the key per campaign (`hle::mods::Manifest::campaignTreasure` -> `drakan_game::Campaign::treasure`,
`drakan_game::treasureEnabled()`, switched in `select()` with the spells; log `[game] gold and trinket drops off (ootf)`).
While it is off, outside PvP arenas, the hook on 2eeb98 (`drakan_campaign_treasure.inl`) asks for zero slots: the disc's
own path for a class without gold slots, so the share leaves the table and nothing is made (log `[treasure] actor ...:
no gold or trinkets`). The rest of a death is untouched: the creature's `Death Items Discarded` (the potions the OotF
data gives orcs) are made and thrown before 2eeb98, a chest still spews what the level put in it, and Rynn's own gold is
dropped at her death as before (0 in such a campaign). Nothing is written to a save. Co-op follows the campaign on both
sides. PAL addresses (`drakan_region::guestAddress`); journal `docs/journal/2026-11-14/ootf-no-drops.md`.

### Campaigns without a gold counter

`campaign_gold_counter = false` (same spelling rules) says the campaign has no use for gold, so the screens leave out
Rynn's gold amount while it is the current game: the modern Tab screen's header (bag, amount, "Gold") and the Gold line
of its Character page, the native Tab screen's Equipment gold and the Gold row of the PC pause menu. The game's own
pause menu shows no gold. On the native Equipment page `4330b0` (from the Equipment draw `433610`) still runs: its text
box `42ae00` gets an empty string instead of the amount and the bag record (section `+0x34`) is placed (`42b0a8`) but
not drawn (`42b308`); skipping all of `4330b0` also lost the last, indented line of the item details. The page art
keeps the round dark socket the bag sat in. Only while the drawn screen has five sections. A shop (the three-section screen) keeps its gold, since the player pays with it
there; the modern screen also keeps it while a shop is open (`gameui::goldVisible`). Rynn's gold itself is untouched
(a Conversation Handler can still give some, and it is saved as before).

It is a key of its own, not part of `campaign_treasure`: a campaign without drops may still pay gold for quests and run
shops. Order of the Flame has neither, so the editor's OotF converter and `ootf-convert.ts --campaign 1` write both keys
(the importer's "Gold and trinket drops" box and `--treasure 1` keep both the drops and the counter). A custom campaign
sets it in Project Settings > Campaign > Gameplay > **Gold** (`ProjectCampaign.goldCounter`, `campaignMeta` writes
`campaignGoldCounter: false`). Runtime: `hle::mods::Manifest::campaignGoldCounter` -> `drakan_game::Campaign::goldCounter`,
`drakan_game::goldCounterShown()` (switched in `select()`; log `[game] gold counter hidden (ootf)`),
`gameui::Snapshot::goldShown`. PvP arenas keep the disc's screens; co-op follows the campaign. Journal
`docs/journal/2026-11-15/ootf-gold-counter.md`.

### Campaign credits

A campaign pack can supply `credits/credits.txt` and an optional `credits/credits-2.txt`. The active campaign's text
appears in the main menu's Credits and in the ending roll. Use plain text with CRLF line endings, `=Heading` for
headings, and blank lines between groups. A pack with only the first file gets a blank second block.

`CampaignCreditsOverride` serves the text for entries 8807 and 8808 (type `0x401`) in `DRAKAN2.RRC`. On PAL the
override fills the credits screen's private copy so opening Credits after switching campaigns uses the newly selected
game's text. Profiles without that hook use the file read overlay. Each file can be up to 64 KiB. The native roll reads
only the corresponding disc entry's size, about 1.5 KiB and 2.1 KiB for the English PAL disc. Text beyond that size is
cut at a line break.

On PAL, `campaign_credits_music = <id>` selects a credits track added through `new/PS2MUSIC.SDB/`.
`campaign_credits_backdrop` lists six replacement texture IDs in the order of stock tiles 136 through 141.
The three texture IDs
in `campaign_credits_logos` select the left and right halves of the opening logo and the publisher logo before the
second block. Add those textures through `new/INTERFCE.TXD/`. A zero ID omits that logo.

The Order of the Flame converter reads both credit blocks and the scrolling Surreal Software and Psygnosis logos from
the player's PC `Dragon.rrc`. It adapts the text to the native roll, uses the PC credits' black background, and selects
the rendered track from the PC interface's Credits Music ID.

### Campaign sound swaps

Rynn and Arokh are Drakan 2's own records in a converted campaign (name-mapped), and a Drakan 2 creature model voices
itself through its clips' sound lists (ADB `0x0505`). A pack cannot change those records or clips without changing
Drakan 2 too (packs are installed for the whole session). Instead a campaign pack may ship `sounds/swaps.ini`
(up to 64 KiB):

```
# comment
0x202d6 0x202d7 = 0x30270 0x30271   whenever the game plays 0x202d6 or 0x202d7, play 0x30270, then 0x30271, in turn
0x503ee 0x503ef = none              play nothing there
```

Ids are the game's play ids (`database index << 16 | sound id`, the database index of the level's dependency table: the
same in every level converted from one template). While that pack's campaign is the current game the runtime swaps the
id at PlaySound (`0x1b7f30`, `hle::CampaignSoundSwaps`, `campaignSoundSwapHook` in `drakan_overrides.cpp`); `none` returns
0, as for a sound out of range. Drakan 2 in the same session, and PvP arenas, keep every disc sound. The log names the
table at start-up (`[game] pack '<id>': N campaign sound swap(s)`) and the first 400 swaps
(`[sound] campaign swap <from> -> <to> (ra=...)`). Nothing is stored in a save.

The OotF converter writes it from two importer choices (CLI `--pc-voices 1`, `--wartok-idle off`; pipeline `pcVoices`,
`wartokIdle`; formats `ootfsoundswaps.ts`), both off by default:

* **Rynn and Arokh: Order of the Flame voices.** The PC Rynn and Dragon classes' sound fields are matched by name to the
  Drakan 2 records' (`matchClassSounds`); the PC clips join the pack and each Drakan 2 list plays the PC list instead.
  Loops and body sounds (wing flaps, sheathe, push, slide, landing) stay Drakan 2's. A field Drakan 2 leaves empty (Arokh's
  Meet At Cave Entrance and Take Off, Rynn's No Arrows, Fall Into Water, Get-the-point) or does not have (Rynn's Dragon
  Call) cannot be swapped: nothing plays there in either game. Scenes naming Rynn or Arokh are untouched (their records
  are not changed), and scene clips are the converted PC ones anyway.
* **Wartok idle grunts: silent.** The standing, ready and walking clips (`idle*`, `ready*`, `walk*`) of the Drakan 2 models
  the converted Wartoks use (Wartock, Tock and Orc records) play `Grull_NEWidle_*` / `Wartok_Idle_*` from their sound lists,
  about twice a second; with the choice these play nothing. The Order of the Flame Wartoks have no idle sound (no class
  field and no clip sound lists on the PC), so there is no PC sound to play there instead.

Risk: a swap is by id, so any other use of a listed Drakan 2 id in the campaign is swapped too (nothing in the converted
campaign but Rynn, Arokh and the Wartok clips names those ids). On the animation-event path (`0x10d100`), a clip event that
repeats the sound still playing restarts it, since the playing instance carries the swapped id.

### Magic Crystals (`gameplay/crystals.ini`)

Order of the Flame's Fire, Ice and Lightning Crystals are Rynn's use-items: on the PC each use casts the class's `Effect`.
Drakan 2 has no item class that casts on use, so the converter clones them from the mana power-up (class `0x100ab`) and
writes a table the runtime acts on (formats `ootfcrystal.ts`, runtime `drakan_crystals.cpp`, up to 64 KiB per pack):

```
format = 1
animation = 2512       ; optional Rynn use clip id in SYSTEM.ADB (pack-specific)
[crystal 0x342a3]      ; the crystal class (resource id: database index << 16 | class id, Resources = bank 3)
effect = 0x40c07       ; the class spawned at Rynn on each use
kind = fire            ; for the log
name = Fire Crystal    ; for the log
```

The runtime hooks the power-up's message handler (`392aa0`); on the use message (`0x10cb`) of a listed crystal it queues
one effect and, once the game is back in play (inventory closed), spawns it at Rynn through the engine's public spawn
`0x181ad8` with Rynn as the owner. The native use still runs (one charge consumed; the hidden mana refill is harmless).
With an animation set, the shared inventory and quick-slot use action selects a two-handed overhead lift for a listed
crystal. The pack appends the clip to SYSTEM.ADB and keeps the native use clock, with Rynn holding the crystal overhead
when the use message is sent. The Modern Inventory and quick inventory strip load the 192-pixel crystal artwork from
`previews/ootf-crystal-<classId>.png`.
The converted campaign casts the PC Fire Crystal FX (a native FX.ODB class: a ring of fire that burns what it reaches),
Rynn's Ice Ring for the Ice Shield (it freezes and hurts; the PS2 Frost Shield draws and does nothing when spawned alone)
and the Lightning Blade's secondary-attack generator for the charged bolt (two seeking bolts, no hold-to-charge). Log:
`[crystals] <name> (resource ...) used`, `effect ... spawned at Rynn`. `DRAKAN_CRYSTALS=0` turns it off. Both disc profiles supply the hook addresses and active item offset.
See the [original effect investigation](../journal/2026-11-16/ootf-fire-crystal.md) and
[cast and icon verification](../journal/2026-12-03/ootf-crystal-cast-and-icons.md).

### Alwarren barrier crystal flames and fountain

On PAL, the runtime restores the visibility and authored damage of the emitters around the six barrier
crystals in `OotF 07 - Alwarren`, including when an older save has cleared their damage. Walking into an
active jet applies damage through Rynn's native damage handler. The level's original timers still control
when each jet burns. The converter imports the two flame textures and keeps the timer-linked sounds.
The runtime suppresses the template loop that earlier saves can carry on the emitter itself.

The fountain's saved Land Morph clock drives the native water layer from the authored start height to
the end height. The converter also resolves the fountain spray's original texture reference.

### Volcanic bridge particles

On PAL, the runtime restores the eight guide effects on the invisible bridge in `OotF 11 - Volcanic`, including
after quickload. Each effect uses the authored emitter pad and compares its squared radius with the squared distance
to the pad's triangle centroids. The native white FX sprite supplies the texture when the converted class has no
texture list. See [the Volcanic quicksave replay](../journal/2026-12-05/ootf-volcanic-invisible-bridge.md).

### Special-arrow flight effects

The campaign pack supplies the projectile model, the flight effect classes, and their references. Flaming
Arrows use `Arrow Fire`, `Flame Arrow Trail`, and `Fire Arrow Light`. Standard arrows use `Fork Arrow Blur`.
A valid projectile model and a successful shot can coexist with missing flight effects in an older pack.
The save build ID tracks save compatibility, so it can be the same on packs with different effect records.
See [the Rift Crystal arrow replay](../journal/2026-12-02/ootf-arrow-flight-review.md).

### Particle trails and weapon glows

PAL draws a particle trail (engine 83) with the sprites of its class `Textures` list. The class model draws no sprite.
A PC trail has no such list, because its model (for example FX `sparkle01`) carries the textures. The converter
therefore fills an empty `Textures` list of each converted trail with the converted textures of its PC model. Weapon
glows such as `RuneBlade Glow` and `Atimars Blade Glow` use these trails as their `Special Effect`; with an empty
list, they spawn invisible particles. See [the Runeblade glow](../journal/2026-12-06/ootf-runeblade-glow.md).

### Melee weapon secondary attacks

Drakan 2's melee weapons use a generator in `Secondary Attack Object`. The Order of the Flame converter selects the
native generator by the PC effect's engine and, for rings, by its element. It applies this rule before ordinary class
reference relocation. Fire and ice rings use the corresponding native ring. Ice shields and lightning
charges use the Ice Blade and Lightning Blade generators. The Lightning Blade generator fires seeking bolts with the
native timing. The converter carries over the weapon's charge count and logs each generator substitution.

### Intro movie (pre-rendered opening)

The PC install has no intro movie: "Psygnosis Presents", the owl and the title scenes are the engine-rendered level
`OotF 00 - Intro` (three scenes; the last one hands over to Ruined Village, skipped or not, with a 41.4 s timer as the
fallback). Played live they are only as smooth as the frame times of that moment, so the player renders them once into
`movies/ootf_intro.mkv` next to the exe and the campaign start plays that file instead. Nothing from either game is committed: the file is made on the player's machine
(`python analysis/scripts/ootf_intro_movie.py [--play-dir <folder>] [--scale 3] [--height 1440] [--crf 15]`, needs ffmpeg with
libx264 and aac, the Order of the Flame pack in `mods/` and the ISO in `drakan.ini`; about a minute). It is not part of
`Build-LocalGame.ps1`, and `Build-LocalGame.ps1` keeps `movies/`.

* **Render mode** (env `DRAKAN_INTRO_RENDER=<folder>`, `ps2xRuntime/src/lib/drakan_intro_render.cpp`; the tool sets everything):
  the engine time step is fixed at 1/60 s per tick (`renderTickSeconds`, in the tick-time hook, whatever the clock measured), vsync
  is on so one tick belongs to one frame, and from the first frame with the world on screen every completed frame
  (`Renderer::captureDisplay`, the game image at the internal scale, no window furniture) goes to an ffmpeg pipe. The SPU2 is
  stepped in lockstep (`AudioOutput::setManualRender` / `renderManual`, 800 samples per frame, the audio thread idles), so the
  sound of the dump (`DRAKAN_AUDIO_DUMP`) is as deterministic as the picture: a slow capture changes the render time, never the
  speed or the sync. The game quits when the next level starts loading; `render.json` and `frames.csv` (audio position of every
  frame) are written for the tool, which cuts the dump to the video and muxes `ootf_intro.mkv` (x264 crf 15 scaled to 4:3 at
  1920x1440, 60 fps, AAC 256k). The picture is the PS2's 4:3 frame (pillarboxed in a wide window like the Drakan 2 movies).
  The first run on the development PC: 2641 frames, 44.02 s of picture and sound, 30.8 MB.
* **Playback** (`drakan_intro_movie.cpp`): when `OotF 00 - Intro` finishes loading from a New Game (not from a save) and the file
  exists, a black cover with the picture (`HudSlot::Movie`, one dynamic texture rewritten per picture) hides the live level, the
  movie's sound is mixed into the audio output (`AudioOutput::setExternalSource`) and the game's own sound is silenced
  (the SPU2 keeps running). The picture follows the display (one picture per present when the display runs at about the movie's
  rate, otherwise the audio clock). The live level keeps running unseen and does the hand-over to Ruined Village as before. The
  cover stays through the end of the movie; when the next level is loading and the movie is over it goes and the game sound
  returns. When the movie ends first or you press Esc, Start, Cross, Circle, or Triangle, the picture fades to black and
  the live level takes its exit. Without the file, or with `DRAKAN_OOTF_INTRO_MOVIE=0`, the live level plays and Esc takes
  the exit directly.
  `DRAKAN_INTRO_MOVIE_LOG=1` logs every repeated or skipped picture under `[intro-movie]`.
* Not covered: a widescreen picture (the movie is the 4:3 frame), the host subtitle band (the Intro has no speech), a save made
  during the Intro.

## HD textures for converted OotF mods

One command after converting (campaign pack, multiplayer arenas, any pack):

```sh
node --no-warnings editor/scripts/ootf-convert.ts ... --out <pack.zip> --hd [--hd-out <dir>]
# or on existing packs, any number at once:
python -I analysis/scripts/ootf_hd_pack.py <pack.zip> [<more.zip> ...] [--out dist/DrakanPC/textures]
```

It runs `hd_pack.py modextract` per zip (every SRSC member: level splat TXDs, `PROCTEES.TXD`, `RESOURES.TXD`, the per-pack model and
creature texture files, hashed like the runtime) into the shared index `build/hdpack-mod`, then one `upscale` (Real-ESRGAN) into
`dist/DrakanPC/textures`, merging `alias.txt`. Incremental: zips unchanged since the last index are skipped (`zips.json`), hashes that
already have a PNG are not redone, a failed Real-ESRGAN chunk is retried tiled and then skipped and reported (exit 1, rerun to retry).
Cost for the 13-level campaign plus the 10 arenas: 3129 unique textures, 1382 not yet in the pack, index 18 s + upscale 162 s on an
RTX 5080; the textures folder grows by about 1.2 GB (4969 files, 1.86 GB with the disc pack). Output is never committed. Default
settings (`texture_upscale = auto`, `texture_dir = textures`) apply it; no pack change. Details: `docs/reference/hd-textures.md`.

## Drakan 2 textures for converted OotF objects

Where Drakan 2 has its own texture for the same kind of surface as an Order of the Flame object, the converter copies the disc
texture into the pack instead of converting the PC picture (formats `ootfps2tex.ts`). The copy is byte for byte, so the game
draws it as it draws the disc's own texture and the Drakan 2 HD pack replaces it too (same decoded picture, same hash); the OotF
HD step (`ootf_hd_pack.py`) skips it because the hash is already in `dist/DrakanPC/textures`. The pairs are a curated table of
names and ids (`DEFAULT_PS2_TEXTURE_SUBSTITUTIONS`, each row with a reason), never a guess at conversion time:

| OotF texture | Drakan 2 texture | What |
| --- | --- | --- |
| `Tropical Common#5425` | `LEVELS/LEVEL3ON/LEVEL3ON.TXD#6041` | tropical plant fronds: Drakan 2 ships the same model (same 80 polygons) with this repaint |
| `Mountain World Common#4619`, `Intro Level Common#4619` | `WORLDCON/WORLDCON/WORLDCON.TXD#412` | pine trunk bark (Drakan 2 PineTree01, pine1SNOW) |
| `Mountain World Common#5279`, `Intro Level Common#5279` | `WORLDCON/WORLDCON/WORLDCON.TXD#412` | log bark (Drakan 2 wraps its SnowyLog in it) |
| `Ruined Village#5433`, `Intro Level#116` | `LEVELS/LEVEL2RE/LEVEL2RE.TXD#545` | old tree / oak trunk bark (Drakan 2 Restoration Tree, 256 px) |

Rules: the disc texture must have the OotF texture's aspect ratio (UVs are normalised, so a different size is harmless); a
texture of a skinned model must stay 8 bpp and square or the OotF one is kept; an animated disc texture brings its frames;
several OotF textures naming one disc texture share one copy.

Terrain uses its own family mappings. Grass, dirt and rock variants share a Drakan 2 ground texture where the surface has
a suitable counterpart. In Ruined Village, the darkest scorched tiles use the disc's Mud texture and the grassy edges
use its Grass texture. The terrain blend carries the transition between them. Use `--ps2-terrain 0` to keep the original ground.

* CLI: on by default; `--ps2-textures 0` keeps every OotF texture. `--ps2-texture-map <file.json>` edits the table with
  `[{ "ootf": "<container>#<id>", "ps2": "<disc TXD path>#<id>" | null }]` rows (`null` turns a row off, a new `ootf` adds a
  pair, an existing one replaces it). The disc TXDs are read by file name from `--ps2-txd <dir>`, `<ps2>/txd`, `<ps2>` or the
  hosts dir, else from the disc image (`--iso`, `DRAKAN_ISO`, or `iso` in `dist/DrakanPC/drakan.ini`).
* Editor: Import Order of the Flame levels > "Use Drakan 2 textures where the disc has a matching one" (on by default), with a
  tick per pair and "Add your own pair"; the choice is remembered in the browser and the result line lists what was used.
* Pipeline: `OotfPipelineOptions.ps2Textures` (`{ enabled, off, extra }`) with `OotfPs2Context.readPs2Txd`.

See [the matching survey](../journal/2026-11-08/ootf-ps2-texture-substitution.md) for how the pairs were found and what has
no Drakan 2 counterpart.

The world rows of the 2026-11-17 surveys join these tables (formats `ootfps2world.ts`, `ootfps2worldprops.ts`): 69 building,
rock and wood texture pairs, ground families for the Islands World, Volcanic and Rift World containers and the Mountain
World block floor, and 57 prop rows, most of them the disc's PS2 remake of the OotF dungeon kit. See
[the surveys](../journal/2026-11-17/ootf-world-surveys.md).

The converter detects decorative overlays stored in water layers. Every painted triangle must use a ground material,
and the layer must match one invisible collision floor. The converter transfers the paint onto that floor. For a
translucent overlay, it blends each tile with the nearest visible floor underneath. The normal water conversion handles
liquids, mixed materials, and layers whose materials or underlay cannot be resolved.
[Grotto ice investigation](../journal/2026-11-29/ootf-grotto-ice.md)

Animated liquid texture substitution applies to type 2 water layers. The Volcanic bridge stores its lava on type 0
floor layers. The renderer scrolls their converted lava tile at the source flow rate and gives it raster depth priority
where it shares a face with rock. The level keeps its authored terrain heights and collision.
[Volcanic bridge investigation](../journal/2026-12-05/ootf-volcanic-queen-shilla.md)

The Death Mage coffin pool uses the same floor tile. The converter gives it a copy of the native terrain material
with the source Lava FX damage of 25 HP/s. The tile keeps its terrain reference and uses normal floor collision.
[Coffin-room lava replay](../journal/2026-12-05/ootf-volcanic-lava-contact.md)

The Volcanic Queen casts a fireball before diving. She recovers after impact, pursues Rynn on the bridge, and can
belly-charge before taking off. She can take melee damage throughout the grounded phase. The flier's placed home
identifies this Queen across save restores.
[Queen Shilla fight](../journal/2026-12-05/ootf-volcanic-queen-shilla.md#fight-fix)

## Drakan 2 characters and weapons for converted OotF levels

Where Drakan 2 has the same creature or the same kind of weapon, the converter uses the disc's own model (with its textures,
skeleton, clips and HD textures) instead of the converted PC one (formats `ootfps2model.ts`, table
`DEFAULT_PS2_MODEL_SUBSTITUTIONS`, class names only):

| Group | OotF class | Drakan 2 class | Notes |
| --- | --- | --- | --- |
| Enemies | Troll Leather / Chain / Plate (and their "defense side attack" flankers) | LeatherWartock / ChainTock / PlateTock Center / Flank | same creature and skeleton |
| Enemies | Wartock Leather / Chain / Plate (cut-scene props, engine class 17) | LeatherWartock / ChainTock / PlateTock Center | on by default: the scene Wartok is the disc model and rig; its PC scene clips are retargeted onto the disc rig and its scene attach channels are remapped by joint (rows marked `scene`); turn the row off to keep the PC model |
| Enemies | Orc Leather (purple), Orc Plate (yellow) | Purple Orc Center, Yellow Orc : Center | same creature and skeleton |
| Enemies | Heuge Purple, Heuge Yellow (cut-scene orcs, engine class 17, the models of the two gameplay orcs) | Purple Orc Center, Yellow Orc : Center | on by default, rows marked `scene`: the scene orc is the disc model and rig, PC scene clips retargeted, channels remapped by joint; turn the row off to keep the PC model. Scene Sailors and Death Mages stay PC models (the disc rigs share under half of their joints) |
| Enemies | Spider | Spider | same creature, same 37 joints |
| Enemies | Scavenger | Scavenger | the Drakan 2 creature keeps its melee hit volumes and attacks. Starting health comes from the original Order of the Flame placement or class |
| Enemies | Crimson Dragon, Blade Dragon | Crimson Dragon (Bat), Blade Dragon (Crow) | the disc remakes provide the rigs, animations, and breath. Both creatures keep their Order of the Flame hit points, and their AnimWay Points use the disc clips. The Boss Blade Dragon and Ebon Dragon use their original models |
| Enemies | Ice Dragon | Ice Dragon 1 | optional. The default uses Werokh's original rig so his Grotto scene can play the authored animations. The optional disc model keeps Werokh's hit points, sight range, and field of view |
| Weapons | Short Sword, Long Sword, 2-Handed, Scimitar, Speed Scimitar | Steel Short Sword, Steel Longsword, Steel Two Handed Sword, Steel Scimitar, Iron Scimitar | plain blades |
| Weapons | Mace, Battle Axe, Battle Hammer, club, Goblin Club, Troll Axe | Steel Mace, Steel Axe, Steel Hammer, club, Wood Club, Leathertock Axe - Lev [1] | plain blunt weapons and the Wartok axe |
| Weapons | Long Bow, Heavy Bow, Speed Bow (one PC model), Arrows | Wood Bow: Long, Wood Bow - Arrow Short (the plain quiver) | |

* Enemies are played by the Drakan 2 class (they already were: `PC_CLASS_ALIASES`). By default they keep the disc's own clips;
  `enemyAnimations: 'ootf'` (CLI `--enemy-animations ootf`, editor "Order of the Flame animations on the Drakan 2 model") retargets
  the PC clips onto the disc rig as the converter did before. A row turned off converts the PC model with its own skeleton.
  A row's `pcFields` names plain value fields (hit points, sight) each placed creature takes from its OotF object or class
  as object parameters; the rest stays the disc class's. A class that shares the disc model of such an enemy (a way point)
  maps its clips by name instead of retargeting PC clips over the disc ones.
  Grotto saves from the earlier default upgrade Werokh's saved class when loaded. Arokh's Ice uses the original projectile parameters and effect references. The pack writes the two converted projectile class IDs into `gameplay/ice-breath.ini` so the runtime can restore the primary attack when an older save already has Ice. See [Werokh’s Grotto cutscene and Arokh’s ice breath](../journal/2026-11-29/ootf-werokh-and-ice-breath.md).
* Weapons keep their PC class data (damage, reach, effects, the cloned template); only the model becomes the disc weapon's, a
  model of the host's own `RESOURES.MOD`, named in place (`OotfAssetBuilder.useNativeModel`). One PC model shared by several
  classes takes the first row's model. Magic, elemental and quest weapons (Runeblade, Atimar Blade, Flame Sword ...) are not in
  the table.
* Order of the Flame trap darts keep their PC mesh. The converter writes its `0x0211` strip display list so the PS2 engine
  draws the darts in flight. [Islands cave investigation](../journal/2026-11-30/ootf-islands-dart-trap.md)
* Rynn and Arokh are always the disc's: the player class and the player's dragon are name-mapped onto the Drakan 2 Rynn and
  Arokh. The OotF villagers, Delon, the slaves and the scene-only characters have no Drakan 2 counterpart.
* CLI: `--ps2-models 0` converts the OotF models of the table's enemies and weapons; `--ps2-model-map <file.json>` edits the
  table with `[{ "ootf": "<OotF class>", "ps2": "<Drakan 2 class>" | null, "category"?: "enemies" | "weapons" }]`.
* Editor: Import Order of the Flame levels > "Use Drakan 2 characters and weapons where the disc has the same one", with a tick
  per group and per pair, the enemy animation choice and "Add your own pair"; remembered in the browser.
* Pipeline: `OotfPipelineOptions.ps2Models` (`{ enabled, categoriesOff, off, on, extra, enemyAnimations }`).

See [the model survey](../journal/2026-11-08/ootf-ps2-model-substitution.md).

### Rift World altar

The four Rift World bosses use the retail Order of the Flame head mesh, skeleton, textures, and animations.
The native creature class handles damage and sends death messages to the encounter counter. The heads start
hidden and wake when the timer in Delon's defeat cinematic fires. The converter keeps the authored transforms:
the neck bases sit unscaled at height 58321 on the Inner and Outer Rift portal at the bottom of the chamber
below the altar slab, and the necks rise about 19000 units out of it. The converted skinned head uses the PC
model scale of 2048 world units per model unit, so no object scale is needed. On a quickload the runtime moves
heads that earlier packs saved at height 83000 and scale 0.27 back onto the portal at full size and keeps them
in the chamber's collision layer, and resets the inverse scale those saves kept. The head model gets draw
distance 110000 so the heads stay drawn across the chamber, and its death fields carry the death clip so the
idle loops. Once a head has surfaced, the runtime skips the Primitive Giant per-frame update (message 8) for it,
which would walk it along its saved path; damage and death messages still run. The runtime turns each head
toward Arokh at 1.2 rad/s and starts a breath when he is within 20000 of the head joint.
Arokh's lock-on follows the animated head joint. Ambient,
bite, hit, and death sounds use the Order of the Flame clips. The mounted fight uses the retail breath animation
and the converted Chaos, Guided, and Rapido projectiles.

The Rift World targeting fallback checks the terrain sight ray before it selects a head by Arokh's heading
and retains its active registry reference.
If the encounter counter disappears, the runtime waits for all four deaths before starting the same
ending timer the counter normally starts.

The two Delon cinematics use Rift World object 512 as a Runeblade prop. In the confrontation cinematic, the
converter detaches the prop from Rynn's hand before the scene hides it and returns it to storage.
[Rift World quicksave replay](../journal/2026-12-05/ootf-delon-giants-and-runeblade.md)
[Final boss combat and quicksave repair](../journal/2026-12-05/ootf-rift-final-boss-combat.md)
[Erratic heads: draw distance, native update, idle hold](../journal/2026-12-06/ootf-rift-heads-erratic.md)
[Heads anchored on the rift portal](../journal/2026-12-06/ootf-rift-heads-portal.md)

## Authored models for converted OotF characters

Characters with no Drakan 2 counterpart can be drawn with a new mesh built in Blender (formats `ootfauthored.ts`). The
files are `drakan-authored-model/1` JSON in `scripts/buildtool/kit/models/` (the Boss Blade Dragon, the Ebon Dragon
and others), written by `analysis/scripts/blender/*_model.py` through `authored_export.py`. They hold geometry only: positions
in Blender space (metres, Z up), triangles counter-clockwise from outside, one slot per material.

At convert time the converter replaces the named PC model's LOD 0 on the PC skeleton, so the PC clips, hit spheres, scene
channels and the synthetic jaw keep working:
* **Placement:** (x, y, z) to PC (x, z, y), a mirror, so the Blender winding is already the PC one (PC meshes are
  clockwise from outside). `fit`: `height` or `extent` scale onto the PC LOD 0 box; `joints` warps the mesh piecewise per
  axis so the file's `landmarks` (PC joint name to Blender position) land on the PC joints' bind positions.
* **Textures and UVs** come from the player's own PC model: each triangle is projected onto the nearest PC triangle (of
  the slot's `pcTextures`, else every opaque one), with the UVs held within 10 % past that triangle. Triangles skinned
  mostly to a `radialJoints` joint (default `head`) are projected along rays from that joint instead.
* **Weights** are the barycentric mix of the closest PC surface point, capped at 4 joints, unless the file carries its own.
* `keepPcJoints`: the PC part of those joints stays (smoothed once) in place of the authored triangles: Delon keeps his
  1999 head and face texture on the new body.
* `kit/models` supplies the Boss Blade and Ebon Dragons, the goblin, tick, and drone. The Crimson and Ebon Knights,
  Succubus, Queen Shillah, and Death Mages use authored models with baked textures. The Rift World boss uses the
  retail head model. `kit/models-draft` is for models that do not yet beat the 1999 ones and is not
  loaded. Every authored human is a draft: the owner kept the 1999 Delon, Julian, villagers, slaves, farmer, Rimril,
  wounded, rack victim and Tuiri, because the remodels read blockier than the 1999 ones up close (necks, hands, shoulders). See the 2026-11-17 journal.
* A slot can carry the model's own texture (`texture: "image"`, `image: <PNG beside the file>`, the file's own `uvs`):
  original art baked with `analysis/scripts/blender/own_texture.py`, written 8 bpp at 256 px. The PNGs are accepted by
  the repository guard through `kit/models.sha256` and `kit/models-draft.sha256`
  (`scripts/buildtool/pin_model_textures.py` rewrites them after a bake).
* Off with the model upgrade (`--model-upgrade 0`). CLI `--authored <dir>`; the build passes the kit folder and converts
  again when a file changes. Preview without the game: `dump-pc-model.ts ... --authored <json>`.

## Menus and HUD (UI skins)

The modern menus (title, pause, Options pages) and the multiplayer HUD read a small INI file, so a pack can rename and
reorder entries, restyle the theme and change a few layout numbers without code. Engine neutral: the file only names
stable ids (`new_game`, `pause.root`), so another front end (for example Unreal UMG) can read the same data. Code:
`runtime/gameui/include/gameui/UiSkin.h`; editor: the **Menus** dock tab (Level mode), `editor-core/src/uiskin.ts`.

Where it comes from, later keys win: `ui.ini` next to `drakan.exe`, `DRAKAN_UI_SKIN=<file>` (testing), then
`ui/*.ini` of every enabled pack in load order (`ModManager::uiFiles()`); a campaign pack's files only while that campaign
is chosen on the game card ("Campaign packs"). The game logs `[ui] skin <source>: N setting(s)`
and one line per rejected key. A pack ships only the lines it changes. `configs/ui/default.ini` lists every key with its
compiled-in default (generated and checked by `gameui_skin_test`; `DRAKAN_WRITE_DEFAULT_SKIN=1` rewrites it); loading it
changes nothing.

```ini
[theme]            ; name = #RRGGBB or #RRGGBBAA; accent sets ember and a matching glow (explicit keys still win)
accent = #20C0A0
size_body = 26     ; size_title / size_heading / size_body / size_small / size_numeric, design units (1920x1080)
[hud]
accent = #FF3366   ; respawn countdown, chat names, results highlight, Co-op banner
[layout]           ; title_column_w, title_row_h, title_row_step, title_centre_y,
title_row_h = 64   ; pause_menu_x, pause_menu_w, pause_panel_y, pause_row_h, pause_row_step
[rows]             ; page = ids in order; ids left out are hidden
title.main = new_game, continue, load_game, options, quit
pause.root = resume, options, save, load, quit
[strings]          ; 
 for a line break
title.row.new_game = Begin Anew
title.desc.new_game = A fresh start.
pause.row.resume = Return to Game
```

Pages: `title.main`, `pause.root`, `pause.options`, `pause.audio`, `pause.controller`. Row ids are the snake_case of the
row (`pauseRowId` / `titleRowId`); every colour, string key and default is in `configs/ui/default.ini`. Rules: a
listed id the game has no use for right now (Continue without a save, Multiplayer when disabled) is skipped; a list with
no known id falls back to the default order; entries cannot be added, only reordered, hidden and renamed (the actions are
engine code). Hiding Quit / Back is allowed; the editor warns. The Back hint on the pause menu ("Resume") and the page
titles are not skinnable yet. Screens read the skin when built, so it applies from the next launch.

Use `report_issue` in `title.main` and `pause.root` to place **Report an Issue**. The game shows that row when
issue reporting is enabled. Use `title.desc.report_issue` to customize the title menu description.

The Menus tab edits all of this with a 2D mock preview (layout and colours; fonts and art are the game's), stores the
work in the browser, exports `ui/menus.ini` as a zip or into the mods folder, and the project export includes it when it
changes anything.

## Subtitles of a pack's voice clips

The engine shows the text of a sound descriptor (SDB `0x0302`, flag `0x2000`) only for actors with a speech controller
(the player, talking NPC classes); a cut scene's camera or narrator plays clips without one. A pack can therefore store a
clip's subtitle as **timed pages** in its descriptor text:

```
[[<start s>]]first page[[<start s>]]second page[[<end s>]]
```

Seconds count from the clip's first sample; a page ends where the next mark stands, and a last page without an end mark
ends with the clip. The runtime (`drakan_clip_subtitles`) starts the pages when the clip takes an SPU2 voice, whichever
actor plays it, and draws them with the narration subtitle band on the audio clock (`reference/subtitles.md` section 10).
Text without a leading mark is left to the engine. `[subtitles] narration` in `drakan.ini` and the game's own
Options > Audio > Show Subtitles switch them; a descriptor text holds at most 1000 bytes (cp1252).

The Order of the Flame converter fills these from a **subtitle file** (`ootf-convert.ts --subtitles <json>`), because
the PC game has no subtitle text: `analysis/scripts/ootf_subtitles.py --ootf <install> --out build/ootf-subtitles/english.json`
exports the clips the PC sequences play (`editor/scripts/ootf-speech.ts`), transcribes them on the player's machine
(faster-whisper, CPU) and writes one line per clip:

```json
{ "format": "drakan-subtitles", "version": 1, "language": "english",
  "lines": [ { "bank": "<pc sound bank, lower case, no extension>", "id": 9, "name": "...", "duration": 10.7,
               "cues": [ { "start": 0.0, "end": 4.9, "text": "..." } ] } ] }
```

Several files can be given, separated by `;`: a later file's lines replace an earlier one's (an emptied line removes that
clip's subtitle), so a file corrected by the player or a pack author wins over a fresh transcription. The tool keeps the
lines of an existing output file, stores each line's `confidence`, flags unsure ones with `review: true` and writes them to
`--review <txt>`. The speech model it needs is listed in `BUILDING.md`; the tool names it and its size and stops instead of
downloading it unless `--allow-download` is given.

Only dialogue and narration are shown. A line may carry `"kind"`: `dialogue` (the default), `narration`, `bark` (a voice
the game plays by itself: an idle mumble, pain, attack or taunt lists) or `effect` (a scene sound that is not speech, such
as a moan or a grunt the speech model wrote as words); barks and effects get no text. The converter marks a line as a bark
when the PC data has a class default or a level object play its clip outside a sequence (`listObjectSounds`,
`classifySubtitleLines`; the convert log names each one), and the tool writes the same kind from the export's
`played_by`. A kind in a file always wins, and a line with a `kind` and no `cues` only sets the kind and keeps the text of
an earlier file, so a short hand-written list such as
`{ "bank": "common/fx/fx", "id": 891, "kind": "effect", "kindReason": "a moan" }` added last to `--subtitles` withholds
a line without editing the transcription. A later line without a kind keeps the earlier line's kind. Drakan 2 does the
same on its disc: its creature voices carry the speech flag with an empty text.

The file is engine-neutral (keyed by the PC sound bank and id, times relative to the clip) and can be corrected by hand; the
pack carries the lines it used as `story/subtitles.json` beside the engine's copy in the descriptors. It is game text made
from game audio: keep it under `build/` or `local/`, never in the repository.

**Class-default sounds.** The Order of the Flame converter also converts the sounds a PC class names in its own sound
fields (death, hit and alert voices, door, weapon, rope, ambient and map-chime sounds) and writes them into the converted
class by field name; template fields the PC class lacks or leaves without a sound keep the Drakan 2 template's sound
(`--class-sounds-clear 1`, pipeline `classSoundsClear: true`, empties the latter instead). OotF creatures cloned from a different
Drakan 2 creature (Succubus and Queen from gryphons, Drone from the crow, Crimson and Ebon Knights from Wartoks and
Maulgak) have their template voice fields emptied unless the PC class has its own sound there:
`DEFAULT_TEMPLATE_VOICE_CLEARS` in `ootfclasssounds.ts` (rows `{ ootf, template, fields?, why }`, default fields the creature
voices, footsteps kept); `--class-sound-clears <json>` (pipeline `templateVoiceClears`) replaces the list, `[]` turns it off. A PC "Sound Effect Object" (a torch's crackle) fills the PS2 "Looping Sound", and a clip only a looping field plays
gets the loop flag. "Picked Up Sound" keeps the template's: with a converted clip there the engine plays no pickup sound at
all. Name-mapped Drakan 2 classes (Rynn, Arokh, same-named creatures and items) are Drakan 2's own records
and keep their sounds, as do enemies shown with a Drakan 2 model. `ootf-convert.ts --class-sounds 0` (pipeline
`classSounds: false`) keeps every clone's template sounds; `DRAKAN_DBG_CLASSSOUNDS=1` logs each field
(`ootfclasssounds.ts`, `journal/2026-11-14/ootf-class-sounds.md`).

The Order of the Flame miner classes (`male slave`, `male slave2` and `male slave3`) name their death voice in
the PC animation header. When their class death-sound list is empty, conversion resolves that sound in the
animation's database and writes it into the converted class's `Death Sounds` list.

Rift Crystal's `Lightning Trap 01` takes its starting direction from the rotating emitter and uses an unbranched
bolt, as in the PC trial. Conversion clears the template's random direction and branch count for this class.
The generator releases a bolt every 0.5 seconds. Bolts retain their damage, lifetime and forward-cone target search.
