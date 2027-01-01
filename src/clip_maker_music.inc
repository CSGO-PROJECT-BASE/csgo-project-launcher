// THE PLAYER'S OWN MUSIC (the evening of 12 Dec 2026). Part of
// clip_maker.cpp (included at its end, before clip_maker_movie.inc, inside
// namespace cs::clips); see "THE PLAYER'S OWN MUSIC" in clip_maker.hpp.
//
// Two jobs, both plain arithmetic on sound already read by ffmpeg:
//
//  - THE BEAT. Where the song's hits are (the sound getting suddenly louder
//    in some band of pitches), how far apart they come (the tempo), where
//    the beats fall, which beat starts a bar (the bass hits hardest there),
//    and how loud every bar is, so the movie can be laid over the loud part.
//
//  - THE MIX. The game's sound and the song, taking turns by the plan: the
//    song held back and muffled under the intro, coming in whole at the drop,
//    dipping for each shot, muffled in slow motion, stopping dead for a
//    victim's view and coming back on the beat, carrying a held kill alone,
//    and fading at the end.

namespace {

constexpr double kMusicPi = 3.14159265358979323846;

// A plain radix-2 fast Fourier transform, in place; the size is a power of 2.
void music_fft(std::vector<double>& re, std::vector<double>& im)
{
    const std::size_t n = re.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (std::size_t length = 2; length <= n; length <<= 1) {
        const double angle = -2.0 * kMusicPi / static_cast<double>(length);
        const double wr = std::cos(angle);
        const double wi = std::sin(angle);
        for (std::size_t i = 0; i < n; i += length) {
            double cr = 1.0;
            double ci = 0.0;
            for (std::size_t k = 0; k < length / 2; ++k) {
                const std::size_t a = i + k;
                const std::size_t b = a + length / 2;
                const double tr = re[b] * cr - im[b] * ci;
                const double ti = re[b] * ci + im[b] * cr;
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
                const double next = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = next;
            }
        }
    }
}

// A value of a list read between its points.
double music_between(const std::vector<double>& list, double at)
{
    if (list.empty() || at < 0.0) {
        return 0.0;
    }
    const std::size_t i = static_cast<std::size_t>(at);
    if (i + 1 >= list.size()) {
        return i < list.size() ? list[i] : 0.0;
    }
    const double part = at - static_cast<double>(i);
    return list[i] * (1.0 - part) + list[i + 1] * part;
}

// How strongly hits come every `period` steps of the hit list, with the
// beats starting at `phase`.
double music_comb(const std::vector<double>& hits, double period, double phase)
{
    double sum = 0.0;
    int count = 0;
    for (double at = phase; at < static_cast<double>(hits.size()) - 1.0; at += period) {
        sum += music_between(hits, at);
        ++count;
    }
    return count > 0 ? sum / count : 0.0;
}

}  // namespace

