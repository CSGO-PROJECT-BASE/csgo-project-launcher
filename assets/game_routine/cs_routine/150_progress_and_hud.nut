// ---------------------------------------------------------------------------
// Progress, the HUD and the end of a drill.

// The word after the count, without the "s" for exactly one (4 Dec 2026:
// "1 lineups").
::WU.Word <- function()
{
	local w = WordMany();
	return kills == 1 ? w.slice( 0, w.len() - 1 ) : w;
}

::WU.WordMany <- function()
{
	local t = task.type;
	if ( t == "bhop" ) return ExactMoves( map ) ? " spots" : " runs";
	if ( t == "mymove" ) return " runs";
	if ( t == "nadr" ) return " lineups";
	if ( t == "trade" ) return " trades";
	if ( t == "pop" || t == "aimbotz" || t == "recoil" || t == "awpflick" ) return " hits";
	if ( t == "defender" || t == "clutch" || t == "stoppush" ) return " kills";
	return " kills";
}

// The lines on the screen: which drill, how many hits, how long still.
::WU.Progress <- function( now )
{
	local elapsed = now - taskStart;
	local tail = ( arena != null && arena.phase != "wait" ) ? "   " + arena.label : "";
	if ( arena != null && arena.phase == "play" && "bomb" in arena )
	{
		local left = arena.limit - ( now - arena.at );
		tail = "   Bomb " + ( left > 0 ? left : 0 ).tointeger() + "s   " + arena.label;
	}
	if ( task.type == "mymove" )
		tail = ( "trail" in extra && extra.trail != null ) ? "   " + extra.trail.name : ( rec.on ? "   Recording" : "   Free roam" );
	if ( task.type == "nadr" && "lineup" in extra && extra.lineup != null )
		tail = "   " + ::WU_NADE_WORD[ extra.lineup.type ] + ": " + extra.lineup.name;
	else if ( task.type == "nadr" )
		tail = "   Stop on a blue square";
	if ( task.type == "ladder" )
		tail = "   streak " + ( ( "streak" in extra ) ? extra.streak : 0 ) + ", bots " + LevelName( level );
	local free = task.type == "nadr" && ( !( "nades" in extra ) || extra.nades.len() == 0 );
	if ( task.goal == "time" || free )
	{
		local left = task.secs - elapsed;
		local pct = task.secs > 0 ? ( elapsed * 100.0 / task.secs ).tointeger() : 100;
		local line = Clock( left ) + " left";
		if ( !free ) line = kills + Word() + "   " + line;
		return [ line + tail, pct, elapsed >= task.secs ];
	}
	local pct = task.kills > 0 ? ( kills * 100 / task.kills ) : 100;
	return [ kills + " / " + task.kills + WordMany() + "   " + Clock( elapsed ) + tail, pct, kills >= task.kills ];
}

::WU.Hud <- function( title, line, pct, mode )
{
	if ( pct < 0 ) pct = 0;
	if ( pct > 100 ) pct = 100;
	local total = data != null ? data.tasks.len() : 0;
	// Never past the last drill: the finished panel said "DRILL 2 OF 1"
	// (23 Dec 2026, video test).
	local shown = ( index + 1 > total ) ? total : index + 1;
	if ( plain && Time() - plainAt >= 1.0 )
	{
		plainAt = Time();
		ScriptPrintMessageCenterAll( "Drill " + shown + " of " + total + ": " + title + "\n" + line );
	}
	line = line.len() > 90 ? line.slice( 0, 90 ) : line;
	Cl( "setinfo cs_routine_hud \"h|" + tick + "|" + shown + "|" + total + "|" + title + "|" + line + "|" + pct + "|" + mode + "\"" );
}

// Ends a drill and notes the result.
::WU.EndTask <- function( status )
{
	KillBomb();
	ClearAllProps();
	DemoStop();
	local secs = ( ( Time() - taskStart ) * 10 ).tointeger();
	if ( state != "run" ) secs = 0;
	local target = task.goal == "time" ? task.secs : task.kills;
	local avg = ttkCount > 0 ? ( ttkSum * 1000 / ttkCount ).tointeger() : 0;
	local best = ( ttkBest * 1000 ).tointeger();
	Log( "task|" + index + "|" + task.type + "|" + task.map + "|" + status + "|" + kills + "|" + deaths + "|" + secs + "|" + target + "|" + task.goal + "|" + avg + "|" + best + "|" + hs + "|" + arenasDone );
	if ( status == "done" )
		ScriptPrintMessageChatAll( " \x0B[CS:GO Project]\x01 Drill done: " + kills + Word() + " in " + Clock( secs / 10 ) + "." );
	Shoot( false );
	Freeze( false );
	if ( task.type == "bhop" ) Sv( "bot_crouch 0; bot_dont_shoot 0" );
	if ( "BB" in getroottable() )
	{
		::BB.ReleaseAll();
		::BB.Wild( false );
	}
	arena = null;
	index++;
	if ( index >= data.tasks.len() )
	{
		Finish( true );
		return;
	}
	Cl( "setinfo cs_routine_go \"r" + token + "_" + index + "\"" );
	if ( data.tasks[ index ].map != map )
		GoToMap( data.tasks[ index ].map );
	else
		SetState( "between" );
}

