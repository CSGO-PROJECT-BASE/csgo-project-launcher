// ---------------------------------------------------------------------------
// Small helpers.

::WU.MapName <- function()
{
	local name = GetMapName().tolower();
	local cut = name.find( "/" );
	while ( cut != null ) { name = name.slice( cut + 1 ); cut = name.find( "/" ); }
	if ( name.len() > 4 && name.slice( name.len() - 4 ) == ".bsp" )
		name = name.slice( 0, name.len() - 4 );
	return name;
}

::WU.Pretty <- function( m )
{
	local cut = m.find( "_" );
	local bare = ( cut != null && cut < 3 ) ? m.slice( cut + 1 ) : m;
	if ( bare.len() == 0 ) return m;
	return bare.slice( 0, 1 ).toupper() + bare.slice( 1 );
}

::WU_NAMES <- {
	prefire = "Prefires", angles = "Entry Frag", xfire = "Crossfire", rapid = "Quick Clears", retake = "Site Retake",
	clutch = "Clutches", quickfire = "Reactions", blitz = "Overrun", awpflick = "AWP Flick", awphold = "AWP Hold",
	quickscope = "Jiggle Trainer", repeek = "Swing Practice", transfer = "Spray Transfer", duels = "Face Off", defender = "Site Anchor",
	stoppush = "Utility Hold", trade = "Trade", pop = "Target Practice", aimbotz = "Aim Botz", recoil = "Recoil Trainer",
	dm = "Bot Deathmatch", nadr = "Utility Hub", bhop = "Movement", ladder = "Streak Ladder",
	walkdm = "Walking Deathmatch", mymove = "My Movements"
};
::WU_PATH <- { prefire = 1, angles = 1, xfire = 1, rapid = 1, retake = 1, clutch = 1, bhop = 1 };
::WU_HOLD <- { quickfire = 1, blitz = 1, awpflick = 1, awphold = 1, quickscope = 1, repeek = 1, transfer = 1,
	duels = 1, defender = 1, stoppush = 1, trade = 1, pop = 1, aimbotz = 1, recoil = 1 };

::WU.TypeName <- function( t ) { return ( t in ::WU_NAMES ) ? ::WU_NAMES[ t ] : "Drill"; }

::WU.Clock <- function( seconds )
{
	local s = seconds.tointeger();
	if ( s < 0 ) s = 0;
	return format( "%02d:%02d", s / 60, s % 60 );
}

::WU.V <- function( a ) { return Vector( a[ 0 ], a[ 1 ], a[ 2 ] ); }

