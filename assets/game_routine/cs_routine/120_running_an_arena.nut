// ---------------------------------------------------------------------------
// Running an arena.

// Bots that play for real. Stop the Push only falls back to that on a map
// with no route into the site; normally its bots are walked in by the script.
::WU.IsAi <- function()
{
	local t = task.type;
	return t == "clutch" || t == "defender" || ( t == "stoppush" && arena != null && !( "utility" in arena ) );
}
::WU.IsTargets <- function() { local t = task.type; return t == "pop" || t == "aimbotz" || t == "recoil"; }
::WU.Open <- function( e ) { return e.state != "dead" && e.state != "gone" && e.state != "down"; }

::WU.NewArena <- function()
{
	local t = task.type;
	local a = null;
	if ( t == "mymove" ) a = BuildMine();
	else if ( t in ::WU_PATH ) a = BuildPath();
	else if ( t in ::WU_HOLD ) a = BuildHold();
	if ( a == null ) return false;
	a.prog0 <- a.prog;
	local n = 0;
	foreach ( e in a.spec ) if ( e.role != "mate" ) n++;
	a.need = n < extra.need ? n : extra.need;
	arena = a;
	park = PickPark( a.start, a.pts );
	if ( t == "defender" && extra.need != n ) { extra.need = n; a.need = n; Sv( "bot_quota " + n ); }
	Log( "arena|" + arenaNo + "|" + a.label + "|" + n );
	return true;
}

// Trade needs one bot on your team (the team mate) and one on theirs.
::WU.SortTrade <- function()
{
	local mine = []; local theirs = [];
	foreach ( b in Bots() ) { if ( b.GetTeam() == team ) mine.append( b ); else if ( b.GetTeam() == botTeam ) theirs.append( b ); }
	if ( mine.len() == 0 && theirs.len() >= 2 ) { theirs[ 0 ].SetTeam( team ); Log( "trade|moved a bot to your team" ); }
	else if ( theirs.len() == 0 && mine.len() >= 2 ) { mine[ 0 ].SetTeam( botTeam ); Log( "trade|moved a bot to their team" ); }
	return mine.len() >= 1 && theirs.len() >= 1;
}

// Puts you and the bots in a new fight.
::WU.StartArena <- function( now )
{
	local a = arena;
	if ( "BB" in getroottable() )
		::BB.ReleaseAll();
	a.roster = [];
	foreach ( s in a.spec )
	{
		local e = clone s;
		e.ent <- null; e.state <- "new"; e.vis <- -1.0; e.seenAt <- -1.0; e.at <- 0.0;
		a.roster.append( e );
	}
	a.phase = "play"; a.at = now; a.lastDone = now; a.kills = 0; a.missed = 0; a.prog = a.prog0;
	if ( "endSince" in a ) delete a.endSince;  // a new go starts the end wait again (23 Dec 2026)
	foreach ( k in [ "lastSince", "seenAny", "quietTold" ] ) if ( k in a ) delete a[ k ];
	a.left <- false;
	a.tradeAt <- -1.0;
	a.mateWait <- now;
	a.mateSeen <- -1.0;
	local moved = !a.noTeleport || arenaDeaths > 0;
	// Put down a little above the floor on a spot you fit, so you are never
	// stuck in the ground or a wall (3 Dec 2026).
	// A Movement spot from the pro matches is where a pro's feet really
	// were, often on the very edge of a ledge, so it is used as it is.
	local exactSpot = a.kind == "move" && "mv" in a && a.mv != null && "exact" in a.mv.def;
	if ( moved ) PutHuman( exactSpot ? a.start : SafeStand( a.start ) + Vector( 0, 0, 6 ), a.yaw, a.pitch );
	Refill( moved );
	parked = {};
	foreach ( b in EnemyBots() ) if ( b.GetHealth() > 0 ) Park( b );
	if ( task.type == "trade" ) foreach ( b in Bots() ) if ( b.GetTeam() == team && b.GetHealth() > 0 ) Park( b );
	if ( "utility" in a ) foreach ( u in a.utility ) u.done <- false;
	// Utility Hold: smokes, fires and grenades from the last go are cleared
	// before the next one, on the same spot or a new one (3 Dec 2026).
	if ( task.type == "stoppush" ) ::WU_Clear();
	ClearAllProps();
	// Movement: every go (including "same spot again" and after a fall) shows
	// how to do the jump again when you reach the take-off (3 Dec 2026,
	// tester: it only ever showed the first time).
	if ( "mv" in a && a.mv != null )
	{
		a.mv.near = false;
		a.mv.onAt = -1.0; a.mv.stood = false; a.mv.landAt = -1.0; a.mv.reached <- false;
		if ( "legs" in a.mv ) { a.mv.leg = 0; a.mv.take = a.mv.legs[ 0 ].take; a.mv.land = a.mv.legs[ 0 ].land; a.mv.drawAt = -10.0; }
	}
	KillBomb();
	if ( "bomb" in a ) PlaceBomb( a.bomb );
	// Bots that play by themselves (Clutches, Site Anchor, Utility Hold
	// without utility) move from the start, or after the arena's release
	// time when it has one. This was the wrong way round, which kept them
	// frozen for the whole drill (1 Dec 2026, overnight test).
	if ( IsAi() ) Freeze( a.release > 0 );
	else Freeze( true );
	Shoot( false );
	lineAt = -10.0;
}

// The drills that are not about learning spots by heart get a new layout
// on the same route or spot after you die (20 Dec 2026). Before, the same
// bots stood in the same places in the same order until you got through, so
// the second try was a memory test: Entry Frag, Crossfire, Retake and
// Clutches all said "random" but were not after a death. Prefires and
// Swing Practice (the same spot again on purpose) and Quick Clears (one
// checkpoint at a time) keep theirs.
::WU_FRESH <- { angles = 1, xfire = 1, retake = 1, clutch = 1, quickfire = 1, blitz = 1, awpflick = 1, awphold = 1,
	quickscope = 1, transfer = 1, defender = 1, duels = 1, trade = 1 };

::WU.Fresh <- function()
{
	if ( !( task.type in ::WU_FRESH ) ) return false;
	local keep = arena;
	if ( "holdLeft" in extra ) extra.holdLeft++;
	if ( "rq" in extra && task.type == "duels" && extra.rq > 0 ) extra.rq--;
	if ( !NewArena() )
	{
		arena = keep;
		return false;
	}
	Log( "fresh|" + arenaNo );
	return true;
}

::WU.Fail <- function( now, why )
{
	arena.phase = "retry";
	arena.at = now;
	arenaDeaths++;
	Shoot( false );
	Log( "retry|" + arenaNo + "|" + why );
	Tip( why + "\nGo again" );
}

