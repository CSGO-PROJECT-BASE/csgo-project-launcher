
// ---------------------------------------------------------------------------
// The quiet log (25 Dec 2026).
//
// Before: the start config turned the game's console log on for the whole
// routine, so the game wrote every console line to disk while the player
// played, its own lines too, and each write is a small stop for the game.
// Now, with the launcher's switch warmup_quiet_log on (the standard; 0 is the
// old way), the start config leaves the log off and the data file says
// quietLog = true. Our lines wait here and go into the log in one go: the
// log is turned on, they are printed, and it is turned off again, all in the
// same moment.
//
// They go at once for the lines the launcher acts on: a map change (it
// watches for that one every second), a drill's result, the end, a start or
// restart, errors (at most once a second), skips and the My movements lines.
// Anything else waits until 40 lines are waiting, or 10 seconds have passed
// since the last time, whichever is first.
//
// Review fix (25 Dec 2026): the launcher takes a routine as quit when its log
// has not changed for 15 minutes, and stops showing it as running after 2. A
// quiet drill can write nothing for a long time, so the think calls Tick:
// waiting lines go after 10 seconds even when no new line comes in, a line
// "alive" goes in every 30 seconds (both readers in the launcher pass over
// kinds they do not know), and a write that was asked for but never ran is
// asked for again after 1 second.
//
// With quietLog false (or no data file yet) every line is printed straight
// away, exactly as before.

::WU.logName <- "cs_routine.log";
::WU.pending <- [];
::WU.flushQueued <- false;
::WU.flushAt <- -100.0;
::WU.urgent <- {
	change = true, task = true, end = true, start = true, restart = true, error = true, skip = true, begin = true,
	recpart = true, recsave = true, recdel = true
};

::WU.Quiet <- function()
{
	return data != null && ( "quietLog" in data ) && data.quietLog == true;
}

::WU.Log <- function( text )
{
	local line = "WU|" + token + "|" + text;
	if ( !Quiet() ) { printl( line ); return; }
	// Never more than this many waiting, whatever happens.
	if ( pending.len() >= 400 ) pending.remove( 0 );
	pending.append( line );
	local bar = text.find( "|" );
	local kind = bar == null ? text : text.slice( 0, bar );
	local now = Time();
	if ( now < flushAt ) flushAt = now;  // a new map starts its clock again from nought
	local soon = ( kind in urgent ) && !( kind == "error" && now - flushAt < 1.0 );
	if ( soon || pending.len() >= 40 || now - flushAt >= 10.0 ) Flush();
}

// Asks the game to write the waiting lines: the log on, our lines, the log off.
// Commands sent this way run in order, on the next frame.
::WU.Flush <- function()
{
	if ( flushQueued || pending.len() == 0 ) return;
	flushQueued = true;
	flushAt = Time();
	Cl( "con_logfile " + logName + "; script ::WU.FlushNow(); con_logfile \"\"" );
}

::WU.FlushNow <- function()
{
	local lines = pending;
	pending = [];
	flushQueued = false;
	foreach ( line in lines ) printl( line );
}

// Called by the think, ten times a second. Does nothing when the log is not quiet.
::WU.Tick <- function()
{
	if ( !Quiet() ) return;
	local now = Time();
	if ( now < flushAt ) flushAt = now;  // a new map starts its clock again from nought
	if ( flushQueued )
	{
		if ( now - flushAt < 1.0 ) return;
		flushQueued = false;  // that write never ran: ask again
		Flush();
		return;
	}
	if ( now - flushAt >= 30.0 ) pending.append( "WU|" + token + "|alive" );
	if ( pending.len() > 0 && now - flushAt >= 10.0 ) Flush();
}

// An error from before the routine has started (its data file does not match),
// so whether the log is quiet is not known yet. It is written, and the log is
// left on, as it always was before.
::WU.BootError <- function( bootToken, text )
{
	pending.append( "WU|" + bootToken + "|error|" + text );
	flushQueued = true;
	Cl( "con_logfile " + logName + "; script ::WU.FlushNow()" );
}
