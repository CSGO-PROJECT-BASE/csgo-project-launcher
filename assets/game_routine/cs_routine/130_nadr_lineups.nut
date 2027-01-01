// ---------------------------------------------------------------------------
// NADR lineups (30 Nov 2026). Each is a grenade pros threw again and again at
// the Paris Major from the same spot (cs_nades_<map>.nut, made by
// tools/nade_lineups/make_lineups.py; throws that hit a ceiling or the sky
// are left out, because the game has no sky for grenades to bounce off).
//
// The player is put a few steps from the spot. A blue square on the floor
// (with a thin post, so it shows from further away) is where to stand, and an
// orange square where the grenade should land. Only once the player stands on
// the blue square does the aim show: a white dot where the crosshair goes, and
// how to throw (standing, crouching or a jump throw; which click). When the
// grenade comes down near the orange square the lineup counts and the next one
// comes up.
//
// A throw on the move (walking, running or a running jump throw) also has a
// light blue square where to let go, with a line from the blue square to it.
// The blue square is then where the run starts, and the aim is set there.

::WU_NADE_CLASS <- { smoke = "smokegrenade_projectile", fire = "molotov_projectile", flash = "flashbang_projectile", he = "hegrenade_projectile" };
::WU_NADE_NEAR <- { smoke = 100.0, fire = 120.0, flash = 170.0, he = 130.0 };
::WU_NADE_WORD <- { smoke = "Smoke", fire = "Molotov", flash = "Flash", he = "HE grenade" };

::WU.NadeWeapon <- function( type )
{
	if ( type == "smoke" ) return "weapon_smokegrenade";
	if ( type == "flash" ) return "weapon_flashbang";
	if ( type == "he" ) return "weapon_hegrenade";
	return team == 2 ? "weapon_molotov" : "weapon_incgrenade";
}

// The lineups for this drill: its map, its grenade type and its side.
::WU.NadeList <- function()
{
	if ( !( map in ::WU_NADES ) )
		DoIncludeScript( "csgo_project/cs_nades_" + map, getroottable() );
	local list = [];
	if ( !( map in ::WU_NADES ) ) return list;
	local want = task.variant;
	foreach ( n in ::WU_NADES[ map ] )
	{
		if ( want != "" && want != "all" && n.type != want ) continue;
		if ( task.side != "any" && n.side != task.side ) continue;
		list.append( n );
	}
	return list;
}

// How to throw a grenade, in words.
::WU.HowText <- function( n )
{
	local click = n.click == "both" ? "left and right click together" : ( n.click == "right" ? "right click" : "left click" );
	if ( "start" in n )
	{
		local keys = n.keys == "" ? "W" : n.keys;
		local hold = n.how == "walk" ? "hold Shift and " + keys : "hold " + keys;
		local end = n.how == "runjump" ? "jump and let go on the light blue square" : "let go on the light blue square";
		return "Hold " + click + ", " + hold + ", " + end;
	}
	// A jump throw with a key held (1 Dec 2026): the pro pressed W (or a
	// strafe key) from standing still and jump threw. The little speed that
	// gives is passed on to the grenade, so without the key it falls short.
	if ( "push" in n )
	{
		local keys = n.keys == "" ? "W" : n.keys;
		local sp = sqrt( n.push[ 0 ] * n.push[ 0 ] + n.push[ 1 ] * n.push[ 1 ] );
		local when = sp > 45 ? "Moving jump throw: stand still, start moving with " + keys + " and jump throw a split second later"
			: "Moving jump throw: stand still, then press " + keys + " and jump throw at the same moment";
		return when + " (jump throw key: bind v +wu_jumpthrow), " + click;
	}
	local how = n.how == "jump" ? "Jump throw (jump and let go at the same moment, or use a jump throw key: bind v +wu_jumpthrow)"
		: ( n.how == "crouch" ? "Crouch and throw" : "Stand still and throw" );
	return how + ", " + click;
}

