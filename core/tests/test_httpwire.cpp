#include "test.hpp"
#include "../../shells/common/httpwire.hpp"

using namespace gss;

namespace
{
    // Feeds `wire` to the reader `piece` bytes at a time.
    struct Source
    {
        std::string wire;
        size_t piece;
        size_t pos{0};
        bool operator()(std::string &into)
        {
            if (pos >= wire.size()) { return false; }
            const size_t take = std::min(piece, wire.size() - pos);
            into.append(wire, pos, take);
            pos += take;
            return true;
        }
    };

    bool read(const std::string &wire, size_t piece, HttpResponse &out, bool &mayRetry, bool &closeAfter)
    {
        Source source{wire, piece};
        return read_http_response([&source](std::string &into) { return source(into); }, out, mayRetry, closeAfter);
    }
}

void test_httpwire()
{
    const std::string json = "{\"ok\":true,\"n\":12345}";
    const std::string withLength = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(json.size()) + "\r\n\r\n" + json;
    const std::string chunked = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\n{\"ok\"\r\n10\r\n:true,\"n\":12345}\r\n0\r\n\r\n";
    const std::string untilClose = "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n" + json;

    for (size_t piece : {size_t(1), size_t(3), size_t(7), size_t(4096)})
    {
        HttpResponse r; bool retry = true, close = true;
        CHECK(read(withLength, piece, r, retry, close));
        CHECK_EQ(r.status, 200);
        CHECK_EQ(r.body, json);
        CHECK(!retry);
        CHECK(!close);

        HttpResponse c; 
        CHECK(read(chunked, piece, c, retry, close));
        CHECK_EQ(c.body, json);

        HttpResponse u;
        CHECK(read(untilClose, piece, u, retry, close));
        CHECK_EQ(u.body, json);
        CHECK(close);
    }

    // Header names are lower-cased for lookup; a 204 has no body; a 404 keeps its body.
    {
        HttpResponse r; bool retry, close;
        CHECK(read("HTTP/1.1 204 No Content\r\nX-Thing: a b\r\n\r\n", 5, r, retry, close));
        CHECK_EQ(r.status, 204);
        CHECK(r.body.empty());
        bool found = false;
        for (const auto &[name, value] : r.headers) { if (name == "x-thing" && value == "a b") { found = true; } }
        CHECK(found);
        HttpResponse n;
        CHECK(read("HTTP/1.1 404 Not Found\r\nContent-Length: 4\r\n\r\nnope", 2, n, retry, close));
        CHECK_EQ(n.status, 404);
        CHECK_EQ(n.body, std::string("nope"));
    }

    // Failures: nothing arrived (safe to retry on a fresh connection), or the response was cut short (not safe to retry).
    {
        HttpResponse r; bool retry = false, close;
        CHECK(!read("", 4, r, retry, close));
        CHECK(retry);
        HttpResponse t;
        CHECK(!read("HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\nshort", 4, t, retry, close));
        CHECK(!retry);
        HttpResponse k;
        CHECK(!read("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nab", 4, k, retry, close));
    }
}
