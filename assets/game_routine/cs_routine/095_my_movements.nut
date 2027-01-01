// ---------------------------------------------------------------------------
// My movements (22 Dec 2026, the owner's ask): players record their own way
// round a map and run it again as a drill, the way Refrag lets you make your
// own. Typed in the game's chat (the HUD script reads the chat and calls
// WU_Chat):
//   !start   recording starts as soon as you move
//   !finish  stops it and draws the trail, then asks for a name
//   !name    keeps it under that name (!name mid to window)
//   !cancel  throws away the recording
//   !moves   lists the movements kept on this map
//   !play    runs one of them: !play mid to window, or !play 2
//   !stop    stops running it (back to free roam)
//   !delete  deletes one: !delete mid to window
//   !help    all of this in the chat
//
// The game cannot write files, so a movement that is kept is printed to the
// console log in short lines (recpart, then recsave) and the launcher keeps
// it in warmup_movements.json in the player's own folder. The launcher puts
// the movements kept for the routine's maps back into cs_routine_data.nut as
// WU_DATA.mine, and a "My movements" drill (type mymove) plays one of them by
// name (task.move), or is free roam for making new ones when it has none.
//
// A movement is a list of points [ x, y, z, t ]: where the player's feet
// were, and t, tenths of a second since the start. The same shape as the
// routes in the map files, with the time added, so spot files the owner makes
// with the radar spot picker can be turned into the same thing.

::WU_REC_MAX_POINTS <- 400;
::WU_REC_MAX_SECS <- 180.0;
::WU_REC_NAME_MAX <- 24;
::WU_REC_PER_MAP <- 30;
::WU_ASCII <- " !\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~";

// Words a name may not have in it: the launcher's own list (text_filter.hpp),
// matched the same way. true: anywhere in the name; false: a whole word.
::WU_BLOCKED <- [
	[ "nigger", true ], [ "nigga", true ], [ "faggot", true ], [ "fagot", true ], [ "fag", false ], [ "kike", false ],
	[ "spic", false ], [ "chink", true ], [ "gook", false ], [ "wetback", true ], [ "tranny", true ],
	[ "retard", true ], [ "cunt", true ], [ "rapist", true ], [ "raper", false ], [ "hitler", true ],
	[ "nazi", false ], [ "kkk", false ], [ "pedo", false ], [ "paedo", false ], [ "pedophile", true ],
	[ "whore", false ], [ "slut", false ], [ "coon", false ], [ "beaner", true ], [ "raghead", true ],
	[ "towelhead", true ], [ "dyke", false ], [ "jihad", false ], [ "isis", false ]
];

::WU.rec <- { on = false, armed = false, armAt = null, pts = [], at = 0.0, last = null, pending = null, drawAt = -10.0, sample = null, id = 0 };
::WU.mine <- {};
::WU.mineFrom <- -1;
// The launcher's limits (review round 2): 300 in all and 30 on a map,
// counting the ones it did not hand to the game (WU_DATA.mineCount). mineAdd
// is how many were kept (plus) or deleted (minus) in this game, by map.
::WU_REC_TOTAL <- 300;
::WU.mineAdd <- {};

// Chat lines from the script start with this, so the HUD script never reads
// one of them back as a command.
::WU.Say <- function( text )
{
	ScriptPrintMessageChatAll( " \x0B[CS:GO Project]\x01 " + text );
}

// ---------------------------------------------------------------------------
// Names.

// Letters, digits, spaces, "-" and "_", at most 24, spaces squeezed. Empty
// when nothing is left.
::WU.CleanName <- function( text )
{
	local out = "";
	local space = false;
	for ( local i = 0; i < text.len(); i++ )
	{
		local c = text[ i ];
		local ok = ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || c == '-' || c == '_';
		if ( c == ' ' ) { space = out.len() > 0; continue; }
		if ( !ok ) continue;
		if ( space ) { out += " "; space = false; }
		out += ::WU_ASCII.slice( c - 32, c - 31 );
		if ( out.len() >= ::WU_REC_NAME_MAX ) break;
	}
	return out;
}

