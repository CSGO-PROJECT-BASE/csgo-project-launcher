// Route modes.
::WU.BuildPath <- function()
{
	local t = task.type;
	// A Movement spot needs no route (code sweep, 1 Dec 2026): before, a whole
	// route was put on the floor first, about 45 traces thrown away for every
	// spot, and a map with spots but no routes would have had no drill.
	if ( t == "bhop" )
	{
		local mva = BuildMove();
		if ( mva != null ) return mva;
	}
	local routes = Routes();
	if ( routes.len() == 0 ) return null;
	if ( !( "rapidRoute" in extra ) ) extra.rapidRoute <- 0;
	// A new random order each start (22 Dec 2026), see OrderAt.
	local r = RouteAt( routes, t == "rapid" ? extra.rapidRoute : arenaNo );
	local all = FloorPts( r.pts );
	local enemy = team == 2 ? "ct" : "t";
	local limit = Clamp( task.bots, 3, 10 );
	local list = [];
	local yaw = Yaw( all[ 0 ], all[ all.len() > 1 ? 1 : 0 ] );
	local a = null;

	if ( t == "bhop" )
	{
		a = Arena( r.name, all[ 0 ], yaw, list, { kind = "run" } );
		SetLine( a, all );
		return a;
	}
	if ( t == "rapid" )
	{
		// Checkpoints of about six points; each is cleared before the next.
		local from = segNo * 5;
		if ( from >= all.len() - 2 ) { segNo = 0; extra.rapidRoute = extra.rapidRoute + 1; return BuildPath(); }
		local pts = all.slice( from, from + 6 > all.len() ? all.len() : from + 6 );
		local found = SpotsAlong( pts, enemy, 3, 220.0, 800.0 );
		if ( found.len() < 2 ) found = SpotsAlong( pts, enemy, 3 );
		// A checkpoint with nothing to shoot (near spawn, mostly) is skipped
		// instead of being an empty stop (1 Dec 2026, overnight test).
		if ( !( "rapidSkips" in extra ) ) extra.rapidSkips <- 0;
		if ( found.len() == 0 )
		{
			extra.rapidSkips++;
			if ( extra.rapidSkips > 80 ) return null;
			segNo++;
			return BuildPath();
		}
		extra.rapidSkips = 0;
		// Carry on from where the last checkpoint ended only on the same route;
		// a new route always starts with the player put at its start.
		local carryOn = segNo > 0 && "rapidPrev" in extra && extra.rapidPrev == extra.rapidRoute;
		extra.rapidPrev <- extra.rapidRoute;
		foreach ( i, f in found )
		{
			local hide = i % 2 == 1 ? HiddenBeside( f.p, pts[ f.at ], Around( pts, f.at ) ) : null;
			if ( hide != null ) list.append( Entry( "peek", f.p, { hide = hide, trig = from + ( f.at > 1 ? f.at - 1 : 0 ), speed = 250.0 } ) );
			else list.append( Entry( "static", f.p, { yaw = Yaw( f.p, pts[ f.at ] ), seenFrom = from + f.at, lastAt = from + pts.len() - 1 } ) );
		}
		a = Arena( r.name + ", checkpoint " + ( segNo + 1 ), pts[ 0 ], Yaw( pts[ 0 ], pts[ 1 ] ), list,
			{ kind = "rapid", limit = 20.0, noTeleport = carryOn } );
		SetLine( a, all );
		a.prog = from;
		return a;
	}

	local pts = all;
	if ( t == "clutch" )
	{
		local half = pts.len() / 2;
		local found = SpotsAlong( pts.slice( half ), enemy, limit );
		local n = Clamp( task.bots, 2, 5 );
		local s = pts.len() / 3;
		// No bot starts near you or behind you (3 Dec 2026, tester: on
		// Mirage via Connector a bot started right behind you, because the
		// route bends back on itself). A spot must be 1,000 units or more
		// from where you start, out of your sight, and nearer the end of the
		// route than your start. If too few are left, 700 units is enough.
		local start = pts[ s ]; local end = pts[ pts.len() - 1 ];
		local hh = FindHuman();
		foreach ( need in [ 1000.0, 700.0 ] )
		{
			local ok = [];
			foreach ( f in found )
				if ( Flat( f.p, start ) >= need && Flat( f.p, end ) < Flat( f.p, start )
					&& !Clear( start + Vector( 0, 0, 64 ), Head( f.p ), hh ) ) ok.append( f );
			if ( ok.len() >= n || need < 1000.0 ) { if ( ok.len() > 0 ) found = ok; break; }
		}
		Shuffle( found );
		// Like a real clutch (1 Dec 2026): about half the bots hold spots on
		// the site, the rest come looking for you along the route after a
		// few seconds, each at its own time.
		for ( local i = 0; i < found.len() && list.len() < n; i++ )
		{
			local f = found[ i ];
			if ( i % 2 == 1 )
			{
				local way = [];
				for ( local j = half + f.at; j >= s; j-- ) way.append( pts[ j ] );
				list.append( Entry( "ai", f.p, { path = way, delay = RandomFloat( 3.0, 9.0 ) } ) );
			}
			else
				list.append( Entry( "ai", f.p, { yaw = Yaw( f.p, pts[ half + f.at ] ) } ) );
		}
		a = Arena( r.name + ", 1 against " + list.len(), pts[ s ], Yaw( pts[ s ], pts[ s + 1 ] ), list, { kind = "clutch" } );
		SetLine( a, pts );
		a.prog = s;
		return a;
	}

	local found = null;
	// Entry Frag (3 Dec 2026): close angles first, the corners right by the
	// line you walk, so it plays as tight entry fights and not the same as
	// Prefires (the common spots further off, the same every go).
	local xpairs = false;
	if ( t == "angles" )
	{
		found = SpotsAlong( pts, enemy, 28, 150.0, 650.0, false, 1 );
		if ( found.len() < 4 ) found = SpotsAlong( pts, enemy, 28, 150.0, 800.0, false, 1 );
	}
	// Crossfire (3 Dec 2026): real crossfires, two bots holding the same bit
	// of the route from two different angles, so you have to take one and
	// turn straight onto the other. Before it was Prefires with a few bots
	// swinging, and played the same as the other two. A route with too few
	// crossfires keeps the old layout.
	else if ( t == "xfire" )
	{
		found = Crossfires( pts, enemy, limit );
		if ( found.len() >= 4 ) xpairs = true;
		else found = CloseSpots( pts, enemy, limit );
	}
	else if ( t == "retake" ) found = SpotsAlong( pts, enemy, 14, 180.0, 1000.0, false, 1 );
	// the owner's own routes: every spot he marked, plus the saved extra spots (23 Dec 2026).
	else if ( "bots" in r ) found = OwnFor( r, pts, enemy );
	// A bot on every common angle of a made route, up to 12 (23 Dec 2026).
	else if ( t == "prefire" ) found = PrefireFor( r, pts, enemy );
	else found = Popular( pts, enemy, limit );
	if ( found.len() < 3 && t == "angles" ) found = SpotsAlong( pts, enemy, 28, 150.0, 1150.0, false, 1 );
	// A made Prefires route that opens with a bot and then a long empty walk
	// (23 Dec 2026, Mirage via Connector: one bot by T spawn, then 5 seconds to
	// Top Mid) starts further along instead: that first bot is left out and the
	// closer start below puts you just before the next one. At least 4 stay.
	if ( t == "prefire" && !( "bots" in r ) )
	{
		local along = Along( pts );
		while ( found.len() > 4 && along[ found[ 1 ].at ] - along[ found[ 0 ].at ] > PREFIRE_GAP ) found.remove( 0 );
	}
	// Prefires leaves one spot empty each go, two on a route of 7 or more
	// (22 Dec 2026), so you clear every angle instead of learning which ones
	// have a bot. Never fewer than 3 bots. Picked from the routine's token and
	// the go, so it is new each start (see OrderAt).
	// Made routes (23 Dec 2026): only on a route of 8 or more, and only a spot
	// whose neighbours are close enough that leaving it out opens no stretch
	// longer than PREFIRE_GAP. the owner's own routes keep the rule above as it was.
	if ( t == "prefire" && "bots" in r && found.len() >= 4 )
	{
		local s = Seed( data != null ? data.token : 0, "empty", arenaNo );
		local drop = found.len() >= 7 ? 1 + ( Lcg( s ) % 2 ) : 1;
		// The spot left empty is one of the added ones while any is left, never
		// one the owner marked (23 Dec 2026, the owner's yes was to keep all of his).
		// With no added spots it picks exactly as before.
		while ( drop > 0 && found.len() > 3 )
		{
			s = Lcg( s );
			local added = [];
			foreach ( i, f in found )
			{
				local his = false;
				foreach ( b in r.bots ) if ( Flat( V( b ), f.p ) < 48 ) { his = true; break; }
				if ( !his ) added.append( i );
			}
			found.remove( added.len() > 0 ? added[ s % added.len() ] : s % found.len() );
			drop--;
		}
	}
	else if ( t == "prefire" && found.len() >= 8 )
	{
		local s = Seed( data != null ? data.token : 0, "empty", arenaNo );
		local drop = found.len() >= 10 ? 2 : 1;
		local along = Along( pts );
		while ( drop > 0 )
		{
			local can = [];
			for ( local i = 1; i + 1 < found.len(); i++ )
				if ( along[ found[ i + 1 ].at ] - along[ found[ i - 1 ].at ] <= PREFIRE_GAP ) can.append( i );
			if ( can.len() == 0 ) break;
			s = Lcg( s );
			found.remove( can[ s % can.len() ] );
			drop--;
		}
	}
	if ( t == "retake" )
	{
		local site = [];
		foreach ( f in found ) if ( f.at >= pts.len() / 2 ) site.append( f );
		found = site.len() >= 2 ? site : found;
		// A different few of the site's spots each go, so the retake is not
		// the same three bots every time (1 Dec 2026, overnight test).
		Shuffle( found );
		local n = Clamp( task.bots, 3, 5 );
		if ( found.len() > n ) found = found.slice( 0, n );
		found.sort( function( x, y ) { return x.at - y.at; } );
	}
	if ( t == "angles" )
	{
		// A random two thirds of the angles along the route, in route order.
		// Up to five are out at once (the bots setting), and each one that
		// dies is replaced by the next, so there is always something to shoot
		// instead of a long walk between bots (1 Dec 2026).
		Shuffle( found );
		local want = found.len() * 2 / 3;
		if ( want < limit ) want = limit;
		local keep = found.slice( 0, found.len() < want ? found.len() : want );
		keep.sort( function( x, y ) { return x.at - y.at; } );
		found = keep;
	}
	foreach ( i, f in found )
	{
		local swing = ( t == "xfire" && !xpairs && i % 2 == 1 ) || ( t == "retake" && i % 3 == 1 );
		local hide = swing ? HiddenBeside( f.p, pts[ f.at ], Around( pts, f.at ) ) : null;
		if ( hide != null )
			list.append( Entry( "peek", f.p, { hide = hide, trig = f.at > 2 ? f.at - 2 : 0, speed = 245.0 } ) );
		else
		{
			// near: the route point nearest where it stands, so the Prefires waves
			// judge "behind you" by where it is, not where it is first seen (review).
			local near = f.at; local nd = 999999999.0;
			for ( local k = 0; k < pts.len(); k++ ) { local d = Flat( pts[ k ], f.p ); if ( d < nd ) { nd = d; near = k; } }
			list.append( Entry( "static", f.p, { yaw = Yaw( f.p, pts[ f.at ] ), seenFrom = f.at, near = near, lastAt = pts.len() - 1 } ) );
			// Some Entry Frag bots crouch once the fight starts, like a
			// player sitting on a close angle (3 Dec 2026).
			if ( t == "angles" && RandomInt( 0, 9 ) < 4 ) list[ list.len() - 1 ].low <- true;
		}
	}
	local more = { kind = t };
	// Site Retake (3 Dec 2026, owner's ask): the bomb is down in the middle
	// of the site with the normal 40 second timer. Kill every bot, then
	// defuse to win the round; the defuse is instant.
	if ( t == "retake" )
	{
		more.limit <- 40.0;
		local spot = Floor( pts[ pts.len() - 1 ] + Vector( 0, 0, 20 ) );
		more.bomb <- spot != null ? spot : pts[ pts.len() - 1 ];
	}
	if ( t == "angles" ) more.cap <- Clamp( task.bots, 3, 5 );
	// Prefires (23 Dec 2026): the bots setting is how many are out at once.
	// A route with more spots fills the next one as one dies; a spot that
	// would come in where you can see it waits out of sight (RunRoster).
	// The bots setting is a soft limit (23 Dec 2026, Q166, the owner said yes): a
	// spot whose angle is about to come into view comes in even when that many
	// are already out, so no angle is left empty (RunRoster). the owner's own
	// routes have every spot out at once, as before, up to the 10 bots the
	// server has; one with more than 10 spots (his plus the extra ones) gets waves too.
	if ( t == "prefire" && !( "bots" in r ) && list.len() > Clamp( task.bots, 3, 10 ) ) { more.cap <- Clamp( task.bots, 3, 10 ); more.soft <- true; }
	else if ( t == "prefire" && "bots" in r && list.len() > 10 ) more.cap <- 10;
	// A closer start (1 Dec 2026, overnight test): on long routes the first
	// bot was a 20 second walk from spawn (Inferno), a third of a short drill
	// with nothing to do. Prefires, Entry Frag and Crossfire now start about
	// 600 units of walking before the first bot when the walk from spawn is
	// longer than 1,000. A spot's "at" is the first point of the line it can
	// be seen from, so nothing is in view from the new start either.
	local s = 0;
	// Site Retake too (20 Dec 2026): you walked from CT spawn for 5 to 8
	// seconds before anything happened, out of a 40 second bomb.
	if ( ( t == "prefire" || t == "angles" || t == "xfire" || t == "retake" ) && found.len() > 0 )
	{
		local first = found[ 0 ].at;
		foreach ( f in found ) if ( f.at < first ) first = f.at;
		local walk = 0.0;
		for ( local i = 0; i < first && i + 1 < pts.len(); i++ ) walk += Flat( pts[ i ], pts[ i + 1 ] );
		// Prefires on a made route closer still (23 Dec 2026): the first bot about
		// 2 seconds in. the owner's own routes keep the old distances.
		local mine = t == "prefire" && !( "bots" in r );
		local far = mine ? 660.0 : 1000.0;
		local lead = mine ? 400.0 : 600.0;
		if ( walk > far )
		{
			local back = 0.0;
			s = first;
			while ( s > 1 && back < lead )
			{
				back += Flat( pts[ s - 1 ], pts[ s ] );
				s--;
			}
			if ( s >= first ) s = first > 0 ? first - 1 : 0;
		}
	}
	a = Arena( r.name, pts[ s ], s + 1 < pts.len() ? Yaw( pts[ s ], pts[ s + 1 ] ) : yaw, list, more );
	SetLine( a, pts );
	a.prog = s;
	return a;
}

