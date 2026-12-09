/*  Copyright (C) 2026 cpp-components project
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the Apache License Version 2.0.
 */

#include "cppc/https_client/https_client.h"

#include <gtest/gtest.h>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/ssl.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace {

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
namespace ssl = net::ssl;
using Tcp = net::ip::tcp;
using SslStream = ssl::stream<beast::tcp_stream>;
using Request = http::request<http::string_body>;
using Response = http::response<http::string_body>;

using cppc::https_client::HttpHeader;
using cppc::https_client::HttpMethod;
using cppc::https_client::HttpResponse;
using cppc::https_client::HttpsClient;

constexpr auto timeout = std::chrono::milliseconds { 5000 };

// OpenSSL finishes its global setup on the first SSL context. Do that on the calling thread,
// before the server thread starts, so the setup happens-before later SSL use on both threads.
std::shared_ptr<ssl::context> make_server_ssl_context()
{
    auto ssl_context = std::make_shared<ssl::context>(ssl::context::tlsv12_server);
    ssl_context->use_certificate_chain_file(TEST_CERT_DIR "/test-cert.pem");
    ssl_context->use_private_key_file(TEST_CERT_DIR "/test-key.pem",
        ssl::context::file_format::pem);
    return ssl_context;
}

// A server thread joined on destruction, so it has ended, and freed its per-thread OpenSSL state,
// before the test does.
class TestServer {
public:
    TestServer(std::string port, std::thread thread) :
        port(std::move(port)), thread(std::move(thread))
    {
    }

    ~TestServer()
    {
        if (thread.joinable()) {
            thread.join();
        }
    }

    TestServer(const TestServer &) = delete;
    TestServer(TestServer &&) = default;
    TestServer &operator=(const TestServer &) = delete;
    TestServer &operator=(TestServer &&) = delete;

    std::string port;

private:
    std::thread thread;
};

// Accepts one connection and answers request_count requests on it with handler, then closes it.
// A second connection is never served.
TestServer start_https_server(std::function<void(const Request &, Response &)> handler,
    size_t request_count = 1)
{
    auto ioc = std::make_shared<net::io_context>();
    auto acceptor = std::make_shared<Tcp::acceptor>(*ioc, Tcp::endpoint(Tcp::v4(), 0));
    auto port = std::to_string(acceptor->local_endpoint().port());
    auto ssl_context = make_server_ssl_context();

    std::thread thread([ioc, acceptor, ssl_context, handler = std::move(handler), request_count]() {
        Tcp::socket socket(*ioc);
        boost::system::error_code ec;
        acceptor->accept(socket, ec);
        if (ec) {
            return;
        }
        SslStream stream(beast::tcp_stream(std::move(socket)), *ssl_context);
        // Bounds the wait for a client that stops early, such as after a failed assertion, so
        // that joining the server cannot hang.
        beast::get_lowest_layer(stream).expires_after(timeout);
        stream.handshake(ssl::stream_base::server, ec);
        if (ec) {
            return;
        }
        beast::flat_buffer buffer;
        for (size_t served = 1; served <= request_count; ++served) {
            Request request;
            beast::get_lowest_layer(stream).expires_after(timeout);
            http::read(stream, buffer, request, ec);
            if (ec) {
                return;
            }
            Response response { http::status::ok, request.version() };
            response.keep_alive(served < request_count);
            handler(request, response);
            response.prepare_payload();
            http::write(stream, response, ec);
            if (ec) {
                return;
            }
        }
        stream.shutdown(ec);
    });

    return TestServer(std::move(port), std::move(thread));
}

// Accepts one TCP connection and never answers, so the client waits until its timeout.
TestServer start_silent_server()
{
    auto ioc = std::make_shared<net::io_context>();
    auto acceptor = std::make_shared<Tcp::acceptor>(*ioc, Tcp::endpoint(Tcp::v4(), 0));
    auto port = std::to_string(acceptor->local_endpoint().port());

    std::thread thread([ioc, acceptor]() {
        Tcp::socket socket(*ioc);
        boost::system::error_code ec;
        acceptor->accept(socket, ec);
        if (ec) {
            return;
        }
        // Returns once the client gives up and closes the connection.
        std::array<char, 4096> buffer {};
        while (!ec) {
            socket.read_some(net::buffer(buffer), ec);
        }
    });

    return TestServer(std::move(port), std::move(thread));
}

