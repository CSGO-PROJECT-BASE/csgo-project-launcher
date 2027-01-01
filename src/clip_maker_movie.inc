// THE FRAG MOVIE: "MAKE AND EDIT VIDEO" (12 Dec 2026). Part of clip_maker.cpp
// (included at its end, after clip_maker_montage.inc, inside namespace
// cs::clips); see "THE FRAG MOVIE" in clip_maker.hpp for what it is.
//
// Everything here is new on 12 Dec 2026. It uses the Montage Maker's filming
// as it is (the footage, the depth layer and the green screen layer of every
// picked kill) and then does the editing itself with ffmpeg.
//
// WHAT THE EDIT DOES, and why (the research is in the project as "Research:
// what makes a Counter-Strike frag movie good"):
//
//  - THE ORDER. A strong clip first to hook the viewer, the best saved for
//    last, the rest building up in between.
//  - THE CUT. Each clip starts a couple of seconds before its first kill and
//    ends just after its last, so nothing dull is left in.
//  - SPEED. Dead time between two kills is played faster, and a kill that
//    deserves it (the last of a multi-kill, a clutch, a wallbang, a no-scope)
//    is played slowly for a moment. The footage is filmed at 240 pictures a
//    second, so the slow part is still smooth.
//  - MOTION BLUR. The filmed pictures are blended down to 60 a second, in the
//    finished video's own time, so fast parts blur more and slow parts stay
//    crisp, as a real camera would.
//  - DEPTH. The depth layer says how far away every dot is. Far things are
//    softened and dulled a little, which lifts the fight off the background.
//  - THE GREEN SCREEN. The green screen layer says where the other players
//    are. They are kept sharp whatever the depth says, and for a moment at
//    each kill the map loses its colour while the players keep theirs.
//  - A push in with a shake on a kill, the colours split for the big ones,
//    a flash, a colour grade, darker corners and thin black bars.
//
// THE NEW EDIT (the evening of 12 Dec 2026, after the owner called the first
// one flat and pointed at a real CS2 montage cut to "Beggin'"):
//
//  - THE BEAT. The movie is laid on a grid of beats: the player's own song's
//    (clip_maker_music.inc finds it), or 128 a minute without one. Each clip
//    starts on the first beat of a bar, every kill lands on a beat (the big
//    ones on a bar line), and the gaps between kills are played faster or
//    slower to get them there.
//  - THE SWAP. The song and the game's sound take turns: the song held back
//    under the intro and coming in whole on the first clip (the drop), the
//    song dipping for every shot, muffled in slow motion, stopping dead for
//    the victim's view and coming back on the beat, and carrying the held
//    last kill alone.
//  - THE VICTIM'S VIEW. The end of a multi-kill cuts, for two beats, to the
//    eyes of the player being shot (filmed as a short run of its own).
//  - THE LAYERS where a plain recording cannot go: the intro turning from the
//    depth layer into the picture from near to far with the title standing
//    behind the player, the kill count behind the player, the next clip
//    coming in from far to near along a line of light (depth), or its player
//    and gun first (green screen), and the last kill held with the player
//    cut out of a grey, blurred world and the count behind them.
//
// Research says the commonest fault is too much of all this, so every effect
// is short and only the kills that earn it get the big ones.

namespace {

constexpr double kMovieEndingSeconds = 2.6;
// The movie's working folder: csgo\cs_montage\_movie. The filmed clips and
// their layers are kept there, with a list of them, so the edit can be made
// again with another look without filming again.
const char* const kMovieFolder = "_movie";
const char* const kMovieProjectName = "project.json";
// The folder inside it the finished pieces are made in before they are joined.
const char* const kMovieEditFolder = "edit";
// The player's songs: csgo\cs_montage\_music (copied there when picked).
const char* const kMovieMusicFolder = "_music";
// The filming is always at this many pictures a second: four to each finished
// picture at normal speed, and still one each at a quarter speed.
constexpr int kMovieFilmRate = 240;
// One run of filming holds this much footage at most (the Montage Maker's own
// limits are 60 with a green screen and 300 without); a longer list of kills
// is filmed as several runs, one after another.
constexpr double kMovieRunMatteSeconds = 50.0;
constexpr double kMovieRunSeconds = 240.0;

// How one look differs from another.
struct MovieLook {
    // Seconds of setup kept before a clip's first kill, and after its last.
    double lead = 2.0;
    double tail = 0.9;
    // How slowly a kill is played: a big moment, and a smaller one.
    double slowStrong = 0.4;
    double slowLight = 0.6;
    // The push in on a kill (a part of the picture), by how big the moment is.
    double zoom[3] = {0.0, 0.03, 0.045};
    // The flash on a kill, and the white flash between clips (seconds).
    double flash = 0.05;
    double cutFlash = 0.08;
    // The grade.
    double contrast = 1.06;
    double saturation = 1.12;
    double gammaRed = 1.0;
    double gammaBlue = 1.0;
    // The whole picture's gamma (above 1 lifts the shadows).
    double gamma = 1.0;
    double sharpen = 0.5;
    // Darker corners: empty for none, otherwise ffmpeg's angle.
    const char* vignette = "PI/8";
    // Black bars top and bottom for a picture this wide to its height (0 none).
    double bars = 0.0;
    // How much of the time between two finished pictures the blur covers.
    double shutter = 0.5;
    // Depth: how soft the far background goes (at 1080 high), how much of it,
    // and what is left of its colour and brightness.
    double depthBlur = 4.0;
    double depthStrength = 0.7;
    double depthColour = 0.9;
    double depthLight = 0.96;
    // The green screen: how much colour the map loses at a kill (0 to 1).
    double pop = 0.6;
    // HYPE (17 Dec 2026, look 3): the heavy effects edit. All of these are
    // off (zero) in the other looks.
    bool hype = false;
    // The picture's brightness and push in on every beat of the song after
    // the drop (bigger on the first beat of each bar).
    double beatPump = 0.0;
    double beatZoom = 0.0;
    // The glow round the other players at a kill (needs both layers).
    double glow = 0.0;
    // How much harder the shake on a kill is than in the other looks.
    double shake = 1.0;
};

MovieLook movie_look(int look)
{
    MovieLook out;
    if (look == 1) {
        // CINEMATIC: slower, softer, warmer, with thin black bars.
        out.lead = 2.6;
        out.tail = 1.2;
        out.slowStrong = 0.35;
        out.slowLight = 0.55;
        out.zoom[1] = 0.02;
        out.zoom[2] = 0.035;
        out.flash = 0.03;
        out.cutFlash = 0.0;
        out.contrast = 1.1;
        out.saturation = 1.04;
        out.gammaRed = 1.04;
        out.gammaBlue = 0.95;
        out.sharpen = 0.35;
        out.vignette = "PI/5.5";
        out.bars = 2.0;
        out.shutter = 0.75;
        out.depthBlur = 7.0;
        out.depthStrength = 1.0;
        out.depthColour = 0.8;
        out.depthLight = 0.92;
        out.pop = 0.8;
    } else if (look == 2) {
        // HARD HITTING: quick, bright and loud.
        out.lead = 1.5;
        out.tail = 0.7;
        out.slowStrong = 0.3;
        out.slowLight = 0.5;
        out.zoom[0] = 0.03;
        out.zoom[1] = 0.05;
        out.zoom[2] = 0.075;
        out.flash = 0.12;
        out.cutFlash = 0.12;
        out.contrast = 1.14;
        out.saturation = 1.28;
        out.sharpen = 0.8;
        out.vignette = "PI/6.5";
        out.shutter = 0.75;
        out.depthBlur = 5.0;
        out.depthStrength = 0.85;
        out.depthColour = 0.85;
        out.depthLight = 0.94;
        out.pop = 0.95;
    } else if (look == 3) {
        // HYPE: the heavy effects edit of a hype montage. Every kill hits
        // (a punch in, a hard shake, the colours split, the map drained
        // with the players left in colour, the count behind the player), the
        // picture pumps on the beat of the song, and the other players glow.
        out.lead = 1.5;
        out.tail = 0.7;
        out.slowStrong = 0.3;
        out.slowLight = 0.5;
        // MASTER EDIT (17 Dec 2026): agent A's kill push (the clean look's
        // sizes, 1.2 to 3.9 percent through movie_push) and no shake on the
        // kills; the owner found B's punch and shake too much.
        out.zoom[0] = 0.0;
        out.zoom[1] = 0.03;
        out.zoom[2] = 0.045;
        out.flash = 0.12;
        out.cutFlash = 0.12;
        out.contrast = 1.14;
        out.saturation = 1.3;
        out.gammaBlue = 1.03;
        out.gamma = 1.1;
        out.sharpen = 0.8;
        out.vignette = "PI/6";
        out.shutter = 0.75;
        out.depthBlur = 5.0;
        out.depthStrength = 0.85;
        out.depthColour = 0.8;
        out.depthLight = 0.94;
        out.pop = 1.0;
        out.hype = true;
        out.beatPump = 0.045;
        out.beatZoom = 0.006;
        // MASTER EDIT (17 Dec 2026, after the owner watched rev3): no red
        // glow round visible players (he found the outline on visible
        // players poor); only players hidden in smoke are outlined, by the
        // smoke reveal. The map's negative flash round the players at big
        // kills (the "flash on the outer bit") stays.
        out.glow = 0.0;
        out.shake = 0.5;
    }
    return out;
}

// A number as ffmpeg reads it, whatever the PC's own way of writing numbers.
std::string movie_number(double value, int decimals = 4)
{
    char text[48];
    std::snprintf(text, sizeof(text), "%.*f", decimals, value);
    std::string out = text;
    for (char& c : out) {
        if (c == ',') {
            c = '.';
        }
    }
    return out;
}

bool movie_special(const MovieKill& kill)
{
    return kill.wallbang || kill.smoke || kill.noscope || kill.blind || kill.air;
}

// How big a moment each kill of a clip is: 0 an ordinary kill, 1 worth a
// small slow moment, 2 worth the big one. Research: slow motion is for the
// few kills that earn it, never for every kill.
std::vector<int> movie_kill_weights(const MovieClip& clip, bool lastClip, int look)
{
    std::vector<int> weights(clip.kills.size(), 0);
    for (std::size_t i = 0; i < clip.kills.size(); ++i) {
        const bool lastKill = i + 1 == clip.kills.size();
        int weight = movie_special(clip.kills[i]) ? 1 : 0;
        if (lastKill && (clip.kills.size() >= 3 || clip.versus >= 2 || weight > 0 || lastClip)) {
            weight = 2;
        } else if (lastKill && (look == 2 || clip.kills.size() >= 2)) {
            // The end of a multi-kill earns a small slow moment (12 Dec 2026, evening).
            weight = std::max(weight, 1);
        }
        weights[i] = weight;
    }
    return weights;
}

// What every finished piece of the movie is encoded as. They must all be the
// same, because they are joined as they are, with no second encode.
std::vector<std::string> movie_encode_tail(int frames, const std::string& output)
{
    const std::string length = movie_number(static_cast<double>(std::max(1, frames)) / kMovieRate);
    return {"-frames:v", std::to_string(std::max(1, frames)), "-r", std::to_string(kMovieRate), "-c:v", "libx264",
            "-preset", "medium", "-crf", "15", "-g", std::to_string(kMovieRate / 2), "-pix_fmt", "yuv420p",
            "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv",
            "-c:a", "aac", "-b:a", "320k", "-ar", "48000", "-ac", "2", "-t", length, output};
}

// The colours of a video as plain red, green and blue, and back again. Said
// in full each time, so the colours are never left to be guessed.
const char* const kMovieToRgb = "scale=in_color_matrix=bt709:in_range=tv:out_range=pc,format=gbrp";
const char* const kMovieToYuv = "scale=out_color_matrix=bt709:out_range=tv,format=yuv444p";

// The session: the clips of the movie being filmed now, gathered run by run.
struct MovieSession {
    bool active = false;
    // The last movie's working files are cleared once, by the first run.
    bool cleared = false;
    MontageOptions options;
    std::string player;
    std::filesystem::path parts;
    std::vector<MovieClip> clips;
};
std::mutex g_movieMutex;
MovieSession g_movie;

std::filesystem::path movie_folder_in(const std::filesystem::path& montageFolder)
{
    return montageFolder / kMovieFolder;
}

void movie_keep_awake(bool on)
{
#ifdef _WIN32
    // A movie is left filming for hours, often overnight: the PC must not
    // fall asleep part way. (The screen may still switch itself off.)
    SetThreadExecutionState(on ? (ES_CONTINUOUS | ES_SYSTEM_REQUIRED) : ES_CONTINUOUS);
#else
    (void)on;
#endif
}

}  // namespace

// ---------------------------------------------------------------------------
// The parts that only work things out (all checked by tools/movie_tests.cpp).

// THE SOUND SYNC POINTS (17 Dec 2026). What a frag movie editor lines up
// with the music besides the kills: a sniper's bolt going home after the
// shot (the "AWP cock back"), and a reload's magazine going in. The reader
// gives when each gunshot and reload happened; the footage's own sound then
// pins each one to its real click, found as the sharpest rise in loudness
// in a short window (measured on the owner's Cache footage, 17 Dec 2026: an
// SSG 08's bolt lands 0.9 s after its shot, a rifle's magazine goes in just
// before the reader's "reloaded" moment).
std::vector<std::pair<double, double>> movie_glitches(const std::vector<unsigned char>& pictures, int width, int height,
                                                      double framesPerSecond)
{
    // THE GLITCH FINDER (17 Dec 2026). On the owner's Cache footage the
    // camera jumped to another spot on the map (or into the player's own
    // model) for 10 to 14 pictures about every 0.7 s. A muzzle flash or a
    // turn changes far less of the picture, or does not come back.
    std::vector<std::pair<double, double>> out;
    const std::size_t size = static_cast<std::size_t>(std::max(1, width) * std::max(1, height));
    const long count = static_cast<long>(pictures.size() / size);
    if (count < 4 || framesPerSecond <= 0.0) {
        return out;
    }
    const auto changed = [&](long a, long b) {
        const unsigned char* x = pictures.data() + static_cast<std::size_t>(a) * size;
        const unsigned char* y = pictures.data() + static_cast<std::size_t>(b) * size;
        std::size_t moved = 0;
        for (std::size_t i = 0; i < size; ++i) {
            moved += std::abs(static_cast<int>(x[i]) - static_cast<int>(y[i])) > 40 ? 1 : 0;
        }
        return static_cast<double>(moved) / static_cast<double>(size);
    };
    const long longest = std::max(2L, static_cast<long>(0.07 * framesPerSecond));
    long i = 1;
    while (i < count - 1) {
        long first = -1;
        long after = -1;
        if (changed(i - 1, i) > 0.15) {
            for (long before = i - 1; before >= std::max(0L, i - 3) && first < 0; --before) {
                for (long next = i + 1; next < std::min(count, i + longest + 2) && first < 0; ++next) {
                    const double ends = changed(before, next);
                    if (ends > 0.35) {
                        continue;
                    }
                    double most = 0.0;
                    long clear = 0;
                    const long inside = next - before - 1;
                    for (long r = before + 1; r < next; ++r) {
                        const double apart = std::min(changed(before, r), changed(next, r));
                        most = std::max(most, apart);
                        clear += apart > std::max(0.25, 1.5 * ends) ? 1 : 0;
                    }
                    if (inside > 0 && most > std::max(0.4, 1.6 * ends) && clear >= 0.6 * static_cast<double>(inside)) {
                        first = before + 1;
                        after = next;
                    }
                }
            }
        }
        if (first >= 0) {
            out.push_back({static_cast<double>(first) / framesPerSecond, static_cast<double>(after) / framesPerSecond});
            i = after + 1;
        } else {
            ++i;
        }
    }
    return out;
}

std::vector<MovieSync> movie_sync_points(const MovieClip& clip, const std::vector<float>& mono, int rate)
{
    std::vector<MovieSync> out;
    // How sharply the sound gets louder, every 5 ms (high passed, in dB).
    const int hop = std::max(1, rate / 200);
    std::vector<double> level;
    std::vector<double> rise;
    if (!mono.empty() && rate > 0) {
        const std::size_t frames = mono.size() / static_cast<std::size_t>(hop);
        level.resize(frames, -120.0);
        rise.resize(frames, 0.0);
        float previous = 0.0f;
        for (std::size_t f = 0; f < frames; ++f) {
            double sum = 0.0;
            for (int i = 0; i < hop; ++i) {
                const float sample = mono[f * hop + i];
                const double high = static_cast<double>(sample) - previous;
                previous = sample;
                sum += high * high;
            }
            level[f] = 10.0 * std::log10(sum / hop + 1e-12);
            rise[f] = f > 0 ? std::max(0.0, level[f] - level[f - 1]) : 0.0;
        }
    }
    double loudest = -120.0;
    for (const double l : level) {
        loudest = std::max(loudest, l);
    }
    const double step = static_cast<double>(hop) / std::max(1, rate);
    // The sharpest rise between two seconds of the footage, if it is loud
    // enough to be heard (within `quietest` dB of the loudest), or -1.
    const auto sharpest = [&](double from, double to, double quietest) {
        if (level.empty()) {
            return -1.0;
        }
        const long long a = std::max<long long>(1, static_cast<long long>(std::floor(from / step)));
        const long long b = std::min<long long>(static_cast<long long>(level.size()) - 1, static_cast<long long>(std::ceil(to / step)));
        double best = 4.0;  // at least this sharp, in dB from one 5 ms to the next
        long long at = -1;
        for (long long f = a; f <= b; ++f) {
            if (level[f] < loudest - quietest) {
                continue;
            }
            if (rise[f] > best) {
                best = rise[f];
                at = f;
            }
        }
        return at < 0 ? -1.0 : static_cast<double>(at) * step;
    };
    // THE KILLS, each on its gunshot (the reader's tick is within a few
    // hundredths of a second of it).
    for (std::size_t i = 0; i < clip.kills.size(); ++i) {
        const MovieKill& kill = clip.kills[i];
        if (kill.at < 0.0 || kill.at > clip.seconds) {
            continue;
        }
        MovieSync sync;
        sync.kind = kMovieSyncKill;
        sync.kill = static_cast<int>(i);
        sync.at = kill.at;
        const double shot = sharpest(kill.at - 0.05, kill.at + 0.03, 30.0);
        if (shot >= 0.0) {
            sync.at = shot;
        }
        out.push_back(sync);
    }
    const auto sniper = [](const std::string& weapon) {
        return weapon == "AWP" || weapon == "SSG 08" || weapon == "Scout";
    };
    for (std::size_t i = 0; i < clip.sounds.size(); ++i) {
        const MovieSound& sound = clip.sounds[i];
        if (sound.kind == kMontageSoundShot && sniper(sound.weapon)) {
            // THE BOLT: the clearest click 0.55 to 1.15 s after the shot,
            // unless the gun went off again before then.
            double until = sound.at + 1.15;
            for (std::size_t j = i + 1; j < clip.sounds.size(); ++j) {
                if (clip.sounds[j].kind == kMontageSoundShot) {
                    until = std::min(until, clip.sounds[j].at - 0.05);
                    break;
                }
            }
            const double bolt = sharpest(sound.at + 0.55, until, 26.0);
            if (bolt > 0.0 && bolt < clip.seconds) {
                MovieSync sync;
                sync.kind = kMovieSyncBolt;
                sync.at = bolt;
                out.push_back(sync);
            }
        } else if (sound.kind == kMontageSoundReloaded) {
            // THE MAGAZINE: the clearest click in the 0.4 s before the
            // magazine counts as full again.
            const double mag = sharpest(sound.at - 0.4, sound.at + 0.02, 22.0);
            if (mag > 0.0 && mag < clip.seconds) {
                MovieSync sync;
                sync.kind = kMovieSyncMag;
                sync.at = mag;
                out.push_back(sync);
            }
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const MovieSync& a, const MovieSync& b) { return a.at < b.at; });
    return out;
}

// How good a clip is, for putting the clips in order.
int movie_clip_score(const MovieClip& clip)
{
    int score = 0;
    for (const MovieKill& kill : clip.kills) {
        score += 10 + (kill.headshot ? 3 : 0) + (kill.wallbang ? 6 : 0) + (kill.smoke ? 5 : 0) +
                 (kill.noscope ? 7 : 0) + (kill.blind ? 4 : 0) + (kill.air ? 6 : 0);
    }
    // A multi-kill is worth more than its kills one by one: 2 kills 8 more,
    // 3 kills 20, 4 kills 36, an ace 56.
    const int count = static_cast<int>(clip.kills.size());
    if (count >= 2) {
        score += 2 * (count - 1) * (count + 2);
    }
    // A clutch that was won, by how many they were alone against.
    if (clip.versus >= 1) {
        score += static_cast<int>(std::min<long long>(5, clip.versus)) * 12;
    }
    return score;
}

// The order the clips are shown in, as places in `clips`. 0: the second best
// first (the hook), then the rest from weakest to strongest, the best last. 1:
// as they were filmed.
std::vector<std::size_t> movie_order(const std::vector<MovieClip>& clips, int order)
{
    std::vector<std::size_t> out(clips.size());
    for (std::size_t i = 0; i < clips.size(); ++i) {
        out[i] = i;
    }
    if (order == 1 || clips.size() < 3) {
        if (order != 1 && clips.size() == 2 && movie_clip_score(clips[0]) > movie_clip_score(clips[1])) {
            std::swap(out[0], out[1]);  // the better of two goes last
        }
        return out;
    }
    // Weakest to strongest, clips of the same worth staying in filmed order.
    std::stable_sort(out.begin(), out.end(), [&clips](std::size_t a, std::size_t b) {
        return movie_clip_score(clips[a]) < movie_clip_score(clips[b]);
    });
    // The second best opens the movie; the rest build up to the best.
    const std::size_t second = out[out.size() - 2];
    out.erase(out.end() - 2);
    out.insert(out.begin(), second);
    return out;
}

namespace {

// A movie second rounded to a whole picture of the finished movie.
double movie_frame(double seconds)
{
    return std::round(seconds * kMovieRate) / kMovieRate;
}

// The movie seconds a stretch ends on.
double movie_segment_end(const MovieSegment& segment)
{
    return segment.out + (segment.to - segment.from) / segment.speed;
}

// A clip's kills that are really inside its footage, in order, with how big
// a moment each is.
struct MoviePlannedKill {
    double at = 0.0;
    int weight = 0;
    long long tick = 0;
};

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::vector<MoviePlannedKill> movie_kills_inside(const MovieClip& clip, bool lastClip, int look)
{
    std::vector<MoviePlannedKill> out;
    const std::vector<int> weights = movie_kill_weights(clip, lastClip, look);
    for (std::size_t i = 0; i < clip.kills.size(); ++i) {
        if (clip.kills[i].at >= 0.0 && clip.kills[i].at <= clip.seconds) {
            MoviePlannedKill kill;
            kill.at = clip.kills[i].at;
            kill.weight = weights[i];
            kill.tick = clip.kills[i].tick;
            out.push_back(kill);
        }
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const MoviePlannedKill& a, const MoviePlannedKill& b) { return a.at < b.at; });
    return out;
}

// The victim's view of the kill at this tick, if one was filmed.
std::size_t movie_victim_of(const std::vector<MovieClip>& clips, long long tick)
{
    if (tick <= 0) {
        return clips.size();
    }
    for (std::size_t i = 0; i < clips.size(); ++i) {
        if (clips[i].victim && !clips[i].kills.empty() && clips[i].kills.front().tick == tick &&
            clips[i].kills.front().at > 0.2 && clips[i].seconds > clips[i].kills.front().at) {
            return i;
        }
    }
    return clips.size();
}

}  // namespace

// The footage second shown at a movie second, by a clip's times (the nearest
// stretch when the movie second falls outside them).
double movie_source_at(const std::vector<MovieSegment>& times, double t)
{
    if (times.empty()) {
        return 0.0;
    }
    for (const MovieSegment& segment : times) {
        if (t < segment.out) {
            // Before this stretch (in a cut away, or before the first): the
            // footage waits where this stretch picks it up... unless it is
            // before the very first, which runs on backwards at its speed.
            if (&segment == &times.front()) {
                return std::max(0.0, segment.from - (segment.out - t) * segment.speed);
            }
            return segment.from;
        }
        if (t <= movie_segment_end(segment) + 1e-9) {
            return segment.from + (t - segment.out) * segment.speed;
        }
    }
    // After the last stretch the footage runs on at its own speed.
    return times.back().to + (t - movie_segment_end(times.back()));
}

namespace {

// THE SHAPE OF A STRETCH'S SPEED (17 Dec 2026). A real editor's speed ramp:
// the footage eases down into the big kill and back up after it, instead
// of jumping from one speed to another. Each shape is the speed relative to
// the stretch's average, over the stretch's own share of the movie (u from 0
// to 1); `low` is how slow its slow end is against its fast part.
enum MovieShape { kMovieShapeFlat = 0, kMovieShapeInto = 1, kMovieShapeOutOf = 2, kMovieShapeThrough = 3 };

double movie_ease_between(double a, double b, double x)
{
    if (x <= a) {
        return 0.0;
    }
    if (x >= b) {
        return 1.0;
    }
    const double t = (x - a) / (b - a);
    return t * t * (3.0 - 2.0 * t);
}

double movie_shape_speed(int shape, double u, double low)
{
    double v = 1.0;
    if (shape == kMovieShapeInto || shape == kMovieShapeThrough) {
        v = std::min(v, 1.0 - (1.0 - low) * movie_ease_between(0.4, 1.0, u));
    }
    if (shape == kMovieShapeOutOf || shape == kMovieShapeThrough) {
        v = std::min(v, low + (1.0 - low) * movie_ease_between(0.0, 0.75, u));
    }
    return v;
}

// Never slower than this: the footage is filmed at 240 pictures a second,
// so a quarter speed still has a new picture for every one of the movie's 60.
constexpr double kMovieSlowest = 0.25;
// The speed of the big kill's slow moment against the stretch's fast part.
constexpr double kMovieRampLow = 0.22;

// Adds one stretch of time to the plan of the film.
void movie_add_segment(std::vector<MovieSegment>& times, double from, double to, double speed, double out)
{
    if (to - from < 1e-6 || speed <= 0.0) {
        return;
    }
    if (!times.empty()) {
        MovieSegment& back = times.back();
        if (std::fabs(back.speed - speed) < 1e-4 && std::fabs(back.to - from) < 1e-5 &&
            std::fabs(movie_segment_end(back) - out) < 1e-5) {
            back.to = to;
            return;
        }
    }
    MovieSegment segment;
    segment.from = from;
    segment.to = to;
    segment.speed = speed;
    segment.out = out;
    times.push_back(segment);
}

// Footage seconds srcFrom..srcTo shown over movie seconds outFrom..outTo,
// with the speed shaped: cut into steps of a 30th of a movie second, each
// at one speed, together covering the footage exactly.
void movie_add_shaped(std::vector<MovieSegment>& times, double srcFrom, double srcTo, double outFrom, double outTo,
                      int shape, double low)
{
    const double source = srcTo - srcFrom;
    const double shown = outTo - outFrom;
    if (source <= 1e-6 || shown <= 1e-6) {
        return;
    }
    const double average = source / shown;
    if (shape == kMovieShapeFlat) {
        movie_add_segment(times, srcFrom, srcTo, average, outFrom);
        return;
    }
    const int steps = std::max(2, static_cast<int>(std::lround(shown * 30.0)));
    const double dt = shown / steps;
    std::vector<double> speeds(steps, average);
    // The slow end is made less slow until no step is slower than kMovieSlowest.
    for (double ramp = low; ramp <= 1.0001; ramp += 0.04) {
        double sum = 0.0;
        for (int i = 0; i < steps; ++i) {
            sum += movie_shape_speed(shape, (i + 0.5) / steps, std::min(1.0, ramp));
        }
        const double mean = sum / steps;
        double slowest = 1e9;
        for (int i = 0; i < steps; ++i) {
            speeds[i] = average * movie_shape_speed(shape, (i + 0.5) / steps, std::min(1.0, ramp)) / mean;
            slowest = std::min(slowest, speeds[i]);
        }
        if (slowest >= kMovieSlowest - 1e-9 || average < kMovieSlowest) {
            break;
        }
    }
    double at = srcFrom;
    for (int i = 0; i < steps; ++i) {
        const double next = i + 1 == steps ? srcTo : std::min(srcTo, at + speeds[i] * dt);
        movie_add_segment(times, at, next, std::max(1e-3, (next - at) / dt), outFrom + i * dt);
        at = next;
    }
}

// One round of the player's: the filmed clips of it (a round with kills far
// apart is filmed as several clips), in the order they happened.
struct MovieStory {
    std::vector<std::size_t> parts;
    int kills = 0;
    long long versus = 0;
    int score = 0;
};

// Puts the clips in the order of the story: a strong one first, the best one
// last.
std::vector<MovieStory> movie_stories(const std::vector<MovieClip>& clips, const std::vector<std::size_t>& order, int how)
{
    std::vector<MovieStory> stories;
    std::vector<std::pair<std::string, long long>> keys;
    for (const std::size_t index : order) {
        const MovieClip& clip = clips[index];
        const std::pair<std::string, long long> key(clip.map, clip.round);
        std::size_t at = keys.size();
        if (clip.round > 0) {
            for (std::size_t k = 0; k < keys.size(); ++k) {
                if (keys[k] == key) {
                    at = k;
                }
            }
        }
        if (at == keys.size()) {
            keys.push_back(key);
            stories.push_back(MovieStory());
        }
        stories[at].parts.push_back(index);
    }
    for (MovieStory& story : stories) {
        std::stable_sort(story.parts.begin(), story.parts.end(), [&clips](std::size_t a, std::size_t b) {
            const long long ta = clips[a].kills.empty() ? 0 : clips[a].kills.front().tick;
            const long long tb = clips[b].kills.empty() ? 0 : clips[b].kills.front().tick;
            return ta < tb;
        });
        MovieClip whole;
        for (const std::size_t index : story.parts) {
            whole.kills.insert(whole.kills.end(), clips[index].kills.begin(), clips[index].kills.end());
            story.versus = std::max(story.versus, clips[index].versus);
        }
        whole.versus = story.versus;
        story.kills = static_cast<int>(whole.kills.size());
        story.score = movie_clip_score(whole);
    }
    if (how == 1 || stories.size() < 2) {
        return stories;
    }
    // Weakest to strongest, the second best first as the hook (as movie_order).
    std::stable_sort(stories.begin(), stories.end(),
                     [](const MovieStory& a, const MovieStory& b) { return a.score < b.score; });
    if (stories.size() >= 3) {
        const MovieStory second = stories[stories.size() - 2];
        stories.erase(stories.end() - 2);
        stories.insert(stories.begin(), second);
    }
    return stories;
}

}  // namespace

