#include "fakedrive.hpp"

#include "gss/json.hpp"
#include "gss/util.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace gss
{
    namespace
    {
        HttpResponse reply(int status, const std::string &body)
        {
            HttpResponse response;
            response.status = status;
            response.body   = body;
            return response;
        }

        std::string header_of(const HttpRequest &request, const std::string &wanted)
        {
            for (const auto &[name, value] : request.headers)
            {
                if (name.size() != wanted.size()) { continue; }
                bool same = true;
                for (size_t i = 0; i < name.size(); ++i) { if (std::tolower(static_cast<unsigned char>(name[i])) != std::tolower(static_cast<unsigned char>(wanted[i]))) { same = false; break; } }
                if (same) { return value; }
            }
            return {};
        }

        std::map<std::string, std::string> parse_query(const std::string &query)
        {
            std::map<std::string, std::string> out;
            for (const std::string &pair : split(query, '&'))
            {
                const size_t eq = pair.find('=');
                if (eq == std::string::npos) { continue; }
                out[url_decode(pair.substr(0, eq))] = url_decode(pair.substr(eq + 1));
            }
            return out;
        }
    } // namespace

    std::string FakeDrive::new_id() { return "id" + std::to_string(m_nextId++); }

    std::string FakeDrive::add_folder(const std::string &parent, const std::string &name)
    {
        Node node{new_id(), name, "application/vnd.google-apps.folder", "", parent, false, m_created++};
        const std::string id = node.id;
        nodes[id]            = node;
        return id;
    }

    std::string FakeDrive::find_id(const std::string &parent, const std::string &name) const
    {
        for (const auto &[id, node] : nodes)
        {
            if (node.parent == parent && node.name == name && !node.trashed) { return id; }
        }
        return {};
    }

    int FakeDrive::live_children(const std::string &parent) const
    {
        int n = 0;
        for (const auto &[id, node] : nodes) { if (node.parent == parent && !node.trashed) { ++n; } }
        return n;
    }

    HttpResponse FakeDrive::perform(const HttpRequest &request)
    {
        if (request.url.compare(0, 31, "https://oauth2.googleapis.com/t") == 0 || request.url.find("/device/code") != std::string::npos)
        {
            ++token_calls;
            if (request.url.find("/device/code") != std::string::npos)
            {
                return reply(200, R"({"device_code":"dev-1","user_code":"ABC-DEF","verification_url":"https://www.google.com/device","expires_in":1800,"interval":5})");
            }
            return token(request.body);
        }
        HttpResponse response = api(request);
        if (lose_answers > 0 && request.method == "PUT" && request.url.find("/upload/drive/v3/session/") != std::string::npos && response.status < 400) { --lose_answers; response = reply(503, ""); }
        largest_request_body  = std::max(largest_request_body, request.body.size());
        largest_response_body = std::max(largest_response_body, response.body.size());
        return response;
    }

    HttpResponse FakeDrive::token(const std::string &body)
    {
        const auto form = parse_query(body);
        if (form.count("client_id")) { last_client_id = form.at("client_id"); }
        auto issue      = [&]() { const std::string access = "access-" + std::to_string(++m_tokenCounter); valid_access.insert(access); return access; };
        if (form.at("grant_type") == "refresh_token")
        {
            if (refresh_revoked || form.at("refresh_token") != refresh_token) { return reply(400, R"({"error":"invalid_grant","error_description":"Token has been expired or revoked."})"); }
            return reply(200, "{\"access_token\":\"" + issue() + "\",\"expires_in\":3600}");
        }
        if (pending_polls > 0) { --pending_polls; return reply(428, R"({"error":"authorization_pending"})"); }
        return reply(200, "{\"access_token\":\"" + issue() + "\",\"refresh_token\":\"" + refresh_token + "\",\"expires_in\":3600}");
    }

    HttpResponse FakeDrive::api(const HttpRequest &request)
    {
        ++api_calls;
        std::string token;
        for (const auto &[name, value] : request.headers)
        {
            if (name == "Authorization" && value.compare(0, 7, "Bearer ") == 0) { token = value.substr(7); }
        }
        if (!valid_access.count(token)) { return reply(401, R"({"error":{"message":"Invalid Credentials"}})"); }
        if (fail_count > 0) { --fail_count; return reply(fail_status, R"({"error":{"message":"Rate Limit Exceeded","errors":[{"reason":"rateLimitExceeded"}]}})"); }

        const size_t qmark       = request.url.find('?');
        const std::string path   = request.url.substr(0, qmark);
        const auto query         = qmark == std::string::npos ? std::map<std::string, std::string>{} : parse_query(request.url.substr(qmark + 1));
        const std::string files  = "https://www.googleapis.com/drive/v3/files";
        const std::string upload = "https://www.googleapis.com/upload/drive/v3/files";

        if (request.method == "GET" && path == "https://www.googleapis.com/drive/v3/changes/startPageToken")
        {
            return reply(200, "{\"startPageToken\":\"" + std::to_string(change_log.size()) + "\"}");
        }
        if (request.method == "GET" && path == "https://www.googleapis.com/drive/v3/changes")
        {
            const size_t from = query.count("pageToken") ? static_cast<size_t>(std::stoul(query.at("pageToken"))) : 0;
            Json out = Json::object(), list = Json::array();
            for (size_t i = from; i < change_log.size(); ++i)
            {
                Json file = Json::object(), parents = Json::array(), item = Json::object();
                parents.push(change_log[i].parent);
                file.set("name", change_log[i].name).set("parents", parents);
                item.set("removed", false).set("file", file);
                list.push(item);
            }
            out.set("changes", list).set("newStartPageToken", std::to_string(change_log.size()));
            return reply(200, out.dump());
        }
        // list children
        if (request.method == "GET" && path == files)
        {
            const std::string q = query.at("q");                       // '<id>' in parents and trashed=false
            const std::string parent = q.substr(1, q.find('\'', 1) - 1);
            std::vector<const Node *> kids;
            for (const auto &[id, node] : nodes) { if (node.parent == parent && !node.trashed) { kids.push_back(&node); } }
            std::sort(kids.begin(), kids.end(), [](const Node *a, const Node *b) { return a->created < b->created; });
            const size_t start = query.count("pageToken") ? static_cast<size_t>(std::stoul(query.at("pageToken"))) : 0;
            Json out = Json::object(), list = Json::array();
            for (size_t i = start; i < kids.size() && i < start + page_size; ++i)
            {
                Json item = Json::object();
                item.set("id", kids[i]->id).set("name", kids[i]->name).set("mimeType", kids[i]->mime);
                if (query.at("fields").find("size,modifiedTime") != std::string::npos)
                {
                    char when[40]; std::snprintf(when, sizeof when, "2026-01-01T%02d:%02d:%02d.000Z", kids[i]->created / 3600 % 24, kids[i]->created / 60 % 60, kids[i]->created % 60);
                    item.set("size", std::to_string(kids[i]->data.size())).set("modifiedTime", when);
                }
                list.push(item);
            }
            out.set("files", list);
            if (start + page_size < kids.size()) { out.set("nextPageToken", std::to_string(start + page_size)); }
            return reply(200, out.dump());
        }
        // download (whole, or the part a Range header asks for)
        if (request.method == "GET" && path.compare(0, files.size() + 1, files + "/") == 0)
        {
            auto found = nodes.find(path.substr(files.size() + 1));
            if (found == nodes.end() || found->second.trashed) { return reply(404, R"({"error":{"message":"File not found"}})"); }
            const std::string range = header_of(request, "Range");
            if (range.compare(0, 6, "bytes=") == 0)
            {
                const std::string &data = found->second.data;
                const size_t dash = range.find('-');
                const unsigned long long a = std::strtoull(range.substr(6, dash - 6).c_str(), nullptr, 10);
                unsigned long long b = dash + 1 < range.size() ? std::strtoull(range.substr(dash + 1).c_str(), nullptr, 10) : data.size() - 1;
                if (data.empty() || a >= data.size()) { return reply(416, R"({"error":{"message":"Requested range not satisfiable"}})"); }
                if (b >= data.size()) { b = data.size() - 1; }
                HttpResponse part = reply(206, data.substr(a, b - a + 1));
                part.headers.push_back({"Content-Range", "bytes " + std::to_string(a) + "-" + std::to_string(b) + "/" + std::to_string(data.size())});
                ++range_reads;
                return part;
            }
            return reply(200, found->second.data);
        }
        // resumable upload: start a session (a new file, or new content for an existing one)
        const bool resumable = query.count("uploadType") && query.at("uploadType") == "resumable";
        if (resumable && (request.method == "POST" || request.method == "PATCH") && (path == upload || path.compare(0, upload.size() + 1, upload + "/") == 0))
        {
            Session session;
            session.id = "session" + std::to_string(m_nextId++);
            if (request.method == "PATCH")
            {
                session.node_id = path.substr(upload.size() + 1);
                auto found = nodes.find(session.node_id);
                if (found == nodes.end() || found->second.trashed) { return reply(404, R"({"error":{"message":"File not found"}})"); }
                session.update = true;
            }
            else
            {
                Json meta;
                Json::parse(request.body, meta);
                session.name = meta.get("name").str();
                session.parent = meta.get("parents").items().empty() ? "" : meta.get("parents").items()[0].str();
            }
            sessions[session.id] = session;
            ++resumable_sessions;
            HttpResponse started = reply(200, "");
            started.headers.push_back({"Location", "https://www.googleapis.com/upload/drive/v3/session/" + session.id});
            return started;
        }
        const std::string sessionBase = "https://www.googleapis.com/upload/drive/v3/session/";
        if (path.compare(0, sessionBase.size(), sessionBase) == 0)
        {
            auto found = sessions.find(path.substr(sessionBase.size()));
            if (found == sessions.end()) { return reply(404, R"({"error":{"message":"Upload session not found"}})"); }
            Session &session = found->second;
            if (request.method == "DELETE") { sessions.erase(found); return reply(499, ""); }
            if (request.method != "PUT") { return reply(400, R"({"error":{"message":"fake drive: unsupported session request"}})"); }
            // Content-Range: bytes a-b/total, bytes a-b/*, or bytes */total (a status check)
            const std::string range = header_of(request, "Content-Range");
            if (range.compare(0, 6, "bytes ") != 0) { return reply(400, R"({"error":{"message":"missing Content-Range"}})"); }
            const size_t slash = range.find('/');
            const std::string span = range.substr(6, slash - 6), totalText = range.substr(slash + 1);
            const bool totalKnown = totalText != "*";
            const unsigned long long total = totalKnown ? std::strtoull(totalText.c_str(), nullptr, 10) : 0;
            if (span != "*")
            {
                const size_t dash = span.find('-');
                const unsigned long long a = std::strtoull(span.substr(0, dash).c_str(), nullptr, 10);
                if (a > session.data.size()) { HttpResponse behind = reply(308, ""); if (!session.data.empty()) { behind.headers.push_back({"Range", "bytes=0-" + std::to_string(session.data.size() - 1)}); } return behind; }
                const size_t overlap = session.data.size() - static_cast<size_t>(a);   // a chunk sent again after a lost answer: what we have already is skipped
                if (overlap < request.body.size()) { session.data.append(request.body, overlap, std::string::npos); }
            }
            if (totalKnown && session.data.size() > total) { return reply(400, R"({"error":{"message":"more data than the total"}})"); }
            if (totalKnown && session.data.size() == total)
            {
                std::string id = session.node_id;
                if (session.update) { nodes[id].data = session.data; change_log.push_back({nodes[id].name, nodes[id].parent}); }
                else
                {
                    Node node{new_id(), session.name, "application/octet-stream", session.data, session.parent, false, m_created++};
                    id = node.id;
                    nodes[id] = node;
                    change_log.push_back({node.name, node.parent});
                }
                sessions.erase(found);
                return reply(200, "{\"id\":\"" + id + "\"}");
            }
            HttpResponse more = reply(308, "");
            if (!session.data.empty()) { more.headers.push_back({"Range", "bytes=0-" + std::to_string(session.data.size() - 1)}); }
            return more;
        }
        // create folder
        if (request.method == "POST" && path == files)
        {
            Json meta;
            Json::parse(request.body, meta);
            Node node{new_id(), meta.get("name").str(), meta.get("mimeType").str(), "", meta.get("parents").items().at(0).str(), false, m_created++};
            nodes[node.id] = node;
            change_log.push_back({node.name, node.parent});
            return reply(200, "{\"id\":\"" + node.id + "\"}");
        }
        // multipart create
        if (request.method == "POST" && path == upload)
        {
            std::string boundary;
            for (const auto &[name, value] : request.headers)
            {
                if (name == "Content-Type") { boundary = value.substr(value.find("boundary=") + 9); }
            }
            const std::string marker = "--" + boundary;
            const size_t metaStart   = request.body.find("\r\n\r\n") + 4;
            const size_t metaEnd     = request.body.find("\r\n" + marker, metaStart);
            Json meta;
            Json::parse(request.body.substr(metaStart, metaEnd - metaStart), meta);
            const size_t dataStart = request.body.find("\r\n\r\n", metaEnd) + 4;
            const size_t dataEnd   = request.body.rfind("\r\n" + marker + "--");
            Node node{new_id(), meta.get("name").str(), "application/octet-stream", request.body.substr(dataStart, dataEnd - dataStart),
                      meta.get("parents").items().at(0).str(), false, m_created++};
            nodes[node.id] = node;
            change_log.push_back({node.name, node.parent});
            return reply(200, "{\"id\":\"" + node.id + "\"}");
        }
        // media update
        if (request.method == "PATCH" && path.compare(0, upload.size() + 1, upload + "/") == 0)
        {
            auto found = nodes.find(path.substr(upload.size() + 1));
            if (found == nodes.end()) { return reply(404, R"({"error":{"message":"File not found"}})"); }
            found->second.data = request.body;
            change_log.push_back({found->second.name, found->second.parent});
            return reply(200, "{\"id\":\"" + found->first + "\"}");
        }
        // trash
        if (request.method == "PATCH" && path.compare(0, files.size() + 1, files + "/") == 0)
        {
            auto found = nodes.find(path.substr(files.size() + 1));
            if (found == nodes.end()) { return reply(404, R"({"error":{"message":"File not found"}})"); }
            found->second.trashed = true;
            change_log.push_back({found->second.name, found->second.parent});
            return reply(200, "{\"id\":\"" + found->first + "\"}");
        }
        return reply(400, R"({"error":{"message":"fake drive: unsupported request"}})");
    }
} // namespace gss