// ---------------------------------------------------------------------------
// A new order every time (22 Dec 2026, the owner: "the different routes should be
// randomised order so its not the same from start to finish everytime").
// The game's own RandomInt may start the same way each time the game opens, so
// the order comes from the routine's token, which the launcher makes fresh
// from the system's random source at every start. data.last is the token of
// the start before, so the first one is never the one played first last time.
// Park and Miller's numbers, worked so no step goes past 31 bits (the game's
// Squirrel has 32-bit whole numbers).
::WU.Lcg <- function( s )
{
	s = s - ( s / 2147483647 ) * 2147483647;
	if ( s <= 0 ) s += 2147483646;
	local hi = s / 44488; local lo = s - hi * 44488;
	s = 48271 * lo - 3399 * hi;
	return s > 0 ? s : s + 2147483647;
}
// One number from a token, a name ("routes", "holds" ...) and a count.
::WU.Seed <- function( tok, key, n )
{
	local s = Lcg( ( tok < 0 ? -tok : tok ) % 2147483646 + 1 );
	foreach ( c in key ) s = Lcg( s + c );
	s = Lcg( s + index * 7919 + 1 );
	return Lcg( s + n );
}
// 0 to n - 1 shuffled.
::WU.Shuffled <- function( n, seed )
{
	local out = [];
	for ( local i = 0; i < n; i++ ) out.append( i );
	local s = seed;
	for ( local i = n - 1; i > 0; i-- )
	{
		s = Lcg( s );
		local j = s % ( i + 1 );
		local x = out[ i ]; out[ i ] = out[ j ]; out[ j ] = x;
	}
	return out;
}
// The k-th pick (0, 1, 2 ...) out of n things, for the list called key: every
// one once before any comes again, never the same twice in a row, and the
// first not the one played first last time. The same k always gives the same
// answer, so building a go again after a death keeps the same route.
::WU.OrderAt <- function( key, n, k )
{
	if ( n <= 1 ) return 0;
	if ( !( "orders" in extra ) ) extra.orders <- {};
	local name = key + "|" + n;
	if ( !( name in extra.orders ) )
	{
		local first = Shuffled( n, Seed( data != null ? data.token : 0, key, n ) );
		if ( data != null && "last" in data && data.last != 0 )
		{
			local before = Shuffled( n, Seed( data.last, key, n ) );
			if ( first[ 0 ] == before[ 0 ] ) { local x = first[ 0 ]; first[ 0 ] = first[ 1 ]; first[ 1 ] = x; }
		}
		extra.orders[ name ] <- [ first ];
	}
	local rounds = extra.orders[ name ];
	local round = k / n;
	while ( rounds.len() <= round )
	{
		local prev = rounds[ rounds.len() - 1 ];
		local next = Shuffled( n, Seed( data != null ? data.token : 0, key + "#" + rounds.len(), n ) );
		if ( next[ 0 ] == prev[ n - 1 ] ) { local x = next[ 0 ]; next[ 0 ] = next[ n - 1 ]; next[ n - 1 ] = x; }
		rounds.append( next );
	}
	return rounds[ round ][ k % n ];
}
::WU.Flat <- function( a, b ) { local x = a.x - b.x; local y = a.y - b.y; return sqrt( x * x + y * y ); }
::WU.Yaw <- function( from, to ) { return atan2( to.y - from.y, to.x - from.x ) * 57.29578; }
::WU.Pitch <- function( from, to )
{
	local d = Flat( from, to );
	return -atan2( to.z - from.z, d < 1 ? 1 : d ) * 57.29578;
}

// A clear line between two points (eye height is added by the caller).
::WU.Clear <- function( a, b, ignore )
{
	return TraceLine( a, b, ignore ) > 0.985;
}

// The floor under a point, or null when there is none close below.
::WU.Floor <- function( p )
{
	local top = Vector( p.x, p.y, p.z + 40 );
	local f = TraceLine( top, Vector( p.x, p.y, p.z - 160 ), null );
	if ( f >= 1.0 ) return null;
	return Vector( p.x, p.y, p.z + 40 - 200 * f );
}

// Whether a standing player fits at this floor point (3 Dec 2026): nothing
// within 17 units all the way round at the feet, the waist and the head,
// head room above, and the floor under all four corners of the feet no
// higher than a step (18 units). A line trace only checks one thin line, so a spot
// beside a pillar or on a bumpy floor passed before and you were put inside
// the wall or the ground and could not move (Jungle on Mirage).
::WU.Fits <- function( f, h )
{
	if ( TraceLine( f + Vector( 0, 0, 4 ), f + Vector( 0, 0, 74 ), h ) < 1.0 ) return false;
	foreach ( hgt in [ 14.0, 36.0, 62.0 ] )
	{
		local mid = f + Vector( 0, 0, hgt );
		for ( local a = 0; a < 360; a += 45 )
		{
			local r = a / 57.29578;
			if ( TraceLine( mid, mid + Vector( cos( r ) * 17, sin( r ) * 17, 0 ), h ) < 1.0 ) return false;
		}
	}
	foreach ( c in [ Vector( 16, 16, 0 ), Vector( -16, 16, 0 ), Vector( 16, -16, 0 ), Vector( -16, -16, 0 ) ] )
	{
		local g = FloorBy( f + c, h );
		if ( g != null && g.z > f.z + 18 ) return false;
	}
	return true;
}

// The spot itself if a player fits there, else the nearest spot that fits
// within 64 units (3 Dec 2026).
// Floor() that looks through one entity (the player, who may be standing
// right there).
::WU.FloorBy <- function( p, ignore )
{
	local top = Vector( p.x, p.y, p.z + 40 );
	local f = TraceLine( top, Vector( p.x, p.y, p.z - 160 ), ignore );
	if ( f >= 1.0 ) return null;
	return Vector( p.x, p.y, p.z + 40 - 200 * f );
}

