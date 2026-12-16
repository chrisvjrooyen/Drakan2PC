# Arokh's breath over the network (playtest report)

Report: "Arokh's Flamebreath (RMB) seems not to replicate over network."

## Cause

Nothing about the breath was sent to the other players, in either mode.

* **The engine's breath stays in the rider's own world.** On Arokh the attack command `0x4006` (left mouse) keeps bit 1
  of the dragon's instance data `+0x90` set while the button is held. The alternate attack `0x4007` (right mouse) keeps
  bit 5 set. In the campaign the dragon controller creates the fireballs (class `0x10008`) and the flame stream (class
  `0x10015`) from these bits on the rider's machine only. `PlayerState` carried the dragon's pose and clips, but no
  breath state. The partner's Arokh on the other screen is an inert ghost body (`drakan_ghost::spawnDragon`) with no
  breath list, so nothing was drawn there.
* **PvP arenas.** `drakan_pvp` `scanBreath` read only bit 1. The right mouse button therefore neither claimed damage nor
  drew the flame. The flame from `spawnFlame` (`drakan_arena::spawnEffect`) was spawned on the attacker's own screen
  only. The 2026-11-02 journal already listed "sending a breath event" as the next step.

## Change

* **Protocol v16.** `PlayerState.breath` uses bits 5 and 6 of the existing flags byte (`kBreathPrimary`,
  `kBreathAlternate`). The wire size is unchanged, and a flags byte with bit 7 set is refused. The server clears the
  bits for a sender on foot and in a dead player's snapshot entry.
* **Sender** (`drakan_netplay` `heldBreath`): while the controlled actor is a dragon, both bits of `data+0x90` are
  published with the pose. A change is logged as `local breath N`.
* **Receiver** (`drakan_netplay` `breathOfGhost`, `drakan_arena` `remoteBreathTick`): while a remote rider's bit is
  set, his dragon body gets one `Part: BaseFireBlend [2]` / `Part: FireWisp [2]` puff every 6 updates, 700 to 2050
  units ahead of its mouth. These are the PvP flame's resources, and each puff lives 40 updates. Outside an arena only
  `drakan_arena`'s effect lane runs, so co-op uses it too. The puffs deal no damage.
* **PvP RMB** (`scanBreath`): either bit fires the host breath: the cone claims (weapon 2, damage 4, server validated)
  and the local flame.

## Verified

* `net_protocol_test`: the flags byte round trip with all fields set, and the bit 7 refusal.
* `net_match_test`: relay, cleared on foot, cleared for a dead player.
* The whole `runtime/net` ctest set passed in a scratch tree (`build/net-breath`).
* The three changed game files pass an MSVC `/Zs` syntax check with the game build's flags.

## Not verified (needs a two-instance run)

* In game, on either mode. `scripts/harness/arena_dragons.py` (Arena of Death) should show the flame on the victim's
  screen when `--button` names the right mouse button. A co-op run needs both players mounted, for example on Ravenshold.
* Whether the campaign levels carry the FX resources `0x418a5` / `0x418a4`: so far they were seen only in the
  converted air arenas. A level without them logs `remote breath: flame resource 418a5 not in this level` once and
  draws nothing. The fallback would be the rider's own breath classes, which would need their damage disabled on the
  receiver.
* The puffs follow the held button, not the engine's energy. A rider who holds the button with no breath energy left
  is still drawn breathing.
* Co-op damage from a guest's breath: `drakan_coop` `isLocalAttacker` accepts the controlled actor and the held
  weapons. A projectile or stream that sends the damage message itself would not become a claim. The sender of the
  breath's damage message was not traced.