// `mono` is the song at `rate` samples a second, one channel.
MusicBeats music_analyse(const std::vector<float>& mono, int rate)
{
    MusicBeats out;
    if (rate < 8000 || mono.size() < static_cast<std::size_t>(rate) * 8) {
        return out;  // under 8 seconds is not a song to cut a movie to
    }
    out.seconds = static_cast<double>(mono.size()) / rate;

    // THE HITS: the sound split into pitches 86 times a second or so (2048
    // samples looked at, 512 on each time), and for each step how much
    // louder it got than the step before, pitch by pitch, added up. The low
    // pitches (the kick drum and the bass, under 150 a second) are also kept
    // on their own: they say where a bar starts.
    const std::size_t window = 2048;
    const std::size_t hop = static_cast<std::size_t>(std::max(256, rate / 43));
    const double stepsPerSecond = static_cast<double>(rate) / static_cast<double>(hop);
    const std::size_t steps = (mono.size() - window) / hop;
    const std::size_t bins = window / 2;
    const std::size_t lowBins = std::max<std::size_t>(2, static_cast<std::size_t>(150.0 * window / rate));
    std::vector<double> hits(steps, 0.0);
    std::vector<double> lows(steps, 0.0);
    std::vector<double> bass(steps, 0.0);
    std::vector<double> before(bins, 0.0);
    std::vector<double> shape(window);
    for (std::size_t i = 0; i < window; ++i) {
        shape[i] = 0.5 - 0.5 * std::cos(2.0 * kMusicPi * static_cast<double>(i) / static_cast<double>(window));
    }
    // The beat is carried by the drums and the bass more than by the
    // cymbals between the beats: higher pitches count for less.
    std::vector<double> weight(bins, 1.0);
    const double knee = static_cast<double>(bins) / 16.0;
    for (std::size_t k = 0; k < bins; ++k) {
        weight[k] = k < knee ? 1.0 : 1.0 / std::sqrt(static_cast<double>(k) / knee);
    }
    std::vector<double> lowBefore(lowBins, 0.0);
    std::vector<double> re(window);
    std::vector<double> im(window);
    for (std::size_t step = 0; step < steps; ++step) {
        const std::size_t at = step * hop;
        for (std::size_t i = 0; i < window; ++i) {
            re[i] = mono[at + i] * shape[i];
            im[i] = 0.0;
        }
        music_fft(re, im);
        double rise = 0.0;
        double lowRise = 0.0;
        double bassRise = 0.0;
        for (std::size_t k = 1; k < bins; ++k) {
            const double size = std::sqrt(re[k] * re[k] + im[k] * im[k]);
            const double level = std::log1p(100.0 * size);
            rise += std::max(0.0, level - before[k]) * weight[k];
            if (k < lowBins) {
                bassRise += std::max(0.0, level - before[k]);
            }
            before[k] = level;
            if (k < lowBins) {
                // How much harder the low end hits, as it is (not squashed):
                // the first beat of a bar is the hardest.
                lowRise += std::max(0.0, size - lowBefore[k]);
                lowBefore[k] = size;
            }
        }
        hits[step] = step == 0 ? 0.0 : rise;
        lows[step] = step == 0 ? 0.0 : lowRise;
        bass[step] = step == 0 ? 0.0 : bassRise;
    }
    // Only what stands out from the moment around it counts as a hit. The
    // kick and the bass on their own, and everything together, are each
    // brought to the same scale and then added, the low end counting most:
    // cymbals between the beats (off-beat hats, in house music) must not
    // pull the beat off the kick.
    const auto standOut = [steps, stepsPerSecond](std::vector<double>& list) {
        const std::size_t half = static_cast<std::size_t>(stepsPerSecond * 0.25);
        std::vector<double> level(steps, 0.0);
        double sum = 0.0;
        std::size_t from = 0;
        std::size_t to = 0;
        for (std::size_t i = 0; i < steps; ++i) {
            while (to < steps && to <= i + half) {
                sum += list[to++];
            }
            while (from + half < i) {
                sum -= list[from++];
            }
            level[i] = sum / static_cast<double>(std::max<std::size_t>(1, to - from));
        }
        double most = 0.0;
        for (std::size_t i = 0; i < steps; ++i) {
            list[i] = std::max(0.0, list[i] - level[i]);
            most = std::max(most, list[i]);
        }
        if (most > 0.0) {
            for (double& value : list) {
                value /= most;
            }
        }
        return most > 0.0;
    };
    if (!standOut(hits)) {
        return out;  // silence, or one flat tone: no beat to find
    }
    if (standOut(bass)) {
        for (std::size_t i = 0; i < steps; ++i) {
            hits[i] = 0.35 * hits[i] + 0.65 * bass[i];
        }
    }

    // THE TEMPO: the gap between hits that the hits repeat at most strongly,
    // and at twice that gap too (a beat repeats every bar as well). Tempos
    // near 120 a minute are favoured a little over ones far from it, the way
    // a listener taps along. Looked for from 70 to 180 a minute.
    double bestScore = -1.0;
    double bestBpm = 0.0;
    for (double bpm = 70.0; bpm <= 180.0; bpm += 0.5) {
        const double period = stepsPerSecond * 60.0 / bpm;
        double sum = 0.0;
        double sumTwice = 0.0;
        int count = 0;
        for (std::size_t i = 0; i + static_cast<std::size_t>(2.0 * period) + 2 < steps; ++i) {
            sum += hits[i] * music_between(hits, static_cast<double>(i) + period);
            sumTwice += hits[i] * music_between(hits, static_cast<double>(i) + 2.0 * period);
            ++count;
        }
        if (count == 0) {
            continue;
        }
        const double octaves = std::log2(bpm / 120.0);
        const double liking = std::exp(-0.5 * octaves * octaves / (0.9 * 0.9));
        const double score = liking * (sum + 0.5 * sumTwice) / count;
        if (score > bestScore) {
            bestScore = score;
            bestBpm = bpm;
        }
    }
    if (bestBpm <= 0.0) {
        return out;
    }
    // Finer: the period that lines the most hits up over the whole song (a
    // song's tempo is exact, so a tiny error shows over three minutes).
    double period = stepsPerSecond * 60.0 / bestBpm;
    double phase = 0.0;
    {
        double best = -1.0;
        double bestPeriod = period;
        for (double tried = period * 0.985; tried <= period * 1.015; tried += period * 0.0005) {
            for (double start = 0.0; start < tried; start += 0.5) {
                const double score = music_comb(hits, tried, start);
                if (score > best) {
                    best = score;
                    bestPeriod = tried;
                    phase = start;
                }
            }
        }
        period = bestPeriod;
        // To a quarter of a step.
        best = -1.0;
        const double around = phase;
        for (double start = around - 1.0; start <= around + 1.0; start += 0.25) {
            const double score = music_comb(hits, period, std::max(0.0, start));
            if (score > best) {
                best = score;
                phase = std::max(0.0, start);
            }
        }
    }
    out.bpm = 60.0 * stepsPerSecond / period;
    out.beat = period / stepsPerSecond;
    // The bar: of the four beats a bar could start on, the one the low
    // pitches hit hardest on.
    int bestBar = 0;
    {
        double best = -1.0;
        for (int which = 0; which < 4; ++which) {
            const double score = music_comb(lows, 4.0 * period, phase + which * period) +
                                 0.5 * music_comb(hits, 4.0 * period, phase + which * period);
            if (score > best) {
                best = score;
                bestBar = which;
            }
        }
    }
    // A hit counts most once it is three quarters of the way into the window
    // looked at, so the beats are moved on by that much (measured on made-up
    // songs at 90 to 174 a minute: within 5 thousandths of a second).
    const double lag = 0.75 * static_cast<double>(window) / rate + 0.004;
    double first = (phase + bestBar * period) / stepsPerSecond + lag;
    const double bar = 4.0 * out.beat;
    while (first - bar >= 0.0) {
        first -= bar;
    }
    out.first = std::max(0.0, first);
    // THE BASS OF EVERY BEAT (17 Dec 2026), for finding the drop: the
    // sound through a two pole low pass at about 120 a second.
    {
        const double pole = std::exp(-2.0 * kMusicPi * 120.0 / rate);
        double one = 0.0;
        double two = 0.0;
        std::vector<double> low(mono.size());
        for (std::size_t i = 0; i < mono.size(); ++i) {
            one = (1.0 - pole) * mono[i] + pole * one;
            two = (1.0 - pole) * one + pole * two;
            low[i] = two;
        }
        out.beatZero = out.first - std::floor(out.first / out.beat) * out.beat;
        double most = 0.0;
        for (double at = out.beatZero; at + out.beat <= out.seconds + 1e-9; at += out.beat) {
            const std::size_t from = static_cast<std::size_t>(at * rate);
            const std::size_t to = std::min(low.size(), static_cast<std::size_t>((at + out.beat) * rate));
            double squares = 0.0;
            for (std::size_t i = from; i < to; ++i) {
                squares += low[i] * low[i];
            }
            out.beatBass.push_back(to > from ? std::sqrt(squares / static_cast<double>(to - from)) : 0.0);
            most = std::max(most, out.beatBass.back());
        }
        if (most > 0.0) {
            for (double& value : out.beatBass) {
                value /= most;
            }
        }
    }
    // HOW LOUD every bar is.
    for (double at = out.first; at + bar <= out.seconds + 1e-9; at += bar) {
        const std::size_t from = static_cast<std::size_t>(at * rate);
        const std::size_t to = std::min(mono.size(), static_cast<std::size_t>((at + bar) * rate));
        double squares = 0.0;
        for (std::size_t i = from; i < to; ++i) {
            squares += static_cast<double>(mono[i]) * mono[i];
        }
        out.bars.push_back(to > from ? std::sqrt(squares / static_cast<double>(to - from)) : 0.0);
    }
    double loudest = 0.0;
    for (const double loud : out.bars) {
        loudest = std::max(loudest, loud);
    }
    if (!(loudest > 0.0) || out.bars.size() < 4) {
        return out;
    }
    for (double& loud : out.bars) {
        loud /= loudest;
    }
    out.ok = true;
    return out;
}

