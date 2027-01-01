#pragma once

// Uploading clips to YouTube and TikTok from the launcher (19 Nov 2026).
//
// The player connects each account once (Misc, Socials). The sign-in happens
// in their own browser; the launcher listens on 127.0.0.1 for the site to send
// them back, and the host swaps the one-time code for a key with our app's
// secret (video_upload_rules.hpp). The key is kept on this PC only, locked
// with Windows, one file per Steam account. Clips go straight from this PC to
// the site.
//
//   YouTube  a normal upload with a title, description and who can see it.
//            Until our Google project passes YouTube's review, YouTube keeps
//            every upload private, whatever is picked.
//   TikTok   sent to the player's TikTok inbox as a draft. They open TikTok,
//            tap the notification, add their caption and post it. This works
//            before TikTok's review, and lets them post publicly.
//
// One connect per site and one upload at a time. Everything runs on its own
// thread; the *_status calls say how it is going.

#include <filesystem>
#include <functional>
#include <string>

namespace cs {
namespace video_upload {

// How to reach the host, and who is asking.
struct HostAccess {
    std::string base;
    unsigned long long steamId = 0;
    std::string identityToken;
};

struct AccountInfo {
    bool connected = false;
    // The channel or account name, when known. YouTube's is learnt from the
    // first upload (asking for it would need a wider permission).
    std::string name;
};

// state: idle, waiting (the player is signing in in their browser), done, failed.
struct ConnectStatus {
    std::string state = "idle";
    std::string message;
};

struct UploadRequest {
    std::string provider;  // youtube or tiktok
    std::filesystem::path file;
    std::string title;
    std::string description;
    std::string privacy;  // YouTube: public, unlisted or private
};

// state: idle, uploading, processing, done, failed.
struct UploadStatus {
    std::string state = "idle";
    std::string provider;
    std::string file;
    std::string message;
    // Where the finished video is (YouTube), when there is one.
    std::string url;
    int percent = 0;
};

// Which sites the host has app keys for. The ids are public (they appear in
// the sign-in address); empty means that site is not set up yet.
bool host_config(const HostAccess& host, std::string& youtubeIdOut, std::string& tiktokKeyOut, std::string& errorOut);

AccountInfo account(unsigned long long steamId, const std::string& provider);

// Opens the site's sign-in page with `openBrowser` and waits (up to five
// minutes) for the player to finish. False, with the reason, when it could
// not even start.
bool start_connect(const HostAccess& host, const std::string& provider,
                   const std::function<bool(const std::string&)>& openBrowser, std::string& errorOut);
ConnectStatus connect_status(const std::string& provider);

// Forgets the key on this PC (and tells Google to drop it).
void disconnect(unsigned long long steamId, const std::string& provider);

bool start_upload(const HostAccess& host, const UploadRequest& request, std::string& errorOut);
UploadStatus upload_status();

}  // namespace video_upload
}  // namespace cs