std::string closed_port()
{
    net::io_context ioc;
    Tcp::acceptor acceptor(ioc, Tcp::endpoint(Tcp::v4(), 0));
    const auto port = std::to_string(acceptor.local_endpoint().port());
    acceptor.close();
    return port;
}

std::string find_header(const HttpResponse &response, std::string_view name)
{
    const auto header = std::ranges::find_if(response.headers,
        [name](const HttpHeader &entry) { return entry.name == name; });
    return header == response.headers.end() ? std::string {} : header->value;
}

class HttpsClientTest : public testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_FALSE(client.set_ca_certificate(TEST_CERT_DIR "/test-cert.pem"));
    }

    HttpsClient client;
};

} // namespace

TEST_F(HttpsClientTest, GetReturnsStatusBodyAndHeaders)
{
    const auto server = start_https_server([](const Request &request, Response &response) {
        EXPECT_EQ(request.method(), http::verb::get);
        EXPECT_EQ(request.target(), "/api/info?symbol=BTCUSDT");
        EXPECT_TRUE(request.body().empty());
        response.set("X-Used-Weight", "  20 ");
        response.body() = "hello";
    });

    HttpResponse response;
    ASSERT_FALSE(
        client.get("localhost", server.port, "/api/info?symbol=BTCUSDT", timeout, response));
    EXPECT_EQ(response.status_code, 200U);
    EXPECT_EQ(response.body, "hello");
    EXPECT_EQ(find_header(response, "X-Used-Weight"), "20");
    EXPECT_EQ(find_header(response, "Content-Length"), "5");
}

TEST_F(HttpsClientTest, PostSendsBodyAndHeaders)
{
    const auto server = start_https_server([](const Request &request, Response &response) {
        EXPECT_EQ(request.method(), http::verb::post);
        EXPECT_EQ(request.body(), R"({"side":"buy"})");
        EXPECT_EQ(request["X-Api-Key"], "key");
        EXPECT_EQ(request[http::field::content_type], "application/json");
        response.body() = "created";
    });

    const std::array<HttpHeader, 2> headers = {
        HttpHeader { "X-Api-Key",    "key"              },
         HttpHeader { "Content-Type", "application/json" }
    };
    HttpResponse response;
    ASSERT_FALSE(client.request(HttpMethod::post, "localhost", server.port, "/order",
        R"({"side":"buy"})", headers, timeout, response));
    EXPECT_EQ(response.status_code, 200U);
    EXPECT_EQ(response.body, "created");
}

// Every request reuses the one connection the server accepts, so this also shows that options of
// one method do not leak into the next.
TEST_F(HttpsClientTest, RequestSupportsEveryMethodOnOneConnection)
{
    // Serves one request per case below.
    const auto server = start_https_server(
        [](const Request &request, Response &response) {
            // A HEAD response has no body, or its bytes would be read as the next response.
            if (request.method() != http::verb::head) {
                response.body() = std::string(request.method_string()) + " " + request.body();
            }
        },
        7);

    struct Case {
        HttpMethod method;
        std::string body;
        std::string expected;
    };
    const std::array<Case, 7> cases = {
        Case { HttpMethod::put,   "p", "PUT p"    },
         Case { HttpMethod::head,  "",  ""         },
        Case { HttpMethod::get,   "",  "GET "     },
         Case { HttpMethod::patch, "x", "PATCH x"  },
        Case { HttpMethod::del,   "",  "DELETE "  },
         Case { HttpMethod::del,   "d", "DELETE d" },
        Case { HttpMethod::get,   "",  "GET "     }
    };
    for (const auto &test_case : cases) {
        HttpResponse response;
        ASSERT_FALSE(client.request(test_case.method, "localhost", server.port, "/", test_case.body,
            {}, timeout, response))
            << test_case.expected;
        EXPECT_EQ(response.status_code, 200U) << test_case.expected;
        EXPECT_EQ(response.body, test_case.expected);
    }
}