::WU.SafeStand <- function( p )
{
	local h = FindHuman();
	local f = FloorBy( p + Vector( 0, 0, 20 ), h );
	if ( f == null ) f = p;
	if ( Fits( f, h ) ) return f;
	foreach ( d in [ 12.0, 24.0, 36.0, 48.0, 64.0 ] )
		for ( local a = 0; a < 360; a += 30 )
		{
			local r = a / 57.29578;
			local q = FloorBy( Vector( f.x + cos( r ) * d, f.y + sin( r ) * d, f.z + 20 ), h );
			if ( q == null || fabs( q.z - f.z ) > 24 ) continue;
			if ( !Clear( f + Vector( 0, 0, 36 ), q + Vector( 0, 0, 36 ), h ) ) continue;
			if ( Fits( q, h ) ) { Log( "spot|moved " + d.tointeger() + " units to fit" ); return q; }
		}
	return f;
}

::WU.Shuffle <- function( list )
{
	for ( local i = list.len() - 1; i > 0; i-- )
	{
		local j = RandomInt( 0, i );
		local keep = list[ i ]; list[ i ] = list[ j ]; list[ j ] = keep;
	}
	return list;
}

::WU.FindHuman <- function()
{
	if ( human != null && human.IsValid() ) return human;
	human = null;
	local ent = null;
	while ( ( ent = Entities.FindByClassname( ent, "player" ) ) != null )
		if ( ent.entindex() == 1 ) { human = ent; break; }
	return human;
}

// Every bot in the game, on either team. The list is worked out once per
// game frame and shared (code sweep, 1 Dec 2026): one think could ask for it
// twenty times or more, and each time was two searches through every player.
// Nobody changes the list they are given.
::WU.botList <- [];
::WU.botListAt <- -1.0;
// Every bot in the game.
::WU.Bots <- function()
{
	local now = Time();
	if ( now == botListAt ) return botList;
	local list = [];
	local h = FindHuman();
	local ent = null;
	while ( ( ent = Entities.FindByClassname( ent, "player" ) ) != null )
		if ( ent != h && ent.entindex() > 1 ) list.append( ent );
	ent = null;
	while ( ( ent = Entities.FindByClassname( ent, "cs_bot" ) ) != null )
	{
		local known = false;
		foreach ( b in list ) if ( b == ent ) known = true;
		if ( !known ) list.append( ent );
	}
	botList = list;
	botListAt = now;
	return list;
}

// Never two players inside each other (4 Dec 2026, play test: thousands of
// "too many stacking levels" lines in the console, and the game closed a
// minute later). Whatever put them there, once a second any bot standing in
// another player is moved to the nearest free place beside it. You are never
// moved yourself.
::WU.unstackAt <- 0.0;
::WU.Unstack <- function( h )
{
	// Target bots are frozen in their cut-outs and stand well apart; moving
	// one would take it out of its cardboard (5 Dec 2026).
	if ( task != null && IsTargets() ) return;
	local all = [];
	if ( h != null && h.GetHealth() > 0 ) all.append( h );
	foreach ( b in Bots() ) if ( b.GetHealth() > 0 && b.GetTeam() >= 2 ) all.append( b );
	for ( local i = 0; i < all.len(); i++ )
		for ( local j = i + 1; j < all.len(); j++ )
		{
			local a = all[ i ].GetOrigin(), b = all[ j ].GetOrigin();
			// Hulls are 32 wide and 72 tall: closer than that both ways and
			// they are inside each other, or one stands on the other's head
			// (72 apart), which in a pile of three or more is what fills the
			// console with "too many stacking levels". Movement, where you
			// stand on the boost bot on purpose, never comes here.
			if ( Flat( a, b ) >= 30 || fabs( a.z - b.z ) >= 76 ) continue;
			local mover = all[ j ] == h ? all[ i ] : all[ j ];
			// Team mates walk through each other in this game mode (team
			// collision is off), so a bot that is moving is only passing
			// through and is left alone; only ones stuck standing are moved.
			// One partly on top of the other is never passing through, moving
			// or not (4 Dec 2026, play test: two spare bots walking about
			// climbed onto each other, 54 units apart in height, and that is
			// when the console filled with "too many stacking levels").
			local v = mover.GetVelocity();
			if ( v.x * v.x + v.y * v.y > 2500.0 && fabs( a.z - b.z ) < 30 ) continue;
			local from = mover.GetOrigin();
			local done = false;
			for ( local k = 0; k < 8 && !done; k++ )
			{
				local ang = k * 45.0 / 57.29578;
				local q = Floor( from + Vector( cos( ang ) * 48, sin( ang ) * 48, 30 ) );
				if ( q == null || fabs( q.z - from.z ) > 40 || !Roomy( q ) ) continue;
				local clash = false;
				foreach ( o in all ) if ( o != mover && Flat( o.GetOrigin(), q ) < 34 && fabs( o.GetOrigin().z - q.z ) < 74 ) clash = true;
				if ( clash ) continue;
				Put( mover, q, mover.GetAngles().y );
				done = true;
			}
			Log( "unstack|" + mover.entindex() + "|" + ( done ? "moved" : "no room" ) );
		}
}

