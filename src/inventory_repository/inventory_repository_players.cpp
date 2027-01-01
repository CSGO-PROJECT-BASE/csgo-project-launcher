// ---------------------------------------------------------------------------
// A player's own row: name, bio, socials, showcase, commends, perks, today's clips, the player search.
//
// Split out of inventory_repository.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "inventory_repository_internal.hpp"

#include <ctime>

#include "csgo_project/player_role.hpp"

namespace cs {

namespace {

/**
 * A bio as it is allowed to be stored.
 *
 * SANITISED HERE, at the boundary, rather than escaped wherever it is drawn.
 * A bio is displayed on a profile card, in a launcher, to strangers -- so the
 * rule is that nothing which could deform that card is ever written, and every
 * reader can then treat the value as ordinary text.
 *
 * NEWLINES ARE KEPT. They were stripped originally, on the reasoning that a
 * bio of forty blank lines pushes the rest of a profile off the screen. The
 * reasoning was right and the remedy was wrong: it also flattened every
 * deliberate line break somebody typed, so a bio written as three lines came
 * back as one run-on sentence. The height is bounded directly instead -- by a
 * line count and by collapsing blank runs -- which is what that argument
 * actually called for.
 *
 *   * \r\n and lone \r become \n, so a bio written on Windows and one written
 *     anywhere else are stored identically.
 *   * Other control characters GO. None of them is text, and several of them
 *     do interesting things to a text layout.
 *   * Trailing whitespace on each line goes, so a line cannot be padded out.
 *   * Runs of blank lines collapse to ONE, and leading and trailing blank
 *     lines go entirely: a paragraph break is meaningful, eleven of them are
 *     a way to take up the screen.
 *   * At most kMaxBioLines lines survive. This is the real bound on height --
 *     240 newlines would otherwise be 240 characters and 240 lines.
 *   * Truncated to kMaxBioCharacters, on a UTF-8 CHARACTER boundary. Cutting
 *     mid-sequence would store a broken code point, and the launcher is
 *     utf8mb4 end to end.
 *
 * The order matters: the character cut happens LAST, so a bio trimmed to
 * length cannot leave a dangling blank line behind it.
 */
std::string sanitise_bio(const std::string& raw)
{
    // 1. Normalise newlines and drop everything else that is not text.
    std::string normalised;
    normalised.reserve(raw.size());
    for (std::size_t index = 0; index < raw.size(); ++index) {
        const unsigned char c = static_cast<unsigned char>(raw[index]);
        if (c == '\r') {
            // \r\n is one break, not two.
            if (index + 1 < raw.size() && raw[index + 1] == '\n') {
                continue;
            }
            normalised.push_back('\n');
            continue;
        }
        if (c == '\n' || c == '\t' || c >= 0x20) {
            // Tabs survive as tabs here and are folded into a space below;
            // bytes above 0x7f are UTF-8 and a bio may be in any language.
            if (c == 0x7f) {
                continue;
            }
            normalised.push_back(static_cast<char>(c));
            continue;
        }
        // Remaining C0 controls: dropped.
    }

    // 2. Split into lines, trim each, and collapse blank runs.
    std::vector<std::string> lines;
    std::string current;
    const auto flush = [&lines, &current]() {
        // Trailing whitespace only. Leading spaces are left alone: somebody
        // indenting a line is formatting, and the line count is what bounds
        // the damage anybody can do with whitespace.
        while (!current.empty() && (current.back() == ' ' || current.back() == '\t')) {
            current.pop_back();
        }
        lines.push_back(current);
        current.clear();
    };
    for (const char c : normalised) {
        if (c == '\n') {
            flush();
        } else {
            current.push_back(c == '\t' ? ' ' : c);
        }
    }
    flush();

    std::vector<std::string> kept;
    bool previousBlank = true;  // true, so leading blank lines are dropped
    for (const std::string& line : lines) {
        const bool blank = line.empty();
        if (blank && previousBlank) {
            continue;
        }
        if (kept.size() >= kMaxBioLines) {
            break;
        }
        kept.push_back(line);
        previousBlank = blank;
    }
    while (!kept.empty() && kept.back().empty()) {
        kept.pop_back();
    }

    std::string cleaned;
    for (std::size_t index = 0; index < kept.size(); ++index) {
        if (index != 0) {
            cleaned.push_back('\n');
        }
        cleaned += kept[index];
    }

    // 3. The column is VARCHAR(240) -- 240 CHARACTERS in utf8mb4, so the limit
    // is counted in code points and not in bytes. Truncating by byte length
    // would refuse a perfectly legal bio written in Cyrillic at a third of the
    // length an English one is allowed.
    std::size_t characters = 0;
    std::size_t cut = cleaned.size();
    for (std::size_t index = 0; index < cleaned.size(); ++index) {
        // Continuation bytes (10xxxxxx) are not the start of a character.
        if ((static_cast<unsigned char>(cleaned[index]) & 0xC0) == 0x80) {
            continue;
        }
        if (characters == kMaxBioCharacters) {
            cut = index;
            break;
        }
        ++characters;
    }
    if (cut < cleaned.size()) {
        cleaned.resize(cut);
        // A cut can land just after a newline, which would store a bio ending
        // in a blank line nobody typed.
        while (!cleaned.empty() && (cleaned.back() == '\n' || cleaned.back() == ' ')) {
            cleaned.pop_back();
        }
    }
    return cleaned;
}

}  // namespace

// Who commended whom in a match.
bool InventoryRepository::match_commends(const std::string& matchId, unsigned long long viewerSteamId,
                                         std::vector<std::pair<unsigned long long, long long>>& countsOut,
                                         std::vector<unsigned long long>& givenByViewerOut)
{
    countsOut.clear();
    givenByViewerOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT to_steam_id, COUNT(*) FROM player_commends WHERE match_id = ? GROUP BY to_steam_id",
                         {matchId}, rows)) {
        return false;
    }
    for (const DbRow& row : rows) {
        countsOut.emplace_back(to_ull(row.columns[0]), to_ll(row.columns[1]));
    }
    rows.clear();
    if (viewerSteamId != 0 &&
        database_.query("SELECT to_steam_id FROM player_commends WHERE match_id = ? AND from_steam_id = ?",
                        {matchId, viewerSteamId}, rows)) {
        for (const DbRow& row : rows) {
            givenByViewerOut.push_back(to_ull(row.columns[0]));
        }
    }
    return true;
}

