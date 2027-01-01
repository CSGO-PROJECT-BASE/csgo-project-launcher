// Calls the host's web addresses, with a try-again and kept-open connections.

#pragma once

#include "csgo_project/coordinator_settings.hpp"

#include <string>

namespace cs {

enum class CoordinatorApiErrorCode {
    None = 0,
    InvalidUrl,
    Transport,
    NotPlanned,
    ParseFailure,
    Unknown
};

template <typename T>
struct CoordinatorApiResult {
    bool ok = false;
    T data{};
    std::string errorMessage;
    CoordinatorApiErrorCode errorCode = CoordinatorApiErrorCode::Unknown;
};

class CoordinatorApiClient {
public:
    explicit CoordinatorApiClient(const CoordinatorSettings& settings);

    CoordinatorApiResult<std::string> getHealth(int timeoutMs = 2500) const;
    CoordinatorApiResult<std::string> getBuild(int timeoutMs = 2500) const;
    CoordinatorApiResult<std::string> getClientHelloTemplate(int timeoutMs = 2500) const;

    /**
     * The community's news feed, for the launcher's right rail.
     *
     * GET /v1/news, answering
     *   {"items":[{"id","title","publishedAt","summary","url"}, ...]}
     * -- `publishedAt` in epoch seconds, `url` optional and opened in the
     * player's browser rather than in the WebView.
     *
     * A coordinator that does not serve this route answers 404, which arrives
     * here as a failed result. That is a NORMAL answer, not an error to show:
     * a community with no news feed configured simply has no news, and the
     * News panel says so. See the news/list bridge command.
     */
    CoordinatorApiResult<std::string> getNews(int limit = 6, int timeoutMs = 4000) const;

    CoordinatorApiResult<std::string> createSession(const std::string& playerName,
                                                    const std::string& steamId,
                                                    int timeoutMs = 2500) const;
    CoordinatorApiResult<std::string> createLobby(const std::string& sessionId,
                                                  const std::string& region,
                                                  const std::string& payload,
                                                  int timeoutMs = 2500) const;
    CoordinatorApiResult<std::string> joinLobby(const std::string& sessionId,
                                                int lobbyId,
                                                const std::string& region,
                                                const std::string& payload,
                                                int timeoutMs = 2500) const;

    // Generic POST against the configured base URL. Used by the inventory
    // service client (the service speaks a plain-text line protocol).
    CoordinatorApiResult<std::string> post(const std::string& path,
                                           const std::string& body,
                                           int timeoutMs = 4000) const;

private:
    CoordinatorApiResult<std::string> perform_request(const std::string& method,
                                                      const std::string& path,
                                                      const std::string& body,
                                                      int timeoutMs) const;

    CoordinatorSettings settings_;
};

}  // namespace cs
