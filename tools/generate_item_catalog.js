#!/usr/bin/env node
/**
 * Generates src/item_catalog.hpp from items_game.txt and csgo_english.txt.
 * Run from the repo root:
 *   node tools/generate_item_catalog.js --sticker-grades [items_game.txt]
 *       gives every sticker already in the file the grade the game gives it,
 *       and changes nothing else. This is the one to use.
 *   node tools/generate_item_catalog.js --replace
 *       makes the whole file again. It LOSES the lists added to the file since
 *       (EXTRA_ITEM_CATALOG and MISSING_SKINS_CATALOG), so it has to be asked
 *       for by name.
 */

'use strict';

const fs = require('fs');
const path = require('path');
const https = require('https');

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
const ITEMS_GAME  = 'C:\\CSGO Project\\csgo\\scripts\\items\\items_game.txt';
const CSGO_ENGLISH = 'C:\\CSGO Project\\csgo\\resource\\csgo_english.txt';
const OUT_FILE    = path.join(__dirname, '..', 'src', 'item_catalog.hpp');

// ---------------------------------------------------------------------------
// Weapon internal name → display name
// ---------------------------------------------------------------------------
const WEAPON_NAMES = {
    weapon_ak47:               'AK-47',
    weapon_aug:                'AUG',
    weapon_awp:                'AWP',
    weapon_bizon:              'PP-Bizon',
    weapon_cz75a:              'CZ75-Auto',
    weapon_deagle:             'Desert Eagle',
    weapon_elite:              'Dual Berettas',
    weapon_famas:              'FAMAS',
    weapon_fiveseven:          'Five-SeveN',
    weapon_g3sg1:              'G3SG1',
    weapon_galilar:            'Galil AR',
    weapon_glock:              'Glock-18',
    weapon_hkp2000:            'P2000',
    weapon_m249:               'M249',
    weapon_m4a1:               'M4A4',
    weapon_m4a1_silencer:      'M4A1-S',
    weapon_mac10:              'MAC-10',
    weapon_mag7:               'MAG-7',
    weapon_mp5sd:              'MP5-SD',
    weapon_mp7:                'MP7',
    weapon_mp9:                'MP9',
    weapon_negev:              'Negev',
    weapon_nova:               'Nova',
    weapon_p250:               'P250',
    weapon_p90:                'P90',
    weapon_revolver:           'R8 Revolver',
    weapon_sawedoff:           'Sawed-Off',
    weapon_scar20:             'SCAR-20',
    weapon_sg556:              'SG 553',
    weapon_ssg08:              'SSG 08',
    weapon_tec9:               'Tec-9',
    weapon_ump45:              'UMP-45',
    weapon_usp_silencer:       'USP-S',
    weapon_xm1014:             'XM1014',
    weapon_knife:              'Knife',
    weapon_knife_butterfly:    'Butterfly Knife',
    weapon_knife_karambit:     'Karambit',
    weapon_knife_m9_bayonet:   'M9 Bayonet',
    weapon_knife_bayonet:      'Bayonet',
    weapon_knife_flip:         'Flip Knife',
    weapon_knife_gut:          'Gut Knife',
    weapon_knife_tactical:     'Huntsman Knife',
    weapon_knife_falchion:     'Falchion Knife',
    weapon_knife_bowie:        'Bowie Knife',
    weapon_knife_push:         'Shadow Daggers',
    weapon_knife_survival_bowie: 'Bowie Knife',
    weapon_knife_ursus:        'Ursus Knife',
    weapon_knife_gypsy_jackknife: 'Navaja Knife',
    weapon_knife_stiletto:     'Stiletto Knife',
    weapon_knife_widowmaker:   'Talon Knife',
    weapon_knife_skeleton:     'Skeleton Knife',
    weapon_knife_cord:         'Paracord Knife',
    weapon_knife_canis:        'Survival Knife',
    weapon_knife_outdoor:      'Nomad Knife',
    weapon_knife_css:          'Classic Knife',
    // Gloves (defIndex 4725, 5027-5035)
    sporty_gloves:             'Sport Gloves',
    slick_gloves:              'Driver Gloves',
    leather_handwraps:         'Hand Wraps',
    motorcycle_gloves:         'Moto Gloves',
    specialist_gloves:         'Specialist Gloves',
    studded_bloodhound_gloves: 'Bloodhound Gloves',
    studded_hydra_gloves:      'Hydra Gloves',
    studded_brokenfang_gloves: 'Broken Fang Gloves',
};