// True when the fight is over.
::WU.Cleared <- function( now )
{
	local a = arena;
	local took = ( ( now - a.at ) * 10 ).tointeger();
	a.phase = "clear";
	a.at = now;
	arenasDone++;
	arenaDeaths = 0;
	Shoot( false );
	Log( "clear|" + arenaNo + "|" + a.kills + "|" + a.missed + "|" + took );
	// 21 Dec 2026, game test: on Mirage's Sniper's Nest the Jiggle Trainer
	// bots were never in sight, three goes in a row (about a minute with
	// nothing to shoot). A hold where no bot was seen at all in a whole go
	// is left, and not picked again in this drill. Only if you stayed on
	// it: walk off and nothing comes in sight, but the hold is fine (review).
	local t = task.type;
	if ( a.kills == 0 && "hold" in extra && extra.hold != null && !( "left" in a && a.left )
		&& ( t == "quickfire" || t == "blitz" || t == "awphold" || t == "quickscope" || t == "awpflick" ) )
	{
		local any = false;
		foreach ( e in a.roster ) if ( e.role != "mate" && "vis" in e && e.vis >= 0 ) any = true;
		if ( !any )
		{
			if ( !( "blind" in extra ) ) extra.blind <- {};
			extra.blind[ HoldKey( extra.hold ) ] <- true;
			extra.holdLeft <- 0;
			Log( "skip|nothing in sight|" + t + "|" + ( "place" in extra.hold ? extra.hold.place : "" ) );
		}
	}
	if ( task.type == "rapid" ) segNo++;
	arenaNo++;
}

// Since when nothing has been in view in the last stretch of a route: the
// later of reaching that stretch and the last time any bot was in view.
::WU.Quiet <- function( a )
{
	if ( !( "lastSince" in a ) ) return 0.0;
	return ( "seenAny" in a && a.seenAny > a.lastSince ) ? a.seenAny : a.lastSince;
}

// One step of the fight, many times a second.
::WU.StepArena <- function( now )
{
	local h = FindHuman();
	if ( h == null ) return;
	local up = h.GetHealth() > 0;
	local a = arena;
	if ( a == null )
	{
		if ( !NewArena() )
		{
			Log( "error|no " + task.type + " data on " + map );
			ScriptPrintMessageChatAll( " \x0B[CS:GO Project]\x01 This map has nothing for " + TypeName( task.type ) + " yet, skipping it." );
			EndTask( "skip" );
		}
		return;
	}
	if ( a.phase == "wait" )
	{
		local ready = 0;
		foreach ( b in EnemyBots() ) if ( b.GetHealth() > 0 ) ready++;
		if ( task.type == "trade" && !SortTrade() && now - a.at < 8.0 ) return;
		if ( ( ready >= a.need || now - a.at > 8.0 ) && up ) StartArena( now );
		return;
	}
	if ( a.phase == "dead" )
	{
		if ( up && now - a.at > 0.5 && !Fresh() ) StartArena( now );
		return;
	}
	if ( a.phase == "retry" )
	{
		if ( now - a.at > 1.0 && !Fresh() ) StartArena( now );
		return;
	}
	if ( a.phase == "clear" )
	{
		if ( now - a.at > 1.0 ) arena = null;
		return;
	}
	if ( !up )
	{
		deaths++;
		arenaDeaths++;
		a.phase = "dead";
		a.at = now;
		Shoot( false );
		Log( "death|" + arenaNo );
		return;
	}

	local rel = now - a.at;
	local pos = h.GetOrigin();
	// Off the spot you were put on (a hold is skipped only if you stayed).
	if ( !a.left && ( Flat( pos, a.start ) > 160 || fabs( pos.z - a.start.z ) > 100 ) ) a.left = true;
	if ( a.line )
	{
		local last = a.pts.len() - 1;
		for ( local i = a.prog; i <= last && i <= a.prog + 5; i++ )
			if ( Flat( pos, a.pts[ i ] ) < 150 && fabs( pos.z - a.pts[ i ].z ) < 130 ) a.prog = i;
		// The end wait (23 Dec 2026, review): only while you stand at the last
		// point itself, within 64 units, and started again when you step off it.
		// Coming into the last stretch is not the end: bots there can still come
		// into view further in.
		local atEnd = a.prog >= last && Flat( pos, a.pts[ last ] ) < 64 && fabs( pos.z - a.pts[ last ].z ) < 130;
		if ( atEnd && !( "endSince" in a ) ) a.endSince <- now;
		else if ( !atEnd && "endSince" in a ) delete a.endSince;
		if ( a.prog >= last && !( "lastSince" in a ) ) a.lastSince <- now;
		if ( "lastSince" in a && !atEnd && !( "quietTold" in a ) && now - Quiet( a ) > 5.0 && task.type != "retake" && task.type != "clutch" )
		{
			local waiting = false;
			foreach ( e in a.roster ) if ( e.role == "static" && Open( e ) && e.vis < 0 && "seenFrom" in e ) waiting = true;
			if ( waiting ) { a.quietTold <- true; Tip( "Walk to the gold ring to finish the route", 3.0 ); }
		}
		if ( task.type != "clutch" || rel < 6.0 )
			DrawLine( a, now );
		if ( a.kind == "run" && a.prog >= last && Flat( pos, a.pts[ last ] ) < 100 )
		{
			kills++;
			ttkSum += rel; ttkCount++;
			if ( ttkBest == 0 || rel < ttkBest ) ttkBest = rel;
			if ( "mine" in a ) MineDone( rel );
			else Tip( "Run done in " + format( "%.1f", rel ) + " seconds", 2.5 );
			a.kills = 1;
			Cleared( now );
			return;
		}
	}
	if ( "mine" in a ) { StepMine( h, now, rel ); return; }
	if ( a.kind == "move" ) { StepMove( h, now, rel ); return; }
	if ( a.release > 0 && IsAi() ) Freeze( rel < a.release );
	if ( "utility" in a )
		foreach ( u in a.utility )
			if ( !u.done && rel >= u.at ) { u.done = true; ThrowLineup( u.n ); Log( "util|" + u.n.type + "|" + u.n.name ); }

	RunRoster( h, now, rel );
	if ( a.phase != "play" ) return;

	// Killing every bot you have reached finishes the zone (1 Dec 2026, tester
	// ask): no walking to the end of the route. A bot still waiting because its
	// spot is in plain view from where you already are can never come in
	// fairly, so once nothing else is alive or still ahead of you it is
	// dropped instead of keeping the zone open until the last point.
	if ( a.kind != "run" && !( "endless" in a ) && a.kills > 0 )
	{
		local alive = 0, ahead = 0, held = [];
		foreach ( e in a.roster )
		{
			if ( e.role == "mate" || !Open( e ) ) continue;
			if ( e.state != "new" ) alive++;
			else if ( "held" in e && e.held ) held.append( e );
			else ahead++;
		}
		if ( alive == 0 && ahead == 0 && held.len() > 0 )
		{
			foreach ( e in held ) e.state = "gone";
			Log( "skip|held at the end|" + held.len() );
		}
	}
	local open = 0;
	foreach ( e in a.roster ) if ( e.role != "mate" && Open( e ) ) open++;
	if ( a.kind != "run" && open == 0 && !( "endless" in a ) )
	{
		// Site Retake: the round is only won by defusing. The game's
		// scripts cannot see the use key, so standing at the bomb and
		// looking at it counts as the tap; it defuses straight away.
		if ( "bomb" in a )
		{
			if ( !AtBomb( h, a.bomb ) )
			{
				if ( !( "bombTold" in a ) ) { a.bombTold <- true; Tip( "Site clear, defuse the bomb", 2.5 ); }
				if ( a.limit > 0 && rel > a.limit ) Fail( now, "The bomb went off" );
				return;
			}
			Tip( "Defused with " + format( "%.1f", a.limit - rel ) + " seconds left", 2.5 );
			Log( "defuse|" + format( "%.1f", a.limit - rel ) );
			KillBomb();
		}
		Cleared( now );
		return;
	}
	if ( a.limit > 0 && rel > a.limit )
	{
		if ( a.surviveWin ) { Tip( "You held them off", 2.5 ); kills++; Cleared( now ); }
		else Fail( now, "bomb" in a ? "The bomb went off" : "Out of time" );
	}
}

