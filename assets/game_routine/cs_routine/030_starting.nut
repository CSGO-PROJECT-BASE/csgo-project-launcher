// ---------------------------------------------------------------------------
// Starting.

::WU_Boot <- function( token, index )
{
	if ( ::WU.booted ) { ::WU.Kick(); return; }
	DoIncludeScript( "csgo_project/cs_routine_data", getroottable() );
	if ( !( "WU_DATA" in getroottable() ) || ::WU_DATA.token != token )
	{
		::WU.BootError( token, "the routine file does not match" );
		return;
	}
	::WU.Start( token, index );
}

// Starts a routine that the launcher wrote.
::WU.Start <- function( newToken, newIndex )
{
	token = newToken;
	data = ::WU_DATA;
	ResetClock();
	index = newIndex < 0 ? 0 : newIndex;
	booted = true;
	map = MapName();
	world = Entities.FindByClassname( null, "worldspawn" );
	// A recording never carries over to a new map (22 Dec 2026).
	RecReset();
	if ( !( map in ::WU_MAPS ) )
		DoIncludeScript( "csgo_project/cs_map_" + map, getroottable() );
	M = ( map in ::WU_MAPS ) ? ::WU_MAPS[ map ] : null;
	// To have the bots do more than the game's own, write a table called ::BB in
	// a script of your own and load it here. The drills hand their bots to it
	// when it is there (every "BB" in getroottable() check below).
	Log( "boot|" + index + "|" + map + "|v2" );
	if ( index == 0 )
		Log( "start|" + data.tasks.len() + "|" + data.name );
	if ( index >= data.tasks.len() )
		Finish( true );
	else if ( data.tasks[ index ].map != map )
		GoToMap( data.tasks[ index ].map );
	else
		SetState( "wait" );
	chain++;
	::WU_Think( chain );
}

::WU.SetState <- function( name ) { state = name; stateAt = Time(); }

::WU.ResetClock <- function()
{
	moveAt = -10.0; hudAt = -10.0; joinAt = -10.0; warmAt = -10.0; plainAt = -10.0; lineAt = -10.0;
	cvarAt = -10.0; lastThink = -100.0; stateAt = Time(); botsAt = 0.0; humanSince = -1.0; botListAt = -1.0;
}

::WU.Revive <- function()
{
	local now = Time();
	if ( now + 1.0 < lastThink ) ResetClock();
	if ( state == "off" || ( now - lastThink <= 0.5 && now >= lastThink ) )
		return false;
	chain++;
	Log( "restart|" + state );
	::WU_Think( chain );
	return true;
}

::WU.Kick <- function()
{
	local now = Time();
	if ( Revive() ) return;
	if ( humanSince > 0 && now - humanSince > 8.0 )
	{
		kicks++;
		if ( kicks >= 2 && !plain ) { plain = true; Log( "plain" ); }
	}
}

::WU_Think <- function( id )
{
	local c = ::WU;
	if ( !c.booted || c.state == "off" || id != c.chain ) return;
	if ( c.world == null || !c.world.IsValid() )
		c.world = Entities.FindByClassname( null, "worldspawn" );
	if ( c.world == null ) return;
	c.lastThink = Time();
	EntFireByHandle( c.world, "RunScriptCode", "::WU_Think(" + id + ")", 0.1, null, null );
	c.Tick();  // the quiet log's timer, see 015_quiet_log.nut
	// moveAt can be from the last map (the game clock starts again from
	// nought on a new map), which would keep the every-tick mover off.
	if ( c.lastThink - c.moveAt > 0.3 || c.moveAt > c.lastThink + 1.0 ) { c.moveChain++; ::WU_Move( c.moveChain ); }
	try { c.Step(); }
	catch ( e ) { c.Log( "error|" + e ); }
}

// Bots that walk are moved every game tick (1 Dec 2026). The main think runs
// ten times a second, and a bot pushed only that often was slowed by the floor
// between pushes, so it moved in jerks. This light chain only steers the bots
// that are walking and holds still the ones that should stand.
::WU.moveChain <- 0;
::WU.moveAt <- -10.0;

::WU_Move <- function( id )
{
	local c = ::WU;
	if ( !c.booted || c.state == "off" || id != c.moveChain || c.world == null || !c.world.IsValid() ) return;
	c.moveAt = Time();
	EntFireByHandle( c.world, "RunScriptCode", "::WU_Move(" + id + ")", 0.01, null, null );
	try
	{
		c.PlaceNades(); c.TrackSmokes(); c.MoveBots(); c.CamStep(); c.CountHits(); c.BombStep(); c.DemoStep(); c.PropStep();
		if ( "BB" in getroottable() ) ::BB.Tick();
	}
	catch ( e ) { c.Log( "error|move|" + e ); }
}

// Sets a bot's speed towards a point; the floor takes a little off each tick,
// so a little is added to make up for it.
::WU.Steer <- function( b, target, speed )
{
	local o = b.GetOrigin();
	local dx = target.x - o.x; local dy = target.y - o.y;
	local d = sqrt( dx * dx + dy * dy );
	local v = b.GetVelocity();
	if ( d < 6 ) { b.SetVelocity( Vector( 0, 0, v.z ) ); return; }
	local ft = FrameTime();
	local boost = ft > 0 && ft < 0.05 ? 1.0 / ( 1.0 - 5.2 * ft ) : 1.0;
	local s = speed * boost;
	if ( s * ft > d ) s = d / ( ft > 0 ? ft : 0.0156 );
	b.SetVelocity( Vector( dx / d * s, dy / d * s, v.z ) );
}

// Moves the bots along their paths.
::WU.MoveBots <- function()
{
	if ( state != "run" || arena == null || arena.phase != "play" ) return;
	foreach ( e in arena.roster )
	{
		local b = e.ent;
		if ( b == null || e.role == "ai" || !b.IsValid() || b.GetHealth() <= 0 ) continue;
		if ( "bb" in e && e.bb ) continue;
		local tgt = null;
		if ( e.state == "move" ) tgt = e.spot;
		else if ( e.state == "move2" ) tgt = e.far;
		else if ( e.state == "retreat" ) tgt = e.hide;
		else if ( e.state == "push" && !e.stopped ) tgt = e.path[ e.pi ];
		if ( tgt != null ) { Steer( b, tgt, e.speed ); continue; }
		if ( e.state == "up" || e.state == "wait" || e.state == "stage" || e.state == "push" )
		{
			local v = b.GetVelocity();
			if ( v.x != 0 || v.y != 0 ) b.SetVelocity( Vector( 0, 0, v.z ) );
		}
	}
}

::WU.GoToMap <- function( next )
{
	Cl( "setinfo cs_routine_go \"r" + token + "_" + index + "\"" );
	// 1 Dec 2026: the launcher watches for this line. When the game is low on
	// memory it closes the game and starts a fresh one on the next map, which
	// carries on from this drill, instead of letting the map change crash it.
	Log( "change|" + index + "|" + next );
	// No casual bots and no team change as the next map loads (23 Dec 2026,
	// see map_start_alias in the launcher's warmup_routines.cpp).
	local s = ( index < data.tasks.len() ) ? data.tasks[ index ].side : "any";
	local teams = s == "t" ? "mp_humanteam t; bot_join_team ct" : s == "ct" ? "mp_humanteam ct; bot_join_team t" : "mp_humanteam any; bot_join_team any";
	Cl( "alias wu_mapstart \"bot_quota 0; " + teams + "; exec cs_routine_settings; wu_mapoff\"" );
	Hud( "Loading " + Pretty( next ), "Next drill is on another map", 0, "load" );
	SetState( "change" );
}

