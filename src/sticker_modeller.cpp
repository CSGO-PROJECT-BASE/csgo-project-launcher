// The sticker modeller: a placed sticker's model, made by the game's own
// code (see include/csgo_project/sticker_modeller.hpp).
//
// What is the game's: everything in sticker_modeller_core.inc, copied word
// for word out of csgo_gc's client_stickers.cpp by
// tools/extract_sticker_modeller.py -- the gun's bind pose, the slot's
// patch frame, the size cap, reading the gun's vertices and triangles, where
// the sticker meets the gun, the smoothed normals under it, the model itself
// and its shading. What is the launcher's, here: the game reads models out of
// its model cache, so the few calls into that cache are answered from the
// game's files instead (Shim*), and the sums of WrapFor and the steps of
// PrewarmStep / GeneratePatchModel that join those pieces up are written out
// below, each with the game function it follows. When client_stickers.cpp
// changes how a sticker is made, run the script again; when it changes the
// joining steps, change make_sticker_model to match.

#include "csgo_project/sticker_modeller.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(_MSC_VER)
// the game's code is warning-clean for the game's own build, not for this one's
#pragma warning(push)
#pragma warning(disable : 4100 4127 4189 4244 4245 4267 4305 4456 4457 4458 4459 4505 4701 4702 4706 4996)
#else
#include <strings.h>
#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#define __fastcall
#define __thiscall
#endif
#ifndef MAX_PATH
#define MAX_PATH 260
#endif