// Rarity string from items_game.txt → RarityTier enum index
const RARITY_MAP = {
    default:      0, // Consumer
    common:       0, // Consumer
    uncommon:     1, // Industrial
    rare:         2, // MilSpec
    mythical:     3, // Restricted
    legendary:    4, // Classified
    ancient:      5, // Covert
    immortal:     5, // Covert
    contraband:   7, // Contraband (e.g. M4A4 | Howl) -- above Covert, below gold
    rare_special: 6, // Extraordinary (knives/gloves)
};

// Weapon internal names that are always Extraordinary (gold) regardless of paint_kits_rarity
const EXTRAORDINARY_WEAPONS = new Set([
    'weapon_knife', 'weapon_knife_butterfly', 'weapon_knife_karambit',
    'weapon_knife_m9_bayonet', 'weapon_knife_bayonet', 'weapon_knife_flip',
    'weapon_knife_gut', 'weapon_knife_tactical', 'weapon_knife_falchion',
    'weapon_knife_bowie', 'weapon_knife_push', 'weapon_knife_survival_bowie',
    'weapon_knife_ursus', 'weapon_knife_gypsy_jackknife', 'weapon_knife_stiletto',
    'weapon_knife_widowmaker', 'weapon_knife_skeleton', 'weapon_knife_cord',
    'weapon_knife_canis', 'weapon_knife_outdoor', 'weapon_knife_css',
    'sporty_gloves', 'slick_gloves', 'leather_handwraps',
    'motorcycle_gloves', 'specialist_gloves',
    'studded_bloodhound_gloves', 'studded_hydra_gloves', 'studded_brokenfang_gloves',
]);