// The second of the song the movie starts on: always the start of a bar, picked
// so the movie's drop (`drop` seconds in) comes where the song gets loud, and
// the `seconds` the movie lasts are the song's loud part.
double music_pick_start(const MusicBeats& beats, double drop, double seconds)
{
    if (!beats.ok || beats.beat <= 0.0 || beats.bars.empty()) {
        return 0.0;
    }
    // THE DROP (17 Dec 2026): the beat where the bass comes back hardest
    // after going quiet, with the song staying big after it, is where the
    // movie's drop (its first kill) goes. Any beat may be it: the bar the
    // beat finder guessed can be a beat out (on the owner's song "Secrets"
    // the kick came back a beat before it), and a drop is the bar's start.
    if (beats.beatBass.size() > 16) {
        const int count = static_cast<int>(beats.beatBass.size());
        const int dropBeats = std::max(0, static_cast<int>(std::lround(drop / beats.beat)));
        const int needed = static_cast<int>(std::ceil(seconds / beats.beat));
        double best = -1e9;
        int bestBeat = -1;
        for (int d = std::max(4, dropBeats); d + 8 <= count && d - dropBeats + needed <= count + 2; ++d) {
            double before = 0.0;
            for (int i = d - 4; i < d; ++i) {
                before += beats.beatBass[i];
            }
            before /= 4.0;
            double after = 0.0;
            for (int i = d; i < d + 8; ++i) {
                after += beats.beatBass[i];
            }
            after /= 8.0;
            // How the song carries on over the rest of the movie.
            double rest = 0.0;
            int restCount = 0;
            for (int i = d; i < std::min(count, d + needed - dropBeats); ++i) {
                rest += beats.beatBass[i];
                ++restCount;
            }
            rest /= std::max(1, restCount);
            // The drop beat itself must be fully loud: on the owner's second
            // test song ("Bad Bad") the bass swells up through the beat
            // before the drop, which otherwise scored nearly as well.
            const double score = (after - before) + 0.4 * rest + 0.2 * after + 0.6 * beats.beatBass[d];
            if (score > best) {
                best = score;
                bestBeat = d;
            }
        }
        if (bestBeat >= 0) {
            return std::max(0.0, beats.beatZero + bestBeat * beats.beat - drop);
        }
    }
    const double bar = 4.0 * beats.beat;
    const int count = static_cast<int>(beats.bars.size());
    const int dropBars = std::max(0, static_cast<int>(std::lround(drop / bar)));
    const int needed = std::max(dropBars + 1, static_cast<int>(std::ceil(seconds / bar - 1e-6)));
    if (needed >= count) {
        return beats.first;  // a song shorter than the movie: from its start
    }
    // Every start the movie fits after: the loud part wanted most, then the
    // song getting louder right on the drop, then the drop on a phrase (a
    // song changes every 4 or 8 bars, counted from its first).
    double best = -1e9;
    int bestStart = 0;
    for (int start = 0; start + needed <= count; ++start) {
        const int dropAt = start + dropBars;
        double after = 0.0;
        for (int i = dropAt; i < start + needed; ++i) {
            after += beats.bars[i];
        }
        after /= std::max(1, start + needed - dropAt);
        double lead = 0.0;
        for (int i = std::max(start, dropAt - 2); i < dropAt; ++i) {
            lead += beats.bars[i];
        }
        lead /= std::max(1, dropAt - std::max(start, dropAt - 2));
        const double rise = dropBars > 0 ? std::max(0.0, beats.bars[dropAt] - lead) : 0.0;
        double score = after + 0.8 * rise;
        if (dropAt % 8 == 0) {
            score += 0.06;
        } else if (dropAt % 4 == 0) {
            score += 0.03;
        }
        // Not the very end of a song: it is often fading out.
        if (start + needed > count - 2) {
            score -= 0.05;
        }
        if (score > best + 1e-9) {
            best = score;
            bestStart = start;
        }
    }
    return beats.first + bestStart * bar;
}

