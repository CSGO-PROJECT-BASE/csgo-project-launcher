// ---------------------------------------------------------------------------
// Coming back after a death, and Walking Deathmatch (20 Dec 2026, staff
// meeting: "walking deathmatch where bots spawn around you in places that
// people usually play from match demos, unlimited ammo, vis check for respawns
// if player dies").
//
// You walk the map with a gun that never runs dry. Bots come up round you on
// the places real players stood in our own match recordings and at the Paris
// Major (cs_walk_<map>.nut, made by tools/generate_walk_spots.py), more of them
// ahead of you than behind. A bot never appears, or is taken away, where you
// can see it. About two in three hold the place, the rest come looking for you.

// The places on this map, each { p, yaw, w, at, fit }. A map we have no
// recordings of uses its own list of spots, or its hiding places.
::WU.WalkSpots <- function()
{
	if ( "walkSpots" in extra ) return extra.walkSpots;
	local list = [];
	if ( !( map in ::WU_WALK ) )
		DoIncludeScript( "csgo_project/cs_walk_" + map, getroottable() );
	local real = map in ::WU_WALK && ::WU_WALK[ map ].len() > 0;
	if ( real )
	{
		foreach ( q in ::WU_WALK[ map ] )
			list.append( { p = V( q ), yaw = q[ 3 ].tofloat(), w = q[ 4 ], at = -100.0, fit = null } );
	}
	else if ( M != null )
	{
		local raw = [];
		foreach ( q in M.spots.t ) raw.append( q );
		foreach ( q in M.spots.ct ) raw.append( q );
		if ( raw.len() < 40 ) foreach ( q in M.hides ) raw.append( q );
		foreach ( q in raw )
			list.append( { p = V( q ), yaw = null, w = 2, at = -100.0, fit = null } );
	}
	extra.walkSpots <- list;
	Log( "walk|places|" + list.len() + "|" + ( real ? "recordings" : "map" ) );
	return list;
}

// Whether a whole player fits on a place, worked out once. People stand right
// against walls, so it may be moved a hand's width off one.
::WU.WalkFit <- function( s )
{
	if ( s.fit != null ) return s.fit;
	local h = FindHuman();
	s.fit = false;
	local f = FloorBy( s.p + Vector( 0, 0, 20 ), h );
	if ( f == null || fabs( f.z - s.p.z ) > 40 ) return false;
	if ( Fits( f, h ) ) { s.p = f; s.fit = true; return true; }
	foreach ( d in [ 6.0, 14.0 ] )
		for ( local a = 0; a < 360; a += 45 )
		{
			local r = a / 57.29578;
			local q = FloorBy( Vector( f.x + cos( r ) * d, f.y + sin( r ) * d, f.z + 20 ), h );
			if ( q == null || fabs( q.z - f.z ) > 20 || !Fits( q, h ) ) continue;
			s.p = q;
			s.fit = true;
			return true;
		}
	return false;
}

// Whether any of a player standing at a point shows from an eye: head, waist,
// both sides from shin to shoulder, and feet. One line to the head let a
// shoulder through.
::WU.Shows <- function( eye, f, ignore )
{
	if ( SeeLine( eye, f + Vector( 0, 0, 64 ), ignore ) ) return true;
	if ( SeeLine( eye, f + Vector( 0, 0, 36 ), ignore ) ) return true;
	local dx = f.x - eye.x; local dy = f.y - eye.y;
	local len = sqrt( dx * dx + dy * dy );
	if ( len > 1 )
	{
		local sx = -dy / len * 17.0; local sy = dx / len * 17.0;
		foreach ( z in [ 66.0, 46.0, 18.0 ] )
		{
			if ( SeeLine( eye, f + Vector( sx, sy, z ), ignore ) ) return true;
			if ( SeeLine( eye, f + Vector( -sx, -sy, z ), ignore ) ) return true;
		}
	}
	return SeeLine( eye, f + Vector( 0, 0, 8 ), ignore );
}

