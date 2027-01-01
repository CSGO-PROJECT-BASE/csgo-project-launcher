// ---------------------------------------------------------------------------
// Choosing where things go.

// The last "no routes for this side" chat line, so it is said once per drill.
::WU.noSideSaid <- "";

// The routes that suit the drill: its side and, when set, its site.
::WU.Routes <- function()
{
	local list = [];
	// Your own route (22 Dec 2026): a movement you recorded (!start, !finish,
	// !name) picked for this drill on the Warm-up page. It is walked like a
	// map route, and the bots go on the usual spots along it.
	local own = OwnRoute();
	if ( own != null ) { list.append( own ); return list; }
	if ( M == null ) return list;
	local want = task.type == "retake" ? "ct" : extra.side;
	// the owner's own prefire routes come first (22 Dec 2026,
	// cs_prefire_<map>.nut): each has the enemy spots he marked ("bots").
	if ( task.type == "prefire" && "prefire" in M )
		foreach ( r in M.prefire )
		{
			if ( want != "" && r.side != want ) continue;
			if ( ( task.variant == "A" || task.variant == "B" ) && r.site != task.variant ) continue;
			list.append( r );
		}
	foreach ( r in M.routes )
	{
		if ( task.type == "retake" && r.side != "ct" ) continue;
		if ( task.type != "retake" && want != "" && r.side != want ) continue;
		if ( task.variant == "A" || task.variant == "B" )
			if ( r.site != task.variant ) continue;
		list.append( r );
	}
	if ( list.len() == 0 )
	{
		// 23 Dec 2026: nothing for this side and site. The same side's other
		// site comes first, then the other side, and the player is told once
		// per drill which routes really play.
		local side = want == "t" ? "T" : "CT";
		local other = want == "t" ? "CT" : "T";
		local line = "";
		if ( want != "" )
		{
			// the owner's own routes first, as above, then the made ones.
			if ( task.type == "prefire" && "prefire" in M )
				foreach ( r in M.prefire ) if ( r.side == want ) list.append( r );
			foreach ( r in M.routes ) if ( r.side == want ) list.append( r );
		}
		if ( list.len() > 0 )
		{
			// Name the other site; an own route with no site keeps it general.
			local to = task.variant == "A" ? "B" : "A";
			line = "This map has no " + side + " routes to " + task.variant + ", so you are playing " + side + " routes to " + to + ".";
		}
		else
		{
			foreach ( r in M.routes ) list.append( r );
			if ( want != "" && list.len() > 0 )
				line = "This map has no " + side + " routes yet, so you are playing " + other + " routes.";
		}
		local key = task.map + "|" + want + "|" + task.variant + "|" + task.type;
		if ( line != "" && ::WU.noSideSaid != key )
		{
			::WU.noSideSaid <- key;
			Say( line );
		}
	}
	return list;
}

// The k-th route to play (22 Dec 2026): a new random order every start (see
// OrderAt). the owner's own prefire routes, which Routes() puts at the front,
// still come first in every round, in their own random order, then the rest.
::WU.RouteAt <- function( routes, k )
{
	local n = routes.len();
	local own = 0;
	foreach ( r in routes ) if ( "bots" in r ) own++;
	if ( own == 0 || own == n ) return routes[ OrderAt( "routes", n, k ) ];
	local round = k / n; local pos = k % n;
	if ( pos < own ) return routes[ OrderAt( "own routes", own, round * own + pos ) ];
	return routes[ own + OrderAt( "routes", n - own, round * ( n - own ) + pos - own ) ];
}

// The spots the defenders of a route stand on.
::WU.SpotsFor <- function( side )
{
	local list = [];
	if ( M == null ) return list;
	local raw = side == "t" ? M.spots.t : M.spots.ct;
	// A map the Major did not play (Dust 2): the places that side really
	// stood in our own players' recordings, before the nav file's hiding
	// spots, which are often corners nobody plays (20 Dec 2026, stand-in
	// test: only 57% of Dust 2's bots stood near a place people play).
	if ( raw.len() < 12 )
	{
		local own = [];
		foreach ( q in WalkRows() ) if ( SideOf( q ) == side || SideOf( q ) == "" ) own.append( q );
		raw = own.len() >= 12 ? own : M.hides;
	}
	foreach ( q in raw ) list.append( V( q ) );
	return list;
}

// The places people really played on this map (cs_walk_<map>.nut), each
// [ x, y, z, the way they looked, how much (1 to 9), which side (0 T to 9 CT) ].
::WU.WalkRows <- function()
{
	if ( !( map in ::WU_WALK ) ) DoIncludeScript( "csgo_project/cs_walk_" + map, getroottable() );
	return map in ::WU_WALK ? ::WU_WALK[ map ] : [];
}

// "t", "ct" or "" for a place both sides used.
::WU.SideOf <- function( q )
{
	if ( q.len() < 6 ) return "";
	return q[ 5 ] <= 2 ? "t" : ( q[ 5 ] >= 7 ? "ct" : "" );
}

// Holds made from the places people really played (20 Dec 2026), for a map
// whose own list is thin: Dust 2 had 11 holds made from hiding spots, and no
// AWP spots at all, so AWP Flick used one spot and one angle all drill long.
// The most used places of your side, facing the way people looked from them.
// The enemies are worked out when a hold is first used (WalkEnemies).
::WU.WalkHolds <- function( side, awp )
{
	local rows = [];
	foreach ( q in WalkRows() ) if ( SideOf( q ) == side ) rows.append( q );
	rows.sort( function( a, b ) { return b[ 4 ] - a[ 4 ]; } );
	local out = [];
	foreach ( q in rows )
	{
		out.append( { side = side, place = "", p = [ q[ 0 ], q[ 1 ], q[ 2 ] ], yaw = q[ 3 ].tofloat(), enemies = null, awp = awp } );
		if ( out.len() >= 30 ) break;
	}
	return out;
}