namespace {

// A low pass filter (the sound muffled), a plain two-pole one whose corner
// can move from moment to moment.
struct MusicMuffle {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double x1[2] = {0.0, 0.0}, x2[2] = {0.0, 0.0}, y1[2] = {0.0, 0.0}, y2[2] = {0.0, 0.0};
    void corner(double hertz, int rate)
    {
        const double f = std::max(40.0, std::min(hertz, rate * 0.45));
        const double w = 2.0 * kMusicPi * f / rate;
        const double alpha = std::sin(w) / (2.0 * 0.7071);
        const double c = std::cos(w);
        const double a0 = 1.0 + alpha;
        b0 = (1.0 - c) / 2.0 / a0;
        b1 = (1.0 - c) / a0;
        b2 = b0;
        a1 = -2.0 * c / a0;
        a2 = (1.0 - alpha) / a0;
    }
    double run(int channel, double x)
    {
        const double y = b0 * x + b1 * x1[channel] + b2 * x2[channel] - a1 * y1[channel] - a2 * y2[channel];
        x2[channel] = x1[channel];
        x1[channel] = x;
        y2[channel] = y1[channel];
        y1[channel] = y;
        return y;
    }
};

// Smoothly from 0 to 1 between a and b.
double music_ease(double a, double b, double t)
{
    if (b <= a) {
        return t >= a ? 1.0 : 0.0;
    }
    const double x = std::max(0.0, std::min(1.0, (t - a) / (b - a)));
    return x * x * (3.0 - 2.0 * x);
}

// How loud a stretch of two channel sound is, ignoring silence.
double music_level(const std::vector<float>& stereo, std::size_t from, std::size_t to)
{
    double squares = 0.0;
    std::size_t counted = 0;
    const std::size_t block = 4800;
    to = std::min(to, stereo.size() / 2);
    for (std::size_t at = from; at + block <= to; at += block) {
        double sum = 0.0;
        for (std::size_t i = at; i < at + block; ++i) {
            const double mid = 0.5 * (stereo[2 * i] + stereo[2 * i + 1]);
            sum += mid * mid;
        }
        if (sum / block > 1e-6) {
            squares += sum;
            counted += block;
        }
    }
    return counted > 0 ? std::sqrt(squares / static_cast<double>(counted)) : 0.0;
}

}  // namespace