// Lower case letters only, look-alikes undone, other marks become spaces
// (the same as text_filter::normalise).
::WU.Plain <- function( text )
{
	local out = "";
	for ( local i = 0; i < text.len(); i++ )
	{
		local c = text[ i ];
		local m = "";
		if ( c == '0' ) m = "o";
		else if ( c == '1' || c == '!' || c == '|' ) m = "i";
		else if ( c == '3' ) m = "e";
		else if ( c == '4' || c == '@' ) m = "a";
		else if ( c == '5' || c == '$' ) m = "s";
		else if ( c == '7' ) m = "t";
		else if ( c >= 'A' && c <= 'Z' ) m = ::WU_ASCII.slice( c, c + 1 );   // the lower case letter is 32 further on
		else if ( c >= 'a' && c <= 'z' ) m = ::WU_ASCII.slice( c - 32, c - 31 );
		else if ( c == ' ' || c == '_' || c == '-' || c == '.' ) m = " ";
		out += m;
	}
	return out;
}

// True for a name with rude words in it.
::WU.Blocked <- function( text )
{
	local p = Plain( text );
	local joined = "";
	local words = [];
	local word = "";
	for ( local i = 0; i < p.len(); i++ )
	{
		local ch = p.slice( i, i + 1 );
		if ( ch == " " ) { if ( word != "" ) words.append( word ); word = ""; continue; }
		word += ch;
		joined += ch;
	}
	if ( word != "" ) words.append( word );
	// The letters joined up count as a word too, so "s l u t" is caught the
	// same as in the launcher (review round 2).
	words.append( joined );
	foreach ( b in ::WU_BLOCKED )
	{
		if ( b[ 1 ] && joined.find( b[ 0 ] ) != null ) return true;
		if ( !b[ 1 ] ) foreach ( w in words ) if ( w == b[ 0 ] ) return true;
	}
	return false;
}

// Text the HUD script sent as hex (so no quote or semicolon can break the
// console line). Bytes outside plain ASCII are dropped.
::WU.FromHex <- function( hex )
{
	local out = "";
	local digits = "0123456789abcdef";
	local h = hex.tolower();
	for ( local i = 0; i + 1 < h.len() && out.len() < 200; i += 2 )
	{
		local a = digits.find( h.slice( i, i + 1 ) );
		local b = digits.find( h.slice( i + 1, i + 2 ) );
		if ( a == null || b == null ) return out;
		local c = a * 16 + b;
		if ( c >= 32 && c <= 126 ) out += ::WU_ASCII.slice( c - 32, c - 31 );
	}
	return out;
}

// ---------------------------------------------------------------------------
// The movements kept on each map: from the launcher (WU_DATA.mine), and the
// ones kept or deleted in this game.

::WU.MineLoad <- function()
{
	if ( mineFrom == token ) return;
	mineFrom = token;
	mine = {};
	mineAdd = {};
	if ( data == null || !( "mine" in data ) ) return;
	foreach ( m, list in data.mine )
	{
		mine[ m ] <- [];
		foreach ( x in list )
			if ( "name" in x && "p" in x && x.p.len() >= 2 ) mine[ m ].append( { name = x.name, p = x.p } );
	}
}

::WU.MineList <- function( m )
{
	MineLoad();
	return ( m in mine ) ? mine[ m ] : [];
}

// Why there is no room for one more on map m, or null when there is.
::WU.MineRoom <- function( m )
{
	MineLoad();
	local here = MineList( m ).len();
	local total = -1;
	if ( data != null && "mineCount" in data )
	{
		local add = ( m in mineAdd ) ? mineAdd[ m ] : 0;
		local was = ( m in data.mineCount ) ? data.mineCount[ m ] + add : 0;
		if ( was > here ) here = was;
		if ( "total" in data.mineCount )
		{
			total = data.mineCount.total;
			foreach ( k, v in mineAdd ) total += v;
		}
	}
	if ( total >= ::WU_REC_TOTAL ) return "You have " + ::WU_REC_TOTAL + " movements, the most the launcher keeps. Delete a few on its Warm-up page first.";
	if ( here >= ::WU_REC_PER_MAP ) return "You have " + ::WU_REC_PER_MAP + " movements on this map, the most it keeps. Delete one first.";
	return null;
}

