#pragma once

// Readers for the handful of Source engine file formats the 3D item preview
// needs: VPK archives, VTF textures, MDL/VVD/VTX models and VMT/KeyValues text.
//
// Read-only and deliberately small. Nothing here is a general Source toolkit:
// each reader covers exactly what CS:GO's weapon models and their textures
// use, validates every offset against the buffer it came from, and reports a
// sentence instead of throwing when a file is not what it should be. A
// malformed file in a player's game folder must cost them a preview, never
// the launcher.
//
// Platform-neutral on purpose (no Win32), so tools/item_preview_tests.cpp can
// exercise it on Linux against real sample files.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cs::source {

using Bytes = std::vector<std::uint8_t>;

// -- paths ------------------------------------------------------------------

// Lower case, forward slashes, no leading "./" or "/". VPK directories store
// paths this way and the game looks files up case-insensitively, so every
// lookup goes through this first.
std::string normalize_path(std::string_view path);

// -- VPK ----------------------------------------------------------------------

/**
 * One multi-chunk VPK (pak01_dir.vpk + pak01_000.vpk ...), version 1 or 2.
 * The directory tree is read once, on open; file bodies are read on demand
 * with a fresh stream each time, so concurrent reads are safe.
 */
class VpkArchive {
public:
    bool open(const std::filesystem::path& dirFile, std::string& error);

    bool contains(const std::string& normalizedPath) const;
    std::optional<Bytes> read(const std::string& normalizedPath) const;

    // Every path in the archive that starts with `prefix` (normalised).
    std::vector<std::string> list(std::string_view prefix) const;

    std::size_t size() const { return entries_.size(); }

private:
    struct Entry {
        std::uint16_t archiveIndex = 0;
        std::uint32_t offset = 0;
        std::uint32_t length = 0;
        std::uint32_t preloadOffset = 0;  // into preload_
        std::uint16_t preloadLength = 0;
    };

    std::filesystem::path chunk_path(std::uint16_t index) const;

    std::filesystem::path dirFile_;
    std::string chunkStem_;  // "pak01" for pak01_dir.vpk
    std::uint32_t embeddedDataStart_ = 0;  // where archiveIndex 0x7fff data starts
    std::unordered_map<std::string, Entry> entries_;
    Bytes preload_;
};

/**
 * The game's view of its files: loose files under the game folder first (that
 * is what the engine does, and it is how a mod overrides a packed file), then
 * every pak01-style VPK found next to them.
 */
class GameFiles {
public:
    // `contentRoot` is the folder that holds pak01_dir.vpk (normally <game>/csgo).
    bool open(const std::filesystem::path& contentRoot, std::string& error);

    bool is_open() const { return !vpks_.empty() || !root_.empty(); }
    const std::filesystem::path& root() const { return root_; }

    bool exists(std::string_view path) const;
    std::optional<Bytes> read(std::string_view path) const;
    std::vector<std::string> list(std::string_view prefix) const;

    void set_recorder(std::function<void(const std::string&)> recorder);

private:
    void record(const std::string& normalizedPath) const;

    std::filesystem::path root_;
    std::vector<std::unique_ptr<VpkArchive>> vpks_;
    mutable std::mutex recorderMutex_;
    std::function<void(const std::string&)> recorder_;
};

// -- KeyValues ------------------------------------------------------------------

/**
 * A KeyValues node. Keys keep their original case; find() compares without
 * case, as the engine does. Duplicate keys are kept in order (items_game.txt
 * has several "paint_kits" blocks and every one counts).
 */
struct KvNode {
    std::string key;
    std::string value;
    std::vector<KvNode> children;
    bool isBlock = false;

    const KvNode* find(std::string_view name) const;
    std::string get(std::string_view name, std::string_view fallback = {}) const;
};

// Parses text into a synthetic root whose children are the top-level keys.
// Tolerates // comments, unquoted tokens, [$CONDITIONALS] and #base/#include
// lines (which are skipped). Never throws; garbage in, partial tree out.
KvNode parse_keyvalues(std::string_view text);

// -- VTF ------------------------------------------------------------------------

