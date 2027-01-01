# CS:GO Project launcher and host: code guide

One set of code makes two programs. The launcher is what players open. The host is the same program built with one more switch (CS_ADMIN_BUILD) and runs the community next to a database.

Every file also says at the top what it does, and the bigger functions have a note above them. Three words in capitals have a fixed meaning in the code:

- **UNFINISHED** - not done. The code is commented out, and the note says what is missing.
- **NOT CONNECTED** - it works, but nothing in this release uses it. Most of it was called by our staff screens, which are not in here.
- **NOT USED** - old code that was replaced, kept because a test or another file still mentions it.

Dates in the notes are the day something was made or changed. "Review" means a second person read the change.

Some notes mention a file that is not in this release: our own plans (names in capitals that end in .md) and the scripts for our own servers. You don't need them.

## How it is built up

- **`ui`** holds the screens, written in TypeScript and React. They run inside WebView2, Microsoft's web view.
- **`src/bridge`** is the line between the screens and the C++. Each file registers the commands for one subject.
- **`src/inventory_manager.cpp`** and its folder ask the host for things in the launcher, and answer them in the host.
- **`src/inventory_repository.cpp`** and its folder are the only place that reads and writes items in the database.
- **`src/matchmaking_service.cpp`** and its folder are the queue, the ready check, the map ban and the start of a match.
- **`src/local_coordinator.cpp`** is the host's web door. **`src/host_runtime.cpp`** starts every service of the host.
- **`include/csgo_project`** has the headers. The longest explanations are often there, and files ending in _rules.hpp are the rules of a feature by themselves, so they can be tested.

## Where to change common things

| You want to | Go to |
| --- | --- |
| Colours and sizes of the screens | `ui/src/styles/tokens.css` |
| A page | `ui/src/pages`, one file for each. The small parts are in `ui/src/components` |
| A word on a screen, or a language | `tools/i18n_catalog.json`, then run `tools/generate_i18n_hpp.py` and `tools/generate_i18n_ts.py` |
| A new command between a page and the C++ | a file in `src/bridge`, the shape in `ui/src/bridge/payloads`, then run `tools/generate_bridge_types.py` |
| Which host the launcher talks to | `src/database_settings.cpp` writes and reads csgo_project_service.cfg |
| The map pools | csgo_project_map_pools.cfg beside the host, or the lists in `include/csgo_project/matchmaking_service.hpp` |
| How the rating is worked out | `src/elo_calculator.cpp`. What is in here is a plain Elo. Ours was more than that and is held back |
| The names and limits of the ranks | `src/elo_calculator.cpp`, `ui/src/rankTier.ts`, and rankTier.js on the website. All three have to say the same |
| XP, levels and Prestige | csgo_project_xp.cfg beside the host. The rules are in `src/progression.cpp` |
| Missions | `include/csgo_project/missions.hpp` |
| The season pass | `include/csgo_project/season_pass.hpp` |
| What players get after a match | `src/match_drops.cpp` |
| How long somebody is banned for leaving | `src/matchmaking_service/matchmaking_service_match_bans.cpp` |
| The news in the launcher | csgo_project_news.json beside the host |
| The warm-up modes | `assets/game_routine`, then run `tools/generate_game_routine_files.py` |
| Clips | `src/clip_maker.cpp` |
| The Montage Maker | `src/clip_maker_montage.inc` for the filming, `src/clip_maker_movie.inc` for the cut |
| The database tables | `sql/csgo_project_schema.sql`. Most services also make their own tables when they start |

The host writes an example of each of its settings files the first time it starts, with a note at every line.

## Every file

Pictures, fonts, other people's code and generated word lists are left out.

### The top folder

| File | What it does |
| --- | --- |
| build.bat | Builds everything and packs LAUNCHER HERE and HOST LAUNCHER HERE. |
| CMakeLists.txt | The build plan of the installer. |

### assets

| File | What it does |
| --- | --- |
| pattern_prices.tsv | Prices of special patterns. |
| pattern_tiers.tsv | The T1 to T4 pattern badges. |
| price_sheet.tsv | The backup price of every item. |

### assets/clip

| File | What it does |
| --- | --- |
| READ ME.txt | How to use the rig. |

### assets/game_routine

