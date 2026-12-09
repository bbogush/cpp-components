/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#include "cppc/https_client/https_client.h"

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace cppc::https_client {

namespace {

void ensure_curl_global_init()
{
    static std::once_flag once;
    std::call_once(once, []() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        static const auto cleanup = std::shared_ptr<void>(nullptr,
            [](void *) { curl_global_cleanup(); });
        (void)cleanup;
    });
}

using Slist =
    std::unique_ptr<curl_slist, decltype([](curl_slist *list) { curl_slist_free_all(list); })>;

std::string_view trim(std::string_view text)
{
    constexpr std::string_view whitespace = " \t\r\n";
    const auto begin = text.find_first_not_of(whitespace);
    if (begin == std::string_view::npos) {
        return {};
    }
    const auto end = text.find_last_not_of(whitespace);
    return text.substr(begin, end - begin + 1);
}

} // namespace

HttpsClient::HttpsClient()
{
    ensure_curl_global_init();
    curl = curl_easy_init();
    if (curl == nullptr) {
        return;
    }
    // Timeouts must not use signals, which are process-wide.
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
    // Empty offers every encoding curl can decode.
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &HttpsClient::write_body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, &HttpsClient::write_header);
}

HttpsClient::~HttpsClient()
{
    if (curl != nullptr) {
        curl_easy_cleanup(curl);
    }
}

std::error_code HttpsClient::set_ca_certificate(const std::string &ca_certificate_file)
{
    if (ca_certificate_file.empty()) {
        return {};
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(ca_certificate_file, ec)) {
        return std::make_error_code(std::errc::no_such_file_or_directory);
    }
    if (curl == nullptr) {
        return std::make_error_code(std::errc::not_enough_memory);
    }
    curl_easy_setopt(curl, CURLOPT_CAINFO, ca_certificate_file.c_str());
    return {};
}

std::error_code HttpsClient::get(std::string_view host, std::string_view port,
    std::string_view target, std::chrono::milliseconds timeout, HttpResponse &response)
{
    return request(HttpMethod::get, host, port, target, {}, {}, timeout, response);
}

std::error_code HttpsClient::post(std::string_view host, std::string_view port,
    std::string_view target, std::string_view body, std::chrono::milliseconds timeout,
    HttpResponse &response)
{
    return request(HttpMethod::post, host, port, target, body, {}, timeout, response);
}

std::error_code HttpsClient::request(HttpMethod method, std::string_view host,
    std::string_view port, std::string_view target, std::string_view body,
    std::span<const HttpHeader> headers, std::chrono::milliseconds timeout, HttpResponse &response)
{
    response = {};
    if (curl == nullptr) {
        return std::make_error_code(std::errc::not_enough_memory);
    }

    // HTTPGET also resets NOBODY and the request body, so every request starts as a plain GET.
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, nullptr);
    const auto set_body = [this, body]() {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
    };
    switch (method) {
    case HttpMethod::get:
        break;
    case HttpMethod::head:
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
        break;
    case HttpMethod::post:
        set_body();
        break;
    case HttpMethod::put:
        set_body();
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
        break;
    case HttpMethod::patch:
        set_body();
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PATCH");
        break;
    case HttpMethod::del:
        if (!body.empty()) {
            set_body();
        }
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "DELETE");
        break;
    default:
        return std::make_error_code(std::errc::invalid_argument);
    }

    Slist header_list;
    for (const auto &header : headers) {
        const auto line = header.name + ": " + header.value;
        curl_slist *appended = curl_slist_append(header_list.get(), line.c_str());
        if (appended == nullptr) {
            return std::make_error_code(std::errc::not_enough_memory);
        }
        static_cast<void>(header_list.release());
        header_list.reset(appended);
    }

    std::string url = "https://";
    url.append(host).append(":").append(port).append(target);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list.get());
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeout.count()));
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &response.headers);

    const CURLcode result = curl_easy_perform(curl);
    // The list is freed on return, so the handle must not keep pointing at it.
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, nullptr);
    if (result != CURLE_OK) {
        response = {};
        return from_curl_code(result);
    }

    long status_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_code);
    response.status_code = static_cast<unsigned>(status_code);
    return {};
}

size_t HttpsClient::write_body(char *data, size_t size, size_t count, void *user_data)
{
    const size_t bytes = size * count;
    static_cast<std::string *>(user_data)->append(data, bytes);
    return bytes;
}

size_t HttpsClient::write_header(char *data, size_t size, size_t count, void *user_data)
{
    const size_t bytes = size * count;
    auto &headers = *static_cast<std::vector<HttpHeader> *>(user_data);
    const std::string_view line(data, bytes);
    // A status line starts a new response, such as the final one after 100 Continue.
    if (line.starts_with("HTTP/")) {
        headers.clear();
        return bytes;
    }
    const auto colon = line.find(':');
    if (colon != std::string_view::npos) {
        headers.push_back(HttpHeader { std::string(trim(line.substr(0, colon))),
            std::string(trim(line.substr(colon + 1))) });
    }
    return bytes;
}

std::error_code HttpsClient::from_curl_code(CURLcode code)
{
    switch (code) {
    case CURLE_OK:
        return {};
    case CURLE_OPERATION_TIMEDOUT:
        return std::make_error_code(std::errc::timed_out);
    case CURLE_COULDNT_RESOLVE_HOST:
        return std::make_error_code(std::errc::host_unreachable);
    case CURLE_COULDNT_CONNECT:
        return std::make_error_code(std::errc::connection_refused);
    case CURLE_PEER_FAILED_VERIFICATION:
        return std::make_error_code(std::errc::permission_denied);
    case CURLE_OUT_OF_MEMORY:
        return std::make_error_code(std::errc::not_enough_memory);
    default:
        return std::make_error_code(std::errc::io_error);
    }
}

} // namespace cppc::https_client