struct TextureInfo {
    int width = 0;
    int height = 0;
    int mipCount = 0;
    int vtfFormat = -1;
    std::string formatName;
    bool compressed = false;  // DXT passed through as-is
    // Slices of a volume texture. A volume comes out as one tall image with
    // the slices stacked top to bottom (slice k at rows k*height ..), top
    // mip only.
    int depth = 1;
    // Frames in the file (an animated sheet, such as the StatTrak digits,
    // keeps one picture per frame). Only one of them is converted.
    int frames = 1;
};

/**
 * Converts a VTF to a DDS that three.js's DDSLoader reads directly.
 *
 * DXT1/DXT3/DXT5 are copied block-for-block (the GPU decodes them); every
 * uncompressed format the weapon textures use is expanded to 32-bit BGRA with
 * an A8R8G8B8 pixel format. Only the first frame, face and slice is kept, with
 * the full mip chain, largest first as DDS requires (VTF stores smallest first).
 *
 * `frame` picks which frame of an animated sheet to convert (the StatTrak
 * digit sheets hold one digit per frame). Out of range is clamped to the
 * last frame; volume textures ignore it.
 */
bool vtf_to_dds(const Bytes& vtf, Bytes& dds, TextureInfo& info, std::string& error, int frame = 0);

bool shrink_vtf(Bytes& vtf, int maxSide);

// -- MDL / VVD / VTX ------------------------------------------------------------

struct MeshPart {
    int material = 0;            // index into StudioModel::materials (after skin 0)
    std::uint32_t firstIndex = 0;
    std::uint32_t indexCount = 0;
};

// An attachment point ($attachment), in model space: a 3x4 row-major matrix
// (the game's matrix3x4_t, rows of x y z translation). Its first column is
// the attachment's forward, the second its left, the third its up.
struct Attachment {
    std::string name;
    float matrix[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
};

struct StudioModel {
    std::string name;
    int version = 0;
    std::vector<std::string> materials;     // texture names, as the MDL stores them
    std::vector<std::string> materialDirs;  // $cdmaterials, normalised, trailing '/'
    // Interleaved: px py pz nx ny nz u v (Source units, Z up).
    std::vector<float> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<MeshPart> parts;
    float boundsMin[3] = {0, 0, 0};
    float boundsMax[3] = {0, 0, 0};
    int boneCount = 0;
    // In the pose the vertices are in (the reference pose, or the first
    // frame of the first sequence when that was asked for).
    std::vector<Attachment> attachments;
    // Every bone's bone-to-model matrix, in that same pose, by bone name.
    // A bone-merged add-on (the StatTrak module) is placed with these.
    std::vector<Attachment> bones;
    // True when the first sequence's first frame was applied.
    bool posed = false;
    // What the pose came from, for the viewer's notes and the debug view
    // (20 Oct 2026): the sequence used ("idle (ACT_VM_IDLE)"), every
    // sequence the model has, and how many bones a bone-merge matched.
    std::string poseSequence;
    std::vector<std::string> sequences;
    int mergedBones = 0;
    std::string poseNote;
    // With PoseRequest::keepSkin: per vertex, in `vertices`' order, the bind
    // pose (px py pz nx ny nz) and up to three bone weights and bone indices
    // (w0 w1 w2 b0 b1 b2, the indices as floats): 12 floats a vertex. What a
    // viewer needs to play animations on the mesh (skinning_frames).
    std::vector<float> skin;
    // The bone carrying most of the mesh's weight (a sticker decal's one
    // bone, say): what a rigid add-on follows when the weapon animates.
    std::string dominantBone;
    // Per bone, by name: the matrix that takes the bind pose to the pose
    // the vertices are in (bone-to-model x pose-to-bone). Identity unposed.
    // What carries something authored in bind space (a placed sticker's
    // frame) onto a posed or merged model.
    std::vector<Attachment> skinning;