// A line you can see along. Glass, wire fences and the invisible clip walls
// that keep players off roofs stop a script's line trace but not your eyes,
// so bots came up in view behind them (20 Dec 2026, code review: Train 18,
// Vertigo 17 in about 180 places; most were clip walls, tens of units thick,
// on Train and Vertigo). One thing in the way is passed from each end:
// - a clip box from the map file (cs_walk_<map>.nut, WU_CLIP; only plain
//   boxes that no wall reaches into), or
// - a sheet under 8 units thick, measured by looking back at it from 10 units
//   past where the line hit it.
// What lies between is then traced from the open side. A trace that starts
// inside a wall passes out of it in the game, so every check that decides
// "you can see it" starts from a point known to be in open air.
::WU.SeeLine <- function( a, b, ignore )
{
	local f = TraceLine( a, b, ignore );
	if ( f > 0.985 ) return true;
	local d = b - a;
	local len = d.Length();
	if ( len < 1 ) return true;
	local u = d * ( 1.0 / len );
	local e = Past( a + d * f, u, ignore );
	if ( e == null ) return false;
	if ( ( e - a ).Length() >= len ) return true;
	local rest = ( e - b ).Length();
	local g = TraceLine( b, e, ignore );
	if ( rest * ( 1.0 - g ) < 1.0 ) return true;
	local e2 = Past( b + ( e - b ) * g, u * -1.0, ignore );
	if ( e2 == null ) return false;
	if ( ( e2 - a ).Length() <= ( e - a ).Length() ) return true;
	local gap = ( e2 - e ).Length();
	return gap * ( 1.0 - TraceLine( e, e2, ignore ) ) < 1.0 && gap * ( 1.0 - TraceLine( e2, e, ignore ) ) < 1.0;
}

// Where a line that hit something at "hit", going along u, comes out on the
// other side of it, if it is glass, a fence or a clip box; null for a wall.
::WU.Past <- function( hit, u, ignore )
{
	local x = ClipExit( hit, u );
	if ( x != null ) return x;
	local past = hit + u * 10.0;
	local thick = 10.0 * ( 1.0 - TraceLine( past, hit, ignore ) );
	if ( thick < 0.5 || thick > 8.0 ) return null;
	return hit + u * ( thick + 2.0 );
}

// The clip boxes of this map, sorted into squares of 256 units. Each entry
// is where its box starts in WU_CLIP[ map ] (see tools/generate_clip_boxes.py).
::WU.ClipGrid <- function()
{
	if ( map in ::WU_CLIP_GRID ) return ::WU_CLIP_GRID[ map ];
	local grid = {};
	::WU_CLIP_GRID[ map ] <- grid;
	WalkRows();
	if ( !( map in ::WU_CLIP ) ) return grid;
	local c = ::WU_CLIP[ map ];
	local i = 0;
	while ( i + 6 < c.len() )
	{
		local x0 = floor( c[ i ] / 256.0 ).tointeger(), x1 = floor( c[ i + 3 ] / 256.0 ).tointeger();
		local y0 = floor( c[ i + 1 ] / 256.0 ).tointeger(), y1 = floor( c[ i + 4 ] / 256.0 ).tointeger();
		for ( local gx = x0; gx <= x1; gx++ )
			for ( local gy = y0; gy <= y1; gy++ )
			{
				local k = gx + "," + gy;
				if ( !( k in grid ) ) grid[ k ] <- [];
				grid[ k ].append( i );
			}
		i += 7 + 6 * c[ i + 6 ];
	}
	return grid;
}

// Where a line along u leaves the box at c[ i ] (from 0 to tout along u), or
// -1 when it does not go into that box right at p.
::WU.BoxOut <- function( c, i, p, u, near )
{
	local tin = -9999.0, tout = 9999.0;
	foreach ( j, w in [ p.x, p.y, p.z ] )
	{
		local v = j == 0 ? u.x : ( j == 1 ? u.y : u.z );
		local lo = c[ i + j ] - w, hi = c[ i + j + 3 ] - w;
		if ( fabs( v ) < 0.000001 )
		{
			if ( lo > near || hi < -near ) return -1.0;
			continue;
		}
		local t1 = lo / v, t2 = hi / v;
		if ( t1 > t2 ) { local t = t1; t1 = t2; t2 = t; }
		if ( t1 > tin ) tin = t1;
		if ( t2 < tout ) tout = t2;
	}
	if ( tout <= tin || tin > near || tout < 0 ) return -1.0;
	return tout;
}

// If the line along u goes into clip boxes right where it hit, the point just
// past the last of them; null when it does not, or when a wall, glass or
// fence inside a box stands in the way.
::WU.ClipExit <- function( hit, u )
{
	local grid = ClipGrid();
	if ( grid.len() == 0 ) return null;
	local c = ::WU_CLIP[ map ];
	local p = hit;
	local went = false;
	for ( local n = 0; n < 4; n++ )
	{
		local k = floor( p.x / 256.0 ).tointeger() + "," + floor( p.y / 256.0 ).tointeger();
		if ( !( k in grid ) ) break;
		local best = -1.0;
		local bi = -1;
		foreach ( i in grid[ k ] )
		{
			local t = BoxOut( c, i, p, u, 2.0 );
			if ( t > best ) { best = t; bi = i; }
		}
		if ( bi < 0 || best > 1500.0 ) break;
		for ( local w = 0; w < c[ bi + 6 ]; w++ )
			if ( BoxOut( c, bi + 7 + 6 * w, p, u, 0.0 ) >= 0 ) return null;
		p = p + u * ( best + 2.0 );
		went = true;
	}
	return went ? p : null;
}

