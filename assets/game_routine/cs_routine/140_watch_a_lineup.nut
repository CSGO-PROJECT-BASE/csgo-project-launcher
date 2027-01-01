// ---------------------------------------------------------------------------
// Watch it (3 Dec 2026, owner's ask): in Utility Hub, the WATCH button in the
// pause menu (or wu_watch in the console) has a bot throw the lineup you are
// on the way the pro did: where he starts, the run or walk, the jump, the
// exact aim and the moment he lets go. You watch from just behind the bot,
// looking exactly where it aims (a small white dot marks the aim point),
// then the grenade camera follows the grenade. It does not count.
::WU.demo <- null;

::WU_Watch <- function()
{
	local c = ::WU;
	if ( !c.booted || c.state != "run" || c.task == null || c.task.type != "nadr" || !( "lineup" in c.extra )
		|| c.extra.lineup == null || !( "nd" in c.extra ) )
	{
		ScriptPrintMessageCenterAll( "Watch works in Utility Hub, on a lineup" );
		return;
	}
	c.DemoStop();
	c.demo = { n = c.extra.lineup, phase = "bot", at = Time(), bot = null, cam = null, before = {}, from = null, to = null, dotAt = -10.0, wasCam = c.camOn };
	c.botsAt = 0.0;
	ScriptPrintMessageCenterAll( "Watch: a bot throws it the way the pro did" );
}

// R during a routine (3 Dec 2026): it reloads as always; in Utility Hub it
// also starts WATCH.
::WU_Key <- function()
{
	local c = ::WU;
	if ( !c.booted || c.state != "run" || c.task == null || c.task.type != "nadr" ) return;
	if ( c.demo != null ) return;
	::WU_Watch();
}

::WU.DemoStop <- function()
{
	local w = demo;
	if ( w == null ) return;
	demo = null;
	if ( w.cam != null && w.cam.IsValid() )
	{
		local h = FindHuman();
		EntFireByHandle( w.cam, "Disable", "", 0.0, h, h );
		EntFireByHandle( w.cam, "Kill", "", 0.1, null, null );
	}
	camOn = w.wasCam;
	Sv( "bot_stop 0; bot_crouch 0" );
}

// From just behind the bot, looking exactly the way it aims.
::WU.DemoCam <- function( w, now )
{
	if ( w.cam == null || !w.cam.IsValid() ) return;
	local n = w.n;
	local b = w.bot;
	local eye = b.GetOrigin() + Vector( 0, 0, n.how == "crouch" ? 46.0 : 64.0 );
	local yr = n.yaw / 57.29578;
	local flat = Vector( cos( yr ), sin( yr ), 0 );
	local want = eye - flat * 55.0 + Vector( 0, 0, 10.0 );
	local tr = TraceLine( eye, want, b );
	w.cam.SetOrigin( eye + ( want - eye ) * ( tr < 1.0 ? tr * 0.85 : 1.0 ) );
	w.cam.SetAngles( n.pitch, n.yaw, 0 );
	if ( "nd" in extra && now - w.dotAt > 0.1 )
	{
		w.dotAt = now;
		DebugDrawBox( extra.nd.aim, Vector( -2, -2, -2 ), Vector( 2, 2, 2 ), 255, 255, 255, 255, 0.15 );
	}
}

// One step of showing a lineup being thrown.
::WU.DemoStep <- function()
{
	local w = demo;
	if ( w == null ) return;
	local now = Time();
	if ( task == null || task.type != "nadr" || state != "run" || !( "nd" in extra ) ) { DemoStop(); return; }
	local n = w.n;
	local d = extra.nd;
	if ( w.phase == "bot" )
	{
		local b = null;
		foreach ( x in Bots() ) if ( x.GetTeam() >= 2 && x.GetHealth() > 0 ) { b = x; break; }
		if ( b == null )
		{
			if ( now - w.at > 6.0 ) { ScriptPrintMessageCenterAll( "No bot could join to show it, try again" ); DemoStop(); }
			return;
		}
		if ( "BB" in getroottable() ) ::BB.Release( b );
		w.bot = b;
		Sv( "bot_stop 1; bot_crouch " + ( n.how == "crouch" ? 1 : 0 ) );
		w.from = d.ground;
		w.to = d.release != null ? d.release : d.ground;
		Put( b, w.from, n.yaw );
		local e = null;
		while ( ( e = Entities.FindByClassname( e, "point_viewcontrol" ) ) != null ) w.before[ e.entindex() ] <- true;
		SendToConsole( "sv_cheats 1; ent_create point_viewcontrol" );
		w.phase = "cam";
		w.at = now;
		return;
	}
	local b = w.bot;
	if ( b == null || !b.IsValid() || b.GetHealth() <= 0 ) { DemoStop(); return; }
	if ( w.phase == "cam" )
	{
		b.SetVelocity( Vector( 0, 0, 0 ) );
		if ( Flat( b.GetOrigin(), w.from ) > 8 ) b.SetOrigin( w.from + Vector( 0, 0, 2 ) );
		b.SetAngles( 0, n.yaw, 0 );
		if ( w.cam == null )
		{
			if ( now - w.at < 0.05 ) return;
			local e = null;
			while ( ( e = Entities.FindByClassname( e, "point_viewcontrol" ) ) != null )
				if ( !( e.entindex() in w.before ) ) { w.cam = e; break; }
			if ( w.cam == null )
			{
				if ( now - w.at > 1.0 ) { ScriptPrintMessageCenterAll( "The camera could not start, try again" ); DemoStop(); }
				return;
			}
			w.cam.__KeyValueFromInt( "spawnflags", 8 );
			local h = FindHuman();
			EntFireByHandle( w.cam, "Enable", "", 0.0, h, h );
			w.at = now;
			ScriptPrintMessageCenterAll( HowText( n ) );
		}
		DemoCam( w, now );
		// A second and a half to see the aim before he goes.
		if ( now - w.at > 1.5 )
		{
			w.phase = Flat( w.from, w.to ) > 8 ? "move" : "throw";
			w.at = now;
		}
		return;
	}
	if ( w.phase == "move" )
	{
		b.SetAngles( 0, n.yaw, 0 );
		Steer( b, w.to, n.how == "walk" ? 130.0 : 245.0 );
		DemoCam( w, now );
		if ( Flat( b.GetOrigin(), w.to ) > 10 && now - w.at < 6.0 ) return;
		w.phase = "throw";
	}
	if ( w.phase == "throw" )
	{
		if ( n.how == "jump" || n.how == "runjump" ) { local v = b.GetVelocity(); b.SetVelocity( Vector( v.x, v.y, 290.0 ) ); }
		if ( w.cam != null && w.cam.IsValid() )
		{
			local h = FindHuman();
			EntFireByHandle( w.cam, "Disable", "", 0.0, h, h );
			EntFireByHandle( w.cam, "Kill", "", 0.1, null, null );
		}
		w.cam = null;
		camOn = true;
		ThrowLineup( n );
		w.phase = "flying";
		w.at = now;
		return;
	}
	if ( w.phase == "flying" )
	{
		if ( w.at + 0.4 < now && b.GetVelocity().z == 0 ) b.SetVelocity( Vector( 0, 0, 0 ) );
		if ( ( camWant == null && now - w.at > 2.0 ) || now - w.at > 14.0 ) DemoStop();
	}
}