TEST_F(HttpsClientTest, ErrorStatusIsReturnedAsResponse)
{
    const auto server = start_https_server([](const Request &, Response &response) {
        response.result(http::status::bad_request);
        response.body() = R"({"code":-1121})";
    });

    HttpResponse response;
    ASSERT_FALSE(client.get("localhost", server.port, "/", timeout, response));
    EXPECT_EQ(response.status_code, 400U);
    EXPECT_EQ(response.body, R"({"code":-1121})");
}

TEST_F(HttpsClientTest, CompressedResponseIsDecoded)
{
    const auto server = start_https_server([](const Request &request, Response &response) {
        EXPECT_NE(request[http::field::accept_encoding].find("gzip"), std::string_view::npos);
        // gzip of "compressed body".
        constexpr std::array<uint8_t, 35> gzip = { 0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x02, 0xff, 0x4b, 0xce, 0xcf, 0x2d, 0x28, 0x4a, 0x2d, 0x2e, 0x4e, 0x4d, 0x51, 0x48,
            0xca, 0x4f, 0xa9, 0x04, 0x00, 0xb7, 0xb4, 0xfb, 0x38, 0x0f, 0x00, 0x00, 0x00 };
        response.set(http::field::content_encoding, "gzip");
        response.body().assign(gzip.begin(), gzip.end());
    });

    HttpResponse response;
    ASSERT_FALSE(client.get("localhost", server.port, "/", timeout, response));
    EXPECT_EQ(response.body, "compressed body");
}

TEST_F(HttpsClientTest, ResponseIsClearedOnError)
{
    HttpResponse response;
    response.status_code = 200;
    response.body = "stale";
    response.headers.push_back(HttpHeader { "Stale", "1" });

    EXPECT_EQ(client.get("127.0.0.1", closed_port(), "/", timeout, response),
        std::make_error_code(std::errc::connection_refused));
    EXPECT_EQ(response.status_code, 0U);
    EXPECT_TRUE(response.body.empty());
    EXPECT_TRUE(response.headers.empty());
}

TEST_F(HttpsClientTest, UnknownHostIsReported)
{
    HttpResponse response;
    EXPECT_EQ(client.get("nonexistent.invalid", "443", "/", timeout, response),
        std::make_error_code(std::errc::host_unreachable));
}

TEST_F(HttpsClientTest, SilentServerTimesOut)
{
    const auto server = start_silent_server();

    HttpResponse response;
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(
        client.get("localhost", server.port, "/", std::chrono::milliseconds { 200 }, response),
        std::make_error_code(std::errc::timed_out));
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds { 3 });
}

TEST_F(HttpsClientTest, UnknownMethodIsInvalid)
{
    // An invalid value on purpose.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknown = static_cast<HttpMethod>(99);
    HttpResponse response;
    EXPECT_EQ(client.request(unknown, "localhost", "443", "/", {}, {}, timeout, response),
        std::make_error_code(std::errc::invalid_argument));
}

TEST(HttpsClientCertificateTest, UntrustedCertificateIsRejected)
{
    const auto server = start_https_server([](const Request &, Response &) {});
    HttpsClient client;

    HttpResponse response;
    EXPECT_EQ(client.get("localhost", server.port, "/", timeout, response),
        std::make_error_code(std::errc::permission_denied));
}

TEST(HttpsClientCertificateTest, MissingCertificateFileIsReported)
{
    HttpsClient client;
    EXPECT_EQ(client.set_ca_certificate(TEST_CERT_DIR "/missing.pem"),
        std::make_error_code(std::errc::no_such_file_or_directory));
}

TEST(HttpsClientCertificateTest, EmptyCertificateFileIsIgnored)
{
    HttpsClient client;
    EXPECT_FALSE(client.set_ca_certificate(""));
}