// Puts lineup number i on show where you are (free roam, 3 Dec 2026): the
// same as NextLineup without moving you, and you are given its grenade.
::WU.ActivateLineup <- function( i, now )
{
	DemoStop();
	local n = extra.nades[ i ];
	extra.li <- i;
	local stand = V( n.stand );
	local ground = Floor( stand + Vector( 0, 0, 30 ) );
	if ( ground == null ) ground = stand;
	local release = null;
	if ( "start" in n )
	{
		release = ground;
		local st = V( n.start );
		ground = Floor( st + Vector( 0, 0, 30 ) );
		if ( ground == null ) ground = st;
	}
	local yaw = n.yaw / 57.29578;
	local h = FindHuman();
	local eye = ground + Vector( 0, 0, n.how == "crouch" ? 46 : 64 );
	local p = n.pitch / 57.29578;
	local dir = Vector( cos( p ) * cos( yaw ), cos( p ) * sin( yaw ), -sin( p ) );
	local f = TraceLine( eye, eye + dir * 6000, h );
	local aim = f < 1.0 ? eye + dir * ( 6000 * f - 2 ) : eye + dir * 900;
	local same = extra.lineup != null && extra.lineup.type == n.type;
	extra.lineup <- n;
	local trail = [];
	if ( release != null )
	{
		local gap = Flat( ground, release );
		local steps = ( gap / 16.0 ).tointeger();
		for ( local k = 1; k < steps; k++ )
		{
			local fr = k.tofloat() / steps;
			trail.append( Vector( ground.x + ( release.x - ground.x ) * fr, ground.y + ( release.y - ground.y ) * fr,
				ground.z + ( release.z - ground.z ) * fr ) );
		}
	}
	extra.nd <- { ground = ground, release = release, trail = trail, land = V( n.land ), aim = aim, eye = eye, onSpot = false,
		phase = "throw", at = now, seen = {}, flying = [], tries = 0, drawAt = -10.0, dir = dir, snapped = false };
	// Grenades already in the air before this one was picked are not
	// judged against it.
	foreach ( cls in [ "smokegrenade_projectile", "molotov_projectile", "incgrenade_projectile", "flashbang_projectile", "hegrenade_projectile" ] )
	{
		local e = null;
		while ( ( e = Entities.FindByClassname( e, cls ) ) != null ) extra.nd.seen[ e.entindex() + "_" + e.GetScriptId() ] <- true;
	}
	if ( !same ) Refill();
	else Cl( "use " + NadeWeapon( n.type ) );
	Log( "lineup|" + i + "|" + n.type + "|" + n.name );
}

// The next lineup: the player a few steps back from the spot, looking at it.
::WU.NextLineup <- function( now )
{
	local list = extra.nades;
	local n = list[ extra.ni % list.len() ];
	extra.ni++;
	local stand = V( n.stand );
	local ground = Floor( stand + Vector( 0, 0, 30 ) );
	if ( ground == null ) ground = stand;
	// On the move: the blue square is where the run starts, the light blue
	// one (where the pro let go) is where to throw.
	local release = null;
	if ( "start" in n )
	{
		release = ground;
		local st = V( n.start );
		ground = Floor( st + Vector( 0, 0, 30 ) );
		if ( ground == null ) ground = st;
	}
	local yaw = n.yaw / 57.29578;
	local back = null;
	local h = FindHuman();
	foreach ( d in [ 110.0, 70.0, 40.0 ] )
	{
		local q = Floor( Vector( ground.x - cos( yaw ) * d, ground.y - sin( yaw ) * d, ground.z + 30 ) );
		if ( q != null && fabs( q.z - ground.z ) < 40 && Clear( q + Vector( 0, 0, 36 ), ground + Vector( 0, 0, 36 ), h )
			&& Clear( q + Vector( 0, 0, 10 ), q + Vector( 0, 0, 72 ), h ) )
		{
			back = q;
			break;
		}
	}
	if ( back == null ) back = ground;
	// Where the crosshair goes: along the pro's view from standing (or
	// crouching) eye height on the spot, to the first thing it meets.
	local eye = ground + Vector( 0, 0, n.how == "crouch" ? 46 : 64 );
	local p = n.pitch / 57.29578;
	local dir = Vector( cos( p ) * cos( yaw ), cos( p ) * sin( yaw ), -sin( p ) );
	local far = eye + dir * 6000;
	local f = TraceLine( eye, far, h );
	local aim = f < 1.0 ? eye + dir * ( 6000 * f - 2 ) : eye + dir * 900;
	DemoStop();
	extra.lineup <- n;
	local trail = [];
	if ( release != null )
	{
		local gap = Flat( ground, release );
		local steps = ( gap / 16.0 ).tointeger();
		for ( local i = 1; i < steps; i++ )
		{
			local f = i.tofloat() / steps;
			trail.append( Vector( ground.x + ( release.x - ground.x ) * f, ground.y + ( release.y - ground.y ) * f,
				ground.z + ( release.z - ground.z ) * f ) );
		}
	}
	extra.nd <- { ground = ground, release = release, trail = trail, land = V( n.land ), aim = aim, eye = eye, onSpot = false,
		phase = "throw", at = now, seen = {}, flying = [], tries = 0, drawAt = -10.0, dir = dir, snapped = false };
	WU_Clear();
	PutHuman( SafeStand( back ) + Vector( 0, 0, 6 ), Yaw( back, ground ), 0 );
	Refill();
	Log( "lineup|" + ( extra.ni - 1 ) + "|" + n.type + "|" + n.name );
	ScriptPrintMessageCenterAll( ::WU_NADE_WORD[ n.type ] + ": " + n.name + "\nStop on the blue square" +
		( release != null ? " (the run starts there)" : "" ) );
}

