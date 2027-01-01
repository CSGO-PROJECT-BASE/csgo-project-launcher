// ---------------------------------------------------------------------------
// The player's controls (the pause menu buttons, or the console: wu_next,
// wu_restart, wu_quit, wu_again, wu_rethrow, wu_clear).

::WU_Kick <- function() { if ( ::WU.booted ) ::WU.Revive(); }

::WU_Skip <- function()
{
	local c = ::WU;
	if ( !c.booted || c.task == null || ( c.state != "run" && c.state != "intro" ) ) return;
	c.EndTask( "skip" );
}

::WU_Restart <- function()
{
	local c = ::WU;
	if ( !c.booted || c.task == null || ( c.state != "run" && c.state != "intro" ) ) return;
	c.BeginTask();
}

// The same route or hold again from its start.
::WU_Again <- function()
{
	local c = ::WU;
	if ( !c.booted || c.state != "run" ) return;
	// Utility Hub: back onto the spot of the lineup on show (free roam,
	// 3 Dec 2026).
	if ( c.task.type == "nadr" )
	{
		if ( "nd" in c.extra && c.extra.lineup != null )
		{
			c.PutHuman( c.extra.nd.ground, c.extra.lineup.yaw, 0 );
			c.extra.nd.snapped = true;
		}
		return;
	}
	if ( c.arena == null || c.arena.phase == "wait" ) return;
	c.StartArena( Time() );
}

// The kill feed shows a headshot by you (sent by the HUD script).
::WU_Hs <- function() { local c = ::WU; if ( c.booted && c.state == "run" ) c.hs++; }

::WU_Rethrow <- function() { ::WU.Sv( "sv_rethrow_last_grenade" ); }

::WU_Clear <- function()
{
	foreach ( cls in [ "smokegrenade_projectile", "molotov_projectile", "incgrenade_projectile", "hegrenade_projectile", "flashbang_projectile", "decoy_projectile", "inferno" ] )
	{
		local e = null;
		local list = [];
		while ( ( e = Entities.FindByClassname( e, cls ) ) != null ) list.append( e );
		foreach ( x in list ) x.Destroy();
	}
	// Forget grenades the script was following, or a smoke cloud would be put
	// where a cleared smoke was going to land.
	::WU.smokes = [];
	::WU.pend = [];
	::WU.CamStop();
}

::WU_Quit <- function()
{
	local c = ::WU;
	if ( !c.booted || c.state == "off" || c.state == "done" ) return;
	if ( c.state == "run" && c.task != null )
	{
		local secs = ( ( Time() - c.taskStart ) * 10 ).tointeger();
		local target = c.task.goal == "time" ? c.task.secs : c.task.kills;
		c.Log( "task|" + c.index + "|" + c.task.type + "|" + c.task.map + "|quit|" + c.kills + "|" + c.deaths + "|" + secs + "|" + target + "|" + c.task.goal + "|0|0|" + c.hs + "|" + c.arenasDone );
	}
	c.Finish( false );
	c.Close();
}

}
