#pragma once
// ---------------------------------------------------------------------------
// What team/features answers for each kind of host reply (24 Dec 2026, old
// League review rounds 2 and 4). Pure, so tools/major_notice_tests.cpp can
// test it.
//
//   Good   the host answered: its answer, cached for 30 seconds. A real "no"
//          is a good answer with teamMode false (TeamService::act_features).
//   Failed anything else: no connection, a host error, or a 404 (the team
//          route is not there right now, for example while the host stops
//          or starts). NOT a "no". Marked unreadable, never cached, and
//          carries the last good answer when there is one, so a blip never
//          reads as "team mode off". The launcher asks again.
// ---------------------------------------------------------------------------

namespace cs {

enum class FeaturesReply { Good, Failed };

struct FeaturesAnswer {
    /** Store it in the 30-second cache (and as the last good answer). */
    bool cache = false;
    /** Add "unreadable": true to the answer. */
    bool unreadable = false;
    /** Answer with the last good answer (otherwise "off", or the host's). */
    bool useLastGood = false;
};

inline FeaturesReply classify_features_reply(bool ok, int /*status*/)
{
    return ok ? FeaturesReply::Good : FeaturesReply::Failed;
}

inline FeaturesAnswer features_answer(FeaturesReply reply, bool haveLastGood)
{
    FeaturesAnswer answer;
    if (reply == FeaturesReply::Good) {
        answer.cache = true;
    } else {
        answer.unreadable = true;
        answer.useLastGood = haveLastGood;
    }
    return answer;
}

}  // namespace cs