// THE GAME'S SOUND OF THE WHOLE MOVIE (17 Dec 2026), made here instead of
// by ffmpeg shot by shot: every sample is read from the clip's own sound at
// the footage second its picture shows (movie_source_at), so the sound
// slows and speeds with the picture through the speed ramps, its pitch
// gliding down into a slow kill and back up, with no steps and no clicks.
// `sounds` holds each clip's sound (two channels at `rate`), empty for one
// without; a change between two clips crossfades from one to the other.
std::vector<float> movie_game_sound(const MoviePlan& plan, const std::vector<std::vector<float>>& sounds, int rate,
                                    double seconds)
{
    const std::size_t total = static_cast<std::size_t>(std::max(0.0, seconds) * rate);
    std::vector<float> out(total * 2, 0.0f);
    const auto read = [&](std::size_t clip, double source, float& left, float& right) {
        left = right = 0.0f;
        if (clip >= sounds.size() || sounds[clip].size() < 4) {
            return;
        }
        const std::vector<float>& sound = sounds[clip];
        const double at = source * rate;
        if (at < 0.0) {
            return;
        }
        const std::size_t i = static_cast<std::size_t>(at);
        if (2 * (i + 1) + 1 >= sound.size()) {
            return;
        }
        const float f = static_cast<float>(at - static_cast<double>(i));
        left = sound[2 * i] * (1.0f - f) + sound[2 * (i + 1)] * f;
        right = sound[2 * i + 1] * (1.0f - f) + sound[2 * (i + 1) + 1] * f;
    };
    const double fade = 0.004;  // a short fade at every cut, so no cut clicks
    for (const MovieShot& shot : plan.shots) {
        if (shot.clip >= plan.times.size()) {
            continue;
        }
        const std::size_t from = static_cast<std::size_t>(std::max(0.0, shot.start) * rate);
        const std::size_t to = std::min(total, static_cast<std::size_t>(std::max(0.0, shot.end) * rate));
        for (std::size_t n = from; n < to; ++n) {
            const double t = static_cast<double>(n) / rate;
            float left = 0.0f;
            float right = 0.0f;
            read(shot.clip, movie_source_at(plan.times[shot.clip], t), left, right);
            if (shot.kind == kMovieShotChange && shot.from < plan.times.size() && shot.from != shot.clip) {
                // Across the change: the old clip fading out, the new one in.
                const double u = (t - shot.start) / std::max(1e-6, shot.end - shot.start);
                float oldLeft = 0.0f;
                float oldRight = 0.0f;
                read(shot.from, movie_source_at(plan.times[shot.from], t), oldLeft, oldRight);
                const float in = static_cast<float>(std::sqrt(std::min(1.0, std::max(0.0, u))));
                const float outGain = static_cast<float>(std::sqrt(std::min(1.0, std::max(0.0, 1.0 - u))));
                left = left * in + oldLeft * outGain;
                right = right * in + oldRight * outGain;
            }
            const double edge = std::min(t - shot.start, shot.end - t);
            const float gain = edge < fade ? static_cast<float>(std::max(0.0, edge / fade)) : 1.0f;
            out[2 * n] += left * gain;
            out[2 * n + 1] += right * gain;
        }
    }
    return out;
}

// The plan of the whole movie. `clips` may hold victims' views (victim true)
// besides the clips themselves; `order` names only clips, in the order they are
// shown. `beat` is the song's (seconds a beat, 0.3 to 1.0).
MoviePlan movie_plan(const std::vector<MovieClip>& clips, const std::vector<std::size_t>& orderIn,
                     const MontageOptions& options, double beatIn)
{
    MoviePlan plan;
    plan.hype = movie_look(options.movieLook).hype;
    const double beat = beatIn >= 0.3 && beatIn <= 1.0 ? beatIn : 60.0 / 128.0;
    const double bar = 4.0 * beat;
    plan.beat = beat;
    plan.times.assign(clips.size(), {});
    std::vector<std::size_t> order;
    for (const std::size_t index : orderIn) {
        if (index < clips.size() && !clips[index].victim && clips[index].seconds > 0.2) {
            order.push_back(index);
        }
    }
    if (order.empty()) {
        return plan;
    }
    // THE STORIES (17 Dec 2026): every round is one story however many clips
    // it was filmed as, so a 4K is a 4K and a clutch plays as one clutch,
    // jump cut on the beat where the dead time between its kills was.
    std::vector<std::size_t> filmed = order;
    std::sort(filmed.begin(), filmed.end());
    const std::vector<MovieStory> stories = movie_stories(clips, filmed, options.movieOrder);

    // THE INTRO: about three and a half seconds, a whole number of bars.
    const int introBars = std::max(1, static_cast<int>(std::lround(3.6 / bar)));
    plan.drop = movie_frame(introBars * bar);
    const auto addShot = [&plan](int kind, std::size_t clip, std::size_t from, double start, double end) {
        start = movie_frame(start);
        end = movie_frame(end);
        if (end - start < 0.5 / kMovieRate) {
            return;
        }
        MovieShot shot;
        shot.kind = kind;
        shot.clip = clip;
        shot.from = from;
        shot.start = start;
        shot.end = end;
        plan.shots.push_back(shot);
    };
    const auto addSound = [&plan](int kind, double from, double to) {
        MovieSoundMoment moment;
        moment.kind = kind;
        moment.from = from;
        moment.to = to;
        plan.sound.push_back(moment);
    };
    // The next beat, and the next bar line, at or after a movie second.
    const auto nextBeat = [&plan, beat](double t) {
        return plan.drop + std::ceil((t - plan.drop) / beat - 1e-6) * beat;
    };
    const auto nextBar = [&plan, bar](double t) {
        return plan.drop + std::ceil((t - plan.drop) / bar - 1e-6) * bar;
    };
    const auto onBar = [&plan, bar](double t) {
        const double bars = (t - plan.drop) / bar;
        return std::fabs(bars - std::round(bars)) < 1e-6;
    };
    addSound(kMovieSoundIntro, 0.0, plan.drop);

    double t = plan.drop;  // where the next story starts (a bar line)
    double shotsFrom = plan.drop;  // where its own shots start (after the change into it)
    int movieKills = 0;
    for (std::size_t s = 0; s < stories.size(); ++s) {
        const MovieStory& story = stories[s];
        const bool lastStory = s + 1 == stories.size();
        int storyKill = 0;
        double storyEnd = t;
        std::size_t lastIndex = story.parts.front();
        for (std::size_t p = 0; p < story.parts.size(); ++p) {
            const std::size_t index = story.parts[p];
            lastIndex = index;
            const MovieClip& clip = clips[index];
            const bool firstPart = p == 0;
            const bool lastPart = p + 1 == story.parts.size();
            std::vector<MovieSegment>& times = plan.times[index];
            times.clear();
            // The sync points: the kills always, the bolts and magazines
            // when the speed allowed lets them land on the beat.
            std::vector<MovieSync> syncs = clip.syncs;
            if (plan.hype) {
                // HYPE: no reloading after the last kill. A magazine after a
                // clip's last kill was put on the beat and played out, which
                // is a second or two of nothing; the hype edit cuts on.
                double lastKill = -1.0;
                for (const MovieSync& sync : syncs) {
                    if (sync.kind == kMovieSyncKill) {
                        lastKill = std::max(lastKill, sync.at);
                    }
                }
                syncs.erase(std::remove_if(syncs.begin(), syncs.end(),
                                           [lastKill](const MovieSync& sync) {
                                               return sync.kind == kMovieSyncMag && sync.at > lastKill;
                                           }),
                            syncs.end());
            }
            if (syncs.empty()) {
                for (std::size_t k = 0; k < clip.kills.size(); ++k) {
                    if (clip.kills[k].at >= 0.0 && clip.kills[k].at <= clip.seconds) {
                        MovieSync sync;
                        sync.at = clip.kills[k].at;
                        sync.kind = kMovieSyncKill;
                        sync.kill = static_cast<int>(k);
                        syncs.push_back(sync);
                    }
                }
                std::stable_sort(syncs.begin(), syncs.end(),
                                 [](const MovieSync& a, const MovieSync& b) { return a.at < b.at; });
            }
            std::vector<std::size_t> killAt;
            for (std::size_t k = 0; k < syncs.size(); ++k) {
                if (syncs[k].kind == kMovieSyncKill) {
                    killAt.push_back(k);
                }
            }
            std::vector<std::pair<double, double>> cutAways;
            double partStart = t;
            const double ownShotsFrom = firstPart ? shotsFrom : partStart;
            if (killAt.empty()) {
                // Nothing to cut to: two beats of the clip as it is.
                const double from = std::max(0.0, clip.seconds * 0.5 - beat);
                movie_add_segment(times, from, std::min(clip.seconds, from + 2.0 * beat), 1.0, t);
                addShot(kMovieShotClip, index, index, t, t + 2.0 * beat);
                t += 2.0 * beat;
                storyEnd = t;
                continue;
            }
            const double firstKill = syncs[killAt.front()].at;
            const int partBase = storyKill;  // the story's kills before this clip
            // How big a moment each kill is (see movie_kill_weights): the
            // story's last kill is its big one.
            const auto weightOf = [&](std::size_t k) {
                const int number = partBase + static_cast<int>(std::count_if(
                                                   syncs.begin(), syncs.begin() + static_cast<long>(k) + 1,
                                                   [](const MovieSync& one) { return one.kind == kMovieSyncKill; }));
                const MovieKill& kill = clip.kills[static_cast<std::size_t>(std::max(0, syncs[k].kill))];
                const bool storyLast = number == story.kills;
                if (lastStory && storyLast) {
                    return 2;
                }
                if (storyLast && (story.kills >= 3 || story.versus >= 2 || movie_special(kill))) {
                    return 2;
                }
                if (storyLast && story.kills >= 2) {
                    return 1;
                }
                return movie_special(kill) ? 1 : 0;
            };
            // THE RUN UP: a bar (two beats when there is little footage)
            // before the first kill of the story, two beats before a later
            // clip's first kill; played a little fast.
            // SPEED CHANGES OFF (the player's choice): every part plays at
            // the speed it happened. The first kill of each part is still
            // put on a beat (by where the part starts); the rest fall where
            // they fall, and no bolt or magazine is bent to the music.
            const bool bend = options.movieSpeed;
            int leadBeats = firstPart ? 4 : 2;
            double leadSpeed = bend ? 1.15 : 1.0;
            if (firstKill - 0.05 < leadBeats * beat * 0.8 && leadBeats == 4) {
                leadBeats = 2;
            }
            if (!firstPart && options.movieSpeed && weightOf(killAt.front()) >= 2) {
                // A big kill opening a later clip of the story lands on a bar
                // line: two to five beats of run up, whichever gets it there.
                for (int beats = 2; beats <= 5; ++beats) {
                    if (onBar(partStart + beats * beat)) {
                        leadBeats = beats;
                        break;
                    }
                }
            }
            leadSpeed = std::min(leadSpeed, std::max(0.5, (firstKill - 0.05) / (leadBeats * beat)));
            double srcStart = std::max(0.0, firstKill - leadSpeed * leadBeats * beat);
            if (s == 0 && firstPart) {
                // THE INTRO: the moments before the run up, slowed right down
                // under the title, from the very start of the movie.
                const double introSpeed = std::max(0.05, std::min(0.4, srcStart / plan.drop));
                movie_add_segment(times, srcStart - introSpeed * plan.drop, srcStart, introSpeed, 0.0);
            }
            // Which sync points are used: every kill, and a bolt or a
            // magazine between the run up and the end when the speed it
            // needs is a natural one.
            double cursorSrc = srcStart;
            double cursorOut = partStart;
            int cursorWeight = 0;  // the weight of the kill the cursor stands on (for the ramp out of it)
            std::size_t k = 0;
            // The first kill lands on the lead's last beat.
            const double firstOut = partStart + leadBeats * beat;
            // Any bolt or magazine inside the run up is skipped: the run up
            // is short and steady.
            while (k < syncs.size() && syncs[k].kind != kMovieSyncKill) {
                ++k;
            }
            for (; k < syncs.size(); ++k) {
                const MovieSync& sync = syncs[k];
                const bool kill = sync.kind == kMovieSyncKill;
                const double gap = sync.at - cursorSrc;
                double out = 0.0;
                if (kill && k == killAt.front()) {
                    out = firstOut;
                } else {
                    // How many half beats from the cursor: a kill on a whole
                    // beat (a half one only for two kills in a burst), a bolt
                    // or a magazine on any half beat. The cost likes the
                    // speed near the target and the big kills on a bar line.
                    const int weight = kill ? weightOf(k) : 0;
                    if (!bend) {
                        if (!kill) {
                            continue;
                        }
                        out = cursorOut + gap;
                        goto placed;
                    }
                    double bestCost = 1e9;
                    double best = -1.0;
                    for (int halves = 1; halves <= 24; ++halves) {
                        const double shown = halves * 0.5 * beat;
                        if (kill && halves % 2 == 1 && gap > 0.3) {
                            continue;
                        }
                        const double speed = gap / shown;
                        const double target = kill ? (gap < 0.6 ? 1.0 : 1.35) : 1.1;
                        double cost = std::fabs(std::log(std::max(1e-3, speed) / target));
                        if (kill && (speed < 0.45 || speed > 2.8)) {
                            cost += 2.0;
                        }
                        if (!kill && (speed < 0.6 || speed > 1.9)) {
                            continue;  // not worth bending the footage for
                        }
                        if (!kill && halves % 2 == 1) {
                            cost += 0.15;
                        }
                        if (kill && halves % 2 == 1) {
                            cost += 0.3;
                        }
                        if (weight >= 2 && !onBar(cursorOut + shown)) {
                            cost += lastStory ? 1.5 : 0.8;
                        }
                        if (cost < bestCost) {
                            bestCost = cost;
                            best = shown;
                        }
                    }
                    if (best < 0.0 || (!kill && clip.seconds - sync.at < 0.35)) {
                        continue;  // a bolt or a magazine left as it falls
                    }
                    out = cursorOut + best;
                }
            placed:
                if (gap > 1e-4) {
                    const int weight = kill ? weightOf(k) : 0;
                    const bool into = options.movieSpeed && weight >= 2;
                    const bool outOf = options.movieSpeed && cursorWeight >= 1;
                    const int shape = into && outOf ? kMovieShapeThrough
                                                    : into ? kMovieShapeInto : outOf ? kMovieShapeOutOf : kMovieShapeFlat;
                    movie_add_shaped(times, cursorSrc, sync.at, cursorOut, out, shape, kMovieRampLow);
                    if (into) {
                        addSound(kMovieSoundSlow, cursorOut + 0.6 * (out - cursorOut), out);
                    }
                }
                cursorSrc = sync.at;
                cursorOut = out;
                cursorWeight = 0;
                if (!kill) {
                    continue;
                }
                // A KILL.
                ++storyKill;
                ++movieKills;
                const int weight = weightOf(k);
                cursorWeight = weight;
                MovieKillMark mark;
                mark.clip = index;
                mark.at = out;
                mark.weight = weight;
                mark.number = storyKill;
                mark.of = story.kills;
                mark.kill = sync.kill;
                {
                    const std::size_t which = static_cast<std::size_t>(std::max(0, sync.kill));
                    mark.wallbang = which < clip.kills.size() && clip.kills[which].wallbang;
                }
                plan.kills.push_back(mark);
                addSound(kMovieSoundKill, out, out);
                const bool finalKill = lastStory && lastPart && k == killAt.back();
                if (finalKill) {
                    break;
                }
                // THE VICTIM'S VIEW: the story's last kill, from the eyes of
                // the player who was shot, for two beats after a slow beat.
                const bool storyLast = storyKill == story.kills;
                const bool wanted = options.movieVictims && storyLast && !(lastStory && lastPart);
                const std::size_t victim =
                    wanted ? movie_victim_of(clips, clip.kills[static_cast<std::size_t>(std::max(0, sync.kill))].tick)
                           : clips.size();
                if (victim < clips.size()) {
                    // One slow beat of the kill itself first.
                    const double slowSrc = std::min(clip.seconds, cursorSrc + (bend ? 0.3 : 1.0) * beat);
                    movie_add_shaped(times, cursorSrc, slowSrc, cursorOut, cursorOut + beat, kMovieShapeFlat, 1.0);
                    addSound(kMovieSoundSlow, cursorOut, cursorOut + beat);
                    cursorSrc = slowSrc;
                    cursorOut += beat;
                    const MovieClip& view = clips[victim];
                    const double hit = view.kills.front().at;
                    const double shown = 2.0 * beat;
                    const double to = std::min(view.seconds, hit + 0.15);
                    const double from = bend ? std::max(0.0, hit - 0.55) : std::max(0.0, to - shown);
                    plan.times[victim].clear();
                    movie_add_shaped(plan.times[victim], from, to, cursorOut, cursorOut + shown,
                                     bend ? kMovieShapeInto : kMovieShapeFlat, 0.35);
                    cutAways.push_back({cursorOut, cursorOut + shown});
                    MovieShot shot;
                    shot.kind = kMovieShotVictim;
                    shot.clip = victim;
                    shot.from = index;
                    shot.start = movie_frame(cursorOut);
                    shot.end = movie_frame(cursorOut + shown);
                    plan.shots.push_back(shot);
                    addSound(kMovieSoundVictim, cursorOut, cursorOut + shown);
                    cursorOut += shown;
                    cursorWeight = 0;
                }
            }
            const bool finalPart = lastStory && lastPart;
            if (finalPart) {
                // THE FREEZE on the movie's last kill (a bar), and the end.
                const double kill = cursorOut;
                double from = ownShotsFrom;
                std::sort(cutAways.begin(), cutAways.end());
                for (const auto& away : cutAways) {
                    addShot(kMovieShotClip, index, index, from, away.first);
                    from = away.second;
                }
                addShot(kMovieShotClip, index, index, from, kill);
                MovieShot freeze;
                freeze.kind = kMovieShotFreeze;
                freeze.clip = index;
                freeze.from = index;
                freeze.start = movie_frame(kill);
                freeze.end = movie_frame(kill + bar);
                freeze.count = story.kills;
                plan.shots.push_back(freeze);
                addSound(kMovieSoundFreeze, kill, kill + bar);
                movie_add_segment(times, cursorSrc, std::min(clip.seconds, cursorSrc + 0.3 * bar), 0.3, kill + bar);
                MovieShot outro;
                outro.kind = kMovieShotOutro;
                outro.clip = index;
                outro.from = index;
                outro.start = movie_frame(kill + bar);
                outro.end = movie_frame(kill + 2.0 * bar);
                plan.shots.push_back(outro);
                addSound(kMovieSoundOutro, kill + bar, kill + 2.0 * bar);
                plan.seconds = movie_frame(kill + 2.0 * bar);
                storyEnd = plan.seconds;
                break;
            }
            // THE TAIL after the clip's last sync point. Inside a story: one
            // beat, then a straight cut to the story's next clip. At the end
            // of a story: on to the next bar line (at least a beat, the slow
            // big kill two), where the change to the next story starts.
            double end = nextBeat(cursorOut + beat - 1e-6);
            if (lastPart) {
                const double atLeast = cursorOut + (cursorWeight >= 1 ? 2.0 : 1.0) * beat;
                end = nextBar(atLeast - 1e-6);
                if (end - atLeast > 2.0 * beat + 1e-6) {
                    end = nextBeat(atLeast - 1e-6);
                }
            }
            const double left = std::max(0.0, clip.seconds - cursorSrc);
            if (!bend) {
                // As it was filmed, for a moment, leaving a beat for the change.
                end = movie_frame(cursorOut + std::max(0.3, std::min(left - (lastPart ? beat : 0.0), 1.2)));
            }
            const double shown = end - cursorOut;
            const double want = bend && cursorWeight >= 1 ? 0.45 : 1.0;
            const double source = std::min(left, want * shown);
            movie_add_shaped(times, cursorSrc, cursorSrc + source, cursorOut, end,
                             options.movieSpeed && cursorWeight >= 1 ? kMovieShapeOutOf : kMovieShapeFlat, kMovieRampLow);
            if (source < shown * 0.9 && left < want * shown) {
                // Too little footage left to fill the tail: it is held at its
                // last picture (movie_source_at runs it on), which is rare.
            }
            {
                double from = ownShotsFrom;
                std::sort(cutAways.begin(), cutAways.end());
                for (const auto& away : cutAways) {
                    addShot(kMovieShotClip, index, index, from, away.first);
                    from = away.second;
                }
                addShot(kMovieShotClip, index, index, from, end);
            }
            if (lastPart && !lastStory) {
                // One more beat of this clip under the change into the next story.
                const double src = cursorSrc + source;
                const double more = std::min(std::max(0.0, clip.seconds - src), (bend ? 0.8 : 1.0) * beat);
                movie_add_segment(times, src, src + more, std::max(1e-3, more / beat), end);
            }
            t = end;
            storyEnd = end;
        }
        if (lastStory) {
            break;
        }
        // THE CHANGE: the first beat of the next story's run up, coming in
        // over one more beat of this one.
        const MovieStory& next = stories[s + 1];
        MovieShot change;
        change.kind = kMovieShotChange;
        change.clip = next.parts.front();
        change.from = lastIndex;
        change.start = movie_frame(storyEnd);
        change.end = movie_frame(storyEnd + beat);
        change.style = static_cast<int>(s % 3);
        plan.shots.push_back(change);
        addSound(kMovieSoundChange, storyEnd, storyEnd + beat);
        t = storyEnd;
        shotsFrom = storyEnd + beat;
    }
    if (plan.seconds <= 0.0) {
        plan.seconds = movie_frame(t);
        addSound(kMovieSoundOutro, std::max(plan.drop, t - bar), t);
    }
    // The intro shot first.
    {
        MovieShot intro;
        intro.kind = kMovieShotIntro;
        intro.clip = stories.front().parts.front();
        intro.from = intro.clip;
        intro.start = 0.0;
        intro.end = plan.drop;
        plan.shots.insert(plan.shots.begin(), intro);
    }
    std::stable_sort(plan.shots.begin(), plan.shots.end(),
                     [](const MovieShot& a, const MovieShot& b) { return a.start < b.start; });
    (void)movieKills;
    return plan;
}