// Round MVPs across every recorded map (elo_history.mvps).
bool InventoryRepository::count_mvps(unsigned long long steamId64, long long& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COALESCE(SUM(mvps), 0) FROM elo_history WHERE steam_id = ?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        countOut = to_ll(rows.front().columns[0]);
    }
    return true;
}

// Commends: how many a player has received, and giving one to a teammate from a
// match in the last 7 days (once per teammate per match).
bool InventoryRepository::count_commends(unsigned long long steamId64, long long& countOut)
{
    countOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT COUNT(*) FROM player_commends WHERE to_steam_id = ?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        countOut = to_ll(rows.front().columns[0]);
    }
    return true;
}

// Commends a player. Both must have been in that match, on the same side.
bool InventoryRepository::commend_player(unsigned long long fromSteamId, unsigned long long toSteamId,
                                         const std::string& matchId, std::string& errorOut)
{
    errorOut.clear();
    if (fromSteamId == 0 || toSteamId == 0 || fromSteamId == toSteamId) {
        errorOut = "You cannot commend yourself.";
        return false;
    }
    if (matchId.empty() || matchId.size() > 190) {
        errorOut = "That match is not known.";
        return false;
    }
    // Both players must be in that match, on the same side (a side is the
    // rows with the same rounds won and lost), and the match must be recent:
    // a commend is for a game you just played together.
    const long long now = static_cast<long long>(std::time(nullptr));
    std::vector<DbRow> rows;
    // One row per player: GROUP BY, because a result the game server sent
    // twice (a retry) can leave two rows for the same player, and counting
    // raw rows then refused a real teammate as "not in that match".
    if (!database_.query("SELECT steam_id, MAX(rounds_won), MAX(rounds_lost), MAX(timestamp) FROM elo_history"
                         " WHERE match_id = ? AND steam_id IN (?, ?) GROUP BY steam_id",
                         {matchId, fromSteamId, toSteamId}, rows)) {
        errorOut = database_.last_error();
        return false;
    }
    if (rows.size() != 2) {
        errorOut = "You can only commend someone you played that match with.";
        return false;
    }
    if (to_ll(rows[0].columns[1]) != to_ll(rows[1].columns[1]) ||
        to_ll(rows[0].columns[2]) != to_ll(rows[1].columns[2])) {
        errorOut = "You can only commend a teammate.";
        return false;
    }
    if (now - to_ll(rows[0].columns[3]) > 7LL * 24 * 3600) {
        errorOut = "Commends are for matches from the last 7 days.";
        return false;
    }
    if (!database_.execute("INSERT IGNORE INTO player_commends (match_id, from_steam_id, to_steam_id, created_at)"
                           " VALUES (?,?,?,?)",
                           {matchId, fromSteamId, toSteamId, now})) {
        errorOut = database_.last_error();
        return false;
    }
    if (database_.affected_rows() == 0) {
        errorOut = "You already commended them for that match.";
        return false;
    }
    return true;
}

// The profile blurb (players.bio). PUBLIC.
bool InventoryRepository::get_player_bio(unsigned long long steamId64, std::string& bioOut)
{
    bioOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT bio FROM players WHERE steam_id = ?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        bioOut = rows.front().columns[0].value_or("");
    }
    // An unknown player is not an error here: "no row" and "row with an empty
    // bio" are the same answer to the question this asks, and a profile that
    // failed to load because a stranger has never signed in would be worse
    // than one that simply has nothing to say.
    return true;
}

