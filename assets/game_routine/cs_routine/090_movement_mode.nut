// ---------------------------------------------------------------------------
// Movement mode (1 Dec 2026). Takes over the old Bunnyhop drill (its id stays
// "bhop" so old share codes still work): each go is one jump or boost spot
// from ::WU_MOVES. A blue line takes you to the take-off square, pink dots
// show the jump, a gold square marks where to land, and the how-to shows on
// the screen. For a team boost a bot crouches on the spot so you can jump on
// his head; after a second on him he stands up to lift you. Landing on the
// gold square (or staying on the bot's head) counts the spot and moves on to
// the next one. A map with no spots yet keeps the old run-the-line drill.

// The height of the known bot spot nearest to x, y on this map.
::WU.MoveRefZ <- function( x, y )
{
	local best = null;
	local bd = 0.0;
	local lists = [];
	if ( M != null && "spots" in M ) { lists.append( M.spots.t ); lists.append( M.spots.ct ); }
	if ( M != null && "hides" in M ) lists.append( M.hides );
	foreach ( l in lists )
		foreach ( q in l )
		{
			local dx = q[ 0 ] - x;
			local dy = q[ 1 ] - y;
			local dd = dx * dx + dy * dy;
			if ( best == null || dd < bd ) { best = q; bd = dd; }
		}
	return best != null ? best[ 2 ].tofloat() : 0.0;
}

// The floor under x, y near height z.
::WU.FloorAt <- function( x, y, z )
{
	foreach ( up in [ 60.0, 24.0, 120.0 ] )
	{
		local top = Vector( x, y, z + up );
		local f = TraceLine( top, Vector( x, y, z - 300.0 ), null );
		if ( f <= 0.001 || f >= 1.0 ) continue;
		return Vector( x, y, top.z - ( up + 300.0 ) * f );
	}
	return null;
}

// The highest standing place within 56 units of x, y between heights lo and
// hi: the top of the box or ledge a jump lands on.
::WU.MoveTop <- function( x, y, lo, hi )
{
	local best = null;
	for ( local dx = -56.0; dx <= 56.0; dx += 14.0 )
		for ( local dy = -56.0; dy <= 56.0; dy += 14.0 )
		{
			local top = Vector( x + dx, y + dy, hi + 16.0 );
			local f = TraceLine( top, Vector( x + dx, y + dy, lo - 16.0 ), null );
			if ( f <= 0.001 || f >= 1.0 ) continue;
			local g = top.z - ( hi - lo + 32.0 ) * f;
			local d = dx * dx + dy * dy;
			if ( best == null || g > best.z + 4.0 || ( fabs( g - best.z ) <= 4.0 && d < best.d ) )
				best = { x = x + dx, y = y + dy, z = g, d = d };
		}
	return best == null ? null : Vector( best.x, best.y, best.z );
}

// Whether a map has any Movement spot worked out exactly (only those are used).
::WU.ExactMoves <- function( m )
{
	if ( !( m in ::WU_MOVES ) ) return false;
	foreach ( x in ::WU_MOVES[ m ] ) if ( "exact" in x ) return true;
	return false;
}