// Utility Hub, free roam (3 Dec 2026, owner's ask): every lineup on the map
// is a blue square on the floor (green once you have done it). You move
// round freely, and stopping on a square makes it the lineup on show: how to
// throw it, the white aim circle, the run line and where it lands. It stays
// on show until you stop on another one, and nothing moves you on. Before,
// one lineup was given at a time and you were moved to the next.
::WU.NadeSpots <- function()
{
	local out = [];
	foreach ( i, n in extra.nades )
	{
		local st = V( "start" in n ? n.start : n.stand );
		local g = Floor( st + Vector( 0, 0, 30 ) );
		out.append( { i = i, ground = g != null ? g : st } );
	}
	return out;
}

::WU.DrawSpots <- function( pos, now )
{
	if ( now - extra.spotsAt < 0.5 ) return;
	extra.spotsAt = now;
	foreach ( s in extra.spots )
	{
		if ( "li" in extra && extra.li == s.i ) continue;
		if ( Flat( pos, s.ground ) > 2500 ) continue;
		local done = s.i in extra.doneSet;
		local r = done ? 90 : 78; local g = done ? 220 : 130; local b = done ? 120 : 255;
		DebugDrawBox( s.ground, Vector( -12, -12, 0 ), Vector( 12, 12, 2 ), r, g, b, 200, 0.55 );
		DebugDrawBox( s.ground, Vector( -1, -1, 0 ), Vector( 1, 1, 50 ), r, g, b, 140, 0.55 );
	}
}