// Saves the text a player wrote about themselves.
bool InventoryRepository::set_player_bio(unsigned long long steamId64, const std::string& bio,
                                         std::string& errorOut)
{
    errorOut.clear();
    if (steamId64 == 0) {
        errorOut = "That player could not be identified.";
        return false;
    }
    if (!database_.execute("UPDATE players SET bio = ? WHERE steam_id = ?",
                           {sanitise_bio(bio), steamId64})) {
        errorOut = database_.last_error();
        return false;
    }
    // affected_rows is deliberately NOT checked. MySQL reports 0 both for a
    // player who does not exist and for one whose bio is being set to what it
    // already says -- and re-saving an unchanged bio is a successful save, not
    // a failure. A row that genuinely does not exist is created by
    // upsert_player at sign-in, long before anybody can reach this.
    return true;
}

// The role a player picked for the personal coach on each side ("" = let the
// coach work it out), and whether they lead the team. Read by the coach and the
// Stats page only, never by team balancing or the lobby.
bool InventoryRepository::set_coach_role(unsigned long long steamId64, const std::string& tRole,
                                         const std::string& ctRole, bool igl, std::string& errorOut)
{
    errorOut.clear();
    if (steamId64 == 0) {
        errorOut = "That player could not be identified.";
        return false;
    }
    // Only the coach's own role names, one list per side, or "".
    if ((!tRole.empty() && !player_role::is_side_role("T", tRole)) ||
        (!ctRole.empty() && !player_role::is_side_role("CT", ctRole))) {
        errorOut = "That role is not one the coach knows.";
        return false;
    }
    // The table is made by the match analysis schema; made here too in case
    // a role is saved before the first analysis on a fresh host.
    database_.execute("CREATE TABLE IF NOT EXISTS player_coach_role ("
                      " steam_id BIGINT UNSIGNED NOT NULL,"
                      " t_role VARCHAR(16) NOT NULL DEFAULT '',"
                      " ct_role VARCHAR(16) NOT NULL DEFAULT '',"
                      " igl TINYINT NOT NULL DEFAULT 0,"
                      " updated_at BIGINT NOT NULL DEFAULT 0,"
                      " PRIMARY KEY (steam_id)"
                      ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci", {});
    if (!database_.execute("INSERT INTO player_coach_role (steam_id, t_role, ct_role, igl, updated_at) VALUES (?,?,?,?,?)"
                           " ON DUPLICATE KEY UPDATE t_role = VALUES(t_role), ct_role = VALUES(ct_role),"
                           " igl = VALUES(igl), updated_at = VALUES(updated_at)",
                           {steamId64, tRole, ctRole, static_cast<long long>(igl ? 1 : 0),
                            static_cast<long long>(std::time(nullptr))})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// 19 Nov 2026: the player's social media accounts, as "site=name;" pieces
// (player_socials.hpp). Empty for a player who has linked none.
bool InventoryRepository::get_player_socials(unsigned long long steamId64, std::string& socialsOut)
{
    socialsOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT socials FROM players WHERE steam_id = ?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        socialsOut = rows.front().columns[0].value_or("");
    }
    // Same as the bio: an unknown player simply has none.
    return true;
}

// Cleans `socials` with clean_player_socials and stores it; refused with the
// reason when a piece is not a known site or acceptable name.
bool InventoryRepository::set_player_socials(unsigned long long steamId64, const std::string& socials,
                                             std::string& errorOut)
{
    errorOut.clear();
    if (steamId64 == 0) {
        errorOut = "That player could not be identified.";
        return false;
    }
    std::string clean;
    if (!clean_player_socials(socials, clean, errorOut)) {
        return false;
    }
    if (!database_.execute("UPDATE players SET socials = ? WHERE steam_id = ?", {clean, steamId64})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// 19 Nov 2026, free and paid limits: highlight clips a player made on the UK day
// starting at `dayStart`. add_clip_use counts one more and answers the new
// total.
bool InventoryRepository::clip_uses(unsigned long long steamId64, long long dayStart, int& usesOut)
{
    usesOut = 0;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT uses FROM clip_uses WHERE steam_id = ? AND day_start = ?", {steamId64, dayStart},
                         rows)) {
        return false;
    }
    if (!rows.empty() && !rows.front().columns.empty()) {
        usesOut = std::atoi(rows.front().columns[0].value_or("0").c_str());
    }
    return true;
}

bool InventoryRepository::add_clip_use(unsigned long long steamId64, long long dayStart, int& usesOut)
{
    usesOut = 0;
    if (!database_.execute("INSERT INTO clip_uses (steam_id, day_start, uses) VALUES (?,?,1)"
                           " ON DUPLICATE KEY UPDATE uses = uses + 1",
                           {steamId64, dayStart})) {
        return false;
    }
    // A week is plenty to keep; the table stays a few hundred rows.
    database_.execute("DELETE FROM clip_uses WHERE day_start < ?", {dayStart - 7LL * 24 * 60 * 60});
    return clip_uses(steamId64, dayStart, usesOut);
}

// The chosen display name (players.display_name).
bool InventoryRepository::get_player_display_name(unsigned long long steamId64, std::string& nameOut)
{
    nameOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT display_name FROM players WHERE steam_id = ?", {steamId64}, rows)) {
        return false;
    }
    if (!rows.empty()) {
        nameOut = rows.front().columns[0].value_or("");
    }
    return true;
}

namespace {

// Whitespace runs collapsed to one space, ends trimmed, control characters
// out. What is left is what gets stored and compared.
std::string sanitise_display_name(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    bool pendingSpace = false;
    for (const unsigned char c : raw) {
        if (c < 0x20 || c == 0x7F) {
            continue;
        }
        if (c == ' ') {
            pendingSpace = !out.empty();
            continue;
        }
        if (pendingSpace) {
            out.push_back(' ');
            pendingSpace = false;
        }
        out.push_back(static_cast<char>(c));
    }
    return out;
}

// Whether every character of a (sanitised) name is one the whole pipeline
// can carry unchanged: ASCII letters, digits, or kDisplayNameAllowedExtra.
bool display_name_characters_allowed(const std::string& clean)
{
    for (const unsigned char c : clean) {
        const bool letterOrDigit = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (!letterOrDigit && std::strchr(kDisplayNameAllowedExtra, static_cast<char>(c)) == nullptr) {
            return false;
        }
    }
    return true;
}

// Characters, not bytes: a name in Cyrillic or kana is as long as it looks.
std::size_t utf8_length(const std::string& text)
{
    std::size_t count = 0;
    for (const unsigned char c : text) {
        if ((c & 0xC0) != 0x80) {
            ++count;
        }
    }
    return count;
}

// The rules every chosen name follows, free or paid: length, characters, and
// not somebody else's chosen name (case-insensitive). `clean` is already
// sanitised and non-empty.
bool check_display_name_rules(DatabaseManager& database, unsigned long long steamId64,
                              const std::string& clean, std::string& errorOut)
{
    const std::size_t length = utf8_length(clean);
    if (length < kDisplayNameMinLength) {
        errorOut = "A name needs at least " + std::to_string(kDisplayNameMinLength) + " characters.";
        return false;
    }
    if (length > kDisplayNameMaxLength) {
        errorOut = "A name can be at most " + std::to_string(kDisplayNameMaxLength) + " characters.";
        return false;
    }
    if (!display_name_characters_allowed(clean)) {
        errorOut = "A name can only use letters, numbers, spaces, underscores, dashes and dots.";
        return false;
    }
    // Steam personas are not checked: two Steam accounts may already share
    // one, and a chosen name is the one thing on a profile a player can make
    // unique.
    std::vector<DbRow> taken;
    if (!database.query(
            "SELECT steam_id FROM players WHERE LOWER(display_name) = LOWER(?) AND steam_id <> ? LIMIT 1",
            {clean, steamId64}, taken)) {
        errorOut = database.last_error();
        return false;
    }
    if (!taken.empty()) {
        errorOut = "That name is already taken.";
        return false;
    }
    return true;
}

}  // namespace

// Saves a player's name. The first one is free, after that it is locked.
bool InventoryRepository::set_player_display_name(unsigned long long steamId64, const std::string& name,
                                                  std::string& errorOut)
{
    errorOut.clear();
    if (steamId64 == 0) {
        errorOut = "That player could not be identified.";
        return false;
    }
    const std::string clean = sanitise_display_name(name);
    const long long now = static_cast<long long>(std::time(nullptr));

    // NAMES ARE LOCKED ONCE CHOSEN (27 Sep 2026). This is the FREE path, and
    // it is only for a player who has never chosen a name -- they cannot queue
    // without one. Once a name is set, any change, including clearing it back
    // to the Steam name, is a paid Name Change from the Shop
    // (buy_display_name_change). Enforced here, on the host, so an older
    // launcher that still offers free renames is refused too.
    std::vector<DbRow> last;
    if (!database_.query("SELECT display_name FROM players WHERE steam_id = ?", {steamId64}, last)) {
        errorOut = database_.last_error();
        return false;
    }
    const std::string current = last.empty() ? std::string() : last.front().columns[0].value_or("");
    if (current == clean) {
        return true;  // already called that; nothing to do
    }
    if (!current.empty()) {
        errorOut = "Your name is locked. To change it, buy a Name Change in the Shop.";
        return false;
    }
    if (clean.empty()) {
        return true;  // no chosen name and none asked for: already on the Steam name
    }
    if (!check_display_name_rules(database_, steamId64, clean, errorOut)) {
        return false;
    }

    if (!database_.execute(
            "UPDATE players SET display_name = ?, display_name_changed_at = ? WHERE steam_id = ?",
            {clean, now, steamId64})) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// The live name-change price (host_settings), or the default when unset.
bool InventoryRepository::name_change_price_cents(long long& centsOut)
{
    centsOut = kDefaultNameChangePriceCents;
    std::vector<DbRow> rows;
    if (!database_.query("SELECT name_change_price_cents FROM host_settings WHERE settings_id = 1",
                         {}, rows)) {
        return false;
    }
    if (!rows.empty() && rows.front().columns[0]) {
        const long long stored = to_ll(rows.front().columns[0]);
        if (stored >= kMinNameChangePriceCents && stored <= kMaxNameChangePriceCents) {
            centsOut = stored;
        }
    }
    return true;
}

// Sets it. Audited. Refuses a price outside kMin/kMaxNameChangePriceCents.
bool InventoryRepository::set_name_change_price_cents(long long cents, unsigned long long adminSteamId,
                                                      std::string& errorOut)
{
    errorOut.clear();
    if (cents < kMinNameChangePriceCents || cents > kMaxNameChangePriceCents) {
        errorOut = "That price is out of range.";
        return false;
    }
    long long before = kDefaultNameChangePriceCents;
    name_change_price_cents(before);
    const long long now = static_cast<long long>(std::time(nullptr));
    // The one settings row, made if it is missing, then the one column. The
    // INSERT IGNORE names only the original columns so it is the same
    // statement the other host_settings writers use.
    if (!database_.execute(
            "INSERT IGNORE INTO host_settings (settings_id, admin_odds_enabled, updated_at, updated_by)"
            " VALUES (1, 0, ?, ?)",
            {now, static_cast<unsigned long long>(adminSteamId)}) ||
        !database_.execute(
            "UPDATE host_settings SET name_change_price_cents = ?, updated_at = ?, updated_by = ?"
            " WHERE settings_id = 1",
            {cents, now, static_cast<unsigned long long>(adminSteamId)})) {
        errorOut = database_.last_error();
        return false;
    }
    audit_admin_action(adminSteamId, "name_change_price", adminSteamId,
                       "name change price " + std::to_string(before) + " -> " + std::to_string(cents) +
                           " US cents");
    return true;
}

bool InventoryRepository::member_perks(MemberPerks& perksOut)
{
    perksOut = MemberPerks();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT member_perks FROM host_settings WHERE settings_id = 1", {}, rows)) {
        return false;
    }
    if (!rows.empty() && rows.front().columns[0]) {
        perksOut = member_perks_from_text(*rows.front().columns[0], ';');
    }
    return true;
}

// Saves them. Audited.
bool InventoryRepository::set_member_perks(const MemberPerks& perks, unsigned long long adminSteamId,
                                           std::string& errorOut)
{
    errorOut.clear();
    MemberPerks before;
    member_perks(before);
    const std::string text = member_perks_text(perks, ';');
    const long long now = static_cast<long long>(std::time(nullptr));
    // The one settings row, made if it is missing, then the one column: the
    // same two statements the name change price uses.
    if (!database_.execute(
            "INSERT IGNORE INTO host_settings (settings_id, admin_odds_enabled, updated_at, updated_by)"
            " VALUES (1, 0, ?, ?)",
            {now, static_cast<unsigned long long>(adminSteamId)}) ||
        !database_.execute(
            "UPDATE host_settings SET member_perks = ?, updated_at = ?, updated_by = ?"
            " WHERE settings_id = 1",
            {text, now, static_cast<unsigned long long>(adminSteamId)})) {
        errorOut = database_.last_error();
        return false;
    }
    audit_admin_action(adminSteamId, "member_perks", adminSteamId,
                       "member perks " + member_perks_text(before, ';') + " -> " + text);
    return true;
}

// A PAID name change, bought in the Shop.
bool InventoryRepository::buy_display_name_change(unsigned long long steamId64, const std::string& name,
                                                  const std::string& requestKey, std::string& storedOut,
                                                  long long& chargedCentsOut, long long& balanceCentsOut,
                                                  std::string& errorOut)
{
    errorOut.clear();
    storedOut.clear();
    chargedCentsOut = 0;
    balanceCentsOut = -1;
    if (steamId64 == 0) {
        errorOut = "That player could not be identified.";
        return false;
    }
    // The key goes into wallet_ledger.ref_key (VARCHAR 64, UNIQUE), so it is
    // held to a short, plain shape.
    if (requestKey.size() < 8 || requestKey.size() > 48) {
        errorOut = "That request could not be identified.";
        return false;
    }
    for (const unsigned char c : requestKey) {
        if (!std::isalnum(c) && c != '-' && c != '_') {
            errorOut = "That request could not be identified.";
            return false;
        }
    }
    const std::string refKey = "name:" + requestKey;

    // A retry of a purchase that already went through: same answer, no charge.
    {
        std::vector<DbRow> done;
        if (!database_.query(
                "SELECT l.delta_cents, p.wallet_balance_cents, p.display_name FROM wallet_ledger l"
                " JOIN players p ON p.steam_id = l.steam_id WHERE l.ref_key = ? AND l.steam_id = ?",
                {refKey, steamId64}, done)) {
            errorOut = database_.last_error();
            return false;
        }
        if (!done.empty()) {
            chargedCentsOut = -to_ll(done.front().columns[0]);
            balanceCentsOut = to_ll(done.front().columns[1]);
            storedOut = done.front().columns[2].value_or("");
            return true;
        }
    }

    const std::string clean = sanitise_display_name(name);
    if (clean.empty()) {
        errorOut = "Enter the new name you want.";
        return false;
    }
    const long long now = static_cast<long long>(std::time(nullptr));

    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    const auto fail = [this, &errorOut]() {
        if (errorOut.empty()) {
            errorOut = database_.last_error();
        }
        database_.rollback();
        return false;
    };

    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT display_name, wallet_balance_cents FROM players WHERE steam_id = ? FOR UPDATE",
            {steamId64}, rows)) {
        return fail();
    }
    if (rows.empty()) {
        errorOut = "That player is not registered on this backend.";
        return fail();
    }
    const std::string current = rows.front().columns[0].value_or("");
    const long long before = to_ll(rows.front().columns[1]);
    if (current.empty()) {
        errorOut = "Your first name is free. Choose it on your profile page.";
        return fail();
    }
    if (current == clean) {
        errorOut = "That is already your name.";
        return fail();
    }
    // A change of capitals only ("bob" to "Bob") is still a change the
    // player asked for, and it is theirs, so it passes the taken check.
    if (!check_display_name_rules(database_, steamId64, clean, errorOut)) {
        return fail();
    }

    long long price = kDefaultNameChangePriceCents;
    if (!name_change_price_cents(price)) {
        return fail();
    }
    if (before < price) {
        errorOut = "Your wallet does not hold enough for a name change.";
        return fail();
    }
    const long long after = before - price;

    std::string note = "Name change: " + current + " -> " + clean;
    if (note.size() > 255) {
        note = cut_utf8_bytes(note, 255);
    }
    if (!database_.execute(
            "UPDATE players SET display_name = ?, display_name_changed_at = ?, wallet_balance_cents = ?"
            " WHERE steam_id = ?",
            {clean, now, after, steamId64}) ||
        !database_.execute(
            "INSERT INTO wallet_ledger"
            " (steam_id, delta_cents, balance_after, reason, ref_key, actor_steam_id, note, created_at)"
            " VALUES (?,?,?,'name_change',?,?,?,?)",
            {steamId64, -price, after, refKey, steamId64, note, now})) {
        return fail();
    }
    if (!database_.commit()) {
        return fail();
    }
    storedOut = clean;
    chargedCentsOut = price;
    balanceCentsOut = after;
    return true;
}

