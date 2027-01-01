// ---------------------------------------------------------------------------
// Cut-out targets (3 Dec 2026). The pieces are the game's own shooting range
// targets (models/props/props_gameplay/target_t_* and target_ct_*). They
// cannot take damage, so they only show where to shoot; the invisible bot
// inside takes the hits. A piece is made with prop_dynamic_create, one at a
// time (it appears where you look), then moved onto the bot, turned to face
// you and made see-through to bullets.
::WU.propQ <- [];
::WU.propCur <- null;
::WU.tprops <- [];
::WU.propLate <- null;

::WU.Cutout <- function( e, b )
{
	EntFireByHandle( b, "AddOutput", "rendermode 10", 0.0, null, null );
	EntFireByHandle( b, "DisableShadow", "", 0.0, null, null );
	local strip = Entities.CreateByClassname( "player_weaponstrip" );
	if ( strip != null ) { EntFireByHandle( strip, "Strip", "", 0.0, b, b ); EntFireByHandle( strip, "Kill", "", 0.5, null, null ); }
	local side = b.GetTeam() == 2 ? "t" : "ct";
	local h = FindHuman();
	local yaw = h != null ? Yaw( e.spot, h.GetOrigin() ) : 0.0;
	foreach ( part in [ "legs", "stomach", "chest", "head" ] )
		propQ.append( { model = "props/props_gameplay/target_" + side + "_" + part + ".mdl", pos = e.spot, yaw = yaw, owner = e } );
}

::WU.PropStep <- function()
{
	local now = Time();
	// Target bots are frozen inside their cut-outs (5 Dec 2026, owner's
	// clip: the invisible bots were moved off their spots while the cut-outs
	// stood still, so shots on the cardboard hit nothing). Every tick a
	// target bot that has moved even a little is put straight back on its
	// spot with no speed, so the cardboard and the bot always match.
	if ( task != null && IsTargets() && arena != null && "roster" in arena )
		foreach ( e in arena.roster )
		{
			if ( e.state != "up" || e.ent == null || !e.ent.IsValid() || e.ent.GetHealth() <= 0 ) continue;
			local b = e.ent;
			local o = b.GetOrigin();
			local v = b.GetVelocity();
			if ( Flat( o, e.spot ) > 0.5 || v.x * v.x + v.y * v.y > 1.0 )
			{
				b.SetVelocity( Vector( 0, 0, v.z < 0 ? v.z : 0 ) );
				b.SetOrigin( Vector( e.spot.x, e.spot.y, o.z ) );
			}
		}
	// Pieces of a target that has died or gone are taken away.
	local owned = {};
	if ( arena != null && "roster" in arena )
		foreach ( e in arena.roster )
		{
			if ( !( "props" in e ) || e.props.len() == 0 ) continue;
			if ( e.state == "dead" || e.state == "gone" || e.ent == null || !e.ent.IsValid() || e.ent.GetHealth() <= 0 )
			{
				ClearProps( e.props );
				e.props = [];
				continue;
			}
			foreach ( x in e.props ) if ( x != null && x.IsValid() ) owned[ x ] <- true;
		}
	// Any piece that no live target owns is taken away, so no cardboard is
	// ever left standing with nothing inside it to hit (5 Dec 2026).
	if ( tprops.len() > 0 )
	{
		local keep = [];
		foreach ( x in tprops )
		{
			if ( x == null || !x.IsValid() ) continue;
			if ( x in owned ) keep.append( x );
			else x.Destroy();
		}
		tprops = keep;
	}
	// A piece asked for just before the drill moved on still turns up a
	// moment later where you were looking. Nobody owns it, so it is taken
	// away as soon as it comes (5 Dec 2026).
	if ( propLate != null )
	{
		if ( now - propLate.at > 3.0 ) propLate = null;
		else
			foreach ( x in EntsOf( [ "prop_dynamic", "prop_dynamic_override" ] ) )
			{
				if ( x in propLate.before || Has( tprops, x ) ) continue;
				local m = x.GetModelName();
				if ( m != null && m.find( propLate.model ) != null ) { x.Destroy(); propLate = null; break; }
			}
	}
	if ( propCur == null )
	{
		if ( propQ.len() == 0 ) return;
		propCur = propQ.remove( 0 );
		propCur.at <- now;
		local o = propCur.owner;
		if ( o != null && ( o.state == "dead" || o.state == "gone" ) ) { propCur = null; return; }
		local before = {};
		foreach ( x in EntsOf( [ "prop_dynamic", "prop_dynamic_override" ] ) ) before[ x ] <- true;
		propCur.before <- before;
		propCur.at <- now;
		Sv( "sv_cheats 1; prop_dynamic_create " + propCur.model );
		return;
	}
	local w = propCur;
	if ( now - w.at < 0.03 ) return;
	local found = null;
	// What prop_dynamic_create makes is never found by FindByClassname in
	// this game, so every piece was "did not come" and lay where you looked,
	// on the floor at your feet, and the Recoil Trainer had no target (4 Dec
	// 2026, play test). It is found by walking the whole list instead, as a
	// new entity with the right model.
	foreach ( x in EntsOf( [ "prop_dynamic", "prop_dynamic_override" ] ) )
	{
		if ( x in w.before || Has( tprops, x ) ) continue;
		local m = x.GetModelName();
		if ( m != null && m.find( w.model ) != null ) { found = x; break; }
	}
	if ( found == null )
	{
		if ( now - w.at > 2.0 ) { Log( "prop|did not come|" + w.model ); propCur = null; }
		return;
	}
	propCur = null;
	local o = w.owner;
	if ( o != null && ( o.state == "dead" || o.state == "gone" ) ) { found.Destroy(); return; }
	found.SetOrigin( w.pos );
	found.SetAngles( 0, w.yaw, 0 );
	EntFireByHandle( found, "DisableCollision", "", 0.0, null, null );
	EntFireByHandle( found, "DisableShadow", "", 0.0, null, null );
	tprops.append( found );
	if ( o != null ) { if ( !( "props" in o ) ) o.props <- []; o.props.append( found ); }
}

::WU.ClearProps <- function( list )
{
	foreach ( x in list ) if ( x != null && x.IsValid() ) x.Destroy();
}

// Every entity of these kinds, found by walking the whole list (4 Dec 2026).
// Needed for what prop_dynamic_create makes: FindByClassname never finds it.
::WU.EntsOf <- function( classes )
{
	local out = [];
	local x = null;
	while ( ( x = Entities.Next( x ) ) != null )
		if ( Has( classes, x.GetClassname() ) ) out.append( x );
	return out;
}

// Whether a list holds a thing. This game's Squirrel has no find on lists
// (4 Dec 2026, play test: "the index 'find' does not exist").
::WU.Has <- function( list, v )
{
	foreach ( y in list ) if ( y == v ) return true;
	return false;
}

::WU.ClearAllProps <- function()
{
	// A piece already asked for still turns up; it is taken away when it
	// does (5 Dec 2026).
	if ( propCur != null && "before" in propCur ) propLate = { model = propCur.model, before = propCur.before, at = Time() };
	ClearProps( tprops );
	tprops = [];
	propQ = [];
	propCur = null;
}

::WU.Tip <- function( text, secs = 3.0 )
{
	ScriptPrintMessageCenterAll( text );
}