::WU.BuildMove <- function()
{
	if ( !( map in ::WU_MOVES ) ) return null;
	// Only the spots matched to real jumps in the pro matches (exact) are
	// used for now (3 Dec 2026). The others were placed from the radar and
	// some were plainly wrong (Window to Cat, Window to Ladder room), so
	// they stay out until each is worked out from the map itself. A map
	// with no exact spots gets the plain run line instead.
	local list = [];
	foreach ( x in ::WU_MOVES[ map ] ) if ( "exact" in x ) list.append( x );
	if ( list.len() == 0 ) return null;
	local mv = list[ OrderAt( "moves", list.len(), arenaNo ) ];
	local p0 = mv.p[ 0 ];
	local p1 = mv.p[ 1 ];
	local p2 = mv.p[ 2 ];
	// A point with a height (from the pro matches) is used as it is, just
	// put on the floor; one without is put on the floor near the height of
	// the closest known spot.
	// Exact spots are where a pro's feet really were, often on the edge of a
	// ledge, so they are used as they are: a trace straight down from the
	// middle of the player can miss the ledge.
	local ex = "exact" in mv;
	if ( ex && p0.len() > 2 && p1.len() > 2 && p2.len() > 2 )
	{
		local es = Vector( p0[ 0 ], p0[ 1 ], p0[ 2 ] );
		local et = Vector( p1[ 0 ], p1[ 1 ], p1[ 2 ] );
		local el = Vector( p2[ 0 ], p2[ 1 ], p2[ 2 ] );
		local a = MoveArena( mv, es, et, el );
		// Several jumps in a row (3 Dec 2026): each pair of points after the
		// start is one take-off and its landing.
		a.mv.legs <- [ { take = et, land = el } ];
		for ( local k = 3; k + 1 < mv.p.len(); k += 2 )
		{
			local q1 = mv.p[ k ]; local q2 = mv.p[ k + 1 ];
			a.mv.legs.append( { take = Vector( q1[ 0 ], q1[ 1 ], q1[ 2 ] ), land = Vector( q2[ 0 ], q2[ 1 ], q2[ 2 ] ) } );
		}
		a.mv.leg <- 0;
		return a;
	}
	local s = null;
	if ( p0.len() > 2 ) s = FloorAt( p0[ 0 ], p0[ 1 ], p0[ 2 ] + 8.0 );
	if ( s != null && p0.len() > 2 && fabs( s.z - p0[ 2 ] ) > 40 ) s = Vector( p0[ 0 ], p0[ 1 ], p0[ 2 ] );
	if ( s == null )
	{
		local z0 = p0.len() > 2 ? p0[ 2 ].tofloat() : MoveRefZ( p0[ 0 ], p0[ 1 ] );
		s = FloorAt( p0[ 0 ], p0[ 1 ], z0 );
		if ( s == null ) s = Vector( p0[ 0 ], p0[ 1 ], z0 );
	}
	local t = FloorAt( p1[ 0 ], p1[ 1 ], ( p1.len() > 2 ? p1[ 2 ].tofloat() : s.z ) + 8.0 );
	// A height from the pro matches wins when the trace lands far from it
	// (the trace can drop through a gap under the exact middle point).
	if ( t != null && p1.len() > 2 && fabs( t.z - p1[ 2 ] ) > 40 ) t = null;
	if ( t == null ) t = Vector( p1[ 0 ], p1[ 1 ], p1.len() > 2 ? p1[ 2 ].tofloat() : s.z );
	local land = null;
	if ( mv.k == "team" )
	{
		// The bot needs open floor: if a wall or box is in the way between
		// the start and his spot (the spots are rough), he stands just in
		// front of it instead of inside it.
		local from = s + Vector( 0, 0, 36 );
		local to = t + Vector( 0, 0, 36 );
		local f = TraceLine( from, to, null );
		if ( f < 1.0 )
		{
			local d = to - from;
			local len = d.Length();
			local keep = len * f - 20.0;
			if ( keep < 0 ) keep = 0.0;
			local q = s + ( t - s ) * ( len > 1 ? keep / len : 0.0 );
			local g = FloorAt( q.x, q.y, s.z + 8.0 );
			t = g != null && fabs( g.z - s.z ) < 40 ? g : Vector( q.x, q.y, s.z );
		}
		land = Vector( t.x, t.y, t.z + 54.0 );
	}
	else if ( "exact" in mv && p2.len() > 2 )
	{
		land = FloorAt( p2[ 0 ], p2[ 1 ], p2[ 2 ] + 8.0 );
		if ( land == null ) land = Vector( p2[ 0 ], p2[ 1 ], p2[ 2 ] );
	}
	else
	{
		local zl = p2.len() > 2 ? p2[ 2 ].tofloat() : MoveRefZ( p2[ 0 ], p2[ 1 ] );
		local lo = ( zl < s.z ? zl : s.z ) - 40.0;
		local hi = ( zl > s.z ? zl : s.z ) + 140.0;
		land = MoveTop( p2[ 0 ], p2[ 1 ], lo, hi );
		if ( land == null ) land = Vector( p2[ 0 ], p2[ 1 ], zl );
	}
	return MoveArena( mv, s, t, land );
}

::WU.MoveArena <- function( mv, s, t, land )
{
	local a = Arena( mv.n + ( mv.k == "team" ? " (team boost)" : " (" + mv.lv + ")" ), s, Yaw( s, t ), [], { kind = "move" } );
	a.mv <- { def = mv, take = t, land = land, bot = null, placedAt = -1.0, onAt = -1.0, stood = false, near = false, landAt = -1.0, drawAt = -10.0 };
	SetLine( a, [ s, t ] );
	Sv( "bot_dont_shoot 1" );
	Log( "move|" + arenaNo + "|" + mv.n + "|" + format( "%.0f %.0f %.0f", t.x, t.y, t.z ) + "|" + format( "%.0f %.0f %.0f", land.x, land.y, land.z ) );
	return a;
}

