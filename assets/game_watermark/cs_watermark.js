'use strict';

// CS:GO Project: the watermark in the top left of the game (28 Sep 2026).
//
// CS:GO PROJECT in the launcher's colours, with the player's launcher name
// underneath. The launcher decides whether it shows, from its two settings,
// and hands that to the game at start-up in csgo/cfg/csgo_project_launch.cfg
// (setinfo lines, run with +exec):
//
//   cs_watermark       0 = off, 1 = only during matches, 2 = always
//   cs_watermark_name  the player's launcher name, "n" then its UTF-8 bytes as hex
//
// This file is included by the HUD (hud.xml, panel CsWatermarkHud) and by
// the main menu (mainmenu.xml, panel CsWatermarkMenu). Each copy looks after
// the watermark in its own layout. The settings are read again every second
// because the launch config runs after the interface has loaded.
//
// The launcher puts this file, the style sheet, the layout changes and the
// fonts into the game itself before every start (src/game_watermark.cpp).
(function ()
{
	var _ctx = $.GetContextPanel();

	// 3 Dec 2026: ONE COPY AT A TIME. The game runs this file again in the same
	// panel at every map change and every recording played, and the old copy
	// kept going, because its panel was still there. After ten recordings in
	// one session there were eleven copies, each doing all the work below and
	// each asking to record (eleven "Already recording." lines at once). Each
	// copy now writes its own mark on the panel, and a copy whose mark has been
	// replaced stops at its next pass.
	var _gen = '' + Date.now() + '_' + Math.floor( Math.random() * 1000000000 );
	try { _ctx.SetAttributeString( 'cs_wm_gen', _gen ); } catch ( e ) {}
	var _Current = function ()
	{
		try { return _ctx.GetAttributeString( 'cs_wm_gen', _gen ) === _gen; } catch ( e ) { return true; }
	};

	var _Setting = function ( name )
	{
		// A cvar the launcher did not set does not exist, and reading it may
		// throw. Either way that is "not set".
		try
		{
			var value = GameInterfaceAPI.GetSettingString( name );
			return value ? String( value ) : '';
		}
		catch ( e )
		{
			return '';
		}
	};

	var _DecodeName = function ( hex )
	{
		// Since 14 Nov 2026 the launcher puts an "n" in front, so the game
		// does not read the value as a huge number and warn about it.
		if ( hex && hex.charAt( 0 ) === 'n' )
			hex = hex.substr( 1 );
		if ( !hex || hex.length % 2 !== 0 || /[^0-9a-fA-F]/.test( hex ) )
			return '';
		var escaped = '';
		for ( var i = 0; i < hex.length; i += 2 )
			escaped += '%' + hex.substr( i, 2 );
		try
		{
			return decodeURIComponent( escaped );
		}
		catch ( e )
		{
			return '';
		}
	};

	var _lastHex = null;
	var _name = '';

	// Match recordings (4 Oct 2026, reworked 6 Oct 2026). With cs_autorecord 1
	// (the launcher's "Save a recording of every match" setting, on unless
	// turned off) the HUD starts a recording of the match on the player's own
	// PC, in csgo/cs_recordings, named by date, time and map.
	//
	// WHY IT KEEPS ASKING. The game only lets a recording START between
	// rounds: in freeze time, after a round has been won, or in warm-up. In
	// the middle of a round it answers "Please start demo recording after
	// current round is over" and does nothing (it also refuses while the
	// player is flashed or a smoke is out). The first version asked every 20
	// seconds for four minutes and then gave up, so a freeze time of 15
	// seconds could be stepped over every time and the whole match went
	// unrecorded. Now it never gives up:
	//
	//   - until a recording has probably started, it asks every 5 seconds;
	//   - when a new round begins (the round clock jumps back) it asks four
	//     times in the next 12 seconds, which is inside freeze time;
	//   - after that it asks once every 30 seconds for the rest of the game,
	//     in case the recording was stopped by something.
	//
	// 7 Oct 2026: once an ask has landed (so a recording is running) and this
	// build tells us the round clock, the asking is cut down, because every
	// ask put an "Already recording" line in the console: twice in the 12
	// seconds after each new round begins instead of four times, and
	// otherwise once every two minutes instead of every 30 seconds. A
	// recording that was stopped is still started again, as a new file, at
	// the next round start, which is the only time the game allows it anyway.
	// When the round clock is not known nothing has changed.
	//
	// Asking while a recording is running is harmless: the game answers
	// "Already recording" and nothing changes. Each ask carries the time of
	// that moment in the name, so a recording that starts again later in the
	// match is a new file and never writes over the first one. The practice
	// maps and recordings being played back are left alone.
	var _seconds = 0;
	var _recordAsked = -100;      // _seconds at the last ask
	var _recordBurst = 0;         // seconds left of asking often, after a round began
	var _recordProbably = false;  // an ask has landed in freeze time or warm-up
	var _recordPractice = false;
	var _lastClock = null;
	var _TwoDigits = function ( n ) { return ( n < 10 ? '0' : '' ) + n; };

	// Seconds into the round, or null when this build will not say.
	var _RoundClock = function ()
	{
		try
		{
			var time = GameStateAPI.GetTimeDataJSO();
			if ( time )
			{
				var elapsed = Number( time.roundtime_elapsed );
				if ( !isNaN( elapsed ) )
					return elapsed;
			}
		}
		catch ( e ) {}
		return null;
	};

	var _InWarmup = function ()
	{
		try { return !!GameStateAPI.IsGameInWarmup(); } catch ( e ) { return false; }
	};

	var _AskToRecord = function ()
	{
		var map = '';
		try { map = String( GameStateAPI.GetMapBSPName() || '' ); } catch ( e2 ) {}
		map = map.toLowerCase().replace( /^.*[\\\/]/, '' ).replace( /[^a-z0-9_]/g, '' );
		if ( map === '' )
			return false;   // not in a map yet; asked again next time
		if ( /^(aim_botz|config_generator|vmodel_|xhair_)/.test( map ) )
		{
			_recordPractice = true;   // a practice map: nothing to record
			return false;
		}
		var now = new Date();
		var name = 'cs_recordings/' + now.getFullYear() + '-' + _TwoDigits( now.getMonth() + 1 ) + '-' +
			_TwoDigits( now.getDate() ) + '_' + _TwoDigits( now.getHours() ) + '-' +
			_TwoDigits( now.getMinutes() ) + '_' + map;
		GameInterfaceAPI.ConsoleCommand( 'record "' + name + '"' );
		return true;
	};

	// Called once a second by the HUD copy of this script.
	var _RecordTick = function ()
	{
		_seconds++;
		if ( _recordPractice || _Setting( 'cs_autorecord' ) !== '1' )
			return;
		// 29 Nov 2026: a warm-up routine on a local game is not a match.
		if ( _Setting( 'cs_routine_go' ) !== '' || ( _rtLast !== '' && Date.now() - _rtSeenAt < 4000 ) )
			return;
		// 4 Dec 2026 (play test): once a routine had finished and you stayed
		// on its map, the routine's own marks were gone, so a recording was
		// started there and then asked for again and again ("Already
		// recording." filled the console). A game with cheats on is never a
		// match, and the map a routine ran on stays practice until the map
		// changes (_RoutineCleanup sets _recordPractice).
		if ( _Setting( 'sv_cheats' ) === '1' )
			return;
		try
		{
			if ( GameStateAPI.IsDemoOrHltv() )
				return;
		}
		catch ( e ) {}

		// A new round: the round clock has jumped back.
		var clock = _RoundClock();
		if ( clock !== null && _lastClock !== null && clock < _lastClock - 2 )
			_recordBurst = 12;
		_lastClock = clock;

		var warmup = _InWarmup();
		var every = _recordProbably ? 30 : 5;
		if ( _recordProbably && clock !== null )
			every = 120;   // 7 Oct 2026: see the note above
		if ( _recordBurst > 0 )
		{
			_recordBurst--;
			every = ( _recordProbably && clock !== null ) ? 6 : 3;
		}
		else if ( warmup && !_recordProbably )
		{
			every = 3;
		}
		if ( _seconds < 3 || _seconds - _recordAsked < every )
			return;
		if ( _AskToRecord() )
		{
			_recordAsked = _seconds;
			// An ask at the very start of a round, or in warm-up, is one the
			// game accepts, so from here on the asking slows down.
			if ( _recordBurst > 0 || warmup )
				_recordProbably = true;
		}
	};

	// 7 Oct 2026 (speed): the panels are remembered once found. They used to be
	// searched for through the whole HUD, and the whole main menu, every second.
	var _panel = null;
	var _graph = null;

	// 29 Nov 2026: THE REST OF THE PICTURE while filming.
	//
	// The replay controls bar (HudDemoPlayback, our own bar from
	// GC/tools/pbin_demo_ui.py) shows by itself for 8 seconds whenever a
	// replay starts, and filming runs through those 8 seconds in moments, so it
	// ended up in the first stretch of footage. It is always kept out while
	// anything is filmed.
	//
	// For montage footage with no HUD or the kill feed only (cs_montage_hud 0
	// or 1, set by the launcher), the parts of the HUD the game's own "kill
	// feed only" setting leaves behind go too: pings and other markers in the
	// world (HudInWorld), the spectator bar and its darkened edges, the round
	// end banner, alerts and hints, the chat and radio lines, the damage
	// arrows, the death camera panel, the team counter and the rest. The kill
	// feed (HudDeathNotice), the scope (HudReticle) and the watermark stay.
	// With the full HUD asked for (2) only the replay bar goes.
	var _hudParts = {};
	var HUD_PARTS = [ 'HudInWorld', 'HudSpecPlayer', 'HudSpectator', 'HudSpectatorVignetting', 'HudWinPanel',
		'HudAlerts', 'HudHintText', 'HudChat', 'HudRadio', 'HudFreezePanel', 'HudDamageIndicator', 'HudTeamCounter',
		'HudProgressBar', 'HudVote', 'HudDemolitionProgression', 'HudMissionPanel', 'OutOfAmmo', 'HudRadar',
		'HudMoney', 'HudHealthArmor', 'HudWeaponPanel', 'HudWeaponSelection', 'HudGameIcons', 'Compass',
		'HudTabletHints', 'ShieldDamageAlert', 'HudAutoDisconnect' ];
	var _Collapse = function ( id )
	{
		try
		{
			var part = _hudParts[ id ];
			if ( !part || !part.IsValid() )
			{
				part = _ctx.FindChildTraverse( id );
				_hudParts[ id ] = part;
			}
			if ( part && part.IsValid() && part.style.visibility !== 'collapse' )
				part.style.visibility = 'collapse';
		}
		catch ( e ) {}
	};
	var _HudHidden = function ()
	{
		var hud = _Setting( 'cs_montage_hud' );
		return _Setting( 'cs_clip' ) === '1' && ( hud === '0' || hud === '1' );
	};
	var _HideForFilming = function ()
	{
		_Collapse( 'HudDemoPlayback' );
		var hud = _Setting( 'cs_montage_hud' );
		if ( hud === '0' || hud === '1' )
		{
			for ( var i = 0; i < HUD_PARTS.length; i++ )
				_Collapse( HUD_PARTS[ i ] );
		}
	};
	var _teamMenu = null;

	// MONTAGE FOOTAGE (28 Nov 2026). While the launcher films montage footage
	// it sets cs_montage_feed (and cs_clip 1, as for any filming):
	//
	//   1 = only the player's own kills stay in the kill feed
	//   2 = the kill feed is hidden altogether
	//   3 = as 1, for footage through the victim's eyes (see below)
	//   0 or not set = the kill feed is left alone
	//
	// The game marks a kill feed line with the class DeathNotice_Killer when
	// the player whose eyes the recording is from made the kill. Every other
	// line is collapsed, so the player's own kills close up into a neat list.
	// Lines are re-used by the game for later kills, so each one is set both
	// ways on every pass. The pass runs on every frame, not five times a
	// second, because footage is filmed at hundreds of pictures a second and
	// somebody else's kill must not flash up for any of them. It only ever
	// runs in the hidden copy of the game that films; in a match it never
	// starts.
	//
	// LATER ON 28 NOV 2026: views from a game server's recording. There the
	// game only marks kills by whoever the camera is following, so:
	//   - through the victim's eyes (3), the line the game marks is the
	//     victim's death (DeathNotice_Victim), which is the player's kill, so
	//     it stays;
	//   - with a free camera nobody is followed and nothing is marked, so a
	//     line also stays when its attacker's name is the player's own. The
	//     launcher hands the name over in cs_montage_who (the same way as the
	//     watermark's name). If this build does not let the script read the
	//     name off the line, such a line is simply hidden like the others.
	var _feed = null;
	var _feedLoop = false;
	var _whoHex = null;
	var _who = '';

	var _LineIsBy = function ( line, who )
	{
		if ( !who )
			return false;
		try
		{
			var label = line.FindChildTraverse( 'Attacker' );
			var text = label ? String( label.text || '' ) : '';
			if ( text.indexOf( '{' ) !== -1 )
				return false;   // the name has not been filled in where the script can see it
			return text.replace( /<[^>]*>/g, '' ).indexOf( who ) !== -1;
		}
		catch ( e )
		{
			return false;
		}
	};

	var _FeedMode = function ()
	{
		if ( _Setting( 'cs_clip' ) !== '1' )
			return '';
		var mode = _Setting( 'cs_montage_feed' );
		return ( mode === '1' || mode === '2' || mode === '3' ) ? mode : '';
	};

	var _FeedLines = function ()
	{
		if ( !_feed || !_feed.IsValid() )
		{
			var notice = _ctx.FindChildTraverse( 'HudDeathNotice' );
			_feed = notice ? notice.FindChildTraverse( 'VisibleNotices' ) : null;
		}
		return ( _feed && _feed.IsValid() ) ? _feed.Children() : [];
	};

	var _FeedPass = function ()
	{
		if ( !_ctx || !_ctx.IsValid() || !_Current() )
		{
			_feedLoop = false;
			return;
		}
		var mode = _FeedMode();
		var hiding = _HudHidden();
		if ( mode !== '' || hiding )
			_HideForFilming();   // every frame while montage footage is filmed
		try
		{
			var own = mode === '1' || mode === '3';
			var hex = own ? _Setting( 'cs_montage_who' ) : '';
			if ( hex !== _whoHex )
			{
				_whoHex = hex;
				_who = _DecodeName( hex );
			}
			var lines = _FeedLines();
			for ( var i = 0; i < lines.length; i++ )
			{
				var line = lines[ i ];
				var keep = mode === '' ||
					( own && ( line.BHasClass( 'DeathNotice_Killer' ) || _LineIsBy( line, _who ) ||
						( mode === '3' && line.BHasClass( 'DeathNotice_Victim' ) ) ) );
				line.style.visibility = keep ? 'visible' : 'collapse';
			}
		}
		catch ( e ) {}
		if ( mode === '' && !hiding )
		{
			// Not montage footage (any more): every line was just put back,
			// and the passes stop.
			_feedLoop = false;
			return;
		}
		$.Schedule( 0.0, _FeedPass );
	};

	// THE DEATH BANNER (29 Nov 2026). Like FACEIT's "This match is being
	// played on FACEIT": when the player dies in a live match, a small bar
	// slides up under the death card, low in the middle of the screen:
	//
	//   This match is      |  CS:GO PROJECT
	//   being played on    |
	//
	// A blue border draws itself round it, starting at the top left corner
	// and going down the left side, along the bottom, up the right side and
	// back along the top. It stays for 4 seconds, then fades away. It never
	// shows while the player is alive, so it does not get in the way, but
	// anyone watching a stream sees it every time the streamer dies.
	//
	// Players cannot turn it off. It only shows in live matches: competitive
	// (5v5 and League) and wingman, not in warm-up, not on the
	// deathmatch or casual servers, not on practice maps, and never in a
	// replay, GOTV or a clip being filmed.
	//
	// HOW A DEATH IS SPOTTED. The kill feed marks the line for the player's
	// own death with the class DeathNotice_Victim (the montage footage code
	// above leans on the same class). The banner shows when such a line
	// appears. It shows at most once a round, because once the player is
	// dead and watching a team mate, the game can mark that team mate's death
	// the same way. A new round is told by the round clock jumping back; if
	// this build will not say the round clock, there must be 25 seconds
	// between banners instead.
	//
	// The banner is made by this script, inside the HUD, the first time it is
	// needed, so the HUD layout itself did not have to change. Its look is in
	// cs_watermark.css, under "the death banner".
	var BANNER_SECONDS = 4.0;
	var _banner = null;
	var _bannerLoop = false;
	var _bannerVictim = false;    // a death line for the player was showing last pass
	var _bannerRound = 0;         // goes up by one each new round
	var _bannerShownRound = -1;
	var _bannerShownAt = -1000;   // Date.now() / 1000 at the last banner
	var _bannerClock = null;
	var _bannerPractice = null;   // the map name the practice check was last made for
	var _bannerIsPractice = false;
	var _bannerToken = 0;         // goes up each time a banner starts, so old timers stand down

	// AddClass takes ONE class name. Given "a b" it adds a single class called
	// "a b" that no style matches (seen in the game 29 Nov 2026: STRIKE came out
	// in the plain font and the border never drew). So names are added one by one.
	var _BannerClasses = function ( panel, names )
	{
		var list = String( names ).split( ' ' );
		for ( var i = 0; i < list.length; i++ )
		{
			if ( list[ i ] !== '' )
				panel.AddClass( list[ i ] );
		}
	};

	var _BannerLabel = function ( parent, text, cls )
	{
		var label = $.CreatePanel( 'Label', parent, '' );
		label.text = text;
		_BannerClasses( label, cls );
		try { label.hittest = false; } catch ( e ) {}
		return label;
	};

	var _BannerPanel = function ( parent, cls )
	{
		var p = $.CreatePanel( 'Panel', parent, '' );
		_BannerClasses( p, cls );
		try { p.hittest = false; } catch ( e ) {}
		return p;
	};

	var _MakeBanner = function ()
	{
		if ( _banner && _banner.IsValid() )
			return _banner;
		var root = $.CreatePanel( 'Panel', _ctx, 'CsDeathBanner' );
		root.AddClass( 'cs-dthb' );
		root.AddClass( 'cs-dthb--off' );
		try { root.hittest = false; root.hittestchildren = false; } catch ( e ) {}

		var content = _BannerPanel( root, 'cs-dthb__content' );
		var small = _BannerPanel( content, 'cs-dthb__small' );
		_BannerLabel( small, 'This match is', 'cs-dthb__line' );
		_BannerLabel( small, 'being played on', 'cs-dthb__line' );
		_BannerPanel( content, 'cs-dthb__divider' );
		var word = _BannerPanel( content, 'cs-dthb__wordmark' );
		_BannerLabel( word, 'CS:GO', 'cs-dthb__word' );
		_BannerLabel( word, 'PROJECT', 'cs-dthb__word cs-dthb__word--strike' );

		// The four sides of the border, in the order they are drawn.
		_BannerPanel( root, 'cs-dthb__edge cs-dthb__edge--left' );
		_BannerPanel( root, 'cs-dthb__edge cs-dthb__edge--bottom' );
		_BannerPanel( root, 'cs-dthb__edge cs-dthb__edge--right' );
		_BannerPanel( root, 'cs-dthb__edge cs-dthb__edge--top' );

		_banner = root;
		return root;
	};

	var _ShowBanner = function ()
	{
		var b;
		try { b = _MakeBanner(); } catch ( e ) { return; }
		if ( !b || !b.IsValid() )
			return;
		// Back to the start, in case the last one has not finished fading.
		b.RemoveClass( 'cs-dthb--in' );
		b.RemoveClass( 'cs-dthb--draw' );
		b.RemoveClass( 'cs-dthb--off' );
		var shown = ++_bannerToken;
		// Half a second after the death, so it comes in just after the death
		// card. The slide and the border are started a frame apart from the
		// panel showing, or the game skips straight to the end of them.
		$.Schedule( 0.5, function ()
		{
			if ( !b.IsValid() || _bannerToken !== shown )
				return;
			b.AddClass( 'cs-dthb--in' );
			b.AddClass( 'cs-dthb--draw' );
		} );
		$.Schedule( 0.5 + BANNER_SECONDS, function ()
		{
			if ( !b.IsValid() || _bannerToken !== shown )
				return;
			b.RemoveClass( 'cs-dthb--in' );   // fades out
			$.Schedule( 0.4, function ()
			{
				if ( !b.IsValid() || _bannerToken !== shown )
					return;
				b.RemoveClass( 'cs-dthb--draw' );
				b.AddClass( 'cs-dthb--off' );
			} );
		} );
	};

	var _HideBanner = function ()
	{
		if ( _banner && _banner.IsValid() && !_banner.BHasClass( 'cs-dthb--off' ) )
		{
			_bannerToken++;
			_banner.RemoveClass( 'cs-dthb--in' );
			_banner.RemoveClass( 'cs-dthb--draw' );
			_banner.AddClass( 'cs-dthb--off' );
		}
	};

	// A live match: competitive or wingman, not warm-up, not a replay, GOTV
	// or a clip, not a practice map.
	var _LiveMatch = function ()
	{
		try
		{
			if ( GameStateAPI.IsDemoOrHltv() )
				return false;
		}
		catch ( e ) {}
		if ( _Setting( 'cs_clip' ) === '1' || _InWarmup() )
			return false;
		var mode = '';
		try { mode = String( GameStateAPI.GetGameModeInternalName( false ) || '' ); } catch ( e2 ) {}
		if ( mode !== 'competitive' && mode !== 'scrimcomp2v2' )
			return false;
		var map = '';
		try { map = String( GameStateAPI.GetMapBSPName() || '' ); } catch ( e3 ) {}
		if ( map !== _bannerPractice )
		{
			_bannerPractice = map;
			var bare = map.toLowerCase().replace( /^.*[\\\/]/, '' );
			_bannerIsPractice = bare === '' || /^(aim_botz|config_generator|vmodel_|xhair_)/.test( bare );
		}
		return !_bannerIsPractice;
	};

	// Five times a second, from the HUD copy only.
	var _BannerPass = function ()
	{
		if ( !_ctx || !_ctx.IsValid() || !_Current() )
		{
			_bannerLoop = false;
			return;
		}
		try
		{
			var clock = _RoundClock();
			if ( clock !== null && _bannerClock !== null && clock < _bannerClock - 2 )
				_bannerRound++;
			_bannerClock = clock;

			if ( !_LiveMatch() )
			{
				_bannerVictim = false;
				_HideBanner();
			}
			else
			{
				var victim = false;
				var lines = _FeedLines();
				for ( var i = 0; i < lines.length; i++ )
				{
					if ( lines[ i ].BHasClass( 'DeathNotice_Victim' ) )
					{
						victim = true;
						break;
					}
				}
				var now = Date.now() / 1000;
				var newRound = clock !== null ? _bannerRound !== _bannerShownRound : now - _bannerShownAt >= 25;
				if ( victim && !_bannerVictim && newRound )
				{
					_bannerShownRound = _bannerRound;
					_bannerShownAt = now;
					_ShowBanner();
				}
				_bannerVictim = victim;
			}
		}
		catch ( e ) {}
		$.Schedule( 0.2, _BannerPass );
	};

	// 29 Nov 2026: WARM-UP ROUTINES.
	//
	// A routine is a list of drills made on the launcher's Warm-up page and
	// played on a local game (csgo/scripts/vscripts/csgo_project/
	// cs_routine.nut does the work). This script has three small jobs:
	//
	//   - STARTING IT. The launcher's start config sets cs_routine_go to
	//     "r<token>_<drill number>" and loads the map. Once the HUD is up on a
	//     local game (sv_cheats is 1 there and never on a match server), the
	//     HUD copy runs the routine script and tells it where to carry on.
	//     The same happens again after each map change inside a routine.
	//   - SHOWING IT. The routine script sets cs_routine_hud twice a second:
	//     "h|count|drill|drills|title|line|percent|mode". The count changes
	//     every time, so a value that stops changing means the routine is not
	//     running any more and the panel goes away.
	//   - THE CONTROLS. While a routine runs, the pause menu (Esc) gets Next
	//     drill, Restart drill and End routine buttons.
	//
	// If the player leaves for a match half way, the leftovers are cleared
	// (the console log is turned back off) as soon as the HUD is up on a
	// server that is not a local game.
	var _rtLoop = false;
	var _rtMenuLoop = false;
	var _rtLast = '';
	var _rtDrillKey = '';
	var _rtSeenAt = 0;
	var _rtBootAt = 0;
	var _rtAwaySince = 0;
	var _rtGoSince = 0;
	var _rtPanel = null;
	var _rtParts = null;
	var _rtMenu = null;
	var _rtWatch = null;
	var _rtKickAt = 0;
	var _rtChatPrev = null;

	var _RoutineFresh = function ()
	{
		var value = _Setting( 'cs_routine_hud' );
		var now = Date.now();
		if ( value !== _rtLast )
		{
			_rtLast = value;
			_rtSeenAt = now;
		}
		return value !== '' && now - _rtSeenAt < 4000;
	};

	var _RoutineGo = function ()
	{
		var m = /^r(\d{1,9})_(\d{1,3})$/.exec( _Setting( 'cs_routine_go' ) );
		return m ? { token: m[ 1 ], index: m[ 2 ] } : null;
	};

	var _RoutineCleanup = function ()
	{
		GameInterfaceAPI.ConsoleCommand( 'setinfo cs_routine_go ""' );
		GameInterfaceAPI.ConsoleCommand( 'setinfo cs_routine_hud ""' );
		GameInterfaceAPI.ConsoleCommand( 'con_logfile ""' );
		// R back to plain reload once a routine is over (3 Dec 2026).
		GameInterfaceAPI.ConsoleCommand( 'bind r +reload' );
		// Particles back on after the target drills, which turn them off so
		// no blood covers the cut-outs (4 Dec 2026).
		GameInterfaceAPI.ConsoleCommand( 'r_drawparticles 1' );
		GameInterfaceAPI.ConsoleCommand( 'wu_names_on' );
		_recordPractice = true;
	};

	var _RoutineLabel = function ( parent, cls, text )
	{
		var label = $.CreatePanel( 'Label', parent, '' );
		label.AddClass( cls );
		label.text = text;
		try { label.hittest = false; } catch ( e ) {}
		return label;
	};

	var _RoutineMakeHud = function ()
	{
		if ( _rtPanel && _rtPanel.IsValid() )
			return;
		var root = $.CreatePanel( 'Panel', _ctx, 'CsRoutineHud' );
		root.AddClass( 'cs-rt' );
		root.AddClass( 'cs-rt--off' );
		try { root.hittest = false; root.hittestchildren = false; } catch ( e ) {}
		var head = $.CreatePanel( 'Panel', root, '' );
		head.AddClass( 'cs-rt__head' );
		_RoutineLabel( head, 'cs-rt__brand', 'WARM-UP' );
		var step = _RoutineLabel( head, 'cs-rt__step', '' );
		var title = _RoutineLabel( root, 'cs-rt__title', '' );
		var track = $.CreatePanel( 'Panel', root, '' );
		track.AddClass( 'cs-rt__track' );
		var fill = $.CreatePanel( 'Panel', track, '' );
		fill.AddClass( 'cs-rt__fill' );
		var line = _RoutineLabel( root, 'cs-rt__line', '' );
		_RoutineLabel( root, 'cs-rt__hint', 'Esc: same spot again, next drill, restart or stop' );
		_rtPanel = root;
		_rtParts = { step: step, title: title, fill: fill, line: line };
	};

	var _RoutineDraw = function ( fresh )
	{
		if ( !fresh )
		{
			if ( _rtPanel && _rtPanel.IsValid() )
				_rtPanel.AddClass( 'cs-rt--off' );
			return;
		}
		var f = _rtLast.split( '|' );
		if ( f.length < 8 )
			return;
		_RoutineMakeHud();
		if ( !_rtPanel || !_rtPanel.IsValid() )
			return;
		var percent = Number( f[ 6 ] );
		if ( isNaN( percent ) || percent < 0 ) percent = 0;
		if ( percent > 100 ) percent = 100;
		// A new drill: the panel stands out for two seconds, as the centre
		// message that used to say it has gone (23 Dec 2026).
		var drillKey = f[ 2 ] + '|' + f[ 3 ] + '|' + f[ 4 ];
		if ( drillKey !== _rtDrillKey && f[ 7 ] !== 'load' && f[ 7 ] !== 'done' )
		{
			_rtDrillKey = drillKey;
			var lit = _rtPanel;
			lit.AddClass( 'cs-rt--new' );
			$.Schedule( 2.0, function () { if ( lit && lit.IsValid() ) lit.RemoveClass( 'cs-rt--new' ); } );
		}
		_rtParts.step.text = 'DRILL ' + f[ 2 ] + ' OF ' + f[ 3 ];
		_rtParts.title.text = f[ 4 ];
		_rtParts.line.text = f[ 5 ];
		_rtParts.fill.style.width = percent + '%';
		_rtPanel.SetHasClass( 'cs-rt--done', f[ 7 ] === 'done' );
		_rtPanel.RemoveClass( 'cs-rt--off' );
	};

	// Four times a second, from the HUD copy only.
	var _RoutineHudPass = function ()
	{
		if ( !_ctx || !_ctx.IsValid() || !_Current() )
		{
			_rtLoop = false;
			return;
		}
		try
		{
			var fresh = _RoutineFresh();
			var go = _RoutineGo();
			var now = Date.now();
			var replay = false;
			try { replay = !!GameStateAPI.IsDemoOrHltv(); } catch ( e2 ) {}
			// Only inside a loaded map: the HUD also exists at the main menu
			// and on the loading screen, where there is nothing to start yet.
			var map = '';
			try { map = String( GameStateAPI.GetMapBSPName() || '' ); } catch ( e3 ) {}
			if ( go && !fresh && !replay && map !== '' )
			{
				var cheats = _Setting( 'sv_cheats' );
				if ( cheats === '1' || cheats === 'true' || Number( cheats ) === 1 )
				{
					_rtAwaySince = 0;
					if ( now - _rtBootAt > 3000 )
					{
						_rtBootAt = now;
						// The echo lands in the routine's console log, so a routine
						// that never starts can be told apart from one never asked for.
						GameInterfaceAPI.ConsoleCommand( 'echo WU-HUD starting routine ' + go.token + ' at drill ' + go.index );
						GameInterfaceAPI.ConsoleCommand( 'script_execute csgo_project/cs_routine' );
						GameInterfaceAPI.ConsoleCommand( 'script WU_Boot(' + go.token + ',' + go.index + ')' );
					}
				}
				else if ( _rtAwaySince === 0 )
				{
					_rtAwaySince = now;
				}
				else if ( now - _rtAwaySince > 5000 )
				{
					_rtAwaySince = 0;
					_RoutineCleanup();
				}
			}
			else
			{
				_rtAwaySince = 0;
			}
			// Once a second while a routine is on in a local game: the game
			// clears a script's timers whenever a round restarts, and this
			// starts the routine's timer again if that has happened.
			if ( go && map !== '' && !replay && now - _rtKickAt >= 1000 )
			{
				var on = _Setting( 'sv_cheats' );
				if ( on === '1' || on === 'true' || Number( on ) === 1 )
				{
					_rtKickAt = now;
					GameInterfaceAPI.ConsoleCommand( 'script_execute csgo_project/cs_routine_kick' );
					// A routine never sits in the game's own warm-up period.
					if ( _InWarmup() )
						GameInterfaceAPI.ConsoleCommand( 'mp_do_warmup_period 0; mp_warmup_end' );
				}
			}
			if ( go && fresh && !replay )
			{
				_RoutineHeadshots();
				try { _RoutineChat(); } catch ( e6 ) {}
			}
			else
			{
				_rtChatPrev = null;
			}
			_RoutineDraw( fresh );
		}
		catch ( e ) {}
		$.Schedule( 0.25, _RoutineHudPass );
	};

	// 30 Nov 2026: the routine script cannot hear game events in this build,
	// so headshots are read from the kill feed. A line the local player made
	// (the feed gives it the DeathNotice_Killer class) with the headshot mark
	// showing is told to the script once.
	var _RoutineHeadshots = function ()
	{
		var feed = null;
		try { feed = _ctx.FindChildTraverse( 'HudDeathNotice' ); } catch ( e ) {}
		if ( !feed || !feed.IsValid() )
			return;
		var list = feed.FindChildTraverse( 'VisibleNotices' );
		if ( !list || !list.IsValid() )
			list = feed;
		var count = list.GetChildCount();
		for ( var i = 0; i < count; i++ )
		{
			var row = list.GetChild( i );
			if ( !row || !row.IsValid() || row.GetAttributeString( 'csr', '' ) === '1' )
				continue;
			row.SetAttributeString( 'csr', '1' );
			if ( !row.BHasClass( 'DeathNotice_Killer' ) )
				continue;
			var mark = row.FindChildTraverse( 'HeadShot' );
			if ( mark && mark.IsValid() && mark.visible )
				GameInterfaceAPI.ConsoleCommand( 'script WU_Hs()' );
		}
	};

	// 22 Dec 2026: My movements. The routine script cannot hear the chat
	// either, so chat commands such as !start and !name are read from the
	// chat box here and handed to it (WU_Chat). The game keeps the whole
	// chat in one label (ChatHistoryText); only lines that are new since the
	// last look count, and the lines the routine itself writes (they start
	// [CS:GO Project]) never do. The rest of the line after the command
	// goes over as hex, so no quote or semicolon in it can reach the console.
	var _RT_CHAT_WORDS = { help: 1, start: 1, record: 1, finish: 1, done: 1, cancel: 1, name: 1, save: 1,
		moves: 1, list: 1, play: 1, run: 1, stop: 1, 'delete': 1, remove: 1, share: 1 };

	// Review round 3 (22 Dec 2026): how the game starts a chat line before
	// the speaker's name, in every language it has (every Cstrike_Chat_* in
	// csgo\resource\csgo_*.txt, colour marks and extra spaces taken out).
	// "start~word" is a team line that can name a place: "<start> Name
	// <word> <place> : text". A plain line to everyone has no start at all.
	// After the name comes ":" or the wide "\uff1a", with or without spaces.
	// Made by tools\chat_formats_check.js, which also checks it is whole.
	var _RT_CHAT_STARTS = (
		'(Anti-Terrorista)~@|(Anti-Terroristi)|(Anti-Ter\u00f6rist)|(Anti-Ter\u00f6rist)~@|(Antiterroreinheit)|' +
		'(Antiterroreinheit)~@|(Antiterrorist)|(Antiterrorist)~@|(Antiterrorista)|(Antiterrorista)~en|' +
		'(Antiterroriste)|(Antiterroriste)~@|(Antyterrorysta)|(Antyterrorysta)~@|(Ch\u1ed1ng kh\u1ee7ng b\u1ed1)|' +
		'(Ch\u1ed1ng kh\u1ee7ng b\u1ed1)~\u1edf|(Contraterorist)|(Contraterorist)~@|(Contraterrorista)|' +
		'(Contraterrorista)~@|(Counter-Terorist\u00e9)|(Counter-Terorist\u00e9)~@|(Counter-Terrorist)|' +
		'(Counter-Terrorist)~@|(Counter-terrorist)|(Counter-terrorist)~@|(Div\u00e1k)|(ESPECTADOR(A))|(Espectador)|' +
		'(Kh\u1ee7ng b\u1ed1)|(Kh\u1ee7ng b\u1ed1)~@|(Lookout)|(Naval Officer)|(Naval Officer)~@|(N\u00e9z\u0151)|' +
		'(Pirate)|(Pirate)~@|(Spectateur)|(Spectator)|(Spettatore)|(Terorist)|(Terorist)~@|(Terorist\u00e9)|' +
		'(Terorist\u00e9)~@|(Terrorelh\u00e1r\u00edt\u00f3)|(Terrorelh\u00e1r\u00edt\u00f3)~@|(Terrorist)|' +
		'(Terrorist)~@|(Terrorista)|(Terrorista)~@|(Terrorista)~en|(Terroriste)|(Terroriste)~@|(Terroristi)|' +
		'(Terrorysta)|(Terrorysta)~@|(Ter\u00f6rist)|(Ter\u00f6rist)~@|(Theo d\u00f5i)|(Tilskuer)|(Toeschouwer)|' +
		'(Widz)|(Zuschauer)|(erikoissotilas)|(erikoissotilas)~@|(katselija)|(terroristi)|(terroristi)~@|' +
		'(\u00c5sk\u00e5dare)|(\u0130zleyici)|' +
		'(\u0391\u03bd\u03c4\u03b9-\u03c4\u03c1\u03bf\u03bc\u03bf\u03ba\u03c1\u03b1\u03c4\u03b9\u03ba\u03ae)|' +
		'(\u0391\u03bd\u03c4\u03b9-\u03c4\u03c1\u03bf\u03bc\u03bf\u03ba\u03c1\u03b1\u03c4\u03b9\u03ba\u03ae)~@|' +
		'(\u03a0\u03b1\u03c1\u03b1\u03c4\u03b7\u03c1\u03b7\u03c4\u03ae\u03c2)|' +
		'(\u03a4\u03c1\u03bf\u03bc\u03bf\u03ba\u03c1\u03ac\u03c4\u03b5\u03c2)|' +
		'(\u03a4\u03c1\u03bf\u03bc\u03bf\u03ba\u03c1\u03ac\u03c4\u03b5\u03c2)~@|' +
		'(\u0413\u043b\u044f\u0434\u0430\u0447)|' +
		'(\u041a\u043e\u043d\u0442\u0440\u0430 \u0442\u0435\u0440\u043e\u0440\u0438\u0441\u0442)|' +
		'(\u041a\u043e\u043d\u0442\u0440\u0430 \u0442\u0435\u0440\u043e\u0440\u0438\u0441\u0442)~@|' +
		'(\u041d\u0430\u0431\u043b\u044e\u0434\u0430\u0442\u0435\u043b)|' +
		'(\u041d\u0430\u0431\u043b\u044e\u0434\u0430\u0442\u0435\u043b\u044c)|(\u0421\u0421\u041e)|' +
		'(\u0421\u0421\u041e)~@|(\u0421\u043f\u0435\u0446\u043d\u0430\u0437\u043e\u0432\u0435\u0446)|' +
		'(\u0421\u043f\u0435\u0446\u043d\u0430\u0437\u043e\u0432\u0435\u0446)~@|' +
		'(\u0422\u0435\u0440\u043e\u0440\u0438\u0441\u0442)|(\u0422\u0435\u0440\u043e\u0440\u0438\u0441\u0442)~@|' +
		'(\u0422\u0435\u0440\u043e\u0440\u0438\u0441\u0442\u0430\u043c)|' +
		'(\u0422\u0435\u0440\u043e\u0440\u0438\u0441\u0442\u0430\u043c)~@|' +
		'(\u0422\u0435\u0440\u0440\u043e\u0440\u0438\u0441\u0442)|' +
		'(\u0422\u0435\u0440\u0440\u043e\u0440\u0438\u0441\u0442)~@|' +
		'(\u0e1c\u0e39\u0e49\u0e01\u0e48\u0e2d\u0e01\u0e32\u0e23\u0e23\u0e49\u0e32\u0e22)|' +
		'(\u0e1c\u0e39\u0e49\u0e01\u0e48\u0e2d\u0e01\u0e32\u0e23\u0e23\u0e49\u0e32\u0e22)~@|' +
		'(\u0e1c\u0e39\u0e49\u0e2a\u0e31\u0e07\u0e40\u0e01\u0e15\u0e01\u0e32\u0e23\u0e13\u0e4c)|' +
		'(\u0e2b\u0e19\u0e48\u0e27\u0e22\u0e15\u0e48\u0e2d\u0e15\u0e49\u0e32\u0e19\u0e1c\u0e39\u0e49\u0e01\u0e48\u0e2d\u0e01\u0e32\u0e23\u0e23\u0e49\u0e32\u0e22)|' +
		'(\u0e2b\u0e19\u0e48\u0e27\u0e22\u0e15\u0e48\u0e2d\u0e15\u0e49\u0e32\u0e19\u0e1c\u0e39\u0e49\u0e01\u0e48\u0e2d\u0e01\u0e32\u0e23\u0e23\u0e49\u0e32\u0e22)~@|' +
		'(\u30ab\u30a6\u30f3\u30bf\u30fc\u30c6\u30ed\u30ea\u30b9\u30c8)|' +
		'(\u30ab\u30a6\u30f3\u30bf\u30fc\u30c6\u30ed\u30ea\u30b9\u30c8)~@|(\u30c6\u30ed\u30ea\u30b9\u30c8)|' +
		'(\u30c6\u30ed\u30ea\u30b9\u30c8)~@|(\u53cd\u6050\u5c0f\u7d44)~@|(\u6050\u6016\u4efd\u5b50)~@|' +
		'(\u89c0\u773e)|(\uad00\uc804)|(\ub300\ud14c\ub7ec\ubd80\ub300)|(\ub300\ud14c\ub7ec\ubd80\ub300)~@|' +
		'(\ud14c\ub7ec\ub9ac\uc2a4\ud2b8)|(\ud14c\ub7ec\ub9ac\uc2a4\ud2b8)~@|*CH\u1ebeT*|' +
		'*CH\u1ebeT*(Ch\u1ed1ng kh\u1ee7ng b\u1ed1)|*CH\u1ebeT*(Kh\u1ee7ng b\u1ed1)|*DEAD*|' +
		'*DEAD*(Counter-Terrorist)|*DEAD*(Naval Officer)|*DEAD*(Pirate)|*DEAD*(Terrorist)|*DIV\u00c1K*|*DOOD*|' +
		'*DOOD*(Counter-Terrorist)|*DOOD*(Terrorist)|*D\u00d6D*|*D\u00d6D*(Antiterrorist)|*D\u00d6D*(Terrorist)|' +
		'*D\u00d8D*|*D\u00d8D*(Antiterrorist)|*D\u00d8D*(Counter-terrorist)|*D\u00d8D*(Terrorist)|*ESPECTADOR(A)*|' +
		'*ESPECTADOR*|*HALOTT*|*HALOTT*(Terrorelh\u00e1r\u00edt\u00f3)|*HALOTT*(Terrorista)|*KATSELIJA*|*KUOLLUT*|' +
		'*KUOLLUT*(erikoissotilas)|*KUOLLUT*(terroristi)|*LOOK*|*MORT*|*MORT*(Antiterroriste)|' +
		'*MORT*(Contraterorist)|*MORT*(Terorist)|*MORT*(Terroriste)|*MORTO(A)*|*MORTO(A)* (Contraterrorista)|' +
		'*MORTO(A)* (Terrorista)|*MORTO*|*MORTO*(Anti-Terroristi)|*MORTO*(Contraterrorista)|*MORTO*(Terrorista)|' +
		'*MORTO*(Terroristi)|*MRTV\u00dd*|*MRTV\u00dd*(Counter-Terorist\u00e9)|*MRTV\u00dd*(Terorist\u00e9)|' +
		'*MUERTO*|*MUERTO*(Antiterrorista)|*MUERTO*(Terrorista)|*NIE \u017bYJE*|*NIE \u017bYJE* (Antyterrorysta)|' +
		'*NIE \u017bYJE* (Terrorysta)|*N\u00c9Z\u0150*|*SPEC*|*SPETTATORE*|*THEO D\u00d5I*|*TILSK*|*TOESCH.*|*TOT*|' +
		'*TOT*(Antiterroreinheit)|*TOT*(Terrorist)|*WIDZ*|*ZUSCHAUER*|*\u00c5SK.*|*\u00d6L\u00dc*|' +
		'*\u00d6L\u00dc*(Anti-Ter\u00f6rist)|*\u00d6L\u00dc*(Ter\u00f6rist)|*\u0130ZLEY\u0130C\u0130*|' +
		'*\u039d\u0395\u039a\u03a1\u039f\u03a3*|' +
		'*\u039d\u0395\u039a\u03a1\u039f\u03a3*(\u0391\u03bd\u03c4\u03b9-\u03c4\u03c1\u03bf\u03bc\u03bf\u03ba\u03c1\u03b1\u03c4\u03b9\u03ba\u03ae)|' +
		'*\u039d\u0395\u039a\u03a1\u039f\u03a3*(\u03a4\u03c1\u03bf\u03bc\u03bf\u03ba\u03c1\u03ac\u03c4\u03b5\u03c2)|' +
		'*\u03a0\u0391\u03a1\u0391\u03a4*|*\u0413\u041b\u042f\u0414\u0410\u0427*|*\u041c\u0415\u0420\u0422\u0412*|' +
		'*\u041c\u0415\u0420\u0422\u0412* (\u0421\u043f\u0435\u0446\u043d\u0430\u0437\u043e\u0432\u0435\u0446)|' +
		'*\u041c\u0415\u0420\u0422\u0412* (\u0422\u0435\u0440\u0440\u043e\u0440\u0438\u0441\u0442)|' +
		'*\u041c\u0415\u0420\u0422\u0412\u0418\u0419*|' +
		'*\u041c\u0415\u0420\u0422\u0412\u0418\u0419*(\u0421\u0421\u041e)|' +
		'*\u041c\u0415\u0420\u0422\u0412\u0418\u0419*(\u0422\u0435\u0440\u043e\u0440\u0438\u0441\u0442\u0430\u043c)|' +
		'*\u041c\u042a\u0420\u0422\u042a\u0412*|' +
		'*\u041c\u042a\u0420\u0422\u042a\u0412*(\u041a\u043e\u043d\u0442\u0440\u0430 \u0442\u0435\u0440\u043e\u0440\u0438\u0441\u0442)|' +
		'*\u041c\u042a\u0420\u0422\u042a\u0412*(\u0422\u0435\u0440\u043e\u0440\u0438\u0441\u0442)|' +
		'*\u041d\u0410\u0411\u041b*|*\u041d\u0410\u0411\u041b\u042e\u0414\u0410\u0422\u0415\u041b\u042c*|' +
		'*\u0e15\u0e32\u0e22*|' +
		'*\u0e15\u0e32\u0e22*(\u0e1c\u0e39\u0e49\u0e01\u0e48\u0e2d\u0e01\u0e32\u0e23\u0e23\u0e49\u0e32\u0e22)|' +
		'*\u0e15\u0e32\u0e22*(\u0e2b\u0e19\u0e48\u0e27\u0e22\u0e15\u0e48\u0e2d\u0e15\u0e49\u0e32\u0e19\u0e1c\u0e39\u0e49\u0e01\u0e48\u0e2d\u0e01\u0e32\u0e23\u0e23\u0e49\u0e32\u0e22)|' +
		'*\u0e1c\u0e39\u0e49\u0e2a\u0e31\u0e07\u0e40\u0e01\u0e15\u0e01\u0e32\u0e23\u0e13\u0e4c*|*\u6b7b\u4ea1*|' +
		'*\u6b7b\u4ea1*(\u30ab\u30a6\u30f3\u30bf\u30fc\u30c6\u30ed\u30ea\u30b9\u30c8)|' +
		'*\u6b7b\u4ea1*(\u30c6\u30ed\u30ea\u30b9\u30c8)|*\u89b3\u6226*|*\u89c0\u773e*|*\u89c2\u5bdf\u8005*|' +
		'*\u9635\u4ea1*|*\u9635\u4ea1*\uff08CT\u9635\u8425\uff09|*\u9635\u4ea1*\uff08T\u9635\u8425\uff09|' +
		'*\u9635\u4ea1*\uff08\u53cd\u6050\u7cbe\u82f1\uff09|*\u9635\u4ea1*\uff08\u6050\u6016\u5206\u5b50\uff09|' +
		'*\u9663\u4ea1*|*\u9663\u4ea1*\uff08\u53cd\u6050\u5c0f\u7d44\uff09|' +
		'*\u9663\u4ea1*\uff08\u6050\u6016\u4efd\u5b50\uff09|*\uad00\uc804*|*\uc0ac\ub9dd*|' +
		'*\uc0ac\ub9dd*(\ub300\ud14c\ub7ec\ubd80\ub300)|*\uc0ac\ub9dd*(\ud14c\ub7ec\ub9ac\uc2a4\ud2b8)|' +
		'\uff08CT\u9635\u8425\uff09|\uff08CT\u9635\u8425\uff09~@|\uff08T\u9635\u8425\uff09|' +
		'\uff08T\u9635\u8425\uff09~@|\uff08\u53cd\u6050\u5c0f\u7d44\uff09|\uff08\u53cd\u6050\u7cbe\u82f1\uff09|' +
		'\uff08\u53cd\u6050\u7cbe\u82f1\uff09~@|\uff08\u6050\u6016\u4efd\u5b50\uff09|' +
		'\uff08\u6050\u6016\u5206\u5b50\uff09|\uff08\u6050\u6016\u5206\u5b50\uff09~@|\uff08\u89b3\u6226\u8005\uff09|' +
		'\uff08\u89c2\u5bdf\u8005\uff09'
	).split( '|' );
	// Every start once, and for the starts the game puts a place after (a
	// living player's team line) the pattern for "<word> <place> :". Dead
	// and spectator lines never name a place in any language, so a place
	// there is not taken (review round 3: "Rock @ A" talking is not Rock).
	var _rtChatStarts = [ '' ];
	var _rtChatPlaces = [ null ];
	( function ()
	{
		for ( var i = 0; i < _RT_CHAT_STARTS.length; i++ )
		{
			var cut = _RT_CHAT_STARTS[ i ].indexOf( '~' );
			var start = cut < 0 ? _RT_CHAT_STARTS[ i ] : _RT_CHAT_STARTS[ i ].slice( 0, cut );
			var at = _rtChatStarts.indexOf( start );
			if ( at < 0 )
			{
				at = _rtChatStarts.length;
				_rtChatStarts.push( start );
				_rtChatPlaces.push( null );
			}
			if ( cut >= 0 )
			{
				// The place words are @, en and one Vietnamese word.
				var word = _RT_CHAT_STARTS[ i ].slice( cut + 1 ).replace( /[.*+?^${}()|[\]\\]/g, '\\$&' );
				// One start can take more than one word ("(Terrorista)": @ and en).
				_rtChatPlaces[ at ] = ( _rtChatPlaces[ at ] || [] ).concat( [ word ] );
			}
		}
		for ( var k = 0; k < _rtChatPlaces.length; k++ )
		{
			if ( _rtChatPlaces[ k ] )
				_rtChatPlaces[ k ] = new RegExp( '^ (?:' + _rtChatPlaces[ k ].join( '|' ) + ') (.+?) ?[:\\uff1a] ?(.*)$' );
		}
	} )();

	// Colour marks, invisible direction marks and runs of spaces are taken
	// out of chat lines and names the same way, so the two can be compared.
	var _ChatClean = function ( text )
	{
		return String( text || '' ).replace( /[\u0000-\u0008\u000b\u000c\u000e-\u001f\u007f\u061c\u180e\u200b-\u200f\u202a-\u202e\u2060-\u2069\ufeff]/g, '' )
			.replace( /\s+/g, ' ' ).replace( /^ | $/g, '' );
	};

	var _ChatPlain = function ( html )
	{
		return _ChatClean( String( html ).replace( /<[^>]*>/g, '' ).replace( /&lt;/g, '<' ).replace( /&gt;/g, '>' )
			.replace( /&quot;/g, '"' ).replace( /&#0?39;/g, "'" ).replace( /&nbsp;/g, ' ' ).replace( /&amp;/g, '&' ) );
	};

	var _ChatHex = function ( text )
	{
		var out = '';
		for ( var i = 0; i < text.length && out.length < 120; i++ )
		{
			var c = text.charCodeAt( i );
			if ( c < 32 || c > 126 )
				continue;
			out += ( c < 16 ? '0' : '' ) + c.toString( 16 );
		}
		return out;
	};

	var _ChatSquash = _ChatClean;

	// Review round 2 (22 Dec 2026): the names you go by in this game, so only
	// your own chat lines count. Empty when the game will not say, and then
	// no line counts.
	var _ChatMyNames = function ()
	{
		var names = [];
		try
		{
			var n = _ChatClean( GameStateAPI.GetPlayerName( GameStateAPI.GetLocalPlayerXuid() ) );
			if ( n !== '' ) names.push( n );
		}
		catch ( e ) {}
		try
		{
			var p = _ChatClean( MyPersonaAPI.GetName() );
			if ( p !== '' && names.indexOf( p ) < 0 ) names.push( p );
		}
		catch ( e2 ) {}
		return names;
	};

	// What was said in `line` if one of `names` said it, or null. The line
	// must be exactly one of the game's own shapes with that name in it
	// (review round 3): "(1)Rock", "*x* Rock" or "Rock @ A" talking is not
	// Rock, because no language starts a line that way or puts a place after
	// a line to everyone. "(Terrorist) Rock" in the all chat still reads like
	// Rock's team line; the one-person check in the game is the guard there.
	var _ChatSaid = function ( line, names )
	{
		var after = function ( start, name )
		{
			if ( line.slice( 0, start.length ) !== start )
				return null;
			var s = line.slice( start.length );
			if ( start !== '' && s.charAt( 0 ) === ' ' )
				s = s.slice( 1 );
			if ( s.slice( 0, name.length ) !== name )
				return null;
			return s.slice( name.length );
		};
		for ( var n = 0; n < names.length; n++ )
		{
			var name = names[ n ];
			if ( !name )
				continue;
			for ( var i = 0; i < _rtChatStarts.length; i++ )
			{
				var rest = after( _rtChatStarts[ i ], name );
				if ( rest === null )
					continue;
				var m = /^ ?[:\uff1a] ?(.*)$/.exec( rest );
				if ( m )
					return m[ 1 ];
				m = _rtChatPlaces[ i ] ? _rtChatPlaces[ i ].exec( rest ) : null;
				if ( m )
					return m[ 2 ];
			}
		}
		return null;
	};

	// The command in one chat line, or null: "Name : !play mid to window".
	// Only lines said by one of `names` (yours) count.
	var _ChatCommand = function ( line, names )
	{
		if ( line.indexOf( '[CS:GO Project]' ) >= 0 || line.indexOf( '!' ) < 0 )
			return null;
		if ( !names || names.length === 0 )
			return null;
		var said = _ChatSaid( line, names );
		var m = said === null ? null : /^!([A-Za-z]{2,8})(?:\s+(.*))?$/.exec( said );
		if ( !m )
			return null;
		var word = m[ 1 ].toLowerCase();
		if ( !_RT_CHAT_WORDS.hasOwnProperty( word ) )
			return null;
		return { word: word, arg: m[ 2 ] ? m[ 2 ].slice( 0, 60 ) : '' };
	};

	// The lines in `now` that were not in `before`. The chat drops its
	// oldest lines once it is full, so the end of `before` is looked for at
	// the start of `now`.
	var _ChatNewLines = function ( before, now )
	{
		for ( var from = 0; from <= before.length; from++ )
		{
			var n = before.length - from;
			if ( n > now.length )
				continue;
			var same = true;
			for ( var k = 0; k < n && same; k++ )
				same = before[ from + k ] === now[ k ];
			if ( same )
				return now.slice( n );
		}
		return now;
	};

	var _RoutineChat = function ()
	{
		var label = null;
		try { label = _ctx.FindChildTraverse( 'ChatHistoryText' ); } catch ( e ) {}
		if ( !label || !label.IsValid() )
			return;
		var lines = String( label.text || '' ).split( /<br\s*\/?>|\n/i ).map( _ChatPlain ).filter( function ( l ) { return l !== ''; } );
		if ( _rtChatPrev === null )
		{
			_rtChatPrev = lines;
			return;
		}
		var fresh = _ChatNewLines( _rtChatPrev, lines );
		_rtChatPrev = lines;
		var names = fresh.length > 0 ? _ChatMyNames() : [];
		for ( var i = 0; i < fresh.length && i < 4; i++ )
		{
			var cmd = _ChatCommand( fresh[ i ], names );
			if ( cmd )
				GameInterfaceAPI.ConsoleCommand( 'script WU_Chat("' + cmd.word + '","' + _ChatHex( cmd.arg ) + '")' );
		}
	};

	var _RoutineButton = function ( parent, text, command )
	{
		var button = $.CreatePanel( 'Button', parent, '' );
		button.AddClass( 'cs-rtm__btn' );
		var label = $.CreatePanel( 'Label', button, '' );
		label.text = text;
		try { label.hittest = false; } catch ( e ) {}
		button.SetPanelEvent( 'onactivate', function ()
		{
			GameInterfaceAPI.ConsoleCommand( command );
			try { $.DispatchEvent( 'CSGOMainMenuResumeGame' ); } catch ( e2 ) {}
		} );
		return button;
	};

	var _RoutineMakeMenu = function ()
	{
		if ( _rtMenu && _rtMenu.IsValid() )
			return;
		// The buttons go in the pause menu's own side bar, beside its Resume
		// button. A panel floating over the menu drew in one place and took
		// clicks in another (29 Nov 2026).
		var bar = null;
		try { bar = _ctx.FindChildTraverse( 'JsMainMenuNavBar' ); } catch ( e ) {}
		var inBar = !!( bar && bar.IsValid() );
		var root = $.CreatePanel( 'Panel', inBar ? bar : _ctx, 'CsRoutineMenu' );
		root.AddClass( inBar ? 'cs-rtn' : 'cs-rtm' );
		root.AddClass( 'cs-rtm--off' );
		var title = $.CreatePanel( 'Label', root, '' );
		title.AddClass( inBar ? 'cs-rtn__title' : 'cs-rtm__title' );
		title.text = inBar ? 'WARM-UP' : 'WARM-UP ROUTINE';
		var row = $.CreatePanel( 'Panel', root, '' );
		row.AddClass( inBar ? 'cs-rtn__col' : 'cs-rtm__row' );
		_RoutineButton( row, inBar ? 'AGAIN' : 'Same spot again', 'script WU_Again()' );
		// 3 Dec 2026: Utility Hub only, a bot throws the lineup for you to watch.
		_rtWatch = _RoutineButton( row, inBar ? 'WATCH' : 'Watch a bot throw it', 'script WU_Watch()' );
		_RoutineButton( row, inBar ? 'NEXT' : 'Next drill', 'script WU_Skip()' );
		_RoutineButton( row, inBar ? 'RESTART' : 'Restart drill', 'script WU_Restart()' );
		_RoutineButton( row, inBar ? 'END' : 'End routine', 'script WU_Quit()' );
		_rtMenu = root;
	};

	// Twice a second, from the menu copy only.
	var _RoutineMenuPass = function ()
	{
		if ( !_ctx || !_ctx.IsValid() || !_Current() )
		{
			_rtMenuLoop = false;
			return;
		}
		try
		{
			var fresh = _RoutineFresh();
			var show = fresh && _ctx.BHasClass( 'MainMenuRootPanel--PauseMenuMode' );
			if ( show )
				_RoutineMakeMenu();
			if ( _rtMenu && _rtMenu.IsValid() )
				_rtMenu.SetHasClass( 'cs-rtm--off', !show );
			if ( _rtWatch && _rtWatch.IsValid() )
				_rtWatch.visible = _rtLast.indexOf( '|Utility Hub - ' ) >= 0;
			// A routine that was left without ending (the game was sent back
			// to the menu by hand): cleared after five minutes of nothing.
			if ( _Setting( 'cs_routine_go' ) !== '' && !fresh )
			{
				if ( _rtGoSince === 0 )
					_rtGoSince = Date.now();
				else if ( Date.now() - _rtGoSince > 300000 )
				{
					_rtGoSince = 0;
					_RoutineCleanup();
				}
			}
			else
			{
				_rtGoSince = 0;
			}
		}
		catch ( e ) {}
		$.Schedule( 0.5, _RoutineMenuPass );
	};

	var _Update = function ()
	{
		if ( !_ctx || !_ctx.IsValid() || !_Current() )
			return;   // the layout was reloaded; the new copy takes over

		// A highlight clip being filmed (cs_clip 1, which the launcher sets
		// only for that): the round-end win chance graph is kept out of the
		// picture. Looked for five times a second, so it is already hidden
		// by the time the round ends.
		var filming = _Setting( 'cs_clip' ) === '1';
		if ( filming )
		{
			try
			{
				if ( !_graph || !_graph.IsValid() )
					_graph = _ctx.FindChildTraverse( 'RoundImpactScoreReport' );
				if ( _graph && _graph.IsValid() )
					_graph.style.visibility = 'collapse';
			}
			catch ( e4 ) {}
			_HideForFilming();
		}

		if ( !_panel || !_panel.IsValid() )
			_panel = _ctx.FindChildTraverse( 'CsWatermarkHud' ) || _ctx.FindChildTraverse( 'CsWatermarkMenu' );
		var panel = _panel;
		if ( panel && panel.IsValid() )
		{
			var mode = _Setting( 'cs_watermark' );
			var show;
			if ( panel.id === 'CsWatermarkHud' )
			{
				// The HUD only exists while the player is in a game.
				show = mode === '1' || mode === '2';
			}
			else
			{
				// In the menus: always with "2", and with "1" only on the
				// pause menu, which is the menu opened during a match.
				show = mode === '2' ||
					( mode === '1' && _ctx.BHasClass( 'MainMenuRootPanel--PauseMenuMode' ) );
			}
			panel.SetHasClass( 'cs-watermark--off', !show );

			// The HUD copy looks after the match recording.
			if ( panel.id === 'CsWatermarkHud' )
			{
				try { _RecordTick(); } catch ( e3 ) {}
				// 29 Nov 2026: the death banner's passes start once and keep themselves going.
				if ( !_bannerLoop )
				{
					_bannerLoop = true;
					_BannerPass();
				}
				// 29 Nov 2026: warm-up routines (start, panel).
				if ( !_rtLoop )
				{
					_rtLoop = true;
					_RoutineHudPass();
				}
			}

			// 29 Nov 2026: the menu copy looks after the warm-up routine's
			// pause menu buttons.
			if ( panel.id !== 'CsWatermarkHud' && !_rtMenuLoop )
			{
				_rtMenuLoop = true;
				_RoutineMenuPass();
			}

			// 12 Oct 2026: while a clip is filmed the team menu is kept hidden.
			// A recording that starts the moment the player joins holds the
			// server opening that menu, and nothing in the recording closes it
			// again, so some clips showed nothing but the team menu. The
			// launcher also closes it in the copy it films (clean_recording).
			// 28 Nov 2026: montage footage. The kill feed passes are started
			// from the HUD copy, once, and keep themselves going.
			if ( filming && panel.id === 'CsWatermarkHud' && !_feedLoop && ( _FeedMode() !== '' || _HudHidden() ) )
			{
				_feedLoop = true;
				_FeedPass();
			}

			if ( filming && panel.id === 'CsWatermarkHud' )
			{
				try
				{
					if ( !_teamMenu || !_teamMenu.IsValid() )
						_teamMenu = _ctx.FindChildTraverse( 'TeamSelectMenu' );
					if ( _teamMenu && _teamMenu.IsValid() )
						_teamMenu.style.visibility = 'collapse';
				}
				catch ( e5 ) {}
			}

			var hex = _Setting( 'cs_watermark_name' );
			if ( hex !== _lastHex )
			{
				_lastHex = hex;
				_name = _DecodeName( hex );
				var label = panel.FindChildTraverse( 'CsWatermarkName' );
				if ( label && label.IsValid() )
					label.SetDialogVariable( 'cs_wm_name', _name );
				panel.SetHasClass( 'cs-watermark--noname', _name === '' );
			}
		}

		$.Schedule( filming ? 0.2 : 1.0, _Update );
	};

	_Update();
})();
