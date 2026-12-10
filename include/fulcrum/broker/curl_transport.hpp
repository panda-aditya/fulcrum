#pragma once

#include "fulcrum/broker/http_transport.hpp"

namespace fulcrum::broker {

// HttpTransport over libcurl, with TLS peer verification on. Built only
// when CMake finds libcurl. One instance is not thread-safe.
class CurlTransport : public HttpTransport {
public:
    explicit CurlTransport(long timeout_ms = 10'000);
    ~CurlTransport() override;
    CurlTransport(const CurlTransport&) = delete;
    CurlTransport& operator=(const CurlTransport&) = delete;

    // Throws TransportError when no HTTP response arrives. The message is
    // curl's error text; it never includes header values.
    HttpResponse send(const HttpRequest& request) override;

private:
    void* handle_; // CURL*
    long timeout_ms_;
};

} // namespace fulcrum::broker