// One step of the grenade practice.
::WU.StepNadr <- function( h, now )
{
	if ( !( "spots" in extra ) ) { extra.spots <- NadeSpots(); extra.spotsAt <- -10.0; extra.doneSet <- {}; }
	local here = h.GetOrigin();
	DrawSpots( here, now );
	local hv = h.GetVelocity();
	// While you stand on the lineup you have, it stays: two lineups thrown
	// from the same place used to take turns every tick, so the text
	// flickered and WATCH was stopped as soon as it began (4 Dec 2026, play
	// test). Of several lineups on one place, the first you have not landed
	// yet is given; step off and on again for the next.
	local stay = "nd" in extra && extra.nd != null && "lineup" in extra && extra.lineup != null
		&& Flat( here, extra.nd.ground ) < 24 && fabs( here.z - extra.nd.ground.z ) < 30;
	if ( !stay && hv.x * hv.x + hv.y * hv.y < 2500.0 )
	{
		local pick = null;
		foreach ( s in extra.spots )
		{
			if ( "li" in extra && extra.li == s.i ) continue;
			if ( Flat( here, s.ground ) >= 16 || fabs( here.z - s.ground.z ) >= 30 ) continue;
			if ( pick == null || ( s.i in extra.doneSet ) == false && ( pick.i in extra.doneSet ) ) pick = s;
		}
		if ( pick != null ) ActivateLineup( pick.i, now );
	}
	if ( extra.lineup == null ) return;
	local n = extra.lineup;
	local d = extra.nd;
	local pos = h.GetOrigin();
	local gap = Flat( pos, d.ground );
	local on = gap < 16 && fabs( pos.z - d.ground.z ) < 30;
	// Once you stop on the blue square you are moved onto the exact spot the
	// pro stood on (1 Dec 2026). Standing a few units off was enough to miss.
	if ( on && !d.snapped )
	{
		local v = h.GetVelocity();
		if ( v.x * v.x + v.y * v.y < 25.0 )
		{
			d.snapped = true;
			if ( gap > 0.3 ) { h.SetVelocity( Vector( 0, 0, 0 ) ); h.SetOrigin( Vector( d.ground.x, d.ground.y, pos.z ) ); }
		}
	}
	if ( !on ) d.snapped = false;
	if ( on && !d.onSpot )
		ScriptPrintMessageCenterAll( HowText( n ) + "\nAim at the middle of the white circle" );
	d.onSpot = on;

	// The white dot: along the pro's exact view from where your eyes are now,
	// drawn every tenth of a second, so the crosshair on the dot is the angle
	// exactly. It used to be worked out once from the spot, so standing a
	// little off, or crouching, put it in the wrong place.
	if ( on )
	{
		local eye = null;
		try { eye = h.EyePosition(); } catch ( e ) { eye = pos + Vector( 0, 0, n.how == "crouch" ? 46 : 64 ); }
		local hit = TraceLine( eye, eye + d.dir * 8000, h );
		local aim = hit < 1.0 ? eye + d.dir * ( 8000 * hit - 2 ) : eye + d.dir * 1500;
		// A small circle, only an outline, round the exact point (1 Dec
		// 2026), so it shows where to aim without covering the bit of wall
		// or sky a player lines the grenade up with. Two rings drawn close
		// together so the outline is easy to see, sized by distance so it
		// looks the same from near and far.
		local far = ( aim - eye ).Length();
		local right = d.dir.Cross( Vector( 0, 0, 1 ) );
		if ( right.Length() < 0.01 ) right = Vector( 1, 0, 0 );
		right = right * ( 1.0 / right.Length() );
		local up = right.Cross( d.dir );
		local front = aim - d.dir * 2.0;
		// White with a thin black edge inside and out, so it shows against
		// bright sky and dark corners alike. The rings are set a fixed part
		// of the view apart (1 Dec 2026), about a dot on the screen each:
		// before, all five sat inside one dot's width, so the black edges
		// were drawn over the white and the circle looked black. Five white
		// rings side by side make a solid white band three dots wide, with
		// two black rings just clear of it on each side.
		foreach ( ring in [ [ -0.0044, 0 ], [ -0.0034, 0 ], [ 0.0034, 0 ], [ 0.0044, 0 ],
			[ -0.0016, 255 ], [ -0.0008, 255 ], [ 0.0, 255 ], [ 0.0008, 255 ], [ 0.0016, 255 ] ] )
		{
			local r = far * ( 0.014 + ring[ 0 ] );
			local c = ring[ 1 ];
			local last = front + right * r;
			for ( local k = 1; k <= 24; k++ )
			{
				local ang = k * 0.2618;
				local next = front + right * ( cos( ang ) * r ) + up * ( sin( ang ) * r );
				DebugDrawLine( last, next, c, c, c, true, 0.12 );
				last = next;
			}
		}
	}

	// The squares, drawn again just before the last ones fade.
	if ( now - d.drawAt >= 0.5 )
	{
		d.drawAt = now;
		DebugDrawBox( d.ground, Vector( -12, -12, 0 ), Vector( 12, 12, 2 ), 78, 130, 255, 220, 0.55 );
		DebugDrawBox( d.ground, Vector( -1, -1, 0 ), Vector( 1, 1, 70 ), 78, 130, 255, 160, 0.55 );
		if ( d.release != null )
		{
			DebugDrawBox( d.release, Vector( -12, -12, 0 ), Vector( 12, 12, 2 ), 140, 205, 255, 200, 0.55 );
			foreach ( q in d.trail )
				DebugDrawBox( q, Vector( -3, -3, 0 ), Vector( 3, 3, 1 ), 140, 205, 255, 160, 0.55 );
		}
		DebugDrawBox( d.land, Vector( -28, -28, 0 ), Vector( 28, 28, 2 ), 255, 160, 40, 200, 0.55 );
		DebugDrawBox( d.land, Vector( -1, -1, 0 ), Vector( 1, 1, 90 ), 255, 160, 40, 150, 0.55 );
	}

	// Done: a moment to see it, then you can throw it again (free roam,
	// 3 Dec 2026: nothing moves you on).
	if ( d.phase == "done" )
	{
		if ( now - d.at <= 2.5 ) return;
		d.phase = "throw";
	}

	// Following every grenade the player threw (3 Dec 2026). Before, only
	// one was followed at a time, so one thrown soon after another was
	// missed: no grenade camera and no result for it. Now each is followed
	// until it lands, and the camera goes with the newest.
	// A CT's fire grenade is an incendiary, not a molotov: both are followed
	// (3 Dec 2026; before, a CT's incendiary was never seen).
	foreach ( cls in ( n.type == "fire" ? [ "molotov_projectile", "incgrenade_projectile" ] : [ ::WU_NADE_CLASS[ n.type ] ] ) )
	{
		local e = null;
		while ( ( e = Entities.FindByClassname( e, cls ) ) != null )
		{
			local id = e.entindex() + "_" + e.GetScriptId();
			if ( id in d.seen ) continue;
			d.seen[ id ] <- true;
			if ( e.GetOwner() == h ) { d.flying.append( { e = e, last = e.GetOrigin(), still = 0.0 } ); d.tries++; CamStart( e ); }
		}
	}
	local keep = [];
	foreach ( f in d.flying )
	{
		if ( !f.e.IsValid() ) { Landed( f.last, now ); if ( d.phase == "done" ) return; continue; }
		local p = f.e.GetOrigin();
		if ( ( p - f.last ).Length() < 0.5 )
		{
			if ( f.still == 0.0 ) f.still = now;
			if ( n.type == "smoke" && now - f.still > 0.25 ) { Landed( p, now ); if ( d.phase == "done" ) return; continue; }
		}
		else f.still = 0.0;
		f.last = p;
		keep.append( f );
	}
	d.flying = keep;
}

