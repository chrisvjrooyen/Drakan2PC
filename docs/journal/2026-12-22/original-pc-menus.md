# Co-op and multiplayer with Original menus

The original title and pause screens already handle their own game actions. The extra PC pages now use
the window, button plates, fire, arrows and lettering from F1. The title bar adds Co-op, Multiplayer,
Switch Campaigns and PC Menu when available. The pause page gets one PC Menu button. Mouse hit tests
and drawing share the same rectangles, anchored to the height of the game picture even at 4:3.

Direct shortcuts return to the game on Back. Entering a page through PC Menu returns to that list first.
The host only owns input during a visit. Closing consumes held buttons so Back cannot also cancel the
underlying menu. The initial cursor sample in a scripted run must set the pointer position without
overriding the device used to open the page.

Both styles share the multiplayer session, profile, match rules, lobby, votes and results. The co-op
host form leaves room for the campaign level list by omitting the arena rules. In the lobby the arrows
change the selected player and the host has a separate Kick player button. A match returning to the
title screen must reopen the lobby in either style, including after losing the connection.

## Windows checks

- Opened both installed campaigns. Exercised the title and pause shortcuts using scripted mouse,
  keyboard and controller input, including Back, F1, the campaign chooser and multiplayer disabled.
- Used a private copy of a memory card to Continue from slot 5. Checked the objectives, health, mana
  and gold on the pause page. Tested cancelling Quit, returning to the title screen and exiting to the
  desktop. A redirect to Kragmor exposed a stale location name. The pause page and map now resolve
  the actual level through the same lifecycle helper.
- Connected two local game instances, readied the guest and started a co-op campaign. Ran a timed
  arena match through the scoreboard and results and returned both players to the lobby.
- Checked the German 4:3 layout, the English widescreen layout and the Modern title's New Game path.
  Automated tests also exercise the other menu languages, shortcut hit areas, navigation, lobby
  controls, overlays and results. Local captures and run logs stay under ignored `build/ui-review/`.

## Full matches

The results view used fixed row limits. With voting open it dropped everyone below fourth place in
deathmatch, or below third in some team configurations. The standings now fit between the team scores
and the vote, using two columns for a long list. The F4 panel in Original mode also shrinks for a
small party. Both menu styles have checks for twelve players, including uneven teams and map voting.

Hosted Surdana Meadow with one game and seven local UDP test clients using the PAL profile. All eight
names and ranks stayed visible above the vote. Selected Skeleton Square, confirmed the highlight and
one vote, then returned to the lobby. The server selected that map for the next round.