// Draws the rings and lines that show a jump.
::WU.DrawMove <- function( a, now )
{
	local mv = a.mv;
	if ( now - mv.drawAt < 0.25 ) return;
	mv.drawAt = now;
	local t = mv.take;
	local l = mv.land;
	if ( mv.def.k == "team" )
	{
		// The bot to jump onto: a blue ring round his feet, which follows
		// him so it is always under him, and a small gold marker over his
		// head while you are not on him yet.
		local c = t;
		if ( mv.bot != null && mv.bot.IsValid() ) { local b = mv.bot.GetOrigin(); c = Vector( b.x, b.y, t.z ); }
		RoundRing( c, 26.0, 2.5, 78, 130, 255 );
		if ( mv.onAt < 0 )
		{
			try { DebugDrawBoxAngles( c + Vector( 0, 0, 74 ), Vector( -4, -4, -4 ), Vector( 4, 4, 4 ), Vector( 45, 45, 0 ), 255, 196, 60, 255, 0.6 ); }
			catch ( err ) { noAngles = true; }
		}
		return;
	}
	// A blue ring to jump from, white dashes through the air, and a gold
	// ring to land in.
	RoundRing( t, 16.0, 2.5, 78, 130, 255 );
	local top = ( t.z > l.z ? t.z : l.z ) + 40.0;
	local mid = ( t.z + l.z ) * 0.5;
	local prev = null;
	for ( local i = 0; i <= 14; i++ )
	{
		local f = i / 14.0;
		local z = t.z + ( l.z - t.z ) * f + 4.0 * ( top - mid ) * f * ( 1.0 - f ) + 6.0;
		local q = Vector( t.x + ( l.x - t.x ) * f, t.y + ( l.y - t.y ) * f, z );
		if ( prev != null )
		{
			local d = q - prev;
			local flat = sqrt( d.x * d.x + d.y * d.y );
			try
			{
				DebugDrawBoxAngles( prev, Vector( 0, -1, -1 ), Vector( d.Length() * 0.55, 1, 1 ),
					Vector( -atan2( d.z, flat < 0.01 ? 0.01 : flat ) * 57.29578, atan2( d.y, d.x ) * 57.29578, 0 ), 240, 245, 255, 255, 0.6 );
			}
			catch ( err ) { noAngles = true; }
		}
		prev = q;
	}
	RoundRing( l, 18.0, 2.5, 255, 196, 60 );
}

// Follows the player through a jump and says how it went.
::WU.StepMove <- function( h, now, rel )
{
	local a = arena;
	local mv = a.mv;
	local pos = h.GetOrigin();
	DrawMove( a, now );
	if ( !mv.near && Flat( pos, mv.take ) < 90 )
	{
		mv.near = true;
		Tip( mv.def.how, 6.0 );
	}
	if ( mv.def.k == "team" )
	{
		if ( mv.bot == null || !mv.bot.IsValid() || mv.bot.GetHealth() <= 0 || mv.placedAt != a.at )
		{
			mv.bot = FreeBot( botTeam, {} );
			if ( mv.bot != null )
			{
				if ( "BB" in getroottable() ) ::BB.Release( mv.bot );
				Put( mv.bot, mv.take, Yaw( mv.take, a.start ) );
				mv.placedAt = a.at;
				mv.stood = false;
				Sv( "bot_crouch 1; bot_freeze 1; bot_dont_shoot 1" );
			}
			return;
		}
		local bp = mv.bot.GetOrigin();
		if ( Flat( bp, mv.take ) > 24 ) Put( mv.bot, mv.take, Yaw( mv.take, a.start ) );
		local onHead = Flat( pos, bp ) < 34 && pos.z > bp.z + 40;
		if ( !onHead )
		{
			if ( mv.onAt >= 0 && mv.stood ) Sv( "bot_crouch 1" );
			mv.onAt = -1.0;
			mv.stood = false;
			return;
		}
		if ( mv.onAt < 0 ) { mv.onAt = now; Tip( "You are on. Hold still, he stands up in a second", 2.0 ); }
		if ( !mv.stood && now - mv.onAt > 1.0 ) { mv.stood = true; Sv( "bot_crouch 0" ); }
		if ( now - mv.onAt > 4.0 ) MoveDone( now );
		return;
	}
	local vz = h.GetVelocity().z;
	local onLand = Flat( pos, mv.land ) < 44 && fabs( pos.z - mv.land.z ) < 20 && fabs( vz ) < 1.0;
	if ( onLand )
	{
		if ( mv.landAt < 0 ) mv.landAt = now;
		if ( now - mv.landAt > 0.3 )
		{
			// One part of a jump in several parts done: on to the next.
			if ( "legs" in mv && mv.leg + 1 < mv.legs.len() )
			{
				mv.leg++;
				mv.take = mv.legs[ mv.leg ].take;
				mv.land = mv.legs[ mv.leg ].land;
				mv.landAt = -1.0;
				mv.drawAt = -10.0;
				Tip( "Now jump " + ( mv.leg + 1 ) + " of " + mv.legs.len(), 1.5 );
				return;
			}
			MoveDone( now );
		}
		return;
	}
	mv.landAt = -1.0;
	// Fell off: once you have stood at the height of this take-off, landing
	// on anything well below it starts the go again (3 Dec 2026; before, a
	// fall of less than 90 units, such as off the Window ledge back into the
	// room, was never noticed).
	if ( !( "reached" in mv ) ) mv.reached <- false;
	if ( pos.z >= mv.take.z - 8 && Flat( pos, mv.take ) < 200 ) mv.reached = true;
	if ( mv.reached && fabs( vz ) < 1.0 && pos.z < mv.take.z - 24 && pos.z < mv.land.z - 24 ) { Fail( now, "Fell off" ); return; }
	local floorZ = a.start.z < mv.land.z ? a.start.z : mv.land.z;
	if ( rel > 2.0 && pos.z < floorZ - 90 && fabs( vz ) < 1.0 ) { Fail( now, "Fell short" ); return; }
	if ( Flat( pos, a.start ) > 900 ) { Fail( now, "Off the spot" ); return; }
}