// The planted bomb for Site Retake (3 Dec 2026). It is only something to
// look at: the timer and the defuse are the drill's own. The game makes the
// planted bomb model where you are looking (prop_dynamic_create), and it is
// then moved onto the spot. If that does not work in this build, a dropped
// bomb (ent_create weapon_c4) is used instead.
::WU.bombWant <- null;
::WU.bombEnt <- null;

::WU.PlaceBomb <- function( spot )
{
	// Made by the script itself and given the planted bomb's model, which
	// every bomb map has loaded already (4 Dec 2026, play test: the console
	// way, prop_dynamic_create, never makes this model, so a dropped bomb
	// was used every time).
	local x = Entities.CreateByClassname( "prop_dynamic_override" );
	if ( x != null )
	{
		x.SetModel( "models/weapons/w_c4_planted.mdl" );
		local m = x.GetModelName();
		if ( m != null && m.find( "w_c4_planted" ) != null )
		{
			x.SetOrigin( spot + Vector( 0, 0, 1 ) );
			x.SetAngles( 0, RandomFloat( 0, 360 ), 0 );
			bombEnt = x;
			bombWant = null;
			return;
		}
		x.Destroy();
	}
	local before = {};
	foreach ( x in EntsOf( [ "prop_dynamic", "prop_dynamic_override", "weapon_c4" ] ) ) before[ x ] <- true;
	bombWant = { spot = spot, before = before, at = Time(), tried = 1 };
	Sv( "sv_cheats 1; prop_dynamic_create weapons/w_c4_planted.mdl" );
}

// Keeps the bomb of a drill as it should be.
::WU.BombStep <- function()
{
	if ( bombWant == null ) return;
	local w = bombWant;
	if ( Time() - w.at < 0.05 ) return;
	local found = null;
	// Walked through the whole list: FindByClassname never finds what
	// prop_dynamic_create makes (4 Dec 2026, play test).
	foreach ( x in EntsOf( w.tried == 1 ? [ "prop_dynamic", "prop_dynamic_override" ] : [ "weapon_c4" ] ) )
	{
		if ( x in w.before || x.GetOwner() != null ) continue;
		if ( w.tried == 1 ) { local m = x.GetModelName(); if ( m == null || m.find( "w_c4_planted" ) == null ) continue; }
		found = x; break;
	}
	if ( found == null )
	{
		if ( Time() - w.at < 1.0 ) return;
		if ( w.tried == 1 )
		{
			Log( "bomb|planted model did not come, using a dropped bomb" );
			w.tried = 2; w.at = Time();
			Sv( "sv_cheats 1; ent_create weapon_c4" );
			return;
		}
		Log( "bomb|no bomb model" );
		bombWant = null;
		return;
	}
	found.SetOrigin( w.spot + Vector( 0, 0, 1 ) );
	found.SetAngles( 0, RandomFloat( 0, 360 ), 0 );
	bombEnt = found;
	bombWant = null;
}