namespace {

// FILTER GRAPH PIECES for the shots. Every shot is made in the movie's own
// seconds: a clip's footage (and its layers) are retimed by the clip's
// times, so whatever is drawn on them can be timed in movie seconds.

// The footage second of T (the input's own second, the input starting at
// `from`) laid out as a movie second, by the clip's times.
// The stretch nearest a movie second (for a shot that falls between them).
MovieSegment segment_nearest(const std::vector<MovieSegment>& times, double t)
{
    MovieSegment best = times.front();
    double gap = 1e18;
    for (const MovieSegment& segment : times) {
        const double d = t < segment.out ? segment.out - t : std::max(0.0, t - movie_segment_end(segment));
        if (d < gap) {
            gap = d;
            best = segment;
        }
    }
    return best;
}

// Finds which moment of the clip is on the screen at a moment of the film.
std::string movie_moment(const std::vector<MovieSegment>& times, double from, double start = -1e9, double end = 1e9)
{
    if (times.empty()) {
        return "T";
    }
    // 17 Dec 2026: the speed ramps cut a clip's times into many short
    // stretches, and one long chain of if()s is more than ffmpeg's
    // expressions take. Only the stretches the shot shows are used (with a
    // second to spare either side), as a balanced tree of if()s, so the
    // expression is only as deep as the log of their number.
    std::vector<MovieSegment> used;
    for (const MovieSegment& segment : times) {
        if (movie_segment_end(segment) >= start - 1.0 && segment.out <= end + 1.0) {
            used.push_back(segment);
        }
    }
    if (used.empty()) {
        used.push_back(segment_nearest(times, start));
    }
    const std::string source = "(T+" + movie_number(from) + ")";
    const auto part = [&source](const MovieSegment& segment) {
        return movie_number(segment.out) + "+(" + source + "-" + movie_number(segment.from) + ")/" +
               movie_number(segment.speed);
    };
    std::function<std::string(std::size_t, std::size_t)> tree = [&](std::size_t lo, std::size_t hi) -> std::string {
        if (hi - lo == 1) {
            return part(used[lo]);
        }
        const std::size_t mid = (lo + hi) / 2;
        return "if(lt(" + source + "\\," + movie_number(used[mid].from) + ")\\," + tree(lo, mid) + "\\," + tree(mid, hi) + ")";
    };
    // After the last stretch the footage runs on at its own speed.
    const MovieSegment& last = used.back();
    return "if(lt(" + source + "\\," + movie_number(last.to) + ")\\," + tree(0, used.size()) + "\\," +
           movie_number(movie_segment_end(last)) + "+(" + source + "-" + movie_number(last.to) + "))";
}

// Where a shot's inputs start in a clip's footage: a moment before the
// first second the shot shows, and how long they run.
struct MovieRange {
    double from = 0.0;
    double length = 0.0;
    // Glitches inside it, in seconds of the footage, left out (17 Dec 2026).
    std::vector<std::pair<double, double>> skip;
};

// The stretch of footage one shot uses.
MovieRange movie_range(const MovieClip& clip, const std::vector<MovieSegment>& times, double start, double end)
{
    double low = 1e9;
    double high = -1e9;
    for (double t = start; t <= end + 1e-9; t += std::max(1.0 / kMovieRate, (end - start) / 64.0)) {
        const double source = movie_source_at(times, std::min(t, end));
        low = std::min(low, source);
        high = std::max(high, source);
    }
    MovieRange range;
    // Never past the end of the footage: a shot that runs on beyond it
    // shows its last picture, held.
    range.from = std::max(0.0, std::min(low - 0.1, clip.seconds - 0.4));
    range.length = std::max(0.5, std::min(high + 0.15, clip.seconds + 0.2) - range.from);
    for (const auto& glitch : clip.glitches) {
        if (glitch.second > range.from && glitch.first < range.from + range.length) {
            range.skip.push_back(glitch);
        }
    }
    return range;
}

// CHAMS (18 Dec 2026): the filter that turns the X-ray layer's keys (enemies
// pure red, team mates pure green) into the colours picked for each team
// (#RRGGBB; white if not readable).
std::string movie_chams_mixer(const std::string& enemy, const std::string& team)
{
    const auto part = [](const std::string& hex, int at) {
        if (hex.size() != 7 || hex[0] != '#') {
            return 1.0;
        }
        const std::string two = hex.substr(1 + 2 * at, 2);
        char* end = nullptr;
        const long value = std::strtol(two.c_str(), &end, 16);
        return end && *end == '\0' && value >= 0 && value <= 255 ? value / 255.0 : 1.0;
    };
    return "colorchannelmixer=rr=" + movie_number(part(enemy, 0), 3) + ":rg=" + movie_number(part(team, 0), 3) +
           ":rb=0:gr=" + movie_number(part(enemy, 1), 3) + ":gg=" + movie_number(part(team, 1), 3) +
           ":gb=0:br=" + movie_number(part(enemy, 2), 3) + ":bg=" + movie_number(part(team, 2), 3) + ":bb=0";
}

std::vector<std::string> movie_input(const std::string& file, const MovieRange& range)
{
    return {"-ss", movie_number(range.from, 4), "-t", movie_number(range.length, 4), "-i", file};
}

// A stream of a clip retimed into the movie's seconds and cut to the shot:
// `head` is what is done to it first (in its own pictures), `blend` how many
// of the filmed pictures are blended to each finished one (motion blur).
std::string movie_retimed(const std::string& input, const std::string& head, const std::vector<MovieSegment>& times,
                          const MovieRange& range, int framesPerSecond, int blend, double start, double end,
                          const std::string& label)
{
    const int each = std::max(1, std::min(4, framesPerSecond / kMovieRate));
    // The glitches are dropped before the retiming; the pictures a second
    // below then hold the picture before each one.
    std::string skip;
    for (const auto& glitch : range.skip) {
        skip += (skip.empty() ? "" : "+") + std::string("between(t+") + movie_number(range.from, 4) + "\\," +
                movie_number(glitch.first, 4) + "\\," + movie_number(glitch.second - 1e-4, 4) + ")";
    }
    std::string graph = input + head + (head.empty() ? "" : ",") +
                        (skip.empty() ? std::string() : "select='not(" + skip + ")',") + "setpts='(" +
                        movie_moment(times, range.from, start, end) + ")/TB'";
    if (blend > 1 && each > 1) {
        graph += ",fps=" + std::to_string(kMovieRate * each) + ",tmix=frames=" + std::to_string(std::min(blend, each));
    }
    graph += ",fps=" + std::to_string(kMovieRate) + ",tpad=stop_mode=clone:stop_duration=6,trim=start=" +
             movie_number(start) + ":end=" + movie_number(end) + ",setpts=PTS-STARTPTS" + label + ";";
    return graph;
}

// The players (and the gun) from a green screen layer: everything that is
// not its plain green, a dot in from the edge and softened. (17 Dec 2026:
// the game's green comes out anywhere from about 95 to 210 bright, darker
// on props and towards the top corners, and a sniper's scope is a black
// ring round the lens. So the green is told by green standing well clear of
// red and blue together, at any brightness, and near black counts as the
// background too. `tag` keeps the stream names unique in one shot.)
std::string movie_players_head(double scale, const std::string& tag)
{
    const std::string a = "[" + tag + "ka]";
    const std::string b = "[" + tag + "kb]";
    const std::string m = "[" + tag + "km]";
    const std::string n = "[" + tag + "kn]";
    // Master edit (17 Dec 2026), from agent D: the sky comes out of the
    // green screen layer as plain white, which counted as a player; a dot
    // that is white in all three colours is taken as background too (each
    // colour is made 0 or 255 first, so only all three at 255 give a grey
    // above 245). It made the players-first change clean.
    const std::string w = "[" + tag + "kw]";
    const std::string x = "[" + tag + "kx]";
    return std::string(kMovieToRgb) + ",split=3" + a + b + w + ";" + a +
           "colorchannelmixer=rr=-1:rg=1:rb=-1:gr=-1:gg=1:gb=-1:br=-1:bg=1:bb=-1,format=gray,"
           "lut=y=if(gt(val\\,50)\\,0\\,255)" + m + ";" + b + "format=gray,lut=y=if(lt(val\\,16)\\,0\\,255)" + n + ";" + w +
           "lutrgb=r=if(gt(val\\,212)\\,255\\,0):g=if(gt(val\\,212)\\,255\\,0):b=if(gt(val\\,212)\\,255\\,0),format=gray,"
           "lut=y=if(gt(val\\,245)\\,0\\,255)" + x + ";" + m + n + "blend=all_mode=darken[" + tag + "ky];[" + tag + "ky]" + x +
           "blend=all_mode=darken,erosion,gblur=sigma=" + movie_number(std::max(0.6, 1.2 * scale), 2) + ",format=gbrp";
}

// THE CLEAN MATTE (master edit, 17 Dec 2026, from agent D): the players'
// layer made better by the depth layer. `players` is movie_players_head's
// output, `skyDepth` and `ownDepth` two copies of the same moments' depth
// layer (grey). The sky (as far as the depth goes) is taken out, and the
// holes the green screen layer leaves in the player's own gun are filled
// from the depth: anything right in front of the camera (under 3 of 255,
// about 30 units) and close to the green screen's own outline counts as the
// player too. The matte comes out as `out` (gbrp, white = player).
std::string movie_clean_matte(const std::string& players, const std::string& skyDepth, const std::string& ownDepth,
                              const std::string& tag, int height, const std::string& out)
{
    const std::string grow = movie_number(std::max(2.0, 8.0 * height / 360.0), 2);
    return skyDepth + "lut=y='if(gt(val\\,240)\\,0\\,255)',format=gbrp[" + tag + "sk];" + players + "[" + tag +
           "sk]blend=all_mode=darken,split=2[" + tag + "m1][" + tag + "m2];[" + tag + "m2]format=gray,gblur=sigma=" + grow +
           ",lut=y='if(gt(val\\,12)\\,255\\,0)'[" + tag + "gr];" + ownDepth + "lut=y='if(lt(val\\,3)\\,255\\,0)'[" +
           tag + "ow];[" + tag + "ow][" + tag + "gr]blend=all_mode=darken,format=gbrp[" + tag + "own];[" + tag + "m1][" +
           tag + "own]blend=all_mode=lighten" + out + ";";
}

// THE INK WORLD (master edit, 17 Dec 2026, from agent D, made brighter and
// bolder): a picture `in` (gbrp) as a drawing on near-black ink, its own
// edges as fine white lines, and the outlines of everything against what is
// behind it (the depth layer `depth`, grey, when there is one) as bolder
// strokes. The result is `out`. `tag` keeps the names unique.
std::string movie_ink(const std::string& in, const std::string& depth, const std::string& tag, int height,
                      const std::string& out)
{
    const int rim = std::max(1, static_cast<int>(std::lround(height / 360.0)));
    std::string graph = in + "split=2[" + tag + "i1][" + tag + "i2];[" + tag +
                        "i1]edgedetect=mode=wires:high=0.12:low=0.03,format=gbrp,colorchannelmixer=rr=0.85:gg=0.92:bb=1[" +
                        tag + "ie];[" + tag + "i2]colorchannelmixer=rr=0.05:rg=0.08:rb=0.03:gr=0.05:gg=0.09:gb=0.04:br=0.08:"
                        "bg=0.11:bb=0.09[" + tag + "id];[" + tag + "id][" + tag + "ie]blend=all_mode=screen";
    if (depth.empty()) {
        return graph + out + ";";
    }
    // The strokes are kept off anything near the camera (the player's own
    // gun and hands stay as filmed, with no outline drawn round them).
    graph += "[" + tag + "ia];" + depth + "split=2[" + tag + "d1][" + tag + "d2];[" + tag + "d2]lut=y='if(lt(val\\,14)\\,255\\,0)'";
    for (int i = 0; i < 3 * rim; ++i) {
        graph += ",dilation";
    }
    graph += ",negate[" + tag + "dn];[" + tag + "d1]lut=y='255*sqrt(val/255)',edgedetect=low=0.015:high=0.05";
    for (int i = 0; i < rim; ++i) {
        graph += ",dilation";
    }
    graph += "[" + tag + "dl];[" + tag + "dl][" + tag + "dn]blend=all_mode=multiply,gblur=sigma=" + movie_number(0.6 * rim, 2) +
             ",lut=y='clip(val*1.6\\,0\\,255)',format=gbrp[" + tag + "is];[" + tag + "ia][" + tag +
             "is]blend=all_mode=screen" + out + ";";
    return graph;
}

// THE SMOKE REVEAL'S OWN MATTE (master edit, 17 Dec 2026): from a green
// screen layer, only what is clearly not green (the pale green ghosts of
// props the layer sometimes shows are left out: green clearly above both red
// and blue). Grey, white = a player or the gun.
std::string movie_strict_head(const std::string& tag)
{
    return std::string(kMovieToRgb) + ",split=2[" + tag + "a][" + tag + "b];[" + tag +
           "a]colorchannelmixer=rr=-1:rg=1:rb=0:gr=-1:gg=1:gb=0:br=-1:bg=1:bb=0,format=gray[" + tag + "r];[" + tag +
           "b]colorchannelmixer=rr=0:rg=1:rb=-1:gr=0:gg=1:gb=-1:br=0:bg=1:bb=-1,format=gray[" + tag + "g];[" + tag + "r][" +
           tag + "g]blend=all_mode=darken,lut=y='if(gt(val\\,18)\\,0\\,255)'";
}

// THE SMOKE REVEAL (master edit, 17 Dec 2026): agent A's glow through the
// smokes made clean and deliberate. The green screen layer has no smoke, so
// it still holds an enemy standing in one. The enemy (`strict`, the matte
// above, cut to what the depth layer `depth` says is further than about 160
// game units and nearer than the sky (the green screen layer's sky can come
// out white), and kept well clear of anything near the camera, so the
// player's own gun and flying shells never count) is outlined with a crisp
// neon red line a dot or two wide with a little glow, and filled faintly,
// but only where the footage itself (`footage`, a copy of the plain
// picture) shows nothing there: no edges in the footage round the enemy
// (sobel) means smoke or darkness. A visible enemy is left exactly as
// filmed (after the owner's notes on rev3: the outline is ONLY for players
// behind a smoke). "Shows nothing" is told inside the player's own shape:
// a visible player has edges in the footage (sobel above 12 of 255), a
// player in a smoke has none. Nothing is drawn where the picture is black (outside a
// sniper's scope). `when` (0 to 1, an expression of t) says when it is on; `base` is
// the picture it is drawn on and `out` the result.
std::string movie_reveal(const std::string& base, const std::string& strict, const std::string& depth,
                         const std::string& footage, const std::string& when, const std::string& tag, int width,
                         int height, double length, const std::string& out)
{
    const std::string W = std::to_string(width);
    const std::string H = std::to_string(height);
    const int rim = std::max(1, static_cast<int>(std::lround(height / 360.0)));
    std::string grow;
    for (int i = 0; i < rim; ++i) {
        grow += ",dilation";
    }
    const std::string times_by = "eq=contrast='" + when + "':brightness='(" + when + "-1)/2':eval=frame";
    const std::string quarter = std::to_string(std::max(2, width / 4)) + ":" + std::to_string(std::max(2, height / 4));
    const auto n = [&tag](const char* name) { return "[" + tag + name + "]"; };
    return depth + "split=2" + n("d1") + n("d2") + ";" + n("d1") + "lut=y='if(between(val\\,21\\,238)\\,255\\,0)'" + n("far") + ";" +
           n("d2") + "lut=y='if(gt(val\\,20)\\,0\\,255)',scale=" + quarter +
           ":flags=area,lut=y='if(gt(val\\,0)\\,255\\,0)',dilation,scale=" + W + ":" + H +
           ":flags=bilinear,lut=y='if(gt(val\\,0)\\,0\\,255)'" + n("nn") + ";" + strict + n("far") +
           "blend=all_mode=multiply" + n("e0") + ";" + n("e0") + n("nn") + "blend=all_mode=multiply,split=4" + n("e1") +
           n("e2") + n("e3") + n("e4") + ";" + n("e1") + "null" + grow + n("ed") + ";" + n("ed") + n("e2") +
           "blend=all_mode=subtract,split=2" + n("r1") + n("r3") + ";" + footage +
           "format=gray,split=2" + n("fa") + n("fb") + ";" + n("fa") +
           "sobel=scale=2,lut=y='if(gt(val\\,12)\\,0\\,255)',erosion,gblur=sigma=" + movie_number(1.5 * rim, 2) +
           n("flat") + ";" + n("fb") + "lut=y='clip((val-12)*16\\,0\\,255)',erosion" + n("lit") + ";" + n("e4") + n("flat") +
           "blend=all_mode=multiply,gblur=sigma=" + movie_number(3.0 * rim, 2) + ",lut=y='clip(val*4\\,0\\,255)'" + n("hb") +
           ";" + n("hb") + n("lit") + "blend=all_mode=multiply," + times_by + ",split=3" + n("h1") + n("h2") + n("h3") + ";" + n("r1") + n("h1") +
           "blend=all_mode=multiply,format=gbrp" + n("ring") + ";" + n("r3") + n("h2") +
           "blend=all_mode=multiply,gblur=sigma=" + movie_number(2.5 * rim, 2) +
           ",lut=y='clip(val*2.2\\,0\\,255)',format=gbrp,colorchannelmixer=rr=1:gg=0.19:bb=0.31" + n("glow") + ";" + n("e3") +
           n("h3") + "blend=all_mode=multiply,lut=y='val*0.45',format=gbrp" + n("fill") + ";color=c=0xFF3050:s=" + W + "x" +
           H + ":r=" + std::to_string(kMovieRate) + ":d=" + movie_number(length + 0.5) + ",format=gbrp,split=2" + n("c1") +
           n("c2") + ";" + base + n("c1") + n("fill") + "maskedmerge" + n("f") + ";" + n("f") + n("c2") + n("ring") +
           "maskedmerge" + n("o") + ";" + n("o") + n("glow") + "blend=all_mode=screen" + out + ";";
}

// The sound of a clip over a shot, retimed like its pictures: slow parts
// drop in pitch, fast ones keep theirs.
std::string movie_sound(int input, const std::vector<MovieSegment>& times, const MovieRange& range, double start,
                        double end, const std::string& label, const std::string& tag = "a")
{
    struct Part {
        double from;
        double to;
        double speed;
    };
    std::vector<Part> parts;
    std::vector<MovieSegment> all = times;
    if (!all.empty()) {
        // The footage running on after its last stretch.
        MovieSegment after;
        after.from = all.back().to;
        after.to = all.back().to + 30.0;
        after.speed = 1.0;
        after.out = movie_segment_end(all.back());
        all.push_back(after);
    }
    for (const MovieSegment& segment : all) {
        const double a = std::max(start, segment.out);
        const double b = std::min(end, movie_segment_end(segment));
        if (b - a < 0.5 / kMovieRate) {
            continue;
        }
        Part part;
        part.from = segment.from + (a - segment.out) * segment.speed - range.from;
        part.to = segment.from + (b - segment.out) * segment.speed - range.from;
        part.speed = segment.speed;
        if (part.to > 0.0) {
            part.from = std::max(0.0, part.from);
            parts.push_back(part);
        }
    }
    const double length = end - start;
    // 17 Dec 2026: the movie's game sound is made by the launcher itself now
    // (movie_game_sound), following the speed ramps sample by sample, so a
    // shot carries only a silent track of its length (the speed ramps are
    // cut into hundreds of stretches, far too many to trim here one by one).
    parts.clear();
    std::string graph = "[" + std::to_string(input) + ":a]aresample=48000,aformat=channel_layouts=stereo";
    if (parts.empty()) {
        return graph + ",atrim=duration=0.01,apad=whole_dur=" + movie_number(length) + ",atrim=duration=" +
               movie_number(length) + label + ";";
    }
    graph += parts.size() > 1 ? ",asplit=" + std::to_string(parts.size()) : std::string();
    for (std::size_t i = 0; i < parts.size(); ++i) {
        graph += "[" + tag + "p" + std::to_string(i) + "]";
    }
    graph += ";";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        graph += "[" + tag + "p" + std::to_string(i) + "]atrim=start=" + movie_number(parts[i].from) + ":end=" +
                 movie_number(parts[i].to) + ",asetpts=PTS-STARTPTS";
        if (parts[i].speed < 0.999) {
            graph += ",asetrate=" + std::to_string(std::max(4000, static_cast<int>(std::lround(48000.0 * parts[i].speed)))) +
                     ",aresample=48000";
        } else if (parts[i].speed > 1.001) {
            graph += ",atempo=" + movie_number(std::min(4.0, parts[i].speed), 4);
        }
        graph += "[" + tag + "s" + std::to_string(i) + "];";
    }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        graph += "[" + tag + "s" + std::to_string(i) + "]";
    }
    graph += parts.size() > 1 ? "concat=n=" + std::to_string(parts.size()) + ":v=0:a=1," : std::string("anull,");
    graph += "afade=t=in:st=0:d=0.02,apad=whole_dur=" + movie_number(length) + ",atrim=duration=" +
             movie_number(length) + label + ";";
    return graph;
}

// Smoothly 0 to 1 over a stretch of t, as an ffmpeg expression (commas
// escaped for a filter graph). `slot` is a geq/expression register to use.
std::string movie_ease(const std::string& from, const std::string& length)
{
    return "(st(9\\,clip((T-" + from + ")/" + length + "\\,0\\,1))*0+ld(9)*ld(9)*(3-2*ld(9)))";
}

// A SMOOTH PUSH IN (17 Dec 2026, master edit, from agent A's "Pro clean"
// edit): `zoom` is an expression of t (1 is no push). The picture is scaled
// up to an even size round its middle on every picture and the middle cut
// out, so the push glides with no whole-pixel judder (zoompan steps).
std::string movie_push(const std::string& zoom, int width, int height)
{
    const std::string w = std::to_string(width);
    const std::string h = std::to_string(height);
    return "scale=w='2*round(" + w + "*(" + zoom + ")/2)':h='2*round(" + h + "*(" + zoom +
           ")/2)':eval=frame:flags=bicubic,crop=w=" + w + ":h=" + h + ":x=(iw-ow)/2:y=(ih-oh)/2,format=gbrp";
}

// A CAMERA MOVE (17 Dec 2026, master edit, from agent C's "Cinematic"
// edit): the picture pushed in by `zoom`, moved by `dx`, `dy` (dots) and
// turned by `roll` (radians), all expressions of `on` (the picture's
// number). Done with ffmpeg's perspective filter, which works between the
// dots, so a slow drift glides instead of stepping as zoompan does.
std::string movie_camera(const std::string& zoom, const std::string& dx, const std::string& dy, const std::string& roll)
{
    const std::string hw = "(W/2/(" + zoom + "))";
    const std::string hh = "(H/2/(" + zoom + "))";
    const std::string c = "cos(" + roll + ")";
    const std::string s = "sin(" + roll + ")";
    const auto x = [&](const std::string& ax, const std::string& ay) {
        return "W/2+(" + dx + ")+(" + ax + ")*" + c + "-(" + ay + ")*" + s;
    };
    const auto y = [&](const std::string& ax, const std::string& ay) {
        return "H/2+(" + dy + ")+(" + ax + ")*" + s + "+(" + ay + ")*" + c;
    };
    const std::string l = "-" + hw;
    const std::string r = hw;
    const std::string t = "-" + hh;
    const std::string b = hh;
    const std::string out = "perspective=x0='" + x(l, t) + "':y0='" + y(l, t) + "':x1='" + x(r, t) + "':y1='" + y(r, t) +
                            "':x2='" + x(l, b) + "':y2='" + y(l, b) + "':x3='" + x(r, b) + "':y3='" + y(r, b) +
                            "':interpolation=linear:eval=frame";
    // Commas inside the expressions are escaped for the filter graph.
    std::string escaped;
    for (const char ch : out) {
        if (ch == ',') {
            escaped += "\\,";
        } else {
            escaped += ch;
        }
    }
    return escaped;
}

// THE COUNT WORD'S SIZE (17 Dec 2026, master edit): smaller than before and
// always fitting beside the action, so it never has to sit on the enemy.
// A letter of the hype font is about two thirds as wide as it is tall.
int movie_word_pixels(const std::string& word, int width, int height)
{
    const int letters = std::max(1, static_cast<int>(word.size()));
    const int byHeight = static_cast<int>(height * (letters <= 2 ? 0.25 : 0.16));
    const int byWidth = static_cast<int>(width * 0.40 / (0.66 * letters));
    return std::max(12, std::min(byHeight, byWidth));
}

// Where a count word goes when nothing was measured: to the left of the
// crosshair (the enemy is under the crosshair at the moment of a kill).
constexpr double kMovieWordX = 0.25;
constexpr double kMovieWordY = 0.40;

// The grade, darker corners and bars of the look, and the picture back to
// the movie's colours and size.
std::string movie_finish(const MovieLook& look, const MontageOptions& options, int width, int height,
                         const std::string& brightness, const std::string& pump = std::string())
{
    // HYPE: `pump` (an expression of t, 0 to about 1) lifts the contrast and
    // the colour with the beat and the kills.
    const std::string contrast = pump.empty() ? movie_number(look.contrast, 3)
                                              : "'" + movie_number(look.contrast, 3) + "+0.12*(" + pump + ")'";
    const std::string saturation = pump.empty() ? movie_number(look.saturation, 3)
                                                : "'" + movie_number(look.saturation, 3) + "+0.15*(" + pump + ")'";
    std::string graph = std::string(kMovieToYuv) + ",scale=" + std::to_string(width) + ":" + std::to_string(height) +
                        ":flags=bicubic,eq=contrast=" + contrast + ":saturation=" + saturation +
                        ":gamma=" + movie_number(look.gamma, 3) + ":gamma_r=" + movie_number(look.gammaRed, 3) +
                        ":gamma_b=" + movie_number(look.gammaBlue, 3);
    if (!brightness.empty() || !pump.empty()) {
        graph += ":brightness='" + (brightness.empty() ? std::string("0") : brightness) + "':eval=frame";
    }
    if (look.sharpen > 0.0) {
        graph += ",unsharp=5:5:" + movie_number(look.sharpen, 2) + ":5:5:0";
    }
    if (look.vignette[0] != '\0') {
        graph += std::string(",vignette=angle=") + look.vignette;
    }
    const double wide = look.bars > 0.0 ? (options.hud == 0 ? look.bars : std::min(look.bars, 1.9)) : 2.2;
    const int bar = std::max(0, static_cast<int>((height - width / wide) / 2.0));
    if (bar > 0) {
        graph += ",drawbox=x=0:y=0:w=iw:h=" + std::to_string(bar) + ":color=black:t=fill,drawbox=x=0:y=ih-" +
                 std::to_string(bar) + ":w=iw:h=" + std::to_string(bar) + ":color=black:t=fill";
    }
    return graph;
}

// A word file of a shot (see movie_shot_words).
std::string movie_word_file(std::size_t shot, int which)
{
    return "w_" + std::to_string(shot) + "_" + std::to_string(which) + ".txt";
}

// Words drawn in a shot. `alpha` is an expression of t.
std::string movie_draw(const std::string& file, int size, const std::string& colour, const std::string& x,
                       const std::string& y, const std::string& alpha, int border,
                       const std::string& font = std::string("movie_bold.otf"),
                       const std::string& sizeExpression = std::string())
{
    const std::string fontSize = sizeExpression.empty() ? std::to_string(size) : "'" + sizeExpression + "'";
    std::string draw = "drawtext=fontfile=" + font + ":textfile=" + file + ":fontsize=" + fontSize +
                       ":fontcolor=" + colour + ":x=" + x + ":y=" + y + ":alpha='" + alpha + "'";
    if (border > 0) {
        draw += ":borderw=" + std::to_string(border) + ":bordercolor=black@0.35";
    }
    return draw;
}

// HYPE: words drawn with the hype font (a heavy plain one), centred, at
// a size that is an expression of t, with a red echo to one side.
std::string movie_draw_hype(const std::string& file, const std::string& size, const std::string& colour,
                            const std::string& alpha, int echo, const std::string& x = "(w-text_w)/2",
                            const std::string& y = "(h-text_h)/2")
{
    return "drawtext=fontfile=movie_hype.otf:textfile=" + file + ":fontsize='" + size + "':fontcolor=" + colour +
           ":x='" + x + "':y='" + y + "':alpha='" + alpha + "':shadowcolor=0xFF2448:shadowx=" +
           std::to_string(echo) + ":shadowy=0";
}

// HYPE: 0 to 1, high on each beat of the song (or each `every` beats) after
// the drop and falling away over `decay` seconds. `time` is the shot's own
// seconds as the filter calls them (t, or on/60 in zoompan).
std::string movie_beat_pulse(const MoviePlan& plan, double shotStart, const std::string& time, int every, double decay)
{
    const std::string since = "(" + time + "+" + movie_number(shotStart - plan.drop) + ")";
    return "(gte(" + since + "\\,0)*exp(-mod(" + since + "+0.001\\," + movie_number(every * plan.beat) + ")/" +
           movie_number(decay, 3) + "))";
}

// HYPE: THE FREEZE. The kill's own picture held, its colour drained and
// cold, the count ("4K") slamming in huge with a red echo and what it was
// ("QUAD KILL") under it, the colours split and the picture shaking as it
// lands, then settling into a slow push in.
std::string movie_hype_freeze(int input, const std::string& hold, std::size_t index, const MovieLook& look,
                              const MontageOptions& options, int width, int height, int frames, double scale)
{
    const int size = static_cast<int>(height * 0.46);
    const int line = std::max(12, static_cast<int>(height * 0.09));
    const int split = std::max(2, static_cast<int>(24.0 * scale));
    const std::string shake = movie_number(14.0 * scale * look.shake, 2);
    return "[" + std::to_string(input) + ":v]" + kMovieToRgb + hold + "," + kMovieToYuv +
           ",eq=saturation=0.25:brightness=-0.08:contrast=1.15:gamma_b=1.25:gamma_r=0.92," + kMovieToRgb + "," +
           "drawtext=fontfile=movie_hype.otf:textfile=" + movie_word_file(index, 0) + ":fontsize='" +
           std::to_string(size) + "*(1+0.45*exp(-t/0.06))':fontcolor=white:x=(w-text_w)/2:y=h*0.52-text_h:"
           "shadowcolor=0xFF2448:shadowx=" + std::to_string(std::max(2, static_cast<int>(width * 0.01))) +
           ":shadowy=0,drawtext=fontfile=movie_hype.otf:textfile=" + movie_word_file(index, 1) + ":fontsize=" +
           std::to_string(line) + ":fontcolor=0xFF3355:borderw=" + std::to_string(std::max(1, static_cast<int>(height * 0.004))) +
           ":bordercolor=black@0.6:x=(w-text_w)/2:y=h*0.56:alpha='min(1\\,max(0\\,(t-0.15)/0.08))'," +
           "rgbashift=rh=-" + std::to_string(split) + ":bh=" + std::to_string(split) + ":enable='lt(t\\,0.05)'," +
           "rgbashift=rh=-" + std::to_string(split / 2) + ":bh=" + std::to_string(split / 2) +
           ":enable='between(t\\,0.05\\,0.12)',zoompan=z='1.0+0.08*exp(-on/8)+0.05*on/" + std::to_string(frames) +
           "':x='iw/2-(iw/zoom/2)+" + shake + "*exp(-on/7)*sin(on*2.3)':y='ih/2-(ih/zoom/2)+" + shake +
           "*0.6*exp(-on/7)*cos(on*1.9)':d=1:s=" + std::to_string(width) + "x" + std::to_string(height) +
           ":fps=" + std::to_string(kMovieRate) + "," + movie_finish(look, options, width, height, "0.7*exp(-t/0.07)") +
           ",format=yuv420p[v];";
}