| File | What it does |
| --- | --- |
| cs_lines_de_ancient.nut | Saved Prefires bot spots on Ancient. Made in the game, never by hand. |
| cs_lines_de_anubis.nut | Saved Prefires bot spots on Anubis. Made in the game, never by hand. |
| cs_lines_de_canals.nut | Saved Prefires bot spots on Canals. Made in the game, never by hand. |
| cs_lines_de_cbble.nut | Saved Prefires bot spots on Cobblestone. Made in the game, never by hand. |
| cs_lines_de_dust2.nut | Saved Prefires bot spots on Dust 2. Made in the game, never by hand. |
| cs_lines_de_inferno.nut | Saved Prefires bot spots on Inferno. Made in the game, never by hand. |
| cs_lines_de_lake.nut | Saved Prefires bot spots on Lake. Made in the game, never by hand. |
| cs_lines_de_mirage.nut | Saved Prefires bot spots on Mirage. Made in the game, never by hand. |
| cs_lines_de_nuke.nut | Saved Prefires bot spots on Nuke. Made in the game, never by hand. |
| cs_lines_de_overpass.nut | Saved Prefires bot spots on Overpass. Made in the game, never by hand. |
| cs_lines_de_shortdust.nut | Saved Prefires bot spots on Shortdust. Made in the game, never by hand. |
| cs_lines_de_shortnuke.nut | Saved Prefires bot spots on Shortnuke. Made in the game, never by hand. |
| cs_lines_de_train.nut | Saved Prefires bot spots on Train. Made in the game, never by hand. |
| cs_lines_de_vertigo.nut | Saved Prefires bot spots on Vertigo. Made in the game, never by hand. |
| cs_map_de_ancient.nut | The routes, holds and names of Ancient. |
| cs_map_de_anubis.nut | The routes, holds and names of Anubis. |
| cs_map_de_canals.nut | The routes, holds and names of Canals. |
| cs_map_de_cbble.nut | The routes, holds and names of Cobblestone. |
| cs_map_de_dust2.nut | The routes, holds and names of Dust 2. |
| cs_map_de_inferno.nut | The routes, holds and names of Inferno. |
| cs_map_de_lake.nut | The routes, holds and names of Lake. |
| cs_map_de_mirage.nut | The routes, holds and names of Mirage. |
| cs_map_de_nuke.nut | The routes, holds and names of Nuke. |
| cs_map_de_overpass.nut | The routes, holds and names of Overpass. |
| cs_map_de_shortdust.nut | The routes, holds and names of Shortdust. |
| cs_map_de_shortnuke.nut | The routes, holds and names of Shortnuke. |
| cs_map_de_train.nut | The routes, holds and names of Train. |
| cs_map_de_vertigo.nut | The routes, holds and names of Vertigo. |
| cs_nades_de_ancient.nut | Pro grenade lineups on Ancient. |
| cs_nades_de_anubis.nut | Pro grenade lineups on Anubis. |
| cs_nades_de_cbble.nut | Pro grenade lineups on Cobblestone. |
| cs_nades_de_dust2.nut | Pro grenade lineups on Dust 2. |
| cs_nades_de_inferno.nut | Pro grenade lineups on Inferno. |
| cs_nades_de_mirage.nut | Pro grenade lineups on Mirage. |
| cs_nades_de_nuke.nut | Pro grenade lineups on Nuke. |
| cs_nades_de_overpass.nut | Pro grenade lineups on Overpass. |
| cs_nades_de_train.nut | Pro grenade lineups on Train. |
| cs_nades_de_vertigo.nut | Pro grenade lineups on Vertigo. |
| cs_prefire_de_ancient.nut | Made by tools/generate_prefire_routes.py from prefire_spots/de_ancient.json (the owner's own prefire routes; saved 2026-12-22T22:09:25). |
| cs_prefire_de_dust2.nut | Made by tools/generate_prefire_routes.py from prefire_spots/de_dust2.json (the owner's own prefire routes; saved 2026-12-22T22:05:57). |
| cs_routine_kick.nut | Starts the warm-up timer again if a round restart cleared it. |
| cs_walk_de_ancient.nut | Where bots come up in Walking Deathmatch on Ancient. |
| cs_walk_de_anubis.nut | Where bots come up in Walking Deathmatch on Anubis. |
| cs_walk_de_canals.nut | Where bots come up in Walking Deathmatch on Canals. |
| cs_walk_de_cbble.nut | Where bots come up in Walking Deathmatch on Cobblestone. |
| cs_walk_de_dust2.nut | Where bots come up in Walking Deathmatch on Dust 2. |
| cs_walk_de_inferno.nut | Where bots come up in Walking Deathmatch on Inferno. |
| cs_walk_de_lake.nut | Where bots come up in Walking Deathmatch on Lake. |
| cs_walk_de_mirage.nut | Where bots come up in Walking Deathmatch on Mirage. |
| cs_walk_de_nuke.nut | Where bots come up in Walking Deathmatch on Nuke. |
| cs_walk_de_overpass.nut | Where bots come up in Walking Deathmatch on Overpass. |
| cs_walk_de_shortdust.nut | Where bots come up in Walking Deathmatch on Shortdust. |
| cs_walk_de_shortnuke.nut | Where bots come up in Walking Deathmatch on Shortnuke. |
| cs_walk_de_train.nut | Where bots come up in Walking Deathmatch on Train. |
| cs_walk_de_vertigo.nut | Where bots come up in Walking Deathmatch on Vertigo. |

### assets/game_routine/cs_routine

| File | What it does |
| --- | --- |
| 010_start_and_shared_values.nut | Start of the script and the values every part shares. |
| 015_quiet_log.nut | The quiet log: keeps the routine's lines and writes them in one go, at once for the ones the launcher acts on. Its Tick, called from the think in 030_starting.nut, writes waiting lines after 10 s, an "alive" line every 30 s ... |
| 020_helpers.nut | Small helpers. |
| 030_starting.nut | Starting a routine and carrying on after a map change. |
| 040_server_settings_and_loadout.nut | Server settings, bot settings and the player's guns. |
| 050_floor_line.nut | The blue line on the floor. |
| 060_choosing_spots.nut | Chooses where bots and targets go, with the saved Prefires spots. |
| 070_drills.nut | Starting, ending and counting a drill. |
| 080_arenas.nut | One go at a route, checkpoint or hold. |
| 090_movement_mode.nut | Movement mode: jumps and boosts. |
| 095_my_movements.nut | Recording and running the player's own movements. |
| 100_cut_out_targets.nut | Shooting range cut-out targets. |
| 110_route_and_hold_modes.nut | The route modes and hold modes, such as Prefires. |
| 120_running_an_arena.nut | What happens each moment inside an arena. |
| 125_walking_deathmatch.nut | Walking Deathmatch and coming back after a death. |
| 130_nadr_lineups.nut | NADR grenade lineups. |
| 140_watch_a_lineup.nut | "Watch it": a bot throws the lineup for you. |
| 150_progress_and_hud.nut | Progress, what the screen shows and the end of a drill. |
| 160_player_controls.nut | The player's buttons and console words (wu_). |

### assets/game_routine/prefire_spots

| File | What it does |
| --- | --- |
| de_ancient.json | Spots on Ancient where people hold an angle, put in by hand. |
| de_dust2.json | Spots on Dust 2 where people hold an angle, put in by hand. |

### assets/game_watermark

| File | What it does |
| --- | --- |
| cs_watermark.css | The looks of the watermark. |
| cs_watermark.js | The watermark inside the game, plus the warm-up pop-ups and chat commands. |
| make_fonts.py | Makes the two watermark fonts from our own font. |
| watermark_panel.xml | The watermark's layout in the game's interface. |

### assets/gc

| File | What it does |
| --- | --- |
| unusual_loot_lists.txt | Which knives and gloves each case can give. On a player's PC it is in csgo_gc. |

### assets/tools

| File | What it does |
| --- | --- |
| READ ME.txt | How to use the rig. |

### deploy

| File | What it does |
| --- | --- |
| Caddyfile | Settings for Caddy, the program that puts a safe connection (https) in front of the host. |
| start_host.bat | Starts the host on the VPS, the older way. |

### deploy/database-backup

| File | What it does |
| --- | --- |
| backup-database.bat | Backs the database up. |
| backup-settings.example.txt | Example of the backup settings. |
| install-nightly-backup.bat | Sets the backup to run every night. |
| restore-test.bat | Tries a backup without touching the live one. |

### host_data/match_drops

| File | What it does |
| --- | --- |
| drop_collections.cfg | Which skin collections may drop after a match. |
| drop_exclusions.cfg | Items that must never drop. |
| ghosthunt_skins.txt | Skin finishes that drop in Ghost Hunt. |
| price_sheet.tsv | Prices used to sort drops into cheap and dear. |
| skin_collections.tsv | Which skin is in which collection. Made by a tool. |

### include/csgo_project

| File | What it does |
| --- | --- |
| account_claim_rules.hpp | Who may be given an account's launcher sign-in. Rules only. |
| account_claims.hpp | The record of every launcher sign-in the host gave out or refused. |
| admin_proof.hpp | Admin rights only work after a sign-in proved through Steam. |
| admin_seed.hpp | Puts the main owner on the admin list if they are missing. |
| app.hpp | The one call that starts the launcher window. |
| app_host.hpp | Owns every service of the program (inventory, matchmaking, stats and so on) so the window and the host share them. |
| auction_client.hpp | The launcher's way of calling the auction house. |
| auction_config.hpp | Every auction setting with its default and limits. |
| auction_repository.hpp | The auction house's tables. |
| auction_service.hpp | The auction house on the host: listing, bidding, ending, paying out, and the prize pool's cut. |
| backend_rejection.hpp | Why the host refused a sign-in, and whether that signs the player out. |
| ban_answer_rules.hpp | Who the host tells about a ban: words for a banned account without proof, and which live message everybody gets. |
| bot_messages_rules.hpp | What the bot may send on its routes for players without Discord. |
| bridge_commands.hpp | The list of commands a page may ask for: start-up, shared caches, window buttons. Each feature's commands are in src/bridge. |
| bridge_dispatcher.hpp | The typed channel between the C++ and the page: takes a command, runs it on a safe thread, answers. |
| case_watch.hpp | Case Watch: who may review, and how a case is decided. |
| charm_pattern_pricing.hpp | Prices of special charm patterns. |
| charm_placement.hpp | How a charm's place on the gun is packed. A copy of the GC's file, change both. |
| cheat_refunds.hpp | Gives rating back when a cheater is banned. |
| client_session.hpp | Signing in by itself with the 7 day "keep me signed in", without a screen. |
| client_state.hpp | The launcher's own copy of the player's data: items, wallet, matches, settings, the game's inventory file. One 8,900 line class. |
| clip_end_before_film.hpp | Declares end_before_film and the 2 s longest hold. |
| clip_maker.hpp | Makes highlight clips on the player's PC, hidden: picks the moment, films it, puts it together. |
| closing_limit.hpp | The longest the host may take to close before it is ended anyway. |
| coach_access.hpp | Who may see the personal coach. |
| coach_session.hpp | The Sunday coaching session: the week, the clock and the text. No database. |
| coach_sunday_service.hpp | Makes the Sunday sessions on the host, one at a time. |
| coordinator_api_client.hpp | Calls the host's web addresses, with a try-again and kept-open connections. |
| coordinator_bootstrap.hpp | Starts the built-in coordinator and matchmaking on a host. |
| coordinator_event_listener.hpp | Listens for live events from the host and joins again when cut off. |
| coordinator_settings.hpp | Which host address and port are used. |
| coordinator_url_utils.hpp | Takes a host address apart into name, port and path. |
| crash_report.hpp | Notices a crash, collects what is useful and keeps it for the numbers and tickets. |
| crash_tickets.hpp | Crash tickets. |
| crazy_price_check.hpp | Refuses a market price that can't be right (five times last month's and our list's). |
| cs2_charms.hpp | The list and prices of the CS2 charms. Made by a converter, never edited. |
| csfloat_month_prices.hpp | Monthly market prices: every skin about once a month with all its wears, spread evenly. The only place that asks CSFloat. |
| cup_client.hpp | The launcher's way of calling the cups. |
| cup_extra_case_uids.hpp | The fixed uid stem of a cup's Supporter extra cases, the same on every try. |
| cup_extras.hpp | The cup's extras: doubling for members and gifts. |
| cup_extras_view.hpp | What the cup page shows of the extras before sign-up, only when their switches are on. |
| cup_gift_answer.hpp | What the website's answer about a free cup week means: given, later, tomorrow or refused for good (next update). |
| cup_refused_weeks.hpp | Keeps why a free week was refused and lists those for staff (next update). |
| cup_rules.hpp | The Weekly Cup's rules, with no database and no Windows in them, so the host and tools/cup_rules_tests.cpp read the same code. |
| cup_service.hpp | The Tuesday Weekly Cup and the Wednesday 2v2 cup on the host. |
| database_manager.hpp | One connection to MariaDB: running statements, kept prepared ones, joining again. |
| database_settings.hpp | Reads the database settings from a file beside the host. The login is only in that file. |
| demo_download_job.hpp | Downloads a recording from the game servers, for admins. |
| demo_list.hpp | The Demos page's list of recordings on this PC. |
| discord_link_host.hpp | The host's side of reading which Discord account belongs to a player. |
| discord_link_rules.hpp | Who may read a player's Discord link. |
| discord_link_tickets.hpp | Short-lived tickets so nobody can link someone else's account. |
| discord_skip_rules.hpp | Whether an account may skip the Discord step. |
| disk_space.hpp | Free space on the VPS drives, for the low disk warning. |
| duel_client.hpp | The launcher's way of calling the duels. |
| duel_gate.hpp | Duels and the search know about each other here. |
| duel_log.hpp | Reads the duel server's own log lines. |
| duel_service.hpp | Honour duels on the host. |
| elo_calculator.hpp | The rating sums for one map, and the list of rank tiers. No database. |
| elo_service.hpp | The rating service: takes match results in, saves them, profiles, history, rankings, chat, leaving. |
| fill_alert.hpp | "Tell me when it fills up" on the Play page. |
| fps_host_rules.hpp | FPS sharing, the host's checks. |
| fps_share.hpp | FPS sharing, the launcher's side. |
| fps_share_rules.hpp | FPS sharing, the rules with no files or network. |
| game_crash_file.hpp | Finds the crash files the game makes itself. |
| game_failed_report.hpp | Tells the host "my game crashed before I got in", and keeps trying until it hears. |
| game_launch.hpp | Starts the game with the right settings and watches it. The core; parts are in src/game_launch. |
| game_level.hpp | Starts the game without administrator rights, so clip apps can reach it. |
| game_problem.hpp | The last thing that went wrong with the game, for the page. |
| game_problem_rules.hpp | Rules for telling the player what went wrong. |
| game_routine_carried.hpp | The list of warm-up scripts the launcher carries. |
| game_routine_files.hpp | All warm-up scripts as text, 97,500 lines. Made by a tool, never edited. |
| game_state_feed.hpp | The live match, as the game itself reports it. |
| game_watermark.hpp | Puts our watermark into the game's interface files before each start. |
| game_watermark_files.hpp | The watermark files as text. Made by a tool. |
| gc_item_mapping.hpp | Turns the game's item numbers into our item names, in one place. |
| gc_log_waiting.hpp | Reads the game's last log lines that were not in gc_log.txt yet (gc_log_waiting.bin, from csgc.dll build 5's own log thread), read only, so a crash report has them. Nothing when there is no file. |
| gzip_stream.hpp | Unpacks .gz recordings a piece at a time. |
| host_health.hpp | The host's morning check for the Discord bot. |
| host_instance.hpp | Makes sure only one community host runs on a machine, whichever Windows login it is in. |
| host_market_prices.hpp | The host's one shared price list, CSFloat first, then the sheet. |
| host_runtime.hpp | Everything that makes a program the community host: starts each service, fits their answers to web addresses, connects one service to another. |
| host_shop_prices.hpp | The shop's prices, refreshed once a week when the host is quiet. |
| host_upkeep.hpp | The host's background jobs: float medals, clearing dead items, old records, daily checks. Slows down in busy hours. |
| host_web_service.hpp | The host's own web pages: signing in through Steam for the launcher, and the question to the website's skin database. |
| http_client.hpp | The launcher's way of fetching and sending web requests. |
| http_transport_policy.hpp | The connection settings that work on a stranger's PC (safe connection versions, proxies). |
| identity_tickets.hpp | Requests to reset an account's identity when a player has a new PC. |
| idle_nudge.hpp | The "come and play" card for players sitting in the launcher. |
| interp_choice.hpp | "Smoother players" for bad connections. Rules only. |
| inventory_grants.hpp | Turns "give them three of these" into real items for an admin. |
| inventory_manager.hpp | The launcher's and the host's item work: connecting, asking the host, who is who, bans. Features are in src/inventory_manager. |
| inventory_price_cache.hpp | Keeps found prices and fetches missing ones in the background. |
| inventory_pricing.hpp | What an item is worth: price sheet, wear, patterns, stickers, StatTrak. |
| inventory_repository.hpp | The players', items' and tables' database code: making and moving on the tables, and the shared parts. Each feature's reads and writes are in src/inventory_repository. |
| invite_code_text.hpp | Finds an invite code in copied text. The page has its own copy in ui/src/inviteCodeText.ts. |
| invite_link.hpp | Checks a csgoproject://invite link before using it. |
| item_images.hpp | Finds the picture address of an item. |
| item_limits.hpp | The inventory limit number and what counts towards it. |
| item_preview.hpp | Builds the 3D view of an item from the player's own game files. |
| join_bot_line.hpp | The safe line for sign-ups: questions wait in memory until they are answered, one for each Steam account, the Discord bot fetches them on /v1/bot/join-line. |
| join_launcher_host.hpp | Join in the launcher: the host's three join actions, answered outside the host lock. |
| join_launcher_rules.hpp | Join in the launcher: the rules both sides agreed (form limits, 13 or older, which English lines may show, reading the Discord bot's answers). No network. |
| join_waiting_room.hpp | Many sign-ups at once: how soon a launcher asks again, the pass for asking its own state without the database (3 hours, state only), the door that lets one database check in at a time and one request for each Steam account. |
| json.hpp | Our own small JSON reader and writer. |
| launch_check.hpp | Whether this PC can start the game at all, asked before a search. |
| launch_reset.hpp | The one-time wipe of beta data, only with a full typed sentence (--launch-reset). |
| launcher_activity.hpp | What screen the player is on, for the numbers. |
| launcher_log.hpp | One log file for each time the launcher is opened, the last ten kept. |
| launcher_state_report.hpp | Writes down what the launcher looked like at a moment worth recording, for bug reports. |
| leaderboard.hpp | Reads the rankings answer in the launcher. |
| league_night.hpp | League night, the rules: which day on the UK clock, who gets the extras, giving up fast, how the XP adds up. Off without its settings file. No database. |
| league_points.hpp | The League points rules. |
| league_record.hpp | Records who queued together in each normal 5v5 and how it ended. |
| league_season.hpp | The League's season dates. |
| legal_rules.hpp | Rules for accepting the terms: versions, lowest age, who must see the screen. |
| loadout_sets.hpp | The three loadouts a player can switch between. |
| loadout_slots.hpp | Which slot an item goes in, for which side. |
| local_coordinator.hpp | The host's own web server: every web address of the host arrives here and is sent to the right service. |
| major_notice_text.hpp | The Major's notification texts, short enough to be saved. |
| major_rules.hpp | The Major's rules. |
| match_analysis.hpp | Match analysis: the numbers read out of each match recording. |
| match_coach.hpp | The after-match coach: what went well, what did not and how to improve. |
| match_drops.hpp | What a player gets at the end of a match: the lists and the roll. |
| match_due.hpp | Whether a player has a cup or League match coming up. |
| match_history.hpp | Reads the match history answer in the launcher. |
| match_ready_check.hpp | The accept prompt before the map ban. |
| match_start_rules.hpp | Why a match did not start and who is let off. Rules only. |
| matchmaking_protocol.hpp | The text form of what the launcher and the host say about matchmaking. |
| matchmaking_service.hpp | The queue and lobby service itself: start, stop, the timer, settings, shared look-ups. Features are in src/matchmaking_service. |
| matchmaking_session.hpp | The launcher's own copy of the last matchmaking answer, and sending intents. |
| member_perks.hpp | What Supporter and Supporter+ give. |
| memory_breakdown_note.hpp | Picks the game's memory figures out of gc_log.txt. |
| message_important_rules.hpp | Important staff messages pop-up, next update): reads the Discord bot's important number (missing = 0, at most 99) and writes the host's important= line. No network. |
| mint_bridge_host.hpp | The launcher's end of the line to the running game (csgc.dll). |
| mint_journal.hpp | Remembers openings already sent, so a second click never opens twice. |
| mint_service.hpp | The host's side of the roll: asks the GC's own case-opening library what comes out. |
| missions.hpp | The mission list, its sums and when one is done. Shared by launcher and host. |
| models.hpp | The basic shapes used everywhere: an item, a player, a report, a lobby, rarity and sort types. |
| montage_hold_after_film.hpp | Declares montage_end_tick and the 1 s hold. |
| montage_reload_wait.hpp | The wait between two layers, so the game does not close. |
| month_price_switch.hpp | The switch of the monthly prices: csgo_project_month_prices.cfg beside the host, off without it. |
| names_when_aiming.hpp | After a quit in a warm-up target drill the names when aiming come back at the next start, unless the player had them off. |
| overwatch_evidence.hpp | Turns a recording into the game's own evidence file. |
| partner_service.hpp | The partner API for other sites. Reads only. |
| party_invites.hpp | Rules for a party's open invitations: every member may invite, a limit each, whose name is read, what goes when somebody leaves. |
| party_rank_rules.hpp | How far apart in rank a party may be. |
| player_lookup.hpp | The list behind the admin boxes that fill in a player's name. |
| player_role.hpp | Works out a player's usual role from their playstyle. |
| player_socials.hpp | Linked social accounts, and turning a pasted address into a name. |
| power_qos.hpp | Windows' power saving hints: keeps the launcher light while the game runs. |
| price_wait.hpp | Quick sell waits only for an item nobody has a price for yet. |
| prize_pool_display.hpp | The prize pool figure shown on pages, without adding up every row each time. |
| profile.hpp | Speed measuring marks for special test builds only. Empty in every normal build. |
| progression.hpp | XP, levels, XP Overload and prestige. Rules only. |
| quick_sell.hpp | The quick sell sums. |
| quick_sell_wear.hpp | How far a player's quick sell rate is worn down. |
| rare_special_items.hpp | The knives and gloves of a case, as the launcher knows them. |
| recording_reader_words.hpp | Plain sentences for a recording that cannot be used. |
| referral_rewards.hpp | Rewards for friend codes and creator codes. |
| report_chat.hpp | Keeps recent chat so a chat report shows what was typed. |
| search_steps.hpp | Pressing Find match: the update list gets 4 seconds, and a search nobody answered is looked into, and an outdated launcher's search is stopped. |
| season.hpp | When a season starts and ends. |
| season_pass.hpp | The Season Pass rules. |
| season_pass_link.hpp | The form in which the pass is told to the game. |
| season_rewards.hpp | What each rank is paid at a season's end. The rules. |
| secret_compare.hpp | Compares a password so the time it takes gives nothing away. |
| server_ping.hpp | Measures the connection to our game servers. |
| settings_put_back.hpp | Keeps a copy of a settings file and puts it back, never over newer settings. |
| sha256.hpp | SHA-256 and HMAC-SHA-256 through Windows CNG (bcrypt.dll). |
| share_page.hpp | The public web page for one match. |
| shop_tools.hpp | The shop's name tags and storage units at fixed prices. |
| sign_up_limits.hpp | What one internet address may ask while signing up:. |
| skin_database_host.hpp | The host's side of the Skin Database page. |
| source_assets.hpp | Reads the game's own file types: packs, pictures, models, materials. |
| souvenir_price.hpp | A souvenir's tournament goes on a sheet price only, never on a CSFloat price. |
| souvenir_sticker_kits.hpp | Stickers the game can put on souvenirs. Made by a tool. |
| startup_trace.hpp | Measures where start-up time goes. |
| statistics_limits.hpp | How many reports for our figures one internet address may send in an hour: installs, sign-up steps, launcher starts with crashes, PC details, FPS reports, clips and game reports. |
| stats_service.hpp | Records the numbers behind the team's dashboard. The core; parts are in src/stats_service. |
| stats_types.hpp | What matchmaking hands to the numbers. |
| steam_auth.hpp | Reads which Steam account is signed in on this PC. |
| steam_avatars.hpp | Finds the web address of a player's Steam picture for the pages. |
| steam_pictures.hpp | The host's kept list of Steam picture addresses, so the website need not ask Steam. |
| steam_proof.hpp | The launcher's half of "Sign in through Steam". |
| steam_question_pace.hpp | "Sign in through Steam": a look at the form of Steam's answer before Steam is asked, and the calm pace for these questions, with a slow line for addresses that bring made-up answers. |
| sticker_modeller.hpp | Makes the model of a sticker that was moved off its normal place. |
| stuck_queue_fit.hpp | : the stuck queue fallback. |
| studio_sticker_prices.hpp | This week's studio price of each sticker: nothing is ever worth more, loose or on a gun. |
| team_bridge_commands.hpp | Every team command for the page, player and admin. |
| team_client.hpp | The launcher's way of calling the team service. |
| team_config.hpp | Every team mode setting with its default and limits. |
| team_features_answer.hpp | What the launcher makes of each kind of answer about team mode. |
| team_logo.hpp | Checks and resizes an uploaded team logo. |
| team_logo_files.hpp | Puts team logos on the player's PC for the scoreboard. |
| team_repository.hpp | Every table the teams own. |
| team_rewards.hpp | What a placement pays, and how the team service pays it. |
| team_service.hpp | The team service: its door, settings, seasons and timer. |
| team_split.hpp | The fairest way to put the groups on two sides. |
| text_encoding.hpp | Repairs item names whose special letters were mangled. |
| text_filter.hpp | A small swear word check for team names, tags and notes. |
| tradeup.hpp | The preview of a trade-up contract. The host does the real roll. |
| update_endpoint.hpp | Fetches the release list from the internet, with other ways in. |
| update_manifest.hpp | Compares the player's files with the release before sign-in. |
| video_upload.hpp | Uploads clips to YouTube and TikTok. |
| video_upload_rules.hpp | The rules and text the launcher and host share for uploads. |
| warmup_movements.hpp | My movements: a player's own recorded ways round a map. |
| warmup_quiet_log.hpp | The quiet warm-up log switch (warmup_quiet_log, on unless 0): no console log while you play. |
| warmup_routines.hpp | Saves a routine and writes the files the game needs to play it. |
| watch_evidence_job.hpp | Gets a Case Watch case ready to watch. |
| weapon_charms.hpp | The rules and text form of a charm on a gun. |
| web_brand.hpp | The logo and fonts for the host's own web pages. Made by a tool. |
| web_items.hpp | The website's item and price reads. |
| web_view_host.hpp | The launcher's window with the web page inside. The start-up part; the rest is split into the files below. |
| webview_profile.hpp | Chooses where the page engine may keep its files, never the install folder. |
| ws_client.hpp | The basics of a live connection (WebSocket) from the launcher. |
| year_card.hpp | The rules of the "Your 2026" card, no database. |
| year_card_files.hpp | Saves the year card's picture into the player's Pictures folder. |
| year_card_matches.hpp | Which match is on which year card, each on one only; late matches go on the next year's. Never deletes a card. Reads the list saved on. |
| year_card_season.hpp | When the year cards are made and shown, every year (30 December to 29 January), and the yearly yes. |
| year_card_service.hpp | Makes the year cards on the host and answers when a launcher asks for one. |
| year_card_trial.hpp | The trial year cards, 26 to 29 December, staff only, thrown away on the 30th. |

### sql

| File | What it does |
| --- | --- |
| csgo_project_schema.sql | The whole live database layout. |

### src

| File | What it does |
| --- | --- |
| account_claims.cpp | The record of every launcher sign-in given out. |
| admin_proof.cpp | Whether an admin's sign-in was proved through Steam. |
| app.cpp | Opens the launcher's window once main.cpp has set everything up. |
| auction_client.cpp | The launcher's way of calling the auction house. |
| auction_repository.cpp | The auction house's tables. |
| auction_service.cpp | The auction house on the host: listing, bidding, ending, paying out, and the prize pool's cut. |
| backend_rejection.cpp | Why the host refused a sign-in, and whether that signs the player out. |
| base_item_catalog.hpp | Hand-written list of the plain items the tool has no row for. |
| bridge_commands.cpp | The command list the launcher's pages talk to. |
| bridge_dispatcher.cpp | The line between the C++ and the pages: takes a command from a page, runs it on the right thread and answers. |
| case_keys.hpp | Which key opens which case. Made by a tool. |
| case_watch.cpp | Case Watch: who may review, and how a case is decided. |
| cheat_refunds.cpp | See cheat_refunds.hpp for what this does and why. |
| client_session.cpp | Signing in by itself with the 7 day "keep me signed in", without a screen. |
| clip_end_before_film.cpp | See include/csgo_project/clip_end_before_film.hpp. |
| clip_maker.cpp | Makes highlight clips on the player's PC, hidden: picks the moment, films it, puts it together. |
| clip_maker_montage.inc | The Montage Maker part of the clip maker. |
| clip_maker_movie.inc | "Make and edit video", the finished movie. |
| clip_maker_music.inc | The player's own song: reading it and finding the beat. |
| coach_session.cpp | The Sunday coaching session: the UK clock, the week, and the session made from a week of notes. |
| coach_sunday_service.cpp | The Sunday coaching session on the host. |
| collectible_catalog.hpp | Trophies, pins, coins and medals. Made by a tool. |
| coordinator_api_client.cpp | Calls the host's web addresses, with a try-again and kept-open connections. |
| coordinator_bootstrap.cpp | Starts the built-in coordinator and matchmaking on a host. |
| coordinator_event_listener.cpp | Windows.h defines min/max as macros unless this is set, which turns std::min(a, b) into a syntax error. |
| coordinator_settings.cpp | Which host address and port are used. |
| coordinator_url_utils.cpp | Takes a host address apart into name, port and path. |
| crash_report.cpp | Notices a crash, collects what is useful and keeps it for the numbers and tickets. |
| crash_tickets.cpp | Crash tickets. See crash_tickets.hpp. |
| csfloat_month_prices.cpp | Monthly market prices: every skin about once a month with all its wears, spread evenly. |
| cup_client.cpp | The launcher's way of calling the cups. |
| cup_service.cpp | The Weekly Cup's host half. See cup_service.hpp for the flow and cup_rules.hpp for the rules. |
| database_manager.cpp | One connection to MariaDB: running statements, kept prepared ones, joining again. |
| database_settings.cpp | Reads the database settings from a file beside the host. |
| demo_download_job.cpp | Downloads a recording from the game servers. |
| demo_list.cpp | The Demos page's list of recordings on this PC. |
| discord.cpp | NOT BUILT: an older way of showing your status through Discord's own kit, which is not in this release. The working one is discord_status.cpp. |
| discord.hpp | CS:GO Project - Discord Rich Presence. |
| discord_link_host.cpp | The community host's side of reading Discord links. |
| discord_link_tickets.cpp | Short-lived tickets so nobody can link someone else's account. |
| discord_status.cpp | Shows what the player is doing on Discord, talking straight to the Discord app. |
| discord_status.hpp | What the rest of the launcher may ask of the Discord status. |
| doppler_phase_catalog.hpp | Each Doppler phase and gem. Made by a tool. |
| duel_client.cpp | The launcher's way of calling the duels. |
| duel_log.cpp | Reads the duel server's own log lines. |
| duel_service.cpp | Winsock2.h pulls in windows.h, whose min and max macros break std::min and std::max. |
| elo_calculator.cpp | The rating sums for one map, and the list of rank tiers. |
| elo_service.cpp | The rating service: takes match results in, saves them, profiles, history, rankings, chat, leaving. |
| fps_share.cpp | FPS sharing, the launcher's side. |
| game_failed_report.cpp | See include/csgo_project/game_failed_report.hpp. |
| game_launch.cpp | Starts the game with the right settings and watches it. |
| game_level.cpp | Starting the game at the normal user level. See include/csgo_project/game_level.hpp for why, and for what deliberately stays the same. |
| game_problem.cpp | The last thing that went wrong with the game, for the page. |
| game_state_feed.cpp | See the header for what this is and why. The short version: the game posts its own score and the player's kills, assists and deaths to this PC, and the Discord presence shows them. |
| game_watermark.cpp | See game_watermark.hpp. The archive handling here matches GC\tools\pbin_item_floats.py (read_entries / write_zip) exactly, so the launcher, pbin_watermark.py and pbin_item_floats.py can each run on what the others wrote. |
| gc_item_mapping.cpp | All_catalog_entries() lives in client_state.hpp (it merges five generated arrays into one view on first use). |
| gzip_stream.cpp | A small streaming gzip reader. See gzip_stream.hpp for what it is for. |
| host_instance.cpp | Makes sure only one community host runs on a machine, whichever Windows login it is in. |
| host_market_prices.cpp | The host's one shared price list, CSFloat first, then the sheet. |
| host_runtime.cpp | Host_runtime -- implementation. See host_runtime.hpp for why it exists. |
| host_shop_prices.cpp | The shop's prices, refreshed once a week when the host is quiet. |
| host_upkeep.cpp | Host upkeep: float medals in the background and the dead item clear-out. |
| host_web_service.cpp | The host's half of signing in through Steam, and its line to the website's skin database. |
| http_client.cpp | The launcher's way of fetching and sending web requests. |
| http_transport_policy.cpp | The connection settings that work on a stranger's PC (safe connection versions, proxies). |
| i18n_catalog.hpp | Every word in ten languages for the C++ side. Made by a tool, never edited. |
| identity_tickets.cpp | Identity token reset requests. See identity_tickets.hpp. |
| inventory_bonuses.cpp | Extra match bonuses the host gives, such as the first win of the day. |
| inventory_grants.cpp | Turns "give them three of these" into real items for an admin. |
| inventory_manager.cpp | The launcher's and the host's item work: connecting, asking the host, who is who, bans. |
| inventory_pass.cpp | The Season Pass, launcher and host. |
| inventory_price_cache.cpp | Keeps found prices and fetches missing ones in the background. |
| inventory_pricing.cpp | What an item is worth: price sheet, wear, patterns, stickers, StatTrak. |
| inventory_progression.cpp | XP, prestige and Case Watch on the host, with the database. |
| inventory_repository.cpp | The players', items' and tables' database code: making and moving on the tables, and the shared parts. |
| item_catalog.hpp | Every skin, case and item in the game. Made by a tool, never edited. |
| item_images.cpp | Finds the picture address of an item. |
| item_preview.cpp | Builds the 3D view of an item from the player's own game files. |
| join_launcher_host.cpp | Puts a new player's question on the safe line for the Discord bot and gives the screen the answer, says when to ask again, keeps the 25 seconds against double presses (PC and Steam account, never the internet address), sends ... |
| json.cpp | Reads and writes JSON, the text format of the update list and the settings. |
| launch_check.cpp | Whether this PC can start the game at all, asked before a search. |
| launch_reset.cpp | Wipes the players' items and ratings once, for a fresh start. It only runs with a full typed sentence (--launch-reset). |
| launcher.manifest | Tells Windows the launcher always runs as administrator, and about screen scaling. |
| launcher.rc | The icon, version number and manifest built into the programs. |
| launcher_log.cpp | LauncherLog -- implementation. See launcher_log.hpp for why it exists. |
| launcher_state_report.cpp | The state dump -- implementation. See launcher_state_report.hpp for why. |
| leaderboard.cpp | Reads the rankings answer in the launcher. |
| league_night.cpp | League night, the rules only. See league_night.hpp. |
| league_record.cpp | LeagueRecord: see league_record.hpp for what it keeps and why. |
| local_coordinator.cpp | The host's own web server: every web address of the host arrives here and is sent to the right service. |
| locale_defaults.hpp | The first language and currency, taken from Windows. |
| main.cpp | The program's first code: reads the start options, stops a second copy, sets up crash catching, and starts the launcher or the host. |
| match_analysis.cpp | Turns the numbers read from a match recording into the analysis under a match, and saves them. |
| match_coach.cpp | The after-match coach: what went well, what did not and how to improve. |
| match_coach_personal.cpp | The personal coach: advice for this player's own role and habits. |
| match_drops.cpp | What a player gets at the end of a match. See match_drops.hpp. |
| match_drops.rc | Builds the drop lists into the host and the admin launcher. |
| match_history.cpp | Reads the match history answer in the launcher. |
| match_ready_check.cpp | The accept prompt before the map ban. |
| matchmaking_protocol.cpp | The text form of what the launcher and the host say about matchmaking. |
| matchmaking_service.cpp | The queue and lobby service itself: start, stop, the timer, settings, shared look-ups. |
| matchmaking_session.cpp | The launcher's own copy of the last matchmaking answer, and sending intents. |
| mint_bridge_host.cpp | The launcher's end of the line to the running game (csgc.dll). |
| mint_service.cpp | The launcher's CMake defines this as 1 (admin build, mint library found) or 0 (player build, or admin build without the library). |
| montage_hold_after_film.cpp | The montage runs on up to 1 s past the film moment, but stops before the tick the picture first changes (filmMoveTick); 0 holds nothing. Next update only. |
| music_kit_catalog.hpp | Music kits. Made by a tool. |
| overwatch_evidence.cpp | Builds the game's Overwatch evidence file. See overwatch_evidence.hpp for the file layout and why each part is the way it is. |
| own_interp.cpp | Reads cl_interp and cl_interp_ratio from the player's own autoexec.cfg. |
| partner_service.cpp | The partner API. See include/csgo_project/partner_service.hpp for what it is, and website/developers for how partners are told to use it. |
| player_role.cpp | Works out a player's usual role from their playstyle. |
| progression.cpp | XP, levels, XP Overload and prestige. Rules only. |
| rolled_items_catalog.hpp | Extra items a case can give that the made lists had missed. Only add at the end. |
| season_rewards.cpp | What each rank is paid at a season's end. The rules. |
| server_ping.cpp | Measures the connection to our game servers. |
| sha256.cpp | SHA-256 and HMAC-SHA-256 over CNG. |
| share_page.cpp | The public web page for one match. |
| skin_database_host.cpp | The community host's side of the launcher's Skin Database page. |
| sound_player.hpp | Plays the launcher's own sounds at the chosen volume. |
| source_assets.cpp | Reads the game's own file types: packs, pictures, models, materials. |
| stats_service.cpp | Records the numbers of the project on the host: searches, matches, crashes. Its bigger parts are in src/stats_service. |
| steam_auth.cpp | Reads which Steam account is signed in on this PC. |
| steam_avatars.cpp | Finds the web address of a player's Steam picture for the pages. |
| steam_pictures.cpp | The address of each player's Steam picture. See steam_pictures.hpp. |
| steam_proof.cpp | The launcher's half of "Sign in through Steam". |
| sticker_modeller.cpp | The sticker modeller: a placed sticker's model, made by the game's own code (see include/csgo_project/sticker_modeller.hpp). |
| sticker_modeller_core.inc | The game's own sticker model code, copied out by a tool. Never edited. |
| team_bridge_commands.cpp | Every team command for the page, player and admin. |
| team_client.cpp | The launcher's way of calling the team service. |
| team_logo.cpp | The three stb headers, implemented in THIS translation unit only. |
| team_logo_files.cpp | Puts team logos on the player's PC for the scoreboard. |
| team_repository.cpp | Every table the teams own. |
| team_service.cpp | The team service: its door, settings, seasons and timer. |
| team_service_league_points.cpp | The new League's points and the season's close. |
| team_service_major.cpp | The Major: seeding, bracket, times, results. |
| team_service_matches.cpp | The team queue's host half, scoring, the leaderboard, availability. |
| team_service_rewards.cpp | League and Major prizes. |
| team_service_teams.cpp | Teams, rosters, joining and looking for a team. |
| tournament_stickers.hpp | Which stickers belong to which tournament. Made by a tool. |
| tradeup.cpp | The preview of a trade-up contract. The host does the real roll. |
| update_endpoint.cpp | Fetches the list of files of the newest update from the internet. |
| update_manifest.cpp | Compares the player's files with the release before sign-in. |
| video_upload.cpp | Uploads clips to YouTube and TikTok. |
| warmup_movements.cpp | See warmup_movements.hpp. |
| warmup_routines.cpp | Saves a routine and writes the files the game needs to play it. |
| watch_evidence_job.cpp | Gets a Case Watch case ready to watch. |
| web_items.cpp | The website's item reads. See include/csgo_project/web_items.hpp for what it is for and who may ask. |
| web_view_host.cpp | Rich Presence, through a facade that names nothing from the Discord SDK -- so this file compiles identically whether or not the SDK is present. |
| webview_profile.cpp | Both must be defined BEFORE windows.h, and this file is the first thing in its own translation unit -- so it is the one that has to do it. |
| ws_client.cpp | Windows.h defines min/max as macros unless this is set, which turns std::min(a, b) into a syntax error. |
| year_card.cpp | "Your 2026" card rules. See year_card.hpp and the game-designer's "Design 3b - Build list, Your 2026", parts 1, 2 and 4. |
| year_card_files.cpp | Your 2026: the card's picture into Pictures\CSGO Project. |
| year_card_matches.cpp | Which match is on which year card, each on one only; late matches go on the next year's. Never deletes a card. Reads the list saved on 31 December 2026. |
| year_card_service.cpp | "Your 2026" on the host. See year_card_service.hpp and the game-designer's "Design 3b - Build list, Your 2026", parts 3 and 4. |
| year_card_trial.cpp | The trial year cards, 26 to 29 December, staff only, thrown away on the 30th. |

### src/auction_service

| File | What it does |
| --- | --- |
| auction_service_internal.hpp | Shared helpers of the auction files. |
| auction_service_quick_sell.cpp | Quick sell: the price, the sale, and selling down to the item limit. |

### src/bridge

| File | What it does |
| --- | --- |
| auction_calls.hpp | Passes a request through to the host's auction address. |
| auction_commands.cpp | The auction house, for players and admins. |
| bridge_shared.cpp | Small helpers the command files share: money, Steam ids, request keys, season numbers. |
| bridge_shared.hpp | The shared header of src/bridge. A new command file needs a register line here. |
| charms_commands.cpp | Charms and sticker slabs on guns. |
| clip_uploads_commands.cpp | Sending clips to YouTube and TikTok, for the page. |
| clips_commands.cpp | The Clips page. |
| cup_commands.cpp | The Weekly Cup: "cup/...", "admin/cup-...". |
| demos_commands.cpp | The Demos page. |
| discord_commands.cpp | Linking a Discord account from the page. |
| discord_link_calls.hpp | Asking and telling the Discord bot about links. |
| duels_commands.cpp | Honour duels for the page. |
| friends_commands.cpp | Friends, search, avatars and name colours. |
| game_launch_commands.cpp | Start Game, whether it is running, and the checks before a search. |
| game_problem_commands.cpp | The game problem window for the page. |
| important_messages_commands.cpp | Important staff messages: the page's messages/important, refused while the game runs. |
| inventory_clear_commands.cpp | Clearing the inventory out, whole or by rule. |
| inventory_commands.cpp | The inventory grid: list, lock, store, take out, equip, delete. |
| item_json.hpp | How an item is described to the page, with stickers, drops and trades. |
| item_preview_commands.cpp | The 3D view, item pictures and an item's history. |
| join_commands.cpp | Join in the launcher, no code, next update): the page's auth/join-state, auth/join-apply and auth/join-answer, passed to the host. |
| loadouts_commands.cpp | The loadout commands for the page. |
| match_drops_commands.cpp | What matches dropped, for the page. |
| match_history_commands.cpp | Finished matches, analysis and the 2D replay for the page. |
| match_join.cpp | Gets the game onto a server, or plays a recording in the open game. |
| matchmaking_commands.cpp | The search, the lobby and its chat. |
| missions_commands.cpp | Missions, and the creator code a player supports. |
| montage_commands.cpp | The Montage Maker page. |
| news_commands.cpp | News, the fair play numbers and opening web links. |
| party_commands.cpp | Parties, looking for group and the map pool. |
| pass_commands.cpp | The Season Pass page. |
| profile_commands.cpp | Profiles, socials, bonuses and commends for the page. |
| quick_open_commands.cpp | Quick open: many cases at once. |
| quick_sell_commands.cpp | Quick sell and selling down to the limit, for the page. |
| rating_commands.cpp | Ratings and rankings for the page. |
| server_list_commands.cpp | The Servers tab. |
| settings_commands.cpp | The Settings page and the launcher's sounds. |
| shop_commands.cpp | The shop for the page. |
| shop_rows.hpp | How a shop row, a flash round and a season are priced and described. |
| sign_in_commands.cpp | Signing in and out for the page. |
| skin_database_commands.cpp | The Skin Database page's commands. |
| sticker_studio_commands.cpp | The Sticker Studio: searching stickers and Make craft. |
| tradeup_commands.cpp | Trade-up contracts, and what a case holds. |
| trading_commands.cpp | Trading for the page, and what is in a storage unit. |
| update_commands.cpp | The update check and "Update now". |
| warmup_commands.cpp | The Warm-up page's commands. |