// The finished sound: the game's sound and the song (both two channels, side by
// side, at `rate`), the song from `songStart`, mixed by the plan.
std::vector<float> music_mix(const std::vector<float>& game, const std::vector<float>& song, double songStart,
                             int rate, const MoviePlan& plan, double seconds)
{
    const std::size_t frames = static_cast<std::size_t>(std::max(0.0, seconds) * rate);
    std::vector<float> out(frames * 2, 0.0f);
    const bool music = !song.empty();
    // LEVELS: the song's loud part and the game's sound (where there is any)
    // brought to steady levels, the song a little above the game.
    const std::size_t songFrom = static_cast<std::size_t>(std::max(0.0, songStart) * rate);
    const double songLevel = music ? music_level(song, songFrom, songFrom + frames) : 0.0;
    const double gameLevel = music_level(game, 0, frames);
    const double songScale = songLevel > 1e-4 ? 0.16 / songLevel : 1.0;
    const double gameScale = gameLevel > 1e-4 ? std::min(4.0, 0.12 / gameLevel) : 1.0;
    const double beat = plan.beat > 0.0 ? plan.beat : 0.5;
    MusicMuffle muffle;
    const int block = 64;
    for (std::size_t at = 0; at < frames; at += block) {
        const double t = static_cast<double>(at) / rate;
        // How much of the song, how much of the game, and how muffled the song.
        double songGain = 1.0;
        double gameGain = 0.55;
        double corner = 20000.0;
        if (t < plan.drop) {
            // THE INTRO: the song comes up from under water to the drop.
            const double part = plan.drop > 0.0 ? t / plan.drop : 1.0;
            songGain = 0.75;
            corner = 300.0 * std::pow(60.0, part * part);
            gameGain = 0.35;
        }
        for (const MovieSoundMoment& moment : plan.sound) {
            switch (moment.kind) {
            case kMovieSoundKill: {
                // The song ducks a moment before the shot and comes back
                // within a beat; the shot comes through.
                const double into = music_ease(moment.from - 0.05, moment.from, t);
                const double back = 1.0 - music_ease(moment.from + 0.35 * beat, moment.from + 1.0 * beat, t);
                const double duck = into * back;
                songGain *= 1.0 - 0.7 * duck;
                gameGain = std::max(gameGain, 0.55 + 0.45 * music_ease(moment.from - 0.25 * beat, moment.from, t) * back);
                break;
            }
            case kMovieSoundSlow: {
                const double in = music_ease(moment.from - 0.04, moment.from + 0.04, t) *
                                  (1.0 - music_ease(moment.to - 0.04, moment.to + 0.06, t));
                corner = std::min(corner, 20000.0 * std::pow(900.0 / 20000.0, in));
                songGain *= 1.0 - 0.3 * in;
                gameGain = std::max(gameGain, 0.55 + 0.45 * in);
                break;
            }
            case kMovieSoundVictim: {
                // THE STOP: the song cuts out dead and comes back on the beat.
                const double in = music_ease(moment.from - 0.01, moment.from, t) *
                                  (1.0 - music_ease(moment.to - 0.01, moment.to, t));
                songGain *= 1.0 - in;
                gameGain = std::max(gameGain, 0.55 + 0.45 * in);
                break;
            }
            case kMovieSoundFreeze: {
                const double in = music_ease(moment.from, moment.from + 0.05, t) *
                                  (1.0 - music_ease(moment.to - 0.05, moment.to, t));
                gameGain *= 1.0 - in;
                songGain = std::max(songGain, in);
                break;
            }
            case kMovieSoundChange: {
                const double in = music_ease(moment.from - 0.02, moment.from + 0.02, t) *
                                  (1.0 - music_ease(moment.to - 0.05, moment.to, t));
                gameGain *= 1.0 - 0.5 * in;
                break;
            }
            case kMovieSoundOutro: {
                const double in = music_ease(moment.from, moment.to, t);
                songGain *= 1.0 - in;
                gameGain *= 1.0 - music_ease(moment.from, moment.from + 0.4, t);
                break;
            }
            default:
                break;
            }
        }
        if (!music) {
            // No song: the game's sound carries everything, at full.
            gameGain = 1.0;
            for (const MovieSoundMoment& moment : plan.sound) {
                if (moment.kind == kMovieSoundOutro) {
                    gameGain *= 1.0 - music_ease(moment.from, moment.to, t);
                }
            }
        }
        muffle.corner(corner, rate);
        const std::size_t end = std::min(frames, at + block);
        for (std::size_t i = at; i < end; ++i) {
            for (int c = 0; c < 2; ++c) {
                double value = 0.0;
                if (2 * i + c < game.size()) {
                    value += game[2 * i + c] * gameScale * gameGain;
                }
                if (music) {
                    const std::size_t s = songFrom + i;
                    const double tone = 2 * s + c < song.size() ? song[2 * s + c] : 0.0;
                    value += muffle.run(c, tone) * songScale * songGain;
                }
                out[2 * i + c] = static_cast<float>(value);
            }
        }
    }
    if (plan.hype) {
        // HYPE (17 Dec 2026): the edit's own hits, made here from nothing
        // (no sound files): a deep boom under every kill (bigger for the big
        // ones) and on the drop, and a rush of air (noise, its pitch rising)
        // building into the drop and into the cut of each change.
        const auto boom = [&](double at, double size) {
            const std::size_t from = static_cast<std::size_t>(std::max(0.0, at) * rate);
            const std::size_t length = static_cast<std::size_t>(0.6 * rate);
            double phase = 0.0;
            for (std::size_t i = 0; i < length && from + i < frames; ++i) {
                const double t = static_cast<double>(i) / rate;
                const double pitch = 42.0 + 70.0 * std::exp(-t / 0.05);
                phase += 2.0 * 3.14159265358979 * pitch / rate;
                const double attack = std::min(1.0, t / 0.003);
                const double value = size * attack * std::exp(-t / 0.2) * std::sin(phase);
                out[2 * (from + i)] += static_cast<float>(value);
                out[2 * (from + i) + 1] += static_cast<float>(value);
            }
        };
        std::uint32_t seed = 0x9E3779B9u;
        const auto noise = [&seed]() {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            return static_cast<double>(seed) / 4294967295.0 * 2.0 - 1.0;
        };
        // `to` is the moment it peaks and stops; it rises over `length`.
        const auto rush = [&](double to, double length, double size) {
            const double start = std::max(0.0, to - length);
            const std::size_t from = static_cast<std::size_t>(start * rate);
            const std::size_t until = std::min(frames, static_cast<std::size_t>((to + 0.12) * rate));
            double lowA[2] = {0.0, 0.0};
            double lowB[2] = {0.0, 0.0};
            for (std::size_t i = from; i < until; ++i) {
                const double t = static_cast<double>(i) / rate;
                const double part = std::min(1.0, (t - start) / std::max(1e-3, to - start));
                const double after = t > to ? std::exp(-(t - to) / 0.03) : 1.0;
                const double corner = 300.0 * std::pow(25.0, part);
                const double a = 1.0 - std::exp(-2.0 * 3.14159265358979 * corner / rate);
                const double b = 1.0 - std::exp(-2.0 * 3.14159265358979 * corner * 0.25 / rate);
                for (int c = 0; c < 2; ++c) {
                    const double x = noise();
                    lowA[c] += a * (x - lowA[c]);
                    lowB[c] += b * (x - lowB[c]);
                    const double value = size * part * part * after * (lowA[c] - lowB[c]) * 2.5;
                    out[2 * i + c] += static_cast<float>(value);
                }
            }
        };
        if (plan.drop > 0.0) {
            rush(plan.drop, std::min(plan.drop, 4.0 * beat), 0.26);
            boom(plan.drop, 0.62);
        }
        for (const MovieKillMark& kill : plan.kills) {
            boom(kill.at, kill.weight >= 2 ? 0.58 : kill.weight == 1 ? 0.42 : 0.3);
        }
        for (const MovieShot& shot : plan.shots) {
            if (shot.kind == kMovieShotChange) {
                rush(0.5 * (shot.start + shot.end), 1.5 * beat, 0.24);
            }
        }
    }
    // Nothing louder than the top: a soft limit above 0.9.
    for (float& sample : out) {
        const double x = sample;
        const double size = std::fabs(x);
        if (size > 0.9) {
            sample = static_cast<float>((x < 0 ? -1.0 : 1.0) * (0.9 + 0.099 * std::tanh((size - 0.9) / 0.099)));
        }
    }
    return out;
}

// A plain 16-bit WAV file of two channels.
bool music_write_wav(const std::filesystem::path& file, const std::vector<float>& stereo, int rate)
{
    std::ofstream out(file, std::ios::binary);
    if (!out) {
        return false;
    }
    const auto word = [&out](std::uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) {
            out.put(static_cast<char>((value >> (8 * i)) & 0xFF));
        }
    };
    const std::uint32_t data = static_cast<std::uint32_t>(stereo.size() * 2);
    out.write("RIFF", 4);
    word(36 + data, 4);
    out.write("WAVEfmt ", 8);
    word(16, 4);
    word(1, 2);
    word(2, 2);
    word(static_cast<std::uint32_t>(rate), 4);
    word(static_cast<std::uint32_t>(rate * 4), 4);
    word(4, 2);
    word(16, 2);
    out.write("data", 4);
    word(data, 4);
    for (const float sample : stereo) {
        const double clipped = std::max(-1.0, std::min(1.0, static_cast<double>(sample)));
        const std::int16_t value = static_cast<std::int16_t>(std::lround(clipped * 32767.0));
        word(static_cast<std::uint16_t>(value), 2);
    }
    return static_cast<bool>(out);
}
