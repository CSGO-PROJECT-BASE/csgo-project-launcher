// Prefires saved spots, made in the real game (23 Dec 2026). The rig's sight
// lines only see the map's walls, so its spots differed from the game's on
// every Mirage route; the game's own are the same every time. Start any Prefires
// drill on the map (bots on Harmless), then run this again and again from the
// console (script_execute csgo_project/lines_game) until it prints
// "LINES|done". Each run scans a few candidate spots of one route (SpotsScan),
// fewer if the game stopped the last run for taking too long, so no run goes
// over the game's script time limit. The last run of a route picks its spots
// from those scans exactly as PrefireLine does. Copy the LINE lines into
// lines_<map>.txt for tools/generate_prefire_lines.py. the owner's own routes come
// last, as "own:<name>", with every spot he marked plus the extra ones (OwnLine).
local W = ::WU;
if ( !( "LTL" in getroottable() ) || ::LTL.map != W.map )
{
	::LTL <- { map = W.map, list = [], i = 0, phase = 0, c = 0, raw = {}, pts = null, n = 0, size = 32, busy = false, stops = 0 };
	foreach ( r in W.M.routes ) if ( !( "bots" in r ) ) ::LTL.list.append( r );
	// the owner's own routes, for their extra spots (OwnLine, 23 Dec 2026).
	if ( "prefire" in W.M ) foreach ( r in W.M.prefire ) ::LTL.list.append( r );
}
local L = ::LTL;
if ( L.i >= L.list.len() ) { printl( "LINES|done|" + L.map + "|" + L.n + "|stopped " + L.stops ); printl( "lines " + L.n ); return; }
local r = L.list[ L.i ];
local enemy = r.side == "t" ? "ct" : "t";
local own = "bots" in r;
// OwnLine only uses the wide scan.
local reach = own ? [ 1500.0 ] : [ 800.0, 1150.0, 1500.0 ];
// The last run was stopped by the game's time limit: do half as much.
if ( L.busy ) { L.stops++; if ( L.size > 1 ) L.size = L.size / 2; printl( "LINES|stopped|" + r.name + "|now " + L.size ); }
L.busy = true;
if ( L.pts == null ) { L.pts = W.FloorPts( r.pts ); L.raw = {}; L.phase = 0; L.c = 0; }
if ( L.phase < reach.len() )
{
	local d = reach[ L.phase ];
	if ( !( d in L.raw ) ) L.raw[ d ] <- [];
	local part = [];
	local total = W.SpotsScan( L.pts, enemy, d, 1, L.c, L.c + L.size, part );
	L.raw[ d ].extend( part );
	L.c += L.size;
	if ( L.c >= total ) { L.phase++; L.c = 0; }
	L.busy = false;
	printl( "LINES|scan|" + r.name + "|" + d + "|" + L.c + "/" + total );
	return;
}
// The pick itself stopped 3 times: give the route up, loudly (no LINE row, so
// generate_prefire_lines.py and the packer leave it to the game's own steps).
if ( L.stops > 0 && L.c < 0 && --L.c < -3 ) { printl( "LINES|given up|" + r.name ); L.i++; L.pts = null; L.busy = false; return; }
if ( L.c >= 0 ) L.c = -1;
local found = own ? W.OwnLine( L.pts, enemy, r.bots, L.raw ) : W.PrefireLine( L.pts, enemy, L.raw );
// most (made routes): the most bots the soft limit can have out at once, at
// most: a spot can be out from 2 points before it comes into view until the
// player is 2 points past it (where it is first seen or where it stands,
// whichever is later), as RunRoster and Behind do.
local most = 0;
if ( !own )
{
	local wins = [];
	foreach ( f in found )
	{
		local near = f.at; local nd = 999999999.0;
		for ( local k = 0; k < L.pts.len(); k++ ) { local d = W.Flat( L.pts[ k ], f.p ); if ( d < nd ) { nd = d; near = k; } }
		wins.append( [ f.at - 2, ( near > f.at ? near : f.at ) + 2 ] );
	}
	for ( local p = 0; p < L.pts.len(); p++ ) { local n = 0; foreach ( w in wins ) if ( p >= w[ 0 ] && p <= w[ 1 ] ) n++; if ( n > most ) most = n; }
}
local s = "LINE|" + ( own ? "own:" : "" ) + r.name + "|" + enemy + "|" + W.LineCheck( r ) + "|" + ( own ? "" : most + "|" );
foreach ( f in found ) s += format( "%.1f,%.1f,%.1f,%d;", f.p.x, f.p.y, f.p.z, f.at );
printl( s );
L.i++; L.pts = null; L.n++; L.busy = false;