### src/game_launch

| File | What it does |
| --- | --- |
| game_launch_cursor_lock.cpp | Keeps the mouse inside the game window. |
| game_launch_internal.hpp | Shared constants and helpers of the files in this folder. |
| game_launch_open_game.cpp | Talks to a game that is already open: joining, settings, bringing it to the front. |
| game_launch_options.cpp | Launch options and the launcher's settings file. |
| game_launch_recordings.cpp | Records matches: the folder, its size cap, names. |

### src/inventory_manager

| File | What it does |
| --- | --- |
| inventory_manager_account_claim.cpp | Gives out an account's launcher sign-in on the host. |
| inventory_manager_admin_players.cpp | What an admin does to a player: bans, invites, restoring, rating back, top-ups. |
| inventory_manager_admin_requests.cpp | The host's answers to the admin launcher, each with its permission check. |
| inventory_manager_auction.cpp | Checks before an item can go in the auction house. |
| inventory_manager_ban_gate.cpp | The ban gate every launcher request passes first: counts the sign-up question, refuses a banned account, tells the ban only to its owner. |
| inventory_manager_bot_requests.cpp | What the Discord bot asks the host: bans, names, payouts, appeals, invites, links. |
| inventory_manager_cases_once.cpp | Gives rolled cases once even across a crash: fixed uids looked for first; pays and gives through spawn_or_pay_once_locked. |
| inventory_manager_crash_ticket_client.cpp | Text only, never the crash file. |
| inventory_manager_crash_tickets.cpp | Crash tickets: the launcher's "Open a ticket for me" button after a new kind of game crash, and the Discord bot's side of it. |
| inventory_manager_drops.cpp | Big drops on Home, a player's own drops, float ranks. |
| inventory_manager_friends.cpp | Friends, player search and who is online. |
| inventory_manager_identity.cpp | Who is who: each player's identity token, the identity lock ticket and the Discord link ticket. |
| inventory_manager_important_messages.cpp | Important staff messages: the host keeps each player's unread important count (table player_message_important) from the Discord bot's unread counts; the launcher asks for it. Off while messages_page_open is off. |
| inventory_manager_internal.hpp | Shared line formats, limits and small checks of the files in this folder. |
| inventory_manager_invite_state.cpp | Tells the sign-up screen where a request for an invite code is up to. |
| inventory_manager_item_limit.cpp | The 10,000 item limit: what still fits and paying for what does not. |
| inventory_manager_items.cpp | Deleting, stickering and charming an item, and who has held it. |
| inventory_manager_join.cpp | Join in the launcher: who may ask (Steam sign-in, no ban, no account, setting on), the Discord bot's yes on /v1/bot/join-approved, letting a marked account in at sign-in, skipping Discord only while staff messages reach them. |
| inventory_manager_league_night.cpp | League night, the giving: writes down who gets what once for each match (table league_night_grants), gives the cases, tries again every two minutes. |
| inventory_manager_legal.cpp | Accepting the terms, on the host and in the launcher. |
| inventory_manager_loadouts.cpp | The three loadouts, launcher and host. |
| inventory_manager_match_drops.cpp | Gives match drops on the host, once each, with a waiting list and staff page. |
| inventory_manager_messages.cpp | Unread message counts for the website's Messages page. |
| inventory_manager_minting.cpp | Making items: requests, batches, the odds boost and the daily checks. |
| inventory_manager_missions.cpp | The mission board and claiming. |
| inventory_manager_pass_admin.cpp | Stars by hand and the pass for everyone, for admins. |
| inventory_manager_profile.cpp | A player's profile: name, bio, socials, showcase, commends, reports. |
| inventory_manager_recordings.cpp | Links to a match recording, for the player or Case Watch. |
| inventory_manager_referrals.cpp | Creator codes and handing out what a code pays. |
| inventory_manager_season_rewards.cpp | Paying the season's end rewards. |
| inventory_manager_seasons.cpp | Season dates and names. |
| inventory_manager_service_requests.cpp | The host's door: every launcher request arrives here, is checked and sent on. An action must be in its list here and have a handler. |
| inventory_manager_shop.cpp | The shop: rotation, flash rounds and season. |
| inventory_manager_skin_database.cpp | The launcher's side of the Skin Database page: asks the host. |
| inventory_manager_social_requests.cpp | The host's answers on friends, profiles, loadouts, clips and trades. |
| inventory_manager_sync.cpp | Keeps a player's inventory and the host's copy the same. |
| inventory_manager_team_rewards.cpp | Gives out League, Major and cup prizes. |
| inventory_manager_trading.cpp | Trade offers, blocks, the Looking for list, not-for-trade marks. |

