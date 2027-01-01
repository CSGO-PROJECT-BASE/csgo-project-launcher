// ---------------------------------------------------------------------------
// The server settings.

::WU.BaseSettings <- function()
{
	Sv( "mp_do_warmup_period 0; mp_warmuptime 0; mp_warmup_end; mp_freezetime 0; mp_roundtime 60; mp_roundtime_defuse 60; mp_roundtime_hostage 60" );
	Sv( "mp_ignore_round_win_conditions 1; mp_respawn_on_death_ct 1; mp_respawn_on_death_t 1; mp_respawn_immunitytime 0" );
	Sv( "mp_respawnwavetime_ct 0; mp_respawnwavetime_t 0; mp_autoteambalance 0; mp_limitteams 0; bot_quota_mode normal; bot_chatter off" );
	Sv( "mp_free_armor 2; mp_buy_anywhere 1; mp_buytime 99999; mp_maxmoney 0; mp_startmoney 0; mp_afterroundmoney 0" );
	Sv( "mp_death_drop_gun 0; mp_death_drop_grenade 0; mp_match_end_restart 0; mp_timelimit 0; mp_maxrounds 999; mp_playercashawards 0; mp_teamcashawards 0" );
	Sv( "mp_give_player_c4 0; mp_solid_teammates 1; mp_teammates_are_enemies 0; mp_friendlyfire 0; sv_infinite_ammo 2; bot_allow_grenades 0" );
	// Never kicked from your own warm-up (4 Dec 2026, play test: drill 13 of
	// a 24 drill routine ended with "Kicked by Console: For suiciding too
	// many times". Every change of side between drills is a "suicide" to the
	// game, and so is a reset.)
	Sv( "mp_autokick 0" );
	// Back in the fight a second after dying. The casual settings hold the
	// camera on whoever killed you for three (20 Dec 2026).
	Sv( "spec_freeze_time 1; spec_freeze_panel_extended_time 0" );
}

::WU.cvarAt <- -10.0;

// The bot settings are game cheats: they only take when sv_cheats is on, and a
// map load can turn it off, so they are sent again every two seconds.
::WU.Shoot <- function( on )
{
	local v = on ? 1 : 0;
	if ( Time() - cvarAt > 2.0 )
	{
		cvarAt = Time();
		Sv( "sv_cheats 1" );
		shootOn = -1;
		if ( freezeOn >= 0 ) { local f = freezeOn; freezeOn = -1; Freeze( f == 1 ); }
	}
	if ( v == shootOn ) return;
	shootOn = v;
	if ( "BB" in getroottable() ) ::BB.Allow( on );
	else Sv( "bot_dont_shoot " + ( on ? "0" : "1" ) );
}

::WU.Freeze <- function( on )
{
	local v = on ? 1 : 0;
	if ( v == freezeOn ) return;
	freezeOn = v;
	Sv( "bot_freeze " + v + "; bot_stop 0" );
}

// Bot level: 0 harmless, 1 easy, 2 normal, 3 hard, 4 pro.
::WU.SetLevel <- function( lv )
{
	level = lv < 0 ? 0 : ( lv > 4 ? 4 : lv );
	// 1 Dec 2026: the bots' own skill is one step up from before (normal and
	// up use the game's best aim), and how human they are comes from the
	// reaction time: a bot may only shoot once it has seen you that long.
	// Low skill bots missed most of their shots, which felt nothing like a
	// player.
	local reactions = [ 99.0, 0.70, 0.45, 0.32, 0.22 ];
	reaction = reactions[ level ];
	local skill = [ 0, 1, 3, 3, 3 ];
	if ( "BB" in getroottable() ) ::BB.Level( level );
	else Sv( "bot_difficulty " + skill[ level ] );
}

// The bots' guns, set before they spawn.
::WU.BotGuns <- function( preset )
{
	local prim = "weapon_ak47"; local sec = "weapon_glock";
	local cprim = "weapon_m4a1"; local csec = "weapon_hkp2000";
	if ( preset == "pistol" ) { prim = ""; cprim = ""; }
	else if ( preset == "awp" ) { prim = "weapon_awp"; cprim = "weapon_awp"; }
	else if ( preset == "smg" ) { prim = "weapon_mac10"; cprim = "weapon_mp9"; }
	// The bots' gun sound, for a shot the script makes for them (Trade).
	local sounds = { weapon_ak47 = "Weapon_AK47.Single", weapon_m4a1 = "Weapon_M4A1.Single", weapon_awp = "Weapon_AWP.Single",
		weapon_mac10 = "Weapon_MAC10.Single", weapon_mp9 = "Weapon_MP9.Single", weapon_glock = "Weapon_Glock.Single",
		weapon_hkp2000 = "Weapon_HKP2000.Single" };
	local g = team == 3 ? ( prim != "" ? prim : sec ) : ( cprim != "" ? cprim : csec );
	extra.botSound <- ( g in sounds ) ? sounds[ g ] : "Weapon_AK47.Single";
	if ( team == 3 )
	{
		Sv( "mp_t_default_primary \"" + prim + "\"; mp_t_default_secondary " + sec );
	}
	else
	{
		Sv( "mp_ct_default_primary \"" + cprim + "\"; mp_ct_default_secondary " + csec );
	}
}

// The player's side for this drill, and the bots on the other.
::WU.SetSides <- function( side )
{
	local want = side == "t" ? 2 : 3;
	team = want;
	botTeam = want == 2 ? 3 : 2;
	Sv( "mp_humanteam " + ( want == 2 ? "t" : "ct" ) + "; bot_join_team " + ( want == 2 ? "ct" : "t" ) );
	local h = FindHuman();
	if ( h != null && h.GetTeam() != want )
		Cl( "jointeam " + want + " 1" );
}