// Whether anybody alive stands within a distance of a point.
::WU.Crowded <- function( p, d, but )
{
	local h = FindHuman();
	if ( h != null && h != but && h.GetHealth() > 0 && Flat( h.GetOrigin(), p ) < d ) return true;
	foreach ( b in Bots() )
		if ( b != but && b.GetHealth() > 0 && b.GetTeam() >= 2 && Flat( b.GetOrigin(), p ) < d && fabs( b.GetOrigin().z - p.z ) < 100 ) return true;
	return false;
}

// After a death: a place no bot can see, away from where you died and from
// every bot. The game's own random spawn only picks from its spawn points and
// could put you in a bot's view (Bot Deathmatch and Streak Ladder too). If
// every place tried is in somebody's view, the one the fewest can see is used
// and those bots are moved out of sight. Nobody fires for the first moment.
::WU.ComeBack <- function( h, now )
{
	local spots = WalkSpots();
	local bots = [];
	foreach ( b in EnemyBots() ) if ( b.GetHealth() > 0 ) bots.append( b );
	local from = "diedAt" in extra ? extra.diedAt : null;
	local order = [];
	foreach ( i, s in spots ) order.append( i );
	Shuffle( order );
	local best = null; local bestN = 99; local tries = 0;
	foreach ( i in order )
	{
		local s = spots[ i ];
		if ( from != null && Flat( s.p, from ) < 600 ) continue;
		if ( Crowded( s.p, 450.0, h ) ) continue;
		if ( !WalkFit( s ) ) continue;
		// Head and waist first, which is cheap, then the whole body only for
		// a place that passes (20 Dec 2026, review: on Lake, with 15 bots,
		// one comeback could make 2,700 sight lines in one moment).
		local n = 0;
		foreach ( b in bots )
		{
			local be = Eye( b );
			if ( SeeLine( be, s.p + Vector( 0, 0, 64 ), b ) || SeeLine( be, s.p + Vector( 0, 0, 36 ), b ) ) n++;
			if ( n >= bestN ) break;
		}
		if ( n == 0 )
			foreach ( b in bots )
				if ( Shows( Eye( b ), s.p, b ) ) { n = 1; break; }
		tries++;
		if ( n < bestN ) { best = s; bestN = n; }
		if ( bestN == 0 || tries >= 14 ) break;
	}
	extra.safeUntil <- now + 1.2;
	if ( best == null ) { Log( "back|no place|" + spots.len() ); return; }
	best.at = now;
	local yaw = best.yaw == null ? RandomFloat( 0.0, 359.0 ) : best.yaw;
	PutHuman( best.p, yaw, 0 );
	local moved = 0;
	if ( bestN > 0 )
	{
		local eye = best.p + Vector( 0, 0, 64 );
		foreach ( b in bots )
		{
			if ( !Shows( Eye( b ), best.p, b ) ) continue;
			local s = WalkPick( best.p, eye, eye, yaw, 600.0, 4000.0, now, 20 );
			if ( s == null ) continue;
			WalkSend( b, s, now );
			moved++;
		}
	}
	Log( "back|" + bestN + " in view|" + moved + " moved|" + tries + " tried" );
}

