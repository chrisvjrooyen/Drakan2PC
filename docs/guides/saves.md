# Saves & updates

Save files are part of your local game data. Back them up before moving to another installation or making manual configuration changes.

![Modern save browser with a Surdana save preview](https://github.com/chrisvjrooyen/Drakan2PC/releases/download/site-media-20261028/save-browser.jpg)

## Windows and Linux save locations

On Windows, open the **play folder** shown in the build summary. This is the folder with `drakan.exe`. The default is `dist\DrakanPC` inside the builder folder. If you chose a custom play folder, use that location. Look for `mc0`, `mc1`, and campaign cards such as `mc0_ootf` for Order of the Flame.

On native Linux, the default play folders are `dist/DrakanPC-linux` for PAL and `dist/DrakanPC-usa-linux` for USA.
AppImage saves are in `drakanpc/appimage` for PAL and `drakanpc/appimage-usa` for USA under `$XDG_DATA_HOME`
(defaults to `~/.local/share`). Use the matching disc edition when restoring saves. `DRAKAN_MEMCARD_DIR` can override
the card location.

Windows versions up to v0.1.11 saved into the builder's work folder instead (`build/game/mc0`, `mc1` and `mc0_<campaign>` inside the folder the builder was installed to), while the `mc0` and `mc1` folders next to `drakan.exe` stayed empty. This was the case in every release, not only in v0.1.11. If you want a backup before updating from one of those versions, copy every `mc*` folder in `build/game`. Do not uninstall one of those versions before updating: their uninstaller deletes `build`, and your saves with it. From the next version on the game saves next to `drakan.exe`. The update copies your existing saves there by itself: nothing is deleted, the old folder gets a note named `saves-copied-to-play-folder.txt`, and if a save slot exists in both places the newer one is used and the other one is kept in `save-backups` next to `drakan.exe` (its `README.txt` lists what is there). The game also copies saves that are missing from the play folder on its first start, in case the build could not.

With the game closed, copy every `mc0` and `mc1` card folder, including campaign folders such as `mc0_ootf`, and your `*.ini` files to a separate backup location. Restore them to the play folder while the game is closed.

### Restoring older Order of the Flame saves

Restore the `mc0_ootf` card or the numbered slot folder with the game closed, then choose the save from **Load Game**
in Order of the Flame. When the game recognizes an older save, it keeps a verified copy under
`save-backups/ootf-auto` beside the campaign card and loads the upgraded state. Your next in-game save writes the
current format. Keep the whole slot folder, including its `.mods` files, when backing up progress.

If your installation has a `save-migrations/ootf` folder, keep it with your backups when moving to a new installation.
It contains the verified conversions for specific historical saves. Rebuilds preserve it.

## Convert English saves between PAL and USA

<!-- media:save-editor-inventory -->

Close the game and back up your slot. In the save editor, choose **Convert slot** and select the
entire slot folder. Extract the new ZIP into the destination game's `mc0` directory. Check that
the numbered slot is free before extracting. The original folder stays intact.

With Python 3.11 or later, the builder also lets you choose an unused destination number.
These examples copy PAL slot 1 to USA slot 4 and USA slot 4 to PAL slot 5.

```sh
python scripts/savetool/savetool.py import-usa "dist/DrakanPC/mc0/BESCES-50006Slot1" "dist/DrakanPC-usa/mc0" --slot 4
python scripts/savetool/savetool.py import-pal "dist/DrakanPC-usa/mc0/BASCUS-97128Slot4" "dist/DrakanPC/mc0" --slot 5
```

For the Windows installer, both editions use `dist/DrakanPC/mc0`. Omit `--slot` to keep the source
number. Slots 1–32 are manual and 33 is quicksave. The command refuses occupied destinations.

Conversion supports English **The Ancients' Gates** slots with a recognized player record. It updates
the main save and companion level files together and keeps the mod records. Install matching mods before
loading. Custom campaigns have their own records and need their original edition. Renaming a folder
alone leaves the player data in the wrong format.

## Quicksave and quickload

**F5** quicksaves during controllable gameplay. **F8** quickloads during gameplay or from the title. These actions can be rebound.

- Both editions reserve slot 33 for quicksave, outside the manual slots. PAL uses `mc0/BESCES-50006Slot33` and USA uses `mc0/BASCUS-97128Slot33`. Each edition loads only its own saves.
- A new quicksave replaces the previous quicksave without an overwrite prompt.
- Quickload discards unsaved progress without a confirmation.
- If no quicksave exists, quickload does not fall back to a manual save.
- The title's **Continue** loads your newest save of any kind, manual or quicksave, by the time it was saved. When that is the quicksave, the Continue row says "Quicksave" next to the level name.
- **Load Game** lists the quicksave as its own page, titled "Quicksave", after the numbered pages (PgUp/PgDn or L1/R1 to reach it). It opens on that page when the quicksave is your newest save. Save Game never shows it, so a manual save cannot overwrite it.
- `[general] quicksave_in_load = 0` in `drakan.ini` hides the quicksave from Load Game and Continue again; F8 still loads it.
- Builds older than 15 November 2026 (for example `bacb3ea`) do not have the Quicksave page yet: there Continue takes the newest manual save and only F8 loads the quicksave.
- Quickload from a death dialog is not currently supported.

<!-- media:quicksave -->

Use manual saves as well, particularly before experimenting with settings. Where save paging is available, PgUp/PgDn or controller L1/R1 move between pages. See the [save reference](../reference/save-slots.md).

<!-- media:title-continue -->

<!-- media:load-game -->

## Browser saves

The browser build stores its virtual filesystem in **IndexedDB**, tied to the browser profile and origin. A hosted GitHub Pages game, a localhost game and a different browser profile do not automatically share saves.

Keep using the same profile and site. Do not clear site storage to troubleshoot a launcher problem unless you intend to remove that profile's stored progress. Private browsing is unsuitable for persistent saves. When the game reports a save-storage error, use **Retry** and resolve it before leaving the page.

The browser player currently has no separate save export/import interface. Do not assume a desktop folder backup includes browser saves. File selections and saved games are different pieces of browser storage.

## Rebuild or update

For Windows Setup or builder ZIP users, see [Update an existing installation](install.md#update-an-existing-installation) for the steps to reuse the same builder and play folders.

For source users, rerun `Build-LocalGame.ps1` with **the same WorkDir** and `-Incremental`. The existing development directory is `build/final-game`:

```powershell
pwsh scripts/buildtool/Build-LocalGame.ps1 -IsoPath "D:/MyDiscs/Drakan.iso" -WorkDir build/final-game -Incremental -Jobs 8
```

The builder refreshes the playable folder and keeps card folders, INI settings and supported optional pack directories, including textures, movies and subtitles. Do not manually copy executable files into `dist`; let the builder stage a consistent installation.

## Moving the game or ISO

The game still reads its ISO during play. A moved or renamed ISO can leave an old path in `drakan.ini`. Update the configuration to the new file location or restore the ISO to its previous path. Keep your backup until you have launched the game and loaded a save successfully.
