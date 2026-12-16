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

## The engine's own launch (same day, later)

* **Where the breath is launched.** Tracing the factory on the breather (`eng2`, `eng3`): the fireball and the flame
  stream come from one function, `0x49e638` (out record, resource index, transform, direction, owner, target, speed in
  `$f12`), which the mounted dragon calls at `0x26d680` with the dragon as owner, no target, speed 0 and a zero
  direction. The stream then throws flame chunks (`0x29e5`, class `0x1006a`) through the factory with the stream as
  creator. The launch transform is the dragon's with rows 0 and 1 negated, at -9, 700, -886 in the dragon's frame
  (`eng6`, read next to the owner's transform at each launch).
* **Calling it for the partner's dragon works.** `drakan_arena` `remoteBreathTick` posts the same call through a host
  trampoline (`launchStage1`/`launchStage2`, slots in `0x100500..0x100600`) with the partner's dragon body as owner.
  The receiver then sees the real fireballs (with the same launch flash the breather sees on his own screen) and the
  real flame stream at the partner's dragon (`rb1`: right button, `rb2`: left button, partner 4000 units ahead).
  The engine's rhythm on the breather is about three fireballs per two-second hold; the copies use one every 40
  updates, and one stream every 20.
* **The copies must not hurt.** In a PvP run (`pvpbreath2`) the victim's own HP fell to 0 while the server still had
  him at 40: `0x10d7` burn messages from the partner's dragon body (the copies' owner) reached his dragon. Every
  launched copy, everything the factory makes with a remote-made creator, and the owner body are now remote-made for
  10 s (`drakan_dragon_breath` `noteRemoteMade`), and `hookSend` drops `0x10db`/`0x10d7` from them in every mode.
  `pvpbreath5`: HP stayed 100, the server's 12-point hits killed him as before, and the victim sees the flame.
* `isLocalBreath` also counts the flame chunks (`0x1006a`, FX `0x29e5`), which carry the stream's damage.

Still open: a co-op breath hit on a creature (none of the runs hit one), and a breath that runs out of energy on the
breather while the receiver keeps launching as long as the button is held.

## Breath energy (same day, later)

* **The energy is `data+0x6b4`.** A scan of the mounted dragon's data during one 24 s hold of the right button (`en2`)
  found one float that falls while the flame comes out and rises otherwise: `+0x6b4` went 96 to 0 in about 7 s, then
  the engine paused with the button still held, refilled it to about 20, breathed again until empty, and so on (about
  1.3 s of flame every 4.2 s). The gold orb on the right of the HUD shows it (the breather's screenshots, `en1`).
  `drakan_pvp` calls the same float "Arokh's health" and writes the server's dragon health into it on a hit; that is
  this energy, not his health. Left as it is (PvP arena dragons have no engine breath to run dry), noted here.
* **The sender stops with the flame.** `drakan_netplay` `heldBreath` now sends a held button only while the energy is
  above 1 and has not risen in the last 0.3 s. `en4`: `local breath 2` for the first 6.6 s, then 1.3 s on, 2.9 s off,
  matching the energy. The arenas, where the engine's breath does not fire and the energy stays put, are unchanged.
  Engine launches were tried first as the signal, but the stream keeps throwing (invisible) pieces with no energy.
* **Brightness check** (not breath, same runs): the same Ravenshold flight with `[video] brightness = 1.5` gave mean
  screenshot luminance 160 to 228 against 113 to 161 at 1.0 (`br_b10` / `br_b15`): the slider reaches the presented
  picture, captures included.
* **A co-op creature hit** is still not seen. `coop_dragon.py` gained `--breath-b` (the guest breathes) and `--hold-ms`
  (one long hold); a creature moved in front of the hovering guest's dragon (`DRAKAN_COOP_TEST_SUMMON`) is placed in the
  air and falls, so it never crossed the flame. That needs a ground-level setup.

