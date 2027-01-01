// ---------------------------------------------------------------------------
// Tests for cs::steam_avatars -- the two ways Steam says where an avatar lives.
//
// Both parsers were moved verbatim out of the classic client's avatar worker,
// which had never been tested: it ran against the live API, and a body it could
// not read simply produced no avatar and a log line. The web front end asks the
// same two questions, so they now have a suite.
//
// Build: cmake -DBUILD_BRIDGE_TESTS=ON, then run SteamAvatarTests.
// ---------------------------------------------------------------------------
#include "csgo_project/steam_avatars.hpp"

#include <cstdio>
#include <string>

static int failures = 0;

static void same(const std::string& got, const std::string& want, const char* what)
{
    if (got != want) {
        std::printf("FAIL: %s\n  want: '%s'\n  got:  '%s'\n", what, want.c_str(), got.c_str());
        ++failures;
    }
}

static void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}

static void profile_xml()
{
    // What Steam actually sends: the URL inside CDATA, indented.
    const std::string real =
        "<?xml version=\"1.0\"?><profile><steamID64>76561198000000000</steamID64>"
        "\n  <avatarFull>\n    <![CDATA[https://avatars.steamstatic.com/abc_full.jpg]]>\n  </avatarFull>\n"
        "</profile>";
    same(cs::avatar_url_from_profile_xml(real),
         "https://avatars.steamstatic.com/abc_full.jpg",
         "CDATA is unwrapped and the surrounding whitespace trimmed");

    const std::string bare =
        "<profile><avatarFull>https://avatars.steamstatic.com/plain.jpg</avatarFull></profile>";
    same(cs::avatar_url_from_profile_xml(bare),
         "https://avatars.steamstatic.com/plain.jpg",
         "a URL without CDATA is returned as-is");

    // A private or missing profile has no element at all, and must not produce
    // a URL -- an avatar that 404s is worse than a monogram.
    same(cs::avatar_url_from_profile_xml("<profile><privacyState>private</privacyState></profile>"),
         "", "a profile with no avatarFull yields nothing");
    same(cs::avatar_url_from_profile_xml(""), "", "an empty body yields nothing");
    same(cs::avatar_url_from_profile_xml("<avatarFull>truncated"), "",
         "an unterminated element yields nothing rather than the rest of the document");
}

static void summaries()
{
    // Two players, in the shape GetPlayerSummaries returns.
    const std::string body =
        "{\"response\":{\"players\":["
        "{\"steamid\":\"76561198000000001\",\"personaname\":\"One\","
        "\"avatar\":\"https://a/small_1.jpg\",\"avatarfull\":\"https://a/full_1.jpg\"},"
        "{\"steamid\":\"76561198000000002\",\"personaname\":\"Two\","
        "\"avatar\":\"https://a/small_2.jpg\",\"avatarfull\":\"https://a/full_2.jpg\"}"
        "]}}";
    const auto found = cs::avatar_urls_from_summaries(body);
    check(found.size() == 2, "both players were read");
    same(found.count("76561198000000001") ? found.at("76561198000000001") : "",
         "https://a/full_1.jpg", "the first player's FULL avatar, not the small one");
    same(found.count("76561198000000002") ? found.at("76561198000000002") : "",
         "https://a/full_2.jpg", "the second player's full avatar");

    // A player Steam knows nothing about is omitted from the array entirely.
    check(cs::avatar_urls_from_summaries("{\"response\":{\"players\":[]}}").empty(),
          "an empty player list yields nothing");
    check(cs::avatar_urls_from_summaries("not json at all").empty(),
          "an unreadable body yields nothing rather than a bad URL");

    // A player row with no avatarfull must not borrow the NEXT player's. This
    // is the failure mode a forward-scanning parser has, and the reason the
    // scan is pinned rather than trusted.
    const std::string missing =
        "{\"response\":{\"players\":["
        "{\"steamid\":\"1\",\"personaname\":\"NoAvatar\"},"
        "{\"steamid\":\"2\",\"avatarfull\":\"https://a/full_2.jpg\"}"
        "]}}";
    const auto partial = cs::avatar_urls_from_summaries(missing);
    check(partial.count("1") == 0,
          "a player with no avatarfull gets none -- it does not borrow the next player's");
    same(partial.count("2") ? partial.at("2") : "", "https://a/full_2.jpg",
         "and the player it belongs to still gets it");
}

static void urls()
{
    const std::string batch = cs::player_summaries_url("KEY123", {1, 2, 3});
    check(batch.find("key=KEY123") != std::string::npos, "the API key is in the request");
    check(batch.find("steamids=1,2,3") != std::string::npos, "ids are comma-separated");
    same(cs::profile_xml_url(76561198000000000ULL),
         "https://steamcommunity.com/profiles/76561198000000000/?xml=1",
         "the keyless fallback asks for one profile as XML");
}

int main()
{
    profile_xml();
    summaries();
    urls();
    if (failures == 0) {
        std::printf("ALL OK\n");
        return 0;
    }
    std::printf("%d FAILURE(S)\n", failures);
    return 1;
}