    std::size_t vertex_count() const { return vertices.size() / 8; }
};

/**
 * How load_studio_model poses a model (20 Oct 2026, the Loadout combo).
 *
 * `pose`: apply the first frame of a sequence -- the first of `sequences`
 * the model has, matched against each sequence's activity ("ACT_VM_IDLE")
 * and its label ("idle"), case-insensitively; with none of them found (or
 * `sequences` empty), the model's first sequence.
 *
 * `mergeOnto`: bone-merge, as the game attaches the first-person arms and
 * the sticker decals to a weapon (EF_BONEMERGE). Every bone of this model
 * whose name matches one of these (bone-to-model matrices of a parent model
 * already posed, as StudioModel::bones holds them) takes the parent's
 * matrix; the rest hang off their own parents in the reference pose. The
 * vertices are skinned with the result, in the parent's space.
 */
struct PoseRequest {
    bool pose = false;
    std::vector<std::string> sequences;
    const std::vector<Attachment>* mergeOnto = nullptr;
    // A model with no sequences of its own takes them from its $includemodel
    // (include_models): that model's .mdl and .ani, its bones matched to
    // this one's by name. The knife viewmodels are built this way.
    const Bytes* animationMdl = nullptr;
    const Bytes* animationAni = nullptr;
    // Fill StudioModel::skin.
    bool keepSkin = false;
};

/**
 * A sequence played out as bone-to-model matrices, frame by frame (the
 * Loadout combo's draw, idle and inspect, 20 Oct 2026), for the model's own
 * skeleton, named in `bones` so that other models can be bone-merged onto it
 * frame by frame (skinning_frames).
 */
struct SequenceFrames {
    std::string sequence;            // "lookat01", "idle (ACT_VM_IDLE)"
    float fps = 30.0F;
    int frames = 0;
    std::vector<std::string> bones;
    std::vector<float> boneToModel;  // frames x bones x 12, row-major 3x4
};

/**
 * Every frame (up to `maxFrames`) of the first of `wanted` -- matched on
 * activity or label, as PoseRequest::sequences -- that the model has, or
 * that its include has when it has no sequences of its own (`animationMdl`
 * / `animationAni`, as PoseRequest). False when it has none of them.
 */
bool sequence_frames(const Bytes& mdl, const Bytes* ani, const Bytes* animationMdl, const Bytes* animationAni,
                     const std::vector<std::string>& wanted, SequenceFrames& out, std::string& error, int maxFrames = 400);

/**
 * Skinning matrices for every frame of `frames`, for a model bone-merged onto
 * the skeleton `frames` was played on -- the weapon itself, its arms, a
 * sticker decal: bone-to-model(frame) x pose-to-bone, as frames x this
 * model's bones x 12 floats. A bone with no namesake there hangs off its
 * parent in its reference pose. `boneCount` receives this model's bones.
 */
bool skinning_frames(const Bytes& mdl, const SequenceFrames& frames, std::vector<float>& out, int& boneCount,
                     std::string& error);

/** The model's $includemodel paths (normalised), where shared animations live. */
std::vector<std::string> include_models(const Bytes& mdl);

/**
 * LOD 0 of the first model in every body part with skin family 0's
 * materials. In the reference pose by default -- enough to show a weapon,
 * and what the game's own icons use for one.
 *
 * With `poseFirstSequence`, the first frame of the first sequence is applied
 * to the skeleton and the vertices skinned with it. The glove icon models
 * ("icon display model") are bound flat with the arms spread and only take
 * their fist-together icon pose from that frame. `ani` is the model's .ani
 * file when it has one (animation data kept outside the .mdl); the glove
 * icons keep theirs inside, so it may be null.
 */
bool load_studio_model(const Bytes& mdl, const Bytes& vvd, const Bytes& vtx,
                       StudioModel& out, std::string& error,
                       bool poseFirstSequence = false, const Bytes* ani = nullptr);
bool load_studio_model(const Bytes& mdl, const Bytes& vvd, const Bytes& vtx,
                       StudioModel& out, std::string& error,
                       const PoseRequest& pose, const Bytes* ani = nullptr);

// -- Valve's uniform random stream ------------------------------------------

/**
 * CUniformRandomStream (Numerical Recipes ran1), as vstdlib implements it.
 * The paint seed drives a skin's pattern offset and rotation through exactly
 * this generator, so it has to be the same one, not "a" random generator.
 */
class UniformRandomStream {
public:
    explicit UniformRandomStream(int seed = 0) { set_seed(seed); }
    void set_seed(int seed);
    float random_float(float low = 0.0F, float high = 1.0F);
    int random_int(int low, int high);

private:
    int generate();

    int idum_ = 0;
    int iy_ = 0;
    int iv_[32] = {};
};

}  // namespace cs::source