### src/inventory_repository

| File | What it does |
| --- | --- |
| inventory_repository_admin.cpp | Admin permissions and the record of what admins did. |
| inventory_repository_bans.cpp | Bans in the database. |
| inventory_repository_charms.cpp | Charms and slabs in the database. |
| inventory_repository_discord_links.cpp | Which Discord account belongs to which player. |
| inventory_repository_drops.cpp | Float ranks and recent drops in the database. |
| inventory_repository_elo_refunds.cpp | Rating a moderator gives back. |
| inventory_repository_friends.cpp | Friends in the database. |
| inventory_repository_internal.hpp | Shared helpers of the files in this folder: row reading, limits, text checks. |
| inventory_repository_invites.cpp | Invite codes in the database. |
| inventory_repository_item_limit.cpp | Counts an inventory and lists what quick sell can take. |
| inventory_repository_items.cpp | Changing one item: giving, deleting, restoring, stickers, who has held it. |
| inventory_repository_join.cpp | Join in the launcher in the database: join_approvals (one row per Steam account, unused it counts for 7 days from the approval) and join_taken_back (a no is remembered 30 days), using the mark once in one transaction through ... |
| inventory_repository_load_save.cpp | Loading and saving a whole inventory, item definitions and the inventory version. |
| inventory_repository_loadouts.cpp | The three loadouts in the database. |
| inventory_repository_minting.cpp | Made items in the database: the item, the record, the odds boost, integrity records. |
| inventory_repository_missions.cpp | Missions in the database. |
| inventory_repository_pass.cpp | The pass in the database. |
| inventory_repository_players.cpp | A player's own row: name, bio, socials, showcase, commends, perks and the player search. |
| inventory_repository_referrals.cpp | Creator codes in the database. |
| inventory_repository_reports.cpp | Player reports in the database. |
| inventory_repository_season_rewards.cpp | Season reward runs in the database. |
| inventory_repository_seasons.cpp | Season dates and names in the database. |
| inventory_repository_shop.cpp | The shop rotation and flash rounds in the database. |
| inventory_repository_trade_lists.cpp | Blocks, who may send offers, Looking for, not-for-trade marks in the database. |
| inventory_repository_trading.cpp | Trade offers in the database: make, accept, cancel, run out. |
| inventory_repository_wallet.cpp | Wallet balances and every change to them. |

