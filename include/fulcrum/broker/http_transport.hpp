#pragma once

#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fulcrum::broker {

struct HttpRequest {
    std::string method; // "GET", "POST", "DELETE"
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
};

struct HttpResponse {
    long status = 0;
    std::string body;
};

// No response arrived (connection failure, timeout, lost reply). The
// request may or may not have reached the server, so a caller must treat
// whatever it asked for as possibly done.
class TransportError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Sends one HTTP request and returns the response, or throws
// TransportError. Tests swap in a fake; the real one uses libcurl.
class HttpTransport {
public:
    virtual ~HttpTransport() = default;
    virtual HttpResponse send(const HttpRequest& request) = 0;
};

// One line describing a request for logs and error messages. Header values
// are replaced by "<redacted>", so API keys never reach a log.
std::string describe(const HttpRequest& request);

} // namespace fulcrum::broker
