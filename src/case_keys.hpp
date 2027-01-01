// AUTO-GENERATED from items_game.txt associated_items by tools/generate_case_keys.ps1 - do not edit by hand.
// Maps a weapon-case def_index to the key def_index the game client requires to open it.
#pragma once

#include <unordered_map>

namespace cs {

// Returns the key def_index for a case def_index, or 0 when the case needs no key.
inline int case_key_def_index(int caseDefIndex)
{
    static const std::unordered_map<int, int> table = {
        { 4001, 1203 },
        { 4002, 1204 },
        { 4003, 1203 },
        { 4004, 1203 },
        { 4005, 1204 },
        { 4007, 1212 },
        { 4009, 1214 },
        { 4010, 1203 },
        { 4011, 1303 },
        { 4012, 1212 },
        { 4016, 1308 },
        { 4017, 1307 },
        { 4018, 1313 },
        { 4019, 1204 },
        { 4029, 1322 },
        { 4061, 1323 },
        { 4089, 1325 },
        { 4091, 1330 },
        { 4138, 1333 },
        { 4186, 1334 },
        { 4187, 7000 },
        { 4233, 1347 },
        { 4236, 1350 },
        { 4281, 1351 },
        { 4288, 1356 },
        { 4351, 1364 },
        { 4352, 1365 },
        { 4403, 1366 },
        { 4471, 1373 },
        { 4482, 1374 },
        { 4548, 1375 },
        { 4598, 1383 },
        { 4620, 1384 },
        { 4669, 1385 },
        { 4695, 1386 },
        { 4698, 1387 },
        { 4717, 1388 },
        { 4747, 1389 },
        { 4790, 1390 },
        { 4818, 1391 },
        { 4846, 1392 },
        { 4880, 1393 },
        { 4904, 1394 },
        { 5176, 1203 },
        { 5181, 1203 },
        { 7003, 7002 },
        { 7007, 7008 },
    };
    const auto it = table.find(caseDefIndex);
    return it == table.end() ? 0 : it->second;
}

} // namespace cs
