# The item lists the host uses

The host rolls every item itself: cases, trade-ups, shop purchases and gifts. It needs two files here.

| File | Where it comes from |
|---|---|
| `items_game.txt` | Your own copy of CS:GO, in `csgo/scripts/items`. It belongs to Valve, so it is not in here. |
| `unusual_loot_lists.txt` | csgo-project-gc. `build.bat` copies it for you. |

Use exactly the same `items_game.txt` that your players have. If the two are different, the host refuses to open cases, and says so in its log.
