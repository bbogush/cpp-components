/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#ifndef CPPC_HTTPS_CLIENT_H
#define CPPC_HTTPS_CLIENT_H

#include <curl/curl.h>

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace cppc::https_client {

enum class HttpMethod : uint8_t {
    get,
    head,
    post,
    put,
    del,
    patch,
};

struct HttpHeader {
    std::string name;
    std::string value;
};

struct HttpResponse {
    unsigned status_code = 0;
    std::string body;
    std::vector<HttpHeader> headers;
};

// Blocking HTTPS client on a libcurl easy handle, for requests where running an executor costs more
// than the request. Keeps its connection and TLS session open between requests to the same host.
// Not thread-safe: use one object per thread.
class HttpsClient {
public:
    HttpsClient();
    ~HttpsClient();

    HttpsClient(const HttpsClient &) = delete;
    HttpsClient(HttpsClient &&) = delete;
    HttpsClient &operator=(const HttpsClient &) = delete;
    HttpsClient &operator=(HttpsClient &&) = delete;

    // Trusts only this file instead of the system CA bundle. Empty is ignored. Returns
    // std::errc::no_such_file_or_directory if the file does not exist.
    std::error_code set_ca_certificate(const std::string &ca_certificate_file);

    std::error_code get(std::string_view host, std::string_view port, std::string_view target,
        std::chrono::milliseconds timeout, HttpResponse &response);
    std::error_code post(std::string_view host, std::string_view port, std::string_view target,
        std::string_view body, std::chrono::milliseconds timeout, HttpResponse &response);

    // Blocks until the whole response is read or timeout expires. Every HTTP status is a
    // successful request: callers check response.status_code. Compressed responses are decoded.
    std::error_code request(HttpMethod method, std::string_view host, std::string_view port,
        std::string_view target, std::string_view body, std::span<const HttpHeader> headers,
        std::chrono::milliseconds timeout, HttpResponse &response);

private:
    static size_t write_body(char *data, size_t size, size_t count, void *user_data);
    static size_t write_header(char *data, size_t size, size_t count, void *user_data);
    static std::error_code from_curl_code(CURLcode code);

    CURL *curl = nullptr;
};

} // namespace cppc::https_client

#endif // CPPC_HTTPS_CLIENT_H