// HYPE: how many beats between the small pumps. A fast song (drum and bass
// at 175 a minute) is felt at half speed, and a pump on every one of its
// beats was a flicker, so it pumps every second beat.
int movie_pump_every(const MoviePlan& plan)
{
    return plan.beat < 0.38 ? 2 : 1;
}

std::string movie_count_word(int count)
{
    switch (count) {
    case 1:
        return "1K";
    case 5:
        return "ACE";
    default:
        return std::to_string(std::max(1, count)) + "K";
    }
}

// HYPE: the word for a kill, drawn behind the player: its number in a
// multi-kill ("1", "2", then "3K" on the last), or for a kill alone what
// made it special ("WALLBANG", "NO SCOPE"...), or "ONE TAP" for a headshot.
// Empty for an ordinary kill alone.
std::string movie_kill_word(const MovieKillMark& mark, const std::vector<MovieClip>& clips, bool hype)
{
    if (!hype) {
        return mark.of >= 2 && mark.number == mark.of ? movie_count_word(mark.of) : std::string();
    }
    if (mark.of >= 2) {
        return mark.number == mark.of ? movie_count_word(mark.of) : std::to_string(mark.number);
    }
    if (mark.clip >= clips.size() || mark.kill < 0 ||
        static_cast<std::size_t>(mark.kill) >= clips[mark.clip].kills.size()) {
        return std::string();
    }
    const MovieKill& kill = clips[mark.clip].kills[static_cast<std::size_t>(mark.kill)];
    if (kill.noscope) {
        return "NO SCOPE";
    }
    if (kill.wallbang) {
        return "WALLBANG";
    }
    if (kill.smoke) {
        return "THRU SMOKE";
    }
    if (kill.air) {
        return "MID AIR";
    }
    if (kill.blind) {
        return "BLIND";
    }
    if (kill.headshot) {
        return "ONE TAP";
    }
    return std::string();
}

}  // namespace

// The words a shot draws, as file name and text: written beside it first.
std::vector<std::pair<std::string, std::string>> movie_shot_words(const MoviePlan& plan, std::size_t index,
                                                                  const std::vector<MovieClip>& clips,
                                                                  const MontageOptions& options,
                                                                  const std::string& player)
{
    std::vector<std::pair<std::string, std::string>> out;
    if (index >= plan.shots.size()) {
        return out;
    }
    const MovieShot& shot = plan.shots[index];
    const auto upper = [](std::string text) {
        for (char& c : text) {
            if (c >= 'a' && c <= 'z') {
                c = static_cast<char>(c - 'a' + 'A');
            }
        }
        return text;
    };
    const auto plain = [](const std::string& text) {
        // One line of ordinary letters, nothing a word file could not hold.
        std::string kept;
        for (const char c : text) {
            if (static_cast<unsigned char>(c) >= 32 && c != 127 && kept.size() < 60) {
                kept.push_back(c);
            }
        }
        return kept;
    };
    if (shot.kind == kMovieShotIntro) {
        const std::string title = plain(options.movieTitle.empty() ? player : options.movieTitle);
        out.push_back({movie_word_file(index, 0), upper(title.empty() ? std::string("FRAG MOVIE") : title)});
        std::string map;
        if (shot.clip < clips.size()) {
            map = clips[shot.clip].map;
            if (map.rfind("de_", 0) == 0) {
                map = map.substr(3);
            }
        }
        out.push_back({movie_word_file(index, 1),
                       options.movieEnding ? std::string("A CS:GO PROJECT FRAG MOVIE") : upper(plain(map))});
    } else if (shot.kind == kMovieShotClip) {
        // 17 Dec 2026: no number on every kill any more (it looked cheap);
        // only the end of a multi-kill says what it was, "3K", behind the
        // player for a moment.
        const bool hype = movie_look(options.movieLook).hype;
        for (const MovieKillMark& kill : plan.kills) {
            const std::string word = kill.clip == shot.clip ? movie_kill_word(kill, clips, hype) : std::string();
            if (!word.empty()) {
                out.push_back({movie_word_file(index, kill.number), word});
            }
        }
    } else if (shot.kind == kMovieShotFreeze) {
        out.push_back({movie_word_file(index, 0), movie_count_word(shot.count)});
        std::string line;
        long long versus = shot.clip < clips.size() ? clips[shot.clip].versus : 0;
        switch (shot.count) {
        case 1:
            line = "ONE TAP";
            break;
        case 2:
            line = "DOUBLE KILL";
            break;
        case 3:
            line = "TRIPLE KILL";
            break;
        case 4:
            line = "QUAD KILL";
            break;
        default:
            line = "THE WHOLE TEAM";
            break;
        }
        if (versus >= 2) {
            line = "1V" + std::to_string(versus) + " CLUTCH";
        }
        out.push_back({movie_word_file(index, 1), line});
    } else if (shot.kind == kMovieShotOutro) {
        out.push_back({movie_word_file(index, 0), "FILMED WITH THE"});
        out.push_back({movie_word_file(index, 1), "CS:GO PROJECT MONTAGE MAKER"});
    }
    return out;
}

