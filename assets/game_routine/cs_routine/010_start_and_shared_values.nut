// CS:GO Project: warm-up routines and training modes (29 and 30 Nov 2026).
//
// A routine is a list of drills the player put together on the launcher's
// Warm-up page. The launcher writes the list to cs_routine_data.nut next to
// this file, the map data (cs_map_<map>.nut: routes, holds, spots) and a start
// config, and loads a local game. The HUD script (cs_watermark.js) runs this
// file once a map is loaded, calls WU_Boot, and calls WU_Kick once a second
// (which starts the think chain again whenever the game has cleared it).
//
// The modes, in the way Refrag's work:
//   Path modes, walked along the solid blue line on the floor:
//     prefire   bots on the common spots along the route, the same each time
//     angles    Entry Frag: random close angles, some bots crouched, so they cannot be learned
//     xfire     Crossfire: pairs of bots holding the same bit of the route from two angles
//     rapid     checkpoints along the route, each with holders and swingers
//     retake    Challenger: from CT spawn into a site held by bots, against the clock
//     clutch    one against several bots that move and play for real
//   Hold modes, from a spot pros held at the Major:
//     quickfire bots peek you from the common angles, one after another
//     blitz     faster, more aggressive Quickfire
//     awpflick  bots appear across the angles for a moment each, AWP in hand
//     awphold   bots swing across your angle
//     quickscope bots peek, stop for a moment and go back
//     repeek    you peek a bot holding an angle
//     transfer  Spray Transfer: three bots at once, two from one spot, one from another
//     duels     one against one peeks
//     defender  waves of bots take the site you hold
//     stoppush  1v3: hold them off with your utility
//     trade     a team mate goes down, you trade him
//     pop       targets in a grid, timed
//     aimbotz   still bots all around you
//     recoil    a still target at a distance, bullet marks shown
//   Free modes:
//     dm        bot deathmatch
//     walkdm    Walking Deathmatch: bots come up around you where people play
//     nadr      grenade practice: ready-made lineups from the Paris Major (where
//               to stand, how to throw, and where to aim once on the spot),
//               endless grenades, the flight line, throw again, clear
//     bhop      run the line as fast as you can
//
// Bots are set by one level, from harmless (never shoots) to pro: how long a
// bot needs to see you before it may shoot, and how well it aims.
//
// What goes where:
//   - results go to the console log (lines that start WU|), which the start
//     config turns on with con_logfile; the launcher reads them. Since 25 Dec
//     2026 the log is off while you play and our lines are written in one go
//     (015_quiet_log.nut);
//   - the HUD panel reads cs_routine_hud, set twice a second;
//   - cs_routine_go holds "r<token>_<drill number>" so the next map knows where
//     to carry on.
//
// This game build cannot listen for game events from a script: kills are seen
// by watching the bots' health, and the HUD script reports headshots from the
// kill feed (WU_Hs).

if ( !( "WU_V2" in getroottable() ) )
{
::WU_V2 <- true;
::WU_MAPS <- {};
::WU_NADES <- {};
::WU_WALK <- {};
::WU_CLIP <- {};
::WU_CLIP_GRID <- {};

::WU <- {
	booted = false, token = 0, index = 0, data = null, task = null, map = "", M = null, world = null,
	human = null, state = "idle", stateAt = 0.0, tick = 0, hudAt = -10.0, joinAt = -10.0, warmAt = -10.0,
	chain = 0, lastThink = -100.0, humanSince = -1.0, kicks = 0, plain = false, plainAt = -10.0,
	// The drill being played
	taskStart = 0.0, kills = 0, deaths = 0, hs = 0, ttkSum = 0.0, ttkCount = 0, ttkBest = 0.0, arenasDone = 0,
	alive = {}, humanAlive = true, gaveAt = -1.0, team = 3, botTeam = 2, wantBots = 0, botsAt = 0.0,
	shootOn = -1, freezeOn = -1, level = 2, reaction = 0.6,
	// The arena (one go at one route piece or one hold)
	arena = null, arenaNo = 0, arenaDeaths = 0, arenaState = "", arenaAt = 0.0, roster = [], used = {},
	holdNo = -1, segNo = 0, lineAt = -10.0, extra = {}
};

::WU.Sv <- function( cmd ) { SendToConsole( cmd ); }
::WU.Cl <- function( cmd ) { SendToConsole( cmd ); }
::WU.Log <- function( text ) { printl( "WU|" + token + "|" + text ); }

