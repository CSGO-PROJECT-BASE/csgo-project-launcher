// Your 2026 (23 Dec 2026): the card's picture into Pictures\CSGO Project.
// See year_card_files.hpp.

#include "csgo_project/year_card_files.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// SHGetFolderPathW / CSIDL_MYPICTURES: the CSIDL form needs no GUID symbol,
// like webview_profile.cpp, so nothing new to link. It follows the folder when
// the player has moved Pictures (OneDrive, another drive).
#include <shlobj.h>

#include <filesystem>
#include <fstream>
#include <system_error>

#include "csgo_project/client_state.hpp"  // path_to_utf8

namespace cs::year_card_files {

bool save_picture(const std::string& png, int year, std::string& pathOut)
{
    pathOut.clear();
    // Only a real PNG, and never something far bigger than a card.
    if (png.size() < 8 || png.size() > 16 * 1024 * 1024 || png.compare(1, 3, "PNG") != 0) return false;
    wchar_t folder[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_MYPICTURES | CSIDL_FLAG_CREATE, nullptr, SHGFP_TYPE_CURRENT, folder))) {
        return false;
    }
    const std::filesystem::path dir = std::filesystem::path(folder) / L"CSGO Project";
    std::error_code error;
    std::filesystem::create_directories(dir, error);
    if (!std::filesystem::is_directory(dir, error)) return false;
    const std::wstring base = L"CSGO Project " + std::to_wstring(year);
    std::filesystem::path file = dir / (base + L".png");
    for (int n = 2; std::filesystem::exists(file, error) && n < 1000; ++n) {
        file = dir / (base + L" (" + std::to_wstring(n) + L").png");
    }
    {
        std::ofstream out(file, std::ios::binary);
        if (!out) return false;
        out.write(png.data(), static_cast<std::streamsize>(png.size()));
        if (!out) return false;
    }
    pathOut = path_to_utf8(file);
    return true;
}

}  // namespace cs::year_card_files