// What ffmpeg is asked to do to make one shot, run in the edit folder (the
// clips' files named as `clips` has them, relative to it, with the font
// movie_bold.otf and the shot's words in shot_<n>_*.txt beside it). `level` 0
// uses every layer, 1 the footage alone, still edited, 2 cuts only.
std::vector<std::string> movie_shot_arguments(const MoviePlan& plan, std::size_t index,
                                              const std::vector<MovieClip>& clips, const MontageOptions& options,
                                              int level, const std::string& output)
{
    if (index >= plan.shots.size()) {
        return {};
    }
    const MovieShot& shot = plan.shots[index];
    const MovieClip& clip = clips[std::min(shot.clip, clips.size() - 1)];
    const std::vector<MovieSegment>& times = plan.times[std::min(shot.clip, plan.times.size() - 1)];
    const MovieLook look = movie_look(options.movieLook);
    const int width = std::max(2, clip.width) / 2 * 2;
    const int height = std::max(2, clip.height) / 2 * 2;
    const double scale = static_cast<double>(height) / 1080.0;
    const double length = shot.end - shot.start;
    const int frames = std::max(1, static_cast<int>(std::lround(length * kMovieRate)));
    const std::string D = movie_number(length);
    const bool layers = level == 0;
    const bool finish = level <= 1;
    const int blend = finish ? std::max(1, static_cast<int>(std::lround(4 * look.shutter))) : 1;
    const bool hasDepth = layers && options.movieDepth && options.hud != 2 && !clip.depth.empty();
    const bool hasPlayers = layers && options.moviePlayers && !clip.green.empty();
    const int big = std::max(24, static_cast<int>(height * 0.42));
    const int countSize = std::max(20, static_cast<int>(height * 0.30));
    // The title as big as fits across the picture (17 Dec 2026: a long name
    // ran off both sides): a letter of the movie's heavy font is about two
    // thirds as wide as it is tall.
    const std::string titleText = options.movieTitle;
    const int titleLetters = std::max(6, static_cast<int>(titleText.size()));
    const int title = std::max(20, std::min(static_cast<int>(height * 0.16),
                                            static_cast<int>(width * 0.84 / (0.68 * titleLetters))));
    const int smallText = std::max(12, static_cast<int>(height * 0.034));

    std::vector<std::string> arguments = {"-y", "-loglevel", "error"};
    std::string graph;
    int inputs = 0;
    const auto add = [&arguments, &inputs](const std::vector<std::string>& more) {
        arguments.insert(arguments.end(), more.begin(), more.end());
        return inputs++;
    };
    std::string brightness;  // the flashes, an expression of t
    std::string hypePump;    // HYPE: the contrast and colour lift, an expression of t
    double introSlam = -1.0; // HYPE: when the intro's title slams in (seconds into the shot)

    if (shot.kind == kMovieShotFreeze) {
        // THE FREEZE: the kill's own picture held for a bar, its colour mostly
        // drained, with the count and what it was ("QUAD KILL") on top.
        double at = std::min(clip.seconds - 0.05, movie_source_at(times, shot.start));
        for (const auto& glitch : clip.glitches) {
            if (at >= glitch.first - 1e-6 && at < glitch.second) {
                at = std::max(0.0, glitch.first - 1.0 / std::max(1, clip.framesPerSecond));
            }
        }
        MovieRange range;
        range.from = std::max(0.0, at);
        range.length = 0.25;
        const int f = add(movie_input(clip.footage, range));
        const std::string hold = ",trim=end_frame=1,setpts=PTS-STARTPTS,loop=loop=-1:size=1:start=0,setpts=N/" +
                                 std::to_string(kMovieRate) + "/TB,fps=" + std::to_string(kMovieRate) +
                                 ",trim=duration=" + D;
        // 17 Dec 2026: the held picture itself, its colour mostly drained,
        // with the count on top. The player was kept in colour through the
        // green screen layer before, but that layer is filmed in a separate
        // run and the gun in it is not always in quite the same place, so the
        // outline drawn round it was wrong (the owner's M4 freeze).
        if (look.hype && hasDepth) {
            // MASTER EDIT (17 Dec 2026): THE INK FREEZE, agent D's freeze
            // dissolve with B's count slam. The held kill is shown plainly
            // first (0.35 s, so the kill itself reads). Then a front runs
            // through the held picture's depth from the far wall to the gun,
            // a stroke of light on it, and everything behind the front turns
            // into the ink drawing (movie_ink: bolder and brighter than D's)
            // while the players and the gun stay in colour (agent D's clean
            // matte, grown and feathered, so a gun a few dots off never
            // shows an outline). The count slams in as the front starts,
            // beside the action where movie_make measured room for it, with
            // "QUAD KILL" under it. The still picture moves like a camera: the
            // depth pushes near things out more than far ones (D's dolly,
            // displace), and a smooth push in (A's) runs under it all.
            const int d = add(movie_input(clip.depth, range));
            const int g = hasPlayers ? add(movie_input(clip.green, range)) : -1;
            const std::string W = std::to_string(width);
            const std::string H = std::to_string(height);
            const std::string front = "(1.05-1.08*clip((T-0.35)/0.7\\,0\\,1))";
            graph += "[" + std::to_string(f) + ":v]" + kMovieToRgb + hold + (g >= 0 ? ",split=3[zr][zi][zf];" : ",split=2[zr][zi];");
            graph += "[" + std::to_string(d) + ":v]format=gray" + hold + (g >= 0 ? ",split=5[zd1][zd2][zd3][zd4][zd5];"
                                                                                : ",split=4[zd1][zd2][zd3][zd4];");
            graph += movie_ink("[zi]", "[zd4]", "zk", height, "[zink]");
            graph += "[zd2]lut=y='255*sqrt(val/255)',split=2[zq1][zq2];[zq1]scale=320:180,geq=lum='255*clip((p(X\\,Y)/255-" +
                     front + ")/0.05\\,0\\,1)',scale=" + W + ":" + H + ":flags=bilinear,split=2[zfar][zfe];"
                     "[zfe]sobel=scale=3,gblur=sigma=" + movie_number(std::max(0.8, 4.5 * scale), 2) +
                     ",eq=brightness='min(0\\,(0.87-t)*4)':eval=frame,format=gbrp,colorchannelmixer=rr=1:gg=0.88:bb=0.7[zglow];";
            if (g >= 0) {
                graph += "[" + std::to_string(g) + ":v]split=2[zg1][zg2];[zg1]" + movie_players_head(scale, "z") + hold +
                         "[zp0];[zg2]" + movie_strict_head("zs") + hold + "[zsq];" +
                         movie_clean_matte("[zp0]", "[zd1]", "[zd3]", "zc", height, "[zp1]") +
                         "[zp1]format=gray,dilation,dilation,gblur=sigma=" + movie_number(std::max(1.0, 4.0 * scale), 2) +
                         ",negate[znk];[zfar][znk]blend=all_mode=multiply,format=gbrp[zwm];";
            } else {
                graph += "[zd1]nullsink;[zd3]nullsink;[zfar]format=gbrp[zwm];";
            }
            graph += "[zr][zink][zwm]maskedmerge[zm];[zm][zglow]blend=all_mode=screen" +
                     std::string(g >= 0 ? "[zc0];" : "[zc];");
            if (g >= 0) {
                // The smoke reveal carries on through the freeze, so an enemy
                // killed inside a smoke stays seen on the held picture.
                graph += movie_reveal("[zc0]", "[zsq]", "[zd5]", "[zf]", "1", "zv", width, height, length, "[zc]");
            }
            const std::string closeness = "(1-p(X\\,Y)/255)";
            const std::string grow = "0.06*T/" + D;
            const std::string drift = movie_number(10.0 * width / 640.0, 2) + "*(T/" + D + "-0.5)";
            graph += "[zq2]scale=160:90,split=2[zxa][zya];[zxa]geq=lum='clip(128-(X*" + movie_number(width / 160.0, 4) +
                     "-" + std::to_string(width / 2) + ")*" + grow + "*" + closeness + "+" + drift + "*" + closeness +
                     "\\,0\\,255)',scale=" + W + ":" + H + ":flags=bilinear,format=gbrp[zxm];[zya]geq=lum='clip(128-(Y*" +
                     movie_number(height / 90.0, 4) + "-" + std::to_string(height / 2) + ")*" + grow + "*" + closeness +
                     "\\,0\\,255)',scale=" + W + ":" + H + ":flags=bilinear,format=gbrp[zym];"
                     "[zc][zxm][zym]displace=edge=smear[zdl];";
            // The count: where movie_make found room beside the final kill.
            double cx = kMovieWordX;
            double cy = kMovieWordY;
            for (const MovieKillMark& kill : plan.kills) {
                if (kill.clip == shot.clip && std::fabs(kill.at - shot.start) < 0.05 && kill.wordX >= 0.0) {
                    cx = kill.wordX;
                    cy = kill.wordY;
                }
            }
            const int size = static_cast<int>(height * 0.30);
            const int line = std::max(12, static_cast<int>(height * 0.075));
            const std::string margin = std::to_string(std::max(4, width / 80));
            const std::string x = "max(" + margin + "\\,min(w-text_w-" + margin + "\\," + movie_number(cx, 3) + "*w-text_w/2))";
            const std::string y = "max(" + margin + "\\,min(h-text_h-" + margin + "\\," + movie_number(cy, 3) + "*h-text_h*0.7))";
            const std::string lineX = "max(" + margin + "\\,min(w-text_w-" + margin + "\\," + movie_number(cx, 3) + "*w-text_w/2))";
            const std::string lineY = "max(" + margin + "\\,min(h-text_h-" + margin + "\\," + movie_number(cy, 3) + "*h+" +
                                      std::to_string(static_cast<int>(size * 0.42)) + "))";
            const int split = std::max(2, static_cast<int>(16.0 * scale));
            graph += "[zdl]drawtext=fontfile=movie_hype.otf:textfile=" + movie_word_file(index, 0) + ":fontsize='" +
                     std::to_string(size) + "*(1+0.35*exp(-max(0\\,t-0.35)/0.06))':fontcolor=white:x='" + x + "':y='" + y +
                     "':alpha='gte(t\\,0.35)':shadowcolor=0xFF2448:shadowx=" +
                     std::to_string(std::max(2, static_cast<int>(width * 0.008))) +
                     ":shadowy=0,drawtext=fontfile=movie_hype.otf:textfile=" + movie_word_file(index, 1) + ":fontsize=" +
                     std::to_string(line) + ":fontcolor=0xFF3355:borderw=" +
                     std::to_string(std::max(1, static_cast<int>(height * 0.004))) + ":bordercolor=black@0.6:x='" + lineX +
                     "':y='" + lineY + "':alpha='min(1\\,max(0\\,(t-0.5)/0.08))',rgbashift=rh=-" + std::to_string(split) +
                     ":bh=" + std::to_string(split) + ":enable='between(t\\,0.35\\,0.384)'," +
                     movie_push("1+0.05*t/" + D, width, height) + "," +
                     movie_finish(look, options, width, height,
                                  "0.45*exp(-t/0.05)+0.25*gte(t\\,0.35)*exp(-(t-0.35)/0.06)") +
                     ",format=yuv420p[v];";
        } else if (look.hype) {
            graph += movie_hype_freeze(f, hold, index, look, options, width, height, frames, scale);
        } else {
        graph += "[" + std::to_string(f) + ":v]" + kMovieToRgb + hold + "," + kMovieToYuv +
                 ",eq=saturation=0.45:brightness=-0.06:contrast=1.1," + kMovieToRgb + "," +
                 movie_draw(movie_word_file(index, 0), big, "white", "w*0.07", "h*0.60-text_h", "min(1\\,t/0.06)",
                            std::max(2, static_cast<int>(height * 0.004))) +
                 "[frz];";
        std::string base = "[frz]";
        graph += base + movie_draw(movie_word_file(index, 1), smallText * 2, "0xFFC46E", "w*0.075", "h*0.62",
                                   "min(1\\,max(0\\,(t-0.2)/0.3))", std::max(2, static_cast<int>(height * 0.003))) +
                 ",zoompan=z='1+0.05*on/" + std::to_string(frames) + "':x='iw/2-(iw/zoom/2)':y='ih/2-(ih/zoom/2)':d=1:s=" +
                 std::to_string(width) + "x" + std::to_string(height) + ":fps=" + std::to_string(kMovieRate) + "," +
                 movie_finish(look, options, width, height, "0.6*exp(-t/0.08)") + ",format=yuv420p[v];";
        }
        const int silent = add({"-f", "lavfi", "-t", movie_number(length + 0.5), "-i", "anullsrc=r=48000:cl=stereo"});
        graph += "[" + std::to_string(silent) + ":a]atrim=duration=" + D + "[a]";
    } else if (shot.kind == kMovieShotChange) {
        // THE CHANGE between two clips, one beat long.
        const MovieClip& before = clips[std::min(shot.from, clips.size() - 1)];
        const std::vector<MovieSegment>& beforeTimes = plan.times[std::min(shot.from, plan.times.size() - 1)];
        const MovieRange rangeA = movie_range(before, beforeTimes, shot.start, shot.end);
        const MovieRange rangeB = movie_range(clip, times, shot.start, shot.end);
        const int a = add(movie_input(before.footage, rangeA));
        const int b = add(movie_input(clip.footage, rangeB));
        graph += movie_retimed("[" + std::to_string(a) + ":v]", kMovieToRgb, beforeTimes, rangeA,
                               before.framesPerSecond, blend, shot.start, shot.end, "[ca]");
        graph += movie_retimed("[" + std::to_string(b) + ":v]", kMovieToRgb, times, rangeB, clip.framesPerSecond, blend,
                               shot.start, shot.end, "[cb]");
        const std::string half = movie_number(length / 2.0);
        int style = shot.style;
        if (style == 0 && !hasDepth) {
            style = 2;
        }
        if (style == 1 && !hasPlayers) {
            style = 2;
        }
        if (style == 0) {
            // THE DEPTH WIPE: the next clip comes in from far to near, with
            // a line of light where it is arriving.
            const int d = add(movie_input(clip.depth, rangeB));
            graph += movie_retimed("[" + std::to_string(d) + ":v]", "scale=480:270,format=gray", times, rangeB,
                                   clip.framesPerSecond, 1, shot.start, shot.end, "[cd]");
            const std::string edge = "(1.05-1.2*" + movie_ease("0", D) + ")";
            graph += "[cd]split=2[cd1][cd2];[cd1]geq=lum='255*clip((p(X\\,Y)/255-" + edge +
                     ")/0.07\\,0\\,1)',scale=" + std::to_string(width) + ":" + std::to_string(height) +
                     ":flags=bilinear,format=gbrp[cm];[cd2]geq=lum='255*max(0\\,1-abs(p(X\\,Y)/255-" + edge +
                     ")/0.025)',scale=" + std::to_string(width) + ":" + std::to_string(height) +
                     ":flags=bilinear,format=gbrp,colorchannelmixer=rr=0.75:gg=0.9:bb=1[glow];"
                     "[ca][cb][cm]maskedmerge[cw];[cw][glow]blend=all_mode=screen[cx];";
        } else if (style == 1) {
            // THE PLAYERS FIRST: the next clip's player and gun come in over
            // this one, then the rest of it follows on the half beat.
            const int g = add(movie_input(clip.green, rangeB));
            graph += movie_retimed("[" + std::to_string(g) + ":v]", movie_players_head(scale, "c"), times, rangeB,
                                   clip.framesPerSecond, 1, shot.start, shot.end, "[cp]");
            graph += "[ca]eq=brightness=-0.12:saturation=0.6[cad];[cb]split=2[cb1][cb2];[cad][cb1][cp]maskedmerge[cpm];"
                     "[cpm][cb2]blend=all_expr='if(lt(T\\," + half + ")\\,A\\,B)'[cx];";
            brightness = "0.45*gte(t\\," + half + ")*exp(-(t-" + half + ")/0.07)";
        } else if (look.hype) {
            // HYPE: THE SPIN. This clip twists away and pushes in faster and
            // faster; on the half beat the next one comes out of the same
            // twist the other way and settles, smeared by blending each
            // picture with the two before it. The push in always covers the
            // corners the twist would leave empty (16:9 at 25 degrees needs
            // 1.66 times; it is 1.8 by then).
            const std::string halfFrames = std::to_string(std::max(1, frames / 2));
            graph += "[ca]rotate=a='0.44*pow(min(1\\,t/" + half + ")\\,2)':c=black,zoompan=z='1+0.8*min(1\\,on/" +
                     halfFrames + ")':x='iw/2-(iw/zoom/2)':y='ih/2-(ih/zoom/2)':d=1:s=" + std::to_string(width) + "x" +
                     std::to_string(height) + ":fps=" + std::to_string(kMovieRate) +
                     ",format=gbrp[caz];[cb]rotate=a='-0.44*pow(max(0\\,1-(t-" + half + ")/" + half +
                     ")\\,2)':c=black,zoompan=z='1+0.8*max(0\\,1-(on-" + halfFrames + ")/" + halfFrames +
                     ")':x='iw/2-(iw/zoom/2)':y='ih/2-(ih/zoom/2)':d=1:s=" + std::to_string(width) + "x" +
                     std::to_string(height) + ":fps=" + std::to_string(kMovieRate) +
                     ",format=gbrp[cbz];[caz][cbz]blend=all_expr='if(lt(T\\," + half + ")\\,A\\,B)',tmix=frames=3[cx];";
            brightness = "0.4*gte(t\\," + half + ")*exp(-(t-" + half + ")/0.06)";
        } else {
            // THE PUSH THROUGH: into this clip, out of the next.
            graph += "[ca]zoompan=z='1+0.5*pow(on/" + std::to_string(frames) + "\\,2)':x='iw/2-(iw/zoom/2)':y='ih/2-(ih/zoom/2)':d=1:s=" +
                     std::to_string(width) + "x" + std::to_string(height) + ":fps=" + std::to_string(kMovieRate) +
                     ",format=gbrp[caz];[cb]zoompan=z='1.3-0.3*min(1\\,on/" + std::to_string(frames) +
                     ")':x='iw/2-(iw/zoom/2)':y='ih/2-(ih/zoom/2)':d=1:s=" + std::to_string(width) + "x" +
                     std::to_string(height) + ":fps=" + std::to_string(kMovieRate) +
                     ",format=gbrp[cbz];[caz][cbz]blend=all_expr='if(lt(T\\," + half + ")\\,A\\,B)'[cx];";
            brightness = "0.5*gte(t\\," + half + ")*exp(-(t-" + half + ")/0.08)";
        }
        std::string changePump;
        if (look.hype) {
            // HYPE: every change splits the colours hard across its cut, and
            // pumps with the beat like the clips either side.
            const double split = std::max(2.0, 26.0 * scale);
            // MASTER EDIT (17 Dec 2026): not on the players-first change,
            // which the owner liked clean in agent D's edit (the next
            // round's gun over the old round's world, a white flash on the
            // half beat, no colour split).
            graph += "[cx]rgbashift=rh=-" + std::to_string(static_cast<int>(split)) + ":bh=" +
                     std::to_string(static_cast<int>(split)) + ":enable='between(t\\," + movie_number(length / 2.0 - 0.05) +
                     "\\," + movie_number(length / 2.0 + 0.06) + ")*" + (style == 1 ? "0" : "1") + "'[cxr];";
            changePump = "min(1\\," + movie_beat_pulse(plan, shot.start, "t", movie_pump_every(plan), 0.08) + "+gte(t\\," + half +
                         ")*exp(-(t-" + half + ")/0.12))";
            graph += "[cxr]" + movie_finish(look, options, width, height, brightness, changePump) + ",format=yuv420p[v];";
        } else {
            graph += "[cx]" + movie_finish(look, options, width, height, brightness) + ",format=yuv420p[v];";
        }
        graph += movie_sound(a, beforeTimes, rangeA, shot.start, shot.end, "[sa]", "ua");
        graph += movie_sound(b, times, rangeB, shot.start, shot.end, "[sb]", "ub");
        graph += "[sa]afade=t=out:st=0:d=" + D + "[sa2];[sb]afade=t=in:st=0:d=0.06[sb2];"
                 "[sa2][sb2]amix=inputs=2:normalize=0:duration=longest,atrim=duration=" + D + "[a]";
    } else {
        // A CLIP, A VICTIM'S VIEW, THE INTRO OR THE END: one clip's footage,
        // retimed, with its layers.
        const MovieRange range = movie_range(clip, times, shot.start, shot.end);
        const int f = add(movie_input(clip.footage, range));
        const bool victim = shot.kind == kMovieShotVictim;
        const bool depth = hasDepth && !victim && (shot.kind == kMovieShotIntro || shot.kind == kMovieShotClip);
        const bool players = hasPlayers && !victim;
        graph += movie_retimed("[" + std::to_string(f) + ":v]", kMovieToRgb, times, range, clip.framesPerSecond,
                               blend, shot.start, shot.end, "[sf]");
        // MASTER EDIT (17 Dec 2026): two looks of a clip shot that need
        // streams of their own, worked out before the inputs are opened.
        // THE SMOKE REVEAL (the hype look, both layers): from a beat before
        // each kill to just after it, an enemy the footage does not show
        // (behind a smoke, or lost in a dark corner) is drawn as a crisp neon
        // red outline with a faint fill, from the green screen layer.
        // THE X-RAY (the movieXray switch, the depth layer): on a kill through
        // a wall, the world's outlines are put on in neon by one sweep out
        // through the depth, held over the kill and let go.
        std::string revealWhen;
        std::string xrayWhen;
        std::vector<std::pair<double, double>> xraySweeps;  // (start, end of hold) in the shot's seconds
        if (shot.kind == kMovieShotClip) {
            for (const MovieKillMark& kill : plan.kills) {
                if (kill.clip != shot.clip) {
                    continue;
                }
                const double at = kill.at - shot.start;
                if (look.hype && depth && players && at > -0.6 && at < length + plan.beat) {
                    revealWhen += "+clip((t-" + movie_number(at - plan.beat) + ")/0.12\\,0\\,1)*clip((" +
                                  movie_number(at + 0.35) + "-t)/0.2\\,0\\,1)";
                }
                if (options.movieXray && depth && kill.wallbang) {
                    const double on = at - plan.beat - 0.3;
                    const double hold = at + plan.beat;
                    const double fade = 0.6 * plan.beat;
                    if (hold + fade > 0.0 && on < length) {
                        xrayWhen += "+clip((t-" + movie_number(on) + ")/0.05\\,0\\,1)*clip((" +
                                    movie_number(hold + fade) + "-t)/" + movie_number(fade) + "\\,0\\,1)";
                        xraySweeps.push_back({on, hold + fade});
                    }
                }
            }
        }
        const bool reveal = !revealWhen.empty();
        const bool xray = !xrayWhen.empty();
        const bool xrayLayer = xray && layers && !clip.xray.empty();
        if (depth) {
            const int d = add(movie_input(clip.depth, range));
            // The depth layer's odd one-picture dark wedges are taken out by a
            // median of three pictures (agent C's fix) when the X-ray or the
            // reveal reads its edges.
            graph += movie_retimed("[" + std::to_string(d) + ":v]", "format=gray", times, range,
                                   clip.framesPerSecond, 1, shot.start, shot.end, (reveal || xray) ? "[sdr]" : "[sd]");
            if (reveal || xray) {
                // movie_retimed ends with a ";", so the median is a chain of its own.
                graph += "[sdr]tmedian=radius=1[sd];";
            }
        }
        if (players) {
            const int g = add(movie_input(clip.green, range));
            graph += movie_retimed("[" + std::to_string(g) + ":v]",
                                   (reveal ? std::string("split=2[sgh][sgs];[sgh]") : std::string()) +
                                       movie_players_head(scale, "s"),
                                   times, range, clip.framesPerSecond, 1, shot.start, shot.end, "[sp]");
            if (reveal) {
                // The reveal's own matte: only what is clearly not green (the
                // pale green ghosts of props the layer sometimes shows are
                // left out: green clearly above both red and blue).
                graph += movie_retimed("[sgs]", movie_strict_head("sq"), times, range, clip.framesPerSecond, 1, shot.start,
                                       shot.end, "[sq]");
            }
        }
        if (xrayLayer) {
            // THE SEE-THROUGH-WALLS LAYER (chams, 18 Dec 2026). The game
            // films every other player as a flat shape drawn over the walls,
            // enemies pure red and team mates pure green, on black. [sx] is
            // where any player is (white on black), [sxc] the players in the
            // colours picked for each team (movie_chams_mixer).
            const int x = add(movie_input(clip.xray, range));
            graph += movie_retimed("[" + std::to_string(x) + ":v]",
                                   "format=rgb24,lutrgb=r='clip((val-40)*1.7\\,0\\,255)':g='clip((val-40)*1.7\\,0\\,255)':b=0,"
                                   "format=gbrp",
                                   times, range, clip.framesPerSecond, 1, shot.start, shot.end, "[sxk]");
            graph += "[sxk]split=2[sxk1][sxk2];[sxk1]extractplanes=r+g[sxe][sxt];[sxe][sxt]blend=all_mode=lighten[sx];"
                     "[sxk2]" + movie_chams_mixer(options.movieXrayEnemy, options.movieXrayTeam) + "[sxc];";
        }
        std::string base = "[sf]";
        if (shot.kind == kMovieShotIntro) {
            // THE INTRO: the first clip's run up, slowed right down, seen
            // first as its depth (near bright, far dark), turning into the
            // picture from near to far, with the title behind the player.
            if (depth) {
                const std::string edge = "(1.15*" + movie_ease(movie_number(0.12 * length), movie_number(0.62 * length)) + ")";
                graph += "[sd]split=3[sd1][sd2][sd3];[sd1]scale=" + std::to_string(width) + ":" + std::to_string(height) +
                         ",format=gbrp,negate,colorchannelmixer=rr=0.78:gg=0.8:bb=0.86[tint];"
                         "[sd2]scale=480:270,geq=lum='255*clip((" + edge + "-p(X\\,Y)/255)/0.08\\,0\\,1)',scale=" +
                         std::to_string(width) + ":" + std::to_string(height) + ":flags=bilinear,format=gbrp[rv];"
                         "[sd3]scale=480:270,geq=lum='255*max(0\\,1-abs(p(X\\,Y)/255-" + edge +
                         ")/0.02)*lt(" + edge + "\\,1.1)',scale=" + std::to_string(width) + ":" + std::to_string(height) +
                         ":flags=bilinear,format=gbrp,colorchannelmixer=rr=1:gg=0.92:bb=0.78[ig];";
                std::string reveal = "[rv]";
                if (players) {
                    graph += "[sp]split=2[sp1][sp2];[sp1]fade=t=in:st=" + movie_number(0.1 * length) + ":d=" +
                             movie_number(0.25 * length) + "[spf];[rv][spf]blend=all_mode=lighten[rv2];";
                    reveal = "[rv2]";
                }
                graph += "[tint]" + base + reveal + "maskedmerge[im];[im][ig]blend=all_mode=screen[ix];";
                base = "[ix]";
            }
            // HYPE: the intro's words in the hype font too.
            const std::string titleFont = look.hype ? "movie_hype.otf" : "movie_bold.otf";
            std::string alpha = "min(1\\,max(0\\,(t-" + movie_number(0.3 * length) + ")/0.5))*min(1\\,max(0\\,(" +
                                movie_number(length) + "-t)/0.25))";
            std::string subAlpha = "min(1\\,max(0\\,(t-" + movie_number(0.45 * length) + ")/0.5))*min(1\\,max(0\\,(" +
                                   movie_number(length) + "-t)/0.25))";
            // HYPE: THE TITLE SLAMS IN on the bar line four beats before the
            // drop (punching in from one and a half times its size, with a
            // flash and the colours split), and its second line two beats
            // later, instead of fading up.
            std::string titleSize;
            if (look.hype) {
                double slam = length - 4.0 * plan.beat;
                if (slam < 0.5) {
                    slam = 0.3 * length;
                }
                introSlam = slam;
                const std::string at = movie_number(slam);
                const std::string second = movie_number(std::min(length - 0.3, slam + 2.0 * plan.beat));
                alpha = "gte(t\\," + at + ")*min(1\\,max(0\\,(" + movie_number(length) + "-t)/0.25))";
                subAlpha = "gte(t\\," + second + ")*min(1\\,max(0\\,(" + movie_number(length) + "-t)/0.25))";
                titleSize = std::to_string(title) + "*(1+0.5*exp(-max(0\\,t-" + at + ")/0.06))";
            }
            if (players) {
                graph += base + "split=2[it1][it2];[it1]" +
                         movie_draw(movie_word_file(index, 0), title, "white", "(w-text_w)/2", "(h-text_h)*0.42", alpha, 0, titleFont,
                                    titleSize) +
                         "[itt];[itt][it2][" + std::string(depth ? "sp2" : "sp") + "]maskedmerge[ixt];";
                base = "[ixt]";
            } else {
                graph += base + movie_draw(movie_word_file(index, 0), title, "white", "(w-text_w)/2", "(h-text_h)*0.42",
                                           alpha, 0, titleFont, titleSize) + "[ixt];";
                base = "[ixt]";
            }
            graph += base + movie_draw(movie_word_file(index, 1), look.hype ? std::max(14, static_cast<int>(height * 0.052)) : smallText,
                                       look.hype ? "0xF4F4F4" : "0xFFC46E", "(w-text_w)/2", "h*0.60", subAlpha,
                                       look.hype ? std::max(1, static_cast<int>(height * 0.004)) : 0, titleFont) +
                     ",fade=t=in:st=0:d=0.4[ip];";
            base = "[ip]";
            if (look.hype && length > 4.0 * plan.beat) {
                // HYPE: THE BUILD into the drop. Over the intro's last two
                // beats the picture pushes in harder and harder, shakes more
                // and more and its colours split on the last half beat.
                // 17 Dec 2026 (owner's note on the combined edit: too much
                // white flashing at the start): it no longer goes white; only
                // a small lift of the light into the drop.
                const std::string from = movie_number(length - 2.0 * plan.beat);
                const std::string span = movie_number(2.0 * plan.beat);
                const std::string rate = std::to_string(kMovieRate);
                const std::string p = "clip((on/" + rate + "-" + from + ")/" + span + "\\,0\\,1)";
                const std::string amount = movie_number(9.0 * scale * look.shake, 2);
                graph += base + "zoompan=z='1+0.1*pow(" + p + "\\,3)':x='iw/2-(iw/zoom/2)+" + amount + "*pow(" + p +
                         "\\,2)*sin(on*2.9)':y='ih/2-(ih/zoom/2)+" + amount + "*0.6*pow(" + p +
                         "\\,2)*cos(on*2.3)':d=1:s=" + std::to_string(width) + "x" + std::to_string(height) +
                         ":fps=" + rate + ",format=gbrp,rgbashift=rh=-" +
                         std::to_string(std::max(1, static_cast<int>(10 * scale))) + ":bh=" +
                         std::to_string(std::max(1, static_cast<int>(10 * scale))) + ":enable='gte(t\\," +
                         movie_number(length - 0.5 * plan.beat) + ")',rgbashift=rh=-" +
                         std::to_string(std::max(1, static_cast<int>(18 * scale))) + ":bh=" +
                         std::to_string(std::max(1, static_cast<int>(18 * scale))) + ":enable='gte(t\\," +
                         movie_number(length - 0.25 * plan.beat) + ")'[ib];";
                base = "[ib]";
                brightness = "0.06*pow(clip((t-" + from + ")/" + span + "\\,0\\,1)\\,4)";
                if (introSlam >= 0.0) {
                    const std::string at = movie_number(introSlam);
                    graph += base + "rgbashift=rh=-" + std::to_string(std::max(1, static_cast<int>(20 * scale))) + ":bh=" +
                             std::to_string(std::max(1, static_cast<int>(20 * scale))) + ":enable='between(t\\," + at +
                             "\\," + at + "+0.08)'[ib2];";
                    base = "[ib2]";
                    // 17 Dec 2026: the title's slam is the colour split
                    // alone, no white flash with it.
                }
            }
        } else if (shot.kind == kMovieShotOutro) {
            // THE END: the players alone on black, the credit behind them.
            const std::string outroFont = look.hype ? "movie_hype.otf" : "movie_bold.otf";
            // MASTER EDIT (17 Dec 2026): THE INK ENDING (agent D's). With
            // both layers the end carries on from the ink freeze: the last
            // clip moving on slowly as the ink drawing instead of black, the
            // player and gun real in front of the credit, all fading out.
            std::string backing = "color=c=black:s=" + std::to_string(width) + "x" + std::to_string(height) + ":r=" +
                                  std::to_string(kMovieRate) + ":d=" + D + ",format=gbrp,";
            std::string matte = "[sp]";
            if (look.hype && players && hasDepth) {
                const int od = add(movie_input(clip.depth, range));
                graph += movie_retimed("[" + std::to_string(od) + ":v]", "format=gray", times, range, clip.framesPerSecond,
                                       1, shot.start, shot.end, "[od]");
                graph += "[od]split=3[od1][od2][od3];" + movie_clean_matte("[sp]", "[od1]", "[od2]", "o", height, "[opc]") +
                         "[opc]format=gray,dilation,gblur=sigma=" + movie_number(std::max(1.0, 3.0 * scale), 2) +
                         ",format=gbrp[opm];" + base + "split=2[or][oi];" + movie_ink("[oi]", "[od3]", "ok", height, "[oink]");
                backing = "[oink]";
                base = "[or]";
                matte = "[opm]";
            }
            graph += backing +
                     movie_draw(movie_word_file(index, 0), look.hype ? std::max(12, static_cast<int>(height * 0.045)) : smallText,
                                look.hype ? "0xFF3355" : "0xC8C8C8", "(w-text_w)/2", "h*0.34",
                                "min(1\\,max(0\\,(t-0.25)/0.4))", 0, outroFont) +
                     "," +
                     movie_draw(movie_word_file(index, 1), std::max(16, static_cast<int>(height * 0.085)), "white",
                                "(w-text_w)/2", "h*0.41", "min(1\\,max(0\\,(t-0.4)/0.4))", 0, outroFont) +
                     "[ob];";
            if (players) {
                graph += "[ob]" + base + matte + "maskedmerge[oo];";
            } else {
                graph += "[ob]" + base + "blend=all_expr='A*0.7+B*0.3'[oo];";
            }
            graph += "[oo]fade=t=out:st=" + movie_number(std::max(0.0, length - 0.6)) + ":d=0.6[ip];";
            base = "[ip]";
        } else if (!victim) {
            // A CLIP: the far background softened by its depth, the players
            // kept sharp, the map losing its colour at the big kills, and the
            // kill count behind the player.
            // The kills of this clip inside the shot (or just before it).
            std::vector<const MovieKillMark*> kills;
            for (const MovieKillMark& kill : plan.kills) {
                if (kill.clip == shot.clip && kill.at >= shot.start - 0.6 && kill.at < shot.end) {
                    kills.push_back(&kill);
                }
            }
            std::string popWhen;
            std::string glowWhen;
            bool counted = false;
            for (const MovieKillMark* kill : kills) {
                const bool inside = kill->at < shot.end - 0.05;
                if (look.hype) {
                    // HYPE: every kill with a word gets it behind the player.
                    counted = counted || (inside && !movie_kill_word(*kill, clips, true).empty());
                } else {
                    counted = counted || (kill->of >= 2 && kill->number == kill->of && inside);
                }
                const std::string at = movie_number(kill->at - shot.start);
                if (kill->weight > 0 || look.hype) {
                    // HYPE: the map drains at every kill, for longer at the big ones.
                    const double hold = !look.hype ? 0.18 : kill->weight >= 2 ? 0.45 : kill->weight == 1 ? 0.28 : 0.16;
                    popWhen += (popWhen.empty() ? "" : "+") + std::string("gte(t\\,") + at + ")*exp(-(t-" + at + ")/" +
                               movie_number(hold, 2) + ")";
                }
                // The player about to die lights up over a quarter of a second
                // before the shot, and flares on it.
                glowWhen += "+gte(t\\," + at + ")*exp(-(t-" + at + ")/0.4)+between(t\\," + at + "-0.25\\," + at +
                            ")*(t-" + at + "+0.25)*2.4";
            }
            const bool pop = players && !popWhen.empty() && look.pop > 0.0;
            const bool count = players && counted;
            // HYPE: the other players glow. With the depth layer the glow is
            // only round players further than an arm's length, so the player's
            // own gun (which the green screen layer can have a few dots out of
            // place) never glows; without it, only at the kills.
            const bool glow = players && look.glow > 0.0 && (depth || !kills.empty());
            // HYPE: THE NEGATIVE FLASHES. For two pictures at a time the map
            // turns to its negative while the players (green screen matte)
            // stay as they are, on each big kill. (Until 17 Dec 2026 also on
            // the off half beats of the drop's first bar.)
            const bool dropHere = std::fabs(shot.start - plan.drop) < 1e-6;
            std::string negativeWhen;
            if (look.hype && players) {
                const double two = 2.0 / kMovieRate;
                // 17 Dec 2026 (owner's note: too much white flashing at the
                // start): no negative strobe on the drop's first bar any more.
                // The negative flash on big kills stays.
                for (const MovieKillMark* kill : kills) {
                    const double at = kill->at - shot.start;
                    if (kill->weight >= 2 && at >= 0.0 && at < length - 0.05) {
                        negativeWhen += (negativeWhen.empty() ? "" : "+") + std::string("between(t\\,") +
                                        movie_number(at + 1.0 / kMovieRate) + "\\," + movie_number(at + 1.0 / kMovieRate + two) + ")";
                    }
                }
            }
            const bool negative = !negativeWhen.empty();
            // The players' layer, once for each thing that uses it.
            std::vector<std::string> uses;
            if (players) {
                const int needed = (depth ? 1 : 0) + (pop ? 1 : 0) + (count ? 1 : 0) + (glow ? 1 : 0) + (negative ? 1 : 0) +
                                   (xray ? 1 : 0);
                if (needed == 0) {
                    graph += "[sp]nullsink;";
                } else if (needed == 1) {
                    uses.push_back("[sp]");
                } else {
                    graph += "[sp]split=" + std::to_string(needed);
                    for (int i = 0; i < needed; ++i) {
                        graph += "[spu" + std::to_string(i) + "]";
                        uses.push_back("[spu" + std::to_string(i) + "]");
                    }
                    graph += ";";
                }
            }
            std::size_t used = 0;
            // The depth layer, once for each thing that uses it: the soft
            // background, the glow, the smoke reveal and the X-ray (twice).
            std::string depthIn = "[sd]";
            std::string depthGlow;
            std::string depthReveal;
            std::string depthXray[2];
            if (depth) {
                const int needed = 1 + (glow ? 1 : 0) + (reveal ? 1 : 0) + (xray ? 2 : 0);
                if (needed > 1) {
                    graph += "[sd]split=" + std::to_string(needed) + "[sdd]";
                    depthIn = "[sdd]";
                    if (glow) {
                        graph += "[sdg]";
                        depthGlow = "[sdg]";
                    }
                    if (reveal) {
                        graph += "[sdv]";
                        depthReveal = "[sdv]";
                    }
                    if (xray) {
                        graph += "[sdx0][sdx1]";
                        depthXray[0] = "[sdx0]";
                        depthXray[1] = "[sdx1]";
                    }
                    graph += ";";
                }
            }
            if (reveal) {
                // The footage itself, to see where it shows nothing (smoke,
                // a dark corner): split off before anything is drawn on it.
                graph += base + "split=2[sfm][sfe];";
                base = "[sfm]";
            }
            if (depth) {
                const int closeGrey = players ? 32 : 88;
                const int farGrey = players ? 191 : 250;
                const int most = static_cast<int>(std::lround(255.0 * look.depthStrength));
                graph += depthIn + "lut=y='clip((val-" + std::to_string(closeGrey) + ")*" + std::to_string(most) + "/" +
                         std::to_string(farGrey - closeGrey) + "\\,0\\," + std::to_string(most) +
                         ")',gblur=sigma=" + movie_number(std::max(0.8, 2.0 * scale), 2);
                if (look.hype) {
                    // MASTER EDIT (17 Dec 2026): THE KILL GUARD (agent A's
                    // idea). From a beat before each kill until just after
                    // it the background is not softened at all, so nothing
                    // round the crosshair is ever blurred at a kill.
                    std::string guard;
                    for (const MovieKillMark& kill : plan.kills) {
                        const double at = kill.at - shot.start;
                        if (kill.clip == shot.clip && at > -1.0 && at < length + plan.beat + 0.3) {
                            guard += "+clip((t-" + movie_number(at - plan.beat - 0.15) + ")/0.15\\,0\\,1)*clip((" +
                                     movie_number(at + 0.5) + "-t)/0.2\\,0\\,1)";
                        }
                    }
                    if (!guard.empty()) {
                        const std::string keep = "(1-min(1\\,0" + guard + "))";
                        graph += ",eq=contrast='" + keep + "':brightness='(" + keep + "-1)/2':eval=frame";
                    }
                }
                graph += ",format=gbrp";
                if (players) {
                    graph += "[far];" + uses[used++] + "negate[notp];[far][notp]blend=all_mode=multiply[soften];";
                } else {
                    graph += "[soften];";
                }
                const double keep = look.depthColour;
                const double light = look.depthLight;
                const auto mix = [&](double own, double share) {
                    return movie_number(light * (keep * own + (1.0 - keep) * share), 4);
                };
                graph += base + "split=2[sharp][soft0];[soft0]gblur=sigma=" + movie_number(look.depthBlur * scale, 2) +
                         ",colorchannelmixer=rr=" + mix(1.0, 0.2126) + ":rg=" + mix(0.0, 0.7152) + ":rb=" +
                         mix(0.0, 0.0722) + ":gr=" + mix(0.0, 0.2126) + ":gg=" + mix(1.0, 0.7152) + ":gb=" +
                         mix(0.0, 0.0722) + ":br=" + mix(0.0, 0.2126) + ":bg=" + mix(0.0, 0.7152) + ":bb=" +
                         mix(1.0, 0.0722) + "[soft];[sharp][soft][soften]maskedmerge[deep];";
                base = "[deep]";
            }
            if (pop) {
                // THE MAP LOSES ITS COLOUR for a moment at each big kill.
                // HYPE: at every kill, darker, and cold, so the players
                // (left in their own colour) jump out of it.
                const std::string when = "min(1\\," + popWhen + ")";
                std::string tint;
                if (look.hype) {
                    tint = ",eq=gamma_b='1+0.35*" + when + "':gamma_r='1-0.12*" + when + "':eval=frame";
                }
                graph += base + "split=2[keep][lose0];[lose0]" + kMovieToYuv + ",hue=s='1-" +
                         movie_number(0.9 * look.pop, 3) + "*" + when + "':b='-" + movie_number(0.5 * look.pop, 3) +
                         "*" + when + "'" + tint + "," + kMovieToRgb + "[lose];[lose][keep]" + uses[used++] +
                         "maskedmerge[popped];";
                base = "[popped]";
            }
            if (count) {
                // THE COUNT behind the player: 1, 2, 3...
                std::string draws;
                for (const MovieKillMark* kill : kills) {
                    if (kill->at >= shot.end - 0.05) {
                        continue;
                    }
                    if (look.hype) {
                        // HYPE: every kill's number (the last one "3K", a lone
                        // special kill its word) punches in big behind the
                        // player and settles, with a red echo beside it.
                        const std::string word = movie_kill_word(*kill, clips, true);
                        if (word.empty()) {
                            continue;
                        }
                        const bool last = kill->number == kill->of;
                        const std::string at = movie_number(kill->at - shot.start);
                        const double stay = last ? 0.95 : 0.6;
                        const int letters = static_cast<int>(word.size());
                        // MASTER EDIT (17 Dec 2026): THE WORD BESIDE THE
                        // ACTION. The owner found the big words in the middle
                        // covered the kills, so each word is smaller and goes
                        // where movie_make measured the killed player and
                        // their fall are not (beside the crosshair when it
                        // could not measure). It still punches in, settles
                        // and stands behind the players, and goes out in a few
                        // pictures (a slow fade showed the red echo, pink).
                        const bool shortWord = letters <= 2;
                        const int size = movie_word_pixels(word, width, height);
                        const std::string alpha = "if(between(t\\," + at + "\\," + at + "+" + movie_number(stay, 2) +
                                                  ")\\,min(1\\,(" + at + "+" + movie_number(stay, 2) + "-t)/0.05)\\,0)";
                        const std::string fontSize = std::to_string(size) + "*(1+" + (shortWord ? "0.3" : "0.12") +
                                                     "*exp(-max(0\\,t-" + at + ")/0.05)+0.04*max(0\\,t-" + at + "))";
                        const double cx = kill->wordX >= 0.0 ? kill->wordX : kMovieWordX;
                        const double cy = kill->wordY >= 0.0 ? kill->wordY : kMovieWordY;
                        const std::string margin = std::to_string(std::max(4, width / 80));
                        const std::string x = "max(" + margin + "\\,min(w-text_w-" + margin + "\\," +
                                              movie_number(cx, 3) + "*w-text_w/2))";
                        const std::string y = "max(" + margin + "\\,min(h-text_h-" + margin + "\\," +
                                              movie_number(cy, 3) + "*h-text_h/2))";
                        draws += (draws.empty() ? "" : ",") + movie_draw_hype(movie_word_file(index, kill->number),
                                                                             fontSize, last ? "0xFFFFFF" : "0xF2F2F2",
                                                                             alpha, std::max(2, static_cast<int>(width * 0.006)),
                                                                             x, y);
                        continue;
                    }
                    if (kill->of < 2 || kill->number != kill->of) {
                        continue;
                    }
                    const std::string at = movie_number(kill->at - shot.start);
                    const std::string alpha = "if(between(t\\," + at + "\\," + at + "+0.7)\\,min(1\\,(t-" + at +
                                              ")/0.04)*min(1\\,(" + at + "+0.7-t)/0.2)\\,0)";
                    draws += (draws.empty() ? "" : ",") +
                             movie_draw(movie_word_file(index, kill->number), countSize, "white", "(w-text_w)*0.42",
                                        "(h-text_h)*0.46", alpha, 0);
                }
                graph += base + "split=2[ct1][ct2];[ct1]" + draws + "[ctt];[ctt][ct2]" + uses[used++] +
                         "maskedmerge[counted];";
                base = "[counted]";
            }
            if (glow) {
                // HYPE: THE GLOW round the other players: their outline from
                // the green screen layer (blurred, less the players themselves),
                // red, faint all through and bright at each kill.
                const std::string strength = "min(1\\,0.12*" + std::string(depth ? "1" : "0") + glowWhen + ")*" +
                                             movie_number(look.glow, 2);
                if (depth) {
                    graph += depthGlow + "lut=y='clip((val-5)*64\\,0\\,255)'[farm];" + uses[used++] +
                             "format=gray[pm];[pm][farm]blend=all_mode=multiply[en];";
                } else {
                    graph += uses[used++] + "format=gray[en];";
                }
                // Only where the picture itself is not black: a scoped sniper's
                // view is a circle on black, and a player outside the circle
                // must not glow on the black.
                graph += base + "split=2[gbase][glit];[glit]format=gray,lut=y='clip((val-10)*16\\,0\\,255)'[lit];"
                         "[en][lit]blend=all_mode=multiply[enl];";
                base = "[gbase]";
                graph += "[enl]split=2[en1][en2];[en1]gblur=sigma=" + movie_number(std::max(2.0, 14.0 * scale), 2) +
                         "[enb];[enb][en2]blend=all_mode=subtract,lut=y='min(255\\,val*5)',eq=contrast='" + strength +
                         "':brightness='(" + strength + "-1)/2':eval=frame,format=gbrp,"
                         "colorchannelmixer=rr=1:gg=0.18:bb=0.28[glowl];" + base + "[glowl]blend=all_mode=screen[glowed];";
                base = "[glowed]";
            }
            const std::string W = std::to_string(width);
            const std::string H = std::to_string(height);
            const std::string fps = std::to_string(kMovieRate);
            const int rim = std::max(1, static_cast<int>(std::lround(height / 360.0)));
            const auto grow = [](int times) {
                std::string out;
                for (int i = 0; i < times; ++i) {
                    out += ",dilation";
                }
                return out;
            };
            // A grey mask multiplied by an expression of t (0 to 1): eq's
            // contrast with its brightness set to match, as the glow does.
            const auto times_by = [](const std::string& when) {
                return "eq=contrast='" + when + "':brightness='(" + when + "-1)/2':eval=frame";
            };
            if (reveal) {
                // MASTER EDIT (17 Dec 2026): THE SMOKE REVEAL (movie_reveal).
                graph += movie_reveal(base, "[sq]", depthReveal, "[sfe]", "min(1\\,0" + revealWhen + ")", "rv", width,
                                      height, length, "[revealed]");
                base = "[revealed]";
            }
            if (xray) {
                // MASTER EDIT (17 Dec 2026): THE X-RAY, agent D's idea redrawn
                // as the owner asked: the world's outlines held in neon, not a
                // scan running back and forth. One sweep runs out through the
                // depth layer from the gun to the far wall (a thin bright line)
                // and the outlines it passes stay on, cyan, from the depth
                // layer's own edges (edgedetect on its square root, so near and
                // far edges both show); they hold over the kill and let go. The
                // map is dimmed a little and drained under them, the players
                // and the gun are kept as filmed (green screen matte), and with
                // the see-through-walls layer every other player is outlined in
                // neon pink through the walls, so the enemy behind the wall is
                // seen on the wallbang. Without that layer the world lines alone.
                const std::string when = "min(1\\,0" + xrayWhen + ")";
                std::string on;
                std::string attach;  // geq: how far out the sweep has reached (0 to 1) times its envelope
                std::string band;    // geq: the sweep's own line
                for (const auto& sweep : xraySweeps) {
                    const std::string from = movie_number(sweep.first);
                    const std::string until = movie_number(sweep.second);
                    const std::string front = "(1.1*clip((T-" + from + ")/0.3\\,0\\,1))";
                    const std::string env = "clip((T-" + from + ")/0.05\\,0\\,1)*clip((" + until + "-T)/" +
                                            movie_number(0.6 * plan.beat) + "\\,0\\,1)";
                    on += (on.empty() ? "" : "+") + std::string("between(t\\,") + from + "\\," + until + ")";
                    attach += (attach.empty() ? "" : "\\,") + std::string("clip((") + front +
                              "-sqrt(p(X\\,Y)/255))/0.05\\,0\\,1)*" + env;
                    band += (band.empty() ? "" : "\\,") + std::string("max(0\\,1-abs(sqrt(p(X\\,Y)/255)-") + front +
                            ")/0.015)*gt(" + front + "\\,0)*lt(" + front + "\\,1.08)";
                }
                // max(a, b, ...) of ffmpeg takes two at a time.
                const auto max_of = [](const std::string& list) {
                    std::vector<std::string> parts;
                    std::string part;
                    int depthOf = 0;
                    for (std::size_t i = 0; i < list.size(); ++i) {
                        const char c = list[i];
                        if (c == '(') {
                            ++depthOf;
                        } else if (c == ')') {
                            --depthOf;
                        }
                        if (depthOf == 0 && c == '\\' && i + 1 < list.size() && list[i + 1] == ',') {
                            parts.push_back(part);
                            part.clear();
                            ++i;
                            continue;
                        }
                        part += c;
                    }
                    parts.push_back(part);
                    std::string out = parts.front();
                    for (std::size_t i = 1; i < parts.size(); ++i) {
                        out = "max(" + out + "\\," + parts[i] + ")";
                    }
                    return out;
                };
                const std::string enable = "enable='" + on + "'";
                // The lines: the depth layer's edges (where the distance
                // jumps: the outline of every object against what is behind
                // it) at full strength, the footage's own edges faintly, both
                // kept off anything near the camera (the player's own gun and
                // hands, which the green screen matte keeps as filmed).
                const std::string quarter = std::to_string(std::max(2, width / 4)) + ":" + std::to_string(std::max(2, height / 4));
                graph += depthXray[0] + "split=2[xyd1][xyd2];[xyd1]lut=y='255*sqrt(val/255)',edgedetect=low=0.015:high=0.05:" + enable +
                         "[xye0];[xyd2]lut=y='if(lt(val\\,14)\\,255\\,0)',scale=" + quarter +
                         ":flags=area,lut=y='if(gt(val\\,0)\\,255\\,0)',dilation,scale=" + W + ":" + H +
                         ":flags=bilinear,lut=y='if(gt(val\\,0)\\,0\\,255)'[xynn];" + base +
                         "split=3[xyw][xyk][xyf];[xyf]format=gray,edgedetect=low=0.08:high=0.2:" + enable +
                         ",lut=y='val*0.25'[xyfe];[xye0][xyfe]blend=all_mode=lighten[xye];" + depthXray[1] +
                         "scale=320:180:flags=area,split=2[xys1][xys2];[xys1]geq=lum='255*" +
                         max_of(attach) + "',scale=" + W + ":" + H + ":flags=bilinear,split=2[xya][xyam];[xys2]geq=lum='255*" +
                         max_of(band) + "',scale=" + W + ":" + H + ":flags=bilinear,format=gbrp,"
                         "colorchannelmixer=rr=0.7:gg=0.95:bb=1[xyb];"
                         "[xye][xya]blend=all_mode=multiply[xyl0];[xyl0][xynn]blend=all_mode=multiply" + grow(rim) +
                         ",split=2[xyl1][xyl2];[xyl1]format=gbrp,"
                         "colorchannelmixer=rr=0.2:gg=1:bb=1[xylc];[xyl2]gblur=sigma=" + movie_number(2.5 * rim, 2) +
                         ",lut=y='clip(val*1.8\\,0\\,255)',format=gbrp,colorchannelmixer=rr=0.05:gg=0.6:bb=1[xylg];"
                         // Behind the sweep the world is drained by half and
                         // lowered to about three quarters of its light (never
                         // more, so a kill under it stays clear), the sweep's
                         // own mask deciding where.
                         "[xyw]split=2[xyw1][xyw2];[xyw2]colorchannelmixer=rr=0.4365:rg=0.2575:rb=0.026:gr=0.0765:gg=0.6175:"
                         "gb=0.026:br=0.0765:bg=0.2575:bb=0.386[xywd];[xyam]format=gbrp[xyamc];[xyw1][xywd][xyamc]maskedmerge[xyd];[xyd][xylg]blend=all_mode=screen[xy1];[xy1][xylc]blend=all_mode=screen[xy2];"
                         "[xy2][xyb]blend=all_mode=screen[xy3];";
                if (players) {
                    graph += "[xy3][xyk]" + uses[used++] + "maskedmerge[xy4];";
                    base = "[xy4]";
                } else {
                    graph += "[xyk]nullsink;";
                    base = "[xy3]";
                }
                if (xrayLayer) {
                    // CHAMS (18 Dec 2026, the owner's call): every player
                    // through the walls drawn solid in their team's colour,
                    // with a soft glow of the same colour round them, while
                    // the X-ray holds. Replaces the pink outlines.
                    graph += "[sx]split=2[xyp1][xyp2];[xyp1]" + times_by(when) + ",format=gbrp[xypf];[xyp2]null" + grow(rim) +
                             ",gblur=sigma=" + movie_number(2.5 * rim, 2) + ",lut=y='clip(val*1.6\\,0\\,255)'," +
                             times_by(when) + ",format=gbrp[xypg];[sxc]split=2[xyc1][xyc2];[xyc2]null" + grow(rim + 1) +
                             ",gblur=sigma=" + movie_number(1.2 * rim, 2) + "[xycg];" + base +
                             "[xycg][xypg]maskedmerge[xyq1];[xyq1][xyc1][xypf]maskedmerge[xy5];";
                    base = "[xy5]";
                }
            } else if (xrayLayer) {
                graph += "[sx]nullsink;[sxc]nullsink;";
            }
            if (negative) {
                graph += base + "split=3[ng1][ng2][ng3];[ng1]negate[ngn];[ngn][ng2]" + uses[used++] +
                         "maskedmerge[ngm];[ng3][ngm]overlay=enable='" + negativeWhen + "'[negd];";
                base = "[negd]";
            }
            // THE HIT on each kill: a push in with a shake, the colours split
            // for the big ones, and a flash.
            std::string zoom;
            std::string shake;
            std::string pump;
            for (const MovieKillMark* kill : kills) {
                const int weight = std::max(0, std::min(2, kill->weight));
                const std::string frame = std::to_string(static_cast<int>(std::lround((kill->at - shot.start) * kMovieRate)));
                if (!look.hype) {
                    const double push = std::max(0.025, look.zoom[weight] + 0.02);
                    zoom += "+" + movie_number(push, 3) + "*gte(on\\," + frame + ")*exp(-(on-" + frame + ")/9)";
                    shake += "+" + movie_number((weight + 1) * 6.0 * scale * look.shake, 2) + "*gte(on\\," + frame +
                             ")*exp(-(on-" + frame + ")/6)*sin(on*2.3)";
                }
                const std::string at = movie_number(kill->at - shot.start);
                // MASTER EDIT (17 Dec 2026): the hype look's kill flash dies
                // in about three pictures (0.045 s), so with the two negative
                // pictures the kill is white for no more than a blink.
                brightness += (brightness.empty() ? "" : "+") + movie_number(0.12 + 0.12 * weight, 3) + "*gte(t\\," +
                              at + ")*exp(-(t-" + at + ")/" + (look.hype ? "0.045" : "0.07") + ")";
                if (look.hype) {
                    // HYPE: every kill splits the colours for a moment.
                    // MASTER EDIT (17 Dec 2026): only for two pictures (it
                    // settled over eight before, which smeared the enemy as
                    // they died), and A's smooth push with no shake instead
                    // of the hard punch and shake (see below).
                    pump += "+gte(t\\," + at + ")*exp(-(t-" + at + ")/0.15)";
                    // After the owner's notes on rev3 ("still too much
                    // shake"): half of A's push, settling twice as fast.
                    zoom += "+" + movie_number(0.006 + 0.3 * look.zoom[weight], 4) + "*clip((t-" + at +
                            "+0.05)/0.05\\,0\\,1)*if(lt(t\\," + at + ")\\,1\\,exp(-(t-" + at + ")/0.11))";
                    const double steps[1][2] = {{0.0, 0.034}};
                    const double sizes[1] = {16.0};
                    for (int i = 0; i < 1; ++i) {
                        const int split = std::max(1, static_cast<int>(std::lround(sizes[i] * (0.6 + 0.2 * weight) * scale)));
                        graph += base + "rgbashift=rh=-" + std::to_string(split) + ":bh=" + std::to_string(split) +
                                 ":rv=" + std::to_string(split / 3) + ":bv=-" + std::to_string(split / 3) +
                                 ":enable='between(t\\," + movie_number(kill->at - shot.start + steps[i][0]) + "\\," +
                                 movie_number(kill->at - shot.start + steps[i][1]) + ")'[rgb" + frame + "_" +
                                 std::to_string(i) + "];";
                        base = "[rgb" + frame + "_" + std::to_string(i) + "]";
                    }
                } else if (weight >= 1) {
                    const int split = std::max(2, static_cast<int>(std::lround((weight == 2 ? 10.0 : 6.0) * scale)));
                    graph += base + "rgbashift=rh=-" + std::to_string(split) + ":bh=" + std::to_string(split) +
                             ":enable='between(t\\," + at + "\\," + at + "+0.12)'[rgb" + frame + "];";
                    base = "[rgb" + frame + "]";
                }
            }
            const bool atDrop = dropHere;
            if (look.hype && atDrop) {
                // HYPE: THE DROP lands pushed in and punches back out.
                zoom += "+0.08*exp(-t*10)";
            }
            if (look.beatZoom > 0.0) {
                // HYPE: a small push in on every beat, a bigger one on each bar.
                // MASTER EDIT: only a small kick on each bar line now (the
                // push on every beat read as shake).
                zoom += "+" + movie_number(look.beatZoom, 4) + "*" + movie_beat_pulse(plan, shot.start, "t", 4, 0.08);
            }
            if (look.hype && !zoom.empty()) {
                // MASTER EDIT (17 Dec 2026): every push of the hype look (the
                // kills, the beat and the drop) is the smooth one, with no
                // shake: the owner found B's shake too much and A's right.
                graph += base + movie_push("1" + zoom, width, height) + "[hit];";
                base = "[hit]";
            } else if (!zoom.empty()) {
                graph += base + "zoompan=z='1" + zoom + "':x='iw/2-(iw/zoom/2)" + shake + "':y='ih/2-(ih/zoom/2)" +
                         shake + "*0.6':d=1:s=" + std::to_string(width) + "x" + std::to_string(height) +
                         ":fps=" + std::to_string(kMovieRate) + ",format=gbrp[hit];";
                base = "[hit]";
            }
            if (look.beatPump > 0.0) {
                // HYPE: the picture lifts on every beat of the song (more on
                // each bar), and its contrast and colour with it.
                const std::string beatPulse = movie_beat_pulse(plan, shot.start, "t", movie_pump_every(plan), 0.08);
                const std::string barPulse = movie_beat_pulse(plan, shot.start, "t", 4, 0.12);
                brightness += (brightness.empty() ? "" : "+") + movie_number(look.beatPump, 3) + "*" + beatPulse + "+" +
                              movie_number(1.6 * look.beatPump, 3) + "*" + barPulse;
                hypePump = "min(1\\,0.5*" + beatPulse + "+" + barPulse + pump + ")";
            }
            if (atDrop && look.hype) {
                // HYPE: the drop. 17 Dec 2026 (owner's note on the combined
                // edit: the white flashing at the start was too much): no
                // full-picture white flash and no strobe, only a small lift
                // of the light on the drop's beat, the strongest beat.
                brightness += (brightness.empty() ? "" : "+") + std::string("0.05*exp(-t/0.12)");
            } else if (atDrop) {
                // The drop: in off a white flash.
                brightness += (brightness.empty() ? "" : "+") + std::string("0.7*exp(-t/0.09)");
            }
        } else {
            // A VICTIM'S VIEW: their eyes, the colour drained, and the hit.
            double killAt = shot.start + length * 0.8;
            if (!clip.kills.empty() && !times.empty()) {
                const MovieSegment& segment = times.front();
                killAt = segment.out + (clip.kills.front().at - segment.from) / segment.speed;
            }
            if (look.hype && !clip.kills.empty()) {
                // The speed ramp cuts a victim's view into many stretches, so
                // the moment of the hit is found in the one that holds it
                // (agent C's fix: the first stretch alone put it too early).
                for (const MovieSegment& segment : times) {
                    if (clip.kills.front().at >= segment.from && clip.kills.front().at <= segment.to) {
                        killAt = segment.out + (clip.kills.front().at - segment.from) / segment.speed;
                        break;
                    }
                }
            }
            const std::string at = movie_number(killAt - shot.start);
            if (look.hype) {
                // MASTER EDIT (17 Dec 2026): THE VICTIM'S LAST MOMENT, agent
                // C's clean cut to the kill from the victim's side (the owner
                // picked it on the 3K's last kill). Their eyes in cold, nearly
                // colourless light with the camera creeping in, no colour
                // split and no shake; on the hit the picture jolts and flushes
                // red, then their sight goes: it blurs, tilts as they fall and
                // dims. Built with colorchannelmixer, a blur mixed in by a
                // blend expression of time (with the red pulse in the same
                // blend) and movie_camera (perspective, between the dots).
                const std::string after = "clip((T-" + at + "-0.04)/0.4\\,0\\,1)";
                const std::string pulse = "gte(T\\," + at + ")*exp(-(T-" + at + ")/0.13)";
                const std::string mixed = "(A*(1-(0.12+0.88*" + after + "))+B*(0.12+0.88*" + after + "))";
                const std::string hitOn = std::to_string(static_cast<int>(std::lround((killAt - shot.start) * kMovieRate)));
                const std::string fall = "min(1,max(0,(on-" + hitOn + ")/" + std::to_string(kMovieRate / 2) + "))";
                const std::string jolt = "gte(on," + hitOn + ")*exp(-max(0,on-" + hitOn + ")/5)";
                graph += base + "colorchannelmixer=rr=0.45:rg=0.4:rb=0.074:gr=0.218:gg=0.679:gb=0.08:br=0.2475:bg=0.487:bb=0.34,"
                                "split=2[vs1][vs2];[vs2]gblur=sigma=" + movie_number(std::max(1.5, 7.0 * scale), 2) +
                         "[vs3];[vs1][vs3]blend=c0_expr='" + mixed + "*(1-0.35*" + pulse + ")':c1_expr='" + mixed +
                         "*(1-0.35*" + pulse + ")':c2_expr='" + mixed + "+(255-" + mixed + ")*0.3*" + pulse + "'," +
                         movie_camera("1.04+0.05*on/" + std::to_string(std::max(1, frames)) + "+0.04*" + fall,
                                      "1.5*sin(on*0.09)+" + movie_number(14.0 * scale * 1.5, 2) + "*" + jolt + "*sin(on*2.1)",
                                      "2*cos(on*0.07)+" + movie_number(30.0 * scale, 2) + "*" + fall,
                                      "0.004*sin(on*0.05)+0.07*" + fall + "*" + fall) +
                         ",format=gbrp[vic];";
                base = "[vic]";
                brightness = "0.3*gte(t\\," + at + ")*exp(-(t-" + at + ")/0.08)-0.3*clip((t-" + at + "-0.1)/0.45\\,0\\,1)";
            } else {
            graph += base + "colorchannelmixer=rr=0.55:rg=0.3:rb=0.15:gr=0.2:gg=0.6:gb=0.2:br=0.15:bg=0.3:bb=0.55,"
                            "rgbashift=rh=-8:bh=8:enable='gte(t\\," + at + ")',zoompan=z='1.04+0.06*gte(on\\," +
                     std::to_string(static_cast<int>(std::lround((killAt - shot.start) * kMovieRate))) +
                     ")':x='iw/2-(iw/zoom/2)+10*sin(on*2.9)':y='ih/2-(ih/zoom/2)+7*cos(on*2.3)':d=1:s=" +
                     std::to_string(width) + "x" + std::to_string(height) + ":fps=" + std::to_string(kMovieRate) +
                     ",format=gbrp[vic];";
            base = "[vic]";
            brightness = "0.35*gte(t\\," + at + ")*exp(-(t-" + at + ")/0.1)";
            }
        }
        graph += base + (finish ? movie_finish(look, options, width, height, brightness, hypePump)
                                : std::string(kMovieToYuv) + ",scale=" + std::to_string(width) + ":" +
                                      std::to_string(height)) +
                 ",format=yuv420p[v];";
        if (shot.kind == kMovieShotOutro) {
            const int silent = add({"-f", "lavfi", "-t", movie_number(length + 0.5), "-i", "anullsrc=r=48000:cl=stereo"});
            graph += "[" + std::to_string(silent) + ":a]atrim=duration=" + D + "[a]";
        } else {
            graph += movie_sound(f, times, range, shot.start, shot.end, "[a]");
        }
    }
    if (!graph.empty() && graph.back() == ';') {
        graph.pop_back();
    }
    arguments.insert(arguments.end(), {"-filter_complex", graph, "-map", "[v]", "-map", "[a]"});
    const std::vector<std::string> tail = movie_encode_tail(frames, output);
    arguments.insert(arguments.end(), tail.begin(), tail.end());
    return arguments;
}

