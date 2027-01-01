// THE MONTAGE MAKER (28 Nov 2026). Part of clip_maker.cpp (included at its
// end, inside namespace cs::clips); see "THE MONTAGE MAKER" in clip_maker.hpp
// for what it is and how it differs from a highlight clip.
//
// Everything here is new on 28 Nov 2026. It uses the highlight clip's filming
// (launch_filming and film_and_finish in clip_maker.cpp) and changes none of
// what a highlight clip does.

namespace {

// How good each filmed picture is, 1 to 100. Higher than a highlight clip's
// 95: this is raw footage an editor will grade, zoom and slow down.
constexpr int kMontagePictureQuality = 98;
// The most footage one run films, all stretches together, in seconds.
constexpr int kMontageLongestSeconds = 300;
// Two kills whose stretches are this close together are filmed as one.
constexpr double kMontageJoinSeconds = 1.0;
// Roughly what one filmed picture takes on the disk, for the free space check.
constexpr double kMontagePictureBytes = 1.3 * 1024.0 * 1024.0;

const char* const kMontageFolderName = "cs_montage";
// A preview's videos: csgo\cs_montage\_preview, emptied at each preview.
const char* const kMontagePreviewFolder = "_preview";
// The pictures of the run being filmed: csgo\cs_montage\_work\run. A fixed
// name with no spaces, because it goes into a console command.
const char* const kMontageWorkFolder = "_work";
const char* const kMontageRunFolder = "run";

const char* const kMontageSavedIncomplete =
    "The game saved this recording on your PC without some of the details it needs to play it back, so it cannot "
    "be filmed, and the game server's own recording of the match could not fill the gap (it may not have been read "
    "yet: try again in a few minutes).";

// The worker that makes each stretch's video while the next one is filmed.
struct MontageWork {
    std::mutex mutex;
    std::condition_variable wake;
    // Stretches waiting to be made into videos, in the order they were filmed.
    std::deque<std::size_t> waiting;
    // Every stretch handed to the worker so far.
    std::set<std::size_t> asked;
    // Stretches whose video is made. Their pictures are being deleted or are
    // gone, so they are counted from madeFrames instead of from the folder.
    std::set<std::size_t> counted;
    int madeFrames = 0;
    // Videos made, and stretches that were filmed but whose video could not
    // be made (their pictures are kept).
    int made = 0;
    int kept = 0;
    bool closing = false;
    bool started = false;
    std::thread worker;
    // The footage pass's finished videos by stretch, for the full montage
    // (2 Dec 2026, MontageOptions::output 2).
    std::map<std::size_t, std::filesystem::path> footage;
    // The depth pass's, for the frag movie (12 Dec 2026, output 3).
    std::map<std::size_t, std::filesystem::path> depth;
    // The green screen pass's, for the frag movie (12 Dec 2026, filmed with
    // our own green screen layer).
    std::map<std::size_t, std::filesystem::path> green;
    // The players-through-walls pass's (17 Dec 2026).
    std::map<std::size_t, std::filesystem::path> xray;
};

// THE FRAG MOVIE (12 Dec 2026, clip_maker_movie.inc): what the filming here
// calls of it.
bool movie_session_active();
void movie_session_begin(const MontageOptions& options);
std::filesystem::path movie_parts_for_run(const std::filesystem::path& gameRoot, const std::string& player);
void movie_collect(Job& job);
void movie_split_requests(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                          std::vector<MontageRequest>& requests, std::vector<std::string>& labels);
MovieResult movie_session_finish(const std::filesystem::path& launcherDir);
void movie_session_drop();
void movie_keep_awake(bool on);
// The film list going now (or the last one) was not the page's own film list
// (see MontageStatus::solo).
std::atomic<bool> g_montageQueueSolo{false};

void montage_status_set(const std::string& state, const std::string& message, int percent)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_montageStatus.state = state;
    g_montageStatus.message = message;
    g_montageStatus.percent = percent;
}

// "m012_0345.jpg" -> 11 (the stretch, from 0), or -1 for any other name.
int montage_piece_of(const std::string& fileName)
{
    if (fileName.size() < 6 || fileName[0] != 'm' || fileName[4] != '_') {
        return -1;
    }
    int number = 0;
    for (int i = 1; i <= 3; ++i) {
        if (fileName[i] < '0' || fileName[i] > '9') {
            return -1;
        }
        number = number * 10 + (fileName[i] - '0');
    }
    return number >= 1 ? number - 1 : -1;
}

// The pictures of one stretch in the run's folder.
std::vector<std::filesystem::path> montage_piece_pictures(const std::filesystem::path& folder, std::size_t index)
{
    std::vector<std::filesystem::path> found;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (!filmed_picture(it->path())) {
            continue;
        }
        const std::string name = narrow_name_or_empty(it->path().filename());
        if (montage_piece_of(name) == static_cast<int>(index)) {
            found.push_back(it->path());
        }
    }
    return found;
}

// A weapon's or map's name with only what is safe in a file name.
std::string montage_file_words(const std::string& text)
{
    std::string out;
    for (const char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == '-') {
            out.push_back(c);
        } else if (!out.empty() && out.back() != ' ') {
            out.push_back(' ');
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

// A name nothing in the footage folder has yet: the title and the ending
// (".mp4", ".mov", or nothing for a folder of pictures), with " (2)" and so on.
std::string montage_free_name(const std::filesystem::path& folder, const std::string& title,
                              const std::string& ending)
{
    std::error_code ec;
    for (int number = 1; number < 1000; ++number) {
        const std::string file =
            number == 1 ? title + ending : title + " (" + std::to_string(number) + ")" + ending;
        if (!std::filesystem::exists(folder / file, ec)) {
            return file;
        }
    }
    return title + " " + std::to_string(static_cast<long long>(std::time(nullptr))) + ending;
}

// MATTES (evening of 28 Nov 2026): THE GREEN SCREEN AND GUN LAYERS.
//
// HLAE makes these by swapping the game's materials from inside the game.
// The game's own commands cannot paint the players a flat colour, so here
// each layer is worked out from two plain passes that are the same in every
// way but one: the green screen from one with the other players and one
// without them, the gun from one with the gun in the player's hands and one
// without it. Whatever differs between the pair IS the players (or the gun),
// hidden behind walls exactly as in the picture. That shape is then used to
// cut them out of the footage itself and lay them on plain green.
//
// The plain passes are filmed with everything that changes from one playing
// to the next switched off (particles, shadows, bloom, lights from gunfire),
// and never saved as they are: each is kept as a working video in the run's
// folder until the last pass is in, then the layers are made and the working
// videos go with the folder.
//
// It rests on one thing that only the real game can show: that two playings
// of the same recording land on exactly the same moments. That is what
// MontageScript::steady is for.
const char* const kMontageMiddleEnding = ".mkv";
// How different a dot must be, the red, green and blue differences added up
// (each 0 to 255), to count as part of the players. Above what the picture
// format's own noise comes to, well below any real edge.
constexpr int kMontageMatteThreshold = 24;
// Roughly what one picture of a working video takes on the disk, at 1920 by
// 1080 (measured on real filmed pictures: 0.9 MB for the footage's copy, 0.55
// for a plain pass's; the larger is used, and it grows with the picture).
constexpr double kMontageMiddleBytes = 0.9 * 1024.0 * 1024.0;
// The game's pictures a second between stretches in a run with layers (see
// "STEADY" in montage_script_text).
constexpr int kMontageSteadyRate = 120;
// See "KEEP THE VIEW ON THE PLAYER" in montage_script_text: 8 ticks is
// 1/16 of a second at 128 tick.
constexpr long long kKeepViewTicks = 8;
// ...all through each stretch, but only the lock and the view (17 Dec 2026,
// see KEEP THE VIEW ON THE PLAYER).
constexpr long long kKeepViewForTicks = 1LL << 40;
// The most footage one run with a green screen or gun layer films, in seconds.
constexpr int kMontageLongestMatteSeconds = 60;

// LINING THE PASSES UP (29 Nov 2026, late). The first real run showed that
// two playings of the same recording do NOT land on exactly the same moments:
// each one is off from the others by a fraction of a picture, a different
// fraction every time (the game carries a left-over sliver of time from
// before the recording started). On a still picture that is nothing; while
// the camera turns, every edge of the map is a few dots off between the two
// plain passes, and the green screen let large parts of the map through.
//
// So the plain passes are filmed several times faster than the footage (up
// to kMontageMatchSteps pictures for every one of the footage's, aiming at
// kMontageMatchRate a second), starting kMontagePlainLeadTicks early and
// ending as many late. Afterwards the launcher compares them with the
// footage and picks, for each stretch, the run of pictures that matches it
// best, so every pass lines up with the footage to a small part of a picture.
constexpr int kMontageMatchRate = 240;
constexpr int kMontageMatchSteps = 4;
constexpr int kMontagePlainLeadTicks = 2;
// THE DEPTH LAYER (12 Dec 2026, second version: our own). The GC's movie
// layer "depth" (GC\client_movie_layers.cpp) draws everything with the
// game's own DebugDepth shader, the way HLAE's depth stream does: black
// right in front of the camera, rising evenly to white at kMontageDepthFar
// game units and beyond, the sky white. Players, props and the gun all have
// their real distance. Straight from the game it is already the picture an
// editor wants, so the launcher only makes it grey. (The first version
// stretched the game's r_depthoverlay picture, which only had a handful of
// shades for anything further than a few metres; fog was tried in between
// and does not reach players or props.)
constexpr int kMontageDepthFar = 2000;

// A plain pass's working video as small grey pictures, one after another,
// for montage_match_first. False when ffmpeg could not make them.
constexpr int kMontageMatchWidth = 160;
constexpr int kMontageMatchHeight = 90;
// Finds out which picture of one layer belongs to which picture of another.
bool montage_match_pictures(const std::filesystem::path& encoder, const std::filesystem::path& folder,
                            const std::string& video, int timeoutSeconds, std::vector<unsigned char>& pictures)
{
    std::error_code ec;
    const std::string out = "match_" + video + ".grey";
    std::filesystem::remove(folder / out, ec);
    const std::vector<std::string> arguments = {
        "-y", "-loglevel", "error", "-i", video, "-an", "-vf",
        "scale=" + std::to_string(kMontageMatchWidth) + ":" + std::to_string(kMontageMatchHeight) +
            ":flags=area,format=gray",
        "-f", "rawvideo", out};
    const int code = run_hidden(encoder, arguments, folder, timeoutSeconds, true);
    pictures.clear();
    if (code == 0) {
        std::ifstream in(folder / out, std::ios::binary);
        pictures.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::filesystem::remove(folder / out, ec);
    return code == 0 && !pictures.empty();
}

// How many plain pictures are filmed for each picture of footage.
int montage_match_steps(int framesPerSecond)
{
    const int rate = std::max(1, framesPerSecond);
    const int steps = static_cast<int>(std::lround(static_cast<double>(kMontageMatchRate) / rate));
    return std::clamp(steps, 1, kMontageMatchSteps);
}

// The ticks a plain pass starts filming early and stops late, for each
// stretch: kMontagePlainLeadTicks each way, less where the stretches are too
// close together for that (the game needs a few ticks between one stretch's
// end and the next one's view and look).
std::vector<std::pair<int, int>> montage_plain_leads(const std::vector<std::pair<long long, long long>>& filmTicks)
{
    std::vector<std::pair<int, int>> leads(filmTicks.size(), {0, kMontagePlainLeadTicks});
    if (filmTicks.empty()) {
        return leads;
    }
    leads[0].first = filmTicks[0].first - kMontagePlainLeadTicks >= 8 ? kMontagePlainLeadTicks : 0;
    for (std::size_t i = 0; i + 1 < filmTicks.size(); ++i) {
        const long long room = std::max(0LL, filmTicks[i + 1].first - filmTicks[i].second - 5);
        const int after = static_cast<int>(std::min<long long>(kMontagePlainLeadTicks, room / 2));
        const int before = static_cast<int>(std::min<long long>(kMontagePlainLeadTicks, room - after));
        leads[i].second = after;
        leads[i + 1].first = before;
    }
    return leads;
}

// Where the plain pictures that line up with the footage start, if the two
// playings landed on exactly the same moments: the early start, in plain
// pictures.
int montage_plain_first_guess(int leadTicks, int framesPerSecond, double tickRate)
{
    const double rate = tickRate >= 16.0 && tickRate <= 256.0 ? tickRate : 64.0;
    return static_cast<int>(std::lround(leadTicks * montage_match_steps(framesPerSecond) *
                                        static_cast<double>(std::max(1, framesPerSecond)) / rate));
}

// The working video of one stretch of one pass: "mid_footage_m001_.mkv".
std::string montage_middle_name(int kind, const std::string& prefix)
{
    const char* what = kind == 3 ? "plain" : kind == 4 ? "empty" : kind == 5 ? "gun" : "footage";
    return std::string("mid_") + what + "_" + prefix + kMontageMiddleEnding;
}

const char* const kMontageAfterEffectsEnding = " camera for After Effects.jsx";
const char* const kMontageBlenderEnding = " camera for Blender.py";

// Where along its camera path a stretch's first picture is, and how far each
// picture moves along it. False when the stretch has no camera path.
bool montage_path_pace(const Job& job, std::size_t index, double& alongStart, double& alongPerFrame)
{
    if (index >= job.cameraPaths.size() || job.cameraPaths[index].size() < 2 || index >= job.filmTicks.size() ||
        index >= job.pieces.size()) {
        return false;
    }
    const Piece& piece = job.pieces[index];
    const double span = static_cast<double>(piece.toTick - piece.fromTick);
    const double rate = job.tickRate >= 16.0 && job.tickRate <= 256.0 ? job.tickRate : 64.0;
    if (!(span > 0.0) || job.framesPerSecond <= 0) {
        return false;
    }
    alongStart = static_cast<double>(job.filmTicks[index].first - piece.fromTick) / span;
    alongPerFrame = (rate / static_cast<double>(job.framesPerSecond)) / span;
    return true;
}

// The camera's movement saved beside a stretch's video (or its folder of
// pictures) as the two scripts, named after it. `step` filmed pictures make
// each finished one. Only for the footage itself: the layers share it.
void montage_save_camera(const Job& job, std::size_t index, const std::filesystem::path& footage, int frames,
                         int step, int finishedRate)
{
    double alongStart = 0.0;
    double alongPerFrame = 0.0;
    if (!job.options.cameraFiles || job.pass != 0 || !montage_path_pace(job, index, alongStart, alongPerFrame)) {
        return;
    }
    step = std::max(1, step);
    // One position for each picture of the video: with motion blur a last
    // group that is not full is left out of the video, so it is here too.
    const std::vector<MontageCameraFrame> camera =
        montage_camera_frames(job.cameraPaths[index], alongStart, alongPerFrame, step > 1 ? std::max(1, frames / step) : frames,
                              step, job.pictureWidth, job.pictureHeight);
    const std::string name = footage.stem().u8string();
    const std::filesystem::path folder = footage.parent_path();
    const bool one = write_file(folder / std::filesystem::u8path(name + kMontageAfterEffectsEnding),
                                montage_after_effects_text(name, camera, finishedRate, job.pictureWidth,
                                                           job.pictureHeight));
    const bool two = write_file(folder / std::filesystem::u8path(name + kMontageBlenderEnding),
                                montage_blender_text(name, camera, finishedRate, job.pictureWidth, job.pictureHeight));
    if (one && two) {
        log_info("core", "montage: saved the camera of " + name + " for After Effects and Blender (" +
                             std::to_string(camera.size()) + " pictures)");
    } else {
        log_warn("core", "montage: the camera scripts for " + name + " could not be written");
    }
}

// The longest ffmpeg is given to make one video from `frames` pictures before
// it is taken to be stuck (the evening of 28 Nov 2026). It used to allow four
// pictures a second, which a slow PC making ProRes at 3840 by 2160 can fall
// below; now one a second at 1920 by 1080, less for bigger pictures, and
// fifteen minutes over.
int montage_encode_seconds(const Job& job, int frames)
{
    const double bigger = static_cast<double>(job.pictureWidth) * job.pictureHeight / (1920.0 * 1080.0);
    return static_cast<int>(std::min(24.0 * 3600.0, 900.0 + std::max(0, frames) * std::max(1.0, bigger)));
}

// What a stretch's footage is called, before any layer's ending: what it
// shows, then the view when it is not the player's own eyes.
std::string montage_piece_title(const Job& job, std::size_t index)
{
    const std::vector<MontageKill> none;
    const int rate = job.options.blur > 0 && job.options.format != 2 ? job.options.blur : job.framesPerSecond;
    const auto base = [&](std::size_t which) {
        return montage_title(job.mapName, which < job.pieceKills.size() ? job.pieceKills[which] : none, 1);
    };
    // Late on 29 Nov 2026: two stretches of the same run can come out with
    // the same name (two single AK-47 kills in round 14), which left the
    // second as "... (2)" and its layers numbered to match only by luck. Such
    // stretches are told apart as part 1, part 2 and so on, in the order they
    // happen.
    const std::string mine = base(index);
    int same = 0;
    int before = 0;
    for (std::size_t other = 0; other < job.prefixes.size() || other < job.pieceKills.size(); ++other) {
        if (base(other) == mine) {
            ++same;
            before += other < index ? 1 : 0;
        }
    }
    std::string title = montage_title(job.mapName, index < job.pieceKills.size() ? job.pieceKills[index] : none, rate);
    if (same > 1) {
        const std::string ending = " " + std::to_string(rate) + "fps";
        title.insert(title.size() - ending.size(), " part " + std::to_string(before + 1));
    }
    return title + job.titleExtra;
}

// Makes one stretch's video (or, for format 2, moves its pictures into a
// folder of their own). True when it is in the footage folder. `frames` is
// how many pictures the stretch had, whether or not it worked.
bool montage_make_video(const Job& job, std::size_t index, int& frames, bool& counts)
{
    std::error_code ec;
    frames = 0;
    // Whether what this makes is a finished video (a plain pass's is not).
    counts = true;
    if (index >= job.prefixes.size()) {
        return false;
    }
    const std::string& prefix = job.prefixes[index];
    const std::vector<std::filesystem::path> pictures = montage_piece_pictures(job.clipFolder, index);
    frames = static_cast<int>(pictures.size());
    const std::filesystem::path sound = job.clipFolder / (prefix + ".wav");
    // Under an eighth of a second is not footage: the filming was stopped
    // just as this stretch began. Its few pictures are dropped.
    if (frames < std::max(8, job.framesPerSecond / 8)) {
        for (const std::filesystem::path& picture : pictures) {
            std::filesystem::remove(picture, ec);
        }
        std::filesystem::remove(sound, ec);
        frames = 0;
        return false;
    }
    // The name: what it shows, then the view when it is not the player's own
    // eyes (" orbit"), then the layer (" depth").
    std::string title = montage_piece_title(job, index);
    if (job.pass < job.passSuffix.size()) {
        title += job.passSuffix[job.pass];
    }
    std::filesystem::create_directories(job.outFolder, ec);
    const int kind = job.pass < job.passKind.size() ? job.passKind[job.pass] : 0;
    // A camera path's tilt and zoom, done to the pictures. Every pass of the
    // same stretch gets the same, so they still line up.
    std::string transform;
    {
        double alongStart = 0.0;
        double alongPerFrame = 0.0;
        if (montage_path_pace(job, index, alongStart, alongPerFrame)) {
            transform = montage_transform_filter(job.cameraPaths[index], alongStart, alongPerFrame, job.pictureWidth,
                                                 job.pictureHeight);
        }
    }
    // A WORKING VIDEO of this stretch, for the green screen and gun layers:
    // all a plain pass makes, and made as well by the footage pass.
    //
    // Late on 29 Nov 2026: a plain pass's pictures come several to each of
    // the footage's (see "LINING THE PASSES UP"), and no working video has
    // the tilt and zoom done yet: the passes are lined up first, then the
    // tilt and zoom is done to all three at once as the layer is made.
    const auto middle_for = [&](int which) {
        std::error_code gone;
        MontageEncode middle;
        const int rate = job.framesPerSecond * (which == 0 ? 1 : montage_match_steps(job.framesPerSecond));
        middle.prefix = prefix;
        middle.frames = frames;
        middle.framesPerSecond = rate;
        middle.sound = std::filesystem::exists(sound, gone);
        middle.lead = middle.sound ? sound_lead_seconds(wav_seconds(sound), frames, rate) : 0.0;
        middle.quality = which == 0 ? 1 : 0;
        middle.output = montage_middle_name(which, prefix);
        middle.pictureEnding = job.pictureEnding;
        return middle;
    };
    const auto keep_middle = [&](int which) {
        const std::filesystem::path maker = job.launcherDir / "assets" / "tools" / "ffmpeg.exe";
        std::error_code gone;
        if (!std::filesystem::exists(maker, gone)) {
            return false;
        }
        const MontageEncode middle = middle_for(which);
        const std::string& name = middle.output;
        const int ended = run_hidden(maker, montage_middle_arguments(middle), job.clipFolder, montage_encode_seconds(job, frames), true);
        if (ended != 0 || !std::filesystem::exists(job.clipFolder / name, gone)) {
            log_warn("core", "montage: the working video of stretch " + std::to_string(index + 1) +
                                 " could not be made (ffmpeg ended with " + std::to_string(ended) + ")");
            std::filesystem::remove(job.clipFolder / name, gone);
            return false;
        }
        return true;
    };
    if (kind != 0) {
        counts = false;
        const bool kept = keep_middle(kind);
        if (kept) {
            log_info("core", "montage: stretch " + std::to_string(index + 1) + " of a plain pass is kept (" +
                                 std::to_string(frames) + " pictures)");
        }
        return kept;
    }
    // The footage's own working copy. For a video it is made in the same run
    // as the video, below, from the pictures read once; the pictures
    // themselves are moved away next, so it is made from them first.
    const bool middleToo = job.keepFootage && job.pass == 0;
    if (middleToo && job.options.format == 2 && !keep_middle(0)) {
        log_warn("core", "montage: stretch " + std::to_string(index + 1) +
                             " will have no green screen or gun layer: its working copy could not be made");
    }

    // THE PICTURES THEMSELVES (format 2): moved into a folder of their own,
    // numbered from 0000 as the game numbered them, with the sound beside
    // them. No encoder is needed.
    if (job.options.format == 2) {
        // Gathered in the run's own folder first and moved into the footage
        // folder whole (the evening of 28 Nov 2026), so the page never lists
        // a folder that is still being filled, and one that could not be
        // finished is never left among the footage.
        const std::filesystem::path gathering = job.clipFolder / ("keep_" + prefix);
        std::filesystem::remove_all(gathering, ec);
        std::filesystem::create_directories(gathering, ec);
        if (ec) {
            log_warn("core", "montage: a folder for the pictures of stretch " + std::to_string(index + 1) +
                                 " could not be made");
            return false;
        }
        const auto put_back = [&]() {
            // Back where they were, so the run's folder still holds them all.
            std::error_code back;
            std::vector<std::filesystem::path> inside;
            for (std::filesystem::directory_iterator it(gathering, back), end; !back && it != end; it.increment(back)) {
                inside.push_back(it->path());
            }
            for (const std::filesystem::path& file : inside) {
                const std::string name = narrow_name_or_empty(file.filename());
                std::error_code one;
                std::filesystem::rename(file, job.clipFolder / (name == "sound.wav" ? prefix + ".wav" : prefix + name), one);
            }
            // Only once it is empty: a picture that could not be moved back
            // stays where it is rather than being lost.
            std::filesystem::remove(gathering, back);
        };
        for (const std::filesystem::path& picture : pictures) {
            const std::string name = narrow_name_or_empty(picture.filename());
            std::filesystem::rename(picture, gathering / name.substr(std::min(name.size(), prefix.size())), ec);
            if (ec) {
                log_warn("core", "montage: the pictures of stretch " + std::to_string(index + 1) +
                                     " could not all be gathered together; they are kept in " + job.clipFolder.u8string());
                put_back();
                return false;
            }
        }
        if (std::filesystem::exists(sound, ec)) {
            std::filesystem::rename(sound, gathering / "sound.wav", ec);
        }
        const std::filesystem::path folder = job.outFolder / montage_free_name(job.outFolder, title, "");
        std::filesystem::rename(gathering, folder, ec);
        if (ec) {
            log_warn("core", "montage: the pictures of stretch " + std::to_string(index + 1) +
                                 " could not be moved into the footage folder; they are kept in " +
                                 job.clipFolder.u8string());
            put_back();
            return false;
        }
        log_info("core", "montage: kept " + std::to_string(frames) + " pictures in " + folder.u8string());
        montage_save_camera(job, index, folder, frames, 1, job.framesPerSecond);
        return true;
    }

    const std::filesystem::path encoder = job.launcherDir / "assets" / "tools" / "ffmpeg.exe";
    if (!std::filesystem::exists(encoder, ec)) {
        log_warn("core", "montage: this launcher has no video encoder (assets\\tools\\ffmpeg.exe); the pictures of "
                         "stretch " + std::to_string(index + 1) + " are kept as they are");
        return false;
    }
    const bool hasSound = std::filesystem::exists(sound, ec);
    double lead = 0.0;
    if (hasSound) {
        const double soundSeconds = wav_seconds(sound);
        lead = sound_lead_seconds(soundSeconds, frames, job.framesPerSecond);
        log_info("core", "montage: stretch " + std::to_string(index + 1) + " has " + std::to_string(frames) +
                             " pictures (" + seconds_text(static_cast<double>(frames) / job.framesPerSecond) +
                             " seconds) and " + seconds_text(soundSeconds) + " seconds of sound" +
                             (lead > 0.0 ? "; the extra " + seconds_text(lead) + " is taken off the start of the sound"
                                         : std::string()));
    } else {
        log_info("core", "montage: stretch " + std::to_string(index + 1) + " has " + std::to_string(frames) +
                             " pictures and the game saved no sound with them");
    }
    // Made under a plain name beside the pictures, then moved, so a video
    // that is still being written never shows in the footage list.
    const std::string ending = job.options.format == 1 ? ".mov" : ".mp4";
    const std::string making = prefix + "video" + ending;
    std::filesystem::remove(job.clipFolder / making, ec);
    MontageEncode encode;
    encode.prefix = prefix;
    encode.frames = frames;
    encode.framesPerSecond = job.framesPerSecond;
    encode.sound = hasSound;
    encode.lead = lead;
    encode.quality = job.options.quality;
    encode.format = job.options.format;
    encode.blur = job.options.blur;
    encode.output = making;
    encode.transform = transform;
    encode.pictureEnding = job.pictureEnding;
    // The depth layer's pictures are made grey as the video is made (see
    // kMontageDepthFar).
    encode.depth = kind == 0 && job.pass < job.passSuffix.size() && job.passSuffix[job.pass] == " depth";
    std::vector<std::string> arguments = montage_video_arguments(encode);
    std::string middleName;
    if (middleToo) {
        // SPEED (the evening of 28 Nov 2026): the working copy for the green
        // screen is a second output of the same run, so the pictures are read
        // and turned once for both instead of twice.
        const MontageEncode middle = middle_for(0);
        middleName = middle.output;
        std::filesystem::remove(job.clipFolder / middleName, ec);
        const std::vector<std::string> more = montage_middle_output(middle);
        arguments.insert(arguments.end(), more.begin(), more.end());
    }
    int code = run_hidden(encoder, arguments, job.clipFolder, montage_encode_seconds(job, frames), true);
    if (middleToo && (code != 0 || !std::filesystem::exists(job.clipFolder / making, ec))) {
        // The two together went wrong: the video alone, as it always was, and
        // the working copy on its own after it.
        log_warn("core", "montage: ffmpeg ended with " + std::to_string(code) + " making stretch " +
                             std::to_string(index + 1) + "'s video and working copy together; making them one at a time");
        std::filesystem::remove(job.clipFolder / making, ec);
        std::filesystem::remove(job.clipFolder / middleName, ec);
        code = run_hidden(encoder, montage_video_arguments(encode), job.clipFolder, montage_encode_seconds(job, frames), true);
    }
    if (middleToo && !std::filesystem::exists(job.clipFolder / middleName, ec) && !keep_middle(0)) {
        log_warn("core", "montage: stretch " + std::to_string(index + 1) +
                             " will have no green screen or gun layer: its working copy could not be made");
    }
    if (code != 0 || !std::filesystem::exists(job.clipFolder / making, ec)) {
        log_warn("core", "montage: ffmpeg ended with " + std::to_string(code) + " on stretch " +
                             std::to_string(index + 1) + "; its pictures are kept in " + job.clipFolder.u8string());
        std::filesystem::remove(job.clipFolder / making, ec);
        return false;
    }
    const std::filesystem::path video = job.outFolder / montage_free_name(job.outFolder, title, ending);
    std::filesystem::rename(job.clipFolder / making, video, ec);
    if (ec) {
        log_warn("core", "montage: the video of stretch " + std::to_string(index + 1) +
                             " could not be moved into the footage folder");
        return false;
    }
    log_info("core", "montage: made " + video.u8string());
    // The footage itself (not a layer): kept in order for the full montage.
    if (kind == 0 && job.work && (job.pass >= job.passSuffix.size() || job.passSuffix[job.pass].empty())) {
        std::lock_guard<std::mutex> lock(job.work->mutex);
        job.work->footage[index] = video;
    } else if (kind == 0 && job.work && job.pass < job.passSuffix.size() && job.passSuffix[job.pass] == " depth") {
        // The depth layer, kept by stretch for the frag movie (12 Dec 2026).
        std::lock_guard<std::mutex> lock(job.work->mutex);
        job.work->depth[index] = video;
    } else if (kind == 0 && job.work && job.pass < job.passSuffix.size() &&
               job.passSuffix[job.pass] == " green screen") {
        std::lock_guard<std::mutex> lock(job.work->mutex);
        job.work->green[index] = video;
    } else if (kind == 0 && job.work && job.pass < job.passSuffix.size() && job.passSuffix[job.pass] == " xray") {
        std::lock_guard<std::mutex> lock(job.work->mutex);
        job.work->xray[index] = video;
    }
    {
        const int blend = job.options.blur > 0 ? std::max(2, job.framesPerSecond / job.options.blur) : 1;
        montage_save_camera(job, index, video, frames, blend,
                            job.options.blur > 0 ? job.options.blur : job.framesPerSecond);
    }
    return true;
}

// Thread that turns filmed pictures into video while the next piece is filmed.
void montage_worker(const Job* job, std::shared_ptr<MontageWork> work)
{
    for (;;) {
        std::size_t index = 0;
        {
            std::unique_lock<std::mutex> lock(work->mutex);
            work->wake.wait(lock, [&work] { return work->closing || !work->waiting.empty(); });
            if (work->waiting.empty()) {
                return;
            }
            index = work->waiting.front();
            work->waiting.pop_front();
        }
        int frames = 0;
        bool ok = false;
        bool counts = true;
        try {
            ok = montage_make_video(*job, index, frames, counts);
        } catch (const std::exception& exception) {
            try {
                log_warn("core", std::string("montage: making a video stopped on an error: ") + exception.what());
            } catch (...) {
            }
        } catch (...) {
        }
        int made = 0;
        {
            std::lock_guard<std::mutex> lock(work->mutex);
            if (ok) {
                // Counted first, deleted second, so the count of pictures
                // filmed never goes down while the game is still filming.
                work->counted.insert(index);
                work->madeFrames += frames;
                if (counts) {
                    ++work->made;
                }
            } else if (frames > 0) {
                ++work->kept;
            }
            made = work->made;
        }
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_montageStatus.made = job->madeBefore + made;
        }
        if (ok) {
            std::error_code ec;
            for (const std::filesystem::path& picture : montage_piece_pictures(job->clipFolder, index)) {
                std::filesystem::remove(picture, ec);
            }
            std::filesystem::remove(job->clipFolder / (job->prefixes[index] + ".wav"), ec);
        }
    }
}

void montage_ask(Job& job, std::size_t index)
{
    MontageWork& work = *job.work;
    {
        std::lock_guard<std::mutex> lock(work.mutex);
        if (!work.asked.insert(index).second) {
            return;
        }
        work.waiting.push_back(index);
        if (!work.started) {
            work.started = true;
            work.worker = std::thread(montage_worker, &job, job.work);
        }
    }
    work.wake.notify_all();
}

// Tells the worker there is no more to come, and waits for it.
void montage_close(Job& job, bool dropWaiting)
{
    if (!job.work) {
        return;
    }
    MontageWork& work = *job.work;
    {
        std::lock_guard<std::mutex> lock(work.mutex);
        work.closing = true;
        if (dropWaiting) {
            work.waiting.clear();
        }
    }
    work.wake.notify_all();
    if (work.worker.joinable()) {
        work.worker.join();
    }
}

// Lists the pictures that are finished.
int montage_pictures(const Job& job)
{
    std::set<std::size_t> counted;
    int made = 0;
    if (job.work) {
        std::lock_guard<std::mutex> lock(job.work->mutex);
        counted = job.work->counted;
        made = job.work->madeFrames;
    }
    int onDisk = 0;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(job.clipFolder, ec), end; !ec && it != end; it.increment(ec)) {
        if (!filmed_picture(it->path())) {
            continue;
        }
        const int piece = montage_piece_of(narrow_name_or_empty(it->path().filename()));
        if (piece >= 0 && counted.count(static_cast<std::size_t>(piece)) != 0) {
            continue;
        }
        ++onDisk;
    }
    return onDisk + made;
}

void montage_pump(Job& job)
{
    if (!job.work) {
        return;
    }
    // A stretch is finished once the next one has its first picture: the
    // game films them strictly one after another.
    for (std::size_t i = 0; i + 1 < job.prefixes.size(); ++i) {
        if (first_picture_there(job.clipFolder, job.prefixes[i + 1])) {
            montage_ask(job, i);
        }
    }
}

// The end of one pass of filming (the footage itself, or one extra layer):
// every stretch filmed so far is made into its video. What stopped the
// filming early, if anything did, is kept for the end of the run.
void montage_pass_done(Job& job, const std::string& failure)
{
    std::error_code ec;
    montage_status_set("encoding", "Making the last of the videos...", 99);
    int made = 0;
    int kept = 0;
    // Stretches dealt with, whether or not what they made is a finished
    // video (a plain pass for the green screen makes none).
    std::size_t worked = 0;
    const auto waitFrom = std::chrono::steady_clock::now();
    if (job.work) {
        for (std::size_t i = 0; i < job.prefixes.size(); ++i) {
            montage_ask(job, i);
        }
        montage_close(job, false);
        std::lock_guard<std::mutex> lock(job.work->mutex);
        made = job.work->made;
        kept = job.work->kept;
        worked = job.work->counted.size();
        for (const auto& entry : job.work->footage) {
            job.footageVideos.push_back(entry.second);
            job.footageByIndex[entry.first] = entry.second;
        }
        for (const auto& entry : job.work->depth) {
            job.depthByIndex[entry.first] = entry.second;
        }
        for (const auto& entry : job.work->green) {
            job.greenByIndex[entry.first] = entry.second;
        }
        for (const auto& entry : job.work->xray) {
            job.xrayByIndex[entry.first] = entry.second;
        }
    }
    job.madeBefore += made;
    job.keptBefore += kept;
    if (!failure.empty()) {
        job.passFailure = failure;
    } else if (worked == 0 && kept == 0) {
        job.passFailure = "Nothing was filmed. The launcher's log says what the game reported.";
    }
    log_info("core", "montage: pass " + std::to_string(job.pass + 1) + " of " +
                         std::to_string(std::max<std::size_t>(1, job.passVdm.size())) + " made " +
                         std::to_string(made) + " of " + std::to_string(job.prefixes.size()) + " videos" +
                         (failure.empty() ? std::string() : " (" + failure + ")") + "; the last of them took " +
                         seconds_text(std::chrono::duration<double>(std::chrono::steady_clock::now() - waitFrom).count()) +
                         " s after the filming");
}

// FULL MONTAGE (2 Dec 2026, MontageOptions::output 2, asked for by a player):
// the footage pass's videos joined end to end into one more video, in the
// order the kills happen. Every one was made with the same settings in the
// same run, so they are joined as they are (no second encode, no quality
// lost, and quick). The single videos are kept as well. Not for a preview,
// not for folders of pictures, and only when there are two or more.
static void montage_join(Job& job)
{
    bool preview = false;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        preview = g_montageStatus.preview;
    }
    if (job.options.output != 2 || job.options.format == 2 || preview || job.footageVideos.size() < 2) {
        return;
    }
    std::error_code ec;
    std::vector<std::filesystem::path> videos;
    for (const std::filesystem::path& video : job.footageVideos) {
        if (std::filesystem::exists(video, ec)) {
            videos.push_back(video);
        }
    }
    if (videos.size() < 2) {
        return;
    }
    montage_status_set("encoding", "Joining every kill into the full montage...", 99);
    std::filesystem::create_directories(job.clipFolder, ec);
    const std::filesystem::path list = job.clipFolder / "join_list.txt";
    {
        std::string text;
        for (const std::filesystem::path& video : videos) {
            // ffmpeg's list: a single quote inside a name is written '\''.
            std::string name = video.generic_u8string();
            std::string quoted;
            for (const char c : name) {
                if (c == '\'') {
                    quoted += "'\\''";
                } else {
                    quoted += c;
                }
            }
            text += "file '" + quoted + "'\n";
        }
        if (!write_file(list, text)) {
            log_warn("core", "montage: the list for the full montage could not be written");
            return;
        }
    }
    int kills = 0;
    for (const std::vector<MontageKill>& piece : job.pieceKills) {
        kills += static_cast<int>(piece.size());
    }
    const int rate = job.options.blur > 0 ? job.options.blur : job.framesPerSecond;
    std::string title = job.mapName.empty() ? std::string("Footage") : pretty_map_name(job.mapName);
    title += " montage " + std::to_string(kills) + (kills == 1 ? " kill " : " kills ") + std::to_string(rate) + "fps";
    title += job.titleExtra;
    const std::string ending = job.options.format == 1 ? ".mov" : ".mp4";
    const std::filesystem::path output = job.outFolder / montage_free_name(job.outFolder, title, ending);
    const std::filesystem::path encoder = job.launcherDir / "assets" / "tools" / "ffmpeg.exe";
    const std::vector<std::string> arguments = {"-y", "-loglevel", "error", "-f", "concat", "-safe", "0",
                                                "-i", list.u8string(), "-map", "0", "-c", "copy", output.u8string()};
    const int code = run_hidden(encoder, arguments, job.clipFolder, 1800, true);
    std::filesystem::remove(list, ec);
    if (code != 0 || !std::filesystem::exists(output, ec)) {
        log_warn("core", "montage: ffmpeg ended with " + std::to_string(code) +
                             " joining the videos into the full montage; the single videos are all there");
        std::filesystem::remove(output, ec);
        return;
    }
    job.joinedName = narrow_name_or_empty(output.filename());
    log_info("core", "montage: joined " + std::to_string(videos.size()) + " videos into " + output.u8string());
}