// Behind you on the route: past both where a bot is first seen and the route
// point nearest where it stands, by more than 2 points (23 Dec 2026, review).
::WU.Behind <- function( a, e )
{
	if ( e.role != "static" || !( "seenFrom" in e ) ) return false;
	local at = ( "near" in e && e.near > e.seenFrom ) ? e.near : e.seenFrom;
	return a.prog > at + 2;
}

// Brings the bots in waves, and takes away those you walked past.
::WU.RunRoster <- function( h, now, rel )
{
	local a = arena;
	local eye = Eye( h );
	local busy = {};
	foreach ( e in a.roster )
		if ( e.ent != null && e.state != "new" && Open( e ) && e.ent.IsValid() ) busy[ e.ent.entindex() ] <- true;

	local seenLong = false;
	local blocked = false;
	local mateUp = false;
	local enemyUp = false;
	local mateEnt = null;
	// Prefires waves (23 Dec 2026): a bot you have walked well past (more than
	// 2 points) and cannot see now is taken away, not counted as a kill or a
	// miss, so its place goes to the next angle ahead. Otherwise, with 3 at
	// once, bots left alive behind you would keep the angles ahead empty.
	// Review: a bot behind you that is still in view stays, but no longer
	// counts against the cap (below), and one still waiting whose angle is
	// already behind you is left out before it ever comes in.
	local waves = "cap" in a && task.type == "prefire" && a.line;
	if ( waves )
		foreach ( e in a.roster )
		{
			if ( !Open( e ) || !Behind( a, e ) ) continue;
			if ( e.state == "new" ) { e.state = "gone"; Log( "skip|behind|prefire" ); continue; }
			if ( e.ent != null && e.ent.IsValid() && !See( eye, Head( e.ent.GetOrigin() ), h ) )
			{
				Park( e.ent ); e.state = "gone"; a.lastDone = now;
				Log( "skip|behind|prefire" );
			}
		}
	// Angle Trainer: at most this many bots out at once; the next spot along
	// the route fills as soon as one dies (1 Dec 2026).
	local live = 0;
	foreach ( e in a.roster )
		if ( e.role != "mate" && e.state != "new" && Open( e )
			&& !( waves && Behind( a, e ) ) ) live++;
	foreach ( e in a.roster ) if ( e.role == "mate" && e.state == "up" && e.ent != null && e.ent.IsValid() ) mateEnt = e.ent;
	// "One at a time" drills (Reactions, AWP Hold, Jiggle Trainer): the next
	// bot only comes in once the last one is dead or gone. Before, each one
	// came a tick after the one before, so they all stood in the same cover
	// inside each other and could not move (1 Dec 2026, overnight test).
	local seqUp = false;
	foreach ( e in a.roster ) if ( e.seq && e.state != "new" && Open( e ) ) seqUp = true;
	foreach ( e in a.roster )
	{
		if ( !Open( e ) ) continue;
		if ( e.state == "new" )
		{
			e.held <- false;
			// Prefires soft limit (23 Dec 2026): one whose angle is two points or
			// less from coming into view comes in anyway (see 110).
			if ( "cap" in a && e.role != "mate" && live >= a.cap
				&& !( "soft" in a && "seenFrom" in e && a.prog >= e.seenFrom - 2 ) ) continue;
			if ( e.seq )
			{
				if ( blocked || seqUp ) continue;
				blocked = true;
				if ( now - a.lastDone < e.t ) continue;
				// AWP Flick: waits until you are back on the angle you hold.
				if ( "aimAt" in e && now - a.lastDone < e.t + 4.0 && Gap( ViewYaw( h ), e.aimAt ) > 15.0 ) continue;
			}
			else
			{
				if ( e.t > rel ) continue;
				if ( e.trig >= 0 && a.prog < e.trig ) continue;
			}
			// A swinger on a route only comes in while its cover is out of
			// the player's sight, so nobody pops in looking at you. If the
			// player has walked well past it by then, it is left out
			// (1 Dec 2026).
			if ( e.role == "peek" && e.hide != null && e.trig >= 0
				&& ( Clear( eye, Head( e.hide ), h ) || Clear( eye, e.hide + Vector( 0, 0, 36 ), h ) ) )
			{
				if ( a.prog >= e.trig + 5 ) e.state = "gone";
				e.held <- true;
				continue;
			}
			// On a hold, a bot whose cover turns out to be in plain view from
			// where you really stand is left out instead of standing there in
			// the open (1 Dec 2026, overnight test: AWP Hold, Jiggle Trainer).
			if ( ( e.role == "peek" || e.role == "cross" ) && e.hide != null && e.trig < 0 && task.type != "trade"
				&& ( Clear( eye, Head( e.hide ), h ) || Clear( eye, e.hide + Vector( 0, 0, 36 ), h ) ) )
			{
				e.state = "gone";
				Log( "skip|cover in view|" + task.type );
				continue;
			}
			// A bot on a walk route never appears in front of the player's
			// eyes: Entry Frag fills the next spot as one dies, and Quick
			// Clears places each checkpoint's bots while you are already
			// walking. A spot already in view waits until it is out of sight,
			// and is left out once you have walked past it or reached the end
			// (1 Dec 2026, seen in the overnight test).
			if ( e.role == "static" && "seenFrom" in e
				&& ( Clear( eye, Head( e.spot ), h ) || Clear( eye, e.spot + Vector( 0, 0, 36 ), h ) ) )
			{
				if ( a.prog > e.seenFrom + 2 || a.prog >= e.lastAt - 1 ) e.state = "gone";
				else if ( a.prog >= e.seenFrom ) e.held <- true;
				continue;
			}
			// The spawn sweep (3 Dec 2026, owner's ask), for every bot in every
			// mode except the targets of Target Practice, Aim Botz and the
			// Recoil Trainer, and your own team mate:
			//  - It is only put on a spot a whole player fits on, on the
			//    floor, never in a wall, the ground or the air (SafeStand,
			//    worked out once per bot).
			//  - It only comes in while the place it comes in at is out of
			//    your sight. One that would pop up in view walks out of cover
			//    instead if there is cover beside it; otherwise it waits, and
			//    is left out after 4 seconds in view, so a go never gets stuck.
			if ( !IsTargets() && e.role != "mate" )
			{
				if ( !( "fit" in e ) )
				{
					e.fit <- true;
					e.spot = SafeStand( e.spot );
					if ( e.hide != null )
					{
						e.hide = SafeStand( e.hide );
						// Moving the cover onto a place a player fits could bring
						// it into your view; on a hold such a bot is left out
						// (4 Dec 2026, play test: in Jiggle Trainer the bots stood
						// in plain view the whole time and only stepped a little).
						if ( ( e.role == "peek" || e.role == "cross" ) && e.trig < 0 && task.type != "trade"
							&& ( Clear( eye, Head( e.hide ), h ) || Clear( eye, e.hide + Vector( 0, 0, 36 ), h ) ) )
						{
							e.state = "gone";
							Log( "skip|cover in view after fit|" + task.type );
							continue;
						}
					}
				}
				local at = ( e.role == "peek" || e.role == "cross" || e.role == "duel" ) && e.hide != null ? e.hide : e.spot;
				// Spray Transfer is the one drill whose bots are meant to stand
				// in view together: you spray from one to the next. They walk
				// out of cover where there is any (OutOfCover), and an open
				// spot still has them appear, with a fair moment before they
				// fire (4 Dec 2026, play test: the sweep left out every bot of
				// Spray Transfer but one).
				// Any of the body, not only the head and waist (20 Dec 2026).
				if ( task.type != "transfer" && Shows( eye, at, h ) )
				{
					if ( e.role == "appear" && !( "triedCover" in e ) )
					{
						e.triedCover <- true;
						local hh = HiddenBeside( e.spot, h.GetOrigin() );
						if ( hh == null ) hh = CoverNear( e.spot, eye, h );
						if ( hh != null ) { e.role = "peek"; e.hide = SafeStand( hh ); e.speed = 240.0; continue; }
					}
					// Now that the sight check sees through glass, fences and
					// clip walls, more starting places show (second review, 20 Dec
					// 2026: in Stop the Push on Dust 2, 61 pushers were left out
					// and 57 bots became 17). Once, such a bot starts further back
					// along its way in, or beside its spot, out of your view.
					if ( ( e.role == "push" || e.role == "static" ) && !( "triedCover" in e ) )
					{
						e.triedCover <- true;
						local hh = null;
						if ( e.role == "push" && e.path.len() > 1 ) hh = BackAlong( e.path[ 0 ], e.path[ 1 ], eye, h );
						else if ( e.role == "static" ) hh = HiddenBeside( e.spot, h.GetOrigin() );
						// On a route, cover you will see as you walk on.
						local meet = null;
						if ( a.line && a.pts.len() > 0 )
						{
							meet = [];
							for ( local k = a.prog + 2; k < a.pts.len() && meet.len() < 3; k += 2 ) meet.append( a.pts[ k ] );
							if ( meet.len() == 0 ) meet.append( a.pts[ a.pts.len() - 1 ] );
						}
						// Not for the one bot of Swing Practice, Face Off or Trade: hidden,
						// it would just stand there (review, 20 Dec 2026). It comes in
						// after 4 seconds instead, below.
						local lone = e.role == "static" && !a.line && ( task.type == "repeek" || task.type == "duels" || task.type == "trade" );
						if ( hh == null && !lone ) hh = CoverNear( e.spot, eye, h, meet );
						if ( hh != null )
						{
							hh = SafeStand( hh );
							if ( e.role == "push" ) e.path.insert( 0, hh );
							e.spot = hh;
							Log( "moved|out of view|" + task.type );
							continue;
						}
					}
					if ( !( "seenSince" in e ) ) e.seenSince <- now;
					// The one bot of a duel (Swing Practice, Face Off, Trade)
					// comes in after 4 seconds anyway: leaving it out would
					// leave the drill with nothing to fight, round after round.
					local only = e.role == "static" && !a.line && ( task.type == "repeek" || task.type == "duels" || task.type == "trade" );
					// AWP Flick on a spot with no covered angle at all: the bot
					// still comes, off your angle, rather than nothing all drill.
					if ( task.type == "awpflick" && e.role == "appear" ) only = true;
					if ( now - e.seenSince > 4.0 && only ) Log( "inview|placed anyway|" + task.type );
					else
					{
						if ( now - e.seenSince > 4.0 ) { e.state = "gone"; Log( "skip|in view|" + task.type + "|" + e.role ); }
						else e.held <- true;
						continue;
					}
				}
				if ( "seenSince" in e ) delete e.seenSince;
			}
			// Never two bots in the same place at once (Overrun can send two
			// together): wait until the other has moved off (1 Dec 2026).
			local from = e.hide != null ? e.hide : e.spot;
			local crowded = false;
			foreach ( x in a.roster )
				if ( x != e && x.ent != null && x.ent.IsValid() && x.state != "new" && Open( x ) && x.ent.GetHealth() > 0
					&& Flat( x.ent.GetOrigin(), from ) < 60 && fabs( x.ent.GetOrigin().z - from.z ) < 80 )
					crowded = true;
			if ( crowded ) continue;
			local b = FreeBot( e.role == "mate" ? team : botTeam, busy );
			if ( b == null ) continue;
			busy[ b.entindex() ] <- true;
			if ( b.entindex() in parked ) delete parked[ b.entindex() ];
			e.ent = b;
			e.at = now;
			if ( e.role != "mate" ) live++;
			if ( e.role == "mate" && e.hide != null )
			{
				Put( b, e.hide, Yaw( e.hide, e.spot ) );
				e.state = "wait";
				if ( "BB" in getroottable() )
				{
					// Swings out like an entry; he has no gun, so he never opens the shoot switch.
					::BB.Peek( b, e.hide, e.spot, "wide", { delay = e.delay } );
					::BB.HoldFire( b, true );
					e.bb <- true;
				}
				b.SetHealth( 1 );
				local strip = Entities.CreateByClassname( "player_weaponstrip" );
				if ( strip != null ) { EntFireByHandle( strip, "Strip", "", 0.0, b, b ); EntFireByHandle( strip, "Kill", "", 0.5, null, null ); }
			}
			else if ( e.role == "peek" || e.role == "cross" )
			{
				Put( b, e.hide, Yaw( e.hide, h.GetOrigin() ) );
				e.state = "wait";
				if ( "BB" in getroottable() )
				{
					local pr = null;
					if ( e.role == "cross" ) ::BB.Path( b, [ e.spot, e.far ], { delay = 0.15 + e.delay, nostop = true } );
					else if ( "jig" in e ) pr = ::BB.Peek( b, e.hide, e.jig, "jiggle", { delay = 0.15 + e.delay, back = true, times = RandomInt( 1, 3 ), exact = true, hold = e.hold } );
					else pr = ::BB.Peek( b, e.hide, e.spot, "wide", { delay = 0.15 + e.delay, hold = e.hold, back = e.back } );
					Fair( pr, e, rel );
					e.bb <- true;
				}
			}
			else if ( e.role == "duel" )
			{
				// Face Off: waits in cover, then walks out to hold the angle or
				// swings all the way round onto you (20 Dec 2026).
				Put( b, e.hide, Yaw( e.hide, e.spot ) );
				e.state = "wait";
				if ( "BB" in getroottable() )
				{
					if ( e.push ) ::BB.Path( b, [ e.spot, e.far ], { delay = e.delay } );
					else ::BB.Peek( b, e.hide, e.spot, "wide", { delay = e.delay } );
					e.bb <- true;
				}
			}
			else if ( e.role == "push" )
			{
				// Stop the Push: waits out of sight with the others, then they
				// go in together along the route (1 Dec 2026).
				Put( b, e.path[ 0 ], Yaw( e.path[ 0 ], e.path[ e.path.len() > 1 ? 1 : 0 ] ) );
				e.state = "stage";
				e.pi <- 0; e.stopped <- false; e.lostAt <- -1.0;
				if ( "BB" in getroottable() )
				{
					// Bots going in the same way follow the one in front a
					// step behind and trade him; the first is the entry
					// (1 Dec 2026).
					local lead = null;
					foreach ( x in a.roster )
						if ( x != e && x.role == "push" && x.ent != null && x.ent.IsValid() && x.ent != b && "bb" in x
							&& Flat( x.path[ 0 ], e.path[ 0 ] ) < 300 && Flat( x.path[ x.path.len() - 1 ], e.path[ e.path.len() - 1 ] ) < 600 )
							lead = x.ent;
					local rr = ::BB.Path( b, e.path, { delay = a.release + e.delay - rel, group = arenaNo + 1, leader = lead, gap = 110.0 } );
					if ( rr != null ) rr.role = lead == null ? "entry" : "trade";
					e.bb <- true;
				}
			}
			else
			{
				Put( b, e.spot, e.yaw == null ? Yaw( e.spot, h.GetOrigin() ) : e.yaw );
				e.state = "up";
				if ( e.hp > 0 ) b.SetHealth( e.hp );
				// Target Practice, Aim Botz and the Recoil Trainer shoot at
				// cardboard cut-out targets (3 Dec 2026, owner's ask, like
				// Refrag's): the bot is made invisible and has no gun, and the
				// game's own cut-out target pieces are stood where it is. Hits
				// still land on the bot inside, so they follow the cut-out's
				// body shape and headshots count as headshots.
				if ( IsTargets() ) Cutout( e, b );
				// Targets (Target Practice, Aim Botz, Recoil Trainer) go to
				// the brain too, held dead still and never firing, so they get
				// its no-jumping rule: they hopped about before (1 Dec 2026,
				// overnight test: 16 jumps in one Target Practice drill).
				if ( "BB" in getroottable() && IsTargets() )
				{
					local tr = ::BB.Hold( b, e.spot, e.yaw );
					// Never crouches inside its cut-out (5 Dec 2026).
					if ( tr != null ) tr.stand <- true;
					::BB.HoldFire( b, true );
					e.bb <- true;
				}
				if ( "BB" in getroottable() && !IsTargets() )
				{
					// Holds the spot dead still and never jumps. Bots that
					// play by themselves (Clutches, Site Anchor) with a way
					// in walk it and fight whoever they meet; before, they
					// were told to hold, so they never came (1 Dec 2026,
					// overnight test).
					if ( e.role == "ai" && "path" in e && e.path != null && e.path.len() > 0 )
						::BB.Path( b, e.path, { delay = e.delay, group = arenaNo + 1 } );
					else
					{
						local hr = ::BB.Hold( b, e.spot, e.yaw );
						e.hr <- hr;
						if ( hr != null ) hr.low = "low" in e && e.low;
						// A bot that comes out already in view gives you a fair
						// moment (1 Dec 2026, tester report: in Spray Transfer,
						// once they had killed you, every restart was an
						// instant death, three bots firing a third of a second
						// after they appeared). In Spray Transfer they start
						// firing one after another, and in any drill the bots
						// of a go you restart after dying wait a little longer.
						if ( e.role == "appear" ) Fair( hr, e, rel );
					}
					if ( e.role == "mate" ) ::BB.HoldFire( b, true );
					e.bb <- true;
				}
				if ( e.role == "mate" )
				{
					b.SetHealth( 1 );
					local strip = Entities.CreateByClassname( "player_weaponstrip" );
					if ( strip != null ) { EntFireByHandle( strip, "Strip", "", 0.0, b, b ); EntFireByHandle( strip, "Kill", "", 0.5, null, null ); }
				}
			}
			continue;
		}
		local b = e.ent;
		if ( b == null || !b.IsValid() || b.GetHealth() <= 0 )
		{
			if ( e.role == "mate" )
			{
				e.state = "down";
				if ( a.tradeAt < 0 ) { a.tradeAt = now; Log( "mate|down" ); }
				continue;
			}
			e.state = "dead";
			a.lastDone = now;
			local counts = true;
			if ( task.type == "trade" && a.tradeAt >= 0 && now - a.tradeAt > a.window ) counts = false;
			if ( counts )
			{
				kills++;
				a.kills++;
				if ( e.vis >= 0 )
				{
					local ttk = now - e.vis;
					ttkSum += ttk; ttkCount++;
					if ( ttkBest == 0 || ttk < ttkBest ) ttkBest = ttk;
				}
			}
			if ( "endless" in a )
			{
				local more = task.type == "aimbotz" ? OpenSpots( a.start, a.yaw, 180.0, 250.0, 1200.0, 1, 0.0 ) : OpenSpots( a.start, a.yaw, 14.0, 500.0, 950.0, 1, 0.0 );
				local s = more.len() > 0 ? more[ 0 ] : e.spot;
				local n = Entry( "appear", s, { t = 0.0, yaw = Yaw( s, a.start ), hp = e.hp } );
				n.ent <- null; n.state <- "new"; n.vis <- -1.0; n.seenAt <- -1.0; n.at <- 0.0;
				n.t = rel + 0.25;
				a.roster.append( n );
			}
			continue;
		}
		if ( e.role == "mate" )
		{
			mateUp = true;
			if ( e.state == "wait" && now - e.at > e.delay ) { e.state = "move"; e.at = now; }
			else if ( e.state == "move" && ( Walk( b, e.spot, e.speed ) || now - e.at > 2.5 ) ) { e.state = "up"; e.at = now; }
			continue;
		}

		local seen = See( eye, Head( b.GetOrigin() ), h );
		if ( seen )
		{
			if ( e.vis < 0 ) e.vis = now;
			if ( e.seenAt < 0 ) e.seenAt = now;
			e.lastSeen <- now;
			a.seenAny <- now;
			if ( now - e.seenAt >= reaction ) seenLong = true;
		}
		else e.seenAt = -1.0;
		if ( e.state == "up" || e.state == "move" ) enemyUp = true;

		if ( "bb" in e && e.bb )
		{
			if ( e.state == "wait" && ::BB.Mode( b ) != "wait" && ::BB.Mode( b ) != "stage" ) e.state = "up";
			// A bot holding a spot always looks your way (3 Dec 2026, tester:
			// bots were often facing away when you peeked them). On a route,
			// until you reach the first point it can see you from, it holds
			// that point, where you will come into view; after that, and on
			// a hold, it turns with you, at the brain's normal turn speed.
			// A bot on the route you walked right past without ever seeing it
			// is left behind (20 Dec 2026, stand-in test: on Train one was put
			// out behind you and the go never ended). Site Retake keeps them:
			// those come looking for you (Hunt).
			// 23 Dec 2026, prefire walk on Dust 2: a bot meant to be seen from
			// the last point but not in view from there held the route for
			// ever, as you can never get 4 points past the end. Once you have
			// stood at the last point for 4 seconds without seeing it, it is left
			// too (the end wait is kept where the route progress is worked out).
			if ( e.role == "static" && a.line && "seenFrom" in e && e.vis < 0 && task.type != "retake" && task.type != "clutch"
				&& a.prog >= a.pts.len() - 1 && ( a.prog > e.seenFrom + 4 || ( "endSince" in a && now - a.endSince > 4.0 )
				|| ( "lastSince" in a && now - Quiet( a ) > 10.0 ) ) )
			{
				Park( b ); e.state = "gone"; a.lastDone = now;
				Log( "skip|walked past|" + task.type );
				continue;
			}
			if ( e.role == "static" && "hr" in e && e.hr != null && e.hr.ent == b && e.hr.kind == "hold" )
			{
				local look = h.GetOrigin();
				if ( a.line && "seenFrom" in e && a.prog < e.seenFrom && e.seenFrom < a.pts.len() ) look = a.pts[ e.seenFrom ];
				if ( Flat( e.spot, look ) > 30 ) e.hr.yaw = Yaw( e.spot, look );
			}
			if ( e.life > 0 && now - e.at > e.life ) { Park( b ); e.state = "gone"; a.missed++; a.lastDone = now; }
			else if ( ::BB.Done( b ) && ( e.back || e.role == "cross" ) ) { Park( b ); e.state = "gone"; a.missed++; a.lastDone = now; }
			// A peek or a run that never got out of cover in 8 seconds (stuck
			// on something) is taken away without counting, so it cannot hold
			// up a one-at-a-time drill (1 Dec 2026, overnight test).
			// (20 Dec 2026, stand-in test: also one stuck part of the way out,
			// against a wall on Train, and one that got to its spot where you
			// could not see it, on Dust 2; both held up the drill for good.)
			else if ( ( e.role == "peek" || e.role == "cross" ) && e.hide != null && now - e.at > 8.0
				&& ( e.vis < 0 || ( now - e.at > 12.0 && e.seenAt < 0 && ::BB.Mode( b ) == "out" ) ) )
			{
				local bv = b.GetVelocity();
				Log( "stuck|" + e.role + "|" + task.type + "|brain " + ::BB.Mode( b ) + "|speed " + format( "%.0f", sqrt( bv.x * bv.x + bv.y * bv.y ) )
					+ "|to spot " + format( "%.0f", Flat( e.hide, e.spot ) ) + "|hands " + ::BB.hands );
				Park( b ); e.state = "gone"; a.lastDone = now;
			}
			// 21 Dec 2026, game test: a bot that came out, was seen and then
			// went back into cover and stayed there (the brain takes cover
			// after a fight) held up AWP Flick on Dust 2 and Jiggle Trainer
			// on Mirage for good: the next bots were never sent. One out of
			// your view for 6 seconds after it was seen is taken away and
			// counted as missed, so the next one comes.
			else if ( ( e.role == "peek" || e.role == "cross" ) && e.seq && e.vis >= 0 && e.seenAt < 0
				&& "lastSeen" in e && now - e.lastSeen > 6.0 )
			{
				Log( "stuck|back in cover|" + task.type );
				Park( b ); e.state = "gone"; a.missed++; a.lastDone = now;
			}
			continue;
		}

		if ( e.state == "wait" )
		{
			b.SetVelocity( Vector( 0, 0, 0 ) );
			if ( now - e.at > 0.15 + e.delay ) { e.state = "move"; e.at = now; }
		}
		else if ( e.state == "move" )
		{
			local stuck = now - e.at > 0.6 + Flat( e.hide != null ? e.hide : e.spot, e.spot ) / e.speed * 2.0;
			if ( stuck ) Put( b, e.spot, Yaw( e.spot, h.GetOrigin() ) );
			if ( stuck || Walk( b, e.spot, e.speed ) )
			{
				e.at = now;
				e.state = e.role == "cross" ? "move2" : "up";
				// The bot's own aim turns it; turning it by script as well
				// made it spin on the spot (1 Dec 2026).
			}
		}
		else if ( e.state == "move2" )
		{
			if ( Walk( b, e.far, e.speed ) || now - e.at > 3.0 ) { Park( b ); e.state = "gone"; a.missed++; a.lastDone = now; }
		}
		else if ( e.state == "stage" )
		{
			if ( rel >= a.release + e.delay ) { e.state = "push"; e.at = now; e.pi = e.path.len() > 1 ? 1 : 0; }
		}
		else if ( e.state == "push" )
		{
			// Walks the route into the site with the others. Stops to fight
			// once it sees you, and walks on if it loses you for a while.
			local o = b.GetOrigin();
			local sees = See( o + Vector( 0, 0, 64 ), Head( h.GetOrigin() ), b );
			if ( sees )
			{
				if ( !e.stopped ) e.stopped = true;
				e.lostAt = -1.0;
			}
			else if ( e.stopped && e.pi < e.path.len() - 1 )
			{
				if ( e.lostAt < 0 ) e.lostAt = now;
				else if ( now - e.lostAt > 1.5 ) { e.stopped = false; e.lostAt = -1.0; }
			}
			if ( !e.stopped && Flat( o, e.path[ e.pi ] ) < 40 )
			{
				if ( e.pi < e.path.len() - 1 ) e.pi++;
				else e.stopped = true;
			}
		}
		else if ( e.state == "up" )
		{
			if ( e.role == "ai" ) continue;
			// Held still every tick by MoveBots; only put back if knocked well off.
			if ( Flat( b.GetOrigin(), e.spot ) > 120 ) Put( b, e.spot, e.yaw == null ? Yaw( e.spot, h.GetOrigin() ) : e.yaw );
			if ( e.life > 0 && now - e.at > e.life ) { Park( b ); e.state = "gone"; a.missed++; a.lastDone = now; }
			else if ( e.hold > 0 && now - e.at > e.hold && e.back ) { e.state = "retreat"; e.at = now; }
		}
		else if ( e.state == "retreat" )
		{
			if ( Walk( b, e.hide, e.speed ) )
			{
				if ( e.repeat > 0 ) { e.repeat--; e.state = "wait"; e.at = now; e.delay = RandomFloat( 0.6, 1.6 ); }
				else { Park( b ); e.state = "gone"; a.missed++; a.lastDone = now; }
			}
		}
	}

	// Bots that came back after dying, and spare ones: out of the way. In
	// Trade that includes your team mate: the game brings him straight back
	// after he goes down, and he used to walk back into the fight.
	local spare = EnemyBots();
	if ( task.type == "trade" ) foreach ( b in Bots() ) if ( b.GetTeam() == team ) spare.append( b );
	foreach ( b in spare )
	{
		if ( b.GetHealth() <= 0 ) { if ( b.entindex() in parked ) delete parked[ b.entindex() ]; continue; }
		local id = b.entindex();
		if ( id in busy ) continue;
		if ( !( id in parked ) ) Park( b );
		else if ( park != null && Flat( b.GetOrigin(), park ) > 200 ) Put( b, ParkSpot( b ), 0 );
	}

	local shoot = level > 0 && !IsTargets() && ( seenLong || "BB" in getroottable() );
	if ( task.type == "trade" )
	{
		// The bot never seeing your team mate held the go for good (20 Dec
		// 2026, stand-in test: on Mirage he walked out and back for two
		// minutes). After 10 seconds without it, a new layout.
		if ( mateUp && enemyUp && a.phase == "play" )
		{
			if ( !( "mateWait" in a ) ) a.mateWait <- now;
			if ( "mateSeen" in a && a.mateSeen >= 0 ) a.mateWait = now;
			if ( now - a.mateWait > 10.0 )
			{
				Log( "skip|mate never seen|trade" );
				if ( !Fresh() ) StartArena( now );
				return;
			}
		}
		if ( mateUp && enemyUp )
		{
			// Your team mate swings into the bot's view. The bot may shoot
			// him itself; if it has not after a moment, the shot is made for
			// it, with its gun's sound, and the kill feed shows the bot
			// killing him (1 Dec 2026: before, he dropped dead without a
			// sound, shown as a suicide).
			foreach ( e in a.roster )
			{
				if ( e.role != "mate" || ( e.state != "up" && e.state != "move" ) || e.ent == null || !e.ent.IsValid() ) continue;
				local shooter = null;
				foreach ( x in a.roster )
					if ( x.role != "mate" && x.state == "up" && x.ent != null && x.ent.IsValid() ) shooter = x.ent;
				if ( shooter == null ) continue;
				if ( See( Eye( shooter ), Head( e.ent.GetOrigin() ), shooter ) )
				{
					shoot = level > 0 || shoot;
					if ( !( "mateSeen" in a ) || a.mateSeen < 0 ) a.mateSeen <- now;
					if ( now - a.mateSeen > 0.35 && !( "shotAt" in e ) ) { e.shotAt <- now; GunSound( shooter ); KillBy( e.ent, shooter ); }
					// If that did not drop him, he goes down anyway, so the drill never stalls.
					else if ( "shotAt" in e && now - e.shotAt > 0.5 ) EntFireByHandle( e.ent, "SetHealth", "0", 0.0, null, null );
				}
				else a.mateSeen <- -1.0;
			}
		}
		else if ( a.tradeAt >= 0 && now - a.tradeAt > a.window && enemyUp && a.phase == "play" )
		{
			Fail( now, "Too slow to trade" );
			return;
		}
		// While you trade, the bot shoots you once it has seen you for its
		// reaction time, like a player holding the angle would.
	}
	if ( shoot && "BB" in getroottable() && ::BB.bots.len() == 0 && !IsAi() ) shoot = false;
	Shoot( shoot );
	Hunt( h, now );
}