// The other side's places you can see from a hold, in front of you: 400 to
// 2,600 units away, and 900 or more for an AWP hold.
::WU.WalkEnemies <- function( hd )
{
	local p = V( hd.p );
	local eye = p + Vector( 0, 0, 64 );
	local h = FindHuman();
	local out = [];
	local near = hd.awp ? 900.0 : 400.0;
	local far = hd.awp ? 2600.0 : 1800.0;
	foreach ( q in WalkRows() )
	{
		if ( SideOf( q ) == hd.side ) continue;
		local v = V( q );
		local d = Flat( p, v );
		if ( d < near || d > far || Gap( Yaw( p, v ), hd.yaw ) > 60.0 || fabs( v.z - p.z ) > 300 ) continue;
		if ( Clear( eye, Head( v ), h ) ) out.append( q );
		if ( out.len() >= 10 ) break;
	}
	hd.enemies = out;
	if ( hd.place == "" ) hd.place = hd.awp ? "AWP spot" : "hold";
}

// Whether a bot at s is in plain view from route point p (23 Dec 2026, prefire
// walk on Dust 2: the last bot on "via Upper Tunnel" was in view only through a
// gap a few units wide at the very end, so a player standing a step off the line
// never saw it and the route waited for it). The same test the drill uses while
// you play (See), from the point and from at least 2 of the 4 places a step
// (24 units) to each side of it, so a spot seen only through a pinhole is not used.
::WU.SeenWell <- function( p, s, h )
{
	local head = Head( s );
	local eye = p + Vector( 0, 0, 64 );
	if ( !See( eye, head, h ) ) return false;
	local n = 0;
	foreach ( o in [ Vector( 24, 0, 0 ), Vector( -24, 0, 0 ), Vector( 0, 24, 0 ), Vector( 0, -24, 0 ) ] )
		if ( See( eye + o, head, h ) && ++n >= 2 ) return true;
	return false;
}

// Spots visible from the route piece, each with the first point it is seen from.
// maxd: how far from the line a bot may be seen (Prefires and the other walk
// modes use 800, so bots sit on the close angles, not across the map).
// even: pick the spots spread along the whole route, not the first ones.
// minAt: skip spots the player can already see from the start (1 Dec 2026).
::WU.SpotsAlong <- function( pts, side, limit, gap = 220.0, maxd = 1150.0, even = false, minAt = 0 )
{
	local found = [];
	SpotsScan( pts, side, maxd, minAt, 0, 999999, found );
	return SpotsKeep( found, gap, limit, even );
}
// SpotsAlong in two parts (23 Dec 2026): the scan, which can be done a few
// candidates at a time (from, to) with the same result, and the pick. The
// saved spots tool (tools/warmup_game/lines_game.nut) scans a long route over
// several calls, as one call on Cobble went over the game's script time limit.
// Returns how many candidates there are.
::WU.SpotsScan <- function( pts, side, maxd, minAt, from, to, found )
{
	local cands = SpotsFor( side );
	local h = FindHuman();
	for ( local c = from; c < to && c < cands.len(); c++ )
	{
		local raw = cands[ c ];
		// The cheap check first (code sweep, 1 Dec 2026): a spot nowhere near
		// the line, or right on it, is dropped before any trace is made. Most
		// of a map's spots are far from any one route, and every spot kept
		// costs six traces to put on the floor and check for room. The result
		// is the same as before.
		local nearFlat = false;
		local tooClose = false;
		foreach ( p in pts )
		{
			local d = Flat( p, raw );
			if ( d < 110 ) { tooClose = true; break; }
			if ( d < maxd ) nearFlat = true;
		}
		if ( !nearFlat || tooClose ) continue;
		// On the floor, with room to stand (1 Dec 2026).
		local s = Floor( raw + Vector( 0, 0, 20 ) );
		if ( s == null || fabs( s.z - raw.z ) > 40 || !Roomy( s ) ) continue;
		local near = false;
		foreach ( p in pts )
			if ( Flat( p, s ) < maxd && fabs( p.z - s.z ) < 220 ) { near = true; break; }
		if ( !near ) continue;
		for ( local i = 0; i < pts.len(); i++ )
		{
			local p = pts[ i ];
			local d = Flat( p, s );
			if ( d < 140 ) continue;
			if ( !SeenWell( p, s, h ) ) continue;
			// The first point it is seen from: too far, or seen from the
			// start, and it is no good for this route.
			if ( d <= maxd && i >= minAt ) found.append( { p = s, at = i } );
			break;
		}
	}
	return cands.len();
}
// A scan done earlier (raw[ maxd ], from the saved spots tool), as a fresh
// copy, or a whole scan now.
::WU.RawScan <- function( pts, side, maxd, raw )
{
	local out = [];
	if ( raw != null && maxd in raw ) { foreach ( f in raw[ maxd ] ) out.append( { p = f.p, at = f.at } ); return out; }
	SpotsScan( pts, side, maxd, 1, 0, 999999, out );
	return out;
}
// Keeps only spots that are far enough from each other.
::WU.SpotsKeep <- function( found, gap, limit, even )
{
	found.sort( function( a, b ) { return a.at - b.at; } );
	local keep = [];
	foreach ( f in found )
	{
		local ok = true;
		foreach ( k in keep ) if ( Flat( k.p, f.p ) < gap ) ok = false;
		if ( ok ) keep.append( f );
		if ( !even && keep.len() >= limit ) break;
	}
	if ( even && keep.len() > limit )
	{
		local pick = [];
		for ( local i = 0; i < limit; i++ )
			pick.append( keep[ limit > 1 ? ( i * ( keep.len() - 1 ) / ( limit - 1 ) ) : 0 ] );
		keep = pick;
	}
	return keep;
}