// The end of the whole run: what the page is told, and the tidying up.
void montage_finalise(Job& job)
{
    std::error_code ec;
    const int wanted = static_cast<int>(job.prefixes.size()) * std::max(1, job.finished);
    const int made = job.madeBefore;
    // The run's folder is only kept when it still holds pictures no video
    // could be made from. The green screen's working copies never are: they
    // are gigabytes, and of no use once the run is over (the evening of 28
    // Nov 2026: they used to stay behind in that case).
    if (job.keptBefore == 0) {
        std::filesystem::remove_all(job.clipFolder, ec);
    } else {
        std::vector<std::filesystem::path> working;
        for (std::filesystem::directory_iterator it(job.clipFolder, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = narrow_name_or_empty(it->path().filename());
            if (name.rfind("mid_", 0) == 0 || name.rfind("matte_", 0) == 0) {
                working.push_back(it->path());
            }
        }
        for (const std::filesystem::path& file : working) {
            std::filesystem::remove_all(file, ec);
        }
    }
    // The cleaned copy of the recording, when the run stopped between layers.
    if (!job.cleanedRecording.empty()) {
        std::filesystem::remove(job.cleanedRecording, ec);
    }
    const std::string& failure = job.passFailure;
    const std::string thing = job.options.format == 2 ? "folder of pictures" : "video";
    const std::string things = job.options.format == 2 ? "folders of pictures" : "videos";
    std::string state;
    std::string message;
    if (made == 0) {
        state = "failed";
        message = job.keptBefore > 0 ? "The footage was filmed but the videos could not be made. The pictures are kept."
                  : !failure.empty() ? failure + " Nothing was saved."
                                     : "Nothing was filmed. The launcher's log says what the game reported.";
    } else if (made >= wanted && failure.empty()) {
        state = "done";
        message = made == 1 ? "Your footage is ready: 1 " + thing + "."
                            : "Your footage is ready: " + std::to_string(made) + " " + things + ".";
    } else {
        state = "done";
        message = std::to_string(made) + " of " + std::to_string(wanted) + " " + things + " were made." +
                  (failure.empty() ? std::string() : " " + failure);
    }
    if (made > 0 && !job.joinedName.empty()) {
        message += " Plus the full montage, with every kill back to back: " + job.joinedName + ".";
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_montageStatus.state = state;
        // A preview says so, and where to watch it (29 Nov 2026).
        g_montageStatus.message = state == "done" && g_montageStatus.preview
                                      ? std::string("Your preview is ready. Press Watch to check the camera before the "
                                                    "long film.")
                                      : message;
        g_montageStatus.percent = state == "done" ? 100 : 0;
        g_montageStatus.made = made;
    }
    log_info("core", "montage: finished with " + std::to_string(made) + " of " + std::to_string(wanted) + " " +
                         things + (failure.empty() ? std::string() : " (" + failure + ")") + " in " +
                         seconds_text(std::chrono::duration<double>(std::chrono::steady_clock::now() - job.startedAt).count()) +
                         " s in all");
    g_montageRunning = false;
}

// Makes the green screen and gun videos of every stretch whose working
// videos are all there. Each counts as a finished video.
void montage_make_mattes(Job& job)
{
    std::error_code ec;
    const std::filesystem::path encoder = job.launcherDir / "assets" / "tools" / "ffmpeg.exe";
    if (!std::filesystem::exists(encoder, ec)) {
        return;
    }
    struct Layer {
        bool wanted;
        int with;
        int without;
        const char* ending;
    };
    const Layer layers[] = {
        {job.options.layerGreen, 3, 4, " green screen"},
        {job.options.layerGun, 5, 3, " gun"},
    };
    montage_status_set("encoding", "Making the green screen layers...", 99);
    const std::vector<std::pair<int, int>> leads = montage_plain_leads(job.filmTicks);
    const int steps = montage_match_steps(job.framesPerSecond);
    for (std::size_t index = 0; index < job.prefixes.size(); ++index) {
        const std::string& prefix = job.prefixes[index];
        const std::filesystem::path footage = job.clipFolder / montage_middle_name(0, prefix);
        if (!std::filesystem::exists(footage, ec)) {
            continue;
        }
        // A camera path's tilt and zoom, done to all three videos once they
        // are lined up.
        std::string transform;
        {
            double alongStart = 0.0;
            double alongPerFrame = 0.0;
            if (montage_path_pace(job, index, alongStart, alongPerFrame)) {
                transform = montage_transform_filter(job.cameraPaths[index], alongStart, alongPerFrame,
                                                     job.pictureWidth, job.pictureHeight);
            }
        }
        // LINING UP (see "LINING THE PASSES UP"): where in each plain pass the
        // pictures that match the footage start. Worked out once a pass and
        // stretch, on small grey copies.
        const int guess = montage_plain_first_guess(index < leads.size() ? leads[index].first : 0,
                                                    job.framesPerSecond, job.tickRate);
        const int reach = static_cast<int>(std::ceil(static_cast<double>(steps) * job.framesPerSecond /
                                                     kMontageSteadyRate)) + 2;
        std::vector<unsigned char> footageGrey;
        bool footageRead = false;
        std::map<int, int> firsts;
        const auto first_of = [&](int kind) {
            const auto known = firsts.find(kind);
            if (known != firsts.end()) {
                return known->second;
            }
            int first = guess;
            const int timeout = montage_encode_seconds(job, job.expectedFrames);
            if (!footageRead) {
                footageRead = true;
                if (!montage_match_pictures(encoder, job.clipFolder, montage_middle_name(0, prefix), timeout,
                                            footageGrey)) {
                    footageGrey.clear();
                }
            }
            std::vector<unsigned char> plainGrey;
            if (!footageGrey.empty() &&
                montage_match_pictures(encoder, job.clipFolder, montage_middle_name(kind, prefix), timeout,
                                       plainGrey)) {
                first = montage_match_first(footageGrey, plainGrey, kMontageMatchWidth, kMontageMatchHeight, steps,
                                            guess, reach);
                log_info("core", "montage: stretch " + std::to_string(index + 1) + ", plain pass " +
                                     std::to_string(kind) + ": lined up from picture " + std::to_string(first) +
                                     " (" + std::to_string(steps) + " to each picture of footage; " +
                                     std::to_string(guess) + " if the playings had matched exactly)");
            } else {
                log_warn("core", "montage: stretch " + std::to_string(index + 1) + ", plain pass " +
                                     std::to_string(kind) + " could not be compared with the footage; it is lined "
                                     "up as if the playings matched exactly");
            }
            firsts[kind] = first;
            return first;
        };
        for (const Layer& layer : layers) {
            const std::string with = montage_middle_name(layer.with, prefix);
            const std::string without = montage_middle_name(layer.without, prefix);
            if (!layer.wanted || !std::filesystem::exists(job.clipFolder / with, ec) ||
                !std::filesystem::exists(job.clipFolder / without, ec)) {
                continue;
            }
            const std::string title = montage_piece_title(job, index) + layer.ending;
            const bool pictures = job.options.format == 2;
            const std::string ending = pictures ? "" : (job.options.format == 1 ? ".mov" : ".mp4");
            // Made in the run's folder under a plain name, then moved.
            const std::string making = "matte_" + prefix + (pictures ? "pictures" : "video" + ending);
            std::filesystem::remove_all(job.clipFolder / making, ec);
            if (pictures) {
                std::filesystem::create_directories(job.clipFolder / making, ec);
            }
            MontageEncode encode;
            encode.framesPerSecond = job.framesPerSecond;
            encode.quality = job.options.quality;
            encode.format = job.options.format;
            encode.blur = job.options.blur;
            encode.footage = montage_middle_name(0, prefix);
            encode.with = with;
            encode.without = without;
            encode.matchSteps = steps;
            encode.withFirst = first_of(layer.with);
            encode.withoutFirst = first_of(layer.without);
            encode.transform = transform;
            encode.output = pictures ? making + "/%04d.jpg" : making;
            // Three videos are read at once here, so twice the usual time.
            const int code = run_hidden(encoder, montage_video_arguments(encode), job.clipFolder,
                                        2 * montage_encode_seconds(job, job.expectedFrames), true);
            const bool there = pictures ? std::filesystem::exists(job.clipFolder / making / "0000.jpg", ec)
                                        : std::filesystem::exists(job.clipFolder / making, ec);
            if (code != 0 || !there) {
                log_warn("core", "montage: ffmpeg ended with " + std::to_string(code) + " making \"" + title + "\"");
                std::filesystem::remove_all(job.clipFolder / making, ec);
                continue;
            }
            const std::filesystem::path finished = job.outFolder / montage_free_name(job.outFolder, title, ending);
            std::filesystem::rename(job.clipFolder / making, finished, ec);
            if (ec) {
                log_warn("core", "montage: \"" + title + "\" could not be moved into the footage folder");
                continue;
            }
            log_info("core", "montage: made " + finished.u8string());
            if (layer.with == 3 && layer.without == 4) {
                // The green screen layer, kept by stretch for the frag movie.
                job.greenByIndex[index] = finished;
            }
            ++job.madeBefore;
            std::lock_guard<std::mutex> lock(g_mutex);
            g_montageStatus.made = job.madeBefore;
        }
    }
}

// THE WHOLE RUN. The footage is filmed, then each extra layer in turn: the
// same stretches again, by a fresh start of the filming game with that
// layer's script and settings, so every layer lines up with the footage.
// The filming game left open for the next layer, closed: its sound turned
// back on first (the same order as a normal finish), then the console log and
// the player's settings dealt with as a normal finish deals with them. Safe
// to call when it is not open.
void montage_close_kept_game(GameProcess& game, const GameLaunchSettings& settings, Job& job)
{
    if (!job.gameKeptOpen) {
        return;
    }
    job.gameKeptOpen = false;
    std::error_code ec;
    if (job.processId != 0 && game.running() && static_cast<unsigned long>(game.process_id()) == job.processId) {
#ifdef _WIN32
        const bool comReady = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        if (comReady) {
            if (set_program_muted(static_cast<DWORD>(job.processId), false)) {
                std::filesystem::remove(job.markerPath, ec);
            }
            CoUninitialize();
        }
#endif
        game.close_running(settings, 8000);
    }
    if (!job.consoleWasThere && !job.consoleLog.empty()) {
        std::filesystem::remove(job.consoleLog, ec);
    }
    put_settings_back(job);
}

// Films every layer the player asked for.
void montage_run(GameProcess& game, GameLaunchSettings settings, Job& job)
{
    std::error_code ec;
    const std::size_t passes = std::max<std::size_t>(1, job.passVdm.size());
    int reusedPasses = 0;
    for (;;) {
        job.keepRecording = job.pass + 1 < passes;
        // ONE GAME FOR ALL THE LAYERS (29 Nov 2026): unless switched off, the
        // game stays open for the next layer.
        job.keepGameOpen = job.keepRecording && job.options.sameGame;
        film_and_finish(game, settings, job);
        job.reusedGame = false;
        if (!job.passFailure.empty() || g_stopFilming.load() || job.pass + 1 >= passes) {
            break;
        }
        // The next layer.
        ++job.pass;
        clear_pictures(job.clipFolder);
        if (!write_file(job.cfgPath, job.passCfg[job.pass]) || !write_file(job.vdmPath, job.passVdm[job.pass])) {
            job.passFailure = "The next layer's instructions could not be written in the game folder.";
            break;
        }
        job.work = std::make_shared<MontageWork>();
        job.consoleFrom = size_or_zero(job.consoleLog);
        montage_status_set("filming", "Starting the next layer...", 0);
        log_info("core", "montage: starting layer " + std::to_string(job.pass + 1) + " of " + std::to_string(passes) +
                             " (" + job.passSuffix[job.pass] + " )");
        const bool ours = job.processId != 0 && game.running() &&
                          static_cast<unsigned long>(game.process_id()) == job.processId;
        if (job.gameKeptOpen && ours) {
            // The open game is told to leave the recording, take this layer's
            // settings and play it again from the start. host_framerate goes
            // back to the game's own first, as in a fresh start, so every pass
            // reaches the first tick the same way. The layer's script beside
            // the recording is read again by playdemo.
            //
            // In two lines with a wait between (21 Dec 2026, see
            // montage_reload_wait.hpp): "disconnect" and "playdemo" in one
            // line closed the game about 1 time in 32.
            namespace reload = montage_reload;
            reload::UiState before = reload::UiState::Unknown;
            {
                const std::uintmax_t most = 64 * 1024;
                std::uintmax_t tailFrom = job.consoleFrom > most ? job.consoleFrom - most : 0;
                const std::string tail = console_since(job.consoleLog, tailFrom);
                before = reload::last_ui_state(tail);
            }
            std::string answer = send_to_film_console(job.processId, reload::leave_line(kFilmCfgName));
            if (answer == "sent") {
                const auto sentAt = std::chrono::steady_clock::now();
                std::uintmax_t consoleAt = job.consoleFrom;
                reload::WaitHooks hooks;
                hooks.now = [] { return std::chrono::steady_clock::now(); };
                hooks.sleep = [](std::chrono::milliseconds wait) { std::this_thread::sleep_for(wait); };
                hooks.consoleNews = [&job, &consoleAt] { return console_since(job.consoleLog, consoleAt); };
                hooks.gameOpen = [&game, &job] {
                    return game.running() && static_cast<unsigned long>(game.process_id()) == job.processId;
                };
                hooks.stopped = [] { return g_stopFilming.load(); };
                const reload::WaitEnd end = reload::wait_for_main_menu(hooks, sentAt, before);
                const long long waited = static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - sentAt)
                        .count());
                log_info("core", "montage: the open game left the recording; waited " + std::to_string(waited) +
                                     " ms (" + reload::wait_end_name(end) + ")");
                if (end == reload::WaitEnd::Stopped) {
                    break;
                }
                if (end == reload::WaitEnd::GameGone) {
                    answer = "the game closed while it left the recording";
                } else {
                    if (end == reload::WaitEnd::TimedOut) {
                        log_warn("core", "montage: the game never said it was at the main menu; playing the "
                                         "recording again anyway");
                    }
                    answer = send_to_film_console(job.processId, reload::play_line(job.playName));
                }
            }
            if (answer == "sent") {
                job.reusedGame = true;
                ++reusedPasses;
                log_info("core", "montage: layer " + std::to_string(job.pass + 1) +
                                     " is filmed in the game that is already open");
                continue;
            }
            log_warn("core", "montage: the open game could not be told to play the recording again (" + answer +
                                 "); starting it fresh");
            montage_close_kept_game(game, settings, job);
        } else if (job.gameKeptOpen) {
            // Kept open, but it is not the filming game any more: the player
            // started theirs meanwhile.
            job.gameKeptOpen = false;
        }
        std::this_thread::sleep_for(std::chrono::seconds(2));
        if (game.running()) {
            job.passFailure = "The filming was stopped because the game was started.";
            break;
        }
        const unsigned long again = job.startAgain ? job.startAgain() : 0;
        if (again == 0) {
            job.passFailure = "The game could not be started again for the next layer.";
            break;
        }
        job.processId = again;
    }
    // A game still open for a layer that will not be filmed now.
    montage_close_kept_game(game, settings, job);
    if (reusedPasses > 0) {
        log_info("core", "montage: " + std::to_string(reusedPasses) + " of " + std::to_string(passes - 1) +
                             " layers were filmed without starting the game again");
    }
    // Whatever the last pass left beside the recording.
    std::filesystem::remove(job.vdmPath, ec);
    std::filesystem::remove(job.cfgPath, ec);
    // The green screen and gun layers, from whatever working videos there
    // are: a run that stopped early still gets them for the stretches whose
    // passes all came in.
    const bool plainPasses = std::any_of(job.passKind.begin(), job.passKind.end(), [](int kind) { return kind >= 3; });
    if (plainPasses && (job.options.layerGreen || job.options.layerGun)) {
        try {
            montage_make_mattes(job);
        } catch (const std::exception& exception) {
            log_warn("core", std::string("montage: making the green screen layers stopped on an error: ") +
                                 exception.what());
        }
    }
    // FULL MONTAGE (2 Dec 2026): every kill's video joined into one more.
    try {
        montage_join(job);
    } catch (const std::exception& exception) {
        log_warn("core", std::string("montage: joining the videos into one stopped on an error: ") + exception.what());
    }
    // THE FRAG MOVIE (12 Dec 2026): this run's clips join the movie being
    // filmed. The edit itself comes when the whole film list is in.
    try {
        movie_collect(job);
    } catch (const std::exception& exception) {
        log_warn("core", std::string("movie: this run's clips could not be added to the movie: ") + exception.what());
    }
    montage_finalise(job);
    g_busy = false;
}