bool InventoryRepository::load_showcase(unsigned long long steamId64, std::vector<long long>& itemIdsOut)
{
    itemIdsOut.clear();
    std::vector<DbRow> rows;
    // Only items the player still holds: the join is the tidy-up.
    if (!database_.query("SELECT s.item_id FROM profile_showcases s"
                         " JOIN inventories inv ON inv.item_id = s.item_id AND inv.steam_id = s.steam_id"
                         " JOIN item_instances ii ON ii.item_id = s.item_id AND ii.deleted = 0"
                         " WHERE s.steam_id = ? ORDER BY s.position",
                         {steamId64}, rows)) {
        return false;
    }
    for (const auto& row : rows) {
        itemIdsOut.push_back(to_ll(row.columns[0]));
    }
    return true;
}

// Saves which items a player shows on their profile.
bool InventoryRepository::set_showcase(unsigned long long steamId64, const std::vector<long long>& itemIds,
                                       std::string& errorOut)
{
    errorOut.clear();
    if (itemIds.size() > kShowcaseSlots) {
        errorOut = "A showcase holds at most " + std::to_string(kShowcaseSlots) + " items.";
        return false;
    }
    // Every item named must be this player's, live, and named once.
    std::vector<long long> seen;
    for (const long long itemId : itemIds) {
        if (std::find(seen.begin(), seen.end(), itemId) != seen.end()) {
            errorOut = "An item is in the showcase twice.";
            return false;
        }
        seen.push_back(itemId);
        std::vector<DbRow> rows;
        if (!database_.query("SELECT 1 FROM inventories inv JOIN item_instances ii ON ii.item_id = inv.item_id"
                             " WHERE inv.item_id = ? AND inv.steam_id = ? AND ii.deleted = 0",
                             {static_cast<unsigned long long>(itemId), steamId64}, rows)) {
            errorOut = database_.last_error();
            return false;
        }
        if (rows.empty()) {
            errorOut = "One of those items is not in your inventory any more.";
            return false;
        }
    }
    if (!database_.begin_transaction()) {
        errorOut = database_.last_error();
        return false;
    }
    if (!database_.execute("DELETE FROM profile_showcases WHERE steam_id = ?", {steamId64})) {
        errorOut = database_.last_error();
        database_.rollback();
        return false;
    }
    for (std::size_t position = 0; position < itemIds.size(); ++position) {
        if (!database_.execute("INSERT INTO profile_showcases (steam_id, position, item_id) VALUES (?,?,?)",
                               {steamId64, static_cast<long long>(position),
                                static_cast<unsigned long long>(itemIds[position])})) {
            errorOut = database_.last_error();
            database_.rollback();
            return false;
        }
    }
    if (!database_.commit()) {
        errorOut = database_.last_error();
        return false;
    }
    return true;
}