// A place for a bot: free, not used in the last ten seconds, far enough and
// near enough, where none of it shows from your eyes or from where you will be
// in a moment. Popular places and the way you are going come up more often.
::WU.WalkPick <- function( pos, eye, ahead, going, near, far, now, most )
{
	local h = FindHuman();
	local cands = [];
	local total = 0.0;
	foreach ( s in WalkSpots() )
	{
		if ( s.fit == false || now - s.at < 10.0 ) continue;
		local d = Flat( s.p, pos );
		if ( d < near || d > far ) continue;
		local w = s.w.tofloat();
		local off = Gap( Yaw( pos, s.p ), going );
		if ( off < 70.0 ) w *= 2.5;
		else if ( off > 120.0 ) w *= 0.5;
		// Another floor is a long walk away, however close it looks.
		if ( fabs( s.p.z - pos.z ) > 200.0 ) w *= 0.4;
		total += w;
		cands.append( [ s, w ] );
	}
	for ( local k = 0; k < most && cands.len() > 0; k++ )
	{
		local at = RandomFloat( 0.0, total );
		local i = 0;
		while ( i < cands.len() - 1 && at > cands[ i ][ 1 ] ) { at -= cands[ i ][ 1 ]; i++; }
		local s = cands[ i ][ 0 ];
		total -= cands[ i ][ 1 ];
		cands.remove( i );
		if ( Crowded( s.p, 160.0, null ) || !WalkFit( s ) ) continue;
		// Through the player, like every other check (20 Dec 2026, review).
		if ( Shows( eye, s.p, h ) || Shows( ahead, s.p, h ) ) continue;
		return s;
	}
	return null;
}

// Puts a bot on its place. In Bot Deathmatch and Streak Ladder it just plays
// on from there.
::WU.WalkSend <- function( b, s, now )
{
	local h = FindHuman();
	local yaw = s.yaw != null ? s.yaw : Yaw( s.p, h.GetOrigin() );
	s.at = now;
	Put( b, s.p, yaw );
	if ( task.type != "walkdm" ) return;
	b.SetHealth( 100 );
	local rec = { ent = b, at = now, seen = now, spot = s.p, hr = null };
	if ( "BB" in getroottable() )
	{
		::BB.Release( b );
		if ( RandomInt( 0, 2 ) > 0 ) rec.hr = ::BB.Hold( b, s.p, yaw );
	}
	extra.walk[ b.entindex() ] <- rec;
}

// One step of the deathmatch where bots walk where people really walk.
::WU.StepWalk <- function( now )
{
	local h = FindHuman();
	if ( h == null ) return;
	if ( !( "walk" in extra ) )
	{
		extra.walk <- {};
		extra.walkAt <- now;
		// You start where people play too, not in a spawn.
		if ( h.GetHealth() > 0 ) ComeBack( h, now );
	}
	StepDm( now );
	if ( h.GetHealth() <= 0 ) return;
	local pos = h.GetOrigin();
	local eye = Eye( h );
	local v = h.GetVelocity();
	local speed = sqrt( v.x * v.x + v.y * v.y );
	local going = speed > 60.0 ? atan2( v.y, v.x ) * 57.29578 : ViewYaw( h );
	// Where you will be in a little over half a second, so nobody appears just
	// round the corner you are stepping out of.
	local ahead = eye + Vector( v.x * 0.6, v.y * 0.6, 0 );
	if ( !Clear( eye, ahead, h ) ) ahead = eye;
	foreach ( b in EnemyBots() )
	{
		local id = b.entindex();
		if ( b.GetHealth() <= 0 )
		{
			// The game brings it back by itself; it plays on alone from there
			// until it has a new place, instead of standing about.
			if ( id in extra.walk ) { delete extra.walk[ id ]; if ( "BB" in getroottable() ) ::BB.Release( b ); }
			continue;
		}
		local r = id in extra.walk ? extra.walk[ id ] : null;
		if ( r != null && r.ent != b ) r = null;
		if ( r != null )
		{
			if ( id in extra.seen && extra.seen[ id ] >= 0 ) { r.seen = now; continue; }
			local d = Flat( b.GetOrigin(), pos );
			// One that holds a place looks the way people looked from it, and
			// turns to you once you are near, as if it heard you.
			if ( r.hr != null && r.hr.ent == b && r.hr.kind == "hold" && d < 1100 && d > 30 ) r.hr.yaw = Yaw( r.spot, pos );
			local quiet = now - r.seen;
			local behind = Gap( Yaw( pos, b.GetOrigin() ), going ) > 100.0;
			if ( !( ( d > 2300 && quiet > 2.0 ) || ( d > 1200 && behind && quiet > 6.0 ) || quiet > 20.0 ) ) continue;
		}
		// One bot a step at most, so the sight lines never pile up.
		if ( now < extra.walkAt ) continue;
		// Never taken away in front of you either.
		if ( Shows( eye, b.GetOrigin(), h ) ) continue;
		extra.walkAt = now + 0.15;
		local s = WalkPick( pos, eye, ahead, going, 450.0, 1500.0, now, 4 );
		if ( s == null ) s = WalkPick( pos, eye, ahead, going, 450.0, 2300.0, now, 4 );
		if ( s == null ) { extra.walkAt = now + 0.4; continue; }
		WalkSend( b, s, now );
	}
}

