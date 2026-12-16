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

## Two-instance co-op runs (same day, later)

Runs `build/harness/breath1` .. `breath11`: `scripts/harness/coop_dragon.py --hover-a --breath-a 2` (new option: the
host hovers and holds the right mouse button 2 s of every 3), Ravenshold, both players mounted.

* **The sender works.** The host logs `local breath 2` on every press and `0` on release. The receiver gets the bits
  (`remote breath 2 at dragon ghost 2`).
* **The FX are in the campaign levels, under another database byte.** The resource dump (`DRAKAN_ARENA_RESDUMP=1` now
  also works outside an arena, at a remote rider's first breath) shows `0x218a5` / `0x218a4` (class `0x1002b`, no
  model) in Ravenshold, where the arenas have `0x418a5` / `0x418a4`. Both name the shared `COMMON/FX/FX.ODB` records:
  `0x18a5` "Part: BaseFireBlend [2]" and `0x18a4` "Part: FireWisp [2]" (class "Parts : Bonfire"). The database byte is
  the level's index of that file. `drakan_arena` `findEffectIndex` takes the exact id, else the one particle emitter
  with that FX number, so `spawnEffect` finds them on campaign levels too. Also named there: `0x2874` "Flame Breath
  Burn Effect"; in `RESOURES.ODB`: `0x2b54` "FireBall Explosion Main", `0x29dd` "FireBall Shrapnel", `0x3470` "Fire Ball3D
  Fire Ring" (names read with `analysis/scripts/odb_dump.py`'s loader).
* **The puffs render at the receiving player.** With the partner's dragon drawn 3000 units ahead and 600 to the
  left (`DRAKAN_DRAGON_TEST_OFFSET=-600,0,-3000` on the receiver), the emitter actors sat where they were spawned (their
  handles read 700 to 2050 units ahead of the partner's dragon), but the flames hung on the receiver's own Arokh in every
  frame. An identity rotation and the partner's dragon as the factory's owner argument changed nothing. In the PvP arena
  the attacker's own flame only looked right because the attacker is the receiving player there. The puffs are
  therefore off by default (`DRAKAN_REMOTE_BREATH_FX=1` draws them for experiments).
* **A factory-made FireBall projectile** (`0x3340a`, class `0x10008`, owner the partner's dragon, at its mouth) renders
  nothing: the engine's launch sets more than the factory does.
* **Co-op damage.** While the local player rides a dragon, `drakan_coop` `isLocalAttacker` now accepts a damage
  message whose sender is a fireball (`0x10008`), a flame stream (`0x10015`) or the Flame Breath Burn Effect (class
  `0x10005`, FX `0x2874`). Without that, a guest's breath on a host creature never became a claim, and the host's breath on
  a partner's dragon body was forwarded to that partner as a hit. No run had a breath hit a creature or a ghost: the
  host's fireball burst in front of the partner's dragon without a damage message, so ghost dragons may not collide with
  engine projectiles at all. The probe line (`DRAKAN_COOP_PROBE=1`) now prints the sender's class, for the first run
  that does hit.
* One guest run (`breath3`) stopped at 22 s on the co-op join path (`missing-target` after a null vtable call at
  `0x10aa6c`), before any breath or damage message; the same command then ran clean four times.

Still open: a flame the receiver draws at the partner's dragon (the engine's breath launch, or a placed particle
object that is not drawn at the local player), the damage sender of a real breath hit in co-op, and the PvP RMB
damage in a two-instance arena run.