::WU.MineCounted <- function( m, change )
{
	mineAdd[ m ] <- ( ( m in mineAdd ) ? mineAdd[ m ] : 0 ) + change;
}

// A number for a kept or deleted movement that no other one in this routine
// has: the drill number, then the game time (which starts again on each map)
// and a count (review round 2: two maps could give the same one before).
::WU.RecId <- function()
{
	rec.id++;
	return ( index % 200 ) * 10000000 + ( Time() * 10 ).tointeger() % 100000 * 100 + rec.id % 100;
}

::WU.MineFind <- function( m, what )
{
	local list = MineList( m );
	local text = CleanName( what ).tolower();
	if ( text == "" ) return null;
	local n = 0;
	local digitsOnly = true;
	for ( local i = 0; i < text.len(); i++ ) if ( text[ i ] < '0' || text[ i ] > '9' ) digitsOnly = false;
	if ( digitsOnly )
	{
		n = text.tointeger();
		return ( n >= 1 && n <= list.len() ) ? list[ n - 1 ] : null;
	}
	foreach ( x in list ) if ( x.name.tolower() == text ) return x;
	return null;
}

// ---------------------------------------------------------------------------
// Recording.

::WU.RecReset <- function()
{
	rec.on = false;
	rec.armed = false;
	rec.armAt = null;
	rec.pts = [];
	rec.last = null;
	rec.pending = null;
}

::WU.RecStart <- function()
{
	local h = FindHuman();
	if ( h == null || h.GetHealth() <= 0 ) { Say( "Wait until you are alive, then type !start again." ); return; }
	if ( rec.on || rec.armed ) { Say( "Already recording. Type !finish when you are done, or !cancel." ); return; }
	if ( "trail" in extra && extra.trail != null ) StopTrail( false );
	rec.pending = null;
	rec.pts = [];
	rec.armed = true;
	rec.armAt = h.GetOrigin();
	Say( "Ready. Recording starts the moment you move. Type !finish at the end." );
	Tip( "Recording starts when you move", 2.0 );
}

::WU.RecKeep <- function( p, now )
{
	local t = ( ( now - rec.at ) * 10 ).tointeger();
	rec.pts.append( [ p.x.tointeger(), p.y.tointeger(), p.z.tointeger(), t ] );
	rec.last = p;
}

// Every think (ten times a second) while a recording is armed or running.
::WU.RecStep <- function( h, now )
{
	if ( rec.pending != null ) { DrawRec( rec.pending.p, now, true ); return; }
	if ( !rec.armed && !rec.on ) return;
	if ( h == null ) return;
	local pos = h.GetOrigin();
	if ( rec.armed )
	{
		if ( h.GetHealth() <= 0 ) { rec.armed = false; Say( "Recording called off: you died. Type !start to try again." ); return; }
		if ( ( pos - rec.armAt ).Length() < 6.0 ) return;
		rec.armed = false;
		rec.on = true;
		rec.at = now;
		rec.pts = [];
		rec.last = null;
		rec.sample = rec.armAt;
		RecKeep( rec.armAt, now );
		Tip( "Recording", 1.5 );
		Log( "rec|start|" + map );
	}
	// Moved further than anyone can run in a tenth of a second: put
	// somewhere by the drill, a death or a new round.
	local prev = rec.sample;
	rec.sample = pos;
	if ( h.GetHealth() <= 0 ) { Say( "You died, so the recording stopped there." ); RecFinish( now ); return; }
	if ( prev != null && ( pos - prev ).Length() > 260.0 ) { Say( "You were moved, so the recording stopped there." ); RecFinish( now ); return; }
	local d = ( pos - rec.last ).Length();
	if ( d >= 24.0 )
	{
		local keep = d >= 128.0 || fabs( pos.z - rec.last.z ) >= 12.0;
		if ( !keep && rec.pts.len() >= 2 )
		{
			local a = rec.pts[ rec.pts.len() - 2 ];
			local b = rec.last;
			local turn = Gap( atan2( b.y - a[ 1 ], b.x - a[ 0 ] ) * 57.29578, atan2( pos.y - b.y, pos.x - b.x ) * 57.29578 );
			keep = turn > 15.0;
		}
		if ( keep ) RecKeep( pos, now );
	}
	if ( rec.pts.len() >= ::WU_REC_MAX_POINTS - 1 || now - rec.at >= ::WU_REC_MAX_SECS )
	{
		Say( "That is as long as one movement can be, so the recording stopped there." );
		RecFinish( now );
		return;
	}
	// The trail so far, pale, behind you.
	if ( now - rec.drawAt >= 0.25 )
	{
		rec.drawAt = now;
		local from = rec.pts.len() > 24 ? rec.pts.len() - 24 : 0;
		for ( local i = from; i + 1 < rec.pts.len(); i++ )
			TrailPiece( V( rec.pts[ i ] ), V( rec.pts[ i + 1 ] ), 170, 200, 255 );
		if ( rec.pts.len() > 0 ) TrailPiece( V( rec.pts[ rec.pts.len() - 1 ] ), pos, 170, 200, 255 );
	}
}