// Clutches and Site Retake (20 Dec 2026, stand-in test): bots that hold a
// spot you cannot see from the route waited there for ever, and on Dust 2
// a Clutch could sit with nothing happening for a minute. Like real players
// with time running out, once nobody has seen anybody for a while the bots
// still hidden come looking for you along the route: after 8 seconds in a
// Clutch, and in a Retake once two or fewer are left after 6.
// Face Off: a bot holding the angle that nobody has come for in 5 seconds
// swings round onto you, so two players waiting never stand there for ever.
::WU.DuelHunt <- function( a, h, now )
{
	foreach ( e in a.roster )
	{
		if ( e.role != "duel" || e.state != "up" || "hunt" in e || e.ent == null || !e.ent.IsValid() || e.ent.GetHealth() <= 0 ) continue;
		local r = ::BB.Rec( e.ent );
		if ( r == null ) continue;
		if ( !( "quietAt" in e ) || e.seenAt >= 0 || r.seenAt >= 0 || r.mode != "hold" ) { e.quietAt <- now; continue; }
		if ( now - e.quietAt < 5.0 ) continue;
		e.hunt <- true;
		::BB.Path( e.ent, [ e.spot, e.far ], {} );
		Log( "hunt|duels" );
	}
}

// Sends the nearest bots to look for you.
::WU.Hunt <- function( h, now )
{
	local a = arena;
	local t = task.type;
	if ( !( "BB" in getroottable() ) ) return;
	if ( t == "duels" ) { DuelHunt( a, h, now ); return; }
	if ( ( t != "clutch" && t != "retake" ) || !a.line ) return;
	if ( !( "loudAt" in a ) ) a.loudAt <- now;
	local left = 0;
	foreach ( e in a.roster )
	{
		if ( e.role == "mate" || !Open( e ) || e.ent == null || !e.ent.IsValid() || e.ent.GetHealth() <= 0 ) continue;
		left++;
		local r = ::BB.Rec( e.ent );
		if ( e.seenAt >= 0 || ( r != null && r.seenAt >= 0 ) ) a.loudAt = now;
	}
	// Retake sends the two nearest at a time, however many are left (second
	// review: on Train with three or more left no bot ever came, and every go
	// ended with the bomb).
	if ( left == 0 || now - a.loudAt < ( t == "clutch" ? 8.0 : 6.0 ) ) return;
	a.loudAt = now;
	local pos = h.GetOrigin();
	local send = [];
	foreach ( e in a.roster )
	{
		if ( e.role == "mate" || !Open( e ) || "hunt" in e || e.ent == null || !e.ent.IsValid() || e.ent.GetHealth() <= 0 ) continue;
		send.append( [ Flat( e.ent.GetOrigin(), pos ), e ] );
	}
	if ( t == "retake" )
	{
		send.sort( function( x, y ) { return x[0] < y[0] ? -1 : ( x[0] > y[0] ? 1 : 0 ); } );
		if ( send.len() > 2 ) send.resize( 2 );
	}
	foreach ( se in send )
	{
		local e = se[1];
		local o = e.ent.GetOrigin();
		// Onto the route where it can walk straight to it, then along it to you.
		local k = -1; local kd = 99999.0;
		foreach ( i, q in a.pts )
		{
			local d = Flat( o, q );
			if ( d < kd && fabs( o.z - q.z ) < 120 && ::BB.Walkable( o, q ) ) { k = i; kd = d; }
		}
		if ( k < 0 ) continue;
		local way = [];
		local to = a.prog < a.pts.len() ? a.prog : a.pts.len() - 1;
		local step = k > to ? -1 : 1;
		for ( local i = k; i != to; i += step ) way.append( a.pts[ i ] );
		way.append( a.pts[ to ] );
		// The last bit only when it can be walked: a bot stuck out of sight
		// is put on its path's end, which must never be where you stand.
		if ( ::BB.Walkable( a.pts[ to ], pos ) ) way.append( pos );
		e.hunt <- true;
		::BB.Path( e.ent, way, { delay = RandomFloat( 0.0, 1.5 ) } );
		Log( "hunt|" + t + "|" + way.len() );
	}
}