// The logo ending, and the join (from a list of the pieces).
std::vector<std::string> movie_ending_arguments(int width, int height, const std::string& logo,
                                                const std::string& output)
{
    const int frames = static_cast<int>(std::lround(kMovieEndingSeconds * kMovieRate));
    const std::string size = std::to_string(width) + "x" + std::to_string(height);
    // The CS:GO Project logo coming up out of black, and going again.
    const std::string graph =
        "[1:v]scale=" + std::to_string(width) + ":" + std::to_string(height) +
        ":force_original_aspect_ratio=decrease:flags=lanczos,format=rgba,fade=t=in:st=0.2:d=0.6:alpha=1[logo];"
        "[0:v][logo]overlay=x=(W-w)/2:y=(H-h)/2:shortest=0,fade=t=out:st=" +
        movie_number(kMovieEndingSeconds - 0.6, 2) + ":d=0.6,format=yuv420p[v]";
    std::vector<std::string> arguments = {
        "-y", "-loglevel", "error", "-f", "lavfi", "-i",
        "color=c=black:s=" + size + ":r=" + std::to_string(kMovieRate) + ":d=" + movie_number(kMovieEndingSeconds + 1.0, 1),
        "-loop", "1", "-framerate", std::to_string(kMovieRate), "-i", logo,
        "-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-filter_complex", graph, "-map", "[v]", "-map", "2:a:0"};
    const std::vector<std::string> tail = movie_encode_tail(frames, output);
    arguments.insert(arguments.end(), tail.begin(), tail.end());
    return arguments;
}

std::vector<std::string> movie_join_arguments(const std::string& list, const std::string& output)
{
    // Every piece was encoded the same way, so they are joined as they are.
    // "faststart" puts what a website needs first, for uploading.
    return {"-y", "-loglevel", "error", "-f", "concat", "-safe", "0", "-i", list, "-map", "0", "-c", "copy",
            "-movflags", "+faststart", output};
}

// The list of filmed clips kept beside them, and read back.
std::string movie_project_text(const std::vector<MovieClip>& clips, const std::string& player)
{
    json::Value list = json::Value::array();
    for (const MovieClip& clip : clips) {
        json::Value row = json::Value::object();
        row.set("footage", clip.footage);
        row.set("depth", clip.depth);
        row.set("green", clip.green);
        if (!clip.xray.empty()) {
            row.set("xray", clip.xray);
        }
        row.set("seconds", clip.seconds);
        row.set("rate", static_cast<long long>(clip.framesPerSecond));
        row.set("width", static_cast<long long>(clip.width));
        row.set("height", static_cast<long long>(clip.height));
        row.set("map", clip.map);
        row.set("round", clip.round);
        row.set("versus", clip.versus);
        row.set("victim", clip.victim);
        json::Value kills = json::Value::array();
        for (const MovieKill& kill : clip.kills) {
            json::Value one = json::Value::object();
            one.set("at", kill.at);
            one.set("headshot", kill.headshot);
            one.set("wallbang", kill.wallbang);
            one.set("smoke", kill.smoke);
            one.set("noscope", kill.noscope);
            one.set("blind", kill.blind);
            one.set("air", kill.air);
            one.set("tick", kill.tick);
            one.set("victimId", std::to_string(kill.victimId));
            one.set("weapon", kill.weapon);
            kills.push_back(std::move(one));
        }
        row.set("kills", std::move(kills));
        json::Value sounds = json::Value::array();
        for (const MovieSound& sound : clip.sounds) {
            json::Value one = json::Value::object();
            one.set("at", sound.at);
            one.set("kind", static_cast<long long>(sound.kind));
            one.set("weapon", sound.weapon);
            sounds.push_back(std::move(one));
        }
        row.set("sounds", std::move(sounds));
        list.push_back(std::move(row));
    }
    json::Value project = json::Value::object();
    project.set("version", 1LL);
    project.set("player", player);
    project.set("clips", std::move(list));
    return project.serialize();
}

// Reads the saved list of a film back.
bool movie_project_from(const std::string& text, std::vector<MovieClip>& clips, std::string& player)
{
    clips.clear();
    player.clear();
    std::string error;
    const json::Value project = json::parse(text, error);
    if (!error.empty() || !project.is_object()) {
        return false;
    }
    player = project["player"].as_string();
    // A file name only: the clips are always beside the list itself.
    const auto plain = [](const std::string& name) {
        return name.find('/') == std::string::npos && name.find('\\') == std::string::npos &&
               name.find("..") == std::string::npos && name.size() <= 200;
    };
    for (const json::Value& row : project["clips"].items()) {
        MovieClip clip;
        clip.footage = row["footage"].as_string();
        clip.depth = row["depth"].as_string();
        clip.green = row["green"].as_string();
        clip.xray = row["xray"].as_string();
        if (clip.footage.empty() || !plain(clip.footage) || !plain(clip.depth) || !plain(clip.green) ||
            !plain(clip.xray)) {
            continue;
        }
        clip.seconds = row["seconds"].as_number(0.0);
        clip.framesPerSecond = static_cast<int>(row["rate"].as_integer(kMovieFilmRate));
        clip.width = static_cast<int>(row["width"].as_integer(1920));
        clip.height = static_cast<int>(row["height"].as_integer(1080));
        clip.map = row["map"].as_string();
        clip.round = row["round"].as_integer(0);
        clip.versus = row["versus"].as_integer(0);
        clip.victim = row["victim"].as_bool(false);
        if (!(clip.seconds > 0.0) || clip.seconds > 3600.0 || clip.framesPerSecond < 24 ||
            clip.framesPerSecond > 1000 || clip.width < 16 || clip.height < 16 || clip.width > 7680 ||
            clip.height > 4320) {
            continue;
        }
        for (const json::Value& one : row["kills"].items()) {
            MovieKill kill;
            kill.at = one["at"].as_number(0.0);
            kill.headshot = one["headshot"].as_bool(false);
            kill.wallbang = one["wallbang"].as_bool(false);
            kill.smoke = one["smoke"].as_bool(false);
            kill.noscope = one["noscope"].as_bool(false);
            kill.blind = one["blind"].as_bool(false);
            kill.air = one["air"].as_bool(false);
            kill.tick = one["tick"].as_integer(0);
            kill.victimId = std::strtoull(one["victimId"].as_string().c_str(), nullptr, 10);
            kill.weapon = one["weapon"].as_string();
            clip.kills.push_back(kill);
        }
        for (const json::Value& one : row["sounds"].items()) {
            MovieSound sound;
            sound.at = one["at"].as_number(-1.0);
            sound.kind = static_cast<int>(one["kind"].as_integer(0));
            sound.weapon = one["weapon"].as_string();
            if (sound.at >= 0.0 && sound.at <= clip.seconds && sound.kind >= 0 && sound.kind <= 2) {
                clip.sounds.push_back(std::move(sound));
            }
        }
        clips.push_back(std::move(clip));
    }
    return !clips.empty();
}

// How the kills of a movie are filmed, whatever else the page asked for.
MontageOptions movie_film_options(const MontageOptions& options)
{
    MontageOptions out = options;
    out.output = 3;
    // What the edit is cut from: an MP4 of every clip at the highest
    // quality, 240 pictures a second, with no blur of its own (the edit does
    // the blur), and the two layers the edit uses.
    out.framesPerSecond = kMovieFilmRate;
    out.format = 0;
    out.blur = 0;
    out.quality = 1;
    out.layerDepth = options.movieDepth && options.hud != 2;
    out.layerGreen = options.moviePlayers;
    out.layerGun = false;
    // Players through walls, for the X-ray on wallbangs (17 Dec 2026).
    out.layerXray = options.movieXray;
    out.layerNoPlayers = false;
    out.cameraFiles = false;
    if (options.movieVictimRun) {
        // THE VICTIMS' VIEWS: each kill once more, through the eyes of the
        // player who was shot, as short as the filming allows (a second
        // before and half a second after), with no layers.
        out.view = "victim";
        out.layerDepth = false;
        out.layerGreen = false;
        out.layerXray = false;
        out.secondsBefore = 1.0;
        out.secondsAfter = 0.5;
    }
    return out;
}

// A recording's kills split into runs of filming that each hold no more than
// `longestSeconds` of footage. Kills filmed as one stretch stay together.
std::vector<std::vector<long long>> movie_split_ticks(std::vector<long long> ticks, double tickRate, double before,
                                                      double after, double longestSeconds)
{
    std::vector<std::vector<long long>> runs;
    std::sort(ticks.begin(), ticks.end());
    ticks.erase(std::unique(ticks.begin(), ticks.end()), ticks.end());
    if (ticks.empty()) {
        return runs;
    }
    const double rate = tickRate >= 16.0 && tickRate <= 256.0 ? tickRate : 64.0;
    // Kills that are filmed as one stretch always stay in the same run.
    const std::vector<Piece> pieces = montage_pieces(ticks, rate, before, after);
    double held = 0.0;
    std::vector<long long> run;
    for (const Piece& piece : pieces) {
        const double seconds = static_cast<double>(piece.toTick - piece.fromTick) / rate;
        if (!run.empty() && held + seconds > longestSeconds) {
            runs.push_back(run);
            run.clear();
            held = 0.0;
        }
        for (const long long tick : ticks) {
            if (tick >= piece.fromTick && tick <= piece.toTick &&
                std::find(run.begin(), run.end(), tick) == run.end()) {
                run.push_back(tick);
            }
        }
        held += seconds;
    }
    if (!run.empty()) {
        runs.push_back(run);
    }
    return runs;
}