// Stops a montage and clears up.
void montage_abandon(Job& job)
{
    try {
        montage_close(job, true);
    } catch (...) {
    }
    try {
        // The cleaned copy of the recording, kept between layers.
        std::error_code ec;
        if (!job.cleanedRecording.empty()) {
            std::filesystem::remove(job.cleanedRecording, ec);
        }
    } catch (...) {
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_montageStatus.state != "done") {
            g_montageStatus.state = "failed";
            g_montageStatus.message = "Something went wrong while the footage was being filmed, so it was given up "
                                      "on. The launcher's log says what happened.";
            g_montageStatus.percent = 0;
        }
    }
    g_montageRunning = false;
}

// The last recording read for the Montage page, kept so that filming straight
// after it does not read the recording again.
struct MontageLocated {
    MontageRecording found;
    std::filesystem::path gameRoot;
    // The recording to play: itself, or the copy filled in from the server's.
    std::filesystem::path recording;
};
std::mutex g_montageLocatedMutex;
std::string g_montageLocatedKey;
MontageLocated g_montageLocated;

// Finds the recording and the player for a montage.
bool montage_locate(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                    const MontageRequest& request, MontageLocated& out, std::string& problem)
{
    if (!game_path_ready_for_launch(settings, problem)) {
        return false;
    }
    out = MontageLocated();
    out.gameRoot = std::filesystem::u8path(settings.executablePath).parent_path();
    std::error_code ec;
    if (request.recording.empty() || !std::filesystem::is_regular_file(request.recording, ec)) {
        problem = "That recording is not on this PC any more.";
        return false;
    }
    const std::string key =
        std::to_string(request.steamId) + "|" + request.playerName + "|" + request.recording.u8string() + "|" +
        std::to_string(static_cast<long long>(std::filesystem::file_size(request.recording, ec)));
    {
        std::lock_guard<std::mutex> lock(g_montageLocatedMutex);
        if (key == g_montageLocatedKey) {
            out = g_montageLocated;
            return true;
        }
    }
    const std::filesystem::path reader = launcherDir / "assets" / "tools" / "cs-clip.exe";
    if (!std::filesystem::exists(reader, ec)) {
        problem = "This launcher is missing its clip tool (assets\\tools\\cs-clip.exe).";
        return false;
    }
    std::filesystem::path usable;
    if (!usable_recording(out.gameRoot, request.recording, request.serverBaselines, usable)) {
        problem = kMontageSavedIncomplete;
        return false;
    }
    out.recording = usable;

    json::Value answer;
    int code = 0;
    {
        std::lock_guard<std::mutex> oneAtATime(g_readerMutex);
        const std::filesystem::path answerPath =
            std::filesystem::temp_directory_path(ec) / "csgo_project_montage.json";
        std::filesystem::remove(answerPath, ec);
        std::vector<std::string> arguments = {"montage", usable.u8string(), std::to_string(request.steamId),
                                              answerPath.u8string()};
        // The username too, as for a clip (not one with a double quote in it
        // or ending in a backslash: see read_highlight).
        if (!request.playerName.empty() && request.playerName.find('"') == std::string::npos &&
            request.playerName.back() != '\\') {
            arguments.push_back(request.playerName);
        }
        if (clip_end::made_by_our_game(out.gameRoot, request.recording)) {
            arguments.push_back(clip_end::kOurGameWord);  // see clip_end_before_film.hpp
        }
        code = run_hidden(reader, arguments, reader.parent_path(), 180);
        std::string parseError;
        answer = json::parse(read_file(answerPath), parseError);
        std::filesystem::remove(answerPath, ec);
    }
    if (code == 2 && !answer.is_object()) {
        // A reader from before 28 Nov 2026 does not know "montage".
        problem = "This launcher's recording reader is too old for the montage maker. Update the launcher.";
        return false;
    }
    if (code != 0 || !answer.is_object() || !answer["ok"].as_bool()) {
        const std::string said = answer["error"].as_string();
        problem = recording_reader::words_for_player(said);
        if (problem != said) {
            log_warn("core", "montage: " + usable.filename().u8string() + " could not be read: " +
                                 recording_reader::words_for_log(said, code));
        }
        return false;
    }
    MontageRecording& found = out.found;
    found.ok = true;
    found.map = answer["map"].as_string();
    found.player = answer["player"].as_string();
    found.rounds = answer["rounds"].as_integer(0);
    found.tickRate = answer["tickRate"].as_number(0.0);
    if (found.tickRate < 16.0 || found.tickRate > 256.0) {
        found.tickRate = 64.0;
    }
    found.filmTick = answer["filmTick"].as_integer(0);
    found.filmMoveTick = answer["filmMoveTick"].as_integer(0);
    for (const json::Value& kill : answer["kills"].items()) {
        MontageKill one;
        one.tick = kill["tick"].as_integer(0);
        one.round = kill["round"].as_integer(0);
        one.number = kill["n"].as_integer(0);
        one.of = kill["of"].as_integer(0);
        one.versus = kill["versus"].as_integer(0);
        one.time = kill["t"].as_number(0.0);
        one.victim = kill["victim"].as_string();
        one.weapon = kill["weapon"].as_string();
        one.place = kill["place"].as_string();
        one.headshot = kill["hs"].as_bool(false);
        one.wallbang = kill["wallbang"].as_bool(false);
        one.smoke = kill["smoke"].as_bool(false);
        one.noscope = kill["noscope"].as_bool(false);
        one.blind = kill["blind"].as_bool(false);
        one.air = kill["air"].as_bool(false);
        one.killerAt[0] = kill["kx"].as_number(0.0);
        one.killerAt[1] = kill["ky"].as_number(0.0);
        one.killerAt[2] = kill["kz"].as_number(0.0);
        one.victimAt[0] = kill["vx"].as_number(0.0);
        one.victimAt[1] = kill["vy"].as_number(0.0);
        one.victimAt[2] = kill["vz"].as_number(0.0);
        one.victimId = std::strtoull(kill["victimId"].as_string().c_str(), nullptr, 10);
        if (one.tick > 0) {
            found.kills.push_back(one);
        }
    }
    found.steamId = std::strtoull(answer["steamId"].as_string().c_str(), nullptr, 10);
    for (const json::Value& change : answer["fovs"].items()) {
        if (change.size() >= 2) {
            const long long tick = change.items()[0].as_integer(0);
            const int degrees = static_cast<int>(change.items()[1].as_integer(0));
            if (tick > 0 && degrees > 0 && degrees <= 179) {
                found.fovs.emplace_back(tick, degrees);
            }
        }
    }
    std::sort(found.fovs.begin(), found.fovs.end());
    std::sort(found.kills.begin(), found.kills.end(),
              [](const MontageKill& a, const MontageKill& b) { return a.tick < b.tick; });
    for (const json::Value& scope : answer["scopes"].items()) {
        if (scope.size() >= 2) {
            const long long from = scope.items()[0].as_integer(0);
            const long long to = scope.items()[1].as_integer(0);
            if (from > 0 && to > from) {
                found.scopes.emplace_back(from, to);
            }
        }
    }
    std::sort(found.scopes.begin(), found.scopes.end());
    // THE SOUND SYNC (17 Dec 2026): every gunshot and reload, as [tick,
    // "shot" / "reload" / "reloaded", gun]. A reader older than that has none.
    for (const json::Value& sound : answer["sounds"].items()) {
        if (sound.size() >= 3) {
            MontageSound one;
            one.tick = sound.items()[0].as_integer(0);
            const std::string kind = sound.items()[1].as_string();
            one.kind = kind == "reloaded" ? kMontageSoundReloaded : kind == "reload" ? kMontageSoundReload
                                                                                     : kMontageSoundShot;
            one.weapon = sound.items()[2].as_string();
            if (one.tick > 0 && (kind == "shot" || kind == "reload" || kind == "reloaded")) {
                found.sounds.push_back(std::move(one));
            }
        }
    }
    std::stable_sort(found.sounds.begin(), found.sounds.end(),
                     [](const MontageSound& a, const MontageSound& b) { return a.tick < b.tick; });
    {
        std::lock_guard<std::mutex> lock(g_montageLocatedMutex);
        g_montageLocatedKey = key;
        g_montageLocated = out;
    }
    return true;
}

// WHERE THE CAMERA GOES for the camera shots (orbit, fly-in, from above, side
// on, from the victim's end). The reader works it out, because it can read
// the map's walls and pull the camera in where one is in the way (its
// "camera" command, plugin\tools\demo-stats\camera.go). One path per stretch,
// as points evenly spaced in time; empty, with `why`, when it could not be done.
std::vector<std::vector<MontageCameraPoint>> montage_plan_cameras(
    const std::filesystem::path& launcherDir, const std::filesystem::path& gameRoot, const std::string& map,
    const MontageOptions& options, const std::vector<Piece>& pieces,
    const std::vector<std::vector<MontageKill>>& pieceKills, bool& wallsFound, std::string& why)
{
    std::vector<std::vector<MontageCameraPoint>> paths;
    wallsFound = false;
    std::error_code ec;
    const std::filesystem::path reader = launcherDir / "assets" / "tools" / "cs-clip.exe";
    if (!std::filesystem::exists(reader, ec)) {
        why = "This launcher is missing its clip tool (assets\\tools\\cs-clip.exe).";
        return paths;
    }
    std::string request = "{\"shots\":[";
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        if (i >= pieceKills.size() || pieceKills[i].empty()) {
            why = "A stretch has no kill to point the camera at.";
            return paths;
        }
        // The camera is planned round the stretch's first kill.
        const MontageKill& kill = pieceKills[i].front();
        const double span = static_cast<double>(std::max(1LL, pieces[i].toTick - pieces[i].fromTick));
        const double anchor = std::max(0.1, std::min(0.9, static_cast<double>(kill.tick - pieces[i].fromTick) / span));
        char text[512];
        std::snprintf(text, sizeof(text),
                      "%s{\"kind\":\"%s\",\"killer\":[%.1f,%.1f,%.1f],\"victim\":[%.1f,%.1f,%.1f],\"anchor\":%.4f,"
                      "\"distance\":%.3f,\"height\":%.1f,\"sweep\":%.1f,\"side\":%d}",
                      i == 0 ? "" : ",", options.view.c_str(), kill.killerAt[0], kill.killerAt[1], kill.killerAt[2],
                      kill.victimAt[0], kill.victimAt[1], kill.victimAt[2], anchor, options.cameraDistance,
                      options.cameraHeight, options.cameraSweep, options.cameraSide);
        request += text;
    }
    request += "]}";
    json::Value answer;
    int code = 0;
    {
        std::lock_guard<std::mutex> oneAtATime(g_readerMutex);
        const std::filesystem::path folder = std::filesystem::temp_directory_path(ec);
        const std::filesystem::path requestPath = folder / "csgo_project_camera_request.json";
        const std::filesystem::path answerPath = folder / "csgo_project_camera.json";
        std::filesystem::remove(answerPath, ec);
        if (!write_file(requestPath, request)) {
            why = "The camera request could not be written.";
            return paths;
        }
        // The map's walls come from the game's own map files.
        const std::vector<std::string> arguments = {"camera", map, requestPath.u8string(), answerPath.u8string(),
                                                    "--maps=" + (gameRoot / "csgo" / "maps").u8string()};
        code = run_hidden(reader, arguments, reader.parent_path(), 120);
        std::string parseError;
        answer = json::parse(read_file(answerPath), parseError);
        std::filesystem::remove(answerPath, ec);
        std::filesystem::remove(requestPath, ec);
    }
    if (code != 0 || !answer.is_object() || !answer["ok"].as_bool()) {
        log_warn("core", "montage: the recording reader could not work out the camera shots: " +
                             recording_reader::words_for_log(answer["error"].as_string(), code));
        why = code == 2 ? "This launcher's recording reader is too old for camera shots. Update the launcher."
                        : "The camera shots could not be worked out.";
        return paths;
    }
    wallsFound = answer["walls"].as_bool();
    for (const json::Value& shot : answer["shots"].items()) {
        std::vector<MontageCameraPoint> path;
        for (const json::Value& point : shot["points"].items()) {
            if (point.size() < 6) {
                continue;
            }
            const double from[3] = {point.items()[0].as_number(0.0), point.items()[1].as_number(0.0),
                                    point.items()[2].as_number(0.0)};
            const double at[3] = {point.items()[3].as_number(0.0), point.items()[4].as_number(0.0),
                                  point.items()[5].as_number(0.0)};
            MontageCameraPoint one;
            one.x = from[0];
            one.y = from[1];
            one.z = from[2];
            montage_look_at(from, at, one.pitch, one.yaw);
            path.push_back(one);
        }
        paths.push_back(path);
    }
    if (paths.size() != pieces.size()) {
        why = "The camera shots could not be worked out.";
        paths.clear();
    }
    return paths;
}

// One line of the script: when, in what order among lines of the same tick,
// and what.
struct MontageAction {
    long long tick = 0;
    std::string factory;
    std::string name;
    std::string body;
};

}  // namespace

// The same options with every value brought inside what the filming can do.
MontageOptions montage_checked(const MontageOptions& options)
{
    MontageOptions out = options;
    out.framesPerSecond = std::max(30, std::min(1000, out.framesPerSecond));
    // 0 (and the game's own 90) mean "leave it alone".
    if (out.fieldOfView <= 0 || out.fieldOfView == 90) {
        out.fieldOfView = 0;
    } else {
        out.fieldOfView = std::max(60, std::min(130, out.fieldOfView));
    }
    out.hud = std::max(0, std::min(2, out.hud));
    if (!(out.secondsBefore >= 1.0)) {
        out.secondsBefore = 1.0;
    }
    out.secondsBefore = std::min(15.0, out.secondsBefore);
    if (!(out.secondsAfter >= 0.5)) {
        out.secondsAfter = 0.5;
    }
    out.secondsAfter = std::min(10.0, out.secondsAfter);
    out.quality = out.quality == 1 ? 1 : 0;
    // Later on 28 Nov 2026.
    out.format = out.format == 1 ? 1 : (out.format == 2 ? 2 : 0);
    // 2 Dec 2026: 0 a video per kill, 1 a video per round, 2 a full montage.
    // 12 Dec 2026: 3 a finished frag movie ("make and edit video").
    out.output = std::max(0, std::min(3, out.output));
    out.movieLook = std::max(0, std::min(3, out.movieLook));
    out.movieTempo = out.movieTempo <= 0 ? 0 : std::max(80, std::min(200, out.movieTempo));
    out.movieOrder = out.movieOrder == 1 ? 1 : 0;
    {
        // The title: one short line, with nothing in it but ordinary letters.
        std::string title;
        for (const char c : out.movieTitle) {
            if (static_cast<unsigned char>(c) >= 32 && c != 127 && title.size() < 60) {
                title.push_back(c);
            }
        }
        while (!title.empty() && title.back() == ' ') {
            title.pop_back();
        }
        out.movieTitle = title;
    }
    out.blur = out.blur == 30 ? 30 : (out.blur == 60 ? 60 : 0);
    if (out.format == 2) {
        out.blur = 0;  // the pictures themselves are kept as filmed
    }
    if (out.blur > 0) {
        // A whole number of filmed pictures goes into each finished one, and
        // at least four, or it is not blur but a double image.
        const int each = std::max(4, (out.framesPerSecond + out.blur - 1) / out.blur);
        out.framesPerSecond = std::min(960, each * out.blur);
    }
    if (out.height != 720 && out.height != 1440 && out.height != 2160) {
        out.height = 1080;
    }
    static const char* const kViews[] = {"eyes", "victim", "third", "orbit", "flyin", "topdown", "side", "reverse", "custom"};
    bool known = false;
    for (const char* view : kViews) {
        known = known || out.view == view;
    }
    if (!known) {
        out.view = "eyes";
    }
    if (!(out.cameraDistance >= 0.4)) {
        out.cameraDistance = out.cameraDistance > 0.0 ? 0.4 : 1.0;
    }
    out.cameraDistance = std::min(3.0, out.cameraDistance);
    if (!(out.cameraHeight >= -60.0)) {
        out.cameraHeight = out.cameraHeight < 0.0 ? -60.0 : 0.0;
    }
    out.cameraHeight = std::min(600.0, out.cameraHeight);
    if (!(out.cameraSweep >= -720.0) || out.cameraSweep == 0.0) {
        out.cameraSweep = out.cameraSweep < 0.0 ? -720.0 : 140.0;
    }
    out.cameraSweep = std::min(720.0, out.cameraSweep);
    out.cameraSide = out.cameraSide < 0 ? -1 : 1;
    return out;
}

// The way a camera at `from` must face to look at `at`: pitch (down is positive,
// as the game has it) and yaw, in degrees.
void montage_look_at(const double from[3], const double at[3], double& pitch, double& yaw)
{
    const double dx = at[0] - from[0];
    const double dy = at[1] - from[1];
    const double dz = at[2] - from[2];
    const double flat = std::sqrt(dx * dx + dy * dy);
    const double toDegrees = 180.0 / 3.14159265358979323846;
    yaw = flat < 0.001 ? 0.0 : std::atan2(dy, dx) * toDegrees;
    // The game's pitch: looking down is positive, straight down is 89.
    pitch = -std::atan2(dz, flat) * toDegrees;
    pitch = std::max(-89.0, std::min(89.0, pitch));
}