// A free spot near the hold that the player can see: for Pop, Aim Botz and Recoil.
::WU.OpenSpots <- function( from, yaw, spread, dmin, dmax, want, gap )
{
	local out = [];
	local h = FindHuman();
	local eye = from + Vector( 0, 0, 64 );
	for ( local n = 0; n < want * 8 && out.len() < want; n++ )
	{
		local ang = ( yaw + RandomFloat( -spread, spread ) ) / 57.29578;
		local d = RandomFloat( dmin, dmax );
		local p = Vector( from.x + cos( ang ) * d, from.y + sin( ang ) * d, from.z );
		local f = Floor( p );
		if ( f == null || fabs( f.z - from.z ) > 120 ) continue;
		if ( !Clear( eye, Head( f ), h ) || !Clear( eye, f + Vector( 0, 0, 20 ), h ) ) continue;
		if ( !Clear( f + Vector( 0, 0, 30 ), f + Vector( 0, 0, 72 ), null ) ) continue;
		local ok = true;
		foreach ( o in out ) if ( Flat( o, f ) < gap ) ok = false;
		if ( ok ) out.append( f );
	}
	return out;
}

// The skip list (extra.blind) knows a hold by where you stand (21 Dec 2026,
// review): NextHold makes a new table every time, so keyed by the table
// itself a skipped hold never matched again.
::WU.HoldKey <- function( c )
{
	return c.p.x.tointeger() + "," + c.p.y.tointeger() + "," + c.p.z.tointeger();
}
::WU.IsBlind <- function( c )
{
	return c != null && "blind" in extra && HoldKey( c ) in extra.blind;
}

