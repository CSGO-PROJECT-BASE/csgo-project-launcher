// The launcher's way of calling the team service. What other files may use
// from here is listed in team_client.hpp.

#include "csgo_project/team_client.hpp"

#include "csgo_project/app_host.hpp"
#include "csgo_project/coordinator_api_client.hpp"
#include "csgo_project/coordinator_settings.hpp"

namespace cs {

// Asks the host something about teams.
TeamClient::Reply TeamClient::call(const std::string& action, const json::Value& params)
{
    Reply reply;
    const InventoryManager::ServiceIdentity identity = host_.inventory().service_identity();
    if (!identity.ready) {
        reply.error = "Community backend is not connected.";
        return reply;
    }

    json::Value request = json::Value::object();
    request.set("token", identity.serviceToken);
    request.set("steam", std::to_string(identity.steamId64));
    request.set("ptoken", identity.identityToken);
    request.set("p", params.is_object() ? params : json::Value::object());
    const std::string body = request.serialize();

    std::string responseBody;
    if (identity.hostsLocally) {
        // This machine is the host: same handler the route reaches, no socket.
        const TeamHttpReply local = host_.team().handle(action, body);
        reply.status = local.status == 404 ? 404 : 200;
        responseBody = local.body;
    } else {
        CoordinatorSettings settings;
        settings.coordinatorUrl = identity.serviceUrl;
        const CoordinatorApiClient client(settings);
        const CoordinatorApiResult<std::string> result = client.post("/v1/team/" + action, body, 8000);
        if (!result.ok) {
            // The transport keeps only the status line of a non-2xx answer,
            // which is enough to recognise the gate.
            if (result.errorMessage.find("HTTP 404") != std::string::npos) {
                reply.status = 404;
                reply.error = "Team mode is not available.";
                return reply;
            }
            reply.error = result.errorMessage.empty() ? "transport error" : result.errorMessage;
            return reply;
        }
        reply.status = 200;
        responseBody = result.data;
    }

    if (reply.status == 404) {
        reply.error = "Team mode is not available.";
        return reply;
    }
    std::string parseError;
    reply.result = json::parse(responseBody, parseError);
    if (!parseError.empty() || !reply.result.is_object()) {
        reply.error = "The host's answer could not be read.";
        return reply;
    }
    reply.ok = reply.result["ok"].as_bool(false);
    if (!reply.ok) {
        reply.error = reply.result["error"].as_string_or("the host refused the request");
    }
    return reply;
}

}  // namespace cs
