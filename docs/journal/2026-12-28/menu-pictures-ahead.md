# Menu pages open sharp without a stall (2026-12-28)

A menu page builds its HD pictures inside its first draw, so that it never shows blurry art. With the HD pack the settings
page stopped the picture for 371 ms that way, the map for about 70 ms (laptop, GTX 1050 Ti and UHD 630).

## Change (`runtime/gs/src/menu_pictures.h`)

* Every picture a menu page draws is remembered in `menu-pictures.bin` beside the exe (decoded pixels, at most 32 MB).
* After the next start the worker threads build them, a few per frame, newest first.
* They are not dropped for age or budget while together they take at most an eighth of the texture budget.
* A built-in list of 28 content hashes covers the first start when the HD pack is installed. It has no picture data.
* A page still builds a picture itself when the job for it is not finished, so nothing is ever shown blurry.
* Atlases and overlays the program makes itself (fonts, key prompts) are not covered; they take 7 to 18 ms each.
* `DRAKAN_MENU_PICTURES=0` turns it off.

## Results, HD pack on

| Longest drawing step when the page opens | Before | First start ever | Later starts |
|---|---|---|---|
| Settings page, GTX | 371 ms | 154 ms | under 25 ms |
| Map, GTX / UHD 630 | 74 / 72 ms | under 25 ms / not run | under 25 ms |
| Inventory, GTX | 27 ms | under 25 ms | under 25 ms |

The first start keeps 154 ms on the settings page: three of its pictures need the game's own alpha, which the list lacks.
`gsr_test_synthetic` checks first start, second start, a cut off file and equal pictures. Screenshots of the inventory,
map and pause pages differ by at most 0.45 of 255 on average between the first and the second start.

## Play test with the HD pack

12 levels on both chips, game in front, default settings, 24 s each: 23 of 24 runs averaged 59.9 fps or more. Level 8 on the
UHD 630: 59.7, 26 late pictures. Texture cache peak 232 to 413 MB, nothing dropped for the budget.

Not covered: the WebGPU build (shares the code, not compiled here), the options page of the pause menu, fullscreen, modern
water, long sessions, battery.
