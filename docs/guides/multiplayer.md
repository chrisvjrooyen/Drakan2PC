# Multiplayer

Play **deathmatch**, **team deathmatch** or **Quick Frags** in an arena, or follow the campaign together in **co-op**.
You can host from the game or [run a dedicated server](#run-a-dedicated-server) on Windows or Linux.
Each player needs a native PC build from the same release and disc region, with the same required packs enabled.

**Play with people you trust.** Use a trusted LAN or a private VPN for both co-op and arena games.
Lobby passwords and game traffic travel in plaintext. [See the hosting instructions](#hosting-over-the-internet).

Use the LAN list or **Add Server** to find a game. The old master servers are gone. **Dragon Appearance** stays
on the original Arokh.

### Find the multiplayer menus

With **Modern** menus, choose **Multiplayer** for an arena or **New Game > Co-op** for the campaign.
With **Original** menus, click a button below the game's title menu or use a shortcut.

| Open | Keyboard | Xbox pad | PlayStation pad |
| --- | --- | --- | --- |
| Co-op campaign | C | LB | L1 |
| Multiplayer arena | M | RB | R1 |
| Switch Campaigns | G | View | Select |
| PC Menu | P | Y | Triangle |

**Switch Campaigns** appears when you have more than one campaign installed. **PC Menu** also lets you pick
Co-op or Multiplayer with the arrow keys or D-pad. Back returns to the page you came from. You can keep
Original menus for solo play and use the same player profile, LAN list and lobbies as players using Modern.

## Play against each other (deathmatch)

### Host a game

1. On the title screen choose **Multiplayer**.
2. Set your **Player Name** and **Player Color**, then choose **Host Game**.
3. Choose a **Level Group** and **Map**. The three included arenas are Surdana Meadow, Skeleton Square and The Depths.
   Installed maps are marked **(custom)**.
4. For standard play, set **Number of Teams** to **No Teams** for deathmatch or choose 2, 3 or 4 for team deathmatch.
   Set **Friendly Fire**, **Kills Limit** and **Time Limit** as needed. For **Quick Frags** or another compatible
   custom ruleset, use **Game Mode**. The ruleset sets its own teams and limits.
5. Set **Maximum Number of Players** (2 to 12). Both the map and the lobby need at least one slot per team.
   Use a unique **Password** if you want to limit who can join.
6. Choose **Begin Game**. When everyone in the lobby has pressed **Ready**, press **Start Match**.

To remove someone from the lobby, use the arrows to select their name.
Check the name, then choose **Kick player**.

### Order of the Flame arenas

Install the converted arena pack on every player's PC and enable it before launching the game. **Level Group**
offers each group when a compatible map is installed. The group selects the arena rules. You can play them
individually or in teams.

| In-game level group | Dedicated server `arena-group` | How you play |
| --- | --- | --- |
| Air Only | `air` | Dragon's Duel starts players on their dragons. |
| Ground Only | `ground` | Fight on foot. |
| Master of the Dragon | `master` | In Dragon Master, take the Soul Crystal to claim the dragon. |

### Join a game

1. Choose **Multiplayer > Join Game**. Games on your local network appear by themselves (blue rows), sorted by ping.
2. For a game over the internet, choose **Add Server** and type the host's address and port (for example `203.0.113.5:47800`).
3. Select the game and choose **Connect** (enter the password if it has one). In the lobby, press **Ready**.

### During a match

| Key | Action |
| --- | --- |
| F4 (hold) | Scoreboard: kills, deaths and ping per player |
| F6 | Chat |
| Esc | Pause menu (Quit to Title leaves the match) |

When the match ends, click a map card or press **Q** or **E** to vote. The highlighted card shows your pick.
The host chooses **Back to lobby**, **Next map** or **Rematch**.
On a dedicated server the operator controls the result. With `host-kick = yes`, the longest-connected player
can also kick players and choose what happens after the match.

## Play the campaign together (co-op)

1. On the title screen choose **New Game > Co-op** (Modern) or **Co-op** (Original).
2. The host chooses **Host Game**, picks a level from the selected campaign and chooses **Begin Game**.
   Friends choose **Join Game** and connect as above. For a campaign from a pack, everyone needs that pack enabled.
3. Players share creatures and cannot hurt each other. The host takes campaign exits for the party. If a guest reaches the exit first, they stay in the current level until the host takes it.

A player who joins after the host has moved on starts at the match's starting level and follows the host's recorded exits in order. They see the party when they reach its current level. If the game reports that the route is too long, start a new co-op match at the level you want to play.

Each player mounts and controls their own Arokh wherever the campaign lets them. Other players see the dragon and rider. When a player dismounts, their dragon stays at its last position. If a selected character is unavailable in a level, other players see Rynn in their place.

Save Game and F5 save to your own local slots. To load a save, leave the match and use Load Game or F8 from the title. A save restores your local campaign. To play together again, set up a new co-op match and select a starting level. On a [dedicated server](#co-op-campaigns-and-saves-on-a-server) the saves of the player who runs the level are also kept by the server, and the next match can start from one.

If the host quits, the game ends for everyone. To keep a session running while players come and go, use a [dedicated server](#run-a-dedicated-server).

## Run a dedicated server

A dedicated server keeps a co-op campaign or a deathmatch running on a PC of its own, with nobody playing on it. Download
`DrakanServer-win64.zip` (Windows) or `DrakanServer-linux-x64.zip` (Linux) from the same
[release](https://github.com/chrisvjrooyen/Drakan2PC/releases/latest) as your game. A standalone server can run
without a disc image. Windows players join a Linux server like any other.

1. Unzip the folder and open `DrakanServer.exe`. First-time setup can find your game folder, disc region, mods
   and map packs. Standalone operators can leave the game and disc paths empty. Choose a server name, UDP port,
   game type and optional password, then select **Finish and start the server**. Use **Settings > Run setup** to repeat.
2. Under **Match > Next match** choose the game type and level. Pick a campaign level such as `1A` or `Ravenshold`
   for co-op, or a map such as `Surdana Meadow` for deathmatch. Leave the level blank for the first compatible
   choice. Allow the server through the Windows firewall on your private network. Use **Copy** to share the address.
3. Players choose **Multiplayer > Join Game**. The server appears in the list on the same network; otherwise use **Add
   Server** with the server PC's address and port (for example `192.168.1.20:47800`).
4. In the lobby every player presses **Ready**. The match starts when everyone is ready, or once `auto-start` players
   have joined.

In co-op the first player to join controls the level's creatures for everybody. If that player leaves, the player who
has been connected longest takes over and the game goes on. The party follows that player through level exits, and
players who join later follow the same route.

### Set up versus modes

Use **Settings > Number of teams** for team deathmatch. To add converted arenas, select the pack under
**Settings > Map packs**. Choose **Arena group** on the **Match** tab and apply the change. Save to file to keep
the settings. The console and Linux server use the same `server.ini` keys. For example, this selects three teams
and the Dragon Master maps in a pack stored alongside the server in its `mods` folder.

```ini
mode = tdm
teams = 3
maps = mods/ootf-levels.zip
arena-group = master
level =
```

* Choose `arena-group = all` to include all compatible maps. An explicit `map-rotation` narrows the selection and
  controls the order. Clear a fixed `level` before switching groups if the new group doesn't include it.
* For Quick Frags, use `mode = dm` and `game-mode = instagib-lite`. Clear `game-mode` to return to standard rules.
  Use the console commands `maps` and `modes` to see what's available.
* A `maps` line accepts a map INI file, ZIP pack or unpacked pack folder. Repeat the line or `--maps` to add more.
  Every versus player needs **all** selected ZIP or folder packs enabled, even on the built-in arenas.
  For a standalone INI file, install the corresponding map and mode definitions on each client.
  Putting a pack in `mods` alone makes its campaign visible but doesn't select it as a source of arenas.

### The server window

To share the server address, choose the network you play on in **Join address** and press **Copy**.
Use **Collapse** on the server log to make more room for the current tab.

In **Settings > Appearance**, choose **Retro (Order of the Flame)** for bronze frames and dark stone,
or **GitHub Pages** for the look of this site. The window previews the theme immediately. Choose
**Undo changes** to go back, or **Apply changes** and then **Save to file** to keep it for the next launch.
You can switch while a match is running. In `server.ini`, the choices are `theme=retro` (default) and `theme=pages`.

* **Players**: everyone connected with team, Ready, score, kills / deaths, ping and role (Host, or World owner in
  co-op). **Kick** asks first and can give a reason every player sees. Send a message to everyone below the table.
* **Match**: the picture of the map being played, start the match now (also with nobody connected), end it, restart
  it, go to the next map, and on the results screen Rematch or Back to lobby. Under **Next match** pick the game type
  (co-op, deathmatch, team deathmatch or a custom mode), the co-op campaign and the level or map, with its picture,
  then **Apply**. In the lobby it changes at once; during a match it waits until the match is over. Campaign levels
  show a card with the level's name (their pictures come from the game disc, which the server does not have).
* **Maps**: the map rotation. Tick the maps that may be played and put them in order with the arrows; the picture and
  details of the selected map show beside the list. Next map and the map vote only use the ticked maps.
* **Co-op**: the campaign (the disc's, or a campaign pack such as Order of the Flame from the `mods` folder), the
  characters players may pick in the lobby (Rynn is always allowed), and the co-op saves the server keeps: **Launch**
  starts the next co-op match from one, **Start fresh**, **Rename**, **Delete** and **Import** (pick a `.dsave` file).
* **Mods**: the mod packs in the server's `mods` folder. Tick **Required** for the packs every player must have turned
  on; a player without one cannot join and is told which pack is missing. **Rescan** reads the folder again.
* **Settings** lists every `server.ini` setting with a short explanation. Type in **Find a setting** to filter the list.
  Each badge tells you when a change takes effect. **Now** includes changes during a match, such as the kill
  limit, match length, slots, password and server name. Other changes wait for the **next match** or a
  **restart** (Stop and Start the server). Settings that take a file or folder have a **Browse** button.
  **Save to file** writes `server.ini` and keeps its comments. Open **File** to save as or load from another file.
* **Server log**: what happens on the server, and a command line for the console commands below.

Closing the window stops the server; players are told it is closing.

### Console and headless

Every button in the window is also a console command, so you can run the server without the window:

* `DrakanServerConsole.exe` (in the same folder) runs the text console in the terminal you start it from.
* `DrakanServerConsole.exe --headless` runs with no window and no prompt, for a scheduled task or a service. Commands still
  work from piped input, or from a file named by the `command-file` setting (each line is run, then the file is
  emptied; keep that file where only the server's account can write it). The server has no network admin port.

The commands: `help`, `status`, `players`, `kick <id|name> [reason]`, `say <text>`, `start`, `end`, `nextmap`,
`rematch`, `lobby`, `restart`, `mode <coop|dm|tdm|game mode> [level]`, `level <name>`, `levels`, `maps`, `modes`,
`rotation`, `characters`, `mods`, `campaigns`, `saves`, `set <setting> <value>`, `get [setting]`, `save [file]`,
`load [file]`, `server <start|stop|restart>` and `quit`.
`help <command>` explains one; `README.txt` in the zip describes every command and setting with examples. Every
setting also works as a command line option, for example `DrakanServer.exe --mode dm --port 47801`.

### Always-on servers, passwords and rules during a match

* `start` (or **Start match now**) works with nobody connected: the match runs empty and players who join later drop
  straight in. For a server that is always in a match, set `start-empty = yes` and `keep-running = yes`: the first
  match starts with the server, the match does not fall back to the lobby when the last player leaves, and after the
  results the next one starts by itself, on the next map of the rotation. This works headless too:
  `DrakanServerConsole.exe --headless --start-empty yes --keep-running yes`.
* `set password <text>` during a match keeps new players out at once; players already in stay. `set password ""` opens
  the server again. The server never shows or logs the password, and the server list shows "password required" at once.
* Kills to win, match length, slots, damage, respawn delay, allowed characters, required mod packs and the map
  rotation change the running match at once (`set frag-limit 30`). Game type, teams, arena group, map packs, level
  and campaign apply at the next match, including a restart or rematch.

### Co-op campaigns and saves on a server

* `campaigns` lists the campaigns: the disc's, and every campaign pack in the server's `mods` folder (copy the pack's
  zip file there; the server only reads its description). `set campaign ootf` then `mode coop` plays it; every player
  needs that pack and their game switches to the campaign when the match starts.
* `characters` lists the co-op characters, `characters deny Monk Boss` takes one out of the lobby.
* With `server-saves = yes` (the default) the server keeps the saves of the player who runs the level's creatures (the
  first player in), in the `saves` folder: every time that player saves into a slot (Save Game, F5, or the save offered
  at a level exit), the game sends the save to the server as well. `saves` lists them, `saves launch <name>` starts the
  next co-op match from one (`restart` starts it now): that player's game loads the save, the others start in the
  save's level. The save goes into a separate memory card folder (`mc0_coop.server`), so nobody's own saves are
  touched. You can also bring a save in with `saves import <file>`.

### On Linux

The Linux server runs on x86-64 with glibc 2.35 or newer (Ubuntu 22.04, Debian 12 and later); nothing else needs
installing.

1. Run `unzip DrakanServer-linux-x64.zip && cd DrakanServer`.
2. Run `./DrakanServer` and follow setup in the terminal. Press Ctrl+C to stop. For unattended operation, edit
   `server.ini` first and use `./DrakanServer --headless` to skip setup.
3. Open the port for UDP, for example `sudo ufw allow 47800/udp`.
4. To run it as a service that starts with the machine, use the included `drakan-server.service` (it runs
   `--headless`): its first lines list the commands. Stop it with `sudo systemctl stop drakan-server`; players are
   told, as with `quit`. To kick or message players while it runs as a service, set `command-file` in `server.ini`
   (README.txt shows how).

Players on the same network see the server in **Join Game**; others use **Add Server** with the Linux machine's address.
A server in WSL on a Windows PC is reachable from that PC at the WSL address (`hostname -I` inside WSL).

## Hosting over the internet

Multiplayer uses unencrypted UDP. The lobby password travels in plaintext, and players should trust the people they play with.
For remote games, use a private VPN shared with your group. Allow `drakan.exe` (or `DrakanServer.exe`) through the firewall for that network and
use **Add Server** with the host's VPN address and UDP port **47800** (or the next free port up to 47809). Leave the
router's port forwarding disabled. On a trusted local network, use the game's LAN discovery.

## Make your own arena

Any level can become a multiplayer map in the editor: place spawn points and pickups, choose what stays from the campaign, and export it as a mod pack. Follow [Make a multiplayer map](../reference/editor-guide.md#multiplayer) in the editor task guides, then install the pack on every player's PC ([Install and share mods](mods.md)). All players need the same map pack; a player without it sees "Level files mismatch" in the lobby.

## Problems

- **The game is not in the Join list:** both PCs must be on the same network for automatic discovery; otherwise use Add Server. Check the firewall on the host.
- **"Rejected" or a version message:** all players need the same release of the PC version, built from the same disc region.
- **Level files mismatch:** install the same map pack as the host and restart the game.

Technical details (protocol, dedicated server, server options): [Netcode reference](../reference/netcode.md).
