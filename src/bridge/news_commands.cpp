// ---------------------------------------------------------------------------
// News, fair play and opening web links: "news/list", "community/fair-play", "shell/open-external".
//
// Split out of bridge_commands.cpp on 19 Dec 2026.
// ---------------------------------------------------------------------------

#include "bridge_shared.hpp"

#include <windows.h>
#include <shellapi.h>

namespace cs {
namespace bridge {

// Registers the commands for the news and the page frame.
void register_news_commands(BridgeContext& context)
{
    BridgeDispatcher& dispatcher = context.dispatcher;
    AppHost& host = context.host;
    WindowOps& window = context.window;
    const auto newsCache = context.newsCache;

    // -- shell ---------------------------------------------------------------

    /**
     * Opens a URL in the player's own browser.
     *
     * Needed the moment anything in the launcher links outward -- a news
     * article, the Discord authorise page. The alternative, navigating this
     * WebView, replaces the launcher with a web page inside a window that has
     * no address bar and no back button, and the only way out is the taskbar.
     *
     * SCHEME ALLOW-LIST, and it is the whole security model here. The page can
     * ask for any string, and a `file:` URL would open a local file with the
     * launcher's privileges while `javascript:` and `data:` are script
     * injection with a different spelling. http and https are the only two
     * schemes anything in this launcher legitimately links to, so they are the
     * only two honoured. The check is HERE rather than in the host because it
     * is a policy about what the PAGE may ask for, and the host's job is to
     * carry out an instruction it has already been told is allowed.
     *
     * The shelling-out itself is a WindowOps call, not a ShellExecuteW here:
     * this translation unit deliberately includes no windows.h (see the note
     * at the top of bridge_commands.hpp), and adding one for a single call
     * would weld the command table to Win32 for good.
     */
    dispatcher.register_command("shell/open-external", Thread::Caller,
        [&window](const json::Value& params, Responder responder) {
            const std::string url = params["url"].as_string();
            if (url.empty()) {
                responder.fail("No address to open.");
                return;
            }
            if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
                responder.fail("Only web addresses can be opened.");
                return;
            }
            // Belt to that brace: a URL carrying a quote or a control
            // character has no business reaching a shell.
            for (const char c : url) {
                if (static_cast<unsigned char>(c) < 0x20 || c == '"' || c == '\'') {
                    responder.fail("That address is not valid.");
                    return;
                }
            }
            if (!window.open_external(url)) {
                responder.fail("Windows could not open that address.");
                return;
            }
            responder.ok();
        });

    // -- news ----------------------------------------------------------------

    /**
     * The community's news feed, for the right rail.
     *
     * Fetched from the coordinator (GET /v1/news) and re-shaped rather than
     * forwarded: the page must not have to know the backend's wire format, and
     * a field the backend renames should break here, once, with a clear
     * answer -- not silently blank a panel.
     *
     * NOTHING IS INVENTED. There is no sample article and no "coming soon"
     * item. Every failure returns `available: false` with a reason the panel
     * prints, because a placeholder headline in a news panel is
     * indistinguishable from real news and would be screenshotted as such.
     *
     * A coordinator that does not serve the route answers 404, which is the
     * expected state for a community that has not set a feed up. That is
     * reported as "no feed configured" rather than as a failure, because it is
     * not one.
     */
    // Fair play figures for the news panel: accounts banned in the last 30
    // days and in total, from the host's public stats route.
    dispatcher.register_command("community/fair-play", Thread::Background,
        [&host](const json::Value&, Responder responder) {
            const std::string& serviceUrl = host.inventory().configured_service_url();
            const std::string base = serviceUrl.empty() ? host.settings().coordinatorUrl : serviceUrl;
            if (base.empty()) {
                responder.fail("This launcher is not connected to a community.");
                return;
            }
            const HttpResponse response = http_get_url(base + "/v1/stats/public", 4000);
            std::string parseError;
            const json::Value payload = json::parse(response.body, parseError);
            if (!response.success || response.statusCode != 200 || !payload["ok"].as_bool(false)) {
                responder.fail("The community's fair play figures are not available.");
                return;
            }
            json::Value result = json::Value::object();
            result.set("bannedLast30Days", payload["bannedLast30Days"].as_integer(0));
            result.set("bannedTotal", payload["bannedTotal"].as_integer(0));
            responder.ok(std::move(result));
        });

    dispatcher.register_command("news/list", Thread::Background,
        [&host, newsCache](const json::Value& params, Responder responder) {
            // 7 Oct 2026: kept between 1 and 20. Each different number is kept
            // as its own remembered answer.
            const int limit = params["limit"].is_number()
                ? static_cast<int>(std::clamp<long long>(params["limit"].as_integer(6), 1, 20))
                : 6;

            const std::string cacheKey = std::to_string(limit);
            if (newsCache->serve(responder, cacheKey)) {
                return;
            }
            std::lock_guard<std::mutex> fetchLock(newsCache->fetch_mutex());
            if (newsCache->serve(responder, cacheKey)) {
                return;
            }

            json::Value result = json::Value::object();
            json::Value items = json::Value::array();

            if (host.settings().coordinatorUrl.empty()) {
                result.set("available", false);
                result.set("reason", "This launcher is not connected to a community.");
                result.set("items", std::move(items));
                responder.ok(std::move(result));
                return;
            }

            const CoordinatorApiResult<std::string> response =
                host.coordinator_api().getNews(limit);
            if (!response.ok) {
                result.set("available", false);
                // The transport's own words are for the log; the panel gets a
                // sentence that is true whichever way it failed.
                result.set("reason", "No news feed is configured for this community.");
                result.set("items", std::move(items));
                responder.ok(std::move(result));
                return;
            }

            std::string parseError;
            const json::Value payload = json::parse(response.data, parseError);
            if (!parseError.empty() || !payload["items"].is_array()) {
                result.set("available", false);
                result.set("reason", "The community's news feed could not be read.");
                result.set("items", std::move(items));
                responder.ok(std::move(result));
                return;
            }

            for (const json::Value& entry : payload["items"].items()) {
                // A row with no title is not an article. Skipped rather than
                // rendered as an empty card.
                const std::string title = entry["title"].as_string();
                if (title.empty()) {
                    continue;
                }
                json::Value item = json::Value::object();
                item.set("id", entry["id"].as_string());
                item.set("title", title);
                item.set("publishedAt", entry["publishedAt"].as_integer(0));
                item.set("summary", entry["summary"].as_string());
                item.set("url", entry["url"].as_string());
                items.push_back(std::move(item));
            }

            result.set("available", true);
            result.set("reason", "");
            result.set("items", std::move(items));
            newsCache->store(cacheKey, result);
            responder.ok(std::move(result));
        });
}

}  // namespace bridge
}  // namespace cs
