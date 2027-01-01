// Unit tests for cs::undo_utf8_mojibake (text_encoding.hpp). Header-only
// under test, so this builds anywhere with a C++17 compiler:
//   g++ -std=c++17 -Iinclude tools/text_encoding_tests.cpp -o text_encoding_tests
//
// The fixtures are the real names from the 2026-09-13 report: the host row
// for a traded "Negev | Mjölnir" read "Negev | MjÃ¶lnir", and a "Desert Eagle
// | Sunset Storm 弐" read "Sunset Storm å¼\x90".

#include "csgo_project/text_encoding.hpp"

#include <iostream>
#include <string>

namespace {

int g_failures = 0;
int g_checks = 0;

void check_equal(const std::string& actual, const std::string& expected, const std::string& label)
{
    ++g_checks;
    if (actual != expected) {
        std::cout << "FAIL: " << label << "\n  expected: " << expected << "\n  actual:   " << actual << "\n";
        ++g_failures;
    }
}

// Reads UTF-8 bytes as Latin-1 / Windows-1252 and encodes them again: the
// damage the drop path did, reproduced so the fixtures need no hand-typing.
std::string double_encode(const std::string& utf8)
{
    static const char32_t kCp1252High[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
        0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
        0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};
    std::string out;
    for (const char ch : utf8) {
        const unsigned byte = static_cast<unsigned char>(ch);
        char32_t cp = byte;
        if (byte >= 0x80U && byte <= 0x9FU) {
            cp = kCp1252High[byte - 0x80U];
        }
        if (cp < 0x80U) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800U) {
            out.push_back(static_cast<char>(0xC0U | (cp >> 6)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else {
            out.push_back(static_cast<char>(0xE0U | (cp >> 12)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    }
    return out;
}

}  // namespace

int main()
{
    const std::string mjolnir = "Negev | Mj\xC3\xB6lnir";                     // Negev | Mjölnir
    const std::string sunset2 = "Desert Eagle | Sunset Storm \xE5\xBC\x90";   // ... 弐
    const std::string sunset1 = "Desert Eagle | Sunset Storm \xE5\xA3\xB1";   // ... 壱
    const std::string karambit = "\xE2\x98\x85 Karambit | Doppler";           // ★ Karambit | Doppler
    const std::string stattrak = "StatTrak\xE2\x84\xA2 AK-47 | Redline";     // StatTrak™ ...
    const std::string kiss = "Sawed-Off | Kiss\xE2\x99\xA5Love";             // Kiss♥Love

    // The exact bytes seen in the launcher log on 2026-09-13.
    check_equal(cs::undo_utf8_mojibake("Negev | Mj\xC3\x83\xC2\xB6lnir"), mjolnir, "log fixture: Mjölnir");
    check_equal(cs::undo_utf8_mojibake("Desert Eagle | Sunset Storm \xC3\xA5\xC2\xBC\xC2\x90"), sunset2,
                "log fixture: Sunset Storm 弐");

    // Round trips through the reproduced damage, including the cp1252 range
    // (★ and ™ both land in 0x80..0x9F).
    for (const std::string& name : {mjolnir, sunset2, sunset1, karambit, stattrak, kiss}) {
        check_equal(cs::undo_utf8_mojibake(double_encode(name)), name, "round trip: " + name);
        // A correctly encoded name is never touched.
        check_equal(cs::undo_utf8_mojibake(name), "", "leave alone: " + name);
    }
    // Two layers of damage unwind to the original.
    check_equal(cs::undo_utf8_mojibake(double_encode(double_encode(mjolnir))), mjolnir, "double damage");

    // Plain ASCII, and genuine Latin-1 text that is NOT mojibake, are left alone.
    check_equal(cs::undo_utf8_mojibake("AK-47 | Redline"), "", "ascii untouched");
    check_equal(cs::undo_utf8_mojibake("Caf\xC3\xA9 au lait"), "", "real é untouched");
    check_equal(cs::undo_utf8_mojibake("bad \xFF bytes"), "", "invalid utf-8 untouched");

    std::string inPlace = "Negev | Mj\xC3\x83\xC2\xB6lnir";
    const bool changed = cs::heal_utf8_mojibake(inPlace);
    check_equal(changed ? "changed" : "unchanged", "changed", "heal_utf8_mojibake reports the change");
    check_equal(inPlace, mjolnir, "heal_utf8_mojibake in place");
    std::string clean = mjolnir;
    check_equal(cs::heal_utf8_mojibake(clean) ? "changed" : "unchanged", "unchanged", "heal leaves clean text");

    std::cout << g_checks << " checks, " << g_failures << " failure(s)\n";
    return g_failures == 0 ? 0 : 1;
}