// The enemy spots the owner marked on one of his own prefire routes (22 Dec
// 2026). Each is put on the floor and faces the first point of the line it is
// seen from, as SpotsAlong does; one never seen faces the nearest point. They
// are all used, in the order the player comes to them.
::WU.FixedSpots <- function( pts, bots )
{
	local h = FindHuman();
	local out = [];
	foreach ( raw in bots )
	{
		local v = V( raw );
		local s = Floor( v + Vector( 0, 0, 20 ) );
		if ( s == null || fabs( s.z - v.z ) > 40 ) s = v;
		local at = -1; local thin = -1; local near = 0; local best = 999999999.0;
		for ( local i = 0; i < pts.len(); i++ )
		{
			local d = Flat( pts[ i ], s );
			if ( d < best ) { best = d; near = i; }
			if ( at < 0 && d >= 140 && SeenWell( pts[ i ], s, h ) ) at = i;
			// Seen only through a gap: still faces where it is seen from (23 Dec 2026).
			if ( thin < 0 && d >= 140 && Clear( pts[ i ] + Vector( 0, 0, 64 ), Head( s ), h ) ) thin = i;
		}
		out.append( { p = s, at = at >= 0 ? at : ( thin >= 0 ? thin : near ) } );
	}
	out.sort( function( a, b ) { return a.at - b.at; } );
	return out;
}

// the owner's own routes with extra spots (23 Dec 2026, Q165, the owner said yes).
// Every spot he marked stays exactly where it is (FixedSpots); real spots are
// only added: first one in each stretch longer than PREFIRE_GAP with nothing
// coming into view (the most used spot nearest the middle of it), then the
// common angles near his line with no spot of his close by, most used first,
// up to PREFIRE_MOST in all. Worked out before the update in the game and
// saved (cs_lines_<map>.nut, route "own:<name>"); without a saved list the
// route plays his spots only, as before.
::WU.OwnLine <- function( pts, side, bots, raw = null )
{
	local found = FixedSpots( pts, bots );
	local wide = SpotsKeep( RawScan( pts, side, 1500.0, raw ), 150.0, 60, false );
	local rows = WalkRows();
	foreach ( f in wide )
	{
		f.w <- 0;
		foreach ( q in rows ) if ( q[ 4 ] > f.w && fabs( q[ 2 ] - f.p.z ) < 80 && Flat( V( q ), f.p ) < 130 ) f.w = q[ 4 ];
	}
	local along = Along( pts );
	local clash = function( list, c ) { foreach ( f in list ) if ( ::WU.Flat( f.p, c.p ) < 220 && fabs( f.p.z - c.p.z ) < 100 ) return true; return false; };
	for ( local n = 0; n < 12 && found.len() < PREFIRE_MOST; n++ )
	{
		found.sort( function( a, b ) { return a.at - b.at; } );
		local best = -1; local bestGap = PREFIRE_GAP;
		for ( local i = 1; i < found.len(); i++ )
		{
			local g = along[ found[ i ].at ] - along[ found[ i - 1 ].at ];
			if ( g > bestGap ) { bestGap = g; best = i; }
		}
		if ( best < 0 ) break;
		local lo = along[ found[ best - 1 ].at ]; local hi = along[ found[ best ].at ]; local mid = ( lo + hi ) * 0.5;
		local pick = null; local score = -1.0;
		foreach ( c in wide )
		{
			local d = along[ c.at ];
			if ( d <= lo + 150.0 || d >= hi - 150.0 || clash( found, c ) ) continue;
			local sc = c.w * 1.0 + 1000.0 - fabs( d - mid );
			if ( sc > score ) { score = sc; pick = c; }
		}
		if ( pick == null ) break;
		found.append( pick );
	}
	local spare = [];
	foreach ( c in wide )
		if ( c.w > 0 && !clash( found, c ) && Flat( c.p, pts[ c.at ] ) <= 800 ) spare.append( c );
	spare.sort( function( a, b ) { return b.w - a.w; } );
	foreach ( c in spare )
	{
		if ( found.len() >= PREFIRE_MOST ) break;
		if ( !clash( found, c ) ) found.append( c );
	}
	local out = [];
	foreach ( f in found ) out.append( { p = f.p, at = f.at } );
	out.sort( function( a, b ) { return a.at - b.at; } );
	return out;
}
::WU.OwnFor <- function( r, pts, side )
{
	local saved = SavedLine( r, side, "own:" + r.name );
	return saved != null ? saved : FixedSpots( pts, r.bots );
}