// Ends the whole routine and shows how it went.
::WU.Finish <- function( whole )
{
	Log( "end|" + ( whole ? "done" : "quit" ) + "|" + index );
	Cl( "setinfo cs_routine_go \"\"; wu_mapoff" );
	if ( "BB" in getroottable() )
	{
		::BB.ReleaseAll();
		::BB.Wild( false );
	}
	// Going back to the menu: the bots stand still until you leave the map
	// and go then, so the chat is not filled with "Player BOT ... left the
	// game" under "Routine complete" (23 Dec 2026, video test).
	if ( whole && data != null && data.finish == "menu" )
		Sv( "bot_crouch 0; bot_freeze 0; bot_stop 1; bot_dont_shoot 1; mp_damage_headshot_only 0; sv_autobunnyhopping 0; sv_showimpacts 0; sv_grenade_trajectory 0" );
	else
		Sv( "bot_crouch 0; bot_stop 0; bot_freeze 0; bot_dont_shoot 0; mp_damage_headshot_only 0; sv_autobunnyhopping 0; sv_showimpacts 0; sv_grenade_trajectory 0; bot_quota 0" );
	if ( whole )
	{
		// No centre message here: the game shows it under a red "Alert"
		// heading, which looked like something had gone wrong. The panel
		// already says "Routine complete" (23 Dec 2026).
		ScriptPrintMessageChatAll( " \x0B[CS:GO Project]\x01 Routine complete. Your results are on the launcher's Warm-up page." );
	}
	SetState( "done" );
}

::WU.Close <- function()
{
	// R back to plain reload, and blood back on (3 Dec 2026).
	Cl( "bind r +reload; r_drawparticles 1; wu_names_on; cl_disable_ragdolls 0" );
	Cl( "setinfo cs_routine_hud \"\"" );
	Cl( "con_logfile \"\"" );
	state = "off";
	if ( data != null && data.finish == "menu" )
	{
		Sv( "bot_stop 0; bot_dont_shoot 0; bot_quota 0" );
		Cl( "sv_cheats 0; disconnect" );
	}
}