namespace {

// The short way round from one yaw to another, in degrees (-180 to 180).
double montage_turn(double from, double to)
{
    double turn = std::fmod(to - from, 360.0);
    if (turn > 180.0) {
        turn -= 360.0;
    } else if (turn < -180.0) {
        turn += 360.0;
    }
    return turn;
}

// A path's camera at `along` of the way through it (0 to 1): the position on
// a smooth curve through the points either side, the angles straight between
// them, turning the short way.
MontageCameraPoint montage_path_at(const std::vector<MontageCameraPoint>& path, double along)
{
    if (path.empty()) {
        return MontageCameraPoint();
    }
    if (path.size() == 1) {
        return path.front();
    }
    along = std::max(0.0, std::min(1.0, along));
    const double place = along * static_cast<double>(path.size() - 1);
    const std::size_t i1 = std::min(path.size() - 2, static_cast<std::size_t>(place));
    const double t = place - static_cast<double>(i1);
    const MontageCameraPoint& p1 = path[i1];
    const MontageCameraPoint& p2 = path[i1 + 1];
    const MontageCameraPoint& p0 = path[i1 == 0 ? 0 : i1 - 1];
    const MontageCameraPoint& p3 = path[std::min(path.size() - 1, i1 + 2)];
    const auto curve = [t](double a, double b, double c, double d) {
        // Catmull-Rom: passes through b and c.
        return 0.5 * ((2.0 * b) + (-a + c) * t + (2.0 * a - 5.0 * b + 4.0 * c - d) * t * t +
                      (-a + 3.0 * b - 3.0 * c + d) * t * t * t);
    };
    MontageCameraPoint out;
    out.x = curve(p0.x, p1.x, p2.x, p3.x);
    out.y = curve(p0.y, p1.y, p2.y, p3.y);
    out.z = curve(p0.z, p1.z, p2.z, p3.z);
    out.pitch = p1.pitch + (p2.pitch - p1.pitch) * t;
    out.yaw = p1.yaw + montage_turn(p1.yaw, p2.yaw) * t;
    out.roll = p1.roll + (p2.roll - p1.roll) * t;
    // A zoom is only eased between two points that both say one.
    out.fov = p1.fov > 0.0 && p2.fov > 0.0 ? p1.fov + (p2.fov - p1.fov) * t : (t < 0.5 ? p1.fov : p2.fov);
    return out;
}

std::string montage_number(double value, const char* format);

// The free camera's own field of view. The game's "move the camera" command
// sets it to this every time (read out of the game file), so a wider one
// cannot be asked for; a narrower one is a zoom done to the pictures.
constexpr double kMontageCameraFov = 90.0;

// How much a point's field of view zooms the picture in: 1 for none.
double montage_zoom_of(const MontageCameraPoint& point)
{
    if (!(point.fov > 0.0) || point.fov >= kMontageCameraFov) {
        return 1.0;
    }
    const double radians = 3.14159265358979323846 / 180.0;
    const double fov = std::max(5.0, point.fov);
    return std::tan(kMontageCameraFov * 0.5 * radians) / std::tan(fov * 0.5 * radians);
}

// How much a picture tilted by `roll` degrees must be zoomed in for no
// corner of it to be empty.
double montage_tilt_cover(double roll, int width, int height)
{
    const double radians = roll * 3.14159265358979323846 / 180.0;
    const double shape = height > 0 ? static_cast<double>(width) / static_cast<double>(height) : 16.0 / 9.0;
    return std::fabs(std::cos(radians)) + std::max(shape, 1.0 / shape) * std::fabs(std::sin(radians));
}

// The zoom every picture of a tilted path is given so its corners are never
// empty: the most any point of it needs, and a hair more.
double montage_path_cover(const std::vector<MontageCameraPoint>& path, int width, int height)
{
    double cover = 1.0;
    for (const MontageCameraPoint& point : path) {
        if (std::fabs(point.roll) > 0.01) {
            cover = std::max(cover, montage_tilt_cover(point.roll, width, height) * 1.003);
        }
    }
    return cover;
}

// A value that changes in straight lines between knots (x going up), as an
// ffmpeg expression of `x`: the first value, plus each line's slope times
// how far x has got along it. Knots that lie on one straight line are joined
// first, and a long list is thinned, so the text stays short.
std::string montage_lines_text(std::vector<std::pair<double, double>> knots, const std::string& x)
{
    if (knots.empty()) {
        return "0";
    }
    // Join what lies on one line.
    for (std::size_t i = 1; i + 1 < knots.size();) {
        const double span = knots[i + 1].first - knots[i - 1].first;
        const double part = span > 0.0 ? (knots[i].first - knots[i - 1].first) / span : 0.0;
        const double straight = knots[i - 1].second + (knots[i + 1].second - knots[i - 1].second) * part;
        if (std::fabs(straight - knots[i].second) < 1e-5) {
            knots.erase(knots.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    // At most 24 lines: every so many knots are kept, and the last.
    if (knots.size() > 25) {
        std::vector<std::pair<double, double>> fewer;
        const double each = static_cast<double>(knots.size() - 1) / 24.0;
        for (int i = 0; i < 24; ++i) {
            fewer.push_back(knots[static_cast<std::size_t>(i * each)]);
        }
        fewer.push_back(knots.back());
        knots = fewer;
    }
    std::string text = montage_number(knots.front().second, "%.6f");
    for (std::size_t i = 0; i + 1 < knots.size(); ++i) {
        const double length = knots[i + 1].first - knots[i].first;
        const double rise = knots[i + 1].second - knots[i].second;
        if (!(length > 0.0) || std::fabs(rise) < 1e-9) {
            continue;
        }
        text += std::string(rise < 0.0 ? "-" : "+") + montage_number(std::fabs(rise / length), "%.9f") + "*clip(" + x +
                (knots[i].first < 0.0 ? "+" : "-") + montage_number(std::fabs(knots[i].first), "%.3f") + "\\,0\\," +
                montage_number(length, "%.3f") + ")";
    }
    return text;
}

std::string montage_number(double value, const char* format)
{
    char text[40];
    std::snprintf(text, sizeof(text), format, value);
    return text;
}

// "x y z pitch yaw" as the game's camera commands take them.
std::string montage_camera_words(const MontageCameraPoint& point)
{
    return montage_number(point.x, "%.1f") + " " + montage_number(point.y, "%.1f") + " " +
           montage_number(point.z, "%.1f") + " " + montage_number(point.pitch, "%.2f") + " " +
           montage_number(point.yaw, "%.2f");
}

// The player's name the way the watermark's name crosses to the game: "n"
// then its bytes as hex, so no letter of it can upset the console.
std::string montage_name_hex(const std::string& name)
{
    static const char* const kHex = "0123456789abcdef";
    std::string out = "n";
    for (std::size_t i = 0; i < name.size() && i < 48; ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        out.push_back(kHex[c >> 4]);
        out.push_back(kHex[c & 15]);
    }
    return out;
}

}  // namespace

// A camera path through the player's own points: `count` points evenly spaced in
// time, curving smoothly through every point given, turning the short way round.
// Empty when fewer than two points are given.
std::vector<MontageCameraPoint> montage_path_through(const std::vector<MontageCameraPoint>& points, int count)
{
    std::vector<MontageCameraPoint> path;
    if (points.size() < 2 || count < 2) {
        return path;
    }
    // WHEN the camera is at each point, as a part of the whole (0 to 1). With
    // a time on every point, each later than the one before, the times say;
    // otherwise the points are spread evenly.
    bool timed = true;
    for (std::size_t i = 0; i < points.size(); ++i) {
        timed = timed && points[i].time >= 0.0 && (i == 0 || points[i].time > points[i - 1].time);
    }
    std::vector<double> when(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        when[i] = timed ? (points[i].time - points.front().time) / (points.back().time - points.front().time)
                        : static_cast<double>(i) / static_cast<double>(points.size() - 1);
    }
    // A point that says no zoom, on a path where another does, has the
    // camera's own field of view.
    std::vector<MontageCameraPoint> given = points;
    bool zooms = false;
    for (const MontageCameraPoint& point : given) {
        zooms = zooms || (point.fov > 0.0 && point.fov < kMontageCameraFov);
    }
    for (MontageCameraPoint& point : given) {
        point.fov = zooms ? (point.fov > 0.0 ? std::min(point.fov, kMontageCameraFov) : kMontageCameraFov) : 0.0;
    }
    std::size_t at = 0;
    for (int i = 0; i < count; ++i) {
        const double along = static_cast<double>(i) / static_cast<double>(count - 1);
        while (at + 2 < given.size() && along > when[at + 1]) {
            ++at;
        }
        const double length = when[at + 1] - when[at];
        const double part = length > 0.0 ? std::max(0.0, std::min(1.0, (along - when[at]) / length)) : 0.0;
        // montage_path_at takes "how far through the points, counting each
        // gap as one": this gap, and how far into it.
        MontageCameraPoint point =
            montage_path_at(given, (static_cast<double>(at) + part) / static_cast<double>(given.size() - 1));
        point.time = -1.0;
        path.push_back(point);
    }
    return path;
}

// The ticks each stretch is filmed from and to, in order: a stretch never starts
// before tick 4, nor within five ticks of the one before it ending.
std::vector<std::pair<long long, long long>> montage_film_ticks(const std::vector<MontageStretch>& stretches)
{
    std::vector<std::pair<long long, long long>> ticks;
    long long previousEnd = 0;
    for (const MontageStretch& stretch : stretches) {
        const long long startAt = std::max({4LL, stretch.piece.fromTick, previousEnd + 5});
        const long long stopAt = std::max(startAt + 1, stretch.piece.toTick);
        ticks.emplace_back(startAt, stopAt);
        previousEnd = stopAt;
    }
    return ticks;
}

// TILT AND ZOOM (evening of 28 Nov 2026).
std::string montage_transform_filter(const std::vector<MontageCameraPoint>& path, double alongStart,
                                     double alongPerFrame, int width, int height)
{
    if (path.size() < 2 || !(alongPerFrame > 0.0)) {
        return std::string();
    }
    bool tilts = false;
    bool zooms = false;
    for (const MontageCameraPoint& point : path) {
        tilts = tilts || std::fabs(point.roll) > 0.01;
        zooms = zooms || montage_zoom_of(point) > 1.0005;
    }
    if (!tilts && !zooms) {
        return std::string();
    }
    const double cover = montage_path_cover(path, width, height);
    // Each point of the path as the picture number it falls on.
    std::vector<std::pair<double, double>> tilt;
    std::vector<std::pair<double, double>> zoom;
    for (std::size_t i = 0; i < path.size(); ++i) {
        const double along = static_cast<double>(i) / static_cast<double>(path.size() - 1);
        const double picture = (along - alongStart) / alongPerFrame;
        // The picture turns the other way from the camera.
        tilt.emplace_back(picture, -path[i].roll * 3.14159265358979323846 / 180.0);
        zoom.emplace_back(picture, cover * montage_zoom_of(path[i]));
    }
    // Colours as plain red, green and blue while the pictures are turned and
    // zoomed, so nothing is lost between two colour conversions.
    std::string text = "format=gbrp,";
    if (tilts) {
        text += "rotate=a=" + montage_lines_text(tilt, "n") + ":bilinear=1:c=black,";
    }
    // The zoom: the middle of the picture, 1/zoom of it each way, stretched
    // back over the whole picture. Placed to a fraction of a dot, so a slow
    // zoom glides instead of stepping.
    const std::string k = "(" + montage_lines_text(zoom, "(on-1)") + ")";
    text += "perspective=x0=W/2-W/(2*" + k + "):y0=H/2-H/(2*" + k + "):x1=W/2+W/(2*" + k + "):y1=H/2-H/(2*" + k +
            "):x2=W/2-W/(2*" + k + "):y2=H/2+H/(2*" + k + "):x3=W/2+W/(2*" + k + "):y3=H/2+H/(2*" + k +
            "):sense=source:eval=frame:interpolation=cubic,";
    return text;
}

// One for every `step` filmed pictures (the middle one of each group), `count`
// in all.
std::vector<MontageCameraFrame> montage_camera_frames(const std::vector<MontageCameraPoint>& path, double alongStart,
                                                      double alongPerFrame, int count, int step, int width,
                                                      int height)
{
    std::vector<MontageCameraFrame> frames;
    if (path.size() < 2 || count < 1) {
        return frames;
    }
    step = std::max(1, step);
    const double cover = montage_path_cover(path, width, height);
    const double radians = 3.14159265358979323846 / 180.0;
    // What the free camera sees from side to side on a 16:9 picture: the
    // game's field of view is measured on a 4:3 picture and widened to fit.
    const double halfAcross = std::tan(kMontageCameraFov * 0.5 * radians) * (16.0 / 9.0) / (4.0 / 3.0);
    for (int i = 0; i < count; ++i) {
        // The middle one of the filmed pictures that make this finished one.
        const double picture = static_cast<double>(i) * step + (step - 1) * 0.5;
        const MontageCameraPoint point = montage_path_at(path, alongStart + picture * alongPerFrame);
        MontageCameraFrame frame;
        frame.x = point.x;
        frame.y = point.y;
        frame.z = point.z;
        frame.pitch = point.pitch;
        frame.yaw = point.yaw;
        frame.roll = point.roll;
        frame.across = 2.0 * std::atan(halfAcross / (cover * montage_zoom_of(point))) / radians;
        frames.push_back(frame);
    }
    return frames;
}

namespace {

// The way the camera faces as a line one unit long.
void montage_facing(const MontageCameraFrame& frame, double out[3])
{
    const double radians = 3.14159265358979323846 / 180.0;
    const double flat = std::cos(frame.pitch * radians);
    out[0] = flat * std::cos(frame.yaw * radians);
    out[1] = flat * std::sin(frame.yaw * radians);
    // The game's pitch: looking down is positive.
    out[2] = -std::sin(frame.pitch * radians);
}

// A name as text inside a script: only letters, digits, spaces and dashes
// are ever in a footage name, and anything else is dropped to be sure.
std::string montage_script_name(const std::string& name)
{
    std::string out;
    for (const char c : name) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u) || c == ' ' || c == '-' || c == '(' || c == ')') {
            out.push_back(c);
        }
    }
    return out.empty() ? std::string("Footage") : out;
}

}  // namespace

// The same camera as a script After Effects runs (File, Scripts, Run Script
// File) and as one Blender runs (Scripting, Open, Run Script). Each makes a
// camera with a key on every picture.
std::string montage_after_effects_text(const std::string& name, const std::vector<MontageCameraFrame>& frames,
                                       int framesPerSecond, int width, int height)
{
    const double radians = 3.14159265358979323846 / 180.0;
    std::ostringstream out;
    out << "// CS:GO Project Montage Maker: the camera of \"" << montage_script_name(name) << "\".\n"
        << "//\n"
        << "// In After Effects: open the composition with this footage in it, then File, Scripts,\n"
        << "// Run Script File, and pick this file. It adds a camera that moves exactly as the game's\n"
        << "// camera did, so 3D layers (text, shapes, anything with its 3D switch on) stay fixed to\n"
        << "// the map as the picture moves. With no composition open it makes one.\n"
        << "//\n"
        << "// Places are in the game's own units. A 3D layer put at a camera point from the Montage\n"
        << "// page goes at: x = minus the game's y, y = minus the game's z, z = the game's x.\n"
        << "(function () {\n"
        << "    var name = \"" << montage_script_name(name) << "\";\n"
        << "    // The footage's own pictures a second. If you slow the footage down (play it at 60,\n"
        << "    // say), put that number here before running this, so the camera slows down with it.\n"
        << "    var framesPerSecond = " << std::max(1, framesPerSecond) << ";\n"
        << "    var width = " << width << ";\n"
        << "    var height = " << height << ";\n"
        << "    // One line for each picture: where the camera is (x, y, z), a point it looks at\n"
        << "    // (x, y, z), its tilt in degrees, and its zoom in dots.\n"
        << "    var k = [\n";
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const MontageCameraFrame& frame = frames[i];
        double facing[3];
        montage_facing(frame, facing);
        // After Effects: x to the right, y down, z away from you. The game:
        // x forward, y to the left, z up.
        const double place[3] = {-frame.y, -frame.z, frame.x};
        const double look[3] = {place[0] - facing[1] * 1000.0, place[1] - facing[2] * 1000.0,
                                place[2] + facing[0] * 1000.0};
        const double zoom = (static_cast<double>(width) * 0.5) / std::tan(frame.across * 0.5 * radians);
        out << "        [" << montage_number(place[0], "%.3f") << ", " << montage_number(place[1], "%.3f") << ", "
            << montage_number(place[2], "%.3f") << ", " << montage_number(look[0], "%.3f") << ", "
            << montage_number(look[1], "%.3f") << ", " << montage_number(look[2], "%.3f") << ", "
            << montage_number(frame.roll, "%.3f") << ", " << montage_number(zoom, "%.3f") << "]"
            << (i + 1 < frames.size() ? "," : "") << "\n";
    }
    out << "    ];\n"
        << "    app.beginUndoGroup(\"CS:GO Project camera\");\n"
        << "    var comp = app.project.activeItem;\n"
        << "    if (!(comp && comp instanceof CompItem)) {\n"
        << "        comp = app.project.items.addComp(name, width, height, 1, Math.max(1, k.length / framesPerSecond),\n"
        << "            Math.min(999, framesPerSecond));\n"
        << "    }\n"
        << "    var camera = comp.layers.addCamera(name + \" camera\", [comp.width / 2, comp.height / 2]);\n"
        << "    camera.autoOrient = AutoOrientType.CAMERA_OR_POINT_OF_INTEREST;\n"
        << "    var transform = camera.property(\"ADBE Transform Group\");\n"
        << "    var place = transform.property(\"ADBE Position\");\n"
        << "    var look = transform.property(\"ADBE Anchor Point\");\n"
        << "    var tilt = transform.property(\"ADBE Rotate Z\");\n"
        << "    var zoom = camera.property(\"ADBE Camera Options Group\").property(\"ADBE Camera Zoom\");\n"
        << "    // The zoom is in dots of the picture, so it follows the composition's width.\n"
        << "    var wider = comp.width / width;\n"
        << "    var times = [];\n"
        << "    var places = [];\n"
        << "    var looks = [];\n"
        << "    var tilts = [];\n"
        << "    var zooms = [];\n"
        << "    for (var i = 0; i < k.length; i++) {\n"
        << "        times.push(i / framesPerSecond);\n"
        << "        places.push([k[i][0], k[i][1], k[i][2]]);\n"
        << "        looks.push([k[i][3], k[i][4], k[i][5]]);\n"
        << "        tilts.push(k[i][6]);\n"
        << "        zooms.push(k[i][7] * wider);\n"
        << "    }\n"
        << "    place.setValuesAtTimes(times, places);\n"
        << "    look.setValuesAtTimes(times, looks);\n"
        << "    tilt.setValuesAtTimes(times, tilts);\n"
        << "    zoom.setValuesAtTimes(times, zooms);\n"
        << "    app.endUndoGroup();\n"
        << "})();\n";
    return out.str();
}

// Writes a file that gives Blender the camera's path.
std::string montage_blender_text(const std::string& name, const std::vector<MontageCameraFrame>& frames,
                                 int framesPerSecond, int width, int height)
{
    std::ostringstream out;
    out << "# CS:GO Project Montage Maker: the camera of \"" << montage_script_name(name) << "\".\n"
        << "#\n"
        << "# In Blender: the Scripting tab, Open, pick this file, then Run Script. It adds a camera\n"
        << "# that moves exactly as the game's camera did, with a key on every picture, and sets the\n"
        << "# scene's size and pictures a second to the footage's. Anything you put in the scene then\n"
        << "# stays fixed to the map when it is laid over the footage.\n"
        << "#\n"
        << "# Places are the game's own (x, y, z), in metres: one game unit is 0.01905 of a metre.\n"
        << "import math\n"
        << "\n"
        << "import bpy\n"
        << "from mathutils import Quaternion, Vector\n"
        << "\n"
        << "NAME = \"" << montage_script_name(name) << "\"\n"
        << "# The footage's own pictures a second. If you slow the footage down, put that number here.\n"
        << "FRAMES_PER_SECOND = " << std::max(1, framesPerSecond) << "\n"
        << "WIDTH = " << width << "\n"
        << "HEIGHT = " << height << "\n"
        << "METRES_PER_UNIT = 0.01905\n"
        << "# One line for each picture: where the camera is (x, y, z), which way it faces (x, y, z),\n"
        << "# its tilt in degrees, and how wide it sees from side to side in degrees.\n"
        << "K = [\n";
    for (const MontageCameraFrame& frame : frames) {
        double facing[3];
        montage_facing(frame, facing);
        out << "    (" << montage_number(frame.x, "%.3f") << ", " << montage_number(frame.y, "%.3f") << ", "
            << montage_number(frame.z, "%.3f") << ", " << montage_number(facing[0], "%.6f") << ", "
            << montage_number(facing[1], "%.6f") << ", " << montage_number(facing[2], "%.6f") << ", "
            << montage_number(frame.roll, "%.3f") << ", " << montage_number(frame.across, "%.4f") << "),\n";
    }
    out << "]\n"
        << "\n"
        << "scene = bpy.context.scene\n"
        << "lens = bpy.data.cameras.new(NAME + \" camera\")\n"
        << "camera = bpy.data.objects.new(NAME + \" camera\", lens)\n"
        << "scene.collection.objects.link(camera)\n"
        << "scene.camera = camera\n"
        << "camera.rotation_mode = \"QUATERNION\"\n"
        << "lens.sensor_fit = \"HORIZONTAL\"\n"
        << "lens.clip_start = 0.05\n"
        << "lens.clip_end = 1000.0\n"
        << "scene.render.resolution_x = WIDTH\n"
        << "scene.render.resolution_y = HEIGHT\n"
        << "scene.render.fps = FRAMES_PER_SECOND\n"
        << "scene.render.fps_base = 1.0\n"
        << "scene.frame_start = 1\n"
        << "scene.frame_end = max(1, len(K))\n"
        << "\n"
        << "before = None\n"
        << "for number, (x, y, z, fx, fy, fz, tilt, across) in enumerate(K, start=1):\n"
        << "    camera.location = Vector((x, y, z)) * METRES_PER_UNIT\n"
        << "    # A Blender camera looks down its own minus z with y up; then the tilt about that line.\n"
        << "    turn = Vector((fx, fy, fz)).to_track_quat(\"-Z\", \"Y\") @ Quaternion((0.0, 0.0, 1.0), math.radians(-tilt))\n"
        << "    # The same turn can be written two ways; keep to the one nearest the last key.\n"
        << "    if before is not None and before.dot(turn) < 0.0:\n"
        << "        turn.negate()\n"
        << "    before = turn.copy()\n"
        << "    camera.rotation_quaternion = turn\n"
        << "    lens.angle = math.radians(across)\n"
        << "    camera.keyframe_insert(\"location\", frame=number)\n"
        << "    camera.keyframe_insert(\"rotation_quaternion\", frame=number)\n"
        << "    lens.keyframe_insert(\"lens\", frame=number)\n";
    return out.str();
}

// The stretches to film for these kills: each kill gets `before` seconds in
// front and `after` seconds behind, and kills whose stretches touch or overlap
// are filmed as one. In order, never overlapping.
std::vector<Piece> montage_pieces(std::vector<long long> killTicks, double tickRate, double before, double after)
{
    std::vector<Piece> pieces;
    if (!(tickRate >= 16.0) || tickRate > 256.0) {
        tickRate = 64.0;
    }
    std::sort(killTicks.begin(), killTicks.end());
    killTicks.erase(std::unique(killTicks.begin(), killTicks.end()), killTicks.end());
    const long long lead = static_cast<long long>(before * tickRate + 0.5);
    const long long tail = static_cast<long long>(after * tickRate + 0.5);
    const long long join = static_cast<long long>(kMontageJoinSeconds * tickRate + 0.5);
    for (const long long tick : killTicks) {
        if (tick <= 0) {
            continue;
        }
        Piece piece;
        piece.fromTick = std::max(2LL, tick - lead);
        piece.toTick = tick + tail;
        if (!pieces.empty() && piece.fromTick <= pieces.back().toTick + join) {
            pieces.back().toTick = std::max(pieces.back().toTick, piece.toTick);
        } else {
            pieces.push_back(piece);
        }
    }
    return pieces;
}