// Crossfires along a route (3 Dec 2026): pairs of spots that both see the
// same point of the line from directions at least 45 degrees apart (and not
// facing each other across it), a short way apart along the route from the
// last pair. Each spot keeps its own first sighting.
::WU.Crossfires <- function( pts, side, limit )
{
	local cands = SpotsAlong( pts, side, 40, 150.0, 1000.0, false, 1 );
	local h = FindHuman();
	local want = Clamp( limit / 2, 2, 5 );
	// Every pair that makes a crossfire, then a random few of them that do
	// not overlap (20 Dec 2026, stand-in test: the first pairs along the
	// route were always taken, so 10 of 15 goes on Mirage were the same).
	local pairs = [];
	for ( local i = 0; i < cands.len(); i++ )
		for ( local j = i + 1; j < cands.len(); j++ )
		{
			local f = cands[ i ]; local g = cands[ j ];
			if ( g.at - f.at > 3 ) break;
			local x = g.at;
			if ( !Clear( pts[ x ] + Vector( 0, 0, 64 ), Head( f.p ), h ) ) continue;
			local gap = Gap( Yaw( pts[ x ], f.p ), Yaw( pts[ x ], g.p ) );
			if ( gap < 45.0 || gap > 150.0 || Flat( f.p, g.p ) < 250 ) continue;
			pairs.append( [ i, j, x ] );
		}
	Shuffle( pairs );
	local out = [];
	local used = {};
	local xs = [];
	foreach ( q in pairs )
	{
		if ( out.len() >= want * 2 ) break;
		if ( q[ 0 ] in used || q[ 1 ] in used ) continue;
		local apart = true;
		foreach ( x in xs ) if ( abs( x - q[ 2 ] ) < 3 ) apart = false;
		if ( !apart ) continue;
		used[ q[ 0 ] ] <- true; used[ q[ 1 ] ] <- true;
		xs.append( q[ 2 ] );
		out.append( cands[ q[ 0 ] ] );
		out.append( cands[ q[ 1 ] ] );
	}
	out.sort( function( a, b ) { return a.at - b.at; } );
	return out;
}

// Prefires (20 Dec 2026): the spots people really hold most along the route,
// one or two in each stretch of it, so learning them is learning the real
// common angles. Before, the spots were simply spread evenly along the route,
// common or not. Each spot scores by how much the nearest place people played
// was used (cs_walk_<map>.nut); the same spots every go, on purpose.
// raw: scans done earlier (see RawScan), or null to scan now.
::WU.Popular <- function( pts, side, limit, raw = null )
{
	local found = SpotsKeep( RawScan( pts, side, 800.0, raw ), 220.0, 60, false );
	if ( found.len() < 3 ) found = SpotsKeep( RawScan( pts, side, 1150.0, raw ), 220.0, 60, false );
	local rows = WalkRows();
	if ( rows.len() == 0 || found.len() <= limit ) return CloseSpots( pts, side, limit, 220.0, raw );
	foreach ( f in found )
	{
		f.w <- 0;
		foreach ( q in rows )
			if ( q[ 4 ] > f.w && fabs( q[ 2 ] - f.p.z ) < 80 && Flat( V( q ), f.p ) < 130 ) f.w = q[ 4 ];
	}
	local first = found[ 0 ].at; local last = found[ found.len() - 1 ].at;
	local span = ( last - first + 1 ).tofloat() / limit;
	local out = [];
	local taken = {};
	for ( local k = 0; k < limit; k++ )
	{
		local best = -1;
		foreach ( i, f in found )
		{
			if ( i in taken || ( ( f.at - first ) / span ).tointeger() != k ) continue;
			if ( best < 0 || f.w > found[ best ].w ) best = i;
		}
		if ( best >= 0 ) { taken[ best ] <- true; out.append( found[ best ] ); }
	}
	// Stretches with nothing seen from them: the most used of the rest.
	while ( out.len() < limit )
	{
		local best = -1;
		foreach ( i, f in found ) if ( !( i in taken ) && ( best < 0 || f.w > found[ best ].w ) ) best = i;
		if ( best < 0 ) break;
		taken[ best ] <- true;
		out.append( found[ best ] );
	}
	out.sort( function( a, b ) { return a.at - b.at; } );
	return out;
}

// Prefires on a made route (23 Dec 2026, the owner watched the videos: "u walk a
// long with little angles to prefire"). Every common angle on the way gets a
// bot, up to PREFIRE_MOST, the most used spot in each stretch (Popular). Then
// any stretch longer than PREFIRE_GAP with nothing coming into view is filled
// from the real spots further off (up to 1,500 units), the most used
// one nearest the middle of the stretch. Real spots only, all in plain view.
::WU.PREFIRE_MOST <- 12;
::WU.PREFIRE_GAP <- 770.0;   // 3.5 seconds of running with a rifle (220 a second)
::WU.PREFIRE_SPLIT <- 1230.0; // 5.6 seconds: longer than this with nothing in view, the route is cut
::WU.Along <- function( pts )
{
	local out = [ 0.0 ];
	for ( local i = 1; i < pts.len(); i++ ) out.append( out[ i - 1 ] + Flat( pts[ i - 1 ], pts[ i ] ) );
	return out;
}
// In three steps, each small enough for one frame (23 Dec 2026, game test: the
// whole of it on Mirage Catwalk, about 50 ms, was stopped by the game's script
// time limit, every frame, and "Get ready" never ended). Step 1 the common
// spots, step 2 the wider spots, step 3 the gap fill (light). PrefireLine does
// all three at once; WarmLines one a frame.
::WU.PrefireLine <- function( pts, side, raw = null )
{
	local found = Popular( pts, side, PREFIRE_MOST, raw );
	if ( found.len() < 2 ) return found;
	return PrefireFill( pts, found, SpotsKeep( RawScan( pts, side, 1500.0, raw ), 150.0, 60, false ) );
}
// Fills long stretches of a route with extra spots.
::WU.PrefireFill <- function( pts, found, wide )
{
	found = clone found;
	local along = Along( pts );
	local rows = WalkRows();
	foreach ( f in wide )
	{
		f.w <- 0;
		foreach ( q in rows )
			if ( q[ 4 ] > f.w && fabs( q[ 2 ] - f.p.z ) < 80 && Flat( V( q ), f.p ) < 130 ) f.w = q[ 4 ];
	}
	for ( local n = 0; n < 8 && found.len() < PREFIRE_MOST; n++ )
	{
		local best = -1; local bestGap = PREFIRE_GAP;
		for ( local i = 1; i < found.len(); i++ )
		{
			local g = along[ found[ i ].at ] - along[ found[ i - 1 ].at ];
			if ( g > bestGap ) { bestGap = g; best = i; }
		}
		if ( best < 0 ) break;
		local lo = along[ found[ best - 1 ].at ]; local hi = along[ found[ best ].at ];
		local mid = ( lo + hi ) * 0.5;
		local pick = null; local score = -1.0;
		foreach ( c in wide )
		{
			local d = along[ c.at ];
			if ( d <= lo + 150.0 || d >= hi - 150.0 ) continue;
			local free = true;
			foreach ( f in found ) if ( Flat( f.p, c.p ) < 220 && fabs( f.p.z - c.p.z ) < 100 ) free = false;
			if ( !free ) continue;
			local sc = c.w * 1.0 + 1000.0 - fabs( d - mid );
			if ( sc > score ) { score = sc; pick = c; }
		}
		if ( pick == null ) break;
		found.append( pick );
		found.sort( function( a, b ) { return a.at - b.at; } );
	}
	// A stretch still longer than PREFIRE_SPLIT has no real spot in view at all
	// (a tunnel or a corridor, 23 Dec 2026: Dust 2 Lower Tunnel, Nuke CT Tunnels,
	// Train Ivy). The route is cut there and the side with more bots is kept,
	// at least 4: the go then starts just before it (the closer start) or ends
	// when its last bot dies, so nobody walks the empty part.
	while ( found.len() > 4 )
	{
		local cut = -1; local most = PREFIRE_SPLIT;
		for ( local i = 1; i < found.len(); i++ )
		{
			local g = along[ found[ i ].at ] - along[ found[ i - 1 ].at ];
			if ( g > most ) { most = g; cut = i; }
		}
		if ( cut < 0 ) break;
		local left = found.slice( 0, cut ); local right = found.slice( cut );
		local keep = right.len() >= left.len() ? right : left;
		if ( keep.len() < 4 ) break;
		found = keep;
	}
	return found;
}

