// ---------------------------------------------------------------------------
// Sending clips to YouTube and TikTok: "uploads/...".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

namespace cs {
namespace bridge {

// Who is asking, and where the host is, for uploading clips (19 Nov 2026,
// video_upload.hpp).
video_upload::HostAccess video_host_access(AppHost& host)
{
    video_upload::HostAccess access;
    const std::string& serviceUrl = host.inventory().configured_service_url();
    access.base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
    while (!access.base.empty() && access.base.back() == '/') {
        access.base.pop_back();
    }
    const auto identity = host.inventory().service_identity();
    access.steamId = identity.steamId64;
    access.identityToken = identity.identityToken;
    return access;
}

// Registers every command the pages can call about uploading clips.
void register_clip_uploads_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    WindowOps& window = context.window;

    // -- uploading clips to YouTube and TikTok (19 Nov 2026) -------------------
    //
    // See video_upload.hpp. uploads/accounts says which sites the host is set
    // up for and which this player has connected; uploads/connect opens the
    // site's sign-in in the player's own browser; uploads/start sends a clip
    // from the Clips page (only a .mp4 really inside cs_clips).
    dispatcher.register_command("uploads/accounts", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            const video_upload::HostAccess access = video_host_access(host);
            std::string youtubeId;
            std::string tiktokKey;
            std::string error;
            const bool reached = video_upload::host_config(access, youtubeId, tiktokKey, error);
            json::Value result = json::Value::object();
            for (const char* provider : {"youtube", "tiktok"}) {
                const video_upload::AccountInfo info = video_upload::account(access.steamId, provider);
                const video_upload::ConnectStatus connecting = video_upload::connect_status(provider);
                json::Value one = json::Value::object();
                one.set("ready", reached && !(std::string(provider) == "youtube" ? youtubeId : tiktokKey).empty());
                one.set("connected", info.connected);
                one.set("name", info.name);
                one.set("state", connecting.state);
                one.set("message", connecting.message);
                result.set(provider, std::move(one));
            }
            result.set("note", reached ? std::string() : error);
            responder.ok(std::move(result));
        });

    dispatcher.register_command("uploads/connect", Thread::Background,
        [&host, &window](const json::Value& params, Responder responder) {
            std::string error;
            if (!video_upload::start_connect(video_host_access(host), params["provider"].as_string(),
                                             [&window](const std::string& url) { return window.open_external(url); },
                                             error)) {
                responder.fail(error);
                return;
            }
            responder.ok(json::Value::object());
        });

    dispatcher.register_command("uploads/disconnect", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            const std::string provider = params["provider"].as_string();
            if (provider != "youtube" && provider != "tiktok") {
                responder.fail("That site can't be disconnected.");
                return;
            }
            video_upload::disconnect(host.inventory().status().steamId64, provider);
            responder.ok(json::Value::object());
        });

    dispatcher.register_command("uploads/start", Thread::Background,
        [&host](const json::Value& params, Responder responder) {
            video_upload::UploadRequest request;
            request.provider = params["provider"].as_string();
            request.file = clips::clip_path(GameLaunchSettings::load(), params["file"].as_string());
            if (request.file.empty()) {
                responder.fail("That clip could not be found.");
                return;
            }
            request.title = params["title"].as_string();
            request.description = params["description"].as_string();
            request.privacy = params["privacy"].as_string();
            std::string error;
            if (!video_upload::start_upload(video_host_access(host), request, error)) {
                responder.fail(error);
                return;
            }
            responder.ok(json::Value::object());
        });

    dispatcher.register_command("uploads/status", Thread::Caller,
        [](const json::Value&, Responder responder) {
            const video_upload::UploadStatus status = video_upload::upload_status();
            json::Value result = json::Value::object();
            result.set("state", status.state);
            result.set("provider", status.provider);
            result.set("file", status.file);
            result.set("message", status.message);
            result.set("url", status.url);
            result.set("percent", static_cast<long long>(status.percent));
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