// ONE VIDEO PER ROUND (2 Dec 2026). Stretches next to each other whose kills
// are in the same round are joined into one stretch, from the first one's
// start to the last one's end, so every kill of the round is in one video
// with the play between them (like a highlight clip). `picked` are the kills
// being filmed; a stretch's round is that of its picked kills.
static std::vector<Piece> montage_pieces_by_round(const std::vector<Piece>& pieces, const std::vector<MontageKill>& kills,
                                                 const std::vector<long long>& picked)
{
    const auto roundOf = [&](const Piece& piece, bool last) -> long long {
        long long found = -1;
        for (const MontageKill& kill : kills) {
            if (kill.tick < piece.fromTick || kill.tick > piece.toTick || kill.round <= 0 ||
                std::find(picked.begin(), picked.end(), kill.tick) == picked.end()) {
                continue;
            }
            if (found < 0 || last) {
                found = kill.round;
            }
            if (!last) {
                break;
            }
        }
        return found;
    };
    std::vector<Piece> out;
    long long outRound = -1;
    for (const Piece& piece : pieces) {
        const long long first = roundOf(piece, false);
        if (!out.empty() && first > 0 && first == outRound) {
            out.back().toTick = std::max(out.back().toTick, piece.toTick);
        } else {
            out.push_back(piece);
        }
        outRound = roundOf(out.back(), true);
    }
    return out;
}

std::string montage_prefix(std::size_t index)
{
    char text[16];
    std::snprintf(text, sizeof(text), "m%03u_", static_cast<unsigned>((index + 1) % 1000));
    return text;
}

// NO MUSIC IN THE FOOTAGE (12 Dec 2026). The player's music kit (round start,
// bomb, ten seconds left, round end, MVP, death camera) was being played in
// the filmed sound, which gets in the way when the footage is edited and a
// track is laid over it. Every one of the game's music volumes is set to
// nought: the main one and each of its parts, in case the game has one and not
// the other. Gunfire, steps and voices in the game are not music and stay.
// These go in the filming game's own settings folder, never in the player's.
const char* const kMontageMusicOff[] = {
    "snd_musicvolume",           "snd_menumusic_volume",   "snd_roundstart_volume",
    "snd_roundend_volume",       "snd_mapobjective_volume", "snd_tensecondwarning_volume",
    "snd_deathcamera_volume",    "snd_mvp_volume",          "snd_dzmusic_volume",
};

std::string montage_music_off_cfg()
{
    std::string out = "// Montage footage (12 Dec 2026): no music kit in the filmed sound.\n";
    for (const char* name : kMontageMusicOff) {
        out += std::string(name) + " 0\n";
    }
    return out;
}

// The main music volume once more as filming starts (one short word, as the
// film script's line is long already), in case the game read the player's
// own volumes after the settings file ran.
std::string montage_music_off_words()
{
    return std::string(kMontageMusicOff[0]) + " 0; ";
}

// THE LAYERS' FOG AND COLOUR (later on 12 Dec 2026). The map's fog and its
// colour correction were still laid over the movie layers: far players and
// the edges of the sky came out whitish on the green screen, and the green
// itself was darker at the top. Both are switched off while a layer is
// filmed; the footage passes put them back (fog_override 0,
// mat_colorcorrection 1).
const std::string kMontageLayerNoFog =
    "fog_override 1; fog_enable 0; fog_enableskybox 0; fog_enable_water_fog 0; mat_colorcorrection 0";

std::string montage_cfg_text(const MontageOptions& asked)
{
    const MontageOptions options = montage_checked(asked);
    // Which kill feed lines the game's CS:GO Project script leaves in the
    // picture: 0 all of them, 1 only the player's own kills, 2 none.
    const int feed = options.hud == 0 ? 2 : (options.everyKill ? 0 : (options.view == "victim" ? 3 : 1));
    return film_cfg_text() +
           "// Montage footage (28 Nov 2026): which kill feed lines stay in the picture.\n"
           "setinfo cs_montage_feed " + std::to_string(feed) + "\n" +
           // 12 Dec 2026: no see-through outlines of players behind walls (the
           // spectator x-ray). Seen in the green screen test: they are drawn
           // over the picture, so they would be in every layer.
           "spec_show_xray 0\n" +
           // Later on 12 Dec 2026: with tv_transmitall 0 the game follows the
           // server camera's fixed shots in a server recording whatever
           // spec_autodirector says, so filming through a player's eyes kept
           // jumping to a doorway. Our servers record everything. (The GC
           // sets it again from inside the game, see client_movie_layers.cpp.)
           "tv_transmitall 1\n" +
           // 12 Dec 2026: voice chat in the sound when the player asks for it.
           (options.voiceChat ? "voice_enable 1\n" : "") +
           montage_music_off_cfg();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::string montage_vdm_text(const std::vector<Piece>& pieces,
                             const std::vector<std::pair<long long, long long>>& scopes,
                             const std::string& movieFolder, const MontageOptions& options)
{
    MontageScript script;
    for (const Piece& piece : pieces) {
        MontageStretch stretch;
        stretch.piece = piece;
        script.stretches.push_back(stretch);
    }
    script.scopes = scopes;
    script.movieFolder = movieFolder;
    script.options = options;
    return montage_script_text(script);
}

std::string montage_script_text(const MontageScript& script)
{
    const MontageOptions options = montage_checked(script.options);
    // The depth layer is a picture of distances: nothing is drawn over it.
    const bool depth = script.layer == 1;
    // Our own green screen (6) and gun (7) layers (12 Dec 2026): nothing
    // drawn over them either.
    const bool matte = script.layer == 6 || script.layer == 7;
    // Players through walls (8, 17 Dec 2026): nothing drawn over it either.
    const bool xrayLayer = script.layer == 8;
    // The plain passes the green screen and gun layers are worked out from
    // (3 the players without the gun, 4 neither, 5 both): nothing drawn over
    // them either, and everything that differs from one playing to the next
    // switched off.
    const bool plain = script.layer >= 3 && script.layer <= 5;
    const int hud = depth || plain || matte || xrayLayer ? 0 : options.hud;
    const bool crosshair = options.crosshair && !depth && !plain && !matte && !xrayLayer;
    // 3 is "the player's own kills" through the victim's eyes, where the line
    // the game marks is the victim's death (see cs_watermark.js).
    const int feed = hud == 0 ? 2 : (options.everyKill ? 0 : (options.view == "victim" ? 3 : 1));
    const std::string wide = std::to_string(options.fieldOfView);
    const double rate = script.tickRate >= 16.0 && script.tickRate <= 256.0 ? script.tickRate : 64.0;

    // Scopes that touch are one scope, so the field of view is never told
    // two things on the same tick.
    std::vector<std::pair<long long, long long>> scopes;
    {
        std::vector<std::pair<long long, long long>> sorted = script.scopes;
        std::sort(sorted.begin(), sorted.end());
        for (const auto& scope : sorted) {
            if (scope.second <= scope.first) {
                continue;
            }
            if (!scopes.empty() && scope.first <= scopes.back().second + 2) {
                scopes.back().second = std::max(scopes.back().second, scope.second);
            } else {
                scopes.push_back(scope);
            }
        }
    }
    // SMOOTH SCOPES (later on 28 Nov 2026). When the reader gives the game's
    // own field of view over time (90, then 40 or 10 with a scope up), the
    // wide field of view is eased down to the scope's and back over about a
    // tenth of a second, a step every tick, instead of being switched.
    std::vector<std::pair<long long, int>> fovs = script.fovs;
    std::sort(fovs.begin(), fovs.end());
    const auto shown = [&options](int games) {
        // What the picture should use when the game itself is using `games`.
        return games >= 90 ? static_cast<double>(options.fieldOfView) : static_cast<double>(games);
    };
    const auto games_at = [&fovs](long long tick) {
        int now = 90;
        for (const auto& change : fovs) {
            if (change.first > tick) {
                break;
            }
            now = change.second;
        }
        return now;
    };
    const long long easeTicks = std::max(2LL, static_cast<long long>(0.09 * rate + 0.5));

    std::vector<MontageAction> actions;
    // LONG COMMAND LINES (18 Dec 2026). The game keeps only the first 511
    // characters of a recording script's command line. The X-ray layer's
    // line was about 680, so everything after r_shadows was dropped without
    // a word: r_novis 1, r_occlusion 0 and r_portalsopenall 1 never reached
    // the game, and the enemy behind the crates on the owner's AK wallbang
    // was never drawn (the same settings typed in the console showed him).
    // A long line is now sent as several short ones on the same tick, in
    // order, each cut at a "; ".
    const auto add = [&actions](long long tick, const char* factory, const std::string& name, const std::string& body) {
        const std::string head = "\t\tcommands \"";
        const std::string tail = "\"\n";
        std::vector<std::string> bodies;
        if (std::string(factory) == "PlayCommands" && body.size() > head.size() + tail.size() + 240 &&
            body.compare(0, head.size(), head) == 0 &&
            body.compare(body.size() - tail.size(), tail.size(), tail) == 0) {
            const std::string text = body.substr(head.size(), body.size() - head.size() - tail.size());
            std::string piece;
            std::size_t at = 0;
            while (at <= text.size()) {
                std::size_t end = text.find("; ", at);
                const std::string part = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
                if (!piece.empty() && piece.size() + 2 + part.size() > 240) {
                    bodies.push_back(head + piece + tail);
                    piece.clear();
                }
                piece += (piece.empty() ? "" : "; ") + part;
                if (end == std::string::npos) {
                    break;
                }
                at = end + 2;
            }
            if (!piece.empty()) {
                bodies.push_back(head + piece + tail);
            }
        } else {
            bodies.push_back(body);
        }
        for (std::size_t i = 0; i < bodies.size(); ++i) {
            MontageAction action;
            action.tick = tick;
            action.factory = factory;
            action.name = bodies.size() > 1 ? name + " (" + std::to_string(i + 1) + " of " + std::to_string(bodies.size()) + ")"
                                            : name;
            action.body = bodies[i];
            actions.push_back(action);
        }
    };
    const std::vector<std::pair<long long, long long>> filmTicks = montage_film_ticks(script.stretches);
    // A plain pass films faster, from a little earlier to a little later (see
    // "LINING THE PASSES UP"), so the launcher can line it up afterwards.
    const std::vector<std::pair<int, int>> leads = montage_plain_leads(filmTicks);
    const int filmRate = options.framesPerSecond * (plain ? montage_match_steps(options.framesPerSecond) : 1);
    long long previousEnd = 0;
    for (std::size_t i = 0; i < script.stretches.size(); ++i) {
        const MontageStretch& stretch = script.stretches[i];
        const Piece& piece = stretch.piece;
        const bool last = i + 1 == script.stretches.size();
        const long long startAt = filmTicks[i].first - (plain ? leads[i].first : 0);
        const long long stopAt = filmTicks[i].second + (plain ? leads[i].second : 0);
        const auto along = [&piece](long long tick) {
            return piece.toTick > piece.fromTick
                       ? static_cast<double>(tick - piece.fromTick) / static_cast<double>(piece.toTick - piece.fromTick)
                       : 0.0;
        };

        // WHOSE EYES OR WHICH CAMERA, the gun, and the layer. sv_cheats is the
        // game's own switch for these commands; it only ever applies to this
        // hidden copy of the game playing a recording, never to a match.
        std::string view = "sv_cheats 1";
        if (!stretch.path.empty()) {
            view += "; spec_autodirector 0; spec_mode 6; spec_goto " +
                    montage_camera_words(montage_path_at(stretch.path, along(startAt)));
        } else if (!stretch.view.empty()) {
            view += "; " + stretch.view;
        }
        if (!depth && !matte && !xrayLayer) {
            // The movie layers and the depth layer's fog off, in case the
            // game has just filmed one of them (12 Dec 2026), and the
            // players-through-walls layer's drawing of hidden players
            // (17 Dec 2026).
            view += "; setinfo cs_movie_layer none; fog_override 0; mat_colorcorrection 1; r_3dsky 1; r_shadows 1; "
                    "r_novis 0; r_occlusion 1; r_portalsopenall 0; r_drawworld 1; r_drawstaticprops 1; r_drawdetailprops 1; r_drawbrushmodels 1; r_drawdecals 1; r_drawropes 1; mat_disable_bloom 0";
        }
        if (plain) {
            // The gun only in pass 5; the other players in all but pass 4.
            view += std::string("; r_depthoverlay 0; r_drawviewmodel ") + (script.layer == 5 ? "1" : "0");
            view += std::string("; r_drawothermodels ") + (script.layer == 4 ? "0" : "1");
            // What is not the same twice: particles (smoke, sparks, muzzle
            // flashes), shadows (a player's goes when the player does), the
            // glow and exposure the game works out from the whole picture,
            // the light gunfire throws on the walls, and (late on 29 Nov
            // 2026) ropes and wires that swing, grass that sways and the
            // little glowing sprites. The depth layer's look is switched off
            // too, as the game may have just filmed it.
            view += "; mat_debugdepth 0; r_drawparticles 0; r_drawtracers_firstperson 0; cl_csm_enabled 0; "
                    "r_shadows 0; mat_postprocess_enable 0; mat_force_tonemap_scale 1; r_dynamic 0; "
                    "muzzleflash_light 0; r_drawropes 0; r_drawdetailprops 0; r_drawsprites 0";
        } else if (depth) {
            view += std::string("; setinfo cs_movie_depth_far ") + std::to_string(kMontageDepthFar) +
                    "; setinfo cs_movie_layer depth; mat_queue_mode 0; r_depthoverlay 0; mat_debugdepth 0; "
                    "r_drawviewmodel " +
                    (options.showGun ? "1" : "0") +
                    "; r_drawothermodels 1; r_drawparticles 0; r_drawtracers_firstperson 0; "
                    "mat_postprocess_enable 0; mat_force_tonemap_scale 1; r_3dsky 0; mat_disable_bloom 1; r_novis 0; r_occlusion 1; r_portalsopenall 0; r_drawworld 1; r_drawstaticprops 1; r_drawdetailprops 1; r_drawbrushmodels 1; r_drawdecals 1; r_drawropes 1; " +
                    kMontageLayerNoFog;
        } else if (xrayLayer) {
            // PLAYERS THROUGH WALLS (8, 17 Dec 2026): GC movie layer "xray"
            // (the screen black, the map, sky, effects and your own hands left
            // out, every other player and what they hold flat white). The
            // game normally skips drawing players it works out are behind
            // walls, so that is switched off for this layer (r_novis 1,
            // r_occlusion 0; both need sv_cheats, and only ever while a
            // recording plays). Every other layer sets them back.
            // 18 Dec 2026: the map stays drawn (the GC makes it invisible). Hiding
            // it with r_drawworld 0 was tried: the game then stops clearing the
            // screen, and the loading picture stayed behind with the players
            // smearing white trails over it. The big soft white shape in the
            // first X-ray film was the game's glow and blur passes, which the GC
            // now leaves out of every layer.
            view += std::string("; setinfo cs_movie_layer xray; mat_queue_mode 0; ") + kMontageLayerNoFog +
                    "; r_3dsky 0; r_depthoverlay 0; mat_debugdepth 0; r_drawviewmodel 0; r_drawothermodels 1; "
                    "r_drawparticles 0; r_drawtracers_firstperson 0; mat_postprocess_enable 0; "
                    "mat_force_tonemap_scale 1; mat_disable_bloom 1; r_shadows 0; r_novis 1; r_occlusion 0; r_portalsopenall 1; "
                    "r_drawworld 1; r_drawstaticprops 1; r_drawdetailprops 1; r_drawbrushmodels 1; r_drawdecals 1; r_drawropes 1";
        } else if (matte) {
            // OUR OWN GREEN SCREEN (6) AND GUN (7) LAYERS: GC movie layer
            // "green" (the map, sky and props solid green; players, guns,
            // hands, skins, stickers and charms as normal) and "gun" (the gun
            // in your hands alone; everything else, other players included,
            // green). The other players cannot be left out with
            // r_drawothermodels 0: that hides the gun in your hands too. No
            // bloom or exposure changes, so the green stays exactly green, and
            // no soft shadows (they left darker patches where players and
            // swaying trees threw them).
            view += std::string("; setinfo cs_movie_layer ") + (script.layer == 7 ? "gun" : "green") +
                    "; mat_queue_mode 0; " + kMontageLayerNoFog + "; r_3dsky 1; r_depthoverlay 0; mat_debugdepth 0; r_drawviewmodel " +
                    (script.layer == 7 || options.showGun ? "1" : "0") +
                    "; r_drawothermodels 1; r_drawparticles 0; r_drawtracers_firstperson 0; mat_postprocess_enable 0; "
                    "mat_force_tonemap_scale 1; mat_disable_bloom 1; r_shadows 0; r_novis 0; r_occlusion 1; r_portalsopenall 0; "
                    "r_drawworld 1; r_drawstaticprops 1; r_drawdetailprops 1; r_drawbrushmodels 1; r_drawdecals 1; r_drawropes 1";
        } else {
            view += std::string("; r_depthoverlay 0; r_drawviewmodel ") + (options.showGun ? "1" : "0");
            view += std::string("; r_drawothermodels ") + (script.layer == 2 ? "0" : "1");
            // Every layer says what the depth layer changed, back as the game
            // has it (29 Nov 2026): when the game stays open between layers,
            // the depth layer's settings would otherwise still be set. (The
            // plain passes come last and set everything they change.)
            view += "; mat_debugdepth 0";
            if (script.layer == 2) {
                view += "; r_drawparticles 1; r_drawtracers_firstperson 1; mat_postprocess_enable 1; "
                        "mat_force_tonemap_scale 0";
            }
        }
        if (!script.playerName.empty()) {
            view += "; setinfo cs_montage_who " + montage_name_hex(script.playerName);
        }

        // The same jump, slow stretch and normal second as a highlight clip
        // (see kLandBeforeTicks): the skins need the time to be painted.
        const long long skipTo = std::max(1LL, piece.fromTick - kLandBeforeTicks);
        bool earlyView = false;
        bool jumped = false;
        // STEADY: the game's pictures a second are fixed on the recording's
        // first tick, before the jump to the first kill, and stay fixed to
        // the end (120 between stretches, so getting to each one is quick;
        // the filming rate while filming). Every moment the game draws from
        // then on is the same from one playing to the next, which is what
        // lets two passes be compared dot for dot.
        if (script.steady && i == 0) {
            add(1, "PlayCommands", "pictures a second, fixed from the start",
                "\t\tcommands \"sv_cheats 1; host_framerate " + std::to_string(kMontageSteadyRate) + "\"\n");
        }
        const long long skipAt = i == 0 ? (script.steady ? 3 : 1) : previousEnd + 2;
        if (i == 0 || skipTo > skipAt + 64) {
            jumped = true;
            add(skipAt, "SkipAhead", i == 0 ? "to the first kill" : "to the next kill",
                "\t\tskiptotick \"" + std::to_string(skipTo) + "\"\n");
            const long long normalAt = piece.fromTick - kNormalSpeedTicks;
            if (normalAt > skipTo + 1 && !script.quick) {
                add(skipTo + 1, "PlayCommands", "slow while the skins are painted",
                    std::string("\t\tcommands \"demo_timescale ") + (i == 0 ? kFirstSlowSpeed : kLaterSlowSpeed) + "\"\n");
                // The view is picked as soon as the game lands too, so it has
                // settled long before filming starts.
                if (skipTo + 2 < startAt - 2) {
                    add(skipTo + 2, "PlayCommands", "the montage view, early", "\t\tcommands \"" + view + "\"\n");
                    earlyView = true;
                }
                // HOLD WHILE THE SKINS ARE PAINTED (12 Dec 2026). With layers
                // the game's pictures a second are fixed from the start
                // (STEADY), so the slow stretch above no longer takes real
                // time: the game rushes through it as fast as it can draw, and
                // in a freshly started game the gun was still plain when the
                // footage began while the later layers had its skin. Here the
                // recording is paused and the launcher, seeing kMontageHoldMark
                // in the game's console, lets it carry on after a few real
                // seconds (kMontageHoldFirstSeconds / kMontageHoldSeconds).
                if (script.steady && skipTo + 3 < normalAt) {
                    add(skipTo + 3, "PlayCommands", "hold while the skins are painted",
                        std::string("\t\tcommands \"demo_pause; echo ") + kMontageHoldMark + "\"\n");
                }
                add(normalAt, "PlayCommands", "normal speed again", "\t\tcommands \"demo_timescale 1\"\n");
            }
        }
        // The view as soon as the game lands in every pass (17 Dec 2026):
        // the layer passes skip the slow stretch above, so until now they
        // only picked whose eyes to look through two ticks before filming.
        if (jumped && !earlyView && skipTo + 2 < startAt - 2 && !stretch.view.empty()) {
            add(skipTo + 2, "PlayCommands", "the montage view, as the game lands", "\t\tcommands \"" + view + "\"\n");
        }
        add(startAt - 2, "PlayCommands", "the montage view", "\t\tcommands \"" + view + "\"\n");

        // THE MONTAGE LOOK, one tick before filming.
        const bool smoothZoom = options.fieldOfView > 0 && script.followZoom && !fovs.empty();
        bool scopedAtStart = false;
        for (const auto& scope : scopes) {
            scopedAtStart = scopedAtStart || (scope.first <= startAt && scope.second > startAt);
        }
        std::string look = "sv_cheats 1; cl_draw_only_deathnotices ";
        look += hud == 2 ? "0" : "1";
        look += std::string("; crosshair ") + (crosshair ? "1" : "0");
        look += "; setinfo cs_clip 1; setinfo cs_montage_feed " + std::to_string(feed);
        // 29 Nov 2026 (afternoon): which HUD, for the game's own script, which
        // keeps pings, markers, the spectator bar and the like out of the
        // picture unless the full HUD was asked for.
        look += "; setinfo cs_montage_hud " + std::to_string(hud);
        if (options.fieldOfView > 0) {
            if (smoothZoom) {
                look += "; fov_cs_debug " + montage_number(shown(games_at(startAt - 1)), "%.1f");
            } else if (script.followZoom) {
                look += "; fov_cs_debug " + (scopedAtStart ? std::string("0") : wide);
            } else {
                look += "; fov_cs_debug " + wide;
            }
        }
        add(startAt - 1, "PlayCommands", "the montage look", "\t\tcommands \"" + look + "\"\n");
        // 29 Nov 2026 (afternoon): the clean picture is also asked for as
        // soon as the game lands, long before filming. Set only one tick
        // before, the first pictures of the first stretch could still show
        // the HUD, the chat and the net graph while the game took them away.
        {
            const long long early = skipTo + 2;
            if (early < startAt - 2) {
                std::string clean = std::string("sv_cheats 1; net_graph 0; cl_showfps 0; voice_enable ") +
                                    (options.voiceChat ? "1" : "0") + "; cl_draw_only_deathnotices ";
                clean += hud == 2 ? "0" : "1";
                clean += std::string("; crosshair ") + (crosshair ? "1" : "0");
                clean += "; setinfo cs_clip 1; setinfo cs_montage_feed " + std::to_string(feed);
                clean += "; setinfo cs_montage_hud " + std::to_string(hud);
                add(early, "PlayCommands", "the clean picture, early", "\t\tcommands \"" + clean + "\"\n");
            }
        }
        add(startAt, "PlayCommands", "start filming",
            std::string("\t\tcommands \"snd_mute_losefocus 0; engine_no_focus_sleep 0; fps_max 0; net_graph 0; "
                        "cl_showfps 0; voice_enable ") + (options.voiceChat ? "1" : "0") + "; " + montage_music_off_words() +
                "volume 0.5; host_framerate " +
                std::to_string(filmRate) + "; startmovie " + script.movieFolder + "/" +
                montage_prefix(i) + " " + film_picture_words(script.pictureEnding, kMontagePictureQuality) + "\"\n");

        if (smoothZoom) {
            int before = games_at(startAt - 1);
            for (const auto& change : fovs) {
                if (change.first < startAt) {
                    continue;
                }
                if (change.first >= stopAt) {
                    break;
                }
                const double from = shown(before);
                const double to = shown(change.second);
                before = change.second;
                if (from == to) {
                    continue;
                }
                for (long long step = 1; step <= easeTicks; ++step) {
                    const long long tick = change.first + step - 1;
                    if (tick >= stopAt) {
                        break;
                    }
                    const double part = static_cast<double>(step) / static_cast<double>(easeTicks);
                    const double eased = part * part * (3.0 - 2.0 * part);
                    add(tick, "PlayCommands", "zoom",
                        "\t\tcommands \"fov_cs_debug " + montage_number(from + (to - from) * eased, "%.1f") + "\"\n");
                }
            }
        } else if (options.fieldOfView > 0 && script.followZoom) {
            // No field of view from the reader: the wide view is switched off
            // for exactly the stretches the player was scoped.
            for (const auto& scope : scopes) {
                if (scope.second <= startAt || scope.first >= stopAt) {
                    continue;
                }
                if (scope.first > startAt) {
                    add(scope.first, "PlayCommands", "scope up", "\t\tcommands \"fov_cs_debug 0\"\n");
                }
                if (scope.second < stopAt) {
                    add(scope.second, "PlayCommands", "scope down", "\t\tcommands \"fov_cs_debug " + wide + "\"\n");
                }
            }
        }

        // THE CAMERA PATH. The game's own "lerp the camera to" command eases
        // in and out, so one long move would be fine but a path of several
        // would stop and start at every point. Instead the camera is sent to
        // where it should be one tick on, every tick, to arrive in exactly
        // one tick: the game moves it smoothly on every picture in between,
        // and the path's own shape decides the speed.
        if (!stretch.path.empty()) {
            const std::string oneTick = montage_number(1.0 / rate, "%.5f");
            for (long long tick = startAt; tick < stopAt; ++tick) {
                add(tick, "PlayCommands", "camera",
                    "\t\tcommands \"spec_lerpto " + montage_camera_words(montage_path_at(stretch.path, along(tick + 1))) +
                        " 0 " + oneTick + "\"\n");
            }
        }

        // KEEP THE VIEW ON THE PLAYER (12 Dec 2026). In a freshly started game
        // playing a server recording, the game is still working through a
        // pile of old events after the jump ("DispatchAsyncEvent backlog"),
        // and one of them moves the camera to a fixed spot a moment after
        // filming starts: every footage pass with layers came out showing a
        // doorway on Mirage from about a quarter of a second in, while the
        // layers filmed after it in the same game were right. So whose eyes
        // (or the third person view) is set again every kKeepViewTicks while
        // filming; once the pile is worked through this changes nothing.
        //
        // 17 Dec 2026: sending all of it again made the footage flicker:
        // every so often, for a few pictures, the camera showed the inside of
        // the player's own model (seen on the owner's Cache AK wallbang about
        // every 0.6 s) or jumped to another player (his MP9 2k).
        // And the repeats only lock the camera on: picking the player again
        // (spec_player_by_accountid) and the view (spec_mode) every 8 ticks
        // is what knocked the camera to another spot for 10 to 14 pictures
        // (exactly one 8 tick gap) about every 0.7 s on all ten of the
        // owner's Cache clips.
        if (stretch.path.empty() && !stretch.view.empty()) {
            // The view (spec_mode) is sent again too: with the lock alone, the
            // depth layer of the owner's AK wallbang was filmed in third
            // person for its first 4 s (the stray event changes the view).
            std::string keep = stretch.view;
            const std::size_t lock = keep.find("spec_lock_to_accountid ");
            if (lock != std::string::npos) {
                const std::size_t endLock = keep.find(';', lock);
                keep = "spec_autodirector 0; spec_autodirector_cameraman 0; " +
                       keep.substr(lock, endLock == std::string::npos ? std::string::npos : endLock - lock);
                const std::size_t mode = stretch.view.find("spec_mode ");
                if (mode != std::string::npos) {
                    const std::size_t endMode = stretch.view.find(';', mode);
                    keep += "; " + stretch.view.substr(mode, endMode == std::string::npos ? std::string::npos : endMode - mode);
                }
            }
            const long long keepUntil = std::min(stopAt, startAt + kKeepViewForTicks);
            for (long long tick = startAt + kKeepViewTicks; tick < keepUntil; tick += kKeepViewTicks) {
                add(tick, "PlayCommands", "keep the view on the player", "\t\tcommands \"" + keep + "\"\n");
            }
        }

        // No quit: the launcher sees the pictures stop and closes the game
        // itself, as for a highlight clip.
        add(stopAt, "PlayCommands", "stop filming",
            std::string("\t\tcommands \"endmovie; host_framerate ") +
                (script.steady ? std::to_string(kMontageSteadyRate) : std::string("0")) +
                (last ? "; volume 0" : "") + "\"\n");
        previousEnd = stopAt;
    }
    std::stable_sort(actions.begin(), actions.end(),
                     [](const MontageAction& a, const MontageAction& b) { return a.tick < b.tick; });
    std::ostringstream out;
    out << "demoactions\n{\n";
    int number = 0;
    for (const MontageAction& action : actions) {
        out << "\t\"" << ++number << "\"\n\t{\n"
            << "\t\tfactory \"" << action.factory << "\"\n"
            << "\t\tname \"" << action.name << "\"\n"
            << "\t\tstarttick \"" << action.tick << "\"\n"
            << action.body << "\t}\n";
    }
    out << "}\n";
    return out.str();
}

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::vector<std::string> montage_encoder_arguments(const std::string& prefix, int frames, int framesPerSecond,
                                                   bool sound, double lead, int quality, const std::string& output)
{
    MontageEncode encode;
    encode.prefix = prefix;
    encode.frames = frames;
    encode.framesPerSecond = framesPerSecond;
    encode.sound = sound;
    encode.lead = lead;
    encode.quality = quality;
    encode.output = output;
    return montage_video_arguments(encode);
}

// MOTION BLUR (made faster in the evening of 28 Nov 2026). Every `blend`
// filmed pictures become one finished picture, their plain average, at
// `finishedRate` a second. The pictures are dealt out into `blend` streams
// (the first of each group to one, the second to the next...) and the streams
// averaged picture by picture, so each filmed picture is added in once.
//
// It used to be a running average of the last `blend` pictures worked out for
// EVERY picture and then thinned to one in `blend`: the same result for all
// but the first picture, at several times the work. (The first finished
// picture was the first filmed picture alone, unblurred, and every group was
// one picture late. Both are put right here.) A last group that is not full
// is left out.
std::string montage_blur_filter(int blend, int finishedRate)
{
    if (blend < 2) {
        return std::string();
    }
    const std::string rate = std::to_string(finishedRate);
    std::string text = "split=" + std::to_string(blend);
    for (int i = 0; i < blend; ++i) {
        text += "[b" + std::to_string(i) + "]";
    }
    for (int i = 0; i < blend; ++i) {
        text += ";[b" + std::to_string(i) + "]select=eq(mod(n\\," + std::to_string(blend) + ")\\," +
                std::to_string(i) + "),setpts=N/" + rate + "/TB[c" + std::to_string(i) + "]";
    }
    text += ";";
    for (int i = 0; i < blend; ++i) {
        text += "[c" + std::to_string(i) + "]";
    }
    text += "mix=inputs=" + std::to_string(blend) + ":duration=shortest,";
    return text;
}

// The output half of a working video (montage_middle_arguments): what it is
// made of and where it goes. Kept apart so the footage's working copy can be
// made in the same run as the footage's video, from pictures read once.
std::vector<std::string> montage_middle_output(const MontageEncode& encode)
{
    const std::string fps = std::to_string(std::max(1, encode.framesPerSecond));
    char lengthText[32];
    std::snprintf(lengthText, sizeof(lengthText), "%.4f",
                  static_cast<double>(encode.frames) / std::max(1, encode.framesPerSecond));
    const std::string length = lengthText;
    return {"-map", "0:v:0", "-map", "1:a:0", "-frames:v", std::to_string(encode.frames), "-vf",
            // Red, green and blue whole on every dot: the difference between
            // two of these is what finds the players.
            encode.transform + "format=rgb24", "-af",
            "aresample=48000,atrim=duration=" + length + ",apad=whole_dur=" + length, "-r", fps, "-c:v",
            "libx264rgb", "-preset", "ultrafast", "-crf", encode.quality == 1 ? "6" : "10", "-g", "60",
            "-c:a", "pcm_s16le", "-t", length, encode.output};
}

// A pass's pictures kept as a video for working a matte out later: every colour
// whole (no thinning of the colour as an ordinary video has), nothing resized,
// the tilt and zoom already done.
std::vector<std::string> montage_middle_arguments(const MontageEncode& encode)
{
    const std::string fps = std::to_string(std::max(1, encode.framesPerSecond));
    std::vector<std::string> arguments = {"-y", "-loglevel", "error", "-framerate", fps, "-start_number", "0",
                                          "-i", encode.prefix + "%04d." + (encode.pictureEnding == "tga" ? "tga" : "jpg")};
    if (encode.sound) {
        if (encode.lead > 0.0) {
            arguments.insert(arguments.end(), {"-ss", seconds_text(encode.lead)});
        }
        arguments.insert(arguments.end(), {"-i", encode.prefix + ".wav"});
    } else {
        arguments.insert(arguments.end(), {"-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo"});
    }
    const std::vector<std::string> output = montage_middle_output(encode);
    arguments.insert(arguments.end(), output.begin(), output.end());
    return arguments;
}

// LINING A PLAIN PASS UP WITH THE FOOTAGE (late on 29 Nov 2026). Both are small
// grey pictures, `width` by `height`, one after another: the footage one per
// filmed picture, the plain pass `steps` per filmed picture.
int montage_match_first(const std::vector<unsigned char>& footage, const std::vector<unsigned char>& plain,
                        int width, int height, int steps, int guess, int reach)
{
    const std::size_t size = static_cast<std::size_t>(std::max(0, width)) * static_cast<std::size_t>(std::max(0, height));
    if (size == 0 || steps < 1 || width < 8 || height < 8) {
        return std::max(0, guess);
    }
    const int footageCount = static_cast<int>(footage.size() / size);
    const int plainCount = static_cast<int>(plain.size() / size);
    // The part compared: the top 55% of the picture, a few dots in from the
    // edges, leaving out the top right corner where the kill feed is.
    const int bottom = height * 55 / 100;
    const int feedLeft = width * 70 / 100;
    const int feedBottom = height * 25 / 100;
    // The edges of one picture: how much each dot differs from the one to its
    // right and the one below it.
    const auto edges = [&](const std::vector<unsigned char>& pictures, int which, std::vector<int>& out) {
        out.clear();
        const unsigned char* p = pictures.data() + static_cast<std::size_t>(which) * size;
        for (int y = 2; y < bottom; ++y) {
            for (int x = 2; x < width - 3; ++x) {
                if (y < feedBottom && x >= feedLeft) {
                    continue;
                }
                const int here = p[y * width + x];
                out.push_back(std::abs(here - p[y * width + x + 1]) + std::abs(here - p[(y + 1) * width + x]));
            }
        }
    };
    std::vector<std::vector<int>> footageEdges(static_cast<std::size_t>(footageCount));
    for (int n = 0; n < footageCount; ++n) {
        edges(footage, n, footageEdges[static_cast<std::size_t>(n)]);
    }
    std::vector<std::vector<int>> plainEdges(static_cast<std::size_t>(plainCount));
    const auto plain_edges = [&](int m) -> const std::vector<int>& {
        std::vector<int>& slot = plainEdges[static_cast<std::size_t>(m)];
        if (slot.empty()) {
            edges(plain, m, slot);
        }
        return slot;
    };
    // Only the pictures where the camera or the scene moves can tell the
    // runs apart; on still ones every run looks the same and only the
    // video's own noise differs. So only pictures that move at least a
    // third as much as the most moving one are compared, and with no movement
    // at all the guess stands.
    std::vector<double> movement(static_cast<std::size_t>(footageCount), 0.0);
    double most = 0.0;
    for (int n = 1; n < footageCount; ++n) {
        const std::vector<int>& a = footageEdges[static_cast<std::size_t>(n)];
        const std::vector<int>& b = footageEdges[static_cast<std::size_t>(n - 1)];
        long long sum = 0;
        for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
            sum += std::abs(a[i] - b[i]);
        }
        movement[static_cast<std::size_t>(n)] = a.empty() ? 0.0 : static_cast<double>(sum) / a.size();
        most = std::max(most, movement[static_cast<std::size_t>(n)]);
    }
    const double enough = std::max(1.5, most / 3.0);
    int moving = 0;
    for (const double amount : movement) {
        moving += amount >= enough ? 1 : 0;
    }
    if (moving == 0) {
        return std::max(0, guess);
    }
    int best = std::max(0, guess);
    double bestScore = -1.0;
    const int needed = std::max(1, moving * 8 / 10);
    for (int first = std::max(0, guess - reach); first <= guess + reach; ++first) {
        double total = 0.0;
        int used = 0;
        for (int n = 0; n < footageCount; ++n) {
            const int m = first + n * steps;
            if (m >= plainCount) {
                break;
            }
            if (movement[static_cast<std::size_t>(n)] < enough) {
                continue;
            }
            const std::vector<int>& a = footageEdges[static_cast<std::size_t>(n)];
            const std::vector<int>& b = plain_edges(m);
            long long sum = 0;
            for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
                sum += std::abs(a[i] - b[i]);
            }
            total += static_cast<double>(sum);
            ++used;
        }
        if (used < needed || used == 0) {
            continue;
        }
        const double score = total / used;
        const double close = 1e-9 * (1.0 + bestScore);
        if (bestScore < 0.0 || score < bestScore - close ||
            (std::fabs(score - bestScore) <= close && std::abs(first - guess) < std::abs(best - guess))) {
            best = first;
            bestScore = score;
        }
    }
    return best;
}