// Every registered player (steam id + persona), for the admin spawn-target
// picker.
bool InventoryRepository::list_players(std::vector<std::pair<unsigned long long, std::string>>& playersOut)
{
    playersOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query("SELECT steam_id, " CS_SHOWN_NAME("players") " AS shown FROM players "
                         "ORDER BY shown, steam_id", {}, rows)) {
        return false;
    }
    playersOut.reserve(rows.size());
    for (const auto& row : rows) {
        playersOut.emplace_back(to_ull(row.columns[0]), row.columns[1].value_or(""));
    }
    return true;
}

// Finds players by a part of their name or their Steam id.
bool InventoryRepository::search_players(const std::string& query,
                                         std::vector<std::pair<unsigned long long, std::string>>& playersOut)
{
    playersOut.clear();
    if (query.empty()) {
        return true;
    }
    const unsigned long long numericId = std::strtoull(query.c_str(), nullptr, 10);
    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT steam_id, " CS_SHOWN_NAME("players") " AS shown FROM players "
            "WHERE persona_name LIKE CONCAT('%', ?, '%') OR display_name LIKE CONCAT('%', ?, '%') "
            "OR steam_id = ? "
            "ORDER BY shown, steam_id LIMIT 25",
            {query, query, numericId}, rows)) {
        return false;
    }
    playersOut.reserve(rows.size());
    for (const auto& row : rows) {
        playersOut.emplace_back(to_ull(row.columns[0]), row.columns[1].value_or(""));
    }
    return true;
}