::WU.KillBomb <- function()
{
	bombWant = null;
	if ( bombEnt != null && bombEnt.IsValid() ) EntFireByHandle( bombEnt, "Kill", "", 0.0, null, null );
	bombEnt = null;
}

// At the bomb: within 70 units, and looking at it when the game tells us
// which way you look (3 Dec 2026).
::WU.AtBomb <- function( h, spot )
{
	local o = h.GetOrigin();
	if ( Flat( o, spot ) > 70 || fabs( o.z - spot.z ) > 60 ) return false;
	if ( Flat( o, spot ) < 24 ) return true;
	return Gap( ViewYaw( h ), Yaw( o, spot ) ) < 50.0;
}

// The grenade camera (1 Dec 2026): once you throw in Utility Hub the view
// follows your grenade from just behind it until it lands and a moment after,
// so you can see where it went, how it landed and what it covers. wu_nadecam
// turns it off and on. The game's own camera entity is made with ent_create
// (one made by a script is never set up), moved every tick, and given back
// to you after.
::WU.cam <- null;
::WU.camWant <- null;
::WU.camOn <- true;

::WU.CamStart <- function( g )
{
	if ( !camOn || task == null || task.type != "nadr" ) return;
	CamStop();
	local before = {};
	local e = null;
	while ( ( e = Entities.FindByClassname( e, "point_viewcontrol" ) ) != null ) before[ e.entindex() ] <- true;
	camWant <- { g = g, before = before, at = Time(), cam = null, last = g.GetOrigin(), dir = Vector( 1, 0, 0 ), still = -1.0, end = -1.0 };
	SendToConsole( "sv_cheats 1; ent_create point_viewcontrol" );
}

::WU.CamStop <- function()
{
	if ( camWant != null && camWant.cam != null && camWant.cam.IsValid() )
	{
		local h = FindHuman();
		EntFireByHandle( camWant.cam, "Disable", "", 0.0, h, h );
		EntFireByHandle( camWant.cam, "Kill", "", 0.1, null, null );
	}
	camWant = null;
}

// Moves the camera that follows a grenade.
::WU.CamStep <- function()
{
	local w = camWant;
	if ( w == null ) return;
	local now = Time();
	if ( w.cam == null )
	{
		if ( now - w.at < 0.05 ) return;
		local e = null;
		while ( ( e = Entities.FindByClassname( e, "point_viewcontrol" ) ) != null )
			if ( !( e.entindex() in w.before ) ) { w.cam = e; break; }
		if ( w.cam == null ) { if ( now - w.at > 1.0 ) camWant = null; return; }
		w.cam.__KeyValueFromInt( "spawnflags", 8 );
		local h = FindHuman();
		EntFireByHandle( w.cam, "Enable", "", 0.0, h, h );
	}
	local gone = w.g == null || !w.g.IsValid();
	local p = gone ? w.last : w.g.GetOrigin();
	if ( !gone )
	{
		local mv = p - w.last;
		local len = mv.Length();
		if ( len > 2.0 ) { w.dir = mv * ( 1.0 / len ); w.still = -1.0; }
		else if ( w.still < 0 ) w.still = now;
		w.last = p;
	}
	if ( w.end < 0 && ( gone || ( w.still > 0 && now - w.still > 0.6 ) ) ) w.end = now + 1.6;
	if ( w.end > 0 && now > w.end ) { CamStop(); return; }
	if ( now - w.at > 12.0 ) { CamStop(); return; }
	// Behind and a little above the grenade, looking at it.
	local flat = Vector( w.dir.x, w.dir.y, 0 );
	local fl = flat.Length();
	if ( fl < 0.1 ) flat = Vector( 1, 0, 0 ); else flat = flat * ( 1.0 / fl );
	local back = w.end > 0 ? 140.0 : 90.0;
	local want = p - flat * back + Vector( 0, 0, w.end > 0 ? 70.0 : 30.0 );
	local tr = TraceLine( p, want, w.g );
	local at = p + ( want - p ) * ( tr < 1.0 ? tr * 0.9 : 1.0 );
	w.cam.SetOrigin( at );
	local look = p - at;
	w.cam.SetAngles( -atan2( look.z, sqrt( look.x * look.x + look.y * look.y ) ) * 57.29578, atan2( look.y, look.x ) * 57.29578, 0 );
}