// Hold modes.
::WU.BuildHold <- function()
{
	local t = task.type;
	local hd = ( "hold" in extra && extra.holdLeft > 0 ) ? extra.hold : null;
	// Trade wants a hold with a corner to wait behind: the next few are tried.
	if ( hd == null && t == "trade" && M != null )
		for ( local k = 0; k < M.holds.len() && k < 8 && hd == null; k++ )
		{
			local c = NextHold( false );
			if ( c == null ) break;
			foreach ( e in c.enemies ) if ( CornerNear( c.p, e ) != null ) { hd = c; break; }
		}
	// Reactions, Overrun, AWP Hold and Jiggle Trainer want a hold where the
	// bots have cover to come out from. On a hold with none they popped up
	// in the open in front of you (Dust 2, 1 Dec 2026 overnight test: 12 of
	// every 24 bots). The next few holds are tried, and the one with the most
	// covered angles is used (two is enough to stop looking). Only if none of
	// them has any cover is an open one used.
	if ( hd == null && M != null && ( t == "quickfire" || t == "blitz" || t == "awphold" || t == "quickscope" || t == "awpflick" ) )
	{
		local best = null; local bestCovered = -1;
		local L = ( "holdList" in extra && extra.holdList.len() > 0 ) ? extra.holdList : M.holds;
		for ( local k = 0; k < L.len() && k < 12; k++ )
		{
			local c = NextHold( false );
			if ( c == null ) break;
			if ( IsBlind( c ) ) continue;
			local covered = 0;
			// AWP Flick needs angles you can see off the one you hold; a spot
			// in a doorway has none (4 Dec 2026, play test: Sniper's Nest).
			if ( t == "awpflick" ) { covered = FlickCands( c ).len(); if ( covered > 2 ) covered = 2; }
			else
			foreach ( e in c.enemies )
			{
				if ( HiddenBeside( e, c.p ) != null ) covered++;
				if ( covered >= 2 ) break;
			}
			if ( covered > bestCovered ) { best = c; bestCovered = covered; }
			if ( covered >= 2 ) break;
		}
		// AWP Flick on a map whose AWP spots have no angle to flick to
		// (Inferno: Top of Mid looks straight down one alley): the map's
		// other holds are tried too (4 Dec 2026, play test).
		if ( t == "awpflick" && bestCovered < 1 && "holdList" in extra && extra.holdList.len() > 0 && M.holds.len() > 0 )
		{
			local keep = extra.holdList;
			extra.holdList = [];
			for ( local k = 0; k < M.holds.len() && k < 16; k++ )
			{
				local c = NextHold( false );
				if ( c == null ) break;
				if ( IsBlind( c ) ) continue;
				local covered = FlickCands( c ).len();
				if ( covered > bestCovered ) { best = c; bestCovered = covered; }
				if ( covered >= 2 ) break;
			}
			extra.holdList = keep;
		}
		hd = best;
	}
	// The AWP modes stay on one spot for three rounds (18 bots) before
	// moving on, instead of a new spot after every 6 (3 Dec 2026, tester:
	// AWP Hold kept swapping between Short and Apartments).
	local awpMode = t == "awphold" || t == "awpflick" || t == "quickscope";
	if ( hd != null && !( "hold" in extra && extra.hold == hd ) )
	{
		extra.hold <- hd;
		extra.holdLeft <- awpMode ? 3 : 1;
		extra.rq <- 0;
	}
	if ( hd == null )
	{
		local wantSite = t == "defender" || t == "stoppush";
		hd = NextHold( wantSite );
		// A hold skipped for nothing in sight is passed over while any other
		// is left: first the drill's own list, then the map's other holds
		// (21 Dec 2026, review: with every AWP Flick spot on Inferno skipped,
		// the same spot came 17 goes out of 18). Only if all are skipped is
		// the next one used anyway.
		if ( IsBlind( hd ) )
		{
			local first = hd;
			local L = ( "holdList" in extra && extra.holdList.len() > 0 ) ? extra.holdList : M.holds;
			for ( local k = 0; k < L.len() && k < 16 && IsBlind( hd ); k++ )
			{
				local c = NextHold( wantSite );
				if ( c == null ) break;
				hd = c;
			}
			if ( IsBlind( hd ) && L != M.holds && M.holds.len() > 0 )
			{
				local keep = extra.holdList;
				extra.holdList = [];
				for ( local k = 0; k < M.holds.len() && k < 16 && IsBlind( hd ); k++ )
				{
					local c = NextHold( wantSite );
					if ( c == null ) break;
					hd = c;
				}
				extra.holdList = keep;
			}
			if ( IsBlind( hd ) ) hd = first;
		}
		if ( hd == null ) return null;
		extra.hold <- hd;
		extra.holdLeft <- ( t == "repeek" || t == "duels" || t == "transfer" ) ? 4 : ( t == "pop" ? 4 : ( awpMode ? 3 : 1 ) );
		extra.rq <- 0;
	}
	extra.holdLeft--;
	local ens = hd.enemies;
	// Where you will really stand (moved onto a place a player fits), so
	// cover is worked out from your real eyes (4 Dec 2026, play test).
	local p = SafeStand( hd.p );
	local list = [];
	local label = Pretty( hd.place == "" ? "hold" : hd.place );
	local seqCount = 6;
	local last = -1;

	// AWP Flick (3 Dec 2026, chosen by the owner): you hold one angle, and a
	// bot walks out on a different angle you can see, 18 to 55 degrees off
	// it, and stays there until you kill him or he kills you. One at a time.
	// The next one only comes once you are back on your angle (or after 4
	// seconds), so every kill is a real flick off the angle you hold. Before,
	// bots popped up in the open and vanished after about a second.
	if ( t == "awpflick" )
	{
		local held = hd.yaw;
		// The AWP spots only list enemies along the angle you hold, so there
		// was nothing to flick to: every bot came out straight down your
		// crosshair, far away (4 Dec 2026, play test). The map's other enemy
		// spots you can see from here, 18 to 55 degrees off your angle and
		// at a fair distance, are added.
		local cand = FlickCands( hd );
		if ( cand.len() > 0 ) ens = cand;
		local pool = [];
		foreach ( i, e in ens ) { local g = Gap( Yaw( p, e ), held ); if ( g >= 18.0 && g <= 55.0 ) pool.append( i ); }
		if ( pool.len() == 0 ) foreach ( i, e in ens ) { local g = Gap( Yaw( p, e ), held ); if ( g >= 10.0 && g <= 70.0 ) pool.append( i ); }
		if ( pool.len() == 0 ) foreach ( i, e in ens ) pool.append( i );
		// Only angles with cover to walk out from, so no bot appears in
		// front of you; an open one only if none has cover.
		local covers = {};
		local covered = [];
		foreach ( i in pool ) { local hh = HiddenBeside( ens[ i ], p ); if ( hh != null ) { covers[ i ] <- hh; covered.append( i ); } }
		if ( covered.len() > 0 ) pool = covered;
		for ( local i = 0; i < 6; i++ )
		{
			local pi = RandomInt( 0, pool.len() - 1 );
			if ( pool[ pi ] == last && pool.len() > 1 ) pi = ( pi + 1 + RandomInt( 0, pool.len() - 2 ) ) % pool.len();
			local k = pool[ pi ];
			last = k;
			local e = ens[ k ];
			local hide = k in covers ? covers[ k ] : null;
			if ( hide != null )
				list.append( Entry( "peek", e, { hide = hide, seq = true, t = RandomFloat( 0.6, 1.5 ), speed = 230.0, aimAt = held } ) );
			else
				list.append( Entry( "appear", e, { seq = true, t = RandomFloat( 0.6, 1.5 ), aimAt = held } ) );
		}
		return Arena( label + ", hold your angle", p, held, list, { kind = t } );
	}

	if ( t == "quickfire" || t == "blitz" || t == "awpflick" || t == "awphold" || t == "quickscope" )
	{
		local n = t == "blitz" ? 8 : 6;
		// Bots walk out from cover where there is cover beside a spot; a spot
		// with none (the bot would just appear in the open) is only used when
		// no spot has cover (1 Dec 2026).
		local hides = [];
		local pool = [];
		foreach ( e in ens ) { local hh = t == "awpflick" ? null : HiddenBeside( e, p ); hides.append( hh ); }
		foreach ( i, e in ens ) if ( hides[ i ] != null || t == "awpflick" ) pool.append( i );
		if ( pool.len() == 0 ) foreach ( i, e in ens ) pool.append( i );
		for ( local i = 0; i < n; i++ )
		{
			local pi = RandomInt( 0, pool.len() - 1 );
			if ( pool[ pi ] == last && pool.len() > 1 ) pi = ( pi + 1 + RandomInt( 0, pool.len() - 2 ) ) % pool.len();
			local k = pool[ pi ];
			last = k;
			local e = ens[ k ];
			local hide = hides[ k ];
			if ( t == "awpflick" || hide == null )
			{
				list.append( Entry( "appear", e, { seq = t != "blitz", t = t == "blitz" ? 1.0 + i * ByLevel( [ 1.4, 1.2, 0.9, 0.7, 0.55 ] ) : RandomFloat( 0.4, 1.1 ),
					life = t == "awpflick" ? ByLevel( [ 1.6, 1.3, 1.0, 0.8, 0.6 ] ) : ( t == "blitz" ? 2.0 : 0.0 ) } ) );
				continue;
			}
			local more = { hide = hide, seq = t != "blitz", t = RandomFloat( 0.5, 1.3 ), speed = t == "blitz" ? 265.0 : 240.0 };
			if ( t == "blitz" ) { more.t = 1.0 + i * ByLevel( [ 1.4, 1.2, 0.9, 0.7, 0.55 ] ) + RandomFloat( 0, 0.3 ); more.hold <- 2.2; more.back <- true; }
			if ( t == "quickscope" )
			{
				// A real jiggle peek (3 Dec 2026, tester: the bots just
				// walked out and back): only just past the corner, a
				// shoulder's width into your view, then straight back, one
				// to three times. Found by stepping out from cover until the
				// bot's head would first be seen from your spot.
				more.back <- true;
				// How long he shows by the bot level (20 Dec 2026, stand-in
				// test: a fixed shoulder's width was on view for about a fifth
				// of a second at every level, too quick for most players).
				local edge = JiggleEdge( hide, e, p, ByLevel( [ 40.0, 34.0, 28.0, 24.0, 20.0 ] ) );
				if ( edge != null ) { more.jig <- edge; more.hold <- ByLevel( [ 0.5, 0.35, 0.22, 0.12, 0.05 ] ); }
				else more.hold <- ByLevel( [ 1.3, 1.1, 0.85, 0.65, 0.5 ] );
			}
			if ( t == "awphold" )
			{
				local dx = e.x - hide.x; local dy = e.y - hide.y;
				local far = Floor( Vector( e.x + dx, e.y + dy, e.z ) );
				if ( far != null && fabs( far.z - e.z ) < 40 && Clear( e + Vector( 0, 0, 36 ), far + Vector( 0, 0, 36 ), null ) )
				{
					more.far <- far;
					more.speed = 250.0;
					list.append( Entry( "cross", e, more ) );
					continue;
				}
				more.hold <- 1.0; more.back <- true;
			}
			list.append( Entry( "peek", e, more ) );
		}
		return Arena( label, p, hd.yaw, list, { kind = t } );
	}

	// Face Off (20 Dec 2026): a real one against one. Before, it took turns
	// with "they peek you" and "you peek", and on most spots there was no
	// cover for the bot, so it was nearly always "you peek" and played the
	// same as Swing Practice. Now you both start in cover and nobody is told
	// who goes first: after a moment the bot walks out and holds the angle,
	// or swings all the way round onto you. Peek early and you catch him
	// moving; wait and you have to take a held angle, or he comes to you.
	if ( t == "duels" )
	{
		for ( local k = 0; k < ens.len(); k++ )
		{
			local e = ens[ ( extra.rq + k ) % ens.len() ];
			local hide = HiddenBeside( e, p );
			if ( hide == null ) continue;
			local s2 = HiddenBeside( p, e );
			if ( s2 == null ) s2 = CornerNear( p, e );
			if ( s2 == null ) continue;
			s2 = SafeStand( s2 );
			local hh = FindHuman();
			if ( Shows( s2 + Vector( 0, 0, 64 ), e, hh ) || Shows( s2 + Vector( 0, 0, 64 ), hide, hh ) ) continue;
			extra.rq += k + 1;
			local push = RandomInt( 0, 9 ) < 4;
			list.append( Entry( "duel", e, { hide = hide, far = p, push = push, delay = RandomFloat( 1.0, 4.5 ), speed = 245.0 } ) );
			return Arena( label + ", one against one", s2, Yaw( s2, e ), list, { kind = t } );
		}
	}
	if ( t == "repeek" || t == "duels" )
	{
		local e = ens[ extra.rq % ens.len() ];
		extra.rq++;
		local botPeeks = t == "duels" && arenaNo % 2 == 0;
		if ( botPeeks )
		{
			local hide = HiddenBeside( e, p );
			if ( hide != null )
			{
				// 2 to 3.5 seconds (was 1 to 2.5): you get your gun again at a
				// new spot (full ammo), and it has to be out before he comes.
				list.append( Entry( "peek", e, { hide = hide, t = RandomFloat( 2.0, 3.5 ), speed = 245.0 } ) );
				return Arena( label + ", they peek you", p, Yaw( p, e ), list, { kind = t } );
			}
		}
		// You peek from cover, so you always have to swing out to see the
		// bot. Only looking straight to the side for cover missed most real
		// corners, so on many spots you started in plain view of the bot
		// and never swung at all (3 Dec 2026). Now: cover straight to the
		// side, else the nearest cover in any direction; this angle first,
		// then the hold's other angles, then up to five other holds. Only
		// if none of those has any cover do you start in the open.
		local start = null;
		for ( local tries = 0; start == null && tries < 6; tries++ )
		{
			if ( tries > 0 )
			{
				local c = NextHold( false );
				if ( c == null ) break;
				hd = c; ens = c.enemies; p = c.p;
				label = Pretty( c.place == "" ? "hold" : c.place );
				extra.hold <- c; extra.holdLeft <- 3; extra.rq <- 0;
			}
			for ( local k = 0; k < ens.len(); k++ )
			{
				local e2 = ens[ ( extra.rq + ens.len() - 1 + k ) % ens.len() ];
				local s2 = HiddenBeside( p, e2 );
				if ( s2 == null ) s2 = CornerNear( p, e2 );
				// You are put on a place a player fits, which can be a few
				// units out of the cover; such a start is no good (4 Dec 2026,
				// play test: Overpass, you started in plain view of the bot).
				if ( s2 != null )
				{
					s2 = SafeStand( s2 );
					local hh = FindHuman();
					local eyeS = s2 + Vector( 0, 0, 70 );
					// The top of his head too (21 Dec 2026, game test: on Dust 2's
					// tunnel stairs his head showed over the top step at the start).
					if ( Clear( eyeS, Head( e2 ), hh ) || Clear( eyeS, e2 + Vector( 0, 0, 68 ), hh ) || Clear( eyeS, e2 + Vector( 0, 0, 36 ), hh ) ) s2 = null;
				}
				if ( s2 != null ) { e = e2; start = s2; extra.rq += k; break; }
			}
		}
		if ( start == null ) { start = p; e = ens[ 0 ]; Log( "swing|no cover near " + label ); }
		list.append( Entry( "static", e, { yaw = Yaw( e, p ) } ) );
		return Arena( label + ", you peek", start, Yaw( start, e ), list, { kind = t } );
	}

	if ( t == "transfer" )
	{
		local k = RandomInt( 0, ens.len() - 1 );
		local e1 = ens[ k ];
		local e2 = ens[ ( k + 1 + RandomInt( 0, ens.len() > 2 ? ens.len() - 2 : 0 ) ) % ens.len() ];
		local dx = e1.x - p.x; local dy = e1.y - p.y;
		local len = sqrt( dx * dx + dy * dy );
		local side = Floor( Vector( e1.x - dy / len * 50, e1.y + dx / len * 50, e1.z ) );
		// Each bot leaves after 8 seconds if not shot, so one out of sight can
		// never hold up the next set; and never two bots inside each other
		// (1 Dec 2026, overnight test).
		// They walk out of cover together where there is cover, so they do
		// not pop up in front of you (3 Dec 2026); an open spot still has
		// them appear there.
		list.append( OutOfCover( e1, p ) );
		if ( side != null && fabs( side.z - e1.z ) < 30 && Flat( side, e1 ) > 40 ) list.append( OutOfCover( side, p ) );
		if ( e2 != e1 && Flat( e2, e1 ) > 60 && ( side == null || Flat( e2, side ) > 60 ) ) list.append( OutOfCover( e2, p ) );
		return Arena( label, p, hd.yaw, list, { kind = t } );
	}

	if ( t == "stoppush" )
	{
		local push = BuildPush( hd );
		if ( push != null ) return push;
	}

	if ( t == "defender" || t == "stoppush" )
	{
		local site = hd.place.find( "A" ) != null ? "A" : ( hd.place.find( "B" ) != null ? "B" : "" );
		local hh = FindHuman();
		local starts = [];
		local ways = [];
		if ( M != null )
			foreach ( r in M.routes )
			{
				if ( r.side == hd.side ) continue;
				if ( site != "" && r.site != site ) continue;
				local raw = FloorPts( r.pts );
				local at = ( raw.len() * ( t == "stoppush" ? 0.5 : 0.45 ) ).tointeger();
				// Start points (3 Dec 2026, tester: bots started in mid air,
				// inside each other and in your view): on the floor with
				// room to stand, out of your sight, and 100 units or more
				// from every other start. Up to four per route, from just
				// before to well after the old start point.
				local got = 0;
				for ( local i = at - 2; i < raw.len() - 1 && got < 4; i++ )
				{
					if ( i < 1 ) continue;
					local q = raw[ i ];
					if ( !Roomy( q ) || Flat( q, p ) < 500 ) continue;
					if ( Clear( p + Vector( 0, 0, 64 ), Head( q ), hh ) || Clear( p + Vector( 0, 0, 64 ), q + Vector( 0, 0, 36 ), hh ) ) continue;
					local apart = true;
					foreach ( o in starts ) if ( Flat( o, q ) < 100 && fabs( o.z - q.z ) < 80 ) apart = false;
					if ( !apart ) continue;
					starts.append( q );
					// The way in from there: the rest of the route, then to
					// the spot you hold (1 Dec 2026).
					local way = raw.slice( i + 1 );
					way.append( p );
					ways.append( way );
					got++;
					i += 1;
				}
			}
		if ( starts.len() == 0 ) foreach ( e in ens ) { local f = Floor( e + Vector( 0, 0, 20 ) ); starts.append( f != null ? f : e ); }
		// Different routes' starts are mixed so the bots come from more
		// than one way.
		local order = [];
		foreach ( i, x in starts ) order.append( i );
		Shuffle( order );
		local n = t == "stoppush" ? 3 : Clamp( arenasDone + 1, 1, 5 );
		for ( local i = 0; i < n; i++ )
		{
			// Each bot its own start; with more bots than starts, a later
			// bot waits until the one before has walked off the spot.
			local k = order[ i % order.len() ];
			local more = {};
			if ( k < ways.len() ) more = { path = ways[ k ], delay = i * 0.6 };
			list.append( Entry( "ai", starts[ k ], more ) );
		}
		if ( t == "stoppush" )
			return Arena( label + ", 1 against 3, use your utility", p, hd.yaw, list, { kind = t, limit = 45.0, surviveWin = true, release = 4.0 } );
		return Arena( label + ", wave " + ( arenasDone + 1 ), p, hd.yaw, list, { kind = t } );
	}

	if ( t == "trade" )
	{
		// 1 Dec 2026: like a real trade. You and your team mate wait behind
		// the same corner, a bot holds the angle round it. Your team mate
		// swings first and is shot; you swing straight after him and trade
		// him before the window shuts. The bot shoots you too, after its
		// reaction time, like a player would.
		local order = [];
		foreach ( i, x in ens ) order.append( i );
		Shuffle( order );
		foreach ( i in order )
		{
			local e = ens[ i ];
			local corner = CornerNear( p, e );
			if ( corner == null ) continue;
			local h = FindHuman();
			// Your team mate waits at the corner and you a step behind him
			// (20 Dec 2026). Before, he had to fit between the corner and
			// the angle, which almost never had room out of the bot's sight,
			// so every Trade in the stand-in test used the old layout with
			// your team mate standing in front of you.
			local mhide = corner;
			local start = null;
			local dx = corner.x - p.x; local dy = corner.y - p.y;
			local dl = sqrt( dx * dx + dy * dy );
			if ( dl < 1 ) continue;
			foreach ( back in [ 60.0, 90.0, 45.0, 120.0 ] )
			{
				local q = Floor( Vector( corner.x + dx / dl * back, corner.y + dy / dl * back, corner.z + 20 ) );
				if ( q == null || fabs( q.z - corner.z ) > 30 || !Roomy( q ) || !Clear( corner + Vector( 0, 0, 36 ), q + Vector( 0, 0, 36 ), h ) ) continue;
				if ( Shows( Head( e ), q, h ) ) continue;
				start = q;
				break;
			}
			if ( start == null ) continue;
			local dx = p.x - start.x; local dy = p.y - start.y;
			local dl = sqrt( dx * dx + dy * dy );
			local mspot = Floor( Vector( p.x + dx / dl * 30, p.y + dy / dl * 30, p.z + 20 ) );
			if ( mspot == null || !Roomy( mspot ) || !Clear( Head( e ), Head( mspot ), h ) ) mspot = p;
			// Your team mate goes after 1.6 to 2.6 seconds (was 0.8 to 1.8) so
			// your gun is out after the refill at the new spot (3 Dec 2026).
			list.append( Entry( "mate", mspot, { hide = mhide, delay = RandomFloat( 1.6, 2.6 ), speed = 250.0 } ) );
			list.append( Entry( "static", e, { yaw = Yaw( e, p ) } ) );
			return Arena( label, start, Yaw( start, p ), list, { kind = t, window = ByLevel( [ 2.2, 1.8, 1.4, 1.1, 0.9 ] ) } );
		}
		// No corner to wait behind: the older layout, your team mate in front.
		// The enemy comes out of cover where any angle has some (3 Dec 2026).
		local e = ens[ RandomInt( 0, ens.len() - 1 ) ];
		local hide = HiddenBeside( e, p );
		for ( local k = 0; hide == null && k < ens.len(); k++ )
		{
			local h2 = HiddenBeside( ens[ k ], p );
			if ( h2 != null ) { e = ens[ k ]; hide = h2; }
		}
		local mid = Floor( Vector( p.x + ( e.x - p.x ) * 0.35, p.y + ( e.y - p.y ) * 0.35, p.z ) );
		if ( mid == null ) mid = p;
		list.append( Entry( "mate", mid, { yaw = Yaw( mid, e ) } ) );
		if ( hide != null ) list.append( Entry( "peek", e, { hide = hide, t = RandomFloat( 2.0, 3.2 ), speed = 245.0 } ) );
		else list.append( Entry( "appear", e, { t = RandomFloat( 2.0, 3.2 ) } ) );
		return Arena( label, p, Yaw( p, e ), list, { kind = t, window = ByLevel( [ 2.2, 1.8, 1.4, 1.0, 0.75 ] ) } );
	}

	if ( t == "pop" )
	{
		local spread = 40.0; local dmin = 400.0; local dmax = 1100.0; local gap = 70.0;
		if ( task.variant == "micro" ) { spread = 14.0; dmin = 650.0; dmax = 1200.0; gap = 45.0; }
		else if ( task.variant == "wide" ) { spread = 85.0; dmin = 300.0; dmax = 900.0; gap = 120.0; }
		local spots = OpenSpots( p, hd.yaw, spread, dmin, dmax, 5, gap );
		if ( spots.len() < 2 ) spots = ens;
		foreach ( s in spots ) list.append( Entry( "appear", s, { t = 0.5, yaw = Yaw( s, p ) } ) );
		return Arena( label + ", round " + ( arenasDone + 1 ), p, hd.yaw, list, { kind = t } );
	}

	if ( t == "aimbotz" || t == "recoil" )
	{
		local spots = t == "aimbotz" ? OpenSpots( p, hd.yaw, 180.0, 250.0, 1200.0, 8, 110.0 ) : OpenSpots( p, hd.yaw, 12.0, 550.0, 900.0, 1, 0.0 );
		if ( spots.len() == 0 ) spots = ens;
		// The Recoil Trainer's target has so much health that no spray can
		// take it down; every hit is counted by CountHits (3 Dec 2026).
		foreach ( s in spots ) list.append( Entry( "appear", s, { t = 0.3, yaw = Yaw( s, p ), hp = t == "recoil" ? 5000 : 0 } ) );
		return Arena( label, p, hd.yaw, list, { kind = t, endless = true } );
	}
	return null;
}