namespace {

constexpr const char* kPlayerLookupSelect =
    "SELECT p.steam_id, " CS_SHOWN_NAME("p") " AS shown, p.persona_name, p.last_seen_at, p.last_login_at,"
    " p.created_at, COALESCE(d.discord_username, ''), COALESCE(d.discord_user_id, 0)"
    " FROM players p LEFT JOIN player_discord d ON d.steam_id = p.steam_id AND d.unlinked_at = 0";

PlayerLookupEntry player_lookup_entry(const DbRow& row)
{
    PlayerLookupEntry entry;
    entry.steamId = to_ull(row.columns[0]);
    entry.name = row.columns[1].value_or("");
    entry.steamName = row.columns[2].value_or("");
    entry.lastSeenAt = std::max(to_ll(row.columns[3]), to_ll(row.columns[4]));
    entry.createdAt = to_ll(row.columns[5]);
    entry.discord = row.columns[6].value_or("");
    entry.discordId = to_ull(row.columns[7]);
    return entry;
}

/** Adds an old name unless it is one the player has now, or is there already. */
void add_earlier_name(PlayerLookupEntry& entry, const std::string& old)
{
    if (old.empty() || old == entry.name || old == entry.steamName
        || std::find(entry.earlier.begin(), entry.earlier.end(), old) != entry.earlier.end()) {
        return;
    }
    entry.earlier.push_back(old);
}

}  // namespace