// IS THE LAYER WHAT IT SHOULD BE? (12 Dec 2026, from the owner's first real
// footage.) The edit trusts a depth layer to be a grey picture of distance
// and a green screen layer to be the players on plain green. On real footage
// the depth layer came out as the ordinary picture, and the green screen let
// the map through whenever the camera turned. An edit made from layers like
// that looks broken, so each layer is looked at first and left out of the
// edit when it is not what it should be. Both take small pictures of the
// layer, kMovieSampleWidth by kMovieSampleHeight, red green blue, one after
// another.
bool movie_depth_usable(const std::vector<unsigned char>& pictures)
{
    const std::size_t dots = pictures.size() / 3;
    if (dots < static_cast<std::size_t>(kMovieSampleWidth * kMovieSampleHeight)) {
        return false;
    }
    // A picture of distance has no colour in it, and is not one flat grey.
    double colour = 0.0;
    double sum = 0.0;
    double squares = 0.0;
    for (std::size_t i = 0; i < dots; ++i) {
        const int r = pictures[i * 3];
        const int g = pictures[i * 3 + 1];
        const int b = pictures[i * 3 + 2];
        colour += std::max(r, std::max(g, b)) - std::min(r, std::min(g, b));
        const double light = (r + g + b) / 3.0;
        sum += light;
        squares += light * light;
    }
    const double mean = sum / static_cast<double>(dots);
    const double spread = std::sqrt(std::max(0.0, squares / static_cast<double>(dots) - mean * mean));
    return colour / static_cast<double>(dots) < 10.0 && spread > 6.0;
}

// Checks the green screen layer really shows a player before it is used.
bool movie_green_usable(const std::vector<unsigned char>& pictures)
{
    const std::size_t each = static_cast<std::size_t>(kMovieSampleWidth * kMovieSampleHeight);
    const std::size_t frames = pictures.size() / (each * 3);
    if (frames == 0) {
        return false;
    }
    // Players are a small part of the picture. A picture where half or more
    // is not green has the map coming through.
    // (Measured on the owner's footage of 12 Dec 2026: a clean layer had at
    // most 0.3% of the picture not green and no such picture at all; the two
    // that leaked had 3 and 221 of them. Later that day, with the gun in the
    // layer through a player's eyes: about 10% on average, 22% at most, and
    // a green a little darker in places, so green is told by its hue now.)
    std::size_t bad = 0;
    std::size_t doubtful = 0;
    double all = 0.0;
    for (std::size_t frame = 0; frame < frames; ++frame) {
        std::size_t notGreen = 0;
        for (std::size_t i = 0; i < each; ++i) {
            const unsigned char* dot = &pictures[(frame * each + i) * 3];
            // 17 Dec 2026: near black is a sniper scope's ring, not the map.
            const bool black = dot[0] < 24 && dot[1] < 24 && dot[2] < 24;
            if (!black && !(dot[1] > 90 && dot[1] * 10 > dot[0] * 16 && dot[1] * 10 > dot[2] * 16)) {
                ++notGreen;
            }
        }
        const double part = static_cast<double>(notGreen) / static_cast<double>(each);
        all += part;
        bad += part > 0.5 ? 1 : 0;
        doubtful += part > 0.3 ? 1 : 0;
    }
    // One odd picture in a clip is let go (the very first can be); more is
    // not. Nor is a layer where more than the odd picture is a third or more
    // not green: the gun and a player that close are rare, the map leaking
    // is not.
    return bad <= 1 && static_cast<double>(doubtful) <= std::max(1.0, 0.03 * static_cast<double>(frames)) &&
           all / static_cast<double>(frames) < 0.25;
}

namespace {

// Small pictures of a video for the two checks above, ten a second.
std::vector<unsigned char> movie_sample(const std::filesystem::path& encoder, const std::filesystem::path& folder,
                                        const std::string& video, int timeoutSeconds)
{
    std::error_code ec;
    const std::string out = "layer_check.rgb";
    std::filesystem::remove(folder / out, ec);
    const std::vector<std::string> arguments = {
        "-y", "-loglevel", "error", "-i", video, "-an", "-vf",
        "fps=10,scale=" + std::to_string(kMovieSampleWidth) + ":" + std::to_string(kMovieSampleHeight) +
            ":flags=area,format=rgb24",
        "-f", "rawvideo", out};
    std::vector<unsigned char> pictures;
    if (run_hidden(encoder, arguments, folder, timeoutSeconds, true) == 0) {
        std::ifstream in(folder / out, std::ios::binary);
        pictures.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::filesystem::remove(folder / out, ec);
    return pictures;
}

// WHERE EACH COUNT WORD GOES (17 Dec 2026, master edit). The owner found
// the hype words in the middle of the picture covered the kills. For every
// kill of a clip with a green screen layer, the layer (and the depth layer,
// to tell the other players from the player's own gun) is looked at as tiny
// grey pictures over the second the word is up, and the word is put in the
// first of a few places beside the action that the killed player, their
// fall, the other players and the crosshair do not reach. A clip without
// the layer keeps the place beside the crosshair (kMovieWordX, kMovieWordY).
void movie_place_words(const std::filesystem::path& encoder, const std::filesystem::path& edit,
                       const std::vector<MovieClip>& clips, MoviePlan& plan, bool hype)
{
    constexpr int gw = 64;
    constexpr int gh = 36;
    static const double places[][2] = {{0.25, 0.40}, {0.75, 0.40}, {0.50, 0.20}, {0.25, 0.22}, {0.75, 0.22},
                                       {0.24, 0.66}, {0.76, 0.66}, {0.50, 0.80}, {0.13, 0.40}, {0.87, 0.40}};
    std::error_code ec;
    int measured = 0;
    for (MovieKillMark& mark : plan.kills) {
        if (mark.clip >= clips.size() || mark.clip >= plan.times.size() || plan.times[mark.clip].empty()) {
            continue;
        }
        const MovieClip& clip = clips[mark.clip];
        if (clip.green.empty()) {
            continue;
        }
        std::string word = movie_kill_word(mark, clips, hype);
        if (word.empty()) {
            word = movie_count_word(std::max(1, mark.of));
        }
        const std::vector<MovieSegment>& times = plan.times[mark.clip];
        const double from = std::max(0.0, std::min(clip.seconds - 0.1, movie_source_at(times, mark.at - 0.05)));
        const double until = std::max(from + 0.1, std::min(clip.seconds, movie_source_at(times, mark.at + 1.0)));
        const double scale = static_cast<double>(std::max(2, clip.height)) / 1080.0;
        const bool depth = !clip.depth.empty();
        const std::string out = "word_place.raw";
        std::filesystem::remove(edit / out, ec);
        std::vector<std::string> arguments = {"-y", "-loglevel", "error", "-ss", movie_number(from), "-t",
                                              movie_number(until - from), "-i", "../" + clip.green};
        std::string graph = "[0:v]" + movie_players_head(scale, "w") + ",format=gray";
        if (depth) {
            arguments.insert(arguments.end(), {"-ss", movie_number(from), "-t", movie_number(until - from), "-i",
                                               "../" + clip.depth});
            graph += ",split=2[wa][wb];[1:v]format=gray,lut=y='if(gt(val\\,8)\\,255\\,0)'[wd];"
                     "[wb][wd]blend=all_mode=multiply[wf];[wa][wf]hstack,fps=40,scale=" +
                     std::to_string(2 * gw) + ":" + std::to_string(gh) + ":flags=area[o]";
        } else {
            graph += ",fps=40,scale=" + std::to_string(gw) + ":" + std::to_string(gh) + ":flags=area[o]";
        }
        arguments.insert(arguments.end(), {"-filter_complex", graph, "-map", "[o]", "-an", "-f", "rawvideo", out});
        std::vector<unsigned char> pictures;
        if (run_hidden(encoder, arguments, edit, 300, true) == 0) {
            std::ifstream in(edit / out, std::ios::binary);
            pictures.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        std::filesystem::remove(edit / out, ec);
        const int row = depth ? 2 * gw : gw;
        const std::size_t frame = static_cast<std::size_t>(row * gh);
        if (pictures.size() < frame) {
            continue;
        }
        // How much each little square must be kept clear: any player or
        // the gun 1, the other players 4 (grown by a square), the crosshair 4.
        std::vector<int> any(gw * gh, 0);
        std::vector<int> others(gw * gh, 0);
        for (std::size_t f = 0; f + frame <= pictures.size(); f += frame) {
            for (int y = 0; y < gh; ++y) {
                for (int x = 0; x < gw; ++x) {
                    if (pictures[f + y * row + x] > 40) {
                        any[y * gw + x] = 1;
                    }
                    const int farDot = depth ? pictures[f + y * row + gw + x] : pictures[f + y * row + x];
                    if (farDot > 40) {
                        others[y * gw + x] = 1;
                    }
                }
            }
        }
        std::vector<int> weight(gw * gh, 0);
        for (int y = 0; y < gh; ++y) {
            for (int x = 0; x < gw; ++x) {
                int w = any[y * gw + x];
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int yy = y + dy;
                        const int xx = x + dx;
                        if (yy >= 0 && yy < gh && xx >= 0 && xx < gw && others[yy * gw + xx] != 0) {
                            w = std::max(w, 4);
                        }
                    }
                }
                if (std::fabs((x + 0.5) / gw - 0.5) < 0.08 && std::fabs((y + 0.5) / gh - 0.5) < 0.11) {
                    w = std::max(w, 4);
                }
                weight[y * gw + x] = w;
            }
        }
        const int width = std::max(2, clip.width);
        const int height = std::max(2, clip.height);
        const int size = movie_word_pixels(word, width, height);
        const double halfW = 0.5 * 0.64 * static_cast<double>(word.size()) * size / width + 0.02;
        const double halfH = 0.5 * 0.78 * size / height + 0.02;
        int bestScore = 1 << 30;
        double bestX = kMovieWordX;
        double bestY = kMovieWordY;
        for (const auto& place : places) {
            const double cx = std::max(halfW, std::min(1.0 - halfW, place[0]));
            const double cy = std::max(halfH, std::min(1.0 - halfH, place[1]));
            int score = 0;
            for (int y = static_cast<int>((cy - halfH) * gh); y <= static_cast<int>((cy + halfH) * gh); ++y) {
                for (int x = static_cast<int>((cx - halfW) * gw); x <= static_cast<int>((cx + halfW) * gw); ++x) {
                    if (y >= 0 && y < gh && x >= 0 && x < gw) {
                        score += weight[y * gw + x];
                    }
                }
            }
            if (score < bestScore) {
                bestScore = score;
                bestX = cx;
                bestY = cy;
            }
        }
        mark.wordX = bestX;
        mark.wordY = bestY;
        ++measured;
        log_info("core", "movie: kill at " + movie_number(mark.at, 3) + " s: its word goes at " + movie_number(bestX, 2) +
                             ", " + movie_number(bestY, 2) + " (in the way: " + std::to_string(bestScore) + ")");
    }
    log_info("core", "movie: " + std::to_string(measured) + " kill word(s) placed beside the action");
}

}  // namespace

namespace {

// A file of plain 32-bit sound samples, as ffmpeg writes them.
std::vector<float> movie_read_samples(const std::filesystem::path& file)
{
    std::vector<float> out;
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return out;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    in.seekg(0, std::ios::beg);
    if (size <= 0) {
        return out;
    }
    out.resize(static_cast<std::size_t>(size) / sizeof(float));
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size() * sizeof(float)));
    return out;
}

// The song as plain sound: one channel at 22050 a second for finding its
// beat, and two at 48000 for the mix.
bool movie_read_song(const std::filesystem::path& encoder, const std::filesystem::path& edit,
                     const std::filesystem::path& song, std::vector<float>& mono, std::vector<float>& stereo)
{
    std::error_code ec;
    const std::string file = song.u8string();
    const int a = run_hidden(encoder, {"-y", "-loglevel", "error", "-i", file, "-vn", "-ac", "1", "-ar", "22050", "-f",
                                       "f32le", "song_mono.f32"},
                             edit, 600, true);
    const int b = run_hidden(encoder, {"-y", "-loglevel", "error", "-i", file, "-vn", "-ac", "2", "-ar", "48000", "-f",
                                       "f32le", "song.f32"},
                             edit, 600, true);
    if (a != 0 || b != 0) {
        log_warn("core", "movie: ffmpeg ended with " + std::to_string(a) + " and " + std::to_string(b) +
                             " reading the song " + file);
        return false;
    }
    mono = movie_read_samples(edit / "song_mono.f32");
    stereo = movie_read_samples(edit / "song.f32");
    std::filesystem::remove(edit / "song_mono.f32", ec);
    std::filesystem::remove(edit / "song.f32", ec);
    return !mono.empty() && !stereo.empty();
}

}  // namespace

std::filesystem::path movie_music_folder(const std::filesystem::path& montageFolder)
{
    return montageFolder / kMovieMusicFolder;
}

// The player picked a song: copies it and finds its beat.
MusicPick montage_music_pick(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                             const std::filesystem::path& song)
{
    MusicPick out;
    std::error_code ec;
    const std::filesystem::path montage = montage_folder(settings);
    const std::filesystem::path encoder = launcherDir / "assets" / "tools" / "ffmpeg.exe";
    if (montage.empty()) {
        out.message = "The game's folder is not set, so there is nowhere to keep the song.";
        return out;
    }
    std::string ending = song.extension().u8string();
    for (char& c : ending) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    static const char* const kSongEndings[] = {".mp3", ".wav", ".ogg", ".flac", ".m4a", ".aac", ".opus", ".wma"};
    bool known = false;
    for (const char* known_ending : kSongEndings) {
        known = known || ending == known_ending;
    }
    if (!known) {
        out.message = "That is not a song the launcher can read. Pick an MP3, WAV, OGG, FLAC, M4A, AAC, OPUS or WMA file.";
        return out;
    }
    const auto size = std::filesystem::file_size(song, ec);
    if (ec || size == 0 || size > 300ULL * 1024 * 1024) {
        out.message = ec ? "That song could not be opened." : "That song is too big (300 MB at most).";
        return out;
    }
    const std::filesystem::path folder = movie_music_folder(montage);
    std::filesystem::create_directories(folder, ec);
    std::string stem = montage_file_words(song.stem().u8string());
    if (stem.empty()) {
        stem = "song";
    }
    if (stem.size() > 60) {
        stem.resize(60);
    }
    const std::string name = montage_free_name(folder, stem, ending);
    std::filesystem::copy_file(song, folder / name, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        out.message = "The song could not be copied into the game's cs_montage\\_music folder.";
        return out;
    }
    // Its beat, to show on the page (the edit finds it again from the copy).
    std::vector<float> mono;
    const int code = run_hidden(encoder, {"-y", "-loglevel", "error", "-i", name, "-vn", "-ac", "1", "-ar", "22050",
                                          "-f", "f32le", "pick_mono.f32"},
                                folder, 600, true);
    if (code == 0) {
        mono = movie_read_samples(folder / "pick_mono.f32");
    }
    std::filesystem::remove(folder / "pick_mono.f32", ec);
    if (mono.empty()) {
        std::filesystem::remove(folder / name, ec);
        out.message = "That song could not be read (ffmpeg ended with " + std::to_string(code) + ").";
        return out;
    }
    const MusicBeats beats = music_analyse(mono, 22050);
    out.ok = true;
    out.file = name;
    out.seconds = static_cast<double>(mono.size()) / 22050.0;
    out.bpm = beats.ok ? beats.bpm : 0.0;
    out.message = beats.ok ? "Your movie will be cut to this song at " + movie_number(beats.bpm, 0) +
                                 " beats a minute, over its loudest part."
                           : "No steady beat was found in this song: it will be under the movie, but the cuts will "
                             "not follow it.";
    return out;
}

// CHAMS COLOURS PICKED FOR YOU (18 Dec 2026, the owner's call: "choose a
// colour that contrasts well with what they are looking at"). The clip's
// footage and its X-ray layer are read small (96 by 54, 4 pictures a
// second), and the footage's colour is averaged where the X-ray layer has an
// enemy (red key) and, apart, where it has a team mate (green key): what is
// behind the players where they are drawn. Each is matched against a set of
// strong colours by how far apart they look (CIE Lab distance, brightness
// counted double), and the farthest wins. Cyan is not in the set: the X-ray look's world lines are
// cyan. The team's colour must also look clearly different from the
// enemy's. Returns #RRGGBB for the enemy and the team; white for both if the
// clip could not be read.
namespace {
struct ChamsLab {
    double l, a, b;
};
ChamsLab chams_lab(double r, double g, double b)
{
    const auto lin = [](double c) {
        c /= 255.0;
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    const double R = lin(r), G = lin(g), B = lin(b);
    const double x = (0.4124 * R + 0.3576 * G + 0.1805 * B) / 0.95047;
    const double y = 0.2126 * R + 0.7152 * G + 0.0722 * B;
    const double z = (0.0193 * R + 0.1192 * G + 0.9505 * B) / 1.08883;
    const auto f = [](double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0; };
    return {116.0 * f(y) - 16.0, 500.0 * (f(x) - f(y)), 200.0 * (f(y) - f(z))};
}
// How far apart two colours look. Against what is behind the players a
// difference in brightness counts double (lightWeight 2): a purple as dark as
// the wall behind it is a different colour but hard to spot on a small,
// far away player.
double chams_apart(const ChamsLab& one, const ChamsLab& two, double lightWeight = 1.0)
{
    const double l = lightWeight * (one.l - two.l);
    return std::sqrt(l * l + (one.a - two.a) * (one.a - two.a) + (one.b - two.b) * (one.b - two.b));
}
}  // namespace

// Finds the colours of the outline layers by looking at the pictures.
std::pair<std::string, std::string> movie_chams_auto(const std::filesystem::path& encoder,
                                                     const std::filesystem::path& edit, const MovieClip& clip)
{
    const std::pair<std::string, std::string> plain = {"#FFFFFF", "#FFFFFF"};
    if (clip.xray.empty()) {
        return plain;
    }
    const int w = 96;
    const int h = 54;
    std::error_code ec;
    const std::filesystem::path sample = edit / "chams_sample.raw";
    std::filesystem::remove(sample, ec);
    const int code = run_hidden(
        encoder,
        {"-y", "-loglevel", "error", "-i", clip.footage, "-i", clip.xray, "-filter_complex",
         "[0:v]fps=4,scale=" + std::to_string(w) + ":" + std::to_string(h) + ":flags=area,format=rgb24[a];[1:v]fps=4,scale=" +
             std::to_string(w) + ":" + std::to_string(h) + ":flags=area,format=rgb24[b];[a][b]hstack=inputs=2",
         "-f", "rawvideo", "-pix_fmt", "rgb24", "chams_sample.raw"},
        edit, 300, true);
    const std::string bytes = read_file(sample);
    std::filesystem::remove(sample, ec);
    const std::size_t frame = static_cast<std::size_t>(2 * w) * h * 3;
    if (code != 0 || bytes.size() < frame) {
        log_warn("core", "movie: the chams colours could not be picked from " + clip.xray + ", white is used");
        return plain;
    }
    double sum[2][3] = {{0, 0, 0}, {0, 0, 0}};
    double weight[2] = {0, 0};
    double all[3] = {0, 0, 0};
    double allCount = 0;
    for (std::size_t at = 0; at + frame <= bytes.size(); at += frame) {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const unsigned char* foot = reinterpret_cast<const unsigned char*>(bytes.data()) + at +
                                            (static_cast<std::size_t>(y) * 2 * w + x) * 3;
                const unsigned char* key = foot + static_cast<std::size_t>(w) * 3;
                for (int c = 0; c < 3; ++c) {
                    all[c] += foot[c];
                }
                allCount += 1;
                // red key: an enemy; green key: a team mate
                const double enemy = std::max(0.0, (key[0] - 40.0) / 215.0);
                const double mate = std::max(0.0, (key[1] - 40.0) / 215.0);
                for (int c = 0; c < 3; ++c) {
                    sum[0][c] += foot[c] * enemy;
                    sum[1][c] += foot[c] * mate;
                }
                weight[0] += enemy;
                weight[1] += mate;
            }
        }
    }
    const auto behind = [&](int who) {
        if (weight[who] > 0.5) {
            return chams_lab(sum[who][0] / weight[who], sum[who][1] / weight[who], sum[who][2] / weight[who]);
        }
        return chams_lab(all[0] / allCount, all[1] / allCount, all[2] / allCount);
    };
    struct Choice {
        const char* hex;
        double r, g, b;
    };
    static const Choice kChoices[] = {
        {"#FFFFFF", 255, 255, 255}, {"#FF2BD6", 255, 43, 214}, {"#FF2A2A", 255, 42, 42}, {"#FFE629", 255, 230, 41},
        {"#4DFF4D", 77, 255, 77},   {"#FF8A00", 255, 138, 0},  {"#3D6BFF", 61, 107, 255}, {"#9B3DFF", 155, 61, 255},
    };
    const ChamsLab enemyBehind = behind(0);
    const ChamsLab mateBehind = behind(1);
    std::size_t enemy = 0;
    double best = -1.0;
    for (std::size_t i = 0; i < std::size(kChoices); ++i) {
        const double apart = chams_apart(chams_lab(kChoices[i].r, kChoices[i].g, kChoices[i].b), enemyBehind, 2.0);
        if (apart > best) {
            best = apart;
            enemy = i;
        }
    }
    const ChamsLab enemyLab = chams_lab(kChoices[enemy].r, kChoices[enemy].g, kChoices[enemy].b);
    std::size_t mate = enemy;
    double bestMate = -1.0;
    for (std::size_t i = 0; i < std::size(kChoices); ++i) {
        const ChamsLab lab = chams_lab(kChoices[i].r, kChoices[i].g, kChoices[i].b);
        if (i == enemy || chams_apart(lab, enemyLab) < 60.0) {
            continue;
        }
        const double apart = chams_apart(lab, mateBehind, 2.0);
        if (apart > bestMate) {
            bestMate = apart;
            mate = i;
        }
    }
    log_info("core", "movie: chams colours picked for " + clip.xray + ": enemies " + kChoices[enemy].hex + ", team " +
                         kChoices[mate].hex);
    return {kChoices[enemy].hex, kChoices[mate].hex};
}