// ---------------------------------------------------------------------------
// Parse csgo_english.txt (UTF-16 LE with BOM)
// ---------------------------------------------------------------------------
function parseEnglishLocalization(filePath) {
    const raw = fs.readFileSync(filePath);
    // Strip UTF-16 LE BOM (FF FE) and decode
    const text = raw.toString('utf16le').replace(/^\uFEFF/, '');

    const paintKitTags = {};   // 'hy_blueprint_white' → 'Blueprint'
    const collectionNames = {}; // 'set_nuke_2' → 'The Nuke Collection'

    const lineRe = /^\s*"([^"]+)"\s+"([^"]*)"/;

    for (const line of text.split('\n')) {
        const m = line.match(lineRe);
        if (!m) continue;
        const key = m[1];
        const val = m[2];

        // PaintKit display tag: "PaintKit_foo_Tag" → key = 'foo'
        const pkMatch = key.match(/^PaintKit_(.+)_Tag$/);
        if (pkMatch && val && val !== '-') {
            paintKitTags[pkMatch[1].toLowerCase()] = val;
        }

        // Collection: "CSGO_set_xxx" (not _desc)
        const colMatch = key.match(/^CSGO_(set_.+)$/);
        if (colMatch && !key.endsWith('_desc') && val) {
            collectionNames[colMatch[1].toLowerCase()] = val;
        }
    }

    return { paintKitTags, collectionNames };
}

// ---------------------------------------------------------------------------
// Minimal Valve KeyValues tokeniser
// ---------------------------------------------------------------------------
function* tokenise(text) {
    let i = 0;
    const n = text.length;
    while (i < n) {
        const ch = text[i];
        // Skip whitespace
        if (ch === ' ' || ch === '\t' || ch === '\r' || ch === '\n') { i++; continue; }
        // Single-line comment
        if (ch === '/' && text[i + 1] === '/') {
            while (i < n && text[i] !== '\n') i++;
            continue;
        }
        if (ch === '{') { yield { type: 'open' };  i++; continue; }
        if (ch === '}') { yield { type: 'close' }; i++; continue; }
        if (ch === '"') {
            let s = '';
            i++; // skip opening quote
            while (i < n && text[i] !== '"') {
                if (text[i] === '\\' && i + 1 < n) { i++; s += text[i]; }
                else s += text[i];
                i++;
            }
            i++; // skip closing quote
            yield { type: 'string', value: s };
            continue;
        }
        // Unquoted token (shouldn't appear much in this file but handle it)
        let s = '';
        while (i < n && text[i] !== ' ' && text[i] !== '\t' &&
               text[i] !== '\r' && text[i] !== '\n' &&
               text[i] !== '{' && text[i] !== '}') {
            s += text[i++];
        }
        if (s) yield { type: 'string', value: s };
    }
}

/**
 * Parse a KeyValues block into a nested JS object.
 * Each value is either a string or an array of child objects (if a block follows).
 * We keep duplicate keys as arrays.
 */
function parseKV(tokens) {
    const obj = {};
    while (true) {
        const t = tokens.next();
        if (t.done) break;
        const tok = t.value;
        if (tok.type === 'close') break;
        if (tok.type !== 'string') continue; // unexpected

        const key = tok.value.toLowerCase();
        const next = tokens.next();
        if (next.done) break;
        const nextTok = next.value;

        let val;
        if (nextTok.type === 'open') {
            val = parseKV(tokens);
        } else if (nextTok.type === 'string') {
            val = nextTok.value;
        } else {
            val = '';
        }

        if (obj[key] === undefined) {
            obj[key] = val;
        } else if (Array.isArray(obj[key])) {
            obj[key].push(val);
        } else {
            obj[key] = [obj[key], val];
        }
    }
    return obj;
}

// ---------------------------------------------------------------------------
// Parse items_game.txt
// ---------------------------------------------------------------------------
function parseItemsGame(filePath) {
    const text = fs.readFileSync(filePath, 'utf8');
    const tokens = tokenise(text);
    const root = parseKV(tokens);
    return root['items_game'] || root;
}

// ---------------------------------------------------------------------------
// Sticker kit number -> grade, from the game's own sticker_kits.
// 19 Dec 2026: the online list's stickers were all written down as Consumer,
// which left 3,852 of the newer ones on the lowest grade.
// ---------------------------------------------------------------------------
function parseStickerGrades(text) {
    const grades = new Map();
    for (const block of text.matchAll(/\r?\n\t"sticker_kits"\s*\{([\s\S]*?)\r?\n\t\}/g)) {
        for (const kit of block[1].matchAll(/\n\t\t"(\d+)"\s*\{([\s\S]*?)\n\t\t\}/g)) {
            const rarity = kit[2].match(/\n\t\t\t"item_rarity"\s+"([^"]+)"/);
            if (rarity && RARITY_MAP[rarity[1]] !== undefined) grades.set(parseInt(kit[1], 10), RARITY_MAP[rarity[1]]);
        }
    }
    return grades;
}

const RARITY_NAMES = ['Consumer', 'Industrial', 'MilSpec', 'Restricted', 'Classified', 'Covert', 'Extraordinary'];

/** Puts the game's grade on the stickers in the file as it is. */
function regradeStickers(itemsGame) {
    const grades = parseStickerGrades(fs.readFileSync(itemsGame, 'utf8'));
    if (grades.size < 10000) throw new Error(`Only ${grades.size} sticker grades found in ${itemsGame}; nothing written.`);
    let changed = 0;
    const unknown = [];
    const before = fs.readFileSync(OUT_FILE, 'utf8');
    const after = before.replace(/^(\s*\{ "(?:[^"\\]|\\.)*", RarityTier::)(\w+)(, "Stickers", (\d+), 0\b)/gm,
        (row, start, grade, rest, kit) => {
            const right = grades.get(parseInt(kit, 10));
            if (right === undefined) { unknown.push(kit); return row; }
            if (RARITY_NAMES[right] === grade) return row;
            ++changed;
            return start + RARITY_NAMES[right] + rest;
        });
    if (after !== before) fs.writeFileSync(OUT_FILE, after, 'utf8');
    console.log(`${changed} sticker grades corrected. ${unknown.length} have no grade in the game's file and were left alone.`);
}

