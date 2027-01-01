/**
 * The overhead picture of each map, for the heat map, the grenades view and
 * the 2D replay (4 Oct 2026).
 *
 * The pictures are the game's own radar images (csgo/resource/overviews,
 * 1024 pixels square there, 768 here) and the numbers are from the text file
 * beside each one: the map position of the picture's top left corner, and how
 * many map units one pixel of the 1024 picture covers. A map with two floors
 * (Nuke, Vertigo) has a second picture for everything below `lowerBelow`.
 *
 * A map that is not listed has no picture; those views say so instead of
 * drawing on nothing.
 */

export interface RadarInfo {
  x: number;
  y: number;
  scale: number;
  /** Heights below this are on the lower floor's picture. */
  lowerBelow?: number;
}

const RADARS: Record<string, RadarInfo> = {
  cs_italy: { x: -2647, y: 2592, scale: 4.6 },
  cs_office: { x: -1838, y: 1858, scale: 4.1 },
  de_ancient: { x: -2953, y: 2164, scale: 5 },
  de_anubis: { x: -2796, y: 3328, scale: 5.22 },
  de_cache: { x: -2000, y: 3250, scale: 5.5 },
  de_cbble: { x: -3840, y: 3072, scale: 6 },
  de_dust2: { x: -2476, y: 3239, scale: 4.4 },
  de_inferno: { x: -2087, y: 3870, scale: 4.9 },
  de_lake: { x: 1200, y: -700, scale: 5.2 },
  de_mirage: { x: -3230, y: 1713, scale: 5 },
  de_nuke: { x: -3453, y: 2887, scale: 7, lowerBelow: -495 },
  de_overpass: { x: -4831, y: 1781, scale: 5.2 },
  de_shortdust: { x: -2318, y: 2337, scale: 3.6 },
  de_shortnuke: { x: -3453, y: 2887, scale: 7 },
  de_train: { x: -2477, y: 2392, scale: 4.7 },
  de_tuscan: { x: -5141, y: 1088, scale: 4.85 },
  de_vertigo: { x: -3168, y: 1762, scale: 4, lowerBelow: 11700 },
};

const PICTURES = import.meta.glob<string>('./images/radar/*.webp', {
  eager: true,
  query: '?url',
  import: 'default',
});

/** Workshop maps arrive as workshop/123/de_name; only the name matters. */
export function mapKey(map: string): string {
  return map.toLowerCase().replace(/^.*[\\/]/, '');
}

/**
 * The names players know the maps by, where the bare engine name is not it
 * (8 Oct 2026). The match list prints the host's own label ("Dust 2"); the
 * analysis only carries the engine name, which printed as "dust2" and "cbble".
 */
const MAP_TITLES: Record<string, string> = {
  dust2: 'Dust 2',
  cbble: 'Cobblestone',
  shortdust: 'Shortdust',
  shortnuke: 'Shortnuke',
};

/** de_dust2 -> "Dust 2", workshop/123/de_cache -> "Cache". */
export function mapTitle(map: string): string {
  const bare = mapKey(map).replace(/^(de|cs|ar|gd)_/, '');
  return MAP_TITLES[bare] ?? bare.replace(/_/g, ' ').replace(/\b[a-z]/g, (letter) => letter.toUpperCase());
}

/**
 * A place name from the game ("BombsiteA", "TopofMid", "TRamp", "CTSpawn")
 * in words: "Bombsite A", "Top of Mid", "T Ramp", "CT Spawn" (8 Oct 2026).
 * The game writes them run together; the heat map and the best and worst
 * spots printed them that way.
 */
export function placeName(raw: string): string {
  return raw
    .replace(/_/g, ' ')
    .replace(/(Top|Back|Front|Bottom|Side|End|Middle)of(?=[A-Z])/g, '$1 of ')
    .replace(/([a-z])([A-Z0-9])/g, '$1 $2')
    .replace(/([A-Z])([A-Z][a-z])/g, '$1 $2')
    .replace(/\s+/g, ' ')
    .trim();
}

export function radarInfo(map: string): RadarInfo | null {
  return RADARS[mapKey(map)] ?? null;
}

export function radarUrl(map: string, lower = false): string {
  return PICTURES[`./images/radar/${mapKey(map)}${lower ? '_lower' : ''}.webp`] ?? '';
}

/** The side of the square every view draws in; the radar's own pixel grid. */
export const RADAR_SIZE = 1024;

/** A map position as a point on the 1024 square. */
export function toRadar(info: RadarInfo, x: number, y: number): { x: number; y: number } {
  return { x: (x - info.x) / info.scale, y: (info.y - y) / info.scale };
}

/** Whether a height is on the lower floor of a two-floor map. */
export function isLower(info: RadarInfo, z: number): boolean {
  return info.lowerBelow !== undefined && z < info.lowerBelow;
}