namespace {

// A layer cut out of the footage: `footage`, `with` and `without` are three
// working videos of the same stretch (montage_middle_arguments made them).
std::vector<std::string> montage_matte_arguments(const MontageEncode& encode)
{
    const int filmed = std::max(1, encode.framesPerSecond);
    const int blend = encode.blur > 0 && encode.format != 2 ? std::max(2, filmed / encode.blur) : 1;
    const int finishedRate = blend > 1 ? encode.blur : filmed;
    const std::string limit = std::to_string(kMontageMatteThreshold);
    // THE SHAPE: where the two plain passes differ. The red, green and blue
    // differences are added up into ONE grey picture (the evening of 28 Nov
    // 2026: it used to be worked three times over, once per colour, for the
    // same answer), anything over the limit is "in", small holes are filled,
    // lone dots are dropped, and the edge is softened a touch. (Measured on
    // made-up footage with a moving background: as clean as the old way's
    // median, at under a third of the work.)
    //
    // Late on 29 Nov 2026: first each plain pass is lined up with the
    // footage (every matchSteps-th picture, from the one that matches; a
    // few copies of the last on the end in case it comes up a picture
    // short), then the tilt and zoom of a camera path is done to all three.
    // And a dot only counts as different when it is outside what the dots
    // around it in the pass without the thing come to, so an edge that is a
    // dot off between the two does not count.
    const std::string steps = std::to_string(std::max(1, encode.matchSteps));
    const auto lined_up = [&](int first) {
        const std::string from = std::to_string(std::max(0, first));
        return "select=gte(n\\," + from + ")*not(mod(n-" + from + "\\," + steps + ")),setpts=N/(" +
               std::to_string(filmed) + "*TB),tpad=stop_mode=clone:stop=4," + encode.transform + "format=gbrp";
    };
    std::string graph =
        "[1:v]" + lined_up(encode.withFirst) + ",split[with1][with2];"
        "[2:v]" + lined_up(encode.withoutFirst) + ",split[without1][without2];"
        "[without1]dilation[high];[without2]erosion[low];"
        "[with1][high]blend=all_mode=subtract[above];[low][with2]blend=all_mode=subtract[below];"
        "[above][below]blend=all_mode=addition,colorchannelmixer=rr=1:rg=1:rb=1,extractplanes=r,"
        "lut=c0=255*gt(val\\," + limit + "),dilation,erosion,erosion,dilation,gblur=sigma=0.6[shape];"
        // THE LAYER: the footage, see-through where the shape is not, laid on
        // plain green.
        "[0:v]" + encode.transform + "format=gbrp,split[plain][cut];[plain]lutrgb=r=0:g=255:b=0[green];"
        "[cut][shape]alphamerge[front];[green][front]overlay=format=gbrp:shortest=1";
    if (blend > 1) {
        graph += "," + montage_blur_filter(blend, finishedRate);
        graph.pop_back();  // the comma it ends with
    }
    std::vector<std::string> arguments = {"-y",  "-loglevel", "error", "-i", encode.footage,
                                          "-i",  encode.with, "-i",    encode.without};
    if (encode.format == 2) {
        // The pictures themselves: one picture a filmed picture, no sound.
        graph += ",format=yuvj444p[v]";
        arguments.insert(arguments.end(), {"-filter_complex", graph, "-map", "[v]", "-start_number", "0", "-q:v",
                                           "1", encode.output});
        return arguments;
    }
    const bool mov = encode.format == 1;
    graph += std::string(",scale=trunc(iw/2)*2:trunc(ih/2)*2:flags=lanczos:out_range=tv:out_color_matrix=bt709,"
                         "setsar=1,format=") + (mov ? "yuv422p10le" : "yuv420p") + "[v]";
    arguments.insert(arguments.end(), {"-filter_complex", graph, "-map", "[v]", "-map", "0:a:0", "-r",
                                       std::to_string(finishedRate)});
    if (mov) {
        arguments.insert(arguments.end(), {"-c:v", "prores_aw", "-profile:v", "3", "-vendor", "apl0", "-pix_fmt",
                                           "yuv422p10le", "-colorspace", "bt709", "-color_primaries", "bt709",
                                           "-color_trc", "bt709", "-color_range", "tv", "-c:a", "pcm_s16le",
                                           encode.output});
    } else {
        const std::string keyEvery = std::to_string(std::max(1, finishedRate / 8));
        arguments.insert(arguments.end(),
                         {"-c:v", "libx264", "-preset", encode.quality == 1 ? "medium" : "veryfast", "-crf",
                          encode.quality == 1 ? "8" : "14", "-g", keyEvery, "-pix_fmt", "yuv420p", "-colorspace",
                          "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv", "-c:a",
                          "aac", "-b:a", "320k", encode.output});
    }
    return arguments;
}

}  // namespace

// The depth layer's pictures made grey: the game already draws black close
// up and white far away (see kMontageDepthFar).
std::string montage_depth_filter()
{
    return "format=gray,";
}

std::vector<std::string> montage_video_arguments(const MontageEncode& encode)
{
    const int filmed = std::max(1, encode.framesPerSecond);
    const std::string fps = std::to_string(filmed);
    // MOTION BLUR: every `blend` filmed pictures become one finished picture.
    const int blend = encode.blur > 0 ? std::max(2, filmed / encode.blur) : 1;
    const int finishedRate = encode.blur > 0 ? encode.blur : filmed;
    // With motion blur, a last group that is not full is left out (see
    // montage_blur_filter), so the sound is cut to the whole groups too.
    const int finishedFrames = blend > 1 ? std::max(1, encode.frames / blend) : encode.frames;
    char lengthText[32];
    std::snprintf(lengthText, sizeof(lengthText), "%.4f", static_cast<double>(finishedFrames) / finishedRate);
    const std::string length = lengthText;
    const bool mov = encode.format == 1;
    const bool matte = !encode.with.empty();
    if (matte) {
        return montage_matte_arguments(encode);
    }
    std::vector<std::string> arguments = {"-y", "-loglevel", "error", "-framerate", fps, "-start_number", "0",
                                          "-i", encode.prefix + "%04d." + (encode.pictureEnding == "tga" ? "tga" : "jpg")};
    if (encode.sound) {
        if (encode.lead > 0.0) {
            arguments.insert(arguments.end(), {"-ss", seconds_text(encode.lead)});
        }
        arguments.insert(arguments.end(), {"-i", encode.prefix + ".wav"});
    } else {
        // A silent sound track: some editors refuse a video with none.
        arguments.insert(arguments.end(), {"-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo"});
    }
    // A camera path's tilt and zoom come first, on the pictures as filmed.
    std::string picture = encode.transform;
    if (encode.depth) {
        picture += montage_depth_filter();
    }
    picture += montage_blur_filter(blend, finishedRate);
    // The picture as filmed: nothing resized (only made even, which the video
    // format needs), in the colour range editors expect.
    picture += "scale=trunc(iw/2)*2:trunc(ih/2)*2:flags=lanczos:in_range=pc:out_range=tv:out_color_matrix=bt709,setsar=1,"
               "format=";
    picture += mov ? "yuv422p10le" : "yuv420p";
    arguments.insert(arguments.end(),
                     {"-map", "0:v:0", "-map", "1:a:0", "-frames:v", std::to_string(finishedFrames), "-vf", picture,
                      // The sound exactly as long as the pictures, at the game's own
                      // loudness: this is raw footage, so nothing is evened out.
                      "-af", "aresample=48000,atrim=duration=" + length + ",apad=whole_dur=" + length, "-r",
                      std::to_string(finishedRate)});
    if (mov) {
        // ProRes 422 HQ, the format editing programs are happiest with: every
        // picture stands alone, so scrubbing and slow motion are instant.
        // (The evening of 28 Nov 2026: ffmpeg's other ProRes encoder. Measured
        // on real filmed pictures it makes the same HQ files 2.4 times faster
        // and closer to the pictures, at about a quarter more space.)
        arguments.insert(arguments.end(), {"-c:v", "prores_aw", "-profile:v", "3", "-vendor", "apl0", "-pix_fmt",
                                           "yuv422p10le", "-colorspace", "bt709", "-color_primaries", "bt709",
                                           "-color_trc", "bt709", "-color_range", "tv", "-c:a", "pcm_s16le", "-t",
                                           length, encode.output});
    } else {
        // A key picture every eighth of a second, so an editor can scrub
        // through the footage without waiting. No "fast start" (the evening
        // of 28 Nov 2026): that writes the whole file a second time so it can
        // play while still downloading, which footage on the same PC never
        // needs.
        const std::string keyEvery = std::to_string(std::max(1, finishedRate / 8));
        arguments.insert(arguments.end(),
                         {"-c:v", "libx264", "-preset", encode.quality == 1 ? "medium" : "veryfast", "-crf",
                          encode.quality == 1 ? "8" : "14", "-g", keyEvery, "-pix_fmt", "yuv420p", "-colorspace",
                          "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv", "-c:a",
                          "aac", "-b:a", "320k", "-t", length, encode.output});
    }
    return arguments;
}

std::string montage_title(const std::string& map, const std::vector<MontageKill>& kills, int framesPerSecond)
{
    // (pretty_map_name calls a map with no name "Clip", which footage is not.)
    std::string title = map.empty() ? std::string("Footage") : pretty_map_name(map);
    if (!kills.empty()) {
        if (kills.front().round > 0) {
            title += " round " + std::to_string(kills.front().round);
        }
        bool sameWeapon = true;
        for (const MontageKill& kill : kills) {
            sameWeapon = sameWeapon && kill.weapon == kills.front().weapon;
        }
        const std::string weapon = sameWeapon ? montage_file_words(kills.front().weapon) : std::string();
        if (kills.size() == 1) {
            const MontageKill& kill = kills.front();
            if (!weapon.empty()) {
                title += " " + weapon;
            }
            title += kill.noscope    ? " noscope"
                     : kill.wallbang ? " wallbang"
                     : kill.smoke    ? " through smoke"
                     : kill.air      ? " in the air"
                     : kill.headshot ? " headshot"
                                     : " kill";
        } else {
            title += " " + std::to_string(kills.size()) + "k";
            if (!weapon.empty()) {
                title += " " + weapon;
            }
        }
    }
    title += " " + std::to_string(framesPerSecond) + "fps";
    return title;
}

// Reads a recording and lists every kill the player made in it. Takes a few
// seconds on a long match. The answer is kept, so montage_start straight
// afterwards does not read the recording again.
MontageRecording montage_read(const GameLaunchSettings& settings, const std::filesystem::path& launcherDir,
                              const MontageRequest& request)
{
    MontageLocated located;
    std::string problem;
    if (!montage_locate(settings, launcherDir, request, located, problem)) {
        MontageRecording none;
        none.error = problem;
        return none;
    }
    return located.found;
}

MontageStatus montage_status()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    MontageStatus out = g_montageStatus;
    out.solo = g_montageQueueSolo.load() && out.queueOf > 0;
    return out;
}