// Stop the Push (1 Dec 2026): three bots wait together out of sight on the
// way into the site you hold. Pro utility for that site goes in first (smokes
// from the NADR lineups, thrown from where the pros threw them), then they push
// in together along the route, a moment apart, with a flash and a molotov
// thrown in as they come. Each bot stops to fight once it sees you. You get one
// of each grenade, not endless ones.
::WU.SegDist <- function( q, a, b )
{
	local dx = b.x - a.x; local dy = b.y - a.y;
	local len = dx * dx + dy * dy;
	local t = len > 0 ? ( ( q.x - a.x ) * dx + ( q.y - a.y ) * dy ) / len : 0.0;
	t = t < 0 ? 0.0 : ( t > 1 ? 1.0 : t );
	local x = a.x + dx * t - q.x; local y = a.y + dy * t - q.y;
	return sqrt( x * x + y * y );
}

// True when a point is within a distance of any of a list of points.
::WU.Near <- function( q, pts, d )
{
	foreach ( x in pts ) if ( Flat( q, x ) < d && fabs( q.z - x.z ) < 200 ) return true;
	return false;
}

// AWP Flick: enemy spots you can see from a hold, 18 to 55 degrees off the
// angle you hold and at a fair distance, from the hold's own list and from
// the map's spots (4 Dec 2026).
::WU.FlickCands <- function( hd )
{
	local out = [];
	local p = hd.p;
	local eye = p + Vector( 0, 0, 64 );
	local all = [];
	foreach ( e in hd.enemies ) all.append( e );
	// The places the other side really played come first, shuffled, so
	// the angles change from go to go instead of the same one or two every
	// time (20 Dec 2026, stand-in test: Dust 2 used one angle all drill).
	local own = [];
	foreach ( q in WalkRows() ) if ( SideOf( q ) != hd.side ) own.append( V( q ) );
	Shuffle( own );
	foreach ( q in own ) all.append( q );
	foreach ( q in SpotsFor( hd.side == "ct" ? "t" : "ct" ) ) all.append( q );
	foreach ( q in all )
	{
		local d = Flat( p, q );
		if ( d < 350 || d > 2200 ) continue;
		local g = Gap( Yaw( p, q ), hd.yaw );
		if ( g < 18.0 || g > 55.0 ) continue;
		if ( !Clear( eye, q + Vector( 0, 0, 50 ), null ) ) continue;
		// Only spots with cover beside them, so the bot walks out instead of
		// appearing in front of you (4 Dec 2026, play test on Dust2: open
		// spots were left out by the spawn sweep and nothing came).
		if ( HiddenBeside( q, p ) == null ) continue;
		out.append( q );
		if ( out.len() >= 10 ) break;
	}
	return out;
}