### src/matchmaking_service

| File | What it does |
| --- | --- |
| matchmaking_service_balancing.cpp | The Admin page's Balancing settings. |
| matchmaking_service_community_bans.cpp | Takes a banned player off the game servers. |
| matchmaking_service_cup_and_major.cpp | Matches made for the Weekly Cup and the Major. |
| matchmaking_service_duels.cpp | Keeps players in an honour duel out of the search. |
| matchmaking_service_form_match.cpp | Makes a match out of the queue: picks players, balances the teams, seats the lobby. |
| matchmaking_service_internal.hpp | Shared limits and helpers of the files in this folder. |
| matchmaking_service_leaving.cpp | Leaving a lobby: the rating cost and putting the others back in the queue. |
| matchmaking_service_lobby.cpp | A lobby's life: map ban, failed, who turned up, the end. |
| matchmaking_service_lobby_state.cpp | What a player's launcher is told about its search, lobby and match. |
| matchmaking_service_map_pools.cpp | The map pools the Admin page edits. |
| matchmaking_service_match_bans.cpp | Bans for missing or leaving matches. |
| matchmaking_service_match_server.cpp | Gets a game server ready: choice, map, match settings, who is on it. |
| matchmaking_service_match_start.cpp | Matches that never start: why, who was there, letting off a first crash. |
| matchmaking_service_party.cpp | Parties and looking for group. |
| matchmaking_service_public_lists.cpp | Server lists and live numbers for the Servers tab, website and Discord. |
| matchmaking_service_queue_health.cpp | Notices a queue that should have made a match and has not. |
| matchmaking_service_queue_numbers.cpp | Who is searching, usual waits, and the minute record for the numbers. |
| matchmaking_service_rcon.hpp | Talks to a game server's console and reads its answers. |
| matchmaking_service_renames.cpp | Puts a new username right in a party, queue, lobby or match. |
| matchmaking_service_requests.cpp | Every request matchmaking answers. |
| matchmaking_service_server_pool.cpp | Which game servers are free, busy, resting or lent. |

### src/stats_service

| File | What it does |
| --- | --- |
| stats_service_bot_feed.cpp | The summary the Discord bot reads. |
| stats_service_fps.cpp | FPS sharing, the host's side. POST /v1/stats/fps from launchers whose player said yes (fps_share.cpp). |
| stats_service_game_events.cpp | Events the game servers send for the numbers. |
| stats_service_internal.hpp | Shared helpers of the files in this folder. |
| stats_service_launcher_reports.cpp | What launchers report: installs, PC details, closings, findings. |
| stats_service_public_page.cpp | The numbers anyone may see, the staff list, last played. |
| stats_service_sessions.cpp | Launcher visits and the steps to a match. |
| top_unboxes.hpp | The best openings of a day, for the Discord bot. |

