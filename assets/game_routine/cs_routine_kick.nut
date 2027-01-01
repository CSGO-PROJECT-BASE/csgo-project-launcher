// CS:GO Project: run once a second by the HUD script while a warm-up routine
// is on (29 Nov 2026). If the routine script's timer has stopped (the game clears
// its timers whenever a round restarts), this starts it again.
if ( "WU_Kick" in getroottable() )
	::WU_Kick();