// A made Prefires route's spots are worked out once a drill and kept, and
// each route is done during "Get ready", one a frame (see WarmLines). Before,
// every go did it again in the frame it started: 28 to 36 ms, against about
// 1 ms a frame otherwise (23 Dec 2026 game test, Mirage). The spots only
// depend on the route and the side, so the kept ones are the same as new.
::WU.lineCache <- {};
::WU.lineWork <- {};

// Saved spots (23 Dec 2026): the made routes' spots are worked out before the
// update, in the game itself (tools/warmup_game/lines_game.nut, then
// tools/generate_prefire_lines.py), and come with the map's data as
// ::WU_MAPS[map].lines. The game only reads them, so there is nothing to work
// out at all on any PC. The route check makes sure a route changed since is
// worked out the old way instead (the steps in WarmLines).
::WU.LineCheck <- function( r )
{
	local x = 0; local y = 0; local z = 0;
	foreach ( q in r.pts ) { local v = V( q ); x += v.x.tointeger(); y += v.y.tointeger(); z += v.z.tointeger(); }
	return r.pts.len() + ":" + x + ":" + y + ":" + z;
}
// name: the saved name, when not the route's own ("own:<name>" for the owner's routes).
::WU.SavedLine <- function( r, side, name = null )
{
	if ( M == null || !( "lines" in M ) ) return null;
	if ( !( "linesBy" in M ) )
	{
		M.linesBy <- {};
		foreach ( s in M.lines ) M.linesBy[ s.route + "|" + s.side ] <- s;
	}
	local k = ( name != null ? name : r.name ) + "|" + side;
	if ( !( k in M.linesBy ) ) return null;
	local s = M.linesBy[ k ];
	if ( s.check != LineCheck( r ) ) return null;
	local out = [];
	foreach ( q in s.spots ) out.append( { p = Vector( q[ 0 ], q[ 1 ], q[ 2 ] ), at = q[ 3 ] } );
	return out;
}

::WU.PrefireFor <- function( r, pts, side )
{
	local k = r.name + "|" + side;
	if ( k in lineCache ) return clone lineCache[ k ];
	local saved = SavedLine( r, side );
	if ( saved != null ) { lineCache[ k ] <- saved; return clone saved; }
	// A route whose step was stopped in Get ready uses what it got: the common
	// spots (step 1) are what Prefires used before the gap fill of 23 Dec.
	if ( k in lineWork && lineWork[ k ].bad && lineWork[ k ].pop != null ) return clone lineWork[ k ].pop;
	// Worked out here at the go, once: if the game stops this too, the next
	// frame would try again for ever, so the route then gets no spots.
	if ( !( k in lineWork ) ) lineWork[ k ] <- { pts = pts, pop = null, wide = null, trying = 0, bad = false };
	if ( lineWork[ k ].trying == 9 ) { Log( "warm|stopped|" + r.name + "|at the go" ); lineCache[ k ] <- []; return []; }
	lineWork[ k ].trying = 9;
	lineCache[ k ] <- PrefireLine( pts, side );
	lineWork[ k ].trying = 0;
	return clone lineCache[ k ];
}