::WU.Fair <- function( r, e, rel )
{
	if ( r == null ) return;
	if ( task.type == "transfer" )
	{
		local k = 0;
		foreach ( x in arena.roster ) if ( x != e && x.role != "mate" && x.ent != null ) k++;
		r.grace += 0.45 + 0.35 * k;
	}
	// You are told to hold another angle, so you always start looking away.
	if ( task.type == "awpflick" ) r.grace += 0.35;
	// The first moments of a go you start again after dying.
	if ( arenaDeaths > 0 && rel < 1.5 ) r.grace += 0.5;
}

// Kills a bot as if another one shot it, so the kill feed shows the enemy
// killing your team mate (setting his health to nothing showed a suicide).
::WU.KillBy <- function( victim, killer )
{
	victim.__KeyValueFromString( "targetname", "wu_victim" );
	local hurt = Entities.CreateByClassname( "point_hurt" );
	if ( hurt == null ) { EntFireByHandle( victim, "SetHealth", "0", 0.0, null, null ); return; }
	hurt.__KeyValueFromString( "DamageTarget", "wu_victim" );
	hurt.__KeyValueFromInt( "Damage", 500 );
	hurt.__KeyValueFromInt( "DamageType", 2 );
	EntFireByHandle( hurt, "Hurt", "", 0.0, killer, killer );
	EntFireByHandle( hurt, "Kill", "", 0.1, null, null );
	EntFireByHandle( victim, "AddOutput", "targetname wu_mate_done", 0.05, null, null );
}