### src/web_view_host

| File | What it does |
| --- | --- |
| web_view_host_backend.cpp | Connecting to the host or database at the start, and the host window's status. |
| web_view_host_events.cpp | Live events from the coordinator and the host, passed to the page. |
| web_view_host_files.cpp | File pickers, outside links and starting the updater. |
| web_view_host_game_watch.cpp | Keeps out of the way while the game runs, and notices when it closes. |
| web_view_host_impl.hpp | The window's shared state and small helpers for the files below. Not for anyone else. |
| web_view_host_inventory_sync.cpp | Keeps the launcher, the game and the server agreeing on the inventory. |
| web_view_host_matchmaking_poll.cpp | The once a second check that drives the queue, the accept prompt and the lobby. |
| web_view_host_mint_bridge.cpp | Answers the game's requests: opening cases, contracts, store buys, gifts. |
| web_view_host_page.cpp | Starting the web page and sending messages to it. |
| web_view_host_pass_link.cpp | Keeps the Season Pass in the game the same as the host's. |
| web_view_host_sign_in.cpp | Signing in and out, bans and the account lock, on the window's side. |
| web_view_host_social_poll.cpp | The regular check for friends, party invites and news. |
| web_view_host_tray.cpp | The tray icon, Windows pop-ups and the flashing taskbar button. |
| web_view_host_window.cpp | Making, moving, sizing and closing the window. |

### tools

| File | What it does |
| --- | --- |
| bridge_tests.cpp | Checks: the page channel. |
| build_mint_lib.bat | Builds the GC's case-opening library. |
| check_warmup_scripts.py | Reads the warm-up scripts for mistakes the game would stop on. Run it on the joined file. |
| client_session_tests.cpp | Checks: a real "no" from the host against "not now". |
| extract_sticker_modeller.py | Copies the sticker model code out of the GC. |
| generate_bridge_types.py | Makes the page's types from what the C++ sends. |
| generate_clip_boxes.py | Adds the map's invisible walls to those files. |
| generate_game_routine_files.py | Joins the warm-up scripts and turns them into code. Run after any change to them. |
| generate_game_watermark_files.py | Turns the watermark files into code. |
| generate_i18n_hpp.py | Makes the C++ side's words. |
| generate_i18n_ts.py | Makes the screens' words. Turn the file back to plain line ends after. |
| generate_item_catalog.js | Makes the item list. |
| generate_music_kit_catalog.py | Makes the music kit list. |
| generate_prefire_lines.py | Packs the Prefires spots made in the game. |
| generate_prefire_routes.py | The owner's own prefire routes. |
| generate_souvenir_sticker_kits.py | Makes the souvenir sticker list. |
| generate_walk_spots.py | Makes the Walking Deathmatch places. |
| generate_warmup_maps.py | Makes the routes and holds of each map. A full run needs the pro results folder. |
| generate_web_brand.py | Turns the logo and fonts into code for the host's web pages. |
| inventory_grants_tests.cpp | Checks: giving items. |
| inventory_pricing_tests.cpp | Checks: what an item is worth. |
| join_web_view_host.py | Puts the split window files back together as one text for two checks. |
| json_tests.cpp | Checks: our JSON reader. |
| leaderboard_tests.cpp | Checks: reading the rankings. |
| make_clip_assets.py | Makes the pictures and sound added to every clip. |
| make_fraunces_soft.py | Makes our font files from Google's Fraunces. |
| make_host_folder.bat | Builds the HOST LAUNCHER HERE folder. |
| make_pattern_tiers.py | Makes the list of rare patterns. |
| match_history_tests.cpp | Checks: reading the match history. |
| matchmaking_protocol_tests.cpp | Checks: the matchmaking text form. |
| nav_reader.py | Reads the game's floor files. |
| season_rewards_tests.cpp | Checks: season's end rewards. |
| steam_avatar_tests.cpp | Checks: reading a Steam picture address. |
| sync_assets.cmake | Makes the assets beside the built launcher match ours. |
| text_encoding_tests.cpp | Checks: mangled names repaired. |

### tools/gc_mint_root

| File | What it does |
| --- | --- |
| CMakeLists.txt | Builds the GC's case-opening library for the host. |

### tools/host_folder_files

| File | What it does |
| --- | --- |
| csgo_project_discord_status.example.cfg | Example of the Discord bot settings. |
| csgo_project_duels.example.cfg | Example of the duel server settings. |
| csgo_project_news.example.json | Example of the news file. |
| READ ME FIRST.txt | How to run the host. Goes beside it. |
| Start Host Launcher.cmd | Starts the host. |

### tools/link_helper

| File | What it does |
| --- | --- |
| csgo_project_link.cpp | The tiny program that opens invite links without Windows asking for administrator rights. |

### tools/movement_spots

| File | What it does |
| --- | --- |
| jumps.js | Finds jumps pros made, for Movement mode. |
| package.json | What jumps.js needs. |

### tools/nade_lineups

| File | What it does |
| --- | --- |
| make_lineups.py | Picks the grenade lineups. |
| nade_throws.js | Finds grenade throws in pro recordings. |
| package.json | What those tools need. |

### tools/warmup_game

| File | What it does |
| --- | --- |
| lines_game.nut | Works out the Prefires spots inside the real game. |
| READ ME.txt | How to run that in the game. |

### ui

| File | What it does |
| --- | --- |
| host.html | The page the host's window opens. |
| index.html | The page the launcher opens. |
| node-builtins.d.ts | Small type notes for vite.config.ts. |
| package.json | What the pages need, and the check commands. |
| stylelint.config.mjs | The style file rules. |
| tsconfig.json | The type check's settings. |
| vite.config.ts | How the pages are built, one word file for each language. |

### ui/src

| File | What it does |
| --- | --- |
| analysis.ts | Match analysis: the figures read out of a match recording by the reader on the game server box (plugin/tools/demo-stats) and stored by the host (match_analysis.cpp). |
| App.tsx | The whole launcher page: which screen shows, sign-in, the gates and pop-ups in front. |
| assets.ts | Where the page finds the launcher's pictures and sounds. |
| auctionScope.ts | What changed in the auctions, so only that is read again. |
| avatars.ts | Steam pictures for the players on screen. |
| banNotice.ts | Takes the host's "You are banned" sentence apart for the ban screen: the reason and the end. |
| charmMarks.ts | Which items carry a charm. |
| clipCard.ts | Draws a clip's title card. |
| clipVolume.ts | Remembers the clip volume. |
| connectionWords.ts | Says "no answer" in the player's language, for every screen. |
| discord.ts | Reads and changes the Discord link. |
| firstMatchLines.ts | Which words that screen shows. |
| flair.ts | The colour of a player's name (staff, Supporter+, Supporter). |
| gameSounds.ts | The game's own menu sounds in the launcher. |
| host.tsx | Starts the host's own window, without the player pages. |
| HostApp.css | The looks of HostApp.tsx. |
| HostApp.tsx | The host's window: Diagnostics with a status line above it. |
| instaPriceLimit.ts | Selling by itself when opening cases stops while the typed price limit is unclear. |
| inventorySort.ts | Sorting for the inventory and trade-ups. |
| inviteCodeText.ts | Finds an invite code in pasted text. A copy of invite_code_text.hpp. |
| joinDraft.ts | What was typed on the sign-up form while the player looks at the code screen or Sign In (next update). Memory only, never on disk, one Steam account, no tick boxes. |
| joinPace.ts | Sign Up while many others do (next update): when the screen asks again by itself, and when a form that never arrived is sent again. |
| launchErrors.ts | Plain words for Windows' start errors. |
| lazyPage.ts | Fetches a page's code the first time it is opened. |
| main.tsx | Starts the launcher's page. |
| majorPick.ts | When the Major match card shows on Play. Rules only. |
| membership.ts | Helpers for what is locked without a membership. |
| money.ts | How money is written. A copy of the rule in inventory_pricing.cpp. |
| moneyReadWords.ts | The two lines of MoneyRead.tsx in ten languages. |
| notifications.ts | Builds the bell's list from what the launcher already sends. |
| pageTiming.ts | Notes when the page started, for the start-up times. |
| radar.ts | The map pictures and how to place a point on them. |
| rankProgress.ts | The only place that works out the points to the next rank. |
| ranks.ts | Rank tiers for the players on screen. |
| rankTier.ts | The colour class of a rank name. |
| recordingErrors.ts | Plain words for a recording that cannot be read. |
| season.ts | When seasons start and end. A copy of season.hpp. |
| socialIcons.ts | Each site's logo. |
| socials.ts | The sites, and turning an address into a name. |
| statsMode.ts | Which mode is picked, and what each holds. |
| teamMatchTag.ts | The tag on a team match in the history. |
| timeFormat.ts | Date and time helpers for the admin pages. |
| typedMoney.ts | What a typed amount means: 12,50 and 12.50 are the same, 1,250 is refused as unclear. |
| uploads.ts | The state of the YouTube and TikTok accounts. |
| useMajorMatchRead.ts | Reads the team's Major match. |
| useSecondTick.ts | A once a second tick, only while something needs it. |
| warmupCode.ts | Modes, share codes, Bootcamp and the coach's routine. |
| wear.ts | The wear names. A copy of the rule in inventory_pricing.cpp. |
| websitePages.ts | The website addresses the launcher opens. |
| window.ts | Moving, sizing and closing the window from the page. |
| yearCard.ts | Draws the year card's picture. |
| yearSeason.ts | Which year the year card is for and when it may show; the screens' side of year_card_season.hpp. |
| yearTrial.ts | The trial year cards on the screens: when to ask, when they stop, the mark on picture and text. |

### ui/src/bridge

| File | What it does |
| --- | --- |
| bridge.ts | The one channel between the page and the C++. |
| contract.assert.ts | Checks on that list while building. Never runs. |
| contract.ts | The list of commands the launcher must answer. |
| generated.ts | Types made from the C++. Never edited. |
| types.ts | Passes all page data types on. Always import from here. |
| useBridge.ts | The reads every page uses: matchmaking, inventory, friends, trades, teams, profile and more, keeping the last good answer. |

### ui/src/bridge/payloads

| File | What it does |
| --- | --- |
| auction.ts | Data types: the auction house. |
| charms.ts | Data types: charms. |
| clipsAndDemos.ts | Data types: clips and recordings. |
| commands.ts | Data types: every command a page may ask for, what it sends and what comes back. |
| connection.ts | Data types: the launcher itself: build, window, sign-in, game, update. |
| cup.ts | Data types: the cups. |
| duels.ts | Data types: honour duels. |
| events.ts | Data types: what the launcher tells the page without being asked. |
| friends.ts | Data types: friends. |
| inventory.ts | Data types: the inventory and storage units. |
| itemPreview.ts | Data types: the 3D view and item history. |
| joinLauncher.ts | Data types: join in the launcher (the state, the reasons, the form). |
| major.ts | Data types: the Major. |
| matches.ts | Data types: finished matches. |
| matchmaking.ts | Data types: the search, the lobby and the map ban. |
| missions.ts | Data types: missions and creator codes. |
| montage.ts | Data types: the Montage Maker. |
| news.ts | Data types: news. |
| party.ts | Data types: parties and looking for group. |
| pass.ts | Data types: the Season Pass. |
| player.ts | Data types: the signed-in player. |
| profile.ts | Data types: profiles, levels, perks and Case Watch. |
| quickOpen.ts | Data types: quick open. |
| quickSell.ts | Data types: quick sell. |
| ratings.ts | Data types: rankings and rating notices. |
| seasons.ts | Data types: season rewards and dates. |
| servers.ts | Data types: game servers. |
| settings.ts | Data types: settings. |
| shop.ts | Data types: the shop. |
| skinDatabase.ts | Data types: the Skin Database. |
| stickers.ts | Data types: stickers and the studio. |
| teams.ts | Data types: teams and the League. |
| tradeUps.ts | Data types: trade-ups. |
| trading.ts | Data types: trading. |
| warmup.ts | Data types: warm-ups. |