// ---------------------------------------------------------------------------
// Parse item [paintkit]weapon entries
// ---------------------------------------------------------------------------
function parseItemEntry(entry) {
    const m = entry.match(/^\[(.+)\](.+)$/);
    if (!m) return null;
    return { paintKit: m[1].toLowerCase(), weapon: m[2].toLowerCase() };
}

// ---------------------------------------------------------------------------
// Parse paint_kits block directly from raw text (CRLF line endings, tab-indented)
// Returns { idToName: Map<int,string>, nameToId: Map<string,int>, nameToDescTag: Map<string,string> }
// nameToDescTag maps paint kit internal name → the description_tag key (without # and _Tag suffix)
// so paint kits that share a display name (like all Doppler phases) can be looked up.
// ---------------------------------------------------------------------------
function parsePaintKitsRaw(text) {
    const idToName = new Map();
    const nameToId = new Map();
    const nameToDescTag = new Map(); // e.g. "am_doppler_phase1" → "am_marbleized"
    const pkStart = text.indexOf('"paint_kits"\r\n\t{');
    const pkEnd   = text.indexOf('\r\n\t"paint_kits_rarity"');
    if (pkStart < 0) { console.warn('paint_kits section not found'); return { idToName, nameToId, nameToDescTag }; }
    const pkText = text.substring(pkStart, pkEnd > pkStart ? pkEnd : pkStart + 600000);
    const lines = pkText.split('\r\n');
    let currentId = null;
    let currentName = null;
    for (const line of lines) {
        const idM = line.match(/^\t\t"(\d+)"$/);
        if (idM) { currentId = parseInt(idM[1], 10); currentName = null; continue; }
        if (currentId !== null) {
            const nm = line.match(/^\t\t\t"name"\t\t"([^"]+)"/);
            if (nm) {
                currentName = nm[1].toLowerCase();
                idToName.set(currentId, currentName);
                nameToId.set(currentName, currentId);
                continue;
            }
            // Parse description_tag: "#PaintKit_am_marbleized_Tag" → "am_marbleized"
            const dtM = line.match(/^\t\t\t"description_tag"\t\t"#PaintKit_(.+)_Tag"/);
            if (dtM && currentName) {
                const tagKey = dtM[1].toLowerCase();
                if (tagKey !== currentName) {
                    nameToDescTag.set(currentName, tagKey);
                }
                continue;
            }
            if (line.trim() === '}') {
                currentId = null;
                currentName = null;
            }
        }
    }
    return { idToName, nameToId, nameToDescTag };
}

// ---------------------------------------------------------------------------
// Parse items block directly from raw text
// Returns Map<string, int>  (weapon internal name → def_index)
// ---------------------------------------------------------------------------
function parseWeaponDefIndexesRaw(text) {
    const nameToDefIdx = new Map();
    const itemsStart = text.indexOf('"items"\r\n\t{');
    const itemsEnd   = text.indexOf('\r\n\t"attributes"');
    if (itemsStart < 0) { console.warn('items section not found'); return nameToDefIdx; }
    const itemsText = text.substring(itemsStart, itemsEnd > itemsStart ? itemsEnd : itemsStart + 2000000);
    const lines = itemsText.split('\r\n');
    let currentDefIdx = null;
    for (const line of lines) {
        const idxM = line.match(/^\t\t"(\d+)"$/);
        if (idxM) { currentDefIdx = parseInt(idxM[1], 10); continue; }
        if (currentDefIdx !== null) {
            const nm = line.match(/^\t\t\t"name"\t\t"([^"]+)"/);
            if (nm) {
                nameToDefIdx.set(nm[1].toLowerCase(), currentDefIdx);
                // Don't reset — there can be multiple fields
            }
        }
    }
    return nameToDefIdx;
}