// The recording of your own movement is done: cleans it up and saves it.
::WU.RecFinish <- function( now )
{
	if ( rec.armed ) { rec.armed = false; Say( "You had not moved yet, so there is nothing to keep. Type !start to try again." ); return; }
	if ( !rec.on ) { Say( "Nothing is recording. Type !start first." ); return; }
	rec.on = false;
	local h = FindHuman();
	if ( h != null && h.GetHealth() > 0 )
	{
		local pos = h.GetOrigin();
		if ( rec.last == null || ( pos - rec.last ).Length() >= 8.0 ) RecKeep( pos, now );
	}
	local len = 0.0;
	for ( local i = 0; i + 1 < rec.pts.len(); i++ ) len += ( V( rec.pts[ i + 1 ] ) - V( rec.pts[ i ] ) ).Length();
	if ( rec.pts.len() < 2 || len < 64.0 )
	{
		rec.pts = [];
		Say( "That was too short to keep. Type !start to try again." );
		return;
	}
	rec.pending = { p = rec.pts, map = map };
	rec.pts = [];
	rec.drawAt = -10.0;
	local secs = rec.pending.p[ rec.pending.p.len() - 1 ][ 3 ] / 10.0;
	Log( "rec|finish|" + rec.pending.p.len() + "|" + format( "%.1f", secs ) );
	Say( "Got it: " + format( "%.1f", secs ) + " seconds. The trail is on the floor, blue ring at the start and gold at the end." );
	Say( "Type !name and a name to keep it, for example !name mid to window. Or !cancel to bin it." );
	Tip( "Type !name and a name to keep it", 3.0 );
}

::WU.RecCancel <- function()
{
	if ( !rec.on && !rec.armed && rec.pending == null ) { Say( "Nothing to cancel." ); return; }
	RecReset();
	Say( "Recording thrown away." );
}

// Reads the name typed for a movement and writes the recording to the console,
// where the launcher picks it up.
::WU.RecName <- function( raw )
{
	if ( rec.on || rec.armed ) { Say( "Type !finish first, then !name." ); return; }
	if ( rec.pending == null ) { Say( "There is nothing to name. Type !start to record a movement." ); return; }
	local name = CleanName( raw );
	if ( name.len() < 2 ) { Say( "Give it a name after !name, 2 to 24 letters or numbers. For example !name mid to window." ); return; }
	if ( Blocked( name ) ) { Say( "Pick another name for that one." ); return; }
	local m = rec.pending.map;
	if ( MineFind( m, name ) != null ) { Say( "You already have one called " + name + " here. Pick another name, or !delete that one first." ); return; }
	local full = MineRoom( m );
	if ( full != null ) { Say( full ); return; }
	// Short lines for the console log; the launcher puts them back together.
	local id = RecId();
	local p = rec.pending.p;
	local part = 0;
	local line = "";
	local n = 0;
	foreach ( q in p )
	{
		line += ( n > 0 ? ";" : "" ) + q[ 0 ] + "," + q[ 1 ] + "," + q[ 2 ] + "," + q[ 3 ];
		n++;
		if ( n >= 32 ) { Log( "recpart|" + id + "|" + part + "|" + line ); part++; line = ""; n = 0; }
	}
	if ( n > 0 ) { Log( "recpart|" + id + "|" + part + "|" + line ); part++; }
	Log( "recsave|" + id + "|" + part + "|" + p.len() + "|" + m + "|" + name );
	MineLoad();
	if ( !( m in mine ) ) mine[ m ] <- [];
	mine[ m ].append( { name = name, p = p } );
	MineCounted( m, 1 );
	rec.pending = null;
	Say( "Kept as \"" + name + "\". Type !play " + name + " to run it. It is on the launcher's Warm-up page too, with a code to share it." );
}