// The edit itself: `clips` (file names inside `parts`) into one video in
// `outFolder`. Takes minutes to hours; says how far it is in montage_status().
MovieResult movie_make(const std::filesystem::path& launcherDir, const std::filesystem::path& outFolder,
                       const std::filesystem::path& parts, const std::vector<MovieClip>& found,
                       const MontageOptions& options, const std::string& player)
{
    MovieResult result;
    std::error_code ec;
    const std::filesystem::path encoder = launcherDir / "assets" / "tools" / "ffmpeg.exe";
    if (!std::filesystem::exists(encoder, ec)) {
        result.message = "This launcher has no video encoder (assets\\tools\\ffmpeg.exe), so the frag movie could "
                         "not be made. The filmed clips are kept.";
        return result;
    }
    // Only clips whose footage is still there.
    std::vector<MovieClip> clips;
    for (const MovieClip& clip : found) {
        if (!clip.footage.empty() && std::filesystem::exists(parts / clip.footage, ec)) {
            MovieClip kept = clip;
            if (!kept.depth.empty() && !std::filesystem::exists(parts / kept.depth, ec)) {
                kept.depth.clear();
            }
            if (!kept.green.empty() && !std::filesystem::exists(parts / kept.green, ec)) {
                kept.green.clear();
            }
            if (!kept.xray.empty() && !std::filesystem::exists(parts / kept.xray, ec)) {
                kept.xray.clear();
            }
            clips.push_back(std::move(kept));
        }
    }
    std::vector<std::size_t> mains;
    for (std::size_t i = 0; i < clips.size(); ++i) {
        if (!clips[i].victim) {
            mains.push_back(i);
        }
    }
    if (mains.empty()) {
        result.message = "There are no filmed clips to make a frag movie from.";
        return result;
    }
    const auto startedAt = std::chrono::steady_clock::now();
    const std::filesystem::path edit = parts / kMovieEditFolder;
    std::filesystem::remove_all(edit, ec);
    std::filesystem::create_directories(edit, ec);
    if (ec) {
        result.message = "The frag movie's working folder could not be made in the game folder.";
        return result;
    }
    // Each clip's layers are looked at before they are trusted (see
    // movie_depth_usable): one that is not what it should be is left out, and
    // that clip is edited without the effects it feeds.
    int noDepth = 0;
    int noPlayers = 0;
    for (std::size_t n = 0; n < mains.size() && !g_stopFilming.load(); ++n) {
        MovieClip& clip = clips[mains[n]];
        montage_status_set("encoding",
                           "Editing your frag movie: checking the layers of clip " + std::to_string(n + 1) + " of " +
                               std::to_string(mains.size()) + "...",
                           1);
        const int allowed = static_cast<int>(std::min(3600.0, 300.0 + clip.seconds * clip.framesPerSecond * 0.5));
        if (!clip.depth.empty() && options.movieDepth && options.hud != 2 &&
            !movie_depth_usable(movie_sample(encoder, edit, "../" + clip.depth, allowed))) {
            log_warn("core", "movie: the depth layer of \"" + clip.footage + "\" is not a picture of distance (it "
                             "has colour in it, or is one flat grey), so that clip is edited without depth effects");
            clip.depth.clear();
            ++noDepth;
        }
        if (!clip.green.empty() && options.moviePlayers &&
            !movie_green_usable(movie_sample(encoder, edit, "../" + clip.green, allowed))) {
            log_warn("core", "movie: the green screen layer of \"" + clip.footage + "\" lets the map through, so "
                             "that clip is edited without player effects");
            clip.green.clear();
            ++noPlayers;
        }
    }
    // THE SOUND SYNC POINTS of every clip (17 Dec 2026): its kills on their
    // gunshots, its sniper bolts and its magazines, found in its own sound.
    // Each clip's sound is kept too: the movie's game sound is made from it.
    std::vector<std::vector<float>> clipSounds(clips.size());
    int bolts = 0;
    int mags = 0;
    for (std::size_t index = 0; index < clips.size() && !g_stopFilming.load(); ++index) {
        MovieClip& clip = clips[index];
        const std::string sound = "sound_" + std::to_string(index) + ".f32";
        if (run_hidden(encoder, {"-y", "-loglevel", "error", "-i", "../" + clip.footage, "-vn", "-ac", "2", "-ar",
                                 "48000", "-f", "f32le", sound},
                       edit, 900, true) == 0) {
            clipSounds[index] = movie_read_samples(edit / sound);
        }
        std::filesystem::remove(edit / sound, ec);
        if (clip.victim) {
            continue;
        }
        std::vector<float> mono(clipSounds[index].size() / 2);
        for (std::size_t i = 0; i < mono.size(); ++i) {
            mono[i] = 0.5f * (clipSounds[index][2 * i] + clipSounds[index][2 * i + 1]);
        }
        clip.syncs = movie_sync_points(clip, mono, 48000);
        for (const MovieSync& sync : clip.syncs) {
            bolts += sync.kind == kMovieSyncBolt ? 1 : 0;
            mags += sync.kind == kMovieSyncMag ? 1 : 0;
        }
    }
    log_info("core", "movie: sound sync points found: " + std::to_string(bolts) + " sniper bolt(s), " +
                         std::to_string(mags) + " magazine(s), besides the kills");
    // THE GLITCHES of every clip (17 Dec 2026): the footage and its green
    // screen layer looked at as tinyName grey pictures, and every moment the
    // game's camera jumped away and back is left out of the movie.
    int glitches = 0;
    for (std::size_t index = 0; index < clips.size() && !g_stopFilming.load(); ++index) {
        MovieClip& clip = clips[index];
        clip.glitches.clear();
        for (const std::string& video : {clip.footage, clip.green}) {
            if (video.empty()) {
                continue;
            }
            const std::string tinyName = "glitch_" + std::to_string(index) + ".raw";
            if (run_hidden(encoder, {"-y", "-loglevel", "error", "-i", "../" + video, "-an", "-vf",
                                     "scale=64:36,format=gray", "-f", "rawvideo", tinyName},
                           edit, 900, true) == 0) {
                std::vector<unsigned char> pictures;
                std::ifstream in(edit / tinyName, std::ios::binary);
                pictures.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                const double rate = clip.framesPerSecond > 0 ? clip.framesPerSecond : 240.0;
                for (const auto& found : movie_glitches(pictures, 64, 36, rate)) {
                    clip.glitches.push_back(found);
                }
            }
            std::filesystem::remove(edit / tinyName, ec);
        }
        std::sort(clip.glitches.begin(), clip.glitches.end());
        glitches += static_cast<int>(clip.glitches.size());
    }
    log_info("core", "movie: " + std::to_string(glitches) +
                         " moment(s) where the game's camera jumped away and back are left out");
    // The order, of the clips themselves (the victims' views are cut in
    // where their kills are).
    std::vector<std::size_t> order;
    {
        std::vector<MovieClip> only;
        for (const std::size_t index : mains) {
            only.push_back(clips[index]);
        }
        for (const std::size_t place : movie_order(only, options.movieOrder)) {
            order.push_back(mains[place]);
        }
    }

    // THE SONG: its beat, and the stretch of it the movie is laid over.
    double beat = options.movieTempo > 0 ? 60.0 / options.movieTempo : 60.0 / 128.0;
    MusicBeats beats;
    std::vector<float> song;
    std::string songName;
    bool songTrouble = false;
    if (!options.movieMusic.empty()) {
        montage_status_set("encoding", "Editing your frag movie: finding the beat of your music...", 1);
        const std::filesystem::path file = movie_music_folder(parts.parent_path()) / std::filesystem::u8path(options.movieMusic);
        std::vector<float> mono;
        if (!std::filesystem::exists(file, ec)) {
            log_warn("core", "movie: the music " + file.u8string() + " is not there any more; the movie has the game's "
                             "sound only");
            songTrouble = true;
        } else if (!movie_read_song(encoder, edit, file, mono, song)) {
            songTrouble = true;
            song.clear();
        } else {
            beats = music_analyse(mono, 22050);
            if (beats.ok) {
                beat = beats.beat;
                songName = options.movieMusic;
                log_info("core", "movie: the music " + options.movieMusic + " is " + movie_number(beats.bpm, 1) +
                                     " beats a minute, its first bar at " + movie_number(beats.first, 2) + " s");
            } else {
                log_warn("core", "movie: no steady beat was found in " + options.movieMusic +
                                     "; the movie is cut to 128 beats a minute and the song laid from its start");
                songName = options.movieMusic;
            }
        }
    }

    MoviePlan plan = movie_plan(clips, order, options, beat);
    if (plan.shots.empty()) {
        result.message = "There is nothing to make a frag movie from in the filmed clips.";
        std::filesystem::remove_all(edit, ec);
        return result;
    }
    if (options.moviePlayers) {
        montage_status_set("encoding", "Editing your frag movie: finding room for the kill words...", 2);
        movie_place_words(encoder, edit, clips, plan, movie_look(options.movieLook).hype);
    }
    // The movie's own font: a heavy one for the counts and the title. (17 Dec
    // 2026: it was looked for in assets\fonts, which the game folder never
    // has, so every player's movie stopped here. It now ships in assets\clip
    // as Fraunces Soft Black, the brand's font, and Windows' own heavy fonts
    // stand in if that is ever missing.)
    {
        std::vector<std::filesystem::path> fonts = {launcherDir / "assets" / "clip" / "movie_title.ttf",
                                                    launcherDir / "assets" / "fonts" / "CreatoDisplay-Black.otf"};
#ifdef _WIN32
        wchar_t windows[MAX_PATH] = {};
        if (GetWindowsDirectoryW(windows, MAX_PATH) > 0) {
            fonts.push_back(std::filesystem::path(windows) / "Fonts" / "seguibl.ttf");
            fonts.push_back(std::filesystem::path(windows) / "Fonts" / "arialbd.ttf");
        }
#endif
        bool fontFound = false;
        for (const std::filesystem::path& font : fonts) {
            std::error_code copyError;
            if (std::filesystem::exists(font, copyError) &&
                std::filesystem::copy_file(font, edit / "movie_bold.otf", std::filesystem::copy_options::overwrite_existing,
                                           copyError) &&
                !copyError) {
                fontFound = true;
                break;
            }
        }
        // HYPE: its words use a heavy plain font (Creato Display Black) when
        // the launcher has it, and the movie's own font when it does not.
        if (fontFound) {
            std::error_code hypeError;
            const std::filesystem::path hypeFont = launcherDir / "assets" / "clip" / "movie_hype.otf";
            if (!std::filesystem::exists(hypeFont, hypeError) ||
                !std::filesystem::copy_file(hypeFont, edit / "movie_hype.otf",
                                            std::filesystem::copy_options::overwrite_existing, hypeError) ||
                hypeError) {
                std::filesystem::copy_file(edit / "movie_bold.otf", edit / "movie_hype.otf",
                                           std::filesystem::copy_options::overwrite_existing, hypeError);
            }
        }
        if (!fontFound) {
            result.message = "The frag movie's font (assets\\clip\\movie_title.ttf) is missing from the launcher, "
                             "and no Windows font could stand in for it.";
            std::filesystem::remove_all(edit, ec);
            return result;
        }
    }
    // The clips' files are one folder up from where the shots are made.
    std::vector<MovieClip> here = clips;
    for (MovieClip& clip : here) {
        clip.footage = "../" + clip.footage;
        clip.depth = clip.depth.empty() ? std::string() : "../" + clip.depth;
        clip.green = clip.green.empty() ? std::string() : "../" + clip.green;
        clip.xray = clip.xray.empty() ? std::string() : "../" + clip.xray;
    }
    const int width = std::max(2, clips[order.front()].width) / 2 * 2;
    const int height = std::max(2, clips[order.front()].height) / 2 * 2;
    std::vector<std::string> pieces;
    int plain = 0;
    int filled = 0;
    // The title the shots size their words by: the player's own name when
    // no title was given, as movie_shot_words writes it.
    MontageOptions shotOptions = options;
    if (shotOptions.movieTitle.empty()) {
        shotOptions.movieTitle = player.empty() ? std::string("FRAG MOVIE") : player;
    }
    std::map<std::size_t, std::pair<std::string, std::string>> chamsColours;
    for (std::size_t n = 0; n < plan.shots.size(); ++n) {
        if (g_stopFilming.load()) {
            result.message = "The frag movie was stopped because the launcher was closed. The filmed clips are kept: "
                             "press Edit again to make it.";
            std::filesystem::remove_all(edit, ec);
            return result;
        }
        const MovieShot& shot = plan.shots[n];
        montage_status_set("encoding",
                           "Editing your frag movie: shot " + std::to_string(n + 1) + " of " +
                               std::to_string(plan.shots.size()) + "...",
                           2 + static_cast<int>(92.0 * static_cast<double>(n) / static_cast<double>(plan.shots.size())));
        for (const auto& words : movie_shot_words(plan, n, clips, options, player)) {
            write_file(edit / words.first, words.second);
        }
        char name[32];
        std::snprintf(name, sizeof(name), "shot_%03d.mp4", static_cast<int>(n + 1));
        const MovieClip& clip = clips[std::min(shot.clip, clips.size() - 1)];
        // The chams colours for this clip, picked once per clip
        // (movie_chams_auto) unless the player picked their own.
        MontageOptions thisShot = shotOptions;
        if (options.movieXray && options.movieXrayAuto) {
            const std::size_t which = std::min(shot.clip, here.size() - 1);
            if (!here[which].xray.empty()) {
                auto found = chamsColours.find(which);
                if (found == chamsColours.end()) {
                    found = chamsColours.emplace(which, movie_chams_auto(encoder, edit, here[which])).first;
                }
                thisShot.movieXrayEnemy = found->second.first;
                thisShot.movieXrayTeam = found->second.second;
            }
        }
        const double bigger = std::max(1.0, static_cast<double>(clip.width) * clip.height / (1920.0 * 1080.0));
        const int allowed = static_cast<int>(std::min(6.0 * 3600.0, 900.0 + (shot.end - shot.start) * 240.0 * 6.0 * bigger));
        bool made = false;
        for (int level = 0; level <= 2 && !made; ++level) {
            std::filesystem::remove(edit / name, ec);
            const int code = run_hidden(encoder, movie_shot_arguments(plan, n, here, thisShot, level, name), edit, allowed, true);
            made = code == 0 && std::filesystem::exists(edit / name, ec) && std::filesystem::file_size(edit / name, ec) > 0;
            if (!made) {
                log_warn("core", "movie: ffmpeg ended with " + std::to_string(code) + " on shot " + std::to_string(n + 1) +
                                     " (" + clip.footage + ") at level " + std::to_string(level) +
                                     (level < 2 ? "; trying it again with fewer effects" : "; it is filled with black"));
            } else if (level > 0) {
                ++plain;
            }
        }
        if (!made) {
            // A shot that cannot be made at all is filled with black for its
            // length, so everything after it stays on the beat.
            const int frames = std::max(1, static_cast<int>(std::lround((shot.end - shot.start) * kMovieRate)));
            std::vector<std::string> fill = {"-y", "-loglevel", "error", "-f", "lavfi", "-i",
                                             "color=c=black:s=" + std::to_string(width) + "x" + std::to_string(height) +
                                                 ":r=" + std::to_string(kMovieRate) + ":d=" +
                                                 movie_number(shot.end - shot.start + 1.0),
                                             "-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-map", "0:v",
                                             "-map", "1:a", "-vf", "format=yuv420p"};
            const std::vector<std::string> tail = movie_encode_tail(frames, name);
            fill.insert(fill.end(), tail.begin(), tail.end());
            if (run_hidden(encoder, fill, edit, 600, true) != 0) {
                result.message = "A shot of the frag movie could not be made, not even as black. The launcher's log says "
                                 "what ffmpeg reported. The filmed clips are kept.";
                return result;
            }
            ++filled;
        }
        pieces.push_back(name);
    }
    double seconds = plan.seconds;
    // THE ENDING.
    if (options.movieEnding) {
        const std::filesystem::path logo = launcherDir / "assets" / "clip" / "outro_logo.png";
        std::filesystem::copy_file(logo, edit / "movie_logo.png", std::filesystem::copy_options::overwrite_existing, ec);
        if (!ec && std::filesystem::exists(edit / "movie_logo.png", ec)) {
            montage_status_set("encoding", "Editing your frag movie: the ending...", 95);
            const int code = run_hidden(encoder, movie_ending_arguments(width, height, "movie_logo.png", "ending.mp4"),
                                        edit, 900, true);
            if (code == 0 && std::filesystem::exists(edit / "ending.mp4", ec)) {
                pieces.push_back("ending.mp4");
                seconds += kMovieEndingSeconds;
            } else {
                log_warn("core", "movie: ffmpeg ended with " + std::to_string(code) +
                                     " making the ending; the movie is made without one");
                std::filesystem::remove(edit / "ending.mp4", ec);
            }
        }
    }
    // JOINED into one video, with the game's sound.
    montage_status_set("encoding", "Editing your frag movie: joining it together...", 96);
    std::string list;
    for (const std::string& piece : pieces) {
        list += "file '" + piece + "'\n";
    }
    if (!write_file(edit / "join_list.txt", list) ||
        run_hidden(encoder, movie_join_arguments("join_list.txt", "joined.mp4"), edit, 3600, true) != 0 ||
        !std::filesystem::exists(edit / "joined.mp4", ec)) {
        result.message = "The shots were edited but could not be joined into one video. The launcher's log says what "
                         "ffmpeg reported. The filmed clips are kept.";
        return result;
    }
    // THE SOUND: the game's own and the song, taking turns.
    montage_status_set("encoding", "Editing your frag movie: mixing the sound...", 98);
    for (MovieSoundMoment& moment : plan.sound) {
        if (moment.kind == kMovieSoundOutro) {
            moment.to = std::max(moment.to, seconds - 0.1);  // the song fades under the logo too
        }
    }
    std::string name = montage_file_words(options.movieTitle.empty() ? player : options.movieTitle);
    if (name.size() > 60) {
        name.resize(60);
    }
    int kills = 0;
    for (const MovieKillMark& kill : plan.kills) {
        kills += kill.clip < clips.size() ? 1 : 0;
    }
    name += std::string(name.empty() ? "" : " ") + "frag movie " + std::to_string(kills) + (kills == 1 ? " kill" : " kills");
    std::filesystem::create_directories(outFolder, ec);
    const std::filesystem::path output = outFolder / montage_free_name(outFolder, name, ".mp4");
    bool mixed = false;
    {
        // The game's sound, made from the clips' own (see movie_game_sound).
        const std::vector<float> game = movie_game_sound(plan, clipSounds, 48000, seconds);
        const double start = beats.ok ? music_pick_start(beats, plan.drop, seconds) : 0.0;
        if (!song.empty()) {
            log_info("core", "movie: the song is laid from " + movie_number(start, 2) + " s");
        }
        const std::vector<float> mix = music_mix(game, song, start, 48000, plan, seconds);
        mixed = music_write_wav(edit / "mix.wav", mix, 48000) &&
                run_hidden(encoder, {"-y", "-loglevel", "error", "-i", "joined.mp4", "-i", "mix.wav", "-map", "0:v",
                                     "-map", "1:a", "-c:v", "copy", "-c:a", "aac", "-b:a", "320k", "-ar", "48000",
                                     "-movflags", "+faststart", output.u8string()},
                           edit, 3600, true) == 0 &&
                std::filesystem::exists(output, ec);
    }
    if (!mixed) {
        log_warn("core", "movie: the sound could not be mixed; the movie keeps the game's sound only");
        songTrouble = songTrouble || !song.empty();
        std::filesystem::remove(output, ec);
        std::filesystem::rename(edit / "joined.mp4", output, ec);
        if (ec || !std::filesystem::exists(output, ec)) {
            result.message = "The frag movie was edited but could not be saved. The filmed clips are kept.";
            return result;
        }
    }
    std::filesystem::remove_all(edit, ec);
    result.ok = true;
    result.file = narrow_name_or_empty(output.filename());
    result.kills = kills;
    result.seconds = seconds;
    result.plain = plain;
    const int whole = static_cast<int>(seconds + 0.5);
    result.message = "Your frag movie is ready: " + result.file + " (" +
                     (whole >= 60 ? std::to_string(whole / 60) + " min " : std::string()) +
                     std::to_string(whole % 60) + " s, " + std::to_string(kills) + (kills == 1 ? " kill)." : " kills).");
    if (!songName.empty() && mixed) {
        result.message += beats.ok ? " It is cut to your music (" + movie_number(beats.bpm, 0) +
                                         " beats a minute), from its loudest part."
                                   : " Your music is under it, but no steady beat was found in it, so the cuts do not "
                                     "follow it.";
    } else if (songTrouble) {
        result.message += " Your music could not be read, so it has the game's sound only.";
    } else {
        result.message += " It has the game's sound only: pick your own music to have it cut to a song.";
    }
    if (plain > 0) {
        result.message += " " + std::to_string(plain) + (plain == 1 ? " shot has" : " shots have") +
                          " fewer effects than the rest (the launcher's log says why).";
    }
    if (filled > 0) {
        result.message += " " + std::to_string(filled) +
                          (filled == 1 ? " shot could not be made and is black." : " shots could not be made and are black.");
    }
    if (noDepth > 0) {
        result.message += " " + std::to_string(noDepth) + (noDepth == 1 ? " clip was" : " clips were") +
                          " edited without depth effects, because the depth layer did not come out as a picture "
                          "of distance.";
    }
    if (noPlayers > 0) {
        result.message += " " + std::to_string(noPlayers) + (noPlayers == 1 ? " clip was" : " clips were") +
                          " edited without player effects, because the green screen layer let the map through.";
    }
    result.noDepth = noDepth;
    result.noPlayers = noPlayers;
    log_info("core", "movie: made " + output.u8string() + " from " + std::to_string(order.size()) + " clips and " +
                         std::to_string(plan.shots.size()) + " shots in " +
                         seconds_text(std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt).count()) +
                         " s");
    return result;
}

namespace {

// ---------------------------------------------------------------------------
// The movie being filmed (see MovieSession above).

// Called when a film list that is a movie starts.
void movie_session_begin(const MontageOptions& options)
{
    std::lock_guard<std::mutex> lock(g_movieMutex);
    g_movie = MovieSession();
    g_movie.active = true;
    g_movie.options = options;
}

bool movie_session_active()
{
    std::lock_guard<std::mutex> lock(g_movieMutex);
    return g_movie.active;
}

// Where one run of a movie puts its videos: csgo\cs_montage\_movie. The last
// movie's working files go when the first run of a new one asks.
std::filesystem::path movie_parts_for_run(const std::filesystem::path& gameRoot, const std::string& player)
{
    const std::filesystem::path parts = movie_folder_in(gameRoot / "csgo" / kMontageFolderName);
    std::lock_guard<std::mutex> lock(g_movieMutex);
    std::error_code ec;
    if (g_movie.active && !g_movie.cleared) {
        std::filesystem::remove_all(parts, ec);
        g_movie.cleared = true;
    }
    std::filesystem::create_directories(parts, ec);
    g_movie.parts = parts;
    if (g_movie.player.empty()) {
        g_movie.player = player;
    }
    return parts;
}

// The end of one run: every stretch whose footage was made joins the movie.
void movie_collect(Job& job)
{
    if (job.options.output != 3) {
        return;
    }
    std::vector<MovieClip> clips;
    for (const auto& entry : job.footageByIndex) {
        const std::size_t index = entry.first;
        if (index >= job.filmTicks.size()) {
            continue;
        }
        MovieClip clip;
        clip.footage = narrow_name_or_empty(entry.second.filename());
        if (clip.footage.empty()) {
            continue;
        }
        const auto depth = job.depthByIndex.find(index);
        if (depth != job.depthByIndex.end()) {
            clip.depth = narrow_name_or_empty(depth->second.filename());
        }
        const auto green = job.greenByIndex.find(index);
        if (green != job.greenByIndex.end()) {
            clip.green = narrow_name_or_empty(green->second.filename());
        }
        const auto xray = job.xrayByIndex.find(index);
        if (xray != job.xrayByIndex.end()) {
            clip.xray = narrow_name_or_empty(xray->second.filename());
        } else {
            // The filming pass names it "<footage> xray.mp4" beside the
            // footage; picked up from there when the run did not note it.
            std::error_code seeError;
            const std::filesystem::path see =
                entry.second.parent_path() / std::filesystem::u8path(entry.second.stem().u8string() + " xray.mp4");
            if (std::filesystem::exists(see, seeError)) {
                clip.xray = narrow_name_or_empty(see.filename());
            }
        }
        const double rate = job.tickRate >= 16.0 && job.tickRate <= 256.0 ? job.tickRate : 64.0;
        clip.seconds = static_cast<double>(job.filmTicks[index].second - job.filmTicks[index].first) / rate;
        clip.framesPerSecond = job.framesPerSecond;
        clip.width = job.pictureWidth;
        clip.height = job.pictureHeight;
        clip.map = job.mapName;
        clip.victim = job.options.movieVictimRun;
        if (index < job.pieceKills.size()) {
            for (const MontageKill& kill : job.pieceKills[index]) {
                MovieKill one;
                one.at = static_cast<double>(kill.tick - job.filmTicks[index].first) / rate;
                one.tick = kill.tick;
                one.weapon = kill.weapon;
                one.victimId = kill.victimId;
                one.headshot = kill.headshot;
                one.wallbang = kill.wallbang;
                one.smoke = kill.smoke;
                one.noscope = kill.noscope;
                one.blind = kill.blind;
                one.air = kill.air;
                clip.kills.push_back(one);
                clip.round = clip.round == 0 ? kill.round : clip.round;
                clip.versus = std::max(clip.versus, kill.versus);
                if (clip.victim) {
                    break;  // a victim's view is filmed through the first kill's victim only
                }
            }
        }
        // THE SOUND SYNC (17 Dec 2026): the gunshots and reloads inside the
        // footage. A victim's view has none (its sounds are the victim's).
        if (!clip.victim) {
            for (const MontageSound& sound : job.sounds) {
                if (sound.tick < job.filmTicks[index].first || sound.tick > job.filmTicks[index].second) {
                    continue;
                }
                MovieSound one;
                one.at = static_cast<double>(sound.tick - job.filmTicks[index].first) / rate;
                one.kind = sound.kind;
                one.weapon = sound.weapon;
                clip.sounds.push_back(std::move(one));
            }
        }
        clips.push_back(std::move(clip));
    }
    std::lock_guard<std::mutex> lock(g_movieMutex);
    if (!g_movie.active) {
        return;
    }
    g_movie.clips.insert(g_movie.clips.end(), clips.begin(), clips.end());
    // The list is saved after every run, so whatever was filmed can still be
    // edited if the PC is switched off part way through the rest.
    if (!g_movie.parts.empty()) {
        write_file(g_movie.parts / kMovieProjectName, movie_project_text(g_movie.clips, g_movie.player));
    }
    log_info("core", "movie: " + std::to_string(clips.size()) + " more clips filmed, " +
                         std::to_string(g_movie.clips.size()) + " so far");
}

// A movie's film list, with any recording whose kills come to more footage
// than one run can hold split into several runs.
void movie_split_requests(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                          std::vector<MontageRequest>& requests, std::vector<std::string>& labels)
{
    std::vector<MontageRequest> out;
    std::vector<std::string> names;
    for (std::size_t i = 0; i < requests.size(); ++i) {
        MontageRequest& request = requests[i];
        const std::string label = i < labels.size() ? labels[i] : std::string();
        const MontageOptions options = montage_checked(movie_film_options(request.options));
        std::vector<std::vector<long long>> runs;
        try {
            const MontageRecording found = montage_read(settings, launcherDir, request);
            if (found.ok) {
                runs = movie_split_ticks(request.killTicks, found.tickRate, options.secondsBefore, options.secondsAfter,
                                         options.layerGreen ? kMovieRunMatteSeconds : kMovieRunSeconds);
            }
        } catch (...) {
        }
        if (runs.size() < 2) {
            // One run, or a recording that could not be read: left as it is
            // (the filming itself says what is wrong with it).
            out.push_back(std::move(request));
            names.push_back(label);
            continue;
        }
        for (std::size_t part = 0; part < runs.size(); ++part) {
            MontageRequest one = request;
            one.killTicks = runs[part];
            out.push_back(std::move(one));
            names.push_back((label.empty() ? std::string("recording ") + std::to_string(i + 1) : label) + ", part " +
                            std::to_string(part + 1) + " of " + std::to_string(runs.size()));
        }
    }
    // THE VICTIMS' VIEWS (the evening of 12 Dec 2026): from a server
    // recording, every kill once more through the eyes of the player who was
    // shot, as a last, short run of its own for each recording.
    const std::size_t clipRuns = out.size();
    for (std::size_t i = 0; i < clipRuns; ++i) {
        const MontageRequest& request = out[i];
        if (!request.serverRecording || !request.options.movieVictims || request.options.movieVictimRun) {
            continue;
        }
        bool seen = false;
        for (std::size_t j = clipRuns; j < out.size(); ++j) {
            seen = seen || out[j].recording == request.recording;
        }
        if (seen) {
            for (std::size_t j = clipRuns; j < out.size(); ++j) {
                if (out[j].recording == request.recording) {
                    out[j].killTicks.insert(out[j].killTicks.end(), request.killTicks.begin(), request.killTicks.end());
                }
            }
            continue;
        }
        MontageRequest victims = request;
        victims.options.movieVictimRun = true;
        out.push_back(victims);
        const std::string label = i < names.size() ? names[i] : std::string();
        const std::size_t part = label.find(", part ");
        names.push_back((part == std::string::npos ? label : label.substr(0, part)) + ", the victims' views");
    }
    requests = std::move(out);
    labels = std::move(names);
}

// A movie that will not be edited after all (the launcher is closing).
void movie_session_drop()
{
    std::lock_guard<std::mutex> lock(g_movieMutex);
    g_movie = MovieSession();
}

// The end of a movie's film list: the edit.
MovieResult movie_session_finish(const std::filesystem::path& launcherDir)
{
    MovieSession session;
    {
        std::lock_guard<std::mutex> lock(g_movieMutex);
        session = g_movie;
        g_movie = MovieSession();
    }
    MovieResult result;
    if (session.clips.empty() || session.parts.empty()) {
        result.message = "No clips were filmed, so there is no frag movie.";
        return result;
    }
    try {
        return movie_make(launcherDir, session.parts.parent_path(), session.parts, session.clips, session.options,
                          session.player);
    } catch (const std::exception& exception) {
        log_warn("core", std::string("movie: the edit stopped on an error: ") + exception.what());
    } catch (...) {
    }
    result.message = "The frag movie could not be edited. The filmed clips are kept: press Edit again to try again.";
    return result;
}

}  // namespace

// Lists the parts of a finished film.
MovieParts movie_parts(const GameLaunchSettings& settings)
{
    MovieParts out;
    const std::filesystem::path montage = montage_folder(settings);
    if (montage.empty()) {
        return out;
    }
    const std::filesystem::path parts = movie_folder_in(montage);
    std::error_code ec;
    std::vector<MovieClip> clips;
    std::string player;
    if (!movie_project_from(read_file(parts / kMovieProjectName), clips, player)) {
        return out;
    }
    for (const MovieClip& clip : clips) {
        if (std::filesystem::exists(parts / clip.footage, ec)) {
            ++out.clips;
        }
    }
    out.there = out.clips > 0;
    for (std::filesystem::directory_iterator it(parts, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        if (it->is_regular_file(one)) {
            out.bytes += static_cast<long long>(it->file_size(one));
        }
    }
    return out;
}

// Deletes them. False while anything is being filmed or edited.
bool movie_parts_remove(const GameLaunchSettings& settings)
{
    if (g_busy.load() || g_montageRunning.load() || g_montageQueueRunning.load()) {
        return false;
    }
    const std::filesystem::path montage = montage_folder(settings);
    if (montage.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::remove_all(movie_folder_in(montage), ec);
    return !std::filesystem::exists(movie_folder_in(montage), ec);
}

// Edits the last movie's filmed clips again, with these settings. Returns at
// once; montage_status() says how it is going.
bool movie_again(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                 const MontageOptions& asked)
{
    const auto refuse = [](const std::string& why) {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_montageRunning.load()) {
            g_montageStatus = MontageStatus();
            g_montageStatus.state = "failed";
            g_montageStatus.message = why;
        }
        return false;
    };
    const std::filesystem::path montage = montage_folder(settings);
    if (montage.empty()) {
        return refuse("The game's folder is not set, so there is nothing to edit.");
    }
    if (g_montageQueueRunning.load() || g_busy.exchange(true)) {
        return refuse(g_montageRunning.load() || g_montageQueueRunning.load()
                          ? "Footage is being filmed or edited right now. Wait for it to finish first."
                          : "A highlight clip is being made right now. Edit your frag movie when it has finished.");
    }
    g_stopFilming = false;
    g_montageRunning = true;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_montageStatus = MontageStatus();
        g_montageStatus.state = "encoding";
        g_montageStatus.message = "Editing your frag movie...";
        g_montageStatus.folder = montage.u8string();
    }
    const MontageOptions options = montage_checked(asked);
    std::thread([montage, launcherDir, options]() {
        MovieResult result;
        try {
            movie_keep_awake(true);
            const std::filesystem::path parts = movie_folder_in(montage);
            std::vector<MovieClip> clips;
            std::string player;
            if (movie_project_from(read_file(parts / kMovieProjectName), clips, player)) {
                result = movie_make(launcherDir, montage, parts, clips, options, player);
            } else {
                result.message = "The filmed clips of your last frag movie are not on this PC any more. Film it "
                                 "again with \"Make and edit video\".";
            }
        } catch (const std::exception& exception) {
            log_warn("core", std::string("movie: editing again stopped on an error: ") + exception.what());
            result.ok = false;
            result.message = "The frag movie could not be edited. The launcher's log says what happened.";
        } catch (...) {
            result.ok = false;
            result.message = "The frag movie could not be edited. The launcher's log says what happened.";
        }
        movie_keep_awake(false);
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_montageStatus.state = result.ok ? "done" : "failed";
            g_montageStatus.message = result.message;
            g_montageStatus.percent = result.ok ? 100 : 0;
            g_montageStatus.made = result.ok ? 1 : 0;
        }
        g_montageRunning = false;
        g_busy = false;
    }).detach();
    return true;
}
