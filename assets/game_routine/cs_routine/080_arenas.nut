// ---------------------------------------------------------------------------
// Arenas: one go at a route, a checkpoint or a hold. Dying puts you back to the
// start of the same one, with full health and a full gun.

::WU.Entry <- function( role, spot, more )
{
	local e = { role = role, spot = spot, hide = null, far = null, yaw = null, t = 0.0, seq = false, trig = -1,
		hold = 0.0, life = 0.0, back = false, repeat = 0, speed = 240.0, delay = 0.0, hp = 0 };
	foreach ( k, v in more ) e[ k ] <- v;
	return e;
}

::WU.Arena <- function( label, start, yaw, list, more )
{
	local a = { label = label, start = start, yaw = yaw, pitch = 0.0, spec = list, pts = null,
		line = false, limit = 0.0, surviveWin = false, noTeleport = false, release = 0.0,
		phase = "wait", at = Time(), prog = 0, kills = 0, missed = 0, lastDone = 0.0, roster = [], need = list.len() };
	foreach ( k, v in more ) a[ k ] <- v;
	return a;
}

::WU.SetLine <- function( a, pts )
{
	a.pts = pts;
	a.line = true;
	// The line as strips (1 Dec 2026): each route step cut into pieces of up
	// to 48 units, drawn as one long thin box each, so it reads as one solid
	// line instead of a row of squares.
	a.pieces <- [];
	a.pieceAt <- [];
	for ( local i = 0; i < pts.len(); i++ )
	{
		a.pieceAt.append( a.pieces.len() );
		if ( i + 1 >= pts.len() ) continue;
		local p = pts[ i ]; local q = pts[ i + 1 ];
		local n = ( Flat( p, q ) / 48.0 ).tointeger() + 1;
		for ( local k = 0; k < n; k++ )
		{
			local f0 = k.tofloat() / n; local f1 = ( k + 1 ).tofloat() / n;
			local o = p + ( q - p ) * f0;
			local e = p + ( q - p ) * f1;
			local d = e - o;
			local len = d.Length();
			local flat = sqrt( d.x * d.x + d.y * d.y );
			a.pieces.append( { o = o + Vector( 0, 0, 0.5 ), len = len, mid = o + d * 0.5,
				yaw = atan2( d.y, d.x ) * 57.29578, pitch = -atan2( d.z, flat < 0.01 ? 0.01 : flat ) * 57.29578 } );
		}
	}
}