// For working out Movement jumps (3 Dec 2026): "script WU_Scan( 300 )" in the
// console writes the height of the floor (or the top of whatever stands
// there: boxes, ledges, props) every 16 units in a square round you to the
// routine log, as lines "scan|x|y|top". With your position first. Only run by
// hand, for making the jump list.
::WU_Scan <- function( r = 300 )
{
	local h = ::WU.FindHuman();
	if ( h == null ) return;
	local o = h.GetOrigin();
	::WU.Log( "scan|at|" + o.x.tointeger() + "|" + o.y.tointeger() + "|" + o.z.tointeger() );
	for ( local x = -r; x <= r; x += 16 )
	{
		local row = "";
		for ( local y = -r; y <= r; y += 16 )
		{
			local top = Vector( o.x + x, o.y + y, o.z + 220 );
			local f = TraceLine( top, top - Vector( 0, 0, 500 ), h );
			row += ( f < 1.0 ? ( o.z + 220 - 500 * f ).tointeger() : -99999 ) + ",";
		}
		::WU.Log( "scan|" + ( o.x + x ).tointeger() + "|" + ( o.y - r ).tointeger() + "|" + row );
	}
	ScriptPrintMessageCenterAll( "Scan written to the routine log" );
}

::WU_NadeCam <- function()
{
	local c = ::WU;
	c.camOn = !c.camOn;
	if ( !c.camOn ) c.CamStop();
	ScriptPrintMessageCenterAll( "Grenade camera " + ( c.camOn ? "on" : "off" ) );
}

::WU.Landed <- function( p, now )
{
	local n = extra.lineup;
	local d = extra.nd;
	// Judged across the floor, with some give in height (3 Dec 2026, tester:
	// a smoke that landed in the zone did not count). Each lineup counts
	// once towards the goal.
	local off = Flat( p, d.land );
	if ( fabs( p.z - d.land.z ) > 120 ) off = off + fabs( p.z - d.land.z ) - 120;
	local near = ::WU_NADE_NEAR[ n.type ];
	Log( "nade|" + ( "li" in extra ? extra.li : -1 ) + "|" + off.tointeger() );
	if ( off <= near )
	{
		if ( "doneSet" in extra && "li" in extra && !( extra.li in extra.doneSet ) ) { extra.doneSet[ extra.li ] <- true; kills++; }
		ttkSum += now - d.at; ttkCount++;
		if ( ttkBest == 0 || now - d.at < ttkBest ) ttkBest = now - d.at;
		d.phase = "done";
		d.at = now;
		ScriptPrintMessageCenterAll( "Nice, that is the lineup\n" + off.tointeger() + " units from the spot" );
	}
	else
		ScriptPrintMessageCenterAll( off.tointeger() + " units off\nTry again from the blue square" );
	return;
}

// wu_spot: onto the exact spot, looking exactly where the pro looked (1 Dec
// 2026: the aim too, not just the spot). Only the throw is left to do.
::WU_Spot <- function()
{
	local c = ::WU;
	if ( !c.booted || c.task == null || c.task.type != "nadr" || !( "nd" in c.extra ) ) return;
	local n = c.extra.lineup;
	c.PutHuman( c.extra.nd.ground, n.yaw, n.pitch );
	c.extra.nd.snapped = true;
	ScriptPrintMessageCenterAll( c.HowText( n ) + "\nYou are on the spot and aimed, just throw. Do not move the mouse" );
}

// wu_show: the game throws this lineup's grenade for you, the way the pro
// did, so you can see where it should go. It does not count.
::WU_Show <- function()
{
	local c = ::WU;
	if ( !c.booted || c.task == null || c.task.type != "nadr" || !( "lineup" in c.extra ) || c.extra.lineup == null ) return;
	c.ThrowLineup( c.extra.lineup );
	ScriptPrintMessageCenterAll( "This is where it goes\nThe orange square is where yours should land" );
}