// ---------------------------------------------------------------------------
// Drawing.

// One straight piece of trail, cut into strips the way the route line is.
::WU.TrailPiece <- function( p, q, cr, cg, cb, life = 0.6 )
{
	local d = q - p;
	local len = d.Length();
	if ( len < 1.0 ) return;
	local flat = sqrt( d.x * d.x + d.y * d.y );
	if ( !noAngles )
	{
		try
		{
			DebugDrawBoxAngles( p + Vector( 0, 0, 1.5 ), Vector( 0, -2.5, 0 ), Vector( len, 2.5, 1 ),
				Vector( -atan2( d.z, flat < 0.01 ? 0.01 : flat ) * 57.29578, atan2( d.y, d.x ) * 57.29578, 0 ), cr, cg, cb, 255, life );
			return;
		}
		catch ( err ) { noAngles = true; }
	}
	for ( local k = 0.0; k < len; k += 10.0 )
		DebugDrawBox( p + d * ( k / len ) + Vector( 0, 0, 1 ), Vector( -3, -3, 0 ), Vector( 3, 3, 1 ), cr, cg, cb, 255, life );
}

// A whole recorded trail with its start and end, only the pieces you can
// see and at most 70 of them (the game stops past about 900 boxes).
::WU.DrawRec <- function( p, now, rings )
{
	if ( now - rec.drawAt < 0.25 ) return;
	rec.drawAt = now;
	local h = FindHuman();
	local eye = h != null ? Eye( h ) : null;
	local drawn = 0;
	for ( local i = 0; i + 1 < p.len() && drawn < 70; i++ )
	{
		local a = V( p[ i ] );
		local b = V( p[ i + 1 ] );
		local mid = ( a + b ) * 0.5;
		if ( eye != null && TraceLine( eye, mid + Vector( 0, 0, 3 ), h ) < 0.98 && Flat( eye, mid ) > 160 ) continue;
		TrailPiece( a, b, 78, 130, 255 );
		drawn++;
	}
	if ( !rings || noAngles ) return;
	RoundRing( V( p[ 0 ] ), 20.0, 3.0, 78, 130, 255 );
	GoalMark( V( p[ p.len() - 1 ] ) );
}

// ---------------------------------------------------------------------------
// Running a movement: the My movements drill.

::WU.PlayTrail <- function( x )
{
	if ( task == null || task.type != "mymove" ) { Say( "Your movements run in a My movements drill. Add one on the launcher's Warm-up page." ); return; }
	if ( rec.on || rec.armed ) { Say( "Type !finish or !cancel first." ); return; }
	rec.pending = null;
	extra.trail <- { name = x.name, p = x.p };
	arena = null;
	local secs = x.p[ x.p.len() - 1 ][ 3 ] / 10.0;
	Say( "Running \"" + x.name + "\". Follow the blue line to the gold ring. Recorded in " + format( "%.1f", secs ) + " seconds; the white marker shows that pace. !stop to stop." );
	Log( "play|" + x.name + "|" + x.p.len() );
}

::WU.StopTrail <- function( say )
{
	if ( !( "trail" in extra ) || extra.trail == null ) { if ( say ) Say( "Nothing is running. Type !moves to see yours." ); return; }
	extra.trail = null;
	arena = null;
	if ( say ) Say( "Stopped. Free roam: !start to record, !moves to list yours." );
}

