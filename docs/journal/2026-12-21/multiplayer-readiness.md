# Multiplayer readiness

The Windows and Linux server packages each completed 91 local UDP matches with test clients.
The checks covered 13 disc and 13 converted co-op starts, plus deathmatch, Quick Frags and two-, three-
and four-team deathmatch on each of 13 arenas. Windows clients also joined the Linux server under WSL.

Two deployed game clients used private cards to check movement, remote players and dragon starts. Campaign
selection passed 34 checks and the save, restart and restore scenario passed 19. Separate regressions cover
switching campaigns with a selected save, choosing a fresh start during a transfer, and changing rotation
with a queued custom mode. The package runs preceded those final regression fixes.

These checks cover local play and server behavior. They do not establish full campaign completion or
public internet availability. See the [multiplayer guide](../../guides/multiplayer.md) for setup and pack requirements.