bool montage_start(GameProcess& game, ClientState& state, const GameLaunchSettings& settings,
                   const std::filesystem::path& launcherDir, const MontageRequest& request)
{
    if (g_busy.exchange(true)) {
        // One thing is filmed at a time. A montage run already going keeps
        // its own status; a clip being made is said here.
        if (!g_montageRunning.load()) {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_montageStatus = MontageStatus();
            g_montageStatus.state = "failed";
            g_montageStatus.message = "A highlight clip is being made right now. Film your footage when it has finished.";
        }
        return false;
    }
    // (Left alone in a film list: the list's own thread has just cleared it
    // before this recording, and closing the launcher must still stop it.)
    if (!g_montageQueueRunning.load()) {
        g_stopFilming = false;
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        // Which recording of a film list this is, kept across the reset.
        const int queueAt = g_montageStatus.queueAt;
        const int queueOf = g_montageStatus.queueOf;
        g_montageStatus = MontageStatus();
        g_montageStatus.state = "working";
        g_montageStatus.message = "Reading the recording...";
        if (g_montageQueueRunning.load()) {
            g_montageStatus.queueAt = queueAt;
            g_montageStatus.queueOf = queueOf;
        }
    }
    g_montageRunning = true;
    const auto fail = [](const std::string& why) {
        montage_status_set("failed", why, 0);
        g_montageRunning = false;
        g_busy = false;
        return false;
    };
    try {
        if (game.running()) {
            return fail("Close the game first: footage is filmed by a second copy of the game running out of sight.");
        }
#ifdef _WIN32
        if (!steam_open_and_signed_in()) {
            log_warn("core", "montage: Steam is not open (or nobody is signed in to it), so the filming game could "
                             "not start");
            return fail("Open Steam and sign in first: the footage is filmed by the game, and the game will not "
                        "start without Steam. Then press Film again.");
        }
#endif
        MontageLocated located;
        std::string problem;
        if (!montage_locate(settings, launcherDir, request, located, problem)) {
            return fail(problem);
        }
        // A PREVIEW (29 Nov 2026): the same kills, view and field of view,
        // filmed quickly and small, with nothing extra.
        const MontageOptions options = [&request] {
            MontageOptions asked = request.options;
            if (request.preview) {
                asked.framesPerSecond = 30;
                asked.height = 720;
                asked.format = 0;
                asked.quality = 0;
                asked.blur = 0;
                // 29 Nov 2026 (afternoon): the layers stay in, so a preview
                // shows whether the green screen, gun, depth and empty scene
                // come out right too. At 30 a second and 720 high each extra
                // pass is quick, and with the game kept open it starts in
                // seconds.
                asked.cameraFiles = false;
            }
            // THE FRAG MOVIE (12 Dec 2026): filmed the way the edit needs,
            // and only as part of a movie's film list. A preview, or a run
            // that is not part of one, films as one video per kill.
            if (asked.output == 3) {
                if (request.preview || !movie_session_active()) {
                    asked.output = 0;
                } else {
                    asked = movie_film_options(asked);
                }
            }
            return montage_checked(asked);
        }();
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_montageStatus.preview = request.preview;
        }
        const MontageRecording& found = located.found;
        // Only kills the reader itself listed are filmed.
        std::vector<long long> ticks;
        for (const long long tick : request.killTicks) {
            for (const MontageKill& kill : found.kills) {
                if (kill.tick == tick) {
                    ticks.push_back(tick);
                    break;
                }
            }
        }
        std::vector<Piece> pieces =
            montage_pieces(ticks, found.tickRate, options.secondsBefore, options.secondsAfter);
        // ONE VIDEO PER ROUND (2 Dec 2026, asked for by a player): stretches whose
        // kills are in the same round become one stretch, filmed straight
        // through from the first kill to the last, like a highlight clip.
        if (options.output == 1) {
            pieces = montage_pieces_by_round(pieces, found.kills, ticks);
        }
        // Nothing of the end-of-match film after a match-winning kill (25 Dec 2026),
        // held up to 1 second past the film moment (montage_hold_after_film.hpp).
        clip_end::end_before_film(
            pieces, montage_hold::montage_end_tick(found.filmTick, found.filmMoveTick, found.tickRate), found.tickRate);
        if (pieces.empty()) {
            return fail("Pick at least one kill to film.");
        }
        // WHOSE EYES OR WHICH CAMERA (later on 28 Nov 2026). A player's own
        // recording only holds what that player saw, so every other view
        // needs the game server's recording of the match.
        const std::string& view = options.view;
        const bool cameraShot = view == "orbit" || view == "flyin" || view == "topdown" || view == "side" ||
                                view == "reverse" || view == "custom";
        if (view != "eyes" && !request.serverRecording) {
            return fail("That view needs the game server's own recording of the match. A recording made by your "
                        "game only holds what you saw, so it can only be filmed through your own eyes.");
        }
        if (view == "custom" && request.cameraPath.size() < 2) {
            return fail("Add at least two camera points for your own camera path.");
        }
        const int pictureHeight = options.height;
        const int pictureWidth = pictureHeight * 16 / 9;
#ifdef _WIN32
        if (pictureHeight > kHeight) {
            // The filming window cannot be bigger than the screen it is on.
            const int screenWidth = GetSystemMetrics(SM_CXSCREEN);
            const int screenHeight = GetSystemMetrics(SM_CYSCREEN);
            if (screenWidth < pictureWidth || screenHeight < pictureHeight) {
                return fail("Your screen is " + std::to_string(screenWidth) + " by " + std::to_string(screenHeight) +
                            ", and the game cannot film a bigger picture than the screen it is on. Pick a smaller "
                            "picture size.");
            }
        }
#endif
        if (pieces.size() > 200) {
            return fail("That is too many kills for one go. Pick fewer and film the rest afterwards.");
        }
        long long filmedTicks = 0;
        long long longestTicks = 0;
        for (const Piece& piece : pieces) {
            filmedTicks += piece.toTick - piece.fromTick;
            longestTicks = std::max(longestTicks, piece.toTick - piece.fromTick);
        }
        const double footageSeconds = static_cast<double>(filmedTicks) / found.tickRate;
        if (footageSeconds > kMontageLongestSeconds) {
            return fail("That is " + std::to_string(static_cast<int>(footageSeconds + 0.5)) +
                        " seconds of footage, and one go films up to " + std::to_string(kMontageLongestSeconds) +
                        ". Pick fewer kills, or film less before and after each one, and film the rest afterwards.");
        }
        const std::filesystem::path& gameRoot = located.gameRoot;
        std::error_code ec;

        Job job;
        job.launcherDir = launcherDir;
        job.gameRoot = gameRoot;
        job.montage = true;
        job.options = options;
        job.framesPerSecond = options.framesPerSecond;
        for (std::size_t i = 0; i < pieces.size(); ++i) {
            job.prefixes.push_back(montage_prefix(i));
            std::vector<MontageKill> inPiece;
            for (const MontageKill& kill : found.kills) {
                if (kill.tick >= pieces[i].fromTick && kill.tick <= pieces[i].toTick &&
                    std::find(ticks.begin(), ticks.end(), kill.tick) != ticks.end()) {
                    inPiece.push_back(kill);
                }
            }
            job.pieceKills.push_back(inPiece);
        }
        job.sounds = found.sounds;
        job.expectedFrames = std::max(options.framesPerSecond,
                                      static_cast<int>(footageSeconds * options.framesPerSecond));
        // The same fifteen minutes as a clip to open and reach the footage,
        // plus time to film it on even a slow PC, up to twelve hours. (The
        // evening of 28 Nov 2026: this used to allow fifteen pictures a
        // second, but a clip filmed on the owner's own PC came out at 16.6 a
        // second at 1920 by 1080 with JPEG pictures, so a slower PC, or a
        // bigger picture, would have been stopped part way through. It now
        // allows four a second at 1920 by 1080, fewer for bigger pictures,
        // and half a minute for each jump between stretches. A game that has
        // stopped filming is still noticed and closed long before this.)
        {
            const double bigger = static_cast<double>(options.height) * options.height / (1080.0 * 1080.0);
            const double slowest = 4.0 / std::max(1.0, bigger);
            const double allowed = kFilmingSeconds + job.expectedFrames / slowest + 30.0 * static_cast<double>(pieces.size());
            job.filmingSeconds = static_cast<int>(std::min(12.0 * 3600.0, allowed));
        }
        job.pieces = pieces;
        job.tickRate = found.tickRate;
        job.player = found.player;
        job.steamId = request.steamId;
        job.mapName = found.map;
        job.recordingStem = located.recording.stem().string();
        job.clipName = kMontageRunFolder;
        job.outFolder = request.preview ? gameRoot / "csgo" / kMontageFolderName / kMontagePreviewFolder
                                        : gameRoot / "csgo" / kMontageFolderName;
        if (options.output == 3) {
            // A frag movie's clips go in its own working folder, not among
            // the footage: only the finished movie is put there.
            job.outFolder = movie_parts_for_run(gameRoot, found.player);
        }
        if (request.preview) {
            // Only the latest preview is kept.
            std::filesystem::remove_all(job.outFolder, ec);
            std::filesystem::create_directories(job.outFolder, ec);
        }
        // The pictures always go to the one work folder the script names
        // (cs_montage\_work\run), a preview's too: only where the finished
        // videos go differs.
        job.clipFolder = gameRoot / "csgo" / kMontageFolderName / kMontageWorkFolder / kMontageRunFolder;
        job.work = std::make_shared<MontageWork>();

        // The view of each stretch.
        std::vector<MontageStretch> stretches;
        const unsigned long long me = found.steamId != 0 ? found.steamId : request.steamId;
        const auto account = [](unsigned long long steamId) {
            // The short number the game's "spectate this player" command takes.
            return std::to_string(static_cast<unsigned long>(steamId & 0xFFFFFFFFULL));
        };
        std::vector<std::vector<MontageCameraPoint>> paths;
        bool wallsFound = true;
        if (cameraShot && view != "custom") {
            montage_status_set("working", "Working out the camera shots...", 0);
            std::string why;
            paths = montage_plan_cameras(launcherDir, gameRoot, found.map, options, pieces, job.pieceKills, wallsFound, why);
            if (paths.empty()) {
                return fail(why);
            }
            if (!wallsFound) {
                log_warn("core", "montage: the map's walls were not found (csgo\\maps\\" + found.map +
                                     ".bsp), so the camera shots are the plain shapes and may pass through a wall");
            }
        }
        // The player's own path: 97 points, so a path with its own timings
        // keeps them to within a hundredth of the stretch.
        const std::vector<MontageCameraPoint> ownPath =
            view == "custom" ? montage_path_through(request.cameraPath, 97) : std::vector<MontageCameraPoint>();
        if (view == "custom" && options.format == 2 &&
            !montage_transform_filter(ownPath, 0.0, 1.0 / 96.0, pictureWidth, pictureHeight).empty()) {
            return fail("A camera path's tilt and zoom are done as the video is made, so they cannot be kept with "
                        "\"the pictures themselves\". Save as MP4 or ProRes, or take the tilt and zoom off the "
                        "camera points.");
        }
        for (std::size_t i = 0; i < pieces.size(); ++i) {
            MontageStretch stretch;
            stretch.piece = pieces[i];
            if (view == "custom") {
                stretch.path = ownPath;
            } else if (cameraShot) {
                stretch.path = paths[i];
            } else if (request.serverRecording && me != 0) {
                unsigned long long watch = me;
                if (view == "victim" && !job.pieceKills[i].empty() && job.pieceKills[i].front().victimId != 0) {
                    watch = job.pieceKills[i].front().victimId;
                }
                // LOCKED ON (17 Dec 2026): spec_lock_to_accountid keeps the
                // game itself on this player, frame by frame, for as long as
                // it is set; spec_player_by_accountid alone only moves the
                // camera once, and the green screen pass of one Cache kill
                // still drifted off to a team mate for most of a second
                // between two of its every-8-tick nudges. The caster camera
                // (spec_autodirector_cameraman) is never followed either.
                stretch.view = "spec_autodirector 0; spec_autodirector_cameraman 0; spec_lock_to_accountid " +
                               account(watch) + "; spec_player_by_accountid " + account(watch) + "; spec_mode " +
                               (view == "third" ? "5" : "4");
            }
            stretches.push_back(stretch);
        }
        for (const MontageStretch& stretch : stretches) {
            job.cameraPaths.push_back(stretch.path);
        }
        job.filmTicks = montage_film_ticks(stretches);
        {
            // The pictures the game will really film: a stretch that would
            // start too soon after the one before starts a few ticks late.
            // Counted exactly, the end of each pass is seen two seconds after
            // the last picture instead of eight (the evening of 28 Nov 2026).
            double exact = 0.0;
            for (const auto& span : job.filmTicks) {
                exact += static_cast<double>(span.second - span.first) / found.tickRate * options.framesPerSecond;
            }
            job.expectedFrames = std::max(1, static_cast<int>(exact));
        }
        job.pictureWidth = pictureWidth;
        job.pictureHeight = pictureHeight;

        // The green screen layer, and the gun layer (only where there is a
        // gun in the picture: through somebody's eyes). Both are filmed
        // straight from the game with our own green screen layer (12 Dec
        // 2026), so there is no limit on their length any more.
        const bool green = options.layerGreen;
        const bool gun = options.layerGun && (view == "eyes" || view == "victim");
        // The job follows the view too: a film list keeps one set of switches
        // for recordings filmed from different views (29 Nov 2026).
        job.options.layerGun = gun;
        // The players-through-walls layer (17 Dec 2026).
        const bool xray = options.layerXray;
        // More than one pass: every pass must land on the same moments.
        const bool steady = options.layerDepth || options.layerNoPlayers || green || gun || xray;

        // SPACE, and which kind of picture the game saves (the evening of 28
        // Nov 2026). What the run needs at its fullest: the two longest
        // stretches' pictures (one being made into a video while the next is
        // filmed), every working copy for the green screen and gun layers
        // (kept until the last pass is in), and the finished footage itself.
        // Measured at 1920 by 1080; it grows with the picture.
        const int middlesPlanned = 0; // no working copies: the green screen and gun layers are filmed directly
        const int finishedPlanned = 1 + (options.layerDepth ? 1 : 0) + (options.layerNoPlayers ? 1 : 0) +
                                    (green ? 1 : 0) + (gun ? 1 : 0) + (xray ? 1 : 0);
        const double bigger = static_cast<double>(pictureWidth) * pictureHeight / (1920.0 * 1080.0);
        // Per filmed picture: the pictures themselves 1.3 MB, ProRes 1.2 MB,
        // MP4 0.3 MB; with motion blur one finished picture stands for several.
        const double finishedEach = options.format == 2 ? kMontagePictureBytes
                                    : options.format == 1 ? 1.2 * 1024.0 * 1024.0
                                                          : 0.3 * 1024.0 * 1024.0;
        const double blended = options.blur > 0 && options.format != 2
                                   ? static_cast<double>(options.framesPerSecond) / options.blur
                                   : 1.0;
        const double longestFrames = static_cast<double>(longestTicks) / found.tickRate * options.framesPerSecond;
        // `filmedEach` is one filmed picture at 1920 by 1080 (bigger is done here).
        // The plain passes (all but the footage's own working copy) film
        // several pictures to each of the footage's (see "LINING THE PASSES
        // UP"), so their pictures and working copies take that much more.
        const double plainSteps = middlesPlanned > 0 ? montage_match_steps(options.framesPerSecond) : 1.0;
        const double middleCopies = middlesPlanned > 0 ? 1.0 + (middlesPlanned - 1) * plainSteps : 0.0;
        const auto space_for = [&](double filmedEach) {
            return (std::min(static_cast<double>(job.expectedFrames) * plainSteps, 2.0 * longestFrames * plainSteps) *
                        filmedEach +
                    static_cast<double>(job.expectedFrames) * middleCopies * kMontageMiddleBytes) *
                       bigger +
                   static_cast<double>(job.expectedFrames) * finishedPlanned * finishedEach / blended * bigger;
        };
        {
            std::error_code made;
            std::filesystem::create_directories(job.outFolder, made);
            std::string why = "the pictures themselves are kept as JPEG";
            job.pictureEnding = options.format == 2
                                    ? std::string("jpg")
                                    : film_picture_ending(job.outFolder, space_for(tga_picture_bytes(1920, 1080)), why);
            log_info("core", "montage: the game will save " +
                                 std::string(job.pictureEnding == "tga" ? "TGA" : "JPEG") + " pictures (" + why + ")");
        }

        // The footage itself, then each extra layer: a script and a settings
        // file for each, and what its files' names end in.
        const auto script_for = [&](int layer) {
            MontageScript script;
            script.stretches = stretches;
            script.scopes = found.scopes;
            script.fovs = found.fovs;
            script.tickRate = found.tickRate;
            script.movieFolder = std::string(kMontageFolderName) + "/" + kMontageWorkFolder + "/" + kMontageRunFolder;
            script.options = options;
            script.layer = layer;
            // The wide field of view only follows a scope through the
            // player's own eyes. Through the victim's eyes the game's own
            // field of view is left alone, so their scope still zooms.
            script.followZoom = view == "eyes";
            if (view == "victim") {
                script.options.fieldOfView = 0;
            }
            script.playerName = found.player;
            script.steady = steady;
            script.quick = request.preview;
            script.pictureEnding = job.pictureEnding;
            return montage_script_text(script);
        };
        const auto cfg_for = [&](int layer) {
            MontageOptions layered = options;
            if (layer == 1 || layer >= 3) { // depth, the plain passes, green screen and gun
                layered.hud = 0;  // the depth layer and the plain passes have nothing drawn over them
            }
            return montage_cfg_text(layered) + "setinfo cs_montage_who " + montage_name_hex(found.player) + "\n";
        };
        const auto add_pass = [&](int layer, const char* suffix) {
            job.passVdm.push_back(script_for(layer));
            job.passCfg.push_back(cfg_for(layer));
            job.passSuffix.push_back(suffix);
            // Only the old plain passes (3 to 5) are worked on afterwards; every
            // other pass is a finished video as it is.
            job.passKind.push_back(layer >= 3 && layer <= 5 ? layer : 0);
        };
        add_pass(0, "");
        job.finished = 1;
        if (options.layerDepth) {
            add_pass(1, " depth");
            ++job.finished;
        }
        if (options.layerNoPlayers) {
            add_pass(2, " no players");
            ++job.finished;
        }
        // Our own green screen and gun layers (12 Dec 2026), filmed straight
        // from the game. (Before, two or three plain passes were filmed and the
        // layers worked out from the difference between them, which let parts
        // of the map through and painted stickers green.)
        if (green) {
            add_pass(6, " green screen");
            ++job.finished;
        }
        if (gun) {
            add_pass(7, " gun");
            ++job.finished;
        }
        if (xray) {
            add_pass(8, " xray");
            ++job.finished;
        }
        job.titleExtra = view == "victim"    ? " victim view"
                         : view == "third"   ? " third person"
                         : view == "orbit"   ? " orbit"
                         : view == "flyin"   ? " fly-in"
                         : view == "topdown" ? " top down"
                         : view == "side"    ? " side on"
                         : view == "reverse" ? " reverse"
                         : view == "custom"  ? " camera"
                                             : "";
        if (options.blur > 0) {
            job.titleExtra += " blur";
        }

        // Free space: each stretch's pictures are deleted once its video is
        // made, so what is needed is the two longest stretches' worth (one
        // being made into a video while the next is filmed) and some to spare.
        {
            std::filesystem::create_directories(job.outFolder, ec);
            const std::filesystem::space_info disk = std::filesystem::space(job.outFolder, ec);
            // (Worked out above, where the kind of picture was picked; the
            // finished footage, the picture's size and the working copies
            // were all left out of this sum before the evening of 28 Nov 2026.)
            const double needed =
                space_for(job.pictureEnding == "tga" ? tga_picture_bytes(1920, 1080) : kMontagePictureBytes) +
                1024.0 * 1024.0 * 1024.0;
            if (!ec && disk.available != static_cast<std::uintmax_t>(-1) &&
                static_cast<double>(disk.available) < needed) {
                const int gigabytes = static_cast<int>(needed / (1024.0 * 1024.0 * 1024.0) + 1.0);
                return fail("There is not enough free space on the game's drive to film this: about " +
                            std::to_string(gigabytes) + " GB is needed while it films. Free some space, or film at "
                            "fewer pictures a second.");
            }
        }
        std::filesystem::remove_all(job.clipFolder, ec);
        std::filesystem::create_directories(job.clipFolder, ec);
        if (ec) {
            return fail("The footage folder could not be made in the game folder.");
        }
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_montageStatus.pieces = static_cast<int>(pieces.size()) * job.finished;
            g_montageStatus.folder = job.outFolder.u8string();
        }

        FilmPlan plan;
        plan.cfgText = job.passCfg.front();
        plan.vdmText = job.passVdm.front();
        plan.width = pictureWidth;
        plan.height = pictureHeight;
        plan.watermark = options.watermark;
        plan.movieFilming = true; // our own green screen and depth layers (GC, 12 Dec 2026)
        plan.logLine = "montage: filming " + std::to_string(ticks.size()) + " kills of " +
                       located.recording.filename().u8string() + " in " + std::to_string(pieces.size()) +
                       (pieces.size() == 1 ? " stretch" : " stretches") + " at " +
                       std::to_string(options.framesPerSecond) + " pictures a second, field of view " +
                       (options.fieldOfView > 0 ? std::to_string(options.fieldOfView) : std::string("the game's own")) +
                       ", view \"" + view + "\", " + std::to_string(pictureWidth) + " by " + std::to_string(pictureHeight) +
                       (job.passVdm.size() > 1 ? ", with " + std::to_string(job.passVdm.size() - 1) + " extra layer(s)"
                                               : std::string());
        return launch_filming(game, state, settings, std::move(job), gameRoot, located.recording, request.steamId, plan);
    } catch (...) {
        // Nothing must leave "busy" set: no clip or footage could be made
        // again until the launcher was restarted.
        try {
            montage_status_set("failed", "The footage could not be got ready. Nothing was saved.", 0);
        } catch (...) {
        }
        g_montageRunning = false;
        g_busy = false;
        throw;
    }
}

std::filesystem::path montage_folder(const GameLaunchSettings& settings)
{
    if (settings.executablePath.empty()) {
        return {};
    }
    return std::filesystem::u8path(settings.executablePath).parent_path() / "csgo" / kMontageFolderName;
}

// Every piece of footage on this PC, newest first.
std::vector<MontageFile> montage_list(const GameLaunchSettings& settings)
{
    std::vector<MontageFile> files;
    const std::filesystem::path folder = montage_folder(settings);
    if (folder.empty()) {
        return files;
    }
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fileError;
        MontageFile file;
        file.file = it->path().filename().u8string();
        if (it->is_directory(fileError)) {
            // A folder of pictures (the work folder, and anything else that
            // starts with an underscore, is not footage).
            if (file.file.empty() || file.file[0] == '_') {
                continue;
            }
            file.pictures = true;
            file.title = file.file;
            for (std::filesystem::directory_iterator inside(it->path(), fileError), none;
                 !fileError && inside != none; inside.increment(fileError)) {
                std::error_code sizeError;
                if (inside->is_regular_file(sizeError)) {
                    file.bytes += static_cast<long long>(inside->file_size(sizeError));
                }
            }
        } else {
            const std::string ending = lower_extension(it->path());
            if (!it->is_regular_file(fileError) || (ending != ".mp4" && ending != ".mov")) {
                continue;
            }
            file.title = it->path().stem().u8string();
            file.bytes = static_cast<long long>(it->file_size(fileError));
        }
        const auto written = std::filesystem::last_write_time(it->path(), fileError);
        if (!fileError) {
            const auto ago = std::chrono::duration_cast<std::chrono::seconds>(
                std::filesystem::file_time_type::clock::now() - written);
            file.madeAt = static_cast<long long>(std::time(nullptr)) - static_cast<long long>(ago.count());
        }
        files.push_back(file);
    }
    std::sort(files.begin(), files.end(), [](const MontageFile& a, const MontageFile& b) {
        return a.madeAt != b.madeAt ? a.madeAt > b.madeAt : a.file < b.file;
    });
    return files;
}

// The full path of footage named by the Montage page, or empty unless it is the
// plain name of a .mp4 or .mov, or of a folder of pictures, that is really
// inside cs_montage.
std::filesystem::path montage_path(const GameLaunchSettings& settings, const std::string& file)
{
    const std::filesystem::path folder = montage_folder(settings);
    if (folder.empty() || file.empty() || file.size() > 200 || file[0] == '_' || file[0] == '.' ||
        file.find_first_of("/\\:*?\"<>|") != std::string::npos || file.find("..") != std::string::npos) {
        return {};
    }
    const std::filesystem::path footage = folder / std::filesystem::u8path(file);
    std::error_code ec;
    if (std::filesystem::is_directory(footage, ec)) {
        return footage;  // a folder of pictures
    }
    const std::string ending = lower_extension(footage);
    if ((ending != ".mp4" && ending != ".mov") || !std::filesystem::is_regular_file(footage, ec)) {
        return {};
    }
    return footage;
}

