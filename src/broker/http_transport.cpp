#include "fulcrum/broker/http_transport.hpp"

namespace fulcrum::broker {

std::string describe(const HttpRequest& request) {
    std::string out = request.method + " " + request.url;
    for (const auto& [name, value] : request.headers) {
        (void)value;
        out += " [" + name + ": <redacted>]";
    }
    if (!request.body.empty()) out += " body=" + request.body;
    return out;
}

} // namespace fulcrum::broker