namespace {

// --- what the game's code calls that the launcher answers -------------------

// Log lines the game's code prints (only with its "log" settings on, which
// are off here).
namespace Platform {
void Print(const char*, ...) {}
}  // namespace Platform

// The game's model cache, standing in for it: a model asked for by name is
// read from the game's files (its .mdl and .vvd), kept, and handed out by
// number, as IMDLCache hands out a handle.
struct ShimModel {
    std::string path;
    std::vector<std::uint8_t> mdl;
    std::vector<std::uint8_t> vvd;
};
std::deque<ShimModel> s_shimModels;  // a deque: what it holds never moves
const cs::StickerModelFileReader* s_shimRead = nullptr;
void* s_mdlCache = &s_shimModels;  // "a model cache is there"

std::string ShimPath(const char* path)
{
    std::string normalized = path ? path : "";
    for (char& c : normalized) {
        c = c == '\\' ? '/' : static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    return normalized;
}

// Finds a model for the sticker code, which was written for inside the game and
// here runs in the launcher.
uint16_t ShimMdlFind(const char* path)
{
    const std::string wanted = ShimPath(path);
    for (std::size_t i = 0; i < s_shimModels.size(); ++i) {
        if (s_shimModels[i].path == wanted) {
            return s_shimModels[i].mdl.empty() ? 0xFFFF : static_cast<uint16_t>(i);
        }
    }
    if (s_shimModels.size() >= 0xFFF0 || !s_shimRead) {
        return 0xFFFF;
    }
    ShimModel model;
    model.path = wanted;
    if ((*s_shimRead)(wanted, model.mdl) && model.mdl.size() >= 0xF0) {
        std::string vvd = wanted;
        if (vvd.size() > 4 && vvd.compare(vvd.size() - 4, 4, ".mdl") == 0) {
            vvd.replace(vvd.size() - 4, 4, ".vvd");
            if (!(*s_shimRead)(vvd, model.vvd)) {
                model.vvd.clear();
            }
        }
    } else {
        model.mdl.clear();
    }
    s_shimModels.push_back(std::move(model));  // a miss is kept too: not read again
    return s_shimModels.back().mdl.empty() ? 0xFFFF : static_cast<uint16_t>(s_shimModels.size() - 1);
}

const uint8_t* ShimMdlStudioHdr(int handle)
{
    return handle >= 0 && static_cast<std::size_t>(handle) < s_shimModels.size() && !s_shimModels[handle].mdl.empty()
               ? s_shimModels[handle].mdl.data()
               : nullptr;
}

const uint8_t* ShimMdlVertexData(int handle)
{
    return handle >= 0 && static_cast<std::size_t>(handle) < s_shimModels.size() && !s_shimModels[handle].vvd.empty()
               ? s_shimModels[handle].vvd.data()
               : nullptr;
}

void ShimMdlRelease(int) {}

// The game checks every read of the engine's memory; here the memory is the
// launcher's own, so a read is good unless it starts in one of the model
// files and runs off its end (a short or damaged file).
bool Readable(const void* address, size_t size)
{
    if (!address) {
        return false;
    }
    const auto* at = static_cast<const std::uint8_t*>(address);
    for (const ShimModel& model : s_shimModels) {
        for (const std::vector<std::uint8_t>* file : {&model.mdl, &model.vvd}) {
            if (!file->empty() && at >= file->data() && at < file->data() + file->size()) {
                return size <= static_cast<std::size_t>(file->data() + file->size() - at);
            }
        }
    }
    return true;
}

// The gun's .dx90.vtx (GunTriangles reads it as a file, as the game does).
bool ReadGameFile(const char* path, std::vector<uint8_t>& data)
{
    return s_shimRead && (*s_shimRead)(ShimPath(path), data);
}

// The model's pack is the game's business (the launcher draws the files).
struct PackFile;
// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
std::vector<uint8_t> WritePack(const std::vector<PackFile>&)
{
    return {};
}

// The game's charms are made by the same worker as its stickers. The launcher
// never asks this code for a charm, so the charm half is left empty.
struct CharmMesh;
struct GenJob;
void RunCharmJob(GenJob&) {}

// --- the game's code ----------------------------------------------------------
#include "sticker_modeller_core.inc"

}  // namespace

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace cs {

namespace {

std::mutex s_modellerLock;

// Everything kept between models (the game keeps the same), dropped once it
// grows: the files read, and the game's caches that point into them.
void TrimModellerCaches()
{
    if (s_shimModels.size() < 48) {
        return;
    }
    s_bindPoses.clear();
    s_patchFits.clear();
    s_gunTriangles.clear();
    s_shimModels.clear();
}

}  // namespace

// NOT CONNECTED: nothing in this release calls this. It is here if you need it.
int sticker_model_generator_version()
{
    return kGeneratorVersion;
}

// Makes the model. Thread-safe (one at a time). The game's files read for it are
// kept between calls, so a second sticker on the same gun is quick.
StickerModel make_sticker_model(const StickerModelRequest& request, const StickerModelFileReader& read)
{
    std::lock_guard<std::mutex> lock(s_modellerLock);
    TrimModellerCaches();
    s_shimRead = &read;
    struct Unset {
        ~Unset() { s_shimRead = nullptr; }
    } unset;

    StickerModel result;
    const auto fail = [&result](const char* why) {
        result.why = why && why[0] ? why : "the sticker's model could not be made";
        return result;
    };
    const int slot = request.slot;
    if (slot < 0 || slot >= kSlots || static_cast<std::size_t>(slot) >= request.slotGeometry.size() ||
        request.slotGeometry[static_cast<std::size_t>(slot)].empty() || request.gunModel.empty()) {
        return fail("the slot has no patch model in the schema");
    }

    // -- PrewarmStep: the gun in its bind pose, the slot's patch, the size --
    Placement placement;
    placement.set = true;
    placement.across = request.across;
    placement.up = request.up;
    placement.rotate = request.rotate;
    placement.size = request.size;
    char gunPath[300];
    ModelPathOf(request.gunModel.c_str(), gunPath, sizeof(gunPath));

    const char* why = "";
    const uint8_t* hdr = nullptr;
    BindPose* pose = BindPoseOf(gunPath, hdr, why);
    if (!pose) {
        return fail(why);
    }
    const float* bones = pose->bones.data();
    StockFrame frame;
    if (!StockFrameOf(nullptr, request.slotGeometry[static_cast<std::size_t>(slot)].c_str(), frame, why, hdr, bones)) {
        return fail(why);
    }
    // the gun's largest stock sticker, from every slot's patch (LargestStockHalf)
    if (pose->largestHalf <= 0.0f) {
        float largest = 0.0f;
        for (int s = 0; s < kSlots && static_cast<std::size_t>(s) < request.slotGeometry.size(); s++) {
            const std::string& geometry = request.slotGeometry[static_cast<std::size_t>(s)];
            if (geometry.empty()) {
                continue;
            }
            StockFrame other;
            const char* otherWhy = "";
            if (!StockFrameOf(nullptr, geometry.c_str(), other, otherWhy, hdr, bones)) {
                return fail("a slot's patch model could not be read");
            }
            largest = other.half > largest ? other.half : largest;
        }
        if (largest <= 0.0f) {
            return fail("the gun's slots could not be measured");
        }
        pose->largestHalf = largest;
    }
    const float size = PlacedHalf(frame, placement, pose->largestHalf);
    result.half = size;

    // -- WrapFor, for a spot not seen before: where the sticker meets the gun --
    const Vec across = Cross(frame.up, frame.out);
    Vec centre = Add(frame.centre, Add(Scale(across, placement.across), Scale(frame.up, placement.up)));
    Vec out = frame.out;
    bool snapped = false;
    AoCacheKey key = {};
    snprintf(key.model, sizeof(key.model), "%s", gunPath);
    key.body = 0;
    key.slot = slot;
    key.across = placement.across;
    key.up = placement.up;
    key.rotate = placement.rotate;
    key.size = std::round(size * 1000.0f) / 1000.0f;

    const bool wanted = s_snap && s_tight;
    auto mesh = std::make_shared<GunMesh>();
    if (!LoadGunMeshUncached(gunPath, 0, &MenuBone, const_cast<float*>(bones), *mesh, why)) {
        return fail(why);
    }
    SurfacePoint surface;
    if (wanted && SurfaceUnder(*mesh, centre, frame.out, size, surface, why)) {
        centre = surface.point;
        out = surface.normal;
        snapped = true;
    }
    Vec up = Add(frame.up, Scale(out, -Dot(frame.up, out)));
    if (!Normalize(up)) {
        up = frame.up;
    }
    const Vec side = Cross(up, out);
    const float radians = placement.rotate * 3.14159265f / 180.0f;
    up = Add(Scale(up, std::cos(radians)), Scale(side, std::sin(radians)));
    const Vec start = Add(centre, Scale(out, snapped ? 0.0f : (s_tight ? TightOffset(size) : 2.0f)));
    const Vec delta = Scale(out, -4.0f);

    // -- the spot's smoothed normals (BakeWorker's SmoothedNormalsUnder) --
    std::vector<std::pair<uint32_t, Vec>> smoothed;
    if (wanted) {
        SmoothedNormalsUnder(*mesh, start, out, up, size, smoothed);
    }

    // -- GeneratePatchModel: the job, then the worker's RunGenJob --
    GenJob job;
    {
        const int numBones = Read<int>(hdr, 0x9C);
        const int boneIndex = Read<int>(hdr, 0xA0);
        if (numBones <= 0 || numBones > 256 || !Readable(hdr + boneIndex, static_cast<size_t>(numBones) * 216)) {
            return fail("the gun's bones could not be read");
        }
        job.gunBones.resize(static_cast<size_t>(numBones));
        for (int b = 0; b < numBones; b++) {
            const uint8_t* bone = hdr + boneIndex + b * 216;
            const char* name = reinterpret_cast<const char*>(bone + Read<int>(bone, 0));
            PatchBone& made = job.gunBones[static_cast<size_t>(b)];
            made = {};
            made.gunBone = b;
            if (Readable(name, 64)) {
                snprintf(made.name, sizeof(made.name), "%.63s", name);
            }
            memcpy(made.poseToBone, bone + 0x60, sizeof(made.poseToBone));
            memcpy(made.record, bone, sizeof(made.record));
        }
    }
    job.key = key;
    job.placement = placement;
    job.start = start;
    job.delta = delta;
    job.up = up;
    job.size = size;
    job.tight = s_tight;
    job.lift = s_genLift + kGenLiftPerSlot * static_cast<float>(slot);
    job.hash = ModelHashFor(key);
    job.mesh = mesh;
    job.hasSmoothed = wanted;
    job.smoothed = std::move(smoothed);
    job.origin = GenFor::Ahead;
    RunGenJob(job);

    char hash[24];
    snprintf(hash, sizeof(hash), "%016llx", static_cast<unsigned long long>(job.hash));
    result.hash = hash;
    if (!job.built || job.files.size() < 4) {
        const std::string reason = job.why.empty() ? "the sticker's model could not be made" : job.why;
        result.offGun = job.spotOnly &&
                        (reason.rfind("nothing of the gun", 0) == 0 || reason == "the sticker's ray misses the gun");
        return fail(reason.c_str());
    }
    result.built = true;
    result.mdl = std::move(job.files[0].data);
    result.vvd = std::move(job.files[1].data);
    result.vtx = std::move(job.files[2].data);
    result.ao = std::move(job.files[3].data);
    result.vertices = job.verts;
    result.triangles = job.triangles;
    return result;
}

}  // namespace cs