// Movement mode spots (1 Dec 2026). Researched from guides (see the warm-up map
// overview). Spots marked exact = true were matched to real jumps in 18 pro
// matches, so their take-off and landing are exact (x, y, z). The rest were set
// from the radar and are snapped to the floor and the top of the nearest box in
// the game. kind: jump (alone), self (climb alone using a box or wall), team (a
// bot crouches there and you jump on his head). p: start, take-off (or the bot),
// landing.
::WU_MOVES <- {
	de_mirage = [
		// Worked out from the map file itself (3 Dec 2026): the window sill is
		// at -139 (x -1104 to -1088, the opening y -712 to -536), the brick
		// pillar at the corner of Short is 48 by 48 with its top at -95, the
		// cinder block pile in Window room has its top at -96, and the hole
		// into Ladder room is over the wall at y -440 to -424, x -1216 to
		// -1132, with Ladder room's floor at -56. More than three points is
		// several jumps in a row: start, then take-off and landing for each.
		// 4 Dec 2026: you stand on the Window ledge at -135, not -139 (where
		// the pros' feet are in the demos), and the old start was on the
		// ledge itself, so you spawned stuck inside it. Both Window spots now
		// start on Window room's floor (-168) with a first hop up onto the
		// ledge, then the real jump.
		{ k = "jump", n = "Window to Short pillar", lv = "Hard", exact = true, how = "Jump up onto the Window ledge from inside Window room, run along it towards Short, then crouch jump out to the right onto the top of the brick pillar at the corner of Short. Get up at the far end of the ledge so you have the whole run for speed.", p = [ [-1190,-660,-168],[-1130,-670,-168],[-1096,-672,-135],[-1096,-556,-135],[-910,-500,-95] ] },
		{ k = "jump", n = "Window to Ladder room", lv = "Medium", exact = true, how = "Jump up onto the Window ledge from inside Window room. From the end of the ledge, jump left onto the pile of bricks, then crouch jump up and forward through the hole in the wall into Ladder room.", p = [ [-1190,-620,-168],[-1130,-640,-168],[-1096,-640,-135],[-1096,-560,-135],[-1225,-478,-96],[-1225,-470,-96],[-1172,-398,-56] ] },
		{ k = "jump", n = "Bench to Window", lv = "Medium", exact = true, how = "Strafe jump from the mid bench straight into Window, no teammate needed. Makes a sound.", p = [ [-886,-789,-222],[-1059,-682,-190],[-1087,-601,-134] ] },
		{ k = "jump", n = "Firebox", lv = "Easy", exact = true, how = "Crouch, jump, then crouch again to get on top of Firebox. A normal crouch jump falls short.", p = [ [-137,-2365,-168],[-282,-2398,-162],[-284,-2400,-98] ] },
		{ k = "jump", n = "Ticket booth", lv = "Easy", exact = true, how = "Crouch jump up onto Ticket from the stairs side for the high view of A. Another way: Crouch jump onto the crate next to Ticket, then crouch jump again onto the Ticket roof.", p = [ [-980,-2548,-168],[-969,-2523,-166],[-956,-2524,-104] ] },
		{ k = "jump", n = "A site trash", lv = "Easy", exact = true, how = "Crouch jump onto the trash bins on A to surprise people coming onto site.", p = [ [-974,-2554,-168],[-952,-2410,-166],[-946,-2413,-104] ] },
		{ k = "jump", n = "A site big box", lv = "Easy", exact = true, how = "Crouch jump onto the big box on A for an angle nobody checks. Another way: Crouch first, then within a fifth of a second jump while still holding crouch. It goes a little higher than a normal crouch jump.", p = [ [-585,-2321,-173],[-398,-2244,-169],[-350,-2155,-107] ] },
		{ k = "self", n = "Default box to Palace", lv = "Hard", how = "Crouch jump up the edges of the default box, keep moving and carry on up into Palace.", p = [ [-290,-2247],[-170,-2237],[-30,-2167] ] },
		{ k = "jump", n = "Tetris box", lv = "Easy", exact = true, how = "Crouch jump onto the box by Tetris to peek it and reach Palace quicker.", p = [ [105,-1469,-176],[-91,-1418,-114],[-91,-1419,-71] ] },
		{ k = "jump", n = "Van to Apartments", lv = "Medium", exact = true, how = "Run, jump onto the van with your knife out, then jump straight into the Apartments window. Another way: Stand facing the van rear bumper and jump on it, then run and strafe right while holding crouch.", p = [ [-2176,546,-162],[-2177,577,-152],[-2188,710,-127] ] },
		{ k = "self", n = "B site small boxes", lv = "Easy", exact = true, how = "Walk slowly at the outer edge of the small B boxes until you are lifted a little, then crouch jump on top.", p = [ [-2227,8,-168],[-2030,56,-130],[-2029,56,-88] ] },
		{ k = "jump", n = "Market shelf", lv = "Easy", exact = true, how = "Crouch jump onto the shelf in Market. Good for both sides.", p = [ [-1870,-644,-168],[-2072,-648,-166],[-2113,-648,-133] ] },
		{ k = "jump", n = "Jungle vent", lv = "Easy", exact = true, how = "Crouch jump up into the vent in Jungle to catch people leaving Kitchen or coming from Short.", p = [ [-1544,-1195,-252],[-1519,-990,-201],[-1363,-972,-167] ] },
		{ k = "team", n = "Bricks on B Short", lv = "Boost", how = "The bot crouches by the bricks on Short. Stand on him to see over Cat smokes and the bottom of Connector.", p = [ [-880,-27,-54],[-920,53,-54],[-920,53,-54] ] },
		{ k = "team", n = "Fast boost into B Apartments", lv = "Boost", how = "The bot crouches between the raised curb and the shadow in Apartments for an early look at the T push.", p = [ [-1470,683,-48],[-1580,653,-48],[-1580,653,-48] ] },
		{ k = "team", n = "Behind Missiles", lv = "Boost", how = "Head stack on the trash can behind Missiles. Sees behind Default, under Balcony and a bit of Firebox.", p = [ [-880,-2347,-168],[-970,-2287,-168],[-970,-2287,-168] ] },
		{ k = "team", n = "A Ramp AWP pick", lv = "Boost", how = "The bot crouches where the A Ramp AWP pick usually stands. Jump on his head to throw off the CT AWP.", p = [ [445,-1737,-120],[295,-1737,-120],[295,-1737,-120] ] },
		{ k = "team", n = "Tetris boost", lv = "Boost", how = "Stand on the bot by Tetris for a look over the usual angles onto Palace and Ramp.", p = [ [-230,-1637,-52],[-170,-1557,-52],[-170,-1557,-52] ] },
		{ k = "jump", n = "Triple stack top", lv = "Medium", how = "A perfectly timed crouch jump from the ground gets you on Triple. Easier from the Ticket roof.", p = [ [-570,-2147],[-620,-2087],[-670,-2027] ] },
		{ k = "jump", n = "Crates near Palace", lv = "Medium", how = "An awkward crouch jump onto the first platform, then climb the grey stack.", p = [ [-240,-2147],[-170,-2097],[-100,-2047] ] },
		{ k = "jump", n = "Rockets to Palace", lv = "Medium", how = "Use the steps to get onto the rockets, then jump across toward Palace.", p = [ [-240,-2377],[-160,-2297],[-30,-2177] ] },
		{ k = "self", n = "B box ledge by Apartments", lv = "Medium", how = "Hold walk (Shift) along the edge of the second highest box until you find a tiny ledge, then jump onto the crate stack.", p = [ [-1770,213],[-1870,333],[-1920,383] ] },
		{ k = "jump", n = "Kitchen cubby above the shelves", lv = "Easy", how = "Two crouch jumps up the shelving, then keep holding crouch at the top.", p = [ [-1620,633],[-1680,703],[-1710,748] ] },
		{ k = "jump", n = "Mid boxes to Pillar", lv = "Medium", exact = true, how = "Climb the mid boxes, build speed and jump off the edge closest to the pillar.", p = [ [370,-793,-163],[378,-739,-161],[417,-600,-166] ] },
	],
	de_dust2 = [
		{ k = "jump", n = "Xbox to Cat", lv = "Medium", how = "Crouch jump onto Xbox, then jump across onto Catwalk.", p = [ [-355,1303],[-276,1422],[-100,1391] ] },
		{ k = "jump", n = "Xbox corner from Mid doors", lv = "Medium", how = "From the Mid doors side, get close to the corner edge of Xbox, aim at the corner, then jump and crouch to catch the edge.", p = [ [-408,1655],[-329,1488],[-276,1422] ] },
		{ k = "jump", n = "Xbox from the ramp (no pallet)", lv = "Medium", how = "Walk a little way up the mid ramp so you are higher, then run at Xbox and crouch jump straight on top. No pallet needed.", p = [ [-320,1101],[-294,1321],[-267,1417] ] },
		{ k = "self", n = "Long doors box", lv = "Hard", how = "Hold W and crouch and keep tapping jump to climb onto the tall box inside Long doors.", p = [ [560,423],[622,533],[657,599] ] },
		{ k = "jump", n = "Short boost to A plat", lv = "Easy", how = "Use the boxes by Short to jump up onto the A platform.", p = [ [560,2218],[626,2306],[727,2350] ] },
		{ k = "jump", n = "Goose box", lv = "Easy", how = "Crouch jump on top of the small box at Short.", p = [ [727,2359],[780,2403],[815,2438] ] },
		{ k = "jump", n = "B window to box", lv = "Easy", how = "Jump from B window down onto the box on B for a new angle.", p = [ [-1323,2693],[-1376,2649],[-1438,2623] ] },
		{ k = "self", n = "A site corner self boost", lv = "Medium", how = "Walk into the corner, then crouch jump while holding A and W.", p = [ [1242,2293],[1189,2337],[1154,2368] ] },
		{ k = "jump", n = "CT spawn boxes", lv = "Easy", how = "Crouch jump onto the small box at CT spawn, then the big box next to it.", p = [ [120,2201],[50,2271],[-3,2333] ] },
		{ k = "jump", n = "B pillar slide jump", lv = "Medium", how = "Run and jump at the pillar on B so you slide off the side and are hard to hit.", p = [ [-1816,2227],[-1662,2293],[-1574,2337] ] },
		{ k = "team", n = "Cat corner boost", lv = "Boost", how = "The bot crouches at the wall corner by Cat stairs. Stand on him to watch Lower tunnels from an odd angle.", p = [ [208,1523,0],[155,1602,0],[155,1602,0] ] },
		{ k = "team", n = "B window boost", lv = "Boost", how = "The bot crouches on the right of Window on B. Stand on him instead of peeking Window after the plant.", p = [ [-1288,2491,119],[-1376,2579,119],[-1376,2579,119] ] },
		{ k = "team", n = "Elevator boost", lv = "Boost", how = "Climb onto the bot from the side, not from behind. Sees A from a new angle and can stop a plant.", p = [ [912,2249],[965,2324],[965,2324] ] },
		{ k = "jump", n = "Goose barrels to the crates", lv = "Easy", how = "Jump on the barrels near Goose, then onto the crates to peek Catwalk.", p = [ [1264,2658],[1396,2834],[1317,2781] ] },
		{ k = "jump", n = "CT spawn metal block ledge", lv = "Easy", how = "Crouch jump onto the ledge halfway up the closest metal block at CT spawn.", p = [ [173,2289],[102,2333],[67,2359] ] },
		{ k = "jump", n = "B first box corner ledge", lv = "Medium", how = "From B platform, crouch jump onto the lowest edge of the first box.", p = [ [-1816,2289],[-1741,2315],[-1693,2333] ] },
		{ k = "jump", n = "B car to the box ledge", lv = "Medium", how = "Jump onto the car at the tunnel exit, then onto the ledge on top of the bottom box.", p = [ [-1640,1717],[-1543,1805],[-1570,1919] ] },
	],
	de_inferno = [
		{ k = "jump", n = "Second Mid to Window", lv = "Medium", exact = true, how = "Run up the Second Mid steps, jump off the top step and crouch in the air to land on the ledge under the window. One small hop from there puts you in the window.", p = [ [878,266,148],[894,73,204.3],[909,-40,258] ] },
		{ k = "jump", n = "Truck to Balcony", lv = "Easy", exact = true, how = "Jump on the truck on A site, then up onto Balcony.", p = [ [2022,131,264],[2016,-70,238],[2035,-113,294] ] },
		{ k = "jump", n = "Balcony to Quad", lv = "Medium", how = "Build speed along Balcony and jump across, turning a little right to miss the wall.", p = [ [2102,-295],[1833,-148],[1480,-79] ] },
		{ k = "jump", n = "Balcony wall", lv = "Easy", exact = true, how = "Sit on the Balcony wall and drop down on people coming from Apartments or Mid.", p = [ [2012,-239,256],[2079,-269,258],[2108,-327,294] ] },
		{ k = "self", n = "Apartments painting", lv = "Easy", exact = true, how = "Crouch jump up the painting on the Apartments wall and sit on top.", p = [ [1315,305,129],[1188,151,218],[1208,12,258] ] },
		{ k = "jump", n = "Half wall barrel", lv = "Medium", exact = true, how = "Jump off the left edge of the barrel by Half wall and turn quickly to land on top.", p = [ [279,1799,125],[173,1628,116],[103,1554,164] ] },
		{ k = "jump", n = "Boxes by Apartments exit", lv = "Easy", exact = true, how = "Jump up on the boxes by the Apartments exit to hold it with only your head showing.", p = [ [2098,92,145],[1992,-78,242],[1987,-113,293] ] },
		{ k = "jump", n = "Fountain to New box", lv = "Medium", exact = true, how = "Strafe jump from the Fountain edge over to New box on B.", p = [ [20,2573,160],[142,2736,162],[269,2657,191] ] },
		{ k = "team", n = "New box top", lv = "Boost", how = "Classic CS:GO boost onto the top of New box on B.", p = [ [177,2586,160],[94,2655,160],[94,2655,160] ] },
		{ k = "team", n = "CT ledge on B", lv = "Boost", how = "Stand on the bot on the CT ledge to see over the CT smoke as Ts run onto B.", p = [ [730,2714,195],[657,2763,195],[657,2763,195] ] },
		{ k = "team", n = "Triple at back of B", lv = "Boost", how = "Two man boost at Triple, back of B. Almost a guaranteed kill.", p = [ [275,3135,162],[206,3184,162],[206,3184,162] ] },
		{ k = "team", n = "Banana lookout", lv = "Boost", how = "Stand on the bot behind the small corner wall in Banana to look over it.", p = [ [275,1675,116],[216,1655,116],[216,1655,116] ] },
		{ k = "team", n = "Boost by 1st", lv = "Boost", how = "The boost spot next to 1st on B, looking at Banana pushes.", p = [ [618,2371,291],[559,2400,291],[559,2400,291] ] },
		{ k = "jump", n = "Balcony roof jump", lv = "Hard", exact = true, how = "Run along Balcony, jump onto the small edge with a strafe, run to its end, jump, strafe a few times and crouch to land on the right pillar of the roof.", p = [ [2014,97,133],[2155,-47,131],[2180,-194,128] ] },
		{ k = "jump", n = "Coffin jump", lv = "Medium", how = "Run at full speed at the fountain, jump and strafe 90 degrees into the coffin while holding crouch.", p = [ [388,2635],[412,2812],[490,3008] ] },
		{ k = "jump", n = "A site box edge", lv = "Easy", exact = true, how = "A simple crouch jump onto the edge between the two boxes on A.", p = [ [2156,583,160],[2071,400,162],[2046,282,211] ] },
		{ k = "jump", n = "B barrel stack by Dark", lv = "Easy", how = "Climb the barrel stack near Dark. From here you reach nearly every high spot on B.", p = [ [69,3008],[20,3057],[-19,3096] ] },
		{ k = "jump", n = "Second Oranges to Quad box", lv = "Medium", exact = true, how = "From the stack by Second Oranges, jump across to the top of Quad box at the back of B.", p = [ [37,2622,160],[216,2530,162],[322,2638,191] ] },
		{ k = "jump", n = "Banana car jump", lv = "Easy", exact = true, how = "Jump onto the car at top Banana so people aim too low at you.", p = [ [291,1859,126],[349,1997,142],[368,2008,178] ] },
		{ k = "jump", n = "Roof by Quad", lv = "Hard", how = "Hard jumps from Balcony onto a small platform, then up onto the roof by Quad.", p = [ [1696,-207],[1568,-128],[1451,-50] ] },
	],
	de_nuke = [
		{ k = "jump", n = "Heaven drop to A", lv = "Easy", exact = true, how = "Drop from Heaven onto A without taking damage, landing on the boxes on the way down. Another way: Run off Heaven into A and jump so your head hits the small roof. You land sooner than a normal drop.", p = [ [1109,-342,-128],[969,-484,-126],[779,-650,-206] ] },
		{ k = "jump", n = "T roof to Silo", lv = "Hard", how = "Start at the very back of T roof, run with the knife out and crouch jump at the last second toward the silo pipe.", p = [ [-443,-928],[-219,-1397],[-23,-1593] ] },
		{ k = "jump", n = "Top of Hut silent drop", lv = "Easy", exact = true, how = "Get down from the top of Hut quietly by crouching down each box, letting go of crouch just before each landing.", p = [ [788,-643,-203],[619,-752,-205],[465,-893,-250] ] },
		{ k = "team", n = "Top of Heaven from Hut", lv = "Boost", how = "Two man boost from Hut up to Heaven.", p = [ [383,-1033,-408],[523,-928,-408],[523,-928,-408] ] },
		{ k = "team", n = "Ramp boxes", lv = "Boost", how = "Stand on the bot on the tall stacked boxes on Ramp to catch fast rushes and lurkers.", p = [ [747,17,-614],[712,171,-614],[712,171,-614] ] },
		{ k = "team", n = "Fake vent", lv = "Boost", how = "Behind Fake vent on A. Hold Hut walk when deep or Squeaky when shallow.", p = [ [467,-893,-390],[383,-809,-390],[383,-809,-390] ] },
		{ k = "team", n = "Trophy boost", lv = "Boost", how = "Jump up position looking at people coming from Trophy.", p = [ [187,-648,-414],[82,-578,-414],[82,-578,-414] ] },
		{ k = "team", n = "Outside red box", lv = "Boost", how = "Boost on the red box Outside for a headshot angle.", p = [ [747,-2328,-414],[663,-2258,-414],[663,-2258,-414] ] },
		{ k = "jump", n = "Silo by the ladder", lv = "Hard", how = "Climb the ladder fast at an angle, bunny hop onto the metal circle, then the red wheel, then crouch jump into the pipe to get onto Silo.", p = [ [-149,-1957],[-23,-1775],[47,-1663] ] },
		{ k = "jump", n = "Silo edge bug onto the roof", lv = "Hard", how = "Jump from Silo at the side ramp of the main roof. Just before you hit it, hold strafe and let go of W to slide into it with no fall damage.", p = [ [19,-1663],[-163,-1453],[-373,-1285] ] },
	],
	de_ancient = [
		{ k = "jump", n = "A boost by the sign", lv = "Medium", how = "From the stone ledge, jump right, strafe left and crouch at the end to reach the sign. From the sign jump and strafe left onto the boost.", p = [ [-1828,254],[-1728,324],[-1623,384] ] },
		{ k = "self", n = "Tree on A", lv = "Medium", exact = true, how = "Self boost onto the tree on A site. A strong spot on an eco.", p = [ [-1981,358,88],[-1944,410,79],[-1944,410,138] ] },
		{ k = "team", n = "B Ramp boxes", lv = "Boost", how = "Boost on the boxes at the bottom of B Ramp for early picks over the smoke.", p = [ [1197,-986,9],[1247,-886,9],[1247,-886,9] ] },
		{ k = "team", n = "Mid Xbox", lv = "Boost", how = "Boost on Xbox in mid when taking mid.", p = [ [-603,-886,34],[-493,-811,34],[-493,-811,34] ] },
		{ k = "team", n = "Cave boost", lv = "Boost", how = "An odd angle onto B from Cave.", p = [ [397,-136,153],[467,-36,153],[467,-36,153] ] },
	],
	de_anubis = [
		{ k = "team", n = "B site left of the obelisk", lv = "Boost", how = "Boost on the rock on the left of the B obelisk to see B Main and over its smoke.", p = [ [-1136,692,0],[-1073,614,0],[-1073,614,0] ] },
		{ k = "team", n = "B site right of the obelisk", lv = "Boost", how = "Same view as the left side, safer from Connector.", p = [ [-854,405,1],[-917,457,1],[-917,457,1] ] },
		{ k = "team", n = "B back platform", lv = "Boost", how = "Only a little of your head shows; the pillar keeps you safe from Connector.", p = [ [-604,676,38],[-656,728,38],[-656,728,38] ] },
		{ k = "team", n = "Left side of mid", lv = "Boost", how = "Stand on the bot on the box on the left of T mid to see over the CT smoke.", p = [ [169,248,-190],[101,326,-190],[101,326,-190] ] },
		{ k = "team", n = "Dark on B", lv = "Boost", how = "Boost over the cover in Dark. One and done, for ecos.", p = [ [-1282,326,-6],[-1230,405,-6],[-1230,405,-6] ] },
	],
	de_vertigo = [
		{ k = "jump", n = "Catwalk gap to B", lv = "Medium", exact = true, how = "Go right instead of through the door and jump the gap on Catwalk.", p = [ [-2542,306,11744],[-2600,498,11753],[-2584,320,11750] ] },
		{ k = "team", n = "Bottom B to Wood", lv = "Boost", how = "Boost onto the higher drywall stack, then crouch jump onto the ledge behind the wood at B stairs.", p = [ [-2240,-318,11628],[-2280,-238,11628],[-2320,-182,11628] ] },
		{ k = "team", n = "B railing boost", lv = "Boost", how = "The bot stands in the middle of the railing. From the raised pole, crouch jump onto his head. You can jump into site from here.", p = [ [-2268,2,11717],[-2348,50,11717],[-2348,50,11717] ] },
		{ k = "team", n = "Mid boxes", lv = "Boost", how = "Boost on the mid boxes. Best with a teammate playing off you.", p = [ [-1528,2,11874],[-1600,82,11874],[-1600,82,11874] ] },
		{ k = "team", n = "Drywall stack by Elevator", lv = "Boost", how = "Back of A by Elevator: sees over the usual A smokes onto Shelf and Sandbags.", p = [ [-608,-358,11488],[-680,-310,11488],[-680,-310,11488] ] },
		{ k = "team", n = "Sidehall bollard", lv = "Boost", how = "Boost on the traffic bollard to see the end of Yellow, Shelf and a bit of A Ramp.", p = [ [-1048,-1098,11778],[-1088,-1018,11778],[-1088,-1018,11778] ] },
		{ k = "team", n = "Mixer jump", lv = "Boost", how = "The bot crouches at the corner; jump from him to the painted ledge and get behind the mixer on A.", p = [ [-408,-678,11881],[-348,-630,11881],[-288,-590,11881] ] },
	],
	de_overpass = [
		{ k = "self", n = "Long flowerpot from the bench", lv = "Hard", exact = true, how = "Use the bench behind you to jump up onto the flowerpot wall on Long.", p = [ [-3541,-839,532],[-3582,-644,494],[-3536,-637,536] ] },
		{ k = "jump", n = "Benches to Party", lv = "Medium", exact = true, how = "Run at the park bench and jump onto it, then jump again up to Party. Lose speed and you get picked.", p = [ [-2719,-1239,435],[-2872,-1498,480],[-2872,-1502,534] ] },
		{ k = "jump", n = "Sandbags by Heaven", lv = "Easy", exact = true, how = "Jump onto the sandbags near Heaven and Pit. Watch for people dropping from Heaven.", p = [ [-1049,-623,96],[-856,-568,98],[-856,-568,152] ] },
		{ k = "team", n = "Short sandbags boost", lv = "Boost", how = "Boost on the sandbags toward B to see anyone taking Short.", p = [ [-1056,-465,98],[-983,-538,98],[-983,-538,98] ] },
		{ k = "team", n = "Bean can boost", lv = "Boost", how = "Sees Heaven, mid site, Barrels and around Monster.", p = [ [-1025,-299,98],[-962,-372,98],[-962,-372,98] ] },
		{ k = "team", n = "B CT retake boost", lv = "Boost", how = "Behind the CT wall on B: sees anyone crossing from Monster or Short.", p = [ [-1316,481,38],[-1243,419,38],[-1243,419,38] ] },
		{ k = "team", n = "Bank gap", lv = "Boost", how = "Head pokes out of the gap at Bank to watch Long peeks, away from the AWP angle.", p = [ [-2595,1261,480],[-2512,1303,480],[-2512,1303,480] ] },
		{ k = "team", n = "Water bridge", lv = "Boost", how = "Boost from Water to watch over B.", p = [ [-1451,-819,19],[-1373,-757,19],[-1373,-757,19] ] },
		{ k = "team", n = "Playground", lv = "Boost", how = "Watch the bathroom entrance from Playground.", p = [ [-2481,-2535,481],[-2543,-2457,481],[-2543,-2457,481] ] },
	],
	de_train = [
		{ k = "jump", n = "Catwalk to Oil train", lv = "Easy", how = "Jump from Catwalk onto the Oil train on B.", p = [ [155,-1725],[437,-1641],[578,-1537] ] },
		{ k = "jump", n = "Second train to B site", lv = "Medium", how = "Jump from the second train across to B site.", p = [ [155,-1274],[343,-1368],[531,-1462] ] },
		{ k = "self", n = "Connector self boost", lv = "Medium", how = "Self boost at Connector for an off angle on T main.", p = [ [836,-663],[766,-616],[728,-578] ] },
		{ k = "team", n = "Box in Ivy", lv = "Boost", how = "Boost on the box in Ivy to pick people peeking, even over a smoke.", p = [ [1339,888,-222],[1283,982,-222],[1283,982,-222] ] },
		{ k = "team", n = "Popdog", lv = "Boost", how = "Two man boost at Popdog looking onto A.", p = [ [-597,-428,16],[-653,-358,16],[-653,-358,16] ] },
		{ k = "team", n = "Bomb train", lv = "Boost", how = "Boost by the bomb train on B to catch people pushing. Risky.", p = [ [-33,-1368],[61,-1283],[61,-1283] ] },
	],
	de_cbble = [
		{ k = "team", n = "Plateau boost", lv = "Boost", how = "Easy crouch boost in the right corner under Plateau. Jump onto Plateau or stand on him to see Drop.", p = [ [570,-648,-103],[492,-558,-103],[492,-558,-103] ] },
		{ k = "team", n = "Statue boost", lv = "Boost", how = "Boost on the statue on B to hold Plateau.", p = [ [360,-1008,-88],[288,-918,-88],[288,-918,-88] ] },
		{ k = "team", n = "Dropper wood", lv = "Boost", how = "Boost on the wood leaning on the wall under Dropper to see over its edge.", p = [ [-168,-288,-32],[-240,-216,-32],[-240,-216,-32] ] },
	],
};

