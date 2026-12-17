// Reads one HTTP/1.1 response from any byte source (a TLS connection on the Switch, a fake in tests).
#pragma once
#include "gss/adapters.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <functional>
#include <string>

namespace gss
{
    inline std::string http_lower(std::string s)
    {
        for (char &c : s) { c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }
        return s;
    }

    /// `more` appends whatever bytes are available to its argument and returns false at the end of the stream or on an error.
    /// Returns false if the response could not be read; `mayRetry` is true when nothing at all had arrived.
    inline bool read_http_response(const std::function<bool(std::string &)> &more, HttpResponse &response, bool &mayRetry, bool &closeAfter, size_t maxBody = 32u * 1024u * 1024u)
    {
        mayRetry   = true;
        closeAfter = false;
        std::string buffer;
        size_t headerEnd = std::string::npos;
        while (headerEnd == std::string::npos)
        {
            if (!more(buffer)) { return false; }
            mayRetry  = false;   // something arrived, so the server did see the request
            headerEnd = buffer.find("\r\n\r\n");
            if (buffer.size() > 65536 && headerEnd == std::string::npos) { return false; }
        }
        const std::string head = buffer.substr(0, headerEnd);
        std::string body       = buffer.substr(headerEnd + 4);

        size_t lineEnd           = head.find("\r\n");
        const std::string status = head.substr(0, lineEnd);
        const size_t space       = status.find(' ');
        response.status          = space == std::string::npos ? 0 : std::atoi(status.c_str() + space + 1);
        bool chunked     = false;
        long long length = -1;
        while (lineEnd != std::string::npos)
        {
            const size_t next      = head.find("\r\n", lineEnd + 2);
            const std::string line = head.substr(lineEnd + 2, next == std::string::npos ? std::string::npos : next - lineEnd - 2);
            lineEnd                = next;
            const size_t colon     = line.find(':');
            if (colon == std::string::npos) { continue; }
            std::string name  = http_lower(line.substr(0, colon));
            std::string value = line.substr(colon + 1);
            while (!value.empty() && value.front() == ' ') { value.erase(value.begin()); }
            response.headers.push_back({name, value});
            if (name == "transfer-encoding" && http_lower(value).find("chunked") != std::string::npos) { chunked = true; }
            if (name == "content-length") { length = std::atoll(value.c_str()); }
            if (name == "connection" && http_lower(value).find("close") != std::string::npos) { closeAfter = true; }
        }

        if (response.status == 204 || response.status == 304 || (response.status >= 100 && response.status < 200)) { response.body.clear(); return true; }
        if (chunked)
        {
            std::string raw = std::move(body), out;
            size_t pos = 0;
            for (;;)
            {
                size_t eol;
                while ((eol = raw.find("\r\n", pos)) == std::string::npos) { if (!more(raw)) { return false; } }
                const size_t size = static_cast<size_t>(std::strtoull(raw.substr(pos, eol - pos).c_str(), nullptr, 16));
                pos = eol + 2;
                if (size == 0) { break; }
                while (raw.size() < pos + size + 2) { if (!more(raw)) { return false; } }
                out.append(raw, pos, size);
                if (out.size() > maxBody) { return false; }
                pos += size + 2;
                if (pos > 65536) { raw.erase(0, pos); pos = 0; }
            }
            response.body = std::move(out);
            return true;
        }
        if (length >= 0)
        {
            if (static_cast<size_t>(length) > maxBody) { return false; }
            while (body.size() < static_cast<size_t>(length)) { if (!more(body)) { return false; } }
            body.resize(static_cast<size_t>(length));
            response.body = std::move(body);
            return true;
        }
        while (more(body)) { if (body.size() > maxBody) { return false; } }   // no length: the body runs until the connection closes
        closeAfter    = true;
        response.body = std::move(body);
        return true;
    }
} // namespace gss