### ui/src/components

| File | What it does |
| --- | --- |
| AcceptMatchPopup.css | The looks of AcceptMatchPopup.tsx. |
| AcceptMatchPopup.tsx | The accept prompt. |
| AfterMatch.css | The looks of AfterMatch.tsx. |
| AfterMatch.tsx | The after-match screen: rating, rank up, drops. |
| AnalysisCoach.tsx | The after-match coach. |
| AnalysisGrenades.tsx | Every grenade thrown. |
| AnalysisHeatmap.tsx | Where the kills happened. |
| AnalysisRadar.tsx | The map picture the three above draw on. |
| AnalysisReplay.tsx | The 2D replay: the map from above with everybody moving on it. |
| AnalysisReview.tsx | Moments worth another look. |
| AppShell.css | The looks of AppShell.tsx. |
| AppShell.tsx | The frame of the launcher: menu, page and side column. |
| AuctionListDialog.css | The looks of AuctionListDialog.tsx. |
| AuctionListDialog.tsx | Putting an item in the auctions. |
| Avatar.css | The looks of Avatar.tsx. |
| Avatar.tsx | A player's picture. |
| Background.css | The looks of Background.tsx. |
| Background.tsx | The moving backdrop, still while the launcher is not in front. |
| BalanceAmount.tsx | The wallet figure that counts up or down. |
| BonusBar.css | The looks of BonusBar.tsx. |
| BonusBar.tsx | What playing earns today. |
| Button.css | The looks of Button.tsx. |
| Button.tsx | The one button every screen uses, in its few looks and sizes. |
| CaseContentsPopover.css | The looks of CaseContentsPopover.tsx. |
| CaseContentsPopover.tsx | What a case can give. |
| ClearInventoryDialog.css | The looks of ClearInventoryDialog.tsx. |
| ClearInventoryDialog.tsx | Clear inventory. |
| ClearUnderPanel.css | The looks of ClearUnderPanel.tsx. |
| ClearUnderPanel.tsx | The older "clear items under an amount". No screen uses it now. |
| ClipShare.css | The looks of ClipShare.tsx. |
| ClipShare.tsx | Sharing a clip to YouTube or TikTok. |
| comingUp.ts | The dates behind "Coming up", in UK time. |
| ConfirmButton.tsx | A button that asks once more. |
| ConnectTimer.css | The looks of ConnectTimer.tsx. |
| ConnectTimer.tsx | The time left to join the server. |
| CopyButton.css | The looks of CopyButton.tsx. |
| CopyButton.tsx | Copies a short text. |
| CountUp.tsx | A figure that counts up. |
| CupSupporterPrizes.css | Its look: a plain table, no motion. |
| CupSupporterPrizes.tsx | Before sign-up: each player's prize for everyone and for paying Supporters, and the memberships won. Only when the host sends extras. |
| DiscordGate.tsx | Linking Discord after sign-in. |
| DiscordPanel.css | The looks of DiscordPanel.tsx. |
| DiscordPanel.tsx | Linking Discord. |
| EntriesTrades.tsx | Opening duels and trades. |
| ErrorBoundary.tsx | Keeps one broken screen from blanking the launcher. |
| FilterPill.tsx | One filter with its pop-out. |
| FirstMatches.css | The looks of FirstMatches.tsx. |
| FirstMatches.tsx | The screen after a new player's first five matches. |
| FirstRunGuide.css | The looks of FirstRunGuide.tsx. |
| FirstRunGuide.tsx | Four short screens for a new player. |
| FpsSharePanel.tsx | FPS sharing, in Settings. The switch that the accept-the-terms screen points to ("You can change this any time in Settings"). |
| GameProblemDialog.css | The looks of GameProblemDialog.tsx. |
| GameProblemDialog.tsx | The window for damaged files, a game already open or a crash. |
| Header.css | The looks of Header.tsx. |
| Header.tsx | The top bar: page name, wallet, bell, account. |
| HonourDuels.css | The looks of HonourDuels.tsx. |
| HonourDuels.tsx | Honour duels: the challenge, the dock and the record. |
| Icon.tsx | Our small drawn icons. |
| IdleNudgePopup.css | The looks of IdleNudgePopup.tsx. |
| IdleNudgePopup.tsx | The "come and play" card. |
| ImportantMessagePopup.css | The looks of ImportantMessagePopup.tsx. |
| ImportantMessagePopup.tsx | Important staff messages pop-up (next update): at start and while open until the message is opened on the website; never over a found match, a match lobby or a running game; Later hides it 30 minutes. |
| InventoryFilterBar.css | The looks of the row of filter pills. |
| InventoryFilterPanel.css | The looks of InventoryFilterPanel.tsx. |
| InventoryFilterPanel.tsx | The inventory's filters. |
| ItemCard.css | The looks of ItemCard.tsx. |
| ItemCard.tsx | The one card for an item, everywhere. |
| ItemFilterBar.css | The looks of ItemFilterBar.tsx. |
| ItemFilterBar.tsx | Search, sort, type and rarity for item lists. |
| ItemPreview3D.css | The looks of ItemPreview3D.tsx. |
| ItemPreview3D.tsx | The 3D item preview window: the weapon, in its finish, to turn over. |
| JoinLegalBoxes.tsx | The two boxes on the sign-up form, terms and privacy page, with links (next update). Never kept, nothing saved: LegalGate stays the record. |
| JoinScreen.css | The looks of JoinScreen.tsx. |
| JoinScreen.tsx | Join in the launcher, no code (next update): the form, checking, something to fix, waiting for a moderator with the question box, not this time, can't check now, and I have an invite code. Shown on Sign Up in place of the ... |
| LeagueMatchList.css | The looks of LeagueMatchList.tsx. |
| LeagueMatchList.tsx | A team's League matches, with points or the reason for none. |
| leagueText.tsx | Small wording helpers for the League. |
| LeaveMatchDialog.css | The looks of LeaveMatchDialog.tsx. |
| LeaveMatchDialog.tsx | "Are you sure you want to leave?" with the rating it costs. |
| legalChoices.ts | That screen's choices. |
| LegalGate.css | The looks of LegalGate.tsx. |
| LegalGate.tsx | Accepting the terms. |
| LftToggle.css | The looks of LftToggle.tsx. |
| LftToggle.tsx | "Looking for a team". |
| LoadoutPreview3D.css | The looks of LoadoutPreview3D.tsx. |
| LoadoutPreview3D.tsx | The gun and gloves together in 3D. |
| LoadoutPreviewDebug.css | The looks of LoadoutPreviewDebug.tsx. |
| LoadoutPreviewDebug.tsx | An early test view of that. No screen uses it. |
| LobbyPopulation.css | The looks of LobbyPopulation.tsx. |
| LobbyPopulation.tsx | Two live player figures. No screen uses it now. |
| LocalePanel.css | The looks of LocalePanel.tsx. |
| LocalePanel.tsx | Language and currency. |
| LookingForGroup.css | The looks of LookingForGroup.tsx. |
| LookingForGroup.tsx | Looking for group. |
| MajorBracket.css | The looks of MajorBracket.tsx. |
| MajorBracket.tsx | One side of a bracket match. Empty name = TBD. |
| MajorTimesGrid.tsx | The Major's calendar to paint. |
| MapBand.tsx | A map picture drifting behind a card's top. |
| MatchAcceptGate.tsx | Decides when the accept prompt shows, on any page. |
| MatchAnalysis.css | The looks of MatchAnalysis.tsx. |
| MatchAnalysis.tsx | The analysis under a match, with its tabs. |
| MatchClipBar.css | The looks of MatchClipBar.tsx. |
| MatchClipBar.tsx | "Make a video clip" above a match. |
| MatchDetail.css | The looks of MatchDetail.tsx. |
| MatchDetail.tsx | One match in full. |
| MatchRow.css | The looks of MatchRow.tsx. |
| MatchRow.tsx | One match in a list. |
| MembersLock.css | The looks of MembersLock.tsx. |
| MembersLock.tsx | The card shown in place of a members' feature. |
| MessagesButton.tsx | Opens the website's Messages page. |
| MoneyRead.tsx | The line under a money box: the amount as we read it, or how to type it. |
| Monogram.css | The looks of Monogram.tsx. |
| Monogram.tsx | A letter in place of a picture. |
| MyRolePanel.tsx | "My role" for the coach. |
| NeedsDiscordNote.tsx | A quiet line where Discord is needed. |
| NewsPanel.css | The looks of NewsPanel.tsx. |
| NewsPanel.tsx | News and "Coming up". |
| NextSteps.css | The looks of NextSteps.tsx. |
| NextSteps.tsx | The first week's steps. |
| Notifications.css | The looks of Notifications.tsx. |
| Notifications.tsx | The bell and its list. |
| PageMotion.ts | The gliding tab line and other page motion. |
| Panel.css | The looks of Panel.tsx. |
| Panel.tsx | The card every screen is made of. |
| PartyCard.css | The looks of PartyCard.tsx. |
| PartyCard.tsx | The party, in the side column. |
| PartyInviteDialog.css | The looks of PartyInviteDialog.tsx. |
| PartyInviteDialog.tsx | The Invite window. |
| PendingFriendCode.css | The looks of PendingFriendCode.tsx. |
| PendingFriendCode.tsx | Saves the friend's code typed at sign-up. |
| PlayAnalysis.css | The looks of PlayAnalysis.tsx. |
| PlayAnalysis.tsx | Recent play against the community. |
| PlayerLink.tsx | A player's name that opens their profile. |
| Presence.tsx | Online, offline, in a match. |
| ProfileMenu.css | The looks of ProfileMenu.tsx. |
| ProfileMenu.tsx | The account button and its menu. |
| ProfileProgress.css | The looks of ProfileProgress.tsx. |
| ProfileProgress.tsx | Level, XP, prestige and Case Watch. |
| ProfileSocials.tsx | Linked accounts on a profile. |
| ProfileStats.css | The looks of ProfileStats.tsx. |
| ProfileStats.tsx | Rating over time and playstyle on a profile. |
| ProfileTeamLine.css | The looks of ProfileTeamLine.tsx. |
| ProfileTeamLine.tsx | The team line on a profile. |
| QueueCards.css | The looks of QueueCards.tsx. |
| QueueCards.tsx | One card for each queue, with your rank, and the searching banner. |
| QuickOpenInsta.css | The looks of QuickOpenInsta.tsx. |
| QuickOpenInsta.tsx | Quick open: sell the junk at once. |
| QuickOpenLive.css | The looks of QuickOpenLive.tsx. |
| QuickOpenLive.tsx | Quick open: while it runs. |
| QuickOpenPanel.css | The looks of QuickOpenPanel.tsx. |
| QuickOpenPanel.tsx | Quick open: the row. |
| QuickOpenResults.css | The looks of QuickOpenResults.tsx. |
| QuickOpenResults.tsx | Quick open: what came out. |
| QuickSellDialog.css | The looks of QuickSellDialog.tsx. |
| QuickSellDialog.tsx | Quick sell: sells an item to the shop at once, with the price shown first. |
| RankProgressBar.css | The looks of RankProgressBar.tsx. |
| RankProgressBar.tsx | The next rank bar. |
| ReferralPanel.css | The looks of ReferralPanel.tsx. |
| ReferralPanel.tsx | "Invite a friend". |
| ReportPanel.tsx | Reporting a player. |
| ResultRow.css | The looks of ResultRow.tsx. |
| ResultRow.tsx | One item something gave you. |
| RoleChip.css | The looks of RoleChip.tsx. |
| RoleChip.tsx | A player's usual role as a small tag. |
| SeasonSelect.css | The looks of SeasonSelect.tsx. |
| SeasonSelect.tsx | The season picker. |
| Select.css | The looks of Select.tsx. |
| Select.tsx | Our own drop-down list. |
| SettingSwitch.css | The looks of SettingSwitch.tsx. |
| SettingSwitch.tsx | An on or off row. |
| Sidebar.css | The looks of Sidebar.tsx. |
| Sidebar.tsx | The menu on the left. |
| SkillRatings.css | The looks of SkillRatings.tsx. |
| SkillRatings.tsx | Skills out of 100. |
| SmoothPlayersTip.tsx | A tip, once on a PC, for a player whose connection loses packets: turn on "My connection is bad". |
| SortControl.css | The looks of SortControl.tsx. |
| SortControl.tsx | "Sort by" with its direction. |
| StaleLauncherBanner.css | The looks of StaleLauncherBanner.tsx. |
| StaleLauncherBanner.tsx | Says the launcher is older than its pages. |
| StatsCharts.css | The looks of StatsCharts.tsx. |
| StatsCharts.tsx | The charts on Stats. |
| StatsModeSwitch.css | The looks of StatsModeSwitch.tsx. |
| StatsModeSwitch.tsx | The 5v5 and Wingman switch. |
| StatsMore.css | The looks of StatsMore.tsx. |
| StatsMore.tsx | The rest of Stats: buys, clutches, spots, weapons, people, habits, records. |
| stickerKinds.ts | What kind of sticker it is. |
| StickerStudio.css | The looks of StickerStudio.tsx. |
| StickerStudio.tsx | The studio: stickers, charms, moving, prices, Make craft. |
| StorageUnitPopover.css | The looks of StorageUnitPopover.tsx. |
| StorageUnitPopover.tsx | What is in a storage unit. |
| studioHistory.ts | Undo, redo and craft sums. |
| StudioPicker.tsx | Picking a sticker. |
| StudioStrip.tsx | The sticker places under the gun. |
| SundayCoaching.css | The looks of SundayCoaching.tsx. |
| SundayCoaching.tsx | The Sunday coaching session. |
| TeamAvailabilityGrid.tsx | The week you paint. |
| TeamAvailabilityTab.tsx | The Availability tab. |
| TeamChallenges.tsx | Old League challenges. No screen uses it since 24 December. |
| TeamDirectory.css | The looks of TeamDirectory.tsx. |
| TeamDirectory.tsx | Finding a team and asking to join. |
| TeamFormPips.css | The looks of TeamFormPips.tsx. |
| TeamFormPips.tsx | Recent form as squares. |
| TeamHeatmap.tsx | When a team plays. |
| TeamInviteBox.css | The looks of TeamInviteBox.tsx. |
| TeamInviteBox.tsx | Inviting a player to the team. |
| TeamLogo.css | The looks of TeamLogo.tsx. |
| TeamLogo.tsx | A team's logo. |
| TeamMatchDetail.css | The looks of TeamMatchDetail.tsx. |
| TeamMatchDetail.tsx | One team match. |
| TeamMatchList.css | The looks of TeamMatchList.tsx. |
| TeamMatchList.tsx | The Matches tab. |
| TeamRadar.css | The looks of TeamRadar.tsx. |
| TeamRadar.tsx | A team's win rate by map. |
| TeamRewardsTable.css | The looks of TeamRewardsTable.tsx. |
| TeamRewardsTable.tsx | League and Major prizes. |
| TeamRoster.css | The looks of TeamRoster.tsx. |
| TeamRoster.tsx | The list of a team's players, with what the captain may change. |
| TeamScheduled.css | The looks of TeamScheduled.tsx. |
| TeamScheduled.tsx | Old League matches at a set time. No screen uses it since 24 December. |
| TeamSeasonBanner.css | The looks of TeamSeasonBanner.tsx. |
| TeamSeasonBanner.tsx | The team season line. |
| TeamStatsTab.css | The looks of TeamStatsTab.tsx. |
| TeamStatsTab.tsx | The Stats tab of a team page: standing, form, the map radar, the players' numbers and the activity heatmap, all for one season at a time. |
| TooManyItemsDialog.css | The looks of TooManyItemsDialog.tsx. |
| TooManyItemsDialog.tsx | Too many items to play, and selling down. |
| TradeUpPanel.css | The looks of TradeUpPanel.tsx. |
| TradeUpPanel.tsx | Trade-up contracts. |
| TradeUpResultDialog.css | The looks of TradeUpResultDialog.tsx. |
| TradeUpResultDialog.tsx | What a contract gave. |
| UnlockReel.css | The looks of UnlockReel.tsx. |
| UnlockReel.tsx | The spinning reel. |
| UpdateGate.css | The looks of UpdateGate.tsx. |
| UpdateGate.tsx | The update screen in front of sign-in. |
| WeekGrid.css | The looks of both week grids. |
| weekGrid.ts | The week's sums shared by both grids. |
| WhileYouWait.css | The looks of WhileYouWait.tsx. |
| WhileYouWait.tsx | Servers to join while searching. |
| WindowControls.css | The looks of WindowControls.tsx. |
| WindowControls.tsx | Minimise, make bigger, close. |
| YearRecap.css | The looks of YearRecap.tsx. |
| YearRecap.tsx | The year review: the run of screens before the picture. |
| YearTrialNote.css | The looks of YearTrialNote.tsx. |
| YearTrialNote.tsx | The "TRIAL" line staff see on a trial year card. |
| YourYear.css | The looks of YourYear.tsx. |
| YourYear.tsx | "Your 2026" on Home and its window. |