// ---------------------------------------------------------------------------
// Parse knife/glove skin pairs from icon_path entries in items_game.txt.
// Icons use the pattern:  econ/default_generated/<weaponName>_<paintKitName>_(light|heavy|medium)
// We match weapon names using WEAPON_NAMES keys sorted longest-first.
// Returns an array of { weapon: string, paintKit: string } objects.
// ---------------------------------------------------------------------------
function parseKnifeGloveIconPairs(text) {
    // Build sorted list of extraordinary weapon internal names (longest first for greedy matching)
    const extraordinaryWeapons = Object.keys(WEAPON_NAMES).filter(k =>
        EXTRAORDINARY_WEAPONS.has(k)
    ).sort((a, b) => b.length - a.length);

    const pairs = [];
    const seen = new Set();

    const re = /econ\/default_generated\/([^"]+?)_(light|heavy|medium)"/g;
    let m;
    while ((m = re.exec(text)) !== null) {
        const iconBase = m[1]; // e.g. "weapon_knife_karambit_am_doppler_phase1"
        for (const wep of extraordinaryWeapons) {
            if (iconBase.startsWith(wep + '_')) {
                const paintKit = iconBase.slice(wep.length + 1);
                const key = `${wep}|${paintKit}`;
                if (!seen.has(key)) {
                    seen.add(key);
                    pairs.push({ weapon: wep, paintKit: paintKit.toLowerCase() });
                }
                break;
            }
        }
    }
    return pairs;
}

// ---------------------------------------------------------------------------
// Parse client_loot_lists to build the authoritative paintKit+weapon → rarity map.
// List names ending in _common/_uncommon/_rare/_mythical/_legendary/_ancient/_rare_special
// encode the rarity of the items they contain.
// Returns Map<"paintKit|weapon", rarityIndex>
// ---------------------------------------------------------------------------
function parseClientLootListRarities(text) {
    const SUFFIX_MAP = {
        'common':       0,
        'uncommon':     1,
        'rare':         2,
        'mythical':     3,
        'legendary':    4,
        'ancient':      5,
        'contraband':   7,
        'rare_special': 6,
    };

    const result = new Map();

    // Find all client_loot_lists blocks
    let pos = 0;
    while (true) {
        const idx = text.indexOf('"client_loot_lists"', pos);
        if (idx < 0) break;

        const blockStart = text.indexOf('{', idx);
        let depth = 0, p = blockStart;
        while (p < text.length) {
            if (text[p] === '{') depth++;
            else if (text[p] === '}') { depth--; if (depth === 0) break; }
            p++;
        }
        const block = text.slice(blockStart, p + 1);

        // Find each named sub-block inside client_loot_lists
        // Pattern: "some_name_<rarity>" { [paintkit]weapon ... }
        const subBlockRe = /"([^"]+)"\s*\{([^}]*)\}/g;
        let subM;
        while ((subM = subBlockRe.exec(block)) !== null) {
            const listName = subM[1].toLowerCase();
            const listContent = subM[2];

            // Determine rarity from the suffix of the list name
            let rarityIdx = -1;
            for (const [suffix, idx2] of Object.entries(SUFFIX_MAP)) {
                if (listName.endsWith('_' + suffix)) {
                    rarityIdx = idx2;
                    break;
                }
            }
            if (rarityIdx < 0) continue;

            // Extract [paintKit]weapon entries from the block content
            const itemRe = /"\[([^\]]+)\]([^"]+)"\s*"[^"]*"/g;
            let itemM;
            while ((itemM = itemRe.exec(listContent)) !== null) {
                const paintKit = itemM[1].toLowerCase();
                const weapon   = itemM[2].toLowerCase();
                const key = `${paintKit}|${weapon}`;
                // Don't overwrite an existing entry (first block wins)
                if (!result.has(key)) {
                    result.set(key, rarityIdx);
                }
            }
        }

        pos = idx + 1;
    }

    return result;
}
async function main() {
    const regrade = process.argv.indexOf('--sticker-grades');
    if (regrade >= 0) return regradeStickers(process.argv[regrade + 1] || ITEMS_GAME);
    if (!process.argv.includes('--replace')) {
        console.error('Say --sticker-grades or --replace. See the top of this file.');
        process.exit(1);
    }

    console.log('Reading English localization...');
    const { paintKitTags, collectionNames } = parseEnglishLocalization(CSGO_ENGLISH);
    console.log(`  Paint kit tags: ${Object.keys(paintKitTags).length}`);
    console.log(`  Collection names: ${Object.keys(collectionNames).length}`);

    console.log('Parsing items_game.txt...');
    const rawText = fs.readFileSync(ITEMS_GAME, 'utf8');
    const ig = parseItemsGame(ITEMS_GAME);

    // The file has multiple "paint_kits_rarity" and "item_sets" blocks at the
    // top level (one group per collection). The parser stores repeated keys as
    // arrays, so we need to handle both cases (single object or array).
    function toArray(val) {
        if (!val) return [];
        return Array.isArray(val) ? val : [val];
    }

    // Build paint kit ID maps from raw text (the KV parser doesn't preserve
    // the numeric IDs since it uses them as object keys and re-parses).
    const { idToName: pkIdToName, nameToId: pkNameToId, nameToDescTag: pkNameToDescTag } = parsePaintKitsRaw(rawText);
    console.log(`  Paint kit ID entries: ${pkIdToName.size}`);
    console.log(`  Paint kit desc_tag redirects: ${pkNameToDescTag.size}`);

    // Build weapon def_index map from raw text
    const weaponNameToDefIdx = parseWeaponDefIndexesRaw(rawText);
    console.log(`  Weapon def_index entries: ${weaponNameToDefIdx.size}`);

    // Helper: look up a paint kit's display name, falling back to its description_tag redirect.
    // e.g. 'am_doppler_phase1' → look up 'am_doppler_phase1' first, then try 'am_marbleized'
    function getPaintKitDisplay(pkName) {
        const direct = paintKitTags[pkName];
        if (direct) return direct;
        const redirect = pkNameToDescTag.get(pkName);
        if (redirect) return paintKitTags[redirect] || null;
        return null;
    }

    // Build authoritative rarity map from client_loot_lists (primary source).
    // These encode the actual in-game rarity tier for each paintKit+weapon combination.
    const lootListRarities = parseClientLootListRarities(rawText);
    console.log(`  Client loot list rarity entries: ${lootListRarities.size}`);

    // Build paint_kits_rarity map as fallback: paintkit_name → rarity index
    const pkRarity = {};
    for (const block of toArray(ig['paint_kits_rarity'])) {
        if (typeof block !== 'object') continue;
        for (const [kit, rar] of Object.entries(block)) {
            const rarStr = Array.isArray(rar) ? rar[rar.length - 1] : rar;
            if (typeof rarStr !== 'string') continue;
            const rarIdx = RARITY_MAP[rarStr.toLowerCase()];
            pkRarity[kit.toLowerCase()] = rarIdx !== undefined ? rarIdx : 0;
        }
    }
    console.log(`  Paint kit rarities: ${Object.keys(pkRarity).length}`);

    // Collect items from all item_sets blocks
    const itemSetsBlocks = toArray(ig['item_sets']);
    if (itemSetsBlocks.length === 0) {
        console.error('No item_sets found in items_game.txt');
        process.exit(1);
    }

    const catalogEntries = []; // { name, rarity, collection, defIndex, paintKitId }
    const seenNames = new Set(); // deduplicate by display name

    for (const setsBlock of itemSetsBlocks) {
        if (typeof setsBlock !== 'object') continue;

        for (const [setKey, setVal] of Object.entries(setsBlock)) {
            if (typeof setVal !== 'object') continue;

            // Collection display name
            const colNameKey = setKey.toLowerCase();
            const colDisplay = collectionNames[colNameKey] || setKey;

            // Items block
            const itemsBlock = setVal['items'];
            if (!itemsBlock || typeof itemsBlock !== 'object') continue;

            for (const itemKey of Object.keys(itemsBlock)) {
                const parsed = parseItemEntry(itemKey);
                if (!parsed) continue;

                const weaponDisplay = WEAPON_NAMES[parsed.weapon];
                if (!weaponDisplay) continue; // skip unknown weapon types

                const skinDisplay = getPaintKitDisplay(parsed.paintKit);
                if (!skinDisplay) continue; // skip items with no localized skin name

                const rarity = EXTRAORDINARY_WEAPONS.has(parsed.weapon)
                    ? 6  // Extraordinary (gold) for all knives and gloves
                    // Primary: check client_loot_lists for authoritative per-item rarity
                    : (lootListRarities.has(`${parsed.paintKit}|${parsed.weapon}`)
                        ? lootListRarities.get(`${parsed.paintKit}|${parsed.weapon}`)
                        // Fallback: use paint_kits_rarity global lookup
                        : (pkRarity[parsed.paintKit] !== undefined ? pkRarity[parsed.paintKit] : 0));
                const itemName = `${weaponDisplay} | ${skinDisplay}`;

                // Look up def_index and paint_kit_id
                const defIndex   = weaponNameToDefIdx.get(parsed.weapon) || 0;
                const paintKitId = pkNameToId.get(parsed.paintKit) || 0;

                if (defIndex === 0 || paintKitId === 0) continue; // skip unmappable items

                // Deduplicate — same display name can appear in multiple collections
                const dedupeKey = itemName;
                if (seenNames.has(dedupeKey)) continue;
                seenNames.add(dedupeKey);

                catalogEntries.push({ name: itemName, rarity, collection: colDisplay, defIndex, paintKitId });
            }
        }
    }

    console.log(`  Items from item_sets: ${catalogEntries.length}`);

    // -------------------------------------------------------------------------
    // Parse knife/glove skins from icon_path entries (these don't appear in item_sets)
    // -------------------------------------------------------------------------
    const knifeGlovePairs = parseKnifeGloveIconPairs(rawText);
    console.log(`  Knife/glove icon pairs found: ${knifeGlovePairs.length}`);

    for (const { weapon, paintKit } of knifeGlovePairs) {
        const weaponDisplay = WEAPON_NAMES[weapon];
        if (!weaponDisplay) continue;
        // Try to get localized display name for the paint kit; if missing,
        // derive a readable fallback from the internal paint kit name.
        let skinDisplay = getPaintKitDisplay(paintKit);
        if (!skinDisplay) {
            // Strip trailing size tokens (light/medium/heavy) if present
            let pk = paintKit;
            pk = pk.replace(/_(light|medium|heavy)$/i, '');
            // Replace underscores with spaces and title-case words
            skinDisplay = pk.split('_').filter(Boolean).map(w => w.charAt(0).toUpperCase() + w.slice(1)).join(' ');
        }

        const itemName = `${weaponDisplay} | ${skinDisplay}`;
        if (seenNames.has(itemName)) continue;

        const defIndex   = weaponNameToDefIdx.get(weapon) || 0;
        const paintKitId = pkNameToId.get(paintKit) || 0;
        if (defIndex === 0 || paintKitId === 0) continue;

        seenNames.add(itemName);
        catalogEntries.push({
            name:       itemName,
            rarity:     6, // Extraordinary (gold) — all knives/gloves
            collection: 'Knives & Gloves',
            defIndex,
            paintKitId,
        });
    }

    console.log(`  Total items (including knives/gloves): ${catalogEntries.length}`);

    // -------------------------------------------------------------------------
    // Fetch ByMykel JSON API for crates (cases) and stickers and append them.
    // -------------------------------------------------------------------------
    async function fetchJson(url) {
        return new Promise((resolve, reject) => {
            https.get(url, (res) => {
                let body = '';
                res.on('data', (chunk) => body += chunk);
                res.on('end', () => {
                    try { resolve(JSON.parse(body)); }
                    catch (e) { reject(e); }
                });
            }).on('error', reject);
        });
    }

    try {
        console.log('Fetching ByMykel API (crates + stickers)...');
        const base = 'https://raw.githubusercontent.com/ByMykel/CSGO-API/main/public/api/en';
        const [crates, stickers] = await Promise.all([
            fetchJson(`${base}/crates.json`).catch(() => []),
            fetchJson(`${base}/stickers.json`).catch(() => []),
        ]);

        if (Array.isArray(crates)) {
            for (const c of crates) {
                const defIndex = c.def_index || c.defIndex || 0;
                const name = c.name || c.market_hash_name || c.title || null;
                if (!name || !defIndex || seenNames.has(name)) continue;
                seenNames.add(name);
                catalogEntries.push({ name: name, rarity: 0, collection: 'Cases', defIndex: defIndex, paintKitId: 0 });
            }
            console.log(`  Appended crates: ${crates.length}`);
        }
        if (Array.isArray(stickers)) {
            const grades = parseStickerGrades(rawText);
            for (const s of stickers) {
                const defIndex = s.def_index || s.defIndex || 0;
                const name = s.name || s.market_hash_name || s.title || null;
                if (!name || !defIndex || seenNames.has(name)) continue;
                seenNames.add(name);
                // The game's grade, or the list's own for a sticker the game does not have.
                const listed = RARITY_MAP[String((s.rarity && s.rarity.id) || '').replace(/^rarity_/, '')];
                const rarity = grades.get(Number(defIndex)) ?? listed ?? 0;
                catalogEntries.push({ name: name, rarity, collection: 'Stickers', defIndex: defIndex, paintKitId: 0 });
            }
            console.log(`  Appended stickers: ${stickers.length}`);
        }
    } catch (e) {
        console.warn('ByMykel API fetch failed — continuing without external crates/stickers.', e && e.message);
    }

    if (catalogEntries.length === 0) {
        console.error('No items collected – check parsing logic');
        process.exit(1);
    }

    // Sort for determinism
    catalogEntries.sort((a, b) => {
        if (a.collection !== b.collection) return a.collection.localeCompare(b.collection);
        return a.name.localeCompare(b.name);
    });

    // ---------------------------------------------------------------------------
    // Emit C++ header
    // ---------------------------------------------------------------------------
    const escCpp = (s) => s.replace(/\\/g, '\\\\').replace(/"/g, '\\"');

    let out = `\
// AUTO-GENERATED by tools/generate_item_catalog.js — do not edit by hand.
// Source: items_game.txt + csgo_english.txt
#pragma once

#include <array>
#include <string_view>
#include "csgo_project/models.hpp"

namespace cs {

struct ItemCatalogEntry {
    std::string_view name;
    RarityTier       rarity;
    std::string_view collection;
    int              defIndex;    // CS:GO weapon def_index (e.g. 7 = AK-47)
    int              paintKitId;  // CS:GO paint kit ID (attribute 6 in inventory.txt)
};

inline constexpr std::array<ItemCatalogEntry, ${catalogEntries.length}> ITEM_CATALOG = {{
`;

    for (const e of catalogEntries) {
        const r = `RarityTier::${RARITY_NAMES[e.rarity]}`;
        out += `    { "${escCpp(e.name)}", ${r}, "${escCpp(e.collection)}", ${e.defIndex}, ${e.paintKitId} },\n`;
    }

    out += `}};

}  // namespace cs
`;

    fs.writeFileSync(OUT_FILE, out, 'utf8');
    console.log(`Written ${catalogEntries.length} items to ${OUT_FILE}`);
}

main().catch((e) => {
    console.error('Generator failed:', e && e.stack ? e.stack : e);
    process.exit(1);
});
