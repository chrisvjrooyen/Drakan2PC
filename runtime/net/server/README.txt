DrakanServer: dedicated server for Drakan PC multiplayer
========================================================

DrakanServer runs a co-op campaign or a deathmatch session that stays up while players come and go. It never runs
the game or reads the disc's content: it only keeps the match state and passes the players' moves between them. The
first-time setup only looks at the game folder (for the disc image, mods folder and map pack) and reads the disc
image's SYSTEM.CNF to tell which disc players need. Players
join it from the game with Multiplayer > Join Game, the same way they join a friend's game. Windows and Linux
players join either the Windows or the Linux server: the network protocol is the same.

Quick start (Windows)
---------------------
1. Unzip this folder anywhere and double-click DrakanServer.exe. The first time, the window opens on the setup (see
   First-time setup); the server starts when you press Finish and start the server. After that it starts with the
   settings in server.ini. Allow it through the Windows firewall for your private network when Windows asks.
2. The top of the window shows "Players join at" with this PC's address and port, for example 192.168.1.20:47800.
   Players on the same network see the server in Multiplayer > Join Game; others choose Add Server and type that
   address.
3. In the lobby every player presses Ready; the match starts when everyone is ready (or once `auto-start` players
   are connected), or when you press Start match now.

First-time setup
----------------
Until server.ini has `setup-done = yes`, DrakanServer.exe opens on the setup page and DrakanServerConsole.exe (or
./DrakanServer on Linux) asks the same questions in the terminal, and the server does not start. The steps:
  1 The game     the Drakan PC folder you start the game from (with drakan.exe). The setup takes the disc image
                 (drakan.ini's `iso`, or a Drakan*.iso beside it), the mods folder and your mp_maps.ini from it.
  2 The disc     the disc image; only its SYSTEM.CNF is read, to tell PAL from USA. Required disc profile is a
                 dropdown: any disc, PAL (Europe) SCES-500.06 or USA (NTSC-U) SCUS-97128.
  3 Mod packs    the mods folder, then dropdowns with a tick box per pack: the packs every player must have, and
                 the packs the server list names.
  4 Map packs    Add or remove mp_maps.ini files or ZIP packs containing maps/*.ini.
  5 The server   name, UDP port, game type and password.
Finish saves the answers to server.ini (`setup-done = yes`) and starts the server; Finish without starting only
saves. The console: Enter keeps the value in [brackets], `none` clears it, `quit` leaves without starting or
saving. Run it again with Settings > Run setup in the window, or `DrakanServer --setup`. --headless, piped input and
--no-config never run the setup: a service starts with the settings as they are.

The server window
-----------------
Header      Running or Stopped, the match phase, game type, level, players and uptime, and Start server /
            Stop server. Stop tells the players and closes the port; the window stays open.
Players     Everyone connected: id, name, team, Ready, score, kills / deaths, ping, and their role (Host = connected
            the longest; World owner = in co-op, runs the level's creatures for everybody). Kick asks first and can
            give a reason that every player sees. Below the table you can send a message to every player.
Match       This match: the map's picture, Start match now (also with nobody connected), End match, Restart
            match, Next map, and on the results screen Rematch and Back to lobby. Next match: choose the game type
            (co-op, deathmatch, team deathmatch or a custom game mode), the co-op campaign and the level or map
            (with its picture; campaign levels show a card with the level's name), then Apply. In the lobby the
            change applies at once; during a match it applies when the match is over. Match rules: kills to win,
            match length, slots, password and the other rules a running match takes at once.
Maps        The map rotation: tick the maps that may be played, order them with the arrows (the picture of the
            selected map shows beside the list). Next map, the map vote and nextmap only use these maps.
Co-op       The co-op characters players may pick (tick the allowed ones; Rynn is always allowed), the campaigns
            found in the mods folder, and the co-op saves the server keeps: Launch (the next match starts from
            it), Start fresh, Rename, Delete and Import (Browse for a .dsave file).
Mods        The mod packs in the mods folder with their id, version and description. Tick Required for the packs
            every player must have and Shown for the packs the server list names; Rescan reads the folder again.
Settings    Every server.ini setting with a short explanation (hover the (?) mark). Edited fields turn gold;
            Apply changes uses them. The badge on the right says when a change takes effect: "now" (also during a
            match), "next match" (in the lobby) or "restart" (stop and start the server). Settings that take a file
            or a folder (game-folder, iso, log, command-file, maps, mods-folder, saves-folder) have a Browse button
            that opens the
            Windows file or folder picker; a file inside the server's folder is stored as a relative path. Save to
            file writes server.ini and keeps its comments (Browse picks another file); Reload file reads it again
            (Browse picks the file to load).
Server log  Everything the server reports. The line at the bottom takes the console commands below (Tab completes
            a command, Up and Down recall earlier ones). Every button in the window runs one of these commands, so
            the window and the console can do the same things.
Closing the window stops the server; when players are connected it asks first, then tells them.

Ways to run it
--------------
Windows has two programs in this folder. They are the same server with the same settings and commands:
  DrakanServer.exe                the window. Double-click it, or start it from a shortcut or a terminal; no
                                  console window appears.
  DrakanServerConsole.exe         the text console in the terminal you start it from (Command Prompt, PowerShell,
                                  Windows Terminal): type the commands below. Use it for scripts too.
  DrakanServerConsole.exe --headless   no window and no prompt: for a service, a scheduled task or a remote shell.
                                  The log goes to the terminal (if any) and to the `log` file. Commands still work
                                  from piped input and from the `command-file` setting (see Running as a service).
  DrakanServerConsole.exe --window     the window, from a terminal that keeps showing the log.
DrakanServer.exe also accepts --console and --headless, but a terminal does not wait for a window program, so type
commands into DrakanServerConsole.exe instead.
On Linux the program is ./DrakanServer: the text console by default, --headless for services, and no window.
Ctrl+C, `quit`, closing the window or the terminal, and a service stop all tell the players before the server
exits.

Console commands
----------------
Type these in the window's command line or in the console. Words with spaces go in double quotes
("Big Bob"). `help <command>` explains one command, `help <setting>` one setting.

  help [command or setting]       list the commands, or explain one.          help kick
  status                          the server (running or stopped, the addresses players type, uptime), the match
                                  (phase, game type, level, players, countdown), settings waiting for the next
                                  match or a restart, and the player table.  status
  players                         the player table: id, name, team, ready, score, kills / deaths, ping, (host)
                                  and (world) for the co-op world owner. Also: who
  kick <id|name> [reason]         remove a player; with a reason, everybody is told why.  kick 3 too much lag
  say <text>                      a message to every player.                  say Next match in five minutes
  start                           start the match from the lobby now (with the start countdown), also with nobody
                                  connected: the match runs empty and players who join later drop into it.
  end                             end the running match; the results screen shows.
  nextmap                         lobby: switch to the next multiplayer map that fits the game type; results
                                  screen: like the host's Next map button; during a match: the next match plays
                                  the next map.
  rematch                         results screen: the same map and rules again.
  lobby                           results screen: everybody back to the lobby.
  restart                         during a match: end it and start the same map again; lobby: start; results:
                                  rematch.
  mode <coop|dm|tdm|game mode> [level]
                                  change the game type for the next match: coop, dm (deathmatch), tdm (team
                                  deathmatch) or a custom game mode id (see modes). The level goes back to the
                                  first that fits unless you name one.        mode dm Surdana Meadow
  level <code or name>            change the level (co-op) or map (deathmatch) for the next match. Also: map
                                                                              level 2A
  levels                          list the levels of the chosen co-op campaign.
  maps                            list the multiplayer maps: players, spawn points, pickups, air or ground rules,
                                  the game types each fits, and * for the maps in the rotation.
  modes                           list the custom game modes.
  rotation [add|remove|move|clear] [map] [position]
                                  show or edit the map rotation (the maps that may be played, in order). add puts
                                  a map at the end, remove takes it out, move <map> <position> moves it (1 = first),
                                  clear allows every map.            rotation add Hill of Fire (ground)
  characters [allow|deny|all] [character]
                                  show the co-op characters with yes / no for allowed, or allow / deny one (a name
                                  or an id); all allows every one. Rynn is always allowed.  characters deny Monk Boss
  mods [require|optional|rescan] [pack id]
                                  list the mod packs in the mods folder (id, name, version, campaign, required),
                                  make one required or optional, or read the folder again.  mods require ootf
  campaigns                       list the co-op campaigns: the disc's and every campaign pack in the mods folder,
                                  with the id for `set campaign`.
  saves [launch|fresh|delete|rename|import] [name] [new name or file]
                                  list the co-op saves the server keeps for the chosen campaign (newest first),
                                  make the next co-op match start from one (launch), start from the level again
                                  (fresh), delete or rename one, or copy a .dsave file in (import).
                                                                              saves launch "2026-12-16 20-15-03 3B"
  set <setting> <value>           change a setting (see the list below). The reply says when it takes effect:
                                  now (also during a match), next match or restart. An empty value goes back to
                                  the default: set password "" (the password itself is never shown or logged)
                                                                              set max-players 6
  get [setting]                   show every setting, or one with its help (the password shows only as (set)). Also:
                                  settings
  save [file]                     write the settings to server.ini (or the file named), keeping its comments.
  load [file]                     read server.ini (or the file named) again and apply it like set.
  server <start|stop|restart>     stop tells the players and closes the port (the window or console stays);
                                  start opens it with the current settings; restart applies port, bind and
                                  tick-rate changes.
  quit                            tell the players and exit. Also: exit, Ctrl+C

Changes made with set, mode, level or the window are used at once but are only kept in server.ini after `save`
(the window's Save to file).

Settings (server.ini and command line)
--------------------------------------
server.ini sits next to DrakanServer (or in the folder you start it from). Every line is `key = value`; lines
starting with # are comments; a key with nothing after `=` keeps its default. Every key is also a command line
option: `DrakanServer.exe --port 47801` overrides `port`. `--config FILE` reads another file, `--no-config` none.
"When" says when a change on a running server takes effect: now; next match (in the lobby: at once when the lobby
is showing, else when the current match is over); restart (server restart).

  key                 default        when        meaning
  game-folder         (empty)        now         the Drakan PC game folder the setup takes the disc image, mods
                                                 folder and map pack from. The server never runs the game.
  iso                 (empty)        now         the disc image; the setup reads only its SYSTEM.CNF (PAL or USA).
  port                47800          restart     UDP port players connect to. The LAN list finds 47800 to 47809.
  bind                (empty)        restart     listen on one IPv4 address of this PC only (empty = every card).
  name                Drakan Server  now         the name in the server list (up to 32 characters).
  password            (empty)        now         players must type it to join (up to 24 characters; empty =
                                                 open). New joins need it at once; players already in stay.
  max-players         8              now         player slots, 1 to 16 (never below the players already in).
  mode                dm             next match  coop = the campaign together, dm = deathmatch, tdm = team
                                                 deathmatch.
  teams               2              next match  2, 3 or 4 teams in standard team deathmatch. Allow at least one
                                                 player slot per team. Custom modes set their own team count.
  arena-group         all            next match  all maps or one imported group. Choose air for Dragon's Duel,
                                                 ground for foot combat or master for Dragon Master.
  campaign            (empty)        next match  co-op: the campaign; empty = the disc's own, else the campaign id
                                                 of a pack in the mods folder (see campaigns). Its pack becomes
                                                 required.
  level               (empty)        next match  co-op: the campaign level to start from (1A, Surdana, "Level 1A -
                                                 Surdana"); deathmatch: a multiplayer map name or id. Empty = the
                                                 campaign's first level, or the first map that fits.
  map-rotation        (empty)        now         the maps that may be played, in order, comma separated. Empty =
                                                 every map that fits the game type.
  maps                (empty)        next match  mp_maps.ini, a ZIP or a folder pack containing maps/*.ini.
                                                 Repeat the line for each file or pack.
  game-mode           (empty)        next match  a custom game mode id (deathmatch only), for example a capture or
                                                 a lives mode; it also sets the limits it names.
  frag-limit          20             now         kills that win a deathmatch, 0 = no limit. Lowered below the
                                                 leader's kills, it ends the match.
  time-limit          600            now         match length in seconds, 0 = no limit (from the match start).
  damage-scale        3              now         multiplier on the damage of accepted hits (0.1 to 100).
  respawn-ms          3000           now         respawn delay in milliseconds (500 to 60000).
  friendly-fire       no             now         team deathmatch: team mates can hurt each other.
  max-hit-range       900            now         the farthest two players may be apart for a sword hit to count.
  allowed-characters  (empty)        now         co-op characters players may pick, comma separated (empty = all;
                                                 Rynn always). Another pick plays as Rynn and is told why.
  required-mods       (empty)        now         mod pack ids every player must have; others are refused with a
                                                 message naming the missing packs.
  ready-start         yes            now         start the match once every connected player pressed Ready.
  auto-start          2              now         start once this many players are connected (0 = never).
  lobby-countdown     5              now         countdown of auto-start, 0 to 60 seconds.
  start-countdown     5              now         countdown once a match is starting, 0 to 60 seconds.
  results-sec         15             now         seconds the results screen stays up, 1 to 600.
  host-kick           no             now         the player connected the longest may kick others and choose on
                                                 the results screen.
  keep-running        no             now         the match goes on when the last player leaves, and after the
                                                 results the next match starts on its own, with or without
                                                 players.
  start-empty         no             restart     start the first match when the server starts, with nobody
                                                 connected.
  server-saves        yes            now         co-op: keep the world owner's saves on the server (see Co-op
                                                 saves).
  saves-folder        saves          now         where the co-op saves are kept (one folder per campaign).
  saves-max           50             now         uploaded saves kept per campaign, 1 to 1000; the oldest go
                                                 first (renamed and imported saves stay).
  log                 (empty)        now         also write the server log to this file.
  status-sec          0              now         print the player table every N seconds (0 = only on request).
  command-file        (empty)        now         run console commands written to this file, then empty it (for a
                                                 server without a console; see Running as a service).
  tick-rate           30             restart     server updates per second, 1 to 240.
  profile-hash        (empty)        now         only accept games built from this disc: pal, usa, or a profile
                                                 hash in hex (empty or any = every disc). The window has a dropdown.
  mods-folder         mods           now         the folder with the mod packs (only each pack's manifest is read).
  mods                (empty)        now         mod pack names shown in server lists (empty = the required ones);
                                                 the window has a dropdown with a tick box per pack.
  setup-done          no             now         no = the window and the console run the first-time setup before
                                                 the server starts; the setup sets yes.

Examples:
  DrakanServer.exe --mode dm --level "Surdana Meadow" --port 47801
  DrakanServerConsole.exe --config coop-night.ini
Run `DrakanServer --help` for the short list.

Co-op and deathmatch
--------------------
Co-op: the first player to join owns the creatures of the level for everybody. When that player leaves, the player
connected the longest takes over and the session goes on. The party follows the level exits the world owner takes;
players who join later follow the same route. Every player needs their own copy of Drakan PC built from the same
release and disc region, plus any mod pack the server's level or maps come from.

Deathmatch: `level` names a multiplayer map (or leave it empty for the first one). The results screen's map vote and
Next map go through the map rotation (`map-rotation`, or every map the server knows when it is empty); `maps` adds
the maps and modes of a map pack.

For the imported Order of the Flame arenas, select your own ootf-levels.zip under Settings > Map packs, then
choose an arena group on the Match tab. Every versus player needs the selected packs enabled in the same build.
The console accepts the same choices. Replace the example path with your pack's actual location.

  DrakanServerConsole.exe --mode dm --maps "C:\DrakanPC\mods\ootf-levels.zip" --arena-group air
  DrakanServerConsole.exe --mode tdm --teams 3 --maps "C:\DrakanPC\mods\ootf-levels.zip" --arena-group master

Leave level blank for the first compatible map. A selected group rotates in the pack's order after results.
An explicit map-rotation narrows and orders that list. Use the commands maps and modes to check the choices.
Use set arena-group all to go back to all maps. Clear an explicit starting level before changing groups.
The server reads only the manifest and direct maps/*.ini entries of an explicitly selected pack. It extracts
nothing and runs no pack code. A regular mods-folder scan still reads only manifests.

Empty servers and always-on matches
-----------------------------------
`start` (the window's Start match now) works with nobody connected: the match loads and runs, the time limit runs,
and players who join later drop straight into it. Without keep-running, the match goes back to the lobby when the
last player leaves. For a server that is always in a match, set `start-empty = yes` (the first match starts when the
server starts) and `keep-running = yes` (the match never falls back to the lobby; after the results the next match
starts on its own, on the next map of the rotation). Both work in every mode, --headless included:
  DrakanServerConsole.exe --headless --start-empty yes --keep-running yes --mode dm

Changing a running match
------------------------
Settings marked "now" apply at once, also during a match: kills to win, match length, slots, password, server name,
damage, respawn delay, allowed characters, required mod packs, the map rotation and the admin settings. The players'
games show the new limits straight away. A password set during a match keeps out new players only; players already
in stay (kick them to make them join again). The server list shows "password required" at once. Game type, level,
campaign and game mode wait for the next match; port, bind, tick-rate and start-empty for a server restart.

Co-op campaigns, characters and saves
-------------------------------------
Campaigns: `campaign` chooses what co-op plays: the disc's campaign (empty) or a campaign pack (a mod pack whose
manifest says `campaign = "<id>"`, such as Order of the Flame) found in `mods-folder`. Campaign discovery reads
only the manifest of each pack. Every player needs that pack. The players'
games switch to the campaign when they join. `campaigns` lists them, `levels` lists the chosen campaign's levels.

Characters: `allowed-characters` (the window's Co-op tab, or `characters allow|deny`) limits the stand-in characters
players may pick in the lobby. The game's lobby only offers the allowed ones; a player who picks another one anyway
plays as Rynn and is told why.

Co-op saves: with `server-saves = yes` the server keeps co-op saves in `saves-folder`/<campaign> as .dsave files (at
most 4 MB each, `saves-max` uploads per campaign; the oldest go first, saves you renamed or imported and the
launched one stay). The world owner's game (the first player in, who runs
the level's creatures) sends every save it makes into a save slot (Save Game, F5, the save offered at a level exit)
while the match is playing; `saves import <file>` adds one by hand. A launched save starts the next match from the saved
moment: the world owner's game loads it (into a memory card folder of its own, `mc0_coop.server`, never over the
player's saves), the other players start in the save's level. A game checks a save it receives completely before it
writes it, and refuses one that is not a save of its own kind. Only the world owner may send saves, a few at a time; a
game that sends anything malformed is removed. `saves` lists them; `saves launch <name>` makes the next co-op match start from that save; `saves fresh`
starts from the level again. The server never looks inside a save; it only stores the bytes and sends them back.

Mod packs
---------
`mods-folder` (default `mods` next to the server) holds the mod packs, as zip files or folders. `mods` lists them;
`required-mods` (or the Mods tab's Required ticks, or `mods require <id>`) names the packs every player must have
turned on in their game. A player without one is refused with "Missing mod packs: ..." naming them. The server list
shows the required packs (or the names in the `mods` setting) so players know what to install.

Linux
-----
DrakanServer-linux-x64.zip holds the same server for Linux (x86-64, glibc 2.35 or newer: Ubuntu 22.04, Debian 12 and
later). It has no window: it runs the console in the terminal, or --headless as a service.
1. unzip DrakanServer-linux-x64.zip && cd DrakanServer
2. Edit server.ini, then run ./DrakanServer (the console commands above work in the terminal).
3. Open the port for UDP, for example: sudo ufw allow 47800/udp
4. To keep it running after you log out, install drakan-server.service (its first lines say how). It runs the
   server --headless as its own unprivileged user: the program and server.ini stay in /opt/drakan-server owned by
   root (the service can only read them), and the service writes only /var/lib/drakan-server (the log and the
   command file). Stop it with sudo systemctl stop drakan-server.
LAN discovery reaches players on the same network segment only; players elsewhere use Add Server with the Linux
machine's address. A server inside WSL on a Windows PC is reachable from that PC at the WSL address (`hostname -I`
in WSL); other PCs need the port forwarded to it.

Running as a service
--------------------
A service or scheduled task has nobody at a console. Run it with --headless and choose how to administer it:
* Edit server.ini and restart the service (sudo systemctl restart drakan-server, or restart the scheduled task).
  Players are told the server is shutting down.
* Set `command-file`, for example `command-file = commands.txt`. Every second the server looks at that file; each
  line in it is run as a console command and the file is emptied. The replies go to the log. With the included
  Linux service the file is /var/lib/drakan-server/commands.txt:
      echo "kick 3 cheating" | sudo -u drakan tee -a /var/lib/drakan-server/commands.txt
  Whoever can write the file runs the server, so keep it where only the server's own account (and administrators)
  can write: the server's own folder, or its data folder for the service. The server ignores the file (and says so
  in the log) when it is a symbolic link, and on Linux when it belongs to another user or when other users may write
  the file or its folder. There is no network admin port.
* Under the Linux service, `save` cannot write server.ini (it belongs to root): edit /opt/drakan-server/server.ini as
  root and restart the service instead.
* Windows Task Scheduler: action DrakanServerConsole.exe, arguments --headless, start in the server's folder.

Firewall and ports
------------------
The server uses one UDP port (47800 unless you change `port`). Windows asks to allow it the first time; allow
private networks. On Linux open it with your firewall (sudo ufw allow 47800/udp). Players outside your network need
the port forwarded on the router, but see Safety first.

Safety
------
* Game traffic and the password travel unencrypted over UDP. The password keeps strangers out of the match; it is
  not encryption, and anyone who can watch the network can read it.
* Wrong passwords are rate limited: 5 wrong tries from one address, then one more try every 5 seconds.
* Run the server for people you trust, on your local network or a private VPN shared with your group (for example
  a mesh VPN your friends join); do not open the port to the whole internet.
* Admin commands come only from the server's own window, its own console and the command file, never over the
  network. Protect the command file like the server's settings (see Running as a service).
* The server runs nothing that comes from players, saves, mod packs or map files: saves are stored as opaque bytes
  under the saves folder with names the server makes, mod packs are only read for their manifest, and every message
  from the network has fixed size limits.

DrakanServer is free software under the GNU General Public License version 3 (LICENSE.txt). Source code:
https://github.com/chrisvjrooyen/Drakan2PC
