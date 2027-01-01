// The working code of year_card_trial.hpp.

#include "csgo_project/year_card_trial.hpp"

#include "csgo_project/database_manager.hpp"
#include "csgo_project/year_card_matches.hpp"

namespace cs::year_card_trial {

bool throw_away(DatabaseManager& database, const year_card_season::Season& now)
{
    const long long keep = now.trial ? now.key : 0;
    // year_card_job also holds real rows with five digits (20271 and 20273,
    // year_card_matches.hpp and the service's ours_row): a trial's end in 2,
    // and its own two extra rows have six digits.
    return database.execute("DELETE FROM year_card WHERE year > 9999 AND year <> ?", {keep}) &&
           database.execute("DELETE FROM year_card_event WHERE year > 9999 AND year <> ?", {keep}) &&
           year_card_matches::take_trial_lists_away(database, keep) &&
           database.execute("DELETE FROM year_card_job WHERE (year > 99999 OR (year > 9999 AND year % 10 = 2))"
                            " AND year <> ? AND year <> ? AND year <> ?",
                            {keep, keep * 10 + 1, keep * 10 + 3});
}

}  // namespace cs::year_card_trial