// Deletes one piece of footage.
bool montage_remove(const GameLaunchSettings& settings, const std::string& file)
{
    const std::filesystem::path footage = montage_path(settings, file);
    if (footage.empty()) {
        return false;
    }
    std::error_code ec;
    // The camera scripts saved beside it go with it.
    const std::string name = footage.stem().u8string();
    const auto drop_camera = [&footage, &name] {
        std::error_code gone;
        std::filesystem::remove(footage.parent_path() / std::filesystem::u8path(name + kMontageAfterEffectsEnding), gone);
        std::filesystem::remove(footage.parent_path() / std::filesystem::u8path(name + kMontageBlenderEnding), gone);
    };
    if (std::filesystem::is_directory(footage, ec)) {
        // A folder of pictures: only ever one directly inside cs_montage,
        // named plainly (montage_path has checked both).
        const bool removed = std::filesystem::remove_all(footage, ec) > 0 && !ec;
        if (removed) {
            drop_camera();
        }
        return removed;
    }
    const bool removed = std::filesystem::remove(footage, ec) && !ec;
    if (removed) {
        drop_camera();
    }
    return removed;
}

// Brings up Windows' "How do you want to open this file?" window for one video
// in the footage folder, so the player picks the program (their editor) to send
// it to.
bool montage_open_with(const GameLaunchSettings& settings, const std::string& file)
{
    const std::filesystem::path video = montage_path(settings, file);
    std::error_code ec;
    // A video only: a folder of pictures has no one program to open it.
    if (video.empty() || std::filesystem::is_directory(video, ec)) {
        return false;
    }
#ifdef _WIN32
    // Windows' own "How do you want to open this file?" window, the same one
    // as right click, Open with, Choose another app. It is asked for through
    // rundll32 so the window belongs to a program of its own and never waits
    // on the launcher. The file's place goes on the end as it is, with no
    // quotes round it: this entry point takes the rest of the line as the
    // name, spaces and all, and does not understand quotes.
    const std::wstring arguments = L"shell32.dll,OpenAs_RunDLL " + video.wstring();
    const HINSTANCE opened = ShellExecuteW(nullptr, L"open", L"rundll32.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(opened) > 32;
#else
    return false;
#endif
}

// The latest preview's videos (in cs_montage\_preview), in the order filmed.
std::vector<MontageFile> montage_previews(const GameLaunchSettings& settings)
{
    std::vector<MontageFile> files;
    const std::filesystem::path base = montage_folder(settings);
    if (base.empty()) {
        return files;
    }
    std::error_code ec;
    for (std::filesystem::directory_iterator it(base / kMontagePreviewFolder, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code fileError;
        if (!it->is_regular_file(fileError) || lower_extension(it->path()) != ".mp4") {
            continue;
        }
        MontageFile file;
        file.file = it->path().filename().u8string();
        file.title = it->path().stem().u8string();
        file.bytes = static_cast<long long>(it->file_size(fileError));
        const auto written = std::filesystem::last_write_time(it->path(), fileError);
        if (!fileError) {
            const auto ago = std::chrono::duration_cast<std::chrono::seconds>(
                std::filesystem::file_time_type::clock::now() - written);
            file.madeAt = static_cast<long long>(std::time(nullptr)) - static_cast<long long>(ago.count());
        }
        files.push_back(file);
    }
    // In the order they were filmed (the round, then the time into it, is in
    // each name; the time each was made settles the rest).
    std::sort(files.begin(), files.end(), [](const MontageFile& a, const MontageFile& b) {
        return a.madeAt != b.madeAt ? a.madeAt < b.madeAt : a.file < b.file;
    });
    return files;
}

// Opens one of them in the PC's own video player.
bool montage_watch_preview(const GameLaunchSettings& settings, const std::string& file)
{
    const std::filesystem::path base = montage_folder(settings);
    if (base.empty() || file.empty() || file.size() > 200 || file[0] == '.' ||
        file.find_first_of("/\\:*?\"<>|") != std::string::npos || file.find("..") != std::string::npos) {
        return false;
    }
    const std::filesystem::path video = base / kMontagePreviewFolder / std::filesystem::u8path(file);
    std::error_code ec;
    if (lower_extension(video) != ".mp4" || !std::filesystem::is_regular_file(video, ec)) {
        return false;
    }
#ifdef _WIN32
    // The PC's own video player, whatever is set to open MP4s.
    const HINSTANCE opened = ShellExecuteW(nullptr, L"open", video.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(opened) > 32;
#else
    return true;
#endif
}

// ---------------------------------------------------------------------------
// THE FILM LIST (29 Nov 2026)
// ---------------------------------------------------------------------------

namespace {

std::mutex g_queueMutex;

void montage_queue_status(const std::string& state, const std::string& message, int at, int of)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_montageStatus.state = state;
    g_montageStatus.message = message;
    g_montageStatus.queueAt = at;
    g_montageStatus.queueOf = of;
}

}  // namespace

bool montage_queue_running()
{
    return g_montageQueueRunning.load();
}

// Starts the next montage in the queue.
bool montage_queue_start(GameProcess& game, ClientState& state, const GameLaunchSettings& settings,
                         const std::filesystem::path& launcherDir, std::vector<MontageRequest> requests,
                         std::vector<std::string> labels, bool solo)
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
    if (requests.empty()) {
        return refuse("The film list is empty.");
    }
    if (requests.size() > 50) {
        return refuse("The film list can hold up to 50 recordings at a time.");
    }
    if (g_busy.load() || g_montageQueueRunning.load()) {
        return refuse(g_montageRunning.load() || g_montageQueueRunning.load()
                          ? "Footage is already being filmed. Wait for it to finish first."
                          : "A highlight clip is being made right now. Film your footage when it has finished.");
    }
    if (game.running()) {
        return refuse("Close the game first: footage is filmed by a second copy of the game running out of sight.");
    }
    labels.resize(requests.size());
    // THE FRAG MOVIE (12 Dec 2026): a list with "make and edit video" set is
    // a movie from start to finish, every recording of it.
    bool movie = false;
    for (const MontageRequest& request : requests) {
        movie = movie || (request.options.output == 3 && !request.preview);
    }
    if (movie) {
        for (MontageRequest& request : requests) {
            request.options.output = 3;
            request.preview = false;
        }
    }
    std::lock_guard<std::mutex> lock(g_queueMutex);
    if (g_montageQueueRunning.exchange(true)) {
        return refuse("Footage is already being filmed. Wait for it to finish first.");
    }
    g_stopFilming = false;
    g_montageQueueSolo = solo;
    {
        std::lock_guard<std::mutex> statusLock(g_mutex);
        g_montageStatus = MontageStatus();
        g_montageStatus.state = "working";
        g_montageStatus.message = "Starting the film list...";
        g_montageStatus.queueAt = 1;
        g_montageStatus.queueOf = static_cast<int>(requests.size());
    }
    log_info("core", "montage: a film list of " + std::to_string(requests.size()) + " recordings starts");
    // The game and the client state live as long as the launcher. Like the
    // filming threads, the list's own runs on its own and ends by itself;
    // closing the launcher stops it at the next step (stop_filming).
    std::thread([&game, &state, settings, launcherDir, movie, requests = std::move(requests),
                 labels = std::move(labels)]() mutable {
        try {
        if (movie) {
            // Left running for hours: the PC is kept awake until it is done.
            movie_keep_awake(true);
            movie_session_begin(montage_checked(requests.front().options));
            montage_queue_status("working", "Reading the recordings for your frag movie...", 1,
                                 static_cast<int>(requests.size()));
            // A recording with more kills than one run of filming can hold
            // is filmed as several runs.
            movie_split_requests(settings, launcherDir, requests, labels);
            montage_queue_status("working", "Starting to film your frag movie...", 1,
                                 static_cast<int>(requests.size()));
        }
        const int of = static_cast<int>(requests.size());
        int filmed = 0;
        int videos = 0;
        std::vector<std::string> notFilmed;
        for (int i = 0; i < of && !g_stopFilming.load(); ++i) {
            // The last one's game is still closing, or a highlight clip
            // slipped in: wait for it, up to an hour.
            for (int waited = 0; waited < 7200 && (g_busy.load() || game.running()) && !g_stopFilming.load();
                 ++waited) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            if (g_stopFilming.load()) {
                break;
            }
            const std::string label = labels[static_cast<std::size_t>(i)].empty()
                                          ? "recording " + std::to_string(i + 1)
                                          : labels[static_cast<std::size_t>(i)];
            log_info("core", "montage: film list " + std::to_string(i + 1) + " of " + std::to_string(of) + ": " + label);
            bool started = false;
            try {
                started = montage_start(game, state, settings, launcherDir, requests[static_cast<std::size_t>(i)]);
            } catch (const std::exception& exception) {
                log_warn("core", std::string("montage: a film list recording could not start: ") + exception.what());
            } catch (...) {
            }
            {
                std::lock_guard<std::mutex> statusLock(g_mutex);
                g_montageStatus.queueAt = i + 1;
                g_montageStatus.queueOf = of;
            }
            if (!started) {
                notFilmed.push_back(label + " (" + montage_status().message + ")");
                continue;
            }
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                if (!g_montageRunning.load()) {
                    break;
                }
            }
            const MontageStatus ended = montage_status();
            if (ended.made > 0) {
                ++filmed;
                videos += ended.made;
                if (ended.state != "done" || ended.message.find(" of ") != std::string::npos) {
                    notFilmed.push_back(label + " (only partly: " + ended.message + ")");
                }
            } else {
                notFilmed.push_back(label + " (" + ended.message + ")");
            }
        }
        std::string message = "Film list finished: " + std::to_string(filmed) + " of " + std::to_string(of) +
                              (of == 1 ? " recording" : " recordings") + " filmed, " + std::to_string(videos) +
                              (videos == 1 ? " video." : " videos.");
        if (g_stopFilming.load()) {
            message = "The film list was stopped because the launcher was closed. " + std::to_string(videos) +
                      (videos == 1 ? " video was" : " videos were") + " made before that.";
        }
        for (std::size_t n = 0; n < notFilmed.size() && n < 10; ++n) {
            message += (n == 0 ? " Not filmed: " : "; ") + notFilmed[n];
        }
        if (notFilmed.size() > 10) {
            message += "; and " + std::to_string(notFilmed.size() - 10) + " more (the launcher's log has them all)";
        }
        log_info("core", "montage: " + message);
        bool finished = videos > 0;
        if (movie) {
            // THE EDIT: everything filmed is cut into the one video.
            MovieResult made;
            if (g_stopFilming.load()) {
                movie_session_drop();
                made.message = "The frag movie was stopped because the launcher was closed. What was filmed is "
                               "kept: press Edit again to make a movie from it.";
            } else {
                {
                    std::lock_guard<std::mutex> statusLock(g_mutex);
                    g_montageStatus.state = "encoding";
                    g_montageStatus.message = "Editing your frag movie...";
                    g_montageStatus.percent = 0;
                }
                made = movie_session_finish(launcherDir);
            }
            finished = made.ok;
            std::string said = made.message;
            for (std::size_t n = 0; n < notFilmed.size() && n < 10; ++n) {
                said += (n == 0 ? " Not filmed: " : "; ") + notFilmed[n];
            }
            message = said;
            log_info("core", "movie: " + message);
            movie_keep_awake(false);
        }
        {
            std::lock_guard<std::mutex> statusLock(g_mutex);
            g_montageStatus.state = finished ? "done" : "failed";
            g_montageStatus.message = message;
            g_montageStatus.percent = finished ? 100 : 0;
            g_montageStatus.made = movie ? (finished ? 1 : 0) : videos;
            g_montageStatus.queueAt = of;
            g_montageStatus.queueOf = of;
            g_montageStatus.preview = false;
        }
        } catch (...) {
            // A throw out of this thread would close the launcher.
            try {
                montage_queue_status("failed", "The film list stopped on an unexpected error. The launcher's log says "
                                               "what was filmed before it.", 0, 0);
            } catch (...) {
            }
            try {
                movie_session_drop();
            } catch (...) {
            }
        }
        if (movie) {
            movie_keep_awake(false);
        }
        g_montageQueueRunning = false;
    }).detach();
    return true;
}

// Opens Windows' file window on the footage folder, with `file` picked out when
// one is named (the plain name of footage inside cs_montage).
bool montage_show(const GameLaunchSettings& settings, const std::string& file)
{
    const std::filesystem::path folder = montage_folder(settings);
    if (folder.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
#ifdef _WIN32
    // With a file: Windows' file window with that footage picked out.
    // Without: the footage folder itself.
    const std::filesystem::path video = file.empty() ? std::filesystem::path() : montage_path(settings, file);
    if (!file.empty() && video.empty()) {
        return false;
    }
    // A folder of pictures is opened; a video is picked out in its folder.
    const bool picked = !video.empty() && !std::filesystem::is_directory(video, ec);
    const std::wstring arguments = video.empty()
                                       ? L"\"" + folder.wstring() + L"\""
                                       : picked ? L"/select,\"" + video.wstring() + L"\"" : L"\"" + video.wstring() + L"\"";
    const HINSTANCE opened = ShellExecuteW(nullptr, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(opened) > 32;
#else
    (void)file;
    return false;
#endif
}

// ---------------------------------------------------------------------------
// CAMERA POINTS FROM THE GAME (29 Nov 2026). See the header.
// ---------------------------------------------------------------------------

const char* const kCameraCfgName = "csgo_project_camera";
// The player's own settings file as it was, kept beside the filming settings
// until it has been put back, and where it goes back to.
const char* const kCameraBackupName = "camera_points_settings_backup.cfg";
const char* const kCameraBackupWhereName = "camera_points_settings_backup_where.txt";
// The two keys. Neither is bound in the game's own default settings.
const char* const kCameraSaveKey = "k";
const char* const kCameraUndoKey = "j";

std::mutex g_cameraMutex;
MontageCameraSession g_cameraSession;
std::atomic<bool> g_cameraOpen{false};

void montage_camera_set(const std::string& state, const std::string& message,
                        const std::vector<MontageCameraPoint>& points = {})
{
    std::lock_guard<std::mutex> lock(g_cameraMutex);
    g_cameraSession.state = state;
    g_cameraSession.message = message;
    g_cameraSession.points = points;
}

MontageCameraSession montage_camera_status()
{
    std::lock_guard<std::mutex> lock(g_cameraMutex);
    return g_cameraSession;
}

// The spots saved in a stretch of the game's console log: each is the first line
// with five numbers on it after a line saying CS_CAMERA_POINT, and
// CS_CAMERA_UNDO takes the last one back. `missed` counts presses that gave no
// spot (the game refused the command).
std::vector<MontageCameraPoint> montage_camera_points_from_console(const std::string& text, int& missed)
{
    std::vector<MontageCameraPoint> points;
    missed = 0;
    std::istringstream lines(text);
    std::string line;
    // Lines left to look through for the spot after a press; 0 when no press
    // is waiting for one.
    int waiting = 0;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.find("CS_CAMERA_POINT") != std::string::npos) {
            if (waiting > 0) {
                ++missed;  // the last press found no spot before this one
            }
            waiting = 4;
            continue;
        }
        if (line.find("CS_CAMERA_UNDO") != std::string::npos) {
            if (waiting > 0) {
                ++missed;
                waiting = 0;
            }
            if (!points.empty()) {
                points.pop_back();
            }
            continue;
        }
        if (waiting == 0) {
            continue;
        }
        // The numbers on the line, in order.
        std::vector<double> numbers;
        const char* at = line.c_str();
        while (*at != '\0') {
            if ((*at >= '0' && *at <= '9') || ((*at == '-' || *at == '.') && at[1] >= '0' && at[1] <= '9')) {
                char* end = nullptr;
                const double value = std::strtod(at, &end);
                if (end == at) {
                    ++at;
                    continue;
                }
                numbers.push_back(value);
                at = end;
            } else {
                ++at;
            }
        }
        if (numbers.size() >= 5) {
            MontageCameraPoint point;
            point.x = numbers[0];
            point.y = numbers[1];
            point.z = numbers[2];
            point.pitch = std::max(-89.0, std::min(89.0, numbers[3]));
            point.yaw = numbers[4];
            const auto sane = [](double value) { return std::isfinite(value) && value > -100000.0 && value < 100000.0; };
            if (sane(point.x) && sane(point.y) && sane(point.z) && sane(point.yaw) && points.size() < 64) {
                points.push_back(point);
            }
            waiting = 0;
            continue;
        }
        if (--waiting == 0) {
            ++missed;
        }
    }
    if (waiting > 0) {
        ++missed;
    }
    return points;
}

// Puts the player's settings file back if a session's game was left open when
// the launcher closed (the backup is kept until it has been put back). Does
// nothing while the game is open.
void montage_camera_put_right(const GameLaunchSettings& settings, bool gameOpen)
{
    if (gameOpen || g_cameraOpen.load() || settings.executablePath.empty()) {
        return;
    }
    const std::filesystem::path folder =
        std::filesystem::u8path(settings.executablePath).parent_path() / "csgo" / "cs_clips" / kSettingsFolder;
    // 29 Dec 2026: never over settings the player changed since (settings_put_back.hpp).
    switch (settings_put_back::put_back(settings_put_back::copy_in(folder, kCameraBackupName, kCameraBackupWhereName))) {
    case settings_put_back::Result::PutBack:
        log_info("core", "montage: the settings file a camera points session changed was put back as it was");
        break;
    case settings_put_back::Result::Waiting:
        log_warn("core", "montage: the settings file a camera points session changed could not be put back yet");
        break;
    case settings_put_back::Result::NewerKept:
        log_info("core", "montage: the settings file was changed since a camera points session, so it was left alone");
        break;
    case settings_put_back::Result::Dropped:
        log_warn("core", "montage: the copy of the settings file from a camera points session could not be used");
        break;
    default:
        break;
    }
}

// Opens `playName` (from demos::prepare_to_watch) in the game. False, with why,
// when it could not; the game must be closed and nothing being filmed.
bool montage_camera_start(GameProcess& game, ClientState& state, const GameLaunchSettings& settings,
                          unsigned long long steamId, const std::string& playName, std::string& why)
{
    if (g_busy.load() || g_montageRunning.load() || g_montageQueueRunning.load()) {
        why = "Footage or a highlight clip is being filmed right now. Set your camera points when that has finished.";
        return false;
    }
    if (settings.executablePath.empty() || playName.empty()) {
        why = "The game could not be found.";
        return false;
    }
    if (game.any_running(settings)) {
        why = "Close the game first. The recording opens in a fresh start of the game, with the keys for camera "
              "points bound only for that time.";
        return false;
    }
    if (g_cameraOpen.exchange(true)) {
        why = "The game is already open for camera points. Close it to bring them in.";
        return false;
    }
    // Anything an earlier session left to put back, before anything else.
    {
        g_cameraOpen = false;
        montage_camera_put_right(settings, false);
        g_cameraOpen = true;
    }
    const std::filesystem::path gameRoot = std::filesystem::u8path(settings.executablePath).parent_path();
    std::error_code ec;
    const std::filesystem::path settingsFolder = gameRoot / "csgo" / "cs_clips" / kSettingsFolder;
    std::filesystem::create_directories(settingsFolder, ec);
    // The player's own settings file, kept until the game has closed: the
    // game saves its keys into it when it closes.
    const std::filesystem::path ownCfg = players_cfg_folder(gameRoot, steamId);
    const std::filesystem::path ownConfig = ownCfg.empty() ? std::filesystem::path() : ownCfg / "config.cfg";
    if (!ownConfig.empty() && std::filesystem::exists(ownConfig, ec) &&
        !settings_put_back::keep(
            settings_put_back::copy_in(settingsFolder, kCameraBackupName, kCameraBackupWhereName), ownConfig)) {
        log_warn("core", "montage: no copy of the player's settings file could be kept for camera points");
    }
    const std::filesystem::path cfg = gameRoot / "csgo" / "cfg" / (std::string(kCameraCfgName) + ".cfg");
    const std::string save = std::string("sv_cheats 1; echo CS_CAMERA_POINT; spec_pos; play buttons/blip1");
    const std::string undo = std::string("echo CS_CAMERA_UNDO; play buttons/button10");
    write_file(cfg, std::string("// Written by the CS:GO Project launcher for setting camera points.\n"
                                "// It is removed when the game closes.\n") +
                        "bind \"" + kCameraSaveKey + "\" \"" + save + "\"\n" +
                        "bind \"" + kCameraUndoKey + "\" \"" + undo + "\"\n" +
                        "echo \"Camera points: K saves where the camera is, J takes the last one back.\"\n");
    const std::filesystem::path consoleLog = gameRoot / "csgo" / "console.log";
    const bool consoleWasThere = std::filesystem::exists(consoleLog, ec);
    const std::uintmax_t consoleFrom = size_or_zero(consoleLog);
    GameLaunchExtras extras;
    extras.args = std::string("-condebug +exec ") + kCameraCfgName + " +playdemo " + playName;
    // Our own movie layers can be looked at here too (12 Dec 2026), with
    // "setinfo cs_movie_layer green / depth / gun / none" in the console.
    extras.movieFilming = true;
    const GameLaunchResult launched = game.launch(settings, state, extras);
    if (!launched.success) {
        std::filesystem::remove(cfg, ec);
        g_cameraOpen = false;
        montage_camera_put_right(settings, false);
        why = launched.message.empty() ? std::string("The game could not be started.") : launched.message;
        return false;
    }
    const unsigned long processId = static_cast<unsigned long>(game.process_id());
    montage_camera_set("open", "The recording is opening in the game. K saves where the camera is, J takes the last "
                               "one back. Close the game when you are done.");
    log_info("core", "montage: the game was opened for camera points (" + playName + ")");
    std::thread([&game, settings, processId, cfg, consoleLog, consoleWasThere, consoleFrom] {
        try {
            // Until that game has closed (the player's own start of the game
            // since then is not this one).
            while (!g_stopFilming.load() && game.running() &&
                   static_cast<unsigned long>(game.process_id()) == processId) {
                std::this_thread::sleep_for(std::chrono::seconds(2));
            }
            if (g_stopFilming.load()) {
                // The launcher is closing with the game still open: the
                // backup stays, and is put back the next time.
                g_cameraOpen = false;
                return;
            }
            // A moment for the game to finish writing its files.
            std::this_thread::sleep_for(std::chrono::seconds(2));
            std::error_code ec;
            std::uintmax_t from = consoleFrom;
            const std::string text = console_since(consoleLog, from);
            std::filesystem::remove(cfg, ec);
            if (!consoleWasThere) {
                std::filesystem::remove(consoleLog, ec);
            }
            g_cameraOpen = false;
            if (game.any_running(settings)) {
                // 29 Dec 2026: a new game was started at once. It saves its settings when it
                // closes, so the file is only noted now, and put back later if it is still the same.
                settings_put_back::only_note(settings_put_back::copy_in(
                    std::filesystem::u8path(settings.executablePath).parent_path() / "csgo" / "cs_clips" / kSettingsFolder,
                    kCameraBackupName, kCameraBackupWhereName));
            } else {
                montage_camera_put_right(settings, false);
            }
            int missed = 0;
            const std::vector<MontageCameraPoint> points = montage_camera_points_from_console(text, missed);
            log_info("core", "montage: camera points session closed with " + std::to_string(points.size()) +
                                 " points (" + std::to_string(missed) + " presses gave none)");
            if (points.empty()) {
                montage_camera_set("failed", missed > 0
                                                 ? "The game would not give the camera's spot. Press K while the "
                                                   "recording is playing, not in the menu."
                                                 : "No camera points were saved. Press K at each spot while the "
                                                   "recording plays.");
                return;
            }
            montage_camera_set("done",
                               points.size() == 1 ? std::string("1 camera point was brought in. A path needs two or more.")
                                                  : std::to_string(points.size()) + " camera points were brought in.",
                               points);
        } catch (...) {
            g_cameraOpen = false;
            montage_camera_set("failed", "Something went wrong while reading the camera points.");
        }
    }).detach();
    return true;
}