// Whether a bot of a list already starts on (or right next to) a place.
::WU.TakenBy <- function( list, q )
{
	foreach ( x in list ) if ( Flat( x.spot, q ) < 40 && fabs( x.spot.z - q.z ) < 60 ) return true;
	return false;
}

// Works out the way the enemy comes to the spot you hold.
::WU.BuildPush <- function( hd )
{
	if ( M == null ) return null;
	local p = hd.p;
	local h = FindHuman();
	local eye = p + Vector( 0, 0, 64 );
	// The way in: the enemy route that ends nearest the spot you hold.
	local best = null; local bestD = 1000000000.0;
	foreach ( r in M.routes )
	{
		if ( r.side == hd.side ) continue;
		local d = Flat( V( r.pts[ r.pts.len() - 1 ] ), p );
		if ( d < bestD ) { bestD = d; best = r; }
	}
	if ( best == null || bestD > 1600 ) return null;
	local routes = [ best ];
	foreach ( r in M.routes ) if ( r != best && r.side != hd.side && r.site == best.site ) routes.append( r );

	// Where they wait: far enough back along the route to be out of your sight.
	local ways = [];
	foreach ( r in routes )
	{
		local pts = FloorPts( r.pts );
		local last = pts[ pts.len() - 1 ];
		if ( Flat( last, p ) > 90 && Clear( last + Vector( 0, 0, 40 ), p + Vector( 0, 0, 40 ), h ) )
			pts.append( last + ( p - last ) * ( ( Flat( last, p ) - 80 ) / Flat( last, p ) ) );
		local stage = 0; local walked = 0.0;
		for ( local i = pts.len() - 1; i > 0; i-- )
		{
			walked += Flat( pts[ i ], pts[ i - 1 ] );
			local q = pts[ i - 1 ];
			if ( walked >= 650 && Flat( q, p ) >= 600 && !Clear( eye, Head( q ), h ) && !Clear( eye, q + Vector( 0, 0, 30 ), h ) )
			{
				stage = i - 1;
				break;
			}
		}
		ways.append( { pts = pts, stage = stage } );
		if ( ways.len() >= 2 ) break;
	}
	local list = [];
	local delays = [ 0.0, 0.55, 1.1 ];
	for ( local k = 0; k < 3; k++ )
	{
		// Two routes: a split, two on one and one on the other.
		local w = ( ways.len() > 1 && k == 2 ) ? ways[ 1 ] : ways[ 0 ];
		local back = ( ways.len() > 1 && k == 2 ) ? 0 : k;
		local from = w.stage - back < 0 ? 0 : w.stage - back;
		local path = w.pts.slice( from );
		// Each bot starts on a spot it fits, never in a wall (3 Dec 2026).
		path[ 0 ] = SafeStand( path[ 0 ] );
		// Never on top of another bot of the push: when the route is short
		// all three were given the same first point and stood inside each
		// other (4 Dec 2026, play test). A bot whose start is taken stands
		// beside it instead, across the way they will walk.
		if ( TakenBy( list, path[ 0 ] ) && path.len() > 1 )
		{
			local dx = path[ 1 ].x - path[ 0 ].x, dy = path[ 1 ].y - path[ 0 ].y;
			local len = sqrt( dx * dx + dy * dy );
			if ( len < 1 ) { dx = 1; dy = 0; len = 1; }
			foreach ( off in [ 44, -44, 88, -88 ] )
			{
				local q = Floor( path[ 0 ] + Vector( -dy / len * off, dx / len * off, 30 ) );
				if ( q == null || fabs( q.z - path[ 0 ].z ) > 40 || !Roomy( q ) || TakenBy( list, q ) ) continue;
				if ( !Clear( path[ 0 ] + Vector( 0, 0, 40 ), q + Vector( 0, 0, 40 ), h ) ) continue;
				path[ 0 ] = q;
				break;
			}
		}
		list.append( Entry( "push", path[ 0 ], { path = path, delay = ( ways.len() > 1 && k == 2 ) ? 0.25 : delays[ k ], speed = 215.0 } ) );
	}

	// The utility, from the pro lineups for this map that land where they help.
	local w0 = ways[ 0 ];
	local ap = w0.pts[ w0.stage + ( w0.pts.len() - w0.stage ) * 2 / 3 ];
	local mid = p + ( ap - p ) * 0.5;
	local botSide = botTeam == 2 ? "t" : "ct";
	if ( !( map in ::WU_NADES ) ) DoIncludeScript( "csgo_project/cs_nades_" + map, getroottable() );
	local smokes = []; local flashes = []; local fires = [];
	if ( map in ::WU_NADES )
		foreach ( n in ::WU_NADES[ map ] )
		{
			if ( n.side != botSide || ( n.how != "stand" && n.how != "crouch" && n.how != "jump" ) ) continue;
			// Only utility thrown from where the bots are: smokes from the
			// way they came in, up to where they wait; flashes and molotovs
			// from the way in to the site (1 Dec 2026). Thrown from anywhere
			// else it would not make sense to the player.
			local stand = V( n.stand );
			local from = n.type == "smoke" ? Near( stand, w0.pts.slice( 0, w0.stage + 1 ), 450.0 )
				: Near( stand, w0.pts.slice( w0.stage > 2 ? w0.stage - 2 : 0 ), 350.0 );
			if ( !from ) continue;
			local land = V( n.land );
			local dp = Flat( land, p );
			if ( n.type == "smoke" && dp < 1300 && dp > 150 ) { local s = SegDist( land, p, ap ); if ( s < 350 ) smokes.append( { n = n, s = s, land = land } ); }
			else if ( n.type == "flash" && dp < 900 ) flashes.append( { n = n, s = Flat( land, mid ), land = land } );
			else if ( n.type == "fire" && dp < 520 ) fires.append( { n = n, s = dp, land = land } );
		}
	local bySc = function( x, y ) { return x.s < y.s ? -1 : ( x.s > y.s ? 1 : 0 ); };
	smokes.sort( bySc ); flashes.sort( bySc ); fires.sort( bySc );
	local util = [];
	local took = [];
	foreach ( s in smokes )
	{
		local ok = true;
		foreach ( q in took ) if ( Flat( q, s.land ) < 300 ) ok = false;
		if ( !ok ) continue;
		took.append( s.land );
		util.append( { at = 0.4 + util.len() * 0.45, n = s.n } );
		if ( took.len() >= 2 ) break;
	}
	if ( flashes.len() > 0 ) util.append( { at = 4.5 + 1.2, n = flashes[ 0 ].n } );
	if ( fires.len() > 0 ) util.append( { at = 4.5 + 1.7, n = fires[ 0 ].n } );
	if ( flashes.len() > 1 ) util.append( { at = 4.5 + 2.6, n = flashes[ 1 ].n } );
	local label = Pretty( hd.place == "" ? "hold" : hd.place );
	return Arena( label + ", 1 against 3, they execute", p, hd.yaw, list,
		{ kind = "stoppush", limit = 45.0, surviveWin = true, release = 4.5, utility = util } );
}