// The heartbeat: runs everything above, many times a second.
::WU.Step <- function()
{
	tick++;
	local now = Time();

	if ( state == "change" )
	{
		// Five seconds (was two) so the launcher has time to see the change
		// line and restart the game first if memory is low.
		if ( now - stateAt > 5.0 )
		{
			state = "off";
			Sv( "changelevel " + data.tasks[ index ].map );
		}
		return;
	}
	if ( state == "done" )
	{
		if ( now - hudAt >= 0.5 ) { hudAt = now; Hud( "Routine complete", "Results are on the Warm-up page", 100, "done" ); }
		if ( now - stateAt > 8.0 ) Close();
		return;
	}

	local h = FindHuman();
	if ( h != null && humanSince < 0 ) humanSince = now;

	// A routine never sits in the game's own warm-up period.
	if ( h != null && h.GetTeam() >= 2 && now - warmAt > 1.0 && ScriptIsWarmupPeriod() )
	{
		warmAt = now;
		Sv( "mp_do_warmup_period 0; mp_warmuptime 0; mp_warmup_end" );
	}

	if ( state == "wait" )
	{
		if ( now - hudAt >= 0.5 ) { hudAt = now; Hud( "Warm-up routine", "Getting ready", 0, "load" ); }
		if ( h == null ) return;
		if ( h.GetTeam() < 2 )
		{
			// Join the side the drill wants (was always CT): the drill then
			// moved you to T and the kill feed showed you killing yourself
			// at the start of every T drill (23 Dec 2026, video test).
			local js = ( index < data.tasks.len() && data.tasks[ index ].side == "t" ) ? 2 : 3;
			if ( now - joinAt > 1.0 ) { joinAt = now; Sv( "mp_humanteam " + ( js == 2 ? "t" : "ct" ) ); Cl( "jointeam " + js + " 1" ); }
			if ( now - stateAt < 15.0 ) return;
		}
		if ( !baseDone )
		{
			baseDone = true;
			BaseSettings();
			// The round that starts with the map still has the game mode's
			// own freeze time (the casual settings run again on every map
			// load, after our settings), so you were stuck in place and
			// could not crouch at the first spot of a drill. Setting the
			// freeze time to 0 does not end a freeze that has already
			// started, so the round is restarted once with 0 (3 Dec 2026).
			Sv( "mp_freezetime 0; mp_restartgame 1" );
		}
		SetState( "settle" );
		return;
	}
	if ( state == "settle" )
	{
		if ( now - hudAt >= 0.5 ) { hudAt = now; Hud( "Warm-up routine", "Getting ready", 0, "load" ); }
		// Waits 3 seconds (was 1.5) so the round restart above has happened
		// before the drill puts you anywhere.
		if ( now - stateAt > 3.0 && ( !ScriptIsWarmupPeriod() || now - stateAt > 8.0 ) && h != null && ( h.GetHealth() > 0 || now - stateAt > 10.0 ) )
			BeginTask();
		return;
	}
	if ( state == "between" )
	{
		if ( now - hudAt >= 0.5 ) { hudAt = now; Hud( "Next drill", TypeName( Fix( data.tasks[ index ] ).type ), 0, "load" ); }
		if ( now - stateAt > 2.5 ) BeginTask();
		return;
	}

	if ( gaveAt > 0 && now >= gaveAt ) GiveNow();

	if ( state == "intro" )
	{
		if ( now - hudAt >= 0.5 ) { hudAt = now; Hud( TypeName( task.type ) + " - " + Pretty( task.map ), "Get ready: " + GoalText(), 0, "intro" ); }
		// New bots join in these 3 seconds and can come in on top of each
		// other at the spawn; that was the short burst of "too many stacking
		// levels" at the start of a drill (4 Dec 2026, play test, Crossfire
		// on Mirage). The same check as in the drill itself.
		if ( task.type != "bhop" && task.type != "nadr" && task.type != "mymove" && now - unstackAt > 1.0 ) { unstackAt = now; Unstack( h ); }
		// Prefires works out its made routes now, a step a frame (23 Dec 2026),
		// and waits up to 5 seconds more for them. The time is checked first, so
		// a step the game stops can never keep you on this card.
		local warm = task.type != "prefire" || "linesWarm" in extra;
		if ( now - stateAt > 3.0 && ( warm || now - stateAt > 8.0 ) )
		{
			taskStart = now;
			alive = {};
			kills = 0; deaths = 0; hs = 0;
			arena = null;
			SetState( "run" );
			return;
		}
		if ( !warm ) WarmLines();
		return;
	}

	if ( state == "run" )
	{
		local t = task.type;
		// No bots in Utility Hub, and in Movement only the one boost bot
		// while the spot is a team boost (3 Dec 2026, tester: bots were
		// standing about in both). Checked every 3 seconds; any extra
		// bots are kicked.
		// My movements (22 Dec 2026): any drill can record; a movement kept
		// is saved through the console log.
		RecStep( h, now );
		if ( ( t == "nadr" || t == "bhop" || t == "mymove" ) && now - botsAt > 3.0 )
		{
			local want = 0;
			if ( t == "bhop" && arena != null && "mv" in arena && arena.mv != null && arena.mv.def.k == "team" ) want = 1;
			if ( t == "nadr" && demo != null ) want = 1;
			local have = 0;
			foreach ( b in Bots() ) if ( b.GetTeam() >= 2 ) have++;
			if ( have > want || ( want > 0 && have < want ) )
			{
				botsAt = now;
				Log( "bots|" + have + " in " + t + ", want " + want );
				if ( have > want ) Sv( "bot_kick; bot_quota " + want );
				else Sv( "bot_quota " + want );
			}
		}
		// Not in Movement, where you stand on the boost bot's head on purpose,
		// nor in Utility Hub, where the WATCH bot stands on your spot.
		if ( t != "bhop" && t != "nadr" && t != "mymove" && now - unstackAt > 1.0 ) { unstackAt = now; Unstack( h ); }
		if ( t == "mymove" && ( !( "trail" in extra ) || extra.trail == null ) ) StepFreeMine( now );
		else if ( t == "walkdm" ) StepWalk( now );
		else if ( t == "dm" || t == "ladder" ) StepDm( now );
		else if ( t == "nadr" )
		{
			if ( h != null && h.GetHealth() <= 0 ) humanAlive = false;
			else if ( !humanAlive ) { humanAlive = true; Refill(); }
			if ( humanAlive && "nades" in extra && extra.nades.len() > 0 ) StepNadr( h, now );
		}
		else StepArena( now );
		if ( state != "run" ) return;
		local p = Progress( now );
		if ( now - hudAt >= 0.5 ) { hudAt = now; Hud( TypeName( t ) + " - " + Pretty( task.map ), p[ 0 ], p[ 1 ], "run" ); }
		if ( p[ 2 ] ) EndTask( "done" );
	}
}

