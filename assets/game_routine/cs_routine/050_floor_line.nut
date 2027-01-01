// ---------------------------------------------------------------------------
// The line on the floor: CS:GO Project blue, solid, from where the player
// is to the end of the route piece.

// The game can only draw so many boxes at once (about 900, and more than that
// stops the game), so only the next part of the line is drawn: at most 70
// pieces, each living just longer than the gap before they are drawn again.
::WU.DrawLine <- function( a, now )
{
	// Drawn every quarter second with each piece living for most of a
	// second, solid (not see-through, so overlaps do not flicker), and only
	// where the player can see that bit of floor, so it never shows through
	// walls. One thin strip per piece makes a smooth, solid line.
	// The look chosen on 1 Dec 2026: a slim solid blue line, 5 units wide,
	// and a thin gold ring where the route ends. No arrows.
	if ( now - lineAt < 0.25 ) return;
	lineAt = now;
	local h = FindHuman();
	local eye = h != null ? Eye( h ) : null;
	local from = a.pieceAt[ a.prog ];
	local most = noAngles ? 40 : 70;
	local to = from + most < a.pieces.len() ? from + most : a.pieces.len();
	local endShown = false;
	for ( local i = from; i < to; i++ )
	{
		local pc = a.pieces[ i ];
		if ( eye != null && TraceLine( eye, pc.mid + Vector( 0, 0, 3 ), h ) < 0.98 ) continue;
		if ( i == a.pieces.len() - 1 ) endShown = true;
		local drawn = false;
		if ( !noAngles )
		{
			try
			{
				DebugDrawBoxAngles( pc.o, Vector( 0, -2.5, 0 ), Vector( pc.len + 1, 2.5, 1 ), Vector( pc.pitch, pc.yaw, 0 ), 78, 130, 255, 255, 0.6 );
				drawn = true;
			}
			catch ( err ) { noAngles = true; }
		}
		// A game without angled boxes: small squares close enough to touch,
		// and fewer pieces, so the number of boxes stays well under the limit.
		if ( !drawn )
			for ( local k = 0.0; k < pc.len; k += 8.0 )
				DebugDrawBox( pc.o + ( pc.mid - pc.o ) * ( 2.0 * k / ( pc.len < 1 ? 1 : pc.len ) ), Vector( -4, -4, 0 ), Vector( 4, 4, 1 ), 78, 130, 255, 255, 0.6 );
	}
	if ( noAngles ) return;
	local last = a.pts[ a.pts.len() - 1 ];
	if ( a.kind != "move" && ( endShown || ( eye != null && Flat( eye, last ) < 900 && TraceLine( eye, last + Vector( 0, 0, 20 ), h ) > 0.98 ) ) )
		GoalMark( last );
}

// One flat strip, angled, from o along yaw (pitch tilts it with a slope).
::WU.Strip <- function( o, yaw, len, wide, cr, cg, cb, life = 0.6, pitch = 0.0 )
{
	try { DebugDrawBoxAngles( o, Vector( 0, -wide * 0.5, 0 ), Vector( len, wide * 0.5, 1 ), Vector( pitch, yaw, 0 ), cr, cg, cb, 255, life ); }
	catch ( err ) { noAngles = true; }
}

// A round ring on the floor, rad units from the middle to the edge, made of
// 16 short strips.
::WU.RoundRing <- function( p, rad, wide, cr, cg, cb )
{
	local n = 16;
	local edge = 2.0 * rad * sin( 3.14159265 / n ) + 0.6;
	for ( local k = 0; k < n; k++ )
	{
		local a = k * 6.2831853 / n;
		Strip( p + Vector( cos( a ) * rad, sin( a ) * rad, 1.2 ), a * 57.29578 + 90.0 + 180.0 / n, edge, wide, cr, cg, cb );
	}
}

// Where the route ends: a thin gold ring on the floor.
::WU.GoalMark <- function( p )
{
	RoundRing( p, 24.0, 3.0, 255, 196, 60 );
}

::WU.noAngles <- false;

// The route points, put on the floor.
::WU.FloorPts <- function( raw )
{
	local out = [];
	foreach ( q in raw )
	{
		local v = V( q );
		local f = Floor( v );
		out.append( f != null ? Vector( f.x, f.y, f.z + 1 ) : v );
	}
	return out;
}