// Throws a grenade from a lineup the way the pro did: from the spot, at the
// angle, with the click's strength (the game's own sums for a throw). Used by
// Stop the Push for the bots' utility and by NADR's wu_show.
::WU_NADE_SPAWN <- { smoke = "smokegrenade_projectile", fire = "molotov_projectile", flash = "flashbang_projectile", he = "hegrenade_projectile" };

// Throws a grenade the way the player who made the lineup did.
::WU.ThrowLineup <- function( n )
{
	local stand = V( n.stand );
	local ground = Floor( stand + Vector( 0, 0, 30 ) );
	if ( ground == null ) ground = stand;
	local moving = "start" in n;
	local jump = n.how == "jump" || n.how == "runjump";
	local eye = ground + Vector( 0, 0, ( n.how == "crouch" ? 46.0 : 64.0 ) + ( jump ? 28.0 : 0.0 ) );
	local str = n.click == "left" ? 1.0 : ( n.click == "both" ? 0.5 : 0.0 );
	local ep = n.pitch;
	local tp = ep < 0 ? -10.0 + ep * 80.0 / 90.0 : -10.0 + ep * 100.0 / 90.0;
	local yr = n.yaw / 57.29578; local pr = tp / 57.29578;
	local fwd = Vector( cos( pr ) * cos( yr ), cos( pr ) * sin( yr ), -sin( pr ) );
	local src = eye + Vector( 0, 0, str * 12.0 - 12.0 );
	local f = TraceLine( src, src + fwd * 22.0, null );
	src = src + fwd * ( f < 1.0 ? 22.0 * f - 2.0 : 22.0 );
	local vel = fwd * ( 675.0 * ( 0.3 + 0.7 * str ) );
	local own = Vector( 0, 0, jump ? 211.4 : 0.0 );
	// A jump throw with a key held: the speed the pro had from the key.
	if ( "push" in n ) own = Vector( n.push[ 0 ], n.push[ 1 ], own.z );
	if ( moving )
	{
		local st = V( n.start );
		local d = Flat( st, stand );
		local run = n.how == "walk" ? 130.0 : 245.0;
		if ( d > 1 ) own = Vector( ( stand.x - st.x ) / d * run, ( stand.y - st.y ) / d * run, own.z );
	}
	vel = vel + own * 1.25;
	// A grenade made by a script is never set up to fly, so the game's own
	// ent_create makes it (it needs cheats on, which a routine keeps on), and
	// on the next tick it is moved to the spot, given its speed and armed.
	local cls = ::WU_NADE_SPAWN[ n.type ];
	local before = {};
	local e = null;
	while ( ( e = Entities.FindByClassname( e, cls ) ) != null ) before[ e.entindex() ] <- true;
	pend.append( { cls = cls, src = src, vel = vel, before = before, at = Time(), land = V( n.land ) } );
	SendToConsole( "sv_cheats 1; ent_create " + cls );
	return null;
}