::WU.MoveDone <- function( now )
{
	local a = arena;
	kills++;
	local rel = now - a.at;
	ttkSum += rel; ttkCount++;
	if ( ttkBest == 0 || rel < ttkBest ) ttkBest = rel;
	Tip( "Nice: " + a.mv.def.n + "\nNext spot coming up", 2.5 );
	Sv( "bot_crouch 0" );
	a.kills = 1;
	Cleared( now );
}

// A short message in the game's Alert box in the middle of the screen.
// Hits in Target Practice and the Recoil Trainer, checked every game tick
// (3 Dec 2026). Before, a "hit" was only counted when a target died: the
// Recoil Trainer's target had 400 health, so a whole spray counted as one hit
// or none, and Target Practice targets took three or four body shots each.
// A gun fires far slower than the game's 64 ticks a second, so every drop in
// a target's health between two ticks is one bullet hitting it.
//  - Target Practice: any hit pops the target straight away (counted when
//    it dies, like before).
//  - Recoil Trainer: every hit counts. When you stop shooting for a second,
//    the spray's hits are shown and the target is healed for the next one.
::WU.CountHits <- function()
{
	if ( task == null || state != "run" || arena == null || arena.phase != "play" ) return;
	local t = task.type;
	if ( t != "recoil" && t != "pop" ) return;
	local now = Time();
	local h = null;
	foreach ( e in arena.roster )
	{
		local b = e.ent;
		if ( e.state != "up" || b == null || !b.IsValid() ) continue;
		local hp = b.GetHealth();
		if ( !( "lastHp" in e ) || hp > e.lastHp ) { e.lastHp <- hp; continue; }
		if ( hp < e.lastHp )
		{
			if ( t == "pop" )
			{
				if ( hp > 0 && !( "popped" in e ) )
				{
					if ( h == null ) h = FindHuman();
					if ( h != null ) { e.popped <- true; KillBy( b, h ); Cl( "r_cleardecals" ); }
				}
			}
			else
			{
				kills++;
				arena.kills++;
				if ( !( "spray" in extra ) ) extra.spray <- 0;
				extra.spray++;
				extra.sprayAt <- now;
				extra.sprayTarget <- e;
			}
		}
		e.lastHp = hp;
	}
	if ( t == "recoil" && "spray" in extra && extra.spray > 0 && now - extra.sprayAt > 1.0 )
	{
		Tip( "Spray: " + extra.spray + ( extra.spray == 1 ? " hit" : " hits" ), 2.0 );
		Log( "spray|" + extra.spray );
		Cl( "r_cleardecals" );
		local e = extra.sprayTarget;
		if ( e.ent != null && e.ent.IsValid() && e.ent.GetHealth() > 0 && e.hp > 0 ) e.ent.SetHealth( e.hp );
		extra.spray = 0;
	}
}