::WU.BuildMine <- function()
{
	if ( !( "trail" in extra ) || extra.trail == null ) return null;
	local raw = extra.trail.p;
	local pts = [];
	foreach ( q in raw ) pts.append( Vector( q[ 0 ], q[ 1 ], q[ 2 ] + 1 ) );
	local a = Arena( extra.trail.name, pts[ 0 ], Yaw( pts[ 0 ], pts[ 1 ] ), [], { kind = "run" } );
	a.mine <- true;
	a.times <- [];
	foreach ( q in raw ) a.times.append( q[ 3 ] / 10.0 );
	a.paceAt <- -10.0;
	SetLine( a, pts );
	return a;
}

// Every think during a run of your own movement: the pace marker (where you
// were at this time when you recorded it), the start ring, and leaving the
// trail.
::WU.StepMine <- function( h, now, rel )
{
	local a = arena;
	if ( !( "mine" in a ) || a.phase != "play" ) return;
	if ( now - a.paceAt >= 0.1 )
	{
		a.paceAt = now;
		local n = a.times.len();
		local at = null;
		for ( local i = 0; i + 1 < n; i++ )
		{
			if ( rel < a.times[ i ] || rel > a.times[ i + 1 ] ) continue;
			local span = a.times[ i + 1 ] - a.times[ i ];
			local f = span > 0 ? ( rel - a.times[ i ] ) / span : 0.0;
			at = a.pts[ i ] + ( a.pts[ i + 1 ] - a.pts[ i ] ) * f;
			break;
		}
		if ( at != null && !noAngles )
		{
			try { DebugDrawBoxAngles( at + Vector( 0, 0, 40 ), Vector( -5, -5, -5 ), Vector( 5, 5, 5 ), Vector( 45, 45, 0 ), 240, 245, 255, 255, 0.15 ); }
			catch ( err ) { noAngles = true; }
		}
		if ( rel < 3.0 ) RoundRing( a.pts[ 0 ], 20.0, 3.0, 78, 130, 255 );
	}
	// Well away from the next bit of trail: start again.
	if ( rel > 1.5 )
	{
		local near = false;
		local last = a.pts.len() - 1;
		local pos = h.GetOrigin();
		for ( local i = a.prog; i <= last && i <= a.prog + 8; i++ )
			if ( Flat( pos, a.pts[ i ] ) < 420 ) near = true;
		if ( !near ) Fail( now, "Off the trail" );
	}
}

// Run of your own movement finished: the time against the recording.
::WU.MineDone <- function( rel )
{
	local a = arena;
	local took = a.times[ a.times.len() - 1 ];
	local diff = rel - took;
	local word = diff <= 0 ? format( "%.1f faster than", -diff ) : format( "%.1f slower than", diff );
	Tip( "Run done in " + format( "%.1f", rel ) + " seconds\n" + word + " the recording", 2.5 );
	Log( "minerun|" + a.label + "|" + ( rel * 10 ).tointeger() + "|" + ( took * 10 ).tointeger() );
}

// A movement picked as the route of a route drill (Prefires, Entry Frag,
// Crossfire, Quick Clears, Clutches), as a map route: points about 100 units
// apart (as the map routes have them, so finding spots along it costs the
// same), with the start and end kept. Null when none is picked or it is not
// on this map.
::WU.OwnRoute <- function()
{
	if ( task == null || !( "move" in task ) || task.move == "" || task.type == "mymove" ) return null;
	if ( "ownRoute" in extra ) return extra.ownRoute;
	local x = MineFind( task.map, task.move );
	extra.ownRoute <- null;
	if ( x == null ) { Log( "error|own route " + task.move + " not found" ); return null; }
	local pts = [ x.p[ 0 ] ];
	for ( local i = 1; i < x.p.len() - 1; i++ )
	{
		local a = pts[ pts.len() - 1 ];
		local q = x.p[ i ];
		local dx = q[ 0 ] - a[ 0 ]; local dy = q[ 1 ] - a[ 1 ]; local dz = q[ 2 ] - a[ 2 ];
		if ( dx * dx + dy * dy >= 100.0 * 100.0 || fabs( dz ) >= 48.0 ) pts.append( q );
	}
	pts.append( x.p[ x.p.len() - 1 ] );
	if ( pts.len() < 3 ) { Log( "error|own route " + task.move + " too short" ); return null; }
	extra.ownRoute = { name = x.name, pts = pts, side = extra.side, site = "" };
	Log( "own route|" + x.name + "|" + pts.len() );
	return extra.ownRoute;
}