::WU.pend <- [];
::WU.smokes <- [];
::WU.clouds <- [];

// A smoke made by a script flies but never goes off by itself, so once it
// comes to rest the game's own smoke cloud is put there, and the grenade is
// taken away. The clouds (and the player's own smokes once they are out) are
// remembered for 17 seconds, so a bot does not shoot through one (See).
::WU.TrackSmokes <- function()
{
	local now = Time();
	if ( clouds.len() > 0 )
	{
		local keep = [];
		foreach ( c in clouds ) if ( c.until > now ) keep.append( c );
		clouds = keep;
	}
	local h = FindHuman();
	local e = null;
	// Your own smokes only matter where bots could shoot through them.
	while ( task != null && task.type == "stoppush" && ( e = Entities.FindByClassname( e, "smokegrenade_projectile" ) ) != null )
	{
		if ( h == null || e.GetOwner() != h ) continue;
		local id = e.entindex() + "_" + e.GetScriptId();
		if ( !( "own" in extra ) ) extra.own <- {};
		if ( id in extra.own ) continue;
		local v = e.GetVelocity();
		if ( v.Length() < 1.0 ) { extra.own[ id ] <- true; clouds.append( { p = e.GetOrigin() + Vector( 0, 0, 60 ), until = now + 17.0 } ); }
	}
	if ( smokes.len() == 0 ) return;
	local left = [];
	foreach ( m in smokes )
	{
		local gone = m.g == null || !m.g.IsValid();
		local p = gone ? m.land : m.g.GetOrigin();
		if ( !gone )
		{
			if ( ( p - m.last ).Length() < 1.5 ) { if ( m.still < 0 ) m.still = now; }
			else m.still = -1.0;
			m.last = p;
		}
		if ( gone || ( m.still > 0 && now - m.still > 0.3 ) || now - m.at > 7.0 )
		{
			DispatchParticleEffect( "explosion_smokegrenade", p, Vector( 0, 0, 0 ) );
			try { EmitSoundOn( "BaseSmokeEffect.Sound", m.g ); } catch ( err ) {}
			if ( !gone ) m.g.Destroy();
			clouds.append( { p = p + Vector( 0, 0, 60 ), until = now + 17.0 } );
			continue;
		}
		left.append( m );
	}
	smokes = left;
}