// Everything the fill-in boxes search (player_lookup.hpp, 20 Dec 2026): every
// player's names, the names they used before, and their Discord name.
bool InventoryRepository::load_player_lookup(std::vector<PlayerLookupEntry>& playersOut)
{
    playersOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(kPlayerLookupSelect, {}, rows)) {
        return false;
    }
    playersOut.reserve(rows.size());
    std::unordered_map<unsigned long long, std::size_t> at;
    at.reserve(rows.size());
    for (const auto& row : rows) {
        playersOut.push_back(player_lookup_entry(row));
        at.emplace(playersOut.back().steamId, playersOut.size() - 1);
    }

    // Earlier names, newest first: launcher names that were changed in the
    // Shop (the ledger keeps "Name change: old -> new"; `name:` is the start of
    // its unique key, so this reads those rows alone), then old Steam names.
    // Without them the boxes still work, so a failure here is not one.
    std::vector<std::pair<long long, std::pair<unsigned long long, std::string>>> names;
    std::vector<DbRow> changes;
    if (database_.query("SELECT steam_id, note, created_at FROM wallet_ledger"
                        " WHERE ref_key LIKE 'name:%' AND reason = 'name_change'", {}, changes)) {
        for (const auto& row : changes) {
            names.push_back({to_ll(row.columns[2]),
                             {to_ull(row.columns[0]), earlier_name_from_note(row.columns[1].value_or(""))}});
        }
    }
    std::vector<DbRow> steamNames;
    if (database_.query("SELECT steam_id, name, last_used_at FROM player_earlier_names", {}, steamNames)) {
        for (const auto& row : steamNames) {
            names.push_back({to_ll(row.columns[2]), {to_ull(row.columns[0]), row.columns[1].value_or("")}});
        }
    }
    std::stable_sort(names.begin(), names.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& named : names) {
        const auto found = at.find(named.second.first);
        if (found != at.end()) {
            add_earlier_name(playersOut[found->second], named.second.second);
        }
    }
    return true;
}

