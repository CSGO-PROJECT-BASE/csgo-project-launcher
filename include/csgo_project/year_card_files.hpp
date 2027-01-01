#pragma once

// Your 2026 (23 Dec 2026): saving the card's picture into the player's own
// Pictures folder, under "CS:GO Project". Kept apart from the bridge so the
// bridge needs no windows.h.

#include <string>

namespace cs::year_card_files {

// Saves a PNG (raw bytes) as "CS:GO Project <year>.png", or "... (2).png"
// and on when that name is taken. pathOut gets the full path in UTF-8.
// False when the folder cannot be found or made, or the file cannot be written.
bool save_picture(const std::string& png, int year, std::string& pathOut);

}  // namespace cs::year_card_files
