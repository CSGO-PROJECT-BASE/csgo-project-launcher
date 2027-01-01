// The loadout's slots, mirrored from the launcher (20 Oct 2026).
//
// THIS IS A MIRROR OF include/csgo_project/loadout_slots.hpp. The native
// table decides where an equip actually goes; this copy only lays the
// Loadout page out the same way -- which slot a skin fills, and which stock
// weapons a slot holds when nothing is equipped in it. Keep the two in step.
//
// Slot ids are CS:GO loadout positions: melee 0, secondary 2-6, smg 8-12,
// rifle 14-19, heavy 20-24, the Zeus 34 (equipment2), gloves 41. The project's CT rifle swap is here
// too: CT rifle1 (15) is the M4A1-S alone, and CT rifle5 (19) is shared by
// the M4A4 and the SCAR-20.

import type { MessageKey } from '../i18n/catalog';

export type LoadoutTeam = 'T' | 'CT';

export const SLOT_MELEE = 0;
export const SLOT_GLOVES = 41;
/** The Zeus: items_game's "equipment2", and the equipment positions start at 32. */
export const SLOT_TASER = 34;

interface WeaponRow {
  weapon: string;
  slot: number;
  t: boolean;
  ct: boolean;
}

const WEAPONS: readonly WeaponRow[] = [
  // secondaries
  { weapon: 'Glock-18', slot: 2, t: true, ct: false },
  { weapon: 'USP-S', slot: 2, t: false, ct: true },
  { weapon: 'P2000', slot: 2, t: false, ct: true },
  { weapon: 'Dual Berettas', slot: 3, t: true, ct: true },
  { weapon: 'P250', slot: 4, t: true, ct: true },
  { weapon: 'Tec-9', slot: 5, t: true, ct: false },
  { weapon: 'Five-SeveN', slot: 5, t: false, ct: true },
  { weapon: 'CZ75-Auto', slot: 5, t: true, ct: true },
  { weapon: 'Desert Eagle', slot: 6, t: true, ct: true },
  { weapon: 'R8 Revolver', slot: 6, t: true, ct: true },
  // smgs
  { weapon: 'MAC-10', slot: 8, t: true, ct: false },
  { weapon: 'MP9', slot: 8, t: false, ct: true },
  { weapon: 'MP7', slot: 9, t: true, ct: true },
  { weapon: 'MP5-SD', slot: 9, t: true, ct: true },
  { weapon: 'UMP-45', slot: 10, t: true, ct: true },
  { weapon: 'P90', slot: 11, t: true, ct: true },
  { weapon: 'PP-Bizon', slot: 12, t: true, ct: true },
  // rifles
  { weapon: 'Galil AR', slot: 14, t: true, ct: false },
  { weapon: 'FAMAS', slot: 14, t: false, ct: true },
  { weapon: 'AK-47', slot: 15, t: true, ct: false },
  { weapon: 'M4A1-S', slot: 15, t: false, ct: true },
  { weapon: 'SSG 08', slot: 16, t: true, ct: true },
  { weapon: 'SG 553', slot: 17, t: true, ct: false },
  { weapon: 'AUG', slot: 17, t: false, ct: true },
  { weapon: 'AWP', slot: 18, t: true, ct: true },
  { weapon: 'G3SG1', slot: 19, t: true, ct: false },
  { weapon: 'M4A4', slot: 19, t: false, ct: true },
  { weapon: 'SCAR-20', slot: 19, t: false, ct: true },
  // heavy
  { weapon: 'Nova', slot: 20, t: true, ct: true },
  { weapon: 'XM1014', slot: 21, t: true, ct: true },
  { weapon: 'Sawed-Off', slot: 22, t: true, ct: false },
  { weapon: 'MAG-7', slot: 22, t: false, ct: true },
  { weapon: 'M249', slot: 23, t: true, ct: true },
  { weapon: 'Negev', slot: 24, t: true, ct: true },
  // equipment
  { weapon: 'Zeus x27', slot: SLOT_TASER, t: true, ct: true },
];

/** The page's rows, in the game's order. */
export const LOADOUT_GROUPS: readonly { key: MessageKey; slots: readonly number[] }[] = [
  { key: 'lo.group.melee', slots: [SLOT_MELEE, SLOT_GLOVES, SLOT_TASER] },
  { key: 'lo.group.pistols', slots: [2, 3, 4, 5, 6] },
  { key: 'lo.group.smgs', slots: [8, 9, 10, 11, 12] },
  { key: 'lo.group.rifles', slots: [14, 15, 16, 17, 18, 19] },
  { key: 'lo.group.heavy', slots: [20, 21, 22, 23, 24] },
];

/** The weapon an item name is a skin of: "StatTrak™ AK-47 | Redline" -> "AK-47". */
export function weaponOf(name: string): string {
  const plain = name.replace(/^★\s*/, '').replace(/^(StatTrak™|Souvenir)\s+/, '');
  const bar = plain.indexOf(' | ');
  return bar >= 0 ? plain.slice(0, bar) : plain;
}

function isGlove(name: string): boolean {
  const plain = name.replace(/^★\s*/, '');
  return plain.includes('Gloves') || plain.startsWith('Hand Wraps');
}

/**
 * The slot an inventory item fills, or null for anything the launcher does
 * not equip (stickers, cases, agents, music kits). Same rules as the native
 * loadout_slot_for_item: gloves by name, every other Extraordinary ("Gold")
 * skin is a knife, the rest by the weapon before " | ".
 */
export function slotForItem(item: { name: string; rarity: string; itemType?: string }): number | null {
  if (item.itemType && item.itemType !== 'Skin') return null;
  if (isGlove(item.name)) return SLOT_GLOVES;
  if (item.rarity === 'Gold' || item.rarity === 'Extraordinary') return SLOT_MELEE;
  const weapon = weaponOf(item.name);
  const row = WEAPONS.find((candidate) => candidate.weapon === weapon);
  return row ? row.slot : null;
}

/** The stock weapons a slot holds for a team, for an empty slot's label. */
export function stockWeapons(slot: number, team: LoadoutTeam): string[] {
  return WEAPONS.filter((row) => row.slot === slot && (team === 'T' ? row.t : row.ct)).map((row) => row.weapon);
}
