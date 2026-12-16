DrakanServer: dedicated server for Drakan PC multiplayer
========================================================

DrakanServer runs a co-op campaign or a deathmatch session that stays up while players come and go. It needs no
disc image and no game files: it only keeps the match state and passes the players' moves between them. Players
join it from the game with Multiplayer > Join Game, the same way they join a friend's game.

Quick start
-----------
1. Unzip this folder anywhere. Edit server.ini (Notepad is fine): choose `mode` (coop, dm or tdm), the `level`,
   a `name` and, if you like, a `password`.
2. Run DrakanServer.exe (Linux: see below). A console window shows who joins and what happens. Allow it through the Windows firewall
   for your private network when Windows asks.
3. Players on the same network see the server in Multiplayer > Join Game. Others choose Add Server and type the
   server PC's address and port, for example 192.168.1.20:47800.
4. In the lobby every player presses Ready; the match starts when everyone is ready (or once `auto-start` players
   are connected).

Co-op: the first player to join owns the creatures of the level for everybody. When that player leaves, the player
connected the longest takes over and the session goes on. The party follows the level exits the world owner takes;
players who join later follow the same route. Every player needs their own copy of Drakan PC built from the same
release and disc region, plus any mod pack the server's level or maps come from.

Deathmatch: `level` names a multiplayer map (or leave it empty for the first one). The results screen's map vote and
Next map go through every map the server knows; `maps` adds the maps and modes of a map pack.

Linux
-----
DrakanServer-linux-x64.zip holds the same server for Linux (x86-64, glibc 2.35 or newer: Ubuntu 22.04, Debian 12 and
later). Windows and Linux players join either server: the network protocol is the same.
1. unzip DrakanServer-linux-x64.zip && cd DrakanServer
2. Edit server.ini, then run ./DrakanServer (the console commands below work in the terminal).
3. Open the port for UDP, for example: sudo ufw allow 47800/udp
4. To keep it running after you log out, install drakan-server.service (its first lines say how); stop it with
   sudo systemctl stop drakan-server.
LAN discovery reaches players on the same network segment only; players elsewhere use Add Server with the Linux
machine's address. A server inside WSL on a Windows PC is reachable from that PC at the WSL address (`hostname -I`
in WSL); other PCs need the port forwarded to it.

Console
-------
Type these in the server window:
  status            players, ping, score, and the match phase
  say <text>        a message to every player
  kick <id|name>    remove a player
  start             start the match now
  end               end the current match
  quit              stop the server (Ctrl+C does the same; players are told)

Every server.ini key is also a command line option, for example:
  DrakanServer.exe --mode dm --level "Surdana Meadow" --port 47801
  DrakanServer.exe --config coop-night.ini
Run `DrakanServer.exe --help` for the full list. `--no-config` ignores server.ini.

Safety
------
Game traffic and the password travel unencrypted over UDP. Run the server for people you trust, on your local
network or a private VPN shared with your group; do not open the port to the whole internet.

DrakanServer is free software under the GNU General Public License version 3 (LICENSE.txt). Source code:
https://github.com/ChristopherVR/Drakan2PC
