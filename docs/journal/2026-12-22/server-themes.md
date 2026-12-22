# Two themes for Drakan Server

The server window now defaults to **Retro (Order of the Flame)**. **GitHub Pages** follows the dark theme
in `docs/site/assets/site.css`. Both use the project's own vector artwork, embedded at build time. The
server still runs independently of a disc and a game installation.

The theme uses the existing settings transaction. Editing previews it, Undo restores it, Apply changes
commits the edit to the host, and Save to file merges it into the ini. The host validates the two names
on all platforms and keeps the setting out of the live match options.

Inspection at 900 × 620 exposed cropped co-op actions and a settings toolbar wider than its window.
Save actions now wrap, characters can use one column, and the less frequent file actions share a menu.
The address selector exposes every endpoint, including ones formerly confined to a tooltip.

Checked in the Windows Release build with back-buffer captures under ignored `build/ui-review/`.
Exercised both themes, three loopback clients, the first-time setup, the minimum window, collapse,
preview, Undo, Apply, Save and reopening a commented file. The standalone CTest run passed 56 tests
and skipped four fixture-dependent tests. The dedicated-server harness passed all nine checks.
