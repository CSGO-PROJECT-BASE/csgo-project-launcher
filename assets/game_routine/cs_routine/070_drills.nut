// ---------------------------------------------------------------------------
// The drills.

::WU.Fix <- function( t )
{
	local d = { weapon = "", goal = "kills", kills = 20, secs = 120, hs = false, bots = 6, diff = 2, side = "any",
		offset = false, noreload = false, variant = "" };
	foreach ( k, v in d ) if ( !( k in t ) ) t[ k ] <- v;
	// Older routines: spray control is the Recoil Trainer now, utility is NADR.
	if ( t.type == "utility" ) t.type = "nadr";
	if ( t.type == "spray" ) t.type = "recoil";
	return t;
}

::WU.Clamp <- function( v, lo, hi ) { return v < lo ? lo : ( v > hi ? hi : v ); }

::WU.HasHolds <- function( side )
{
	if ( M == null ) return false;
	foreach ( hd in M.holds ) if ( hd.side == side ) return true;
	return false;
}

// Starts the next drill of the routine.
::WU.BeginTask <- function()
{
	task = Fix( data.tasks[ index ] );
	Sv( "sv_cheats 1" );
	kills = 0; deaths = 0; hs = 0; ttkSum = 0.0; ttkCount = 0; ttkBest = 0.0; arenasDone = 0;
	alive = {}; humanAlive = true; arena = null; arenaNo = 0; segNo = 0; extra = {}; parked = {}; lineCache = {}; lineWork = {};
	holdNo = M != null && M.holds.len() > 0 ? RandomInt( 0, M.holds.len() - 1 ) : 0;
	shootOn = -1; freezeOn = -1;
	Cl( "setinfo cs_routine_go \"r" + token + "_" + index + "\"" );
	// R reloads and, in Utility Hub, starts WATCH; bound again at every drill
	// in case the HUD script put R back while a map was loading (3 Dec 2026).
	Cl( "bind r +wu_r" );
	Log( "begin|" + index + "|" + task.type + "|" + task.map );

	local t = task.type;
	local side = task.side;
	if ( t == "retake" ) side = "ct";
	else if ( t == "defender" || t == "stoppush" ) side = side == "t" && HasHolds( "t" ) ? "t" : "ct";
	else if ( side == "any" )
	{
		if ( t in ::WU_PATH ) side = "t";
		else if ( t in ::WU_HOLD ) side = HasHolds( "ct" ) ? "ct" : "t";
		else side = "ct";
	}
	extra.side <- side;
	// The AWP modes (AWP Hold, AWP Flick, Jiggle Trainer) only use spots the
	// pros held with an AWP at the Major; on a map the Major did not play,
	// the spots with long angles (enemies 800 units or more away on average).
	// Before, they used spots held with any gun, so you could be put in
	// places nobody would hold with an AWP (3 Dec 2026).
	extra.holdList <- M != null ? M.holds : [];
	if ( M != null && ( t == "awphold" || t == "awpflick" || t == "quickscope" ) )
	{
		local awp = [];
		if ( "awpholds" in M ) foreach ( hd in M.awpholds ) if ( hd.side == side ) awp.append( hd );
		if ( awp.len() == 0 )
			foreach ( hd in M.holds )
			{
				if ( hd.side != side || hd.enemies.len() == 0 ) continue;
				local far = 0.0;
				foreach ( e in hd.enemies ) far += Flat( V( hd.p ), V( e ) );
				if ( far / hd.enemies.len() >= 800.0 ) awp.append( hd );
			}
		// Too few AWP spots for your side (Dust 2 had none, Inferno two): the
		// long angles people really held in our own recordings are added
		// (20 Dec 2026).
		if ( awp.len() < 4 ) foreach ( hd in WalkHolds( side, true ) ) awp.append( hd );
		if ( awp.len() > 0 ) { extra.holdList = awp; holdNo = RandomInt( 0, awp.len() - 1 ); }
		Log( "awp spots|" + awp.len() );
	}
	// A map with holds made only from hiding spots (Dust 2 and the small
	// maps): the places people really held come first (20 Dec 2026).
	if ( M != null && M.spots.t.len() < 12 && !( t == "awphold" || t == "awpflick" || t == "quickscope" || t == "defender" || t == "stoppush" ) )
	{
		local own = WalkHolds( side, false );
		if ( own.len() >= 6 ) { extra.holdList = own; holdNo = RandomInt( 0, own.len() - 1 ); }
	}
	team = side == "t" ? 2 : 3;
	botTeam = team == 2 ? 3 : 2;

	SetLevel( task.diff );
	local targets = t == "pop" || t == "aimbotz" || t == "recoil";
	// No blood in the target drills, so it never covers the targets; the
	// marks already on the walls are wiped. Back on for every other drill
	// and when the routine ends (3 Dec 2026, owner's ask).
	// No blood in the target drills, so it never covers the cut-outs. This
	// game has no violence_hblood (4 Dec 2026, play test: "Unknown
	// command"), so particles are turned off for these drills instead, which
	// takes the blood spray away, and marks are wiped on every hit.
	// The bot's name is hidden there too: it showed in red beside every
	// cut-out you looked at (4 Dec 2026, play test). The launcher gives the two
	// words (names_when_aiming.hpp), so a player who has names off keeps them off.
	// The invisible bot's body no longer drops out of a popped cut-out
	// (5 Dec 2026, owner's clip): ragdolls are off in these drills.
	Cl( targets ? "r_drawparticles 0; r_cleardecals; wu_names_off; cl_disable_ragdolls 1" : "r_drawparticles 1; wu_names_on; cl_disable_ragdolls 0" );
	local dm = t == "dm" || t == "ladder" || t == "walkdm";
	local ai = t == "clutch" || t == "defender" || dm;
	if ( "BB" in getroottable() )
	{
		::BB.ReleaseAll();
		::BB.Wild( ai );
	}
	local hsOnly = task.hs || ( t == "pop" && task.variant == "headshot" );
	Sv( "mp_randomspawn " + ( dm ? "1; mp_randomspawn_los 1" : "0" ) + "; sv_grenade_trajectory 0; sv_autobunnyhopping 0; sv_enablebunnyhopping 0" );
	// Clearing and aim drills never run dry or reload (1 Dec 2026); modes
	// that copy a real fight (duels, clutches, deathmatch, holds against a
	// push, trades) and the Recoil Trainer keep normal magazines.
	local endless = task.noreload || ( t in ::WU_ENDLESS_AMMO );
	extra.endless <- endless || t == "nadr";
	Sv( "mp_damage_headshot_only " + ( hsOnly ? 1 : 0 ) + "; sv_infinite_ammo " + ( endless ? 1 : 2 ) + "; sv_showimpacts " + ( t == "recoil" ? "1; sv_showimpacts_time 4" : "0" ) );
	Sv( "bot_stop " + ( targets ? 1 : 0 ) + "; bot_ignore_players 0" );
	Sv( "ammo_grenade_limit_total 4; bot_allow_grenades 0" );
	if ( t == "nadr" )
		Sv( "sv_infinite_ammo 1; ammo_grenade_limit_total 6; sv_grenade_trajectory 1; sv_grenade_trajectory_time 10; sv_grenade_trajectory_thickness 0.5" );
	// Utility Hub is free roam (3 Dec 2026): auto bunnyhop on to get round
	// the map quickly.
	if ( t == "nadr" )
		Sv( "sv_autobunnyhopping 1; sv_enablebunnyhopping 1" );
	// Stop the Push: one of each grenade a go, given again each go. Endless
	// ammo of any kind would give endless grenades too (1 Dec 2026).
	if ( t == "stoppush" )
		Sv( "sv_infinite_ammo 0" );
	// Movement spots are the real jumps, so they use the normal match
	// settings; only a map without spots keeps the old bunnyhop line with
	// auto hopping on.
	// (4 Dec 2026: "without spots" means without worked-out spots, which
	// on Dust2, Anubis, Train and Cobblestone left the run line without
	// auto hopping.)
	if ( t == "bhop" && !ExactMoves( task.map ) )
		Sv( "sv_autobunnyhopping 1; sv_enablebunnyhopping 1" );
	else if ( t == "bhop" )
		Sv( "sv_autobunnyhopping 0; sv_enablebunnyhopping 0" );
	local w = task.weapon;
	BotGuns( w != "" && WeaponSlot( w ) == 2 ? "pistol" : "rifle" );
	Freeze( !ai );
	Shoot( false );

	local need = 0;
	if ( t == "prefire" || t == "angles" || t == "xfire" || t == "retake" ) need = Clamp( task.bots, 3, 10 );
	else if ( t == "rapid" ) need = 4;
	else if ( t == "clutch" ) need = Clamp( task.bots, 2, 5 );
	else if ( t == "quickfire" || t == "blitz" || t == "awpflick" || t == "awphold" || t == "quickscope" ) need = 3;
	else if ( t == "repeek" || t == "duels" || t == "recoil" ) need = 1;
	else if ( t == "transfer" || t == "stoppush" ) need = 3;
	else if ( t == "trade" ) need = 2;
	else if ( t == "defender" ) need = 1;
	else if ( t == "pop" ) need = 6;
	else if ( t == "aimbotz" ) need = 8;
	else if ( dm ) need = Clamp( task.bots, 1, 15 );
	// Movement: one bot to crouch for the team boosts, if the map has any.
	else if ( t == "bhop" && task.map in ::WU_MOVES )
		foreach ( mv in ::WU_MOVES[ task.map ] ) if ( mv.k == "team" && "exact" in mv ) need = 1;
	// the owner's own prefire routes use every spot he marked (22 Dec 2026).
	// Kept after the list above (23 Dec 2026): put between its first "if" and
	// the "else if"s, it took them over, and every other drill asked for no bots.
	// With their saved extra spots, the longer list counts (23 Dec 2026). Only
	// routes of the side you play this drill count (the side is fixed for the
	// whole drill, above), unless the map has none for it: then the drill
	// plays the other side's, so they all count.
	local mySide = team == 2 ? "t" : "ct";
	local foeSide = team == 2 ? "ct" : "t";
	if ( t == "prefire" && M != null && "prefire" in M )
	{
		local any = false;
		foreach ( r in M.prefire ) if ( r.side == mySide ) any = true;
		foreach ( r in M.prefire )
		{
			if ( any && r.side != mySide ) continue;
			local n = r.bots.len();
			local own = SavedLine( r, r.side == "t" ? "ct" : "t", "own:" + r.name );
			if ( own != null && own.len() > n ) n = own.len();
			if ( n > need ) need = Clamp( n, 3, 10 );
		}
	}
	// The soft limit can put out more bots than the setting (23 Dec 2026), so
	// the server keeps enough for the busiest made route of that side: its
	// "most", worked out with its saved spots before the update.
	if ( t == "prefire" && M != null && "lines" in M )
	{
		local any = false;
		foreach ( s in M.lines ) if ( "most" in s && s.side == foeSide ) any = true;
		foreach ( s in M.lines )
			if ( "most" in s && ( !any || s.side == foeSide ) && s.most > need ) need = Clamp( s.most, 3, 10 );
	}
	extra.need <- need;
	Sv( "mp_humanteam " + ( team == 2 ? "t" : "ct" ) + "; bot_join_team " + ( t == "trade" ? "any" : ( team == 2 ? "ct" : "t" ) ) );
	WantBots( need );
	Loadout();
	local h = FindHuman();
	if ( h != null && h.GetTeam() != team )
		Cl( "jointeam " + team + " 1" );

	local title = TypeName( t ) + " on " + Pretty( task.map );
	// No centre message: the game puts it under a red "Alert" heading. The
	// panel shows the drill, the map and the goal, and stands out for two
	// seconds when a new drill starts (cs_watermark.js, 23 Dec 2026).
	ScriptPrintMessageChatAll( " \x0B[CS:GO Project]\x01 Drill " + ( index + 1 ) + " of " + data.tasks.len() + ": " + title + " - " + GoalText() );
	if ( t == "nadr" )
	{
		extra.nades <- NadeList();
		extra.ni <- 0;
		extra.lineup <- null;
		if ( extra.nades.len() > 0 )
			ScriptPrintMessageChatAll( " \x0B[CS:GO Project]\x01 " + extra.nades.len() + " pro lineups on this map, each a blue square. Move round freely (auto bunnyhop is on) and stop on any square to see that lineup. Green squares are ones you have done. Press R (or Esc then WATCH) and a bot throws it for you to watch. In the console: wu_spot puts you on it and aims for you, wu_show throws it for you, wu_nadecam turns the grenade camera off and on." );
		ScriptPrintMessageChatAll( " \x0B[CS:GO Project]\x01 Endless grenades. In the console: wu_rethrow throws your last one again, wu_clear clears smokes and fires." );
	}
	// My movements (22 Dec 2026): the movement picked on the launcher, or
	// free roam to make new ones.
	if ( t == "mymove" )
	{
		Sv( "sv_autobunnyhopping 0; sv_enablebunnyhopping 0" );
		extra.trail <- null;
		local x = ( "move" in task && task.move != "" ) ? MineFind( task.map, task.move ) : null;
		if ( x != null ) PlayTrail( x );
		else
		{
			extra.freeTold <- Time();
			Say( "Free roam on " + Pretty( task.map ) + ". Type !start to record a movement, !finish when you are done, then !name to keep it. !help for the rest." );
		}
	}
	SetState( "intro" );
}

::WU.GoalText <- function()
{
	if ( task.goal == "time" )
		return Clock( task.secs ) + " minutes";
	local word = " kills";
	// Spots only on maps that have worked-out jumps; the others get the run
	// line, counted in runs (4 Dec 2026: Anubis said "0 spots" on a run).
	if ( task.type == "bhop" ) word = ExactMoves( task.map ) ? " spots" : " runs";
	else if ( task.type == "mymove" ) word = " runs";
	else if ( task.type == "trade" ) word = " trades";
	else if ( task.type == "pop" ) word = " targets";
	return task.kills + word + ( task.hs ? ", headshots only" : "" );
}

