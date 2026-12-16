DrakanServer: dedicated server for Drakan PC multiplayer
========================================================

DrakanServer runs a co-op campaign or a deathmatch session that stays up while players come and go. It needs no
disc image and no game files: it only keeps the match state and passes the players' moves between them. Players
join it from the game with Multiplayer > Join Game, the same way they join a friend's game. Windows and Linux
players join either the Windows or the Linux server: the network protocol is the same.

Quick start (Windows)
---------------------
1. Unzip this folder anywhere and double-click DrakanServer.exe. The server window opens and the server starts with
   the settings in server.ini. Allow it through the Windows firewall for your private network when Windows asks.
2. The top of the window shows "Players join at" with this PC's address and port, for example 192.168.1.20:47800.
   Players on the same network see the server in Multiplayer > Join Game; others choose Add Server and type that
   address.
3. In the lobby every player presses Ready; the match starts when everyone is ready (or once `auto-start` players
   are connected), or when you press Start match now.

The server window
-----------------
Header      Running or Stopped, the match phase, game type, level, players and uptime, and Start server /
            Stop server. Stop tells the players and closes the port; the window stays open.
Players     Everyone connected: id, name, team, Ready, score, kills / deaths, ping, and their role (Host = connected
            the longest; World owner = in co-op, runs the level's creatures for everybody). Kick asks first and can
            give a reason that every player sees. Below the table you can send a message to every player.
Match       This match: Start match now, End match, Restart match, Next map, and on the results screen Rematch and
            Back to lobby. Next match: choose the game type (co-op, deathmatch, team deathmatch or a custom game
            mode) and the level or map, then Apply. In the lobby the change applies at once; during a match it
            applies when the match is over.
Settings    Every server.ini setting with a short explanation (hover the (?) mark). Edited fields turn gold;
            Apply changes uses them. The badge on the right says when a change takes effect: "now", "next match"
            (in the lobby) or "restart" (stop and start the server). Save to file writes server.ini and keeps its
            comments; Reload file reads it again.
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
  start                           start the match from the lobby now (with the start countdown).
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
  levels                          list the campaign levels co-op accepts.
  maps                            list the multiplayer maps and the game types each fits.
  modes                           list the custom game modes.
  set <setting> <value>           change a setting (see the list below). The reply says when it takes effect.
                                  An empty value goes back to the default: set password ""
                                                                              set max-players 6
  get [setting]                   show every setting, or one with its help. Also: settings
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

  key              default        when        meaning
  port             47800          restart     UDP port players connect to. The LAN list finds ports 47800 to 47809.
  bind             (empty)        restart     listen on one IPv4 address of this PC only (empty = every card).
  name             Drakan Server  next match  the name in the server list (up to 32 characters).
  password         (empty)        next match  players must type it to join (up to 24 characters; empty = open).
  max-players      8              next match  player slots, 1 to 16.
  mode             dm             next match  coop = the campaign together, dm = deathmatch, tdm = team
                                              deathmatch.
  level            (empty)        next match  co-op: the campaign level to start from (1A, Surdana, "Level 1A -
                                              Surdana"); deathmatch: a multiplayer map name or id. Empty = the
                                              first level, or the first map that fits.
  maps             (empty)        next match  extra maps and game modes from a map pack file (mp_maps.ini format);
                                              repeat the line for more files.
  game-mode        (empty)        next match  a custom game mode id (deathmatch only), for example a capture or a
                                              lives mode; it also sets the limits it names.
  frag-limit       20             next match  kills that win a deathmatch, 0 = no limit.
  time-limit       600            next match  match length in seconds, 0 = no limit.
  damage-scale     3              next match  multiplier on the damage of accepted hits (0.1 to 100).
  respawn-ms       3000           next match  respawn delay in milliseconds (500 to 60000).
  max-hit-range    900            next match  the farthest two players may be apart for a sword hit to count.
  ready-start      yes            next match  start the match once every connected player pressed Ready.
  auto-start       2              next match  start once this many players are connected (0 = never).
  lobby-countdown  5              next match  countdown of auto-start, 0 to 60 seconds.
  start-countdown  5              next match  countdown once a match is starting, 0 to 60 seconds.
  results-sec      15             next match  seconds the results screen stays up, 1 to 600.
  host-kick        no             next match  the player connected the longest may kick others and choose on the
                                              results screen.
  log              (empty)        now         also write the server log to this file.
  status-sec       0              now         print the player table every N seconds (0 = only on request).
  command-file     (empty)        now         run console commands written to this file, then empty it (for a
                                              server without a console; see Running as a service).
  tick-rate        30             restart     server updates per second, 1 to 240.
  profile-hash     (empty)        next match  only accept games built from this disc profile (hex).
  mods             (empty)        next match  mod pack names shown in server lists, comma separated.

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
Next map go through every map the server knows; `maps` adds the maps and modes of a map pack.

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

DrakanServer is free software under the GNU General Public License version 3 (LICENSE.txt). Source code:
https://github.com/ChristopherVR/Drakan2PC
