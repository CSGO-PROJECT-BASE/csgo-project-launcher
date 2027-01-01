#pragma once

// ---------------------------------------------------------------------------
// The player's language and currency, before anybody has chosen either.
//
// Both defaults come from WINDOWS, not from a guess and not from an IP lookup.
// The machine already knows what language its owner reads and what currency
// their region uses; asking it is both more accurate than geolocating them and
// the only answer that does not require sending anything anywhere.
//
// These are DEFAULTS. Settings overrides either one and the override is what
// persists -- a player using an English Windows install in Germany, or a German
// speaker who wants prices in dollars, is a normal person and not a
// misconfiguration to be corrected.
//
// Header-only and in src/ for the same reason sound_player.hpp is: it is a
// front-end service rather than part of the application core.
// ---------------------------------------------------------------------------

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>

namespace cs {

/**
 * The two-letter language the player's Windows is set to ("en", "de", "pt").
 *
 * GetUserDefaultLocaleName gives a full BCP-47 tag -- "pt-BR", "zh-Hans-CN" --
 * and only the primary subtag is taken. The launcher's catalog is keyed by
 * language, not by locale: it has one Portuguese and one Chinese, and matching
 * "pt-BR" against a "pt" catalog by exact string would fail and silently fall
 * back to English for every Brazilian player.
 *
 * Falls back to "en" rather than to nothing: a launcher with no language is not
 * a state anything downstream should have to handle.
 */
inline std::string default_language_code()
{
    wchar_t buffer[LOCALE_NAME_MAX_LENGTH] = {};
    if (GetUserDefaultLocaleName(buffer, LOCALE_NAME_MAX_LENGTH) == 0) {
        return "en";
    }
    std::string tag;
    for (const wchar_t* c = buffer; *c != L'\0'; ++c) {
        // The primary subtag ends at the first separator. ASCII by definition
        // for a language code, so the narrowing is safe.
        if (*c == L'-' || *c == L'_') {
            break;
        }
        tag.push_back(static_cast<char>(*c));
    }
    if (tag.empty()) {
        return "en";
    }
    for (char& c : tag) {
        c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
    }
    return tag;
}

/**
 * The ISO 4217 currency of the player's Windows REGION ("GBP", "EUR", "USD").
 *
 * From the region, not from the language: those are different settings and they
 * disagree constantly. An English-language Windows in Ireland is euros; a
 * Spanish-language Windows in the United States is dollars. Reading the
 * language would get both wrong.
 *
 * LOCALE_SINTLSYMBOL is the international symbol -- the three-letter code --
 * rather than LOCALE_SCURRENCY, which is the local glyph ("£", "€") and is not
 * something Intl.NumberFormat can be given.
 */
inline std::string default_currency_code()
{
    wchar_t buffer[16] = {};
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SINTLSYMBOL, buffer, 16) == 0) {
        return "USD";
    }
    std::string code;
    for (const wchar_t* c = buffer; *c != L'\0'; ++c) {
        if (*c >= L'A' && *c <= L'Z') {
            code.push_back(static_cast<char>(*c));
        }
    }
    // A three-letter code or nothing. Anything else is a locale reporting
    // something this does not understand, and USD is the least surprising
    // fallback for a community that prices in it.
    return code.size() == 3 ? code : std::string("USD");
}

}  // namespace cs