::WU.GunSound <- function( b )
{
	local name = ( "botSound" in extra ) ? extra.botSound : "Weapon_AK47.Single";
	try { b.EmitSound( name ); }
	catch ( e ) { try { EmitSoundOn( name, b ); } catch ( e2 ) {} }
}

::WU.FreeBot <- function( wantTeam, busy )
{
	foreach ( b in Bots() )
		if ( b.GetTeam() == wantTeam && b.GetHealth() > 0 && !( b.entindex() in busy ) ) return b;
	return null;
}

// Streak Ladder (1 Dec 2026): deathmatch where the bots go up one level after
// a number of kills in a row without dying (set on the Warm-up page: 3, 5, 8,
// 10 or 15), up to pro, and back to the starting level when you die.
::WU.LadderStep <- function()
{
	local v = task.variant;
	if ( v.len() > 4 && v.slice( 0, 4 ) == "step" ) return v.slice( 4 ).tointeger();
	return 5;
}

::WU.LadderKill <- function()
{
	if ( !( "streak" in extra ) ) { extra.streak <- 0; extra.base <- level; }
	extra.streak++;
	if ( extra.streak % LadderStep() == 0 && level < 4 )
	{
		SetLevel( level + 1 );
		Tip( extra.streak + " in a row\nBots are now " + LevelName( level ) );
		Log( "ladder|up|" + extra.streak + "|" + LevelName( level ) );
	}
}