// One player by Steam id, for an id the kept list has not got yet.
bool InventoryRepository::load_player_lookup_one(unsigned long long steamId64,
                                                 std::vector<PlayerLookupEntry>& playersOut)
{
    playersOut.clear();
    std::vector<DbRow> rows;
    if (!database_.query(std::string(kPlayerLookupSelect) + " WHERE p.steam_id = ?", {steamId64}, rows)) {
        return false;
    }
    for (const auto& row : rows) {
        playersOut.push_back(player_lookup_entry(row));
    }
    return true;
}

// Which of these players are banned right now (any kind of ban).
bool InventoryRepository::banned_among(const std::vector<unsigned long long>& steamIds,
                                       std::set<unsigned long long>& bannedOut)
{
    bannedOut.clear();
    if (steamIds.empty()) {
        return true;
    }
    std::string placeholders;
    std::vector<DbValue> params;
    for (const unsigned long long steamId : steamIds) {
        placeholders += placeholders.empty() ? "?" : ",?";
        params.push_back(steamId);
    }
    params.push_back(static_cast<long long>(std::time(nullptr)));
    std::vector<DbRow> rows;
    if (!database_.query("SELECT DISTINCT steam_id FROM player_bans WHERE steam_id IN (" + placeholders + ")"
                         " AND lifted_at = 0 AND (expires_at = 0 OR expires_at > ?)",
                         params, rows)) {
        return false;
    }
    for (const auto& row : rows) {
        bannedOut.insert(to_ull(row.columns[0]));
    }
    return true;
}

// The shown name for each of a set of Steam ids, in ONE query.
bool InventoryRepository::player_names(const std::vector<unsigned long long>& steamIds,
                                       std::vector<std::pair<unsigned long long, std::string>>& namesOut)
{
    namesOut.clear();
    if (steamIds.empty()) {
        return true;
    }
    // Bounded. The caller is a page, and the lists it feeds are tens of rows;
    // an IN list built from an unbounded vector is how a lookup becomes a
    // table scan.
    constexpr std::size_t kMaxIds = 200;
    const std::size_t count = steamIds.size() > kMaxIds ? kMaxIds : steamIds.size();

    // Bound parameters, one placeholder each. These ids come back from the
    // matchmaking host, which got them from a game server -- not from
    // anywhere this process controls.
    std::string placeholders;
    std::vector<DbValue> params;
    params.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        placeholders += (i == 0 ? "?" : ",?");
        params.push_back(steamIds[i]);
    }

    std::vector<DbRow> rows;
    if (!database_.query(
            "SELECT steam_id, " CS_SHOWN_NAME("players") " AS shown FROM players "
            "WHERE steam_id IN (" + placeholders + ")",
            params, rows)) {
        return false;
    }
    namesOut.reserve(rows.size());
    for (const auto& row : rows) {
        const std::string shown = row.columns[1].value_or("");
        if (shown.empty()) {
            continue;  // a row with no name is the same as no row
        }
        namesOut.emplace_back(to_ull(row.columns[0]), shown);
    }
    return true;
}

bool InventoryRepository::touch_player_last_seen(unsigned long long steamId64)
{
    // M28: at most one write per player per kLastSeenWriteIntervalSeconds.
    // This ran on every version poll, friends poll and trade poll -- three
    // autocommitted UPDATEs per player every ten seconds -- and on the VPS
    // each one is a disk flush: the host log showed this single statement at
    // 372-517 ms, holding the host lock while every other request queued.
    // The online indicator this feeds tolerates a minute of staleness ❓.
    const std::time_t now = std::time(nullptr);
    // 19 Dec 2026: every contact is remembered here as well. Written once a
    // minute and called Offline after 45 seconds, the saved time alone made
    // everyone with the launcher open flicker Offline for part of each minute.
    if (lastHeardAt_.size() > 5000) {
        for (auto entry = lastHeardAt_.begin(); entry != lastHeardAt_.end();) {
            entry = now - entry->second > 600 ? lastHeardAt_.erase(entry) : std::next(entry);
        }
    }
    lastHeardAt_[steamId64] = now;
    const auto last = lastSeenWrittenAt_.find(steamId64);
    if (last != lastSeenWrittenAt_.end() && now - last->second < kLastSeenWriteIntervalSeconds) {
        return true;
    }
    if (!database_.execute("UPDATE players SET last_seen_at = ? WHERE steam_id = ?",
                           {static_cast<long long>(now), steamId64})) {
        return false;
    }
    if (lastSeenWrittenAt_.size() > 5000) {
        lastSeenWrittenAt_.clear();
    }
    lastSeenWrittenAt_[steamId64] = now;
    return true;
}

std::time_t InventoryRepository::last_heard_from(unsigned long long steamId64) const
{
    const auto heard = lastHeardAt_.find(steamId64);
    return heard == lastHeardAt_.end() ? 0 : heard->second;
}

}  // namespace cs