// One step of one made route each call, so "Get ready" never asks the game for
// more than a step in a frame. A step the game stopped (its "trying" is still
// set on the next call) is not tried again: that route keeps what it has and
// the next one goes on.
::WU.WarmLines <- function()
{
	if ( "linesWarm" in extra ) return;
	local side = team == 2 ? "ct" : "t";
	foreach ( r in Routes() )
	{
		if ( "bots" in r ) continue;
		local k = r.name + "|" + side;
		if ( k in lineCache ) continue;
		local saved = SavedLine( r, side );
		if ( saved != null ) { lineCache[ k ] <- saved; continue; }
		if ( !( k in lineWork ) ) lineWork[ k ] <- { pts = FloorPts( r.pts ), pop = null, wide = null, trying = 0, bad = false };
		local w = lineWork[ k ];
		if ( w.bad ) continue;
		if ( w.trying > 0 ) { w.bad = true; Log( "warm|stopped|" + r.name + "|step " + w.trying ); continue; }
		if ( w.pop == null )
		{
			w.trying = 1; w.pop = Popular( w.pts, side, PREFIRE_MOST ); w.trying = 0;
			if ( w.pop.len() < 2 ) lineCache[ k ] <- w.pop;
		}
		else if ( w.wide == null ) { w.trying = 2; w.wide = SpotsAlong( w.pts, side, 60, 150.0, 1500.0, false, 1 ); w.trying = 0; }
		else { w.trying = 3; lineCache[ k ] <- PrefireFill( w.pts, w.pop, w.wide ); w.trying = 0; }
		return;
	}
	extra.linesWarm <- true;
}

// The close spots for the walk modes, falling back to further ones on a
// route with too few close angles (1 Dec 2026).
::WU.CloseSpots <- function( pts, side, limit, gap = 220.0, raw = null )
{
	local found = SpotsKeep( RawScan( pts, side, 800.0, raw ), gap, limit, true );
	if ( found.len() < ( limit < 3 ? limit : 3 ) ) found = SpotsKeep( RawScan( pts, side, 1150.0, raw ), gap, limit, true );
	return found;
}

// The route points around a spot's first sighting: a swinger's cover must be
// out of sight from all of them, not just one (1 Dec 2026).
::WU.Around <- function( pts, at )
{
	local out = [];
	for ( local i = at - 4; i <= at + 1; i++ )
		if ( i >= 0 && i < pts.len() ) out.append( pts[ i ] );
	return out;
}

// Beside a spot, out of sight of the player: where a swinger waits.
::WU.HiddenBeside <- function( v, from, also = null )
{
	local dx = v.x - from.x; local dy = v.y - from.y;
	local len = sqrt( dx * dx + dy * dy );
	if ( len < 1 ) return null;
	local px = -dy / len; local py = dx / len;
	local h = FindHuman();
	foreach ( sign in [ 1.0, -1.0 ] )
	{
		for ( local d = 40.0; d <= 220.0; d += 20.0 )
		{
			local q = Vector( v.x + px * d * sign, v.y + py * d * sign, v.z );
			local f = Floor( q );
			if ( f == null || fabs( f.z - v.z ) > 40 ) break;
			if ( !Clear( v + Vector( 0, 0, 36 ), f + Vector( 0, 0, 36 ), h ) ) break;
			// The whole body out of sight, not only the head and waist: a
			// shoulder showed for most bots waiting in cover (20 Dec 2026,
			// stand-in test: 69 of 79 Reactions bots on Dust 2).
			if ( Flat( f, from ) > 200 && !Shows( from + Vector( 0, 0, 64 ), f, h ) && Roomy( f ) && Unseen( f, also, h ) )
				return f;
		}
	}
	return null;
}

// Cover near a bot's spot v: a place out of your view (from eye) that the bot
// can walk straight from to v, so it can still come out onto its spot (20 Dec
// 2026, the owner: "yes add more hidden spots"; the honest sight check left Dust
// 2 and Train short of them). The places people really play (cs_walk) within
// 480 units come first, then rings round v out to 400 units. Not nearer to you
// than v, and at most 24 sight checks, so a frame never gets heavy. With
// meet, a list of places you will walk to, the cover must be seen from one of
// them, so a bot on your route still comes into view as you go on.
::WU.CoverNear <- function( v, eye, h, meet = null )
{
	local cands = [];
	foreach ( q in WalkRows() )
	{
		local w = Vector( q[ 0 ], q[ 1 ], q[ 2 ] );
		local d = Flat( w, v );
		if ( d > 40 && d < 480 && fabs( w.z - v.z ) < 64 ) cands.append( [ d, w ] );
	}
	cands.sort( function( x, y ) { return x[0] < y[0] ? -1 : ( x[0] > y[0] ? 1 : 0 ); } );
	foreach ( r in [ 80.0, 160.0, 240.0, 320.0, 400.0 ] )
		for ( local k = 0; k < 12; k++ )
		{
			local a = k * 0.5236;
			cands.append( [ 9999.0, Vector( v.x + cos( a ) * r, v.y + sin( a ) * r, v.z + 20 ) ] );
		}
	local mine = Flat( v, eye );
	local looks = 0;
	foreach ( c in cands )
	{
		local f = Floor( c[1] );
		if ( f == null || fabs( f.z - v.z ) > 64 ) continue;
		if ( Flat( f, eye ) < mine - 100 || Flat( f, eye ) < 300 ) continue;
		if ( TraceLine( f + Vector( 0, 0, 36 ), v + Vector( 0, 0, 36 ), null ) <= 0.99 || !Roomy( f ) ) continue;
		if ( ++looks > 24 ) return null;
		if ( Shows( eye, f, h ) ) continue;
		if ( meet == null ) return f;
		foreach ( m in meet )
			if ( Shows( m + Vector( 0, 0, 64 ), f, h ) ) return f;
	}
	return null;
}