::WU.LadderDeath <- function()
{
	if ( !( "streak" in extra ) ) { extra.streak <- 0; extra.base <- level; }
	local was = extra.streak;
	extra.streak = 0;
	if ( level != extra.base )
	{
		SetLevel( extra.base );
		Tip( "Streak over at " + was + "\nBots back to " + LevelName( level ) );
		Log( "ladder|back|" + was + "|" + LevelName( level ) );
	}
}

::WU.LevelName <- function( lv ) { return [ "harmless", "easy", "normal", "hard", "pro" ][ lv ]; }

// Deathmatch: bots play for real; a bot may only shoot once it has seen you
// for its reaction time.
::WU.StepDm <- function( now )
{
	local h = FindHuman();
	if ( h == null ) return;
	if ( !( "seen" in extra ) ) extra.seen <- {};
	local eye = Eye( h );
	local seenLong = false;
	foreach ( b in EnemyBots() )
	{
		local id = b.entindex();
		local up = b.GetHealth() > 0;
		if ( ( id in alive ) && alive[ id ] && !up )
		{
			kills++;
			if ( task.type == "ladder" ) LadderKill();
			if ( id in extra.seen && extra.seen[ id ] > 0 )
			{
				local ttk = now - extra.seen[ id ];
				ttkSum += ttk; ttkCount++;
				if ( ttkBest == 0 || ttk < ttkBest ) ttkBest = ttk;
			}
		}
		alive[ id ] <- up;
		if ( !up ) { extra.seen[ id ] <- -1.0; continue; }
		if ( See( eye, Head( b.GetOrigin() ), h ) )
		{
			if ( !( id in extra.seen ) || extra.seen[ id ] < 0 ) extra.seen[ id ] <- now;
			if ( now - extra.seen[ id ] >= reaction ) seenLong = true;
		}
		else extra.seen[ id ] <- -1.0;
	}
	local hu = h.GetHealth() > 0;
	if ( humanAlive && !hu )
	{
		deaths++;
		extra.diedAt <- h.GetOrigin();
		if ( task.type == "ladder" ) LadderDeath();
	}
	if ( !humanAlive && hu )
	{
		ComeBack( h, now );
		Refill();
	}
	humanAlive = hu;
	// Nobody fires in the first moment after you come back.
	local safe = "safeUntil" in extra && now < extra.safeUntil;
	Shoot( level > 0 && !safe && ( seenLong || "BB" in getroottable() ) );
}