// Free roam (no movement picked): a reminder now and then.
::WU.StepFreeMine <- function( now )
{
	if ( !( "freeTold" in extra ) ) extra.freeTold <- -100.0;
	if ( now - extra.freeTold < 90.0 || rec.on || rec.armed || rec.pending != null ) return;
	extra.freeTold = now;
	local n = MineList( map ).len();
	Say( "Free roam. Type !start to record a movement" + ( n > 0 ? ", or !moves to see your " + n + " on this map." : "." ) + " !help for the rest." );
}

// ---------------------------------------------------------------------------
// Commands from the chat (WU_Chat) or the console (wu_rec <word> <name>).

::WU.MineHelp <- function()
{
	Say( "My movements: !start records (it starts when you move), !finish stops and draws the trail, !name <name> keeps it, !cancel bins it." );
	Say( "!moves lists yours on this map, !play <name or number> runs one, !stop stops it, !delete <name> deletes one. Share codes are on the launcher's Warm-up page." );
}

::WU.MineMoves <- function()
{
	local list = MineList( map );
	if ( list.len() == 0 ) { Say( "No movements kept on " + Pretty( map ) + " yet. Type !start to record one." ); return; }
	local line = "";
	foreach ( i, x in list )
	{
		local bit = ( i + 1 ) + ". " + x.name + " (" + format( "%.0f", x.p[ x.p.len() - 1 ][ 3 ] / 10.0 ) + "s)";
		if ( line.len() + bit.len() > 180 ) { Say( line ); line = ""; }
		line += ( line == "" ? "" : ", " ) + bit;
	}
	if ( line != "" ) Say( line );
}

::WU.MineDelete <- function( raw )
{
	local x = MineFind( map, raw );
	if ( x == null ) { Say( "No movement called " + CleanName( raw ) + " on this map. !moves lists them." ); return; }
	if ( "trail" in extra && extra.trail != null && extra.trail.name == x.name ) StopTrail( false );
	local list = mine[ map ];
	local keep = [];
	foreach ( y in list ) if ( y != x ) keep.append( y );
	mine[ map ] = keep;
	MineCounted( map, -1 );
	Log( "recdel|" + RecId() + "|" + map + "|" + x.name );
	Say( "Deleted \"" + x.name + "\"." );
}

// How many real people are in the game. Bots are cs_bot, people are player.
::WU.People <- function()
{
	local n = 0;
	local ent = null;
	while ( ( ent = Entities.FindByClassname( ent, "player" ) ) != null ) n++;
	return n;
}

::WU_Chat <- function( word, hex )
{
	local c = ::WU;
	if ( !c.booted || c.state == "off" ) return;
	// Chat from anyone but you never counts (review round 2): the HUD script
	// only passes on your own lines, and with another person in the game
	// nothing is taken at all.
	if ( c.People() > 1 ) { c.Say( "Movement commands only work when you are the only person in the game." ); return; }
	local arg = c.FromHex( hex );
	local now = Time();
	try
	{
		if ( word == "help" ) c.MineHelp();
		else if ( word == "start" || word == "record" ) c.RecStart();
		else if ( word == "finish" || word == "done" ) c.RecFinish( now );
		else if ( word == "cancel" ) c.RecCancel();
		else if ( word == "name" || word == "save" ) c.RecName( arg );
		else if ( word == "moves" || word == "list" ) c.MineMoves();
		else if ( word == "play" || word == "run" )
		{
			local x = c.MineFind( c.map, arg );
			if ( x == null ) c.Say( arg == "" ? "Say which one: !play <name or number>. !moves lists them." : "No movement called " + c.CleanName( arg ) + " on this map. !moves lists them." );
			else c.PlayTrail( x );
		}
		else if ( word == "stop" ) c.StopTrail( true );
		else if ( word == "delete" || word == "remove" ) c.MineDelete( arg );
		else if ( word == "share" ) c.Say( "Share codes are on the launcher's Warm-up page, under My movements. Copy one and send it to a friend." );
	}
	catch ( e ) { c.Log( "error|chat|" + e ); }
}