// True when a smoke cloud stands between two points.
::WU.Smoked <- function( a, b )
{
	foreach ( c in clouds ) if ( SegDist3( c.p, a, b ) < 120.0 ) return true;
	return false;
}

::WU.SegDist3 <- function( q, a, b )
{
	local d = b - a;
	local len = d.Dot( d );
	local t = len > 0 ? ( q - a ).Dot( d ) / len : 0.0;
	t = t < 0 ? 0.0 : ( t > 1 ? 1.0 : t );
	return ( a + d * t - q ).Length();
}

// The grenades asked for by ThrowLineup, once the game has made them.
::WU.PlaceNades <- function()
{
	if ( pend.len() == 0 ) return;
	local keep = [];
	foreach ( q in pend )
	{
		// The game finishes setting up a new grenade over a tick or two, so
		// it is only moved once it is a few ticks old.
		if ( Time() - q.at < 0.05 ) { keep.append( q ); continue; }
		local g = null; local e = null;
		while ( ( e = Entities.FindByClassname( e, q.cls ) ) != null )
			if ( !( e.entindex() in q.before ) && e.GetOwner() == null ) { g = e; break; }
		if ( g == null ) { if ( Time() - q.at < 1.0 ) keep.append( q ); continue; }
		// What the game sets on a thrown grenade, which ent_create leaves at
		// the defaults: 0.4 of the world's gravity, and how it slides and bounces.
		g.__KeyValueFromFloat( "gravity", 0.4 );
		g.__KeyValueFromFloat( "friction", 0.2 );
		g.__KeyValueFromFloat( "elasticity", 0.45 );
		g.SetOrigin( q.src );
		g.SetVelocity( q.vel );
		EntFireByHandle( g, "InitializeSpawnFromWorld", "", 0.0, null, null );
		if ( task != null && task.type == "nadr" ) CamStart( g );
		if ( q.cls == "smokegrenade_projectile" ) smokes.append( { g = g, land = q.land, at = Time(), last = q.src, still = -1.0, popped = false } );
		foreach ( r in pend ) if ( r != q && r.cls == q.cls ) r.before[ g.entindex() ] <- true;
	}
	pend = keep;
}