::WU.WantBots <- function( n )
{
	wantBots = n;
	botsAt = Time();
	Sv( "bot_kick; bot_quota " + n );
}

::WU.WeaponSlot <- function( w )
{
	foreach ( p in [ "weapon_deagle", "weapon_usp_silencer", "weapon_glock", "weapon_hkp2000", "weapon_p250",
		"weapon_fiveseven", "weapon_tec9", "weapon_cz75a", "weapon_elite", "weapon_revolver" ] )
		if ( p == w ) return 2;
	return 1;
}

// The name the game itself uses for a gun once it is in your hands: a few
// guns share another gun's name there.
::WU.GunClass <- function( w )
{
	if ( w == "weapon_m4a1_silencer" ) return "weapon_m4a1";
	if ( w == "weapon_usp_silencer" ) return "weapon_hkp2000";
	if ( w == "weapon_cz75a" ) return "weapon_p250";
	if ( w == "weapon_revolver" ) return "weapon_deagle";
	if ( w == "weapon_mp5sd" ) return "weapon_mp7";
	return w;
}

// The drill's gun: stripped and given again, so the magazine is full too.
::WU.Loadout <- function()
{
	local h = FindHuman();
	if ( h == null ) return;
	local w = task.weapon;
	if ( task.type == "nadr" || task.type == "stoppush" )
		w = w == "" ? "weapon_ak47" : w;
	if ( w == "" && task.type != "bhop" && task.type != "mymove" ) w = team == 2 ? "weapon_ak47" : "weapon_m4a1";
	if ( task.type == "awpflick" || task.type == "awphold" || task.type == "quickscope" ) w = "weapon_awp";
	extra.gun <- w;
	if ( w != "" )
	{
		if ( WeaponSlot( w ) == 1 )
			Sv( ( team == 2 ? "mp_t_default_primary " : "mp_ct_default_primary " ) + w );
		else
			Sv( ( team == 2 ? "mp_t_default_primary \"\"; mp_t_default_secondary " : "mp_ct_default_primary \"\"; mp_ct_default_secondary " ) + w );
	}
	local strip = Entities.CreateByClassname( "player_weaponstrip" );
	if ( strip != null )
	{
		EntFireByHandle( strip, "Strip", "", 0.0, h, h );
		EntFireByHandle( strip, "Kill", "", 1.0, null, null );
	}
	gaveAt = Time() + 0.3;
}

// Gives the player the guns and grenades of the drill.
::WU.GiveNow <- function()
{
	gaveAt = -1.0;
	local w = ( "gun" in extra ) ? extra.gun : "";
	Cl( "give weapon_knife; give item_assaultsuit" );
	if ( task.type == "nadr" || task.type == "stoppush" )
	{
		Cl( "give weapon_flashbang; give weapon_smokegrenade; give weapon_hegrenade" );
		Cl( team == 2 ? "give weapon_molotov" : "give weapon_incgrenade" );
		if ( task.type == "nadr" ) Cl( "give weapon_decoy" );
		if ( task.type == "nadr" && "lineup" in extra && extra.lineup != null )
		{
			Cl( "use " + NadeWeapon( extra.lineup.type ) );
			return;
		}
	}
	if ( w == "" ) { Cl( "use weapon_knife" ); return; }
	if ( WeaponSlot( w ) == 1 ) Cl( team == 2 ? "give weapon_glock" : "give weapon_usp_silencer" );
	Cl( "give " + w );
	Cl( "use " + GunClass( w ) );
}

// Modes where the gun never needs reloading (1 Dec 2026).
::WU_ENDLESS_AMMO <- { prefire = 1, xfire = 1, rapid = 1, angles = 1, retake = 1, quickfire = 1, blitz = 1,
	awpflick = 1, awphold = 1, quickscope = 1, transfer = 1, pop = 1, aimbotz = 1, bhop = 1, walkdm = 1 };

::WU.Refill <- function( moved = false )
{
	local h = FindHuman();
	if ( h != null && h.GetHealth() > 0 ) h.SetHealth( 100 );
	// Already holding the drill's gun: full health and armour only. Taking
	// the guns away and giving them back made you draw again in the middle
	// of a fight, which got you killed in Quick Clears (1 Dec 2026).
	// The exception: you have just been moved to a new spot in a mode where
	// the gun runs dry (Swing Practice, Face Off, Trade and the rest). There
	// is no fight going on then, and giving the gun again is the only way
	// this game's scripts can fill the magazine, so you start every new spot
	// with full ammo (3 Dec 2026).
	local fill = moved && !( "endless" in extra && extra.endless );
	if ( h != null && h.GetHealth() > 0 && "gun" in extra && extra.gun != "" && HasWeapon( h, extra.gun )
		&& task.type != "nadr" && task.type != "stoppush" && !fill )
	{
		Cl( "give item_assaultsuit" );
		return;
	}
	Loadout();
}

// Whether the player has this gun on them. Looked up by the game's own name
// for it (code sweep, 1 Dec 2026): with the M4A1-S, USP-S, CZ75, R8 or MP5-SD
// it was never found, so those guns were taken away and given back on every
// refill, the draw-again-in-a-fight problem fixed for the other guns.
::WU.HasWeapon <- function( h, cls )
{
	cls = GunClass( cls );
	local w = null;
	while ( ( w = Entities.FindByClassname( w, cls ) ) != null )
		if ( w.GetOwner() == h ) return true;
	return false;
}