### ui/src/components/itemPreview

| File | What it does |
| --- | --- |
| buildItem.ts | Puts one item together: model, paint, stickers, StatTrak. |
| charmPatterns.ts | How a charm's pattern changes its colours. |
| charms.ts | Charms in the studio. |
| compositeShaders.ts | How a skin and sticker are painted, as the game does it. |
| gloves.ts | Painting gloves. |
| iconLights.ts | The lights of the game's own pictures. |
| InspectFacts.tsx | The facts under the 3D view. |
| loading.ts | Loads the files and names what can go wrong. |
| loadoutScene.ts | The gun in your hands. |
| OwnershipStrip.tsx | Who has held the item. |
| paintMaths.ts | The wear and colour sums behind that. |
| scene.ts | The 3D viewer itself. |
| stickerMaterials.ts | Stickers on the gun. |
| stickerPlacement.ts | Where a moved sticker sits. |
| studioHandle.ts | What the studio may ask the viewer. |
| useInspect.tsx | Opens the 3D view of anyone's item. |

### ui/src/components/skinDatabase

| File | What it does |
| --- | --- |
| ChoiceList.tsx | A long list with a search box. |
| SkinDetail.tsx | Everything known about one skin, and the places in the launcher it can take you. |
| SkinFilterBar.tsx | The filters. |
| skinFilters.ts | What it can be filtered by. |
| SkinName.tsx | A skin's coloured name. |
| SkinPicture.tsx | A skin's picture. |
| SkinRows.tsx | Every row is this tall (--skindb-row in pages/SkinDatabase.css). |
| useGameRunning.ts | Lets go of the list while the game is open. |
| useSkinList.ts | Asks the host for the list a part at a time. |

### ui/src/i18n

| File | What it does |
| --- | --- |
| catalog.ts | Every word in ten languages. Made by a tool, never edited. |
| i18n.tsx | Picks the player's language and the right plural. |
| virtual.d.ts | Tells the type check about the per-language files the build makes. |

### ui/src/pages

| File | What it does |
| --- | --- |
| Auctions.css | The looks of Auctions.tsx. |
| Auctions.tsx | The auction house. |
| Clips.css | The looks of Clips.tsx. |
| Clips.tsx | The Clips page. |
| Demos.css | The looks of Demos.tsx. |
| Demos.tsx | The Demos page. |
| Diagnostics.css | The looks of Diagnostics.tsx. |
| Diagnostics.tsx | Diagnostics: build, connection and start-up times. |
| Friends.css | The looks of Friends.tsx. |
| Friends.tsx | The Friends page: who is online, adding and removing friends, and requests. |
| Home.css | The looks of Home.tsx. |
| Home.tsx | The Home page: drops, maps, playstyle, rating, season, missions, form. |
| Inventory.css | The looks of Inventory.tsx. |
| Inventory.tsx | The inventory and all its tools. |
| inventoryImages.ts | Pictures for the items in view. |
| itemFilters.ts | Search and sort rules for other lists of items. |
| itemSearchNav.ts | Opens the auctions or inventory already searching. |
| Leaderboard.css | The looks of Leaderboard.tsx. |
| Leaderboard.tsx | The team leaderboard. |
| Loadout.css | The looks of Loadout.tsx. |
| Loadout.tsx | The Loadout page. |
| loadoutSlots.ts | The slots. A copy of loadout_slots.hpp. |
| Major.css | The looks of Major.tsx. |
| Major.tsx | The Major page. |
| Missions.css | The looks of Missions.tsx. |
| Missions.tsx | The Missions page: the weekly missions, how far you are and claiming what you earned. |
| Montage.css | The looks of Montage.tsx. |
| Montage.tsx | The Montage Maker. |
| Placeholder.tsx | A plain "not open yet" page. |
| Play.css | The looks of Play.tsx. |
| Play.tsx | The Play page: queues, party, tabs, recent matches. |
| PlayerInventory.css | The looks of PlayerInventory.tsx. |
| PlayerInventory.tsx | Another player's inventory. |
| Players.css | The looks of Players.tsx. |
| Players.tsx | Players looking for a team. |
| Profile.css | The looks of Profile.tsx. |
| Profile.tsx | A player's profile, your own too. |
| profileNav.tsx | Opens a profile from anywhere. |
| Rankings.css | The looks of Rankings.tsx. |
| Rankings.tsx | The rankings. |
| Rewards.css | The looks of Rewards.tsx. |
| Rewards.tsx | What each rank is paid at a season's end. |
| SeasonPass.css | The looks of SeasonPass.tsx. |
| SeasonPass.tsx | The Season Pass. |
| ServerList.css | The looks of ServerList.tsx. |
| ServerList.tsx | The Servers tab. |
| Settings.css | The looks of Settings.tsx. |
| Settings.tsx | The Settings page. |
| Shop.css | The looks of Shop.tsx. |
| Shop.tsx | The shop: season timer, cards, buying, Name Change. |
| SignIn.css | The looks of SignIn.tsx. |
| SignIn.tsx | Signing in and signing up. |
| SkinDatabase.css | The looks of SkinDatabase.tsx. |
| SkinDatabase.tsx | The Skin Database page. |
| Socials.css | The looks of Socials.tsx. |
| Socials.tsx | The Socials page. |
| Stats.css | The looks of Stats.tsx. |
| Stats.tsx | The Stats page. Its body is also used on profiles. |
| StickerStudioPage.css | The looks of StickerStudioPage.tsx. |
| StickerStudioPage.tsx | The Sticker Studio page: pick a gun. |
| Team.css | The looks of Team.tsx. |
| Team.tsx | The Team page, yours or another's. |
| teamNav.tsx | Opens a team from anywhere. |
| TradeCenter.css | The looks of TradeCenter.tsx. |
| TradeCenter.tsx | Offers in, sent and past, settings and Looking for. |
| TradeCompose.css | The looks of TradeCompose.tsx. |
| TradeCompose.tsx | Making an offer. |
| tradeNav.tsx | Opens an offer from anywhere. |
| Trades.tsx | The Trades page's frame. |
| Veto.css | The looks of Veto.tsx. |
| Veto.tsx | The map ban. |
| Warmup.css | The looks of Warmup.tsx. |
| Warmup.tsx | The Warm-up page. |
| WeeklyCup.css | The looks of WeeklyCup.tsx. |
| WeeklyCup.tsx | The Weekly Cup and the 2v2 cup. |

### ui/src/styles

| File | What it does |
| --- | --- |
| allStyles.ts | Loads every style file in one fixed order. A new style file needs a line here. |
| effects.css | The player pages' motion. Not for admin pages. |
| fonts.css | The launcher's two type families, R2). |
| global.css | The base look: page, buttons, dialogs. |
| motion.css | The shared small movements. |
| tokens.css | Our colours, sizes and spacing. The only file with raw values. |