::WU.EnemyBots <- function()
{
	local list = [];
	foreach ( b in Bots() ) if ( b.GetTeam() == botTeam ) list.append( b );
	return list;
}

::WU.Eye <- function( ent ) { return ent.GetOrigin() + Vector( 0, 0, 62 ); }
::WU.Head <- function( p ) { return Vector( p.x, p.y, p.z + 60 ); }

::WU.Put <- function( ent, p, yaw )
{
	ent.SetVelocity( Vector( 0, 0, 0 ) );
	ent.SetOrigin( Vector( p.x, p.y, p.z + 2 ) );
	ent.SetAngles( 0, yaw, 0 );
}

::WU.PutHuman <- function( p, yaw, pitch )
{
	local h = FindHuman();
	if ( h == null ) return;
	Put( h, p, yaw );
	Cl( "setang " + format( "%.2f %.2f 0", pitch, yaw ) );
}

// Which way the player is looking, left to right (3 Dec 2026).
::WU.ViewYaw <- function( h )
{
	try { return h.EyeAngles().y; } catch ( e ) {}
	return h.GetAngles().y;
}

// Where a jiggle peek goes to (3 Dec 2026): from the cover towards the
// spot, the first point the bot's head can be seen from the player's spot,
// plus a shoulder's width (about 22 units). Null if there is no such point.
::WU.JiggleEdge <- function( hide, spot, from, width = 22.0 )
{
	local h = FindHuman();
	local dx = spot.x - hide.x; local dy = spot.y - hide.y; local dz = spot.z - hide.z;
	local len = sqrt( dx * dx + dy * dy );
	if ( len < 16 ) return null;
	local eye = from + Vector( 0, 0, 64 );
	for ( local d = 8.0; d <= len; d += 8.0 )
	{
		local q = Vector( hide.x + dx / len * d, hide.y + dy / len * d, hide.z + dz * d / len );
		if ( Clear( eye, Head( q ), h ) )
		{
			local w = d + width < len ? d + width : len;
			return Vector( hide.x + dx / len * w, hide.y + dy / len * w, hide.z + dz * w / len );
		}
	}
	return null;
}

// A Spray Transfer bot: walks out of cover onto its spot, or appears there
// when the spot has no cover (3 Dec 2026).
::WU.OutOfCover <- function( spot, p )
{
	local hh = HiddenBeside( spot, p );
	if ( hh != null ) return Entry( "peek", spot, { hide = hh, t = 0.6, life = 8.0, speed = 240.0 } );
	return Entry( "appear", spot, { t = 0.6, life = 8.0 } );
}

// The gap between two directions, in degrees (0 to 180).
::WU.Gap <- function( a, b )
{
	local d = ( a - b ) % 360.0;
	if ( d < 0 ) d += 360.0;
	return d > 180.0 ? 360.0 - d : d;
}

// Room for a player to stand: nothing in the way of the body, at the waist,
// a step to each side. Spots in a wall made the game push the bot out again
// and again, which was the shaking seen in Prefire.
::WU.Roomy <- function( f )
{
	if ( !Clear( f + Vector( 0, 0, 8 ), f + Vector( 0, 0, 70 ), null ) ) return false;
	local mid = f + Vector( 0, 0, 36 );
	foreach ( d in [ Vector( 18, 0, 0 ), Vector( -18, 0, 0 ), Vector( 0, 18, 0 ), Vector( 0, -18, 0 ) ] )
		if ( TraceLine( mid, mid + d, null ) < 0.99 ) return false;
	return true;
}