// A place further back on a bot's way in (from p0, away from p1), out of
// your view, if one is within 480 units and can be walked straight.
::WU.BackAlong <- function( p0, p1, eye, h )
{
	local dx = p0.x - p1.x; local dy = p0.y - p1.y;
	local len = sqrt( dx * dx + dy * dy );
	if ( len < 1 ) return null;
	dx /= len; dy /= len;
	for ( local d = 80.0; d <= 480.0; d += 80.0 )
	{
		local q = Floor( Vector( p0.x + dx * d, p0.y + dy * d, p0.z ) );
		if ( q == null || fabs( q.z - p0.z ) > 60 ) break;
		if ( !Clear( p0 + Vector( 0, 0, 36 ), q + Vector( 0, 0, 36 ), h ) ) break;
		if ( !Shows( eye, q, h ) && Roomy( q ) ) return q;
	}
	return null;
}

// Out of sight (head and waist) from every point in the list.
::WU.Unseen <- function( f, list, h )
{
	if ( list == null ) return true;
	foreach ( q in list )
	{
		local eye = q + Vector( 0, 0, 64 );
		if ( Clear( eye, Head( f ), h ) || Clear( eye, f + Vector( 0, 0, 30 ), h ) ) return false;
	}
	return true;
}

// Cover near a spot: a place a short walk from it, in a straight line, that
// the enemy spot cannot see. Tried all the way round, nearest first.
::WU.CornerNear <- function( p, e )
{
	local h = FindHuman();
	local best = null; local bestD = 999.0;
	for ( local a = 0; a < 360; a += 30 )
	{
		local r = a / 57.29578;
		foreach ( d in [ 70.0, 110.0, 150.0, 190.0 ] )
		{
			if ( d >= bestD ) break;
			local q = Floor( Vector( p.x + cos( r ) * d, p.y + sin( r ) * d, p.z + 30 ) );
			if ( q == null || fabs( q.z - p.z ) > 40 ) break;
			if ( !Clear( q + Vector( 0, 0, 36 ), p + Vector( 0, 0, 36 ), h ) ) break;
			if ( !Roomy( q ) ) continue;
			if ( Clear( Head( e ), Head( q ), h ) || Clear( Head( e ), q + Vector( 0, 0, 30 ), h ) ) continue;
			best = q; bestD = d;
			break;
		}
	}
	return best;
}

// The next hold, with the enemy spots seen from it.
::WU.NextHold <- function( wantSite )
{
	if ( M == null ) return null;
	local L = ( "holdList" in extra && extra.holdList.len() > 0 ) ? extra.holdList : M.holds;
	if ( L.len() == 0 ) return null;
	local h = FindHuman();
	local tries = 0;
	// A map with no hold for your side (Train has only CT ones) took the
	// same hold every go: every other one was passed over, and the last one
	// tried was the one before. Then any hold will do (20 Dec 2026, second
	// review: Face Off on Train the same go 29 times in 34).
	local mine = false;
	foreach ( x in L ) if ( x.side == extra.side ) { mine = true; break; }
	while ( tries < L.len() )
	{
		tries++;
		// A new random order each start (22 Dec 2026), see OrderAt. Before,
		// a random first hold and then always the same order after it.
		if ( !( "holdTurn" in extra ) ) extra.holdTurn <- 0;
		holdNo = OrderAt( "holds", L.len(), extra.holdTurn );
		extra.holdTurn++;
		local hd = L[ holdNo ];
		if ( mine && hd.side != extra.side && tries < L.len() ) continue;
		if ( hd.enemies == null ) WalkEnemies( hd );
		if ( wantSite && hd.place.find( "Bombsite" ) == null && L.len() > 6 && tries < L.len() ) continue;
		local p = V( hd.p );
		local f = Floor( p );
		if ( f != null ) p = f;
		local seen = [];
		foreach ( e in hd.enemies )
		{
			local v = V( e );
			local fv = Floor( v );
			if ( fv != null ) v = fv;
			// Not on top of the player, and with room to stand (1 Dec 2026).
			if ( Flat( p, v ) < 300 || !Roomy( v ) ) continue;
			if ( Clear( p + Vector( 0, 0, 64 ), Head( v ), h ) ) seen.append( v );
		}
		// The AWP spots list only two or three enemies each, and one out of
		// sight was enough to throw the spot away, so on Mirage every AWP
		// drill used the same one, Sniper's Nest (4 Dec 2026, play test).
		// Enemy spots of the map you can see down the AWP angle are added.
		if ( seen.len() < 3 && "holdList" in extra && extra.holdList.len() > 0 )
			foreach ( q in SpotsFor( hd.side == "ct" ? "t" : "ct" ) )
			{
				local d = Flat( p, q );
				if ( d < 600 || d > 2600 || Gap( Yaw( p, q ), hd.yaw ) > 60.0 || !Roomy( q ) ) continue;
				if ( Clear( p + Vector( 0, 0, 64 ), Head( q ), h ) ) seen.append( q );
				if ( seen.len() >= 8 ) break;
			}
		// Only the enemy spots in front: the direction most of them are in, and
		// those within 60 degrees of it. The player faces the middle of them.
		// Before, bots came from all round, behind too, and the player was put
		// facing the way the pro happened to look, which could be a wall.
		local front = Front( p, seen );
		if ( front.len() >= 2 || ( front.len() >= 1 && tries >= L.len() ) )
			return { p = p, yaw = FrontYaw( p, front, hd.yaw ), side = hd.side, place = hd.place, enemies = front };
	}
	return null;
}

::WU.Front <- function( p, list )
{
	local best = 0.0; local bestN = -1;
	foreach ( v in list )
	{
		local y = Yaw( p, v );
		local n = 0;
		foreach ( w in list ) if ( Gap( Yaw( p, w ), y ) < 50 ) n++;
		if ( n > bestN ) { bestN = n; best = y; }
	}
	local out = [];
	foreach ( w in list ) if ( Gap( Yaw( p, w ), best ) < 60 ) out.append( w );
	return out;
}

::WU.FrontYaw <- function( p, list, fallback )
{
	if ( list.len() == 0 ) return fallback;
	local x = 0.0; local y = 0.0;
	foreach ( w in list ) { local a = Yaw( p, w ) / 57.29578; x += cos( a ); y += sin( a ); }
	return atan2( y, x ) * 57.29578;
}

::WU.baseDone <- false;
::WU.parked <- {};
::WU.park <- null;

// A clear line to a bot: stops just short, so the bot's own body does not count.
::WU.See <- function( eye, head, ignore )
{
	local d = head - eye;
	local len = d.Length();
	if ( len < 30 ) return true;
	local end = eye + d * ( ( len - 24 ) / len );
	if ( clouds.len() > 0 && Smoked( eye, head ) ) return false;
	return TraceLine( eye, end, ignore ) > 0.99;
}

// Point a bot at the player, as if it heard him coming.
::WU.Face <- function( b, at )
{
	local o = b.GetOrigin();
	b.SetAngles( 0, Yaw( o, at ), 0 );
}

// A walking bot (steered every tick by MoveBots). True once it is there. It
// used to be put on the spot from up to 30 units away, a visible jump.
::WU.Walk <- function( b, target, speed )
{
	local o = b.GetOrigin();
	local dx = target.x - o.x; local dy = target.y - o.y;
	if ( dx * dx + dy * dy < 144.0 )
	{
		local v = b.GetVelocity();
		b.SetVelocity( Vector( 0, 0, v.z ) );
		return true;
	}
	return false;
}

// Out of the way: far from the player and out of his sight.
::WU.PickPark <- function( from, pts )
{
	local cands = [];
	// Hiding spots first: bots that die come back at the spawn points, so a
	// park spot on a spawn point had them landing inside the parked bots
	// (1 Dec 2026, overnight test). Spawn points only when there are none.
	if ( M != null )
		for ( local i = 0; i < 40 && M.hides.len() > 0; i++ )
			cands.append( V( M.hides[ RandomInt( 0, M.hides.len() - 1 ) ] ) );
	// (spawn points are the fallback at the end)
	local best = null; local bestD = -1.0;
	local h = FindHuman();
	foreach ( c in cands )
	{
		local d = Flat( c, from );
		if ( pts != null )
			for ( local i = 0; i < pts.len(); i += 3 )
			{
				local q = Flat( c, pts[ i ] );
				if ( q < d ) d = q;
			}
		if ( d < 900 ) continue;
		if ( Clear( from + Vector( 0, 0, 64 ), c + Vector( 0, 0, 40 ), h ) ) d = d * 0.3;
		if ( d > bestD ) { bestD = d; best = c; }
	}
	// No hiding spot far enough away: the spawn points after all.
	if ( best == null )
	{
		local spawns = [];
		foreach ( cls in [ "info_player_terrorist", "info_player_counterterrorist" ] )
		{
			local e = null;
			while ( ( e = Entities.FindByClassname( e, cls ) ) != null ) spawns.append( e.GetOrigin() );
		}
		foreach ( c in spawns )
		{
			local d = Flat( c, from );
			if ( d > bestD ) { bestD = d; best = c; }
		}
	}
	return best;
}

::WU.Park <- function( b )
{
	if ( b == null || !b.IsValid() ) return;
	if ( "BB" in getroottable() ) ::BB.Release( b );
	parked[ b.entindex() ] <- true;
	if ( park == null ) return;
	Put( b, ParkSpot( b ), 0 );
}

// Each bot has its own place round the park spot, so they do not stand in
// each other (team mates are solid, and bots stuck in each other shake).
::WU.ParkSpot <- function( b )
{
	// Every bot number has its own seat on rings round the park spot (six to
	// a ring, 50 units apart), so no two bots can be given the same place.
	// Before, two bots could land in the same spot and stand in each other
	// (1 Dec 2026, overnight test: "too many stacking levels").
	local id = b.entindex();
	for ( local k = 0; k < 12; k++ )
	{
		local slot = id + k * 17;
		local ring = ( slot / 6 ) % 4;
		local a = ( ( slot % 6 ) * 60.0 + ring * 30.0 ) / 57.29578;
		local r = 50.0 + ring * 50.0;
		local q = park + Vector( cos( a ) * r, sin( a ) * r, 0 );
		local f = Floor( q + Vector( 0, 0, 30 ) );
		if ( f != null && fabs( f.z - park.z ) < 60 && Roomy( f ) && !TakenPark( f, id ) ) return f;
	}
	// Last resort, a grid with a full body's width and more between seats
	// (was 40 units, just 8 more than a body, and parked bots ended up
	// touching; 4 Dec 2026, play test).
	for ( local k = 0; k < 16; k++ )
	{
		local slot = ( id + k ) % 16;
		local q = Floor( park + Vector( ( slot % 4 ) * 64.0 - 96.0, ( slot / 4 ) * 64.0 - 96.0, 30 ) );
		if ( q != null && fabs( q.z - park.z ) < 60 && Roomy( q ) && !TakenPark( q, id ) ) return q;
	}
	return park + Vector( ( id % 8 ) * 64.0, ( id / 8 ) * 64.0, 0 );
}

// Whether another parked bot already stands on (or next to) this place.
::WU.TakenPark <- function( f, id )
{
	foreach ( b in Bots() )
	{
		if ( b.entindex() == id || !( b.entindex() in parked ) || b.GetHealth() <= 0 ) continue;
		if ( Flat( b.GetOrigin(), f ) < 48 && fabs( b.GetOrigin().z - f.z ) < 80 ) return true;
	}
	return false;
}

// A short, fair wait for the bot level: [harmless, easy, normal, hard, pro].
::WU.ByLevel <- function( list ) { return list[ level ]; }

