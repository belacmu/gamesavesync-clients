// A stand-in for the parts of the Google Drive and OAuth web APIs that the core uses, for tests.
#pragma once
#include "gss/adapters.hpp"

#include <map>
#include <set>
#include <vector>

namespace gss
{
    class FakeDrive : public Http
    {
        public:
            struct Node
            {
                std::string id, name, mime, data;
                std::string parent;
                bool trashed{false};
                int created{};
            };

            std::map<std::string, Node> nodes;
            std::set<std::string> valid_access;
            std::string refresh_token{"refresh-1"};
            bool refresh_revoked{false};
            int pending_polls{0};            // device flow answers "authorization_pending" this many times
            int fail_status{0};              // answer this status to the next fail_count API calls
            int fail_count{0};
            size_t page_size{1000};
            int api_calls{0};
            size_t largest_request_body{0};   // the biggest body any request carried
            size_t largest_response_body{0};  // and any answer: what a streaming client must keep small
            int resumable_sessions{0};        // resumable uploads started
            int range_reads{0};               // downloads answered with a part of the file
            int lose_answers{0};              // the next N upload chunks are taken, but the answer is a 503 (the client sends them again)
            int token_calls{0};
            std::string last_client_id;       // the client the latest token request came from
            struct Change { std::string name, parent; };
            std::vector<Change> change_log;  // what the change feed reports, oldest first
            /// An upload in progress: its pieces are collected here and the file only appears when all of them are in.
            struct Session { std::string id, node_id, name, parent, data; bool update{false}; };
            std::map<std::string, Session> sessions;

            HttpResponse perform(const HttpRequest &request) override;

            void expire_access() { valid_access.clear(); }
            int live_children(const std::string &parent) const;
            /// Adds a folder directly, for setting up odd states such as duplicates.
            std::string add_folder(const std::string &parent, const std::string &name);
            std::string find_id(const std::string &parent, const std::string &name) const;

        private:
            HttpResponse token(const std::string &body);
            HttpResponse api(const HttpRequest &request);
            std::string new_id();
            int m_nextId{1};
            int m_created{0};
            int m_tokenCounter{0};
    };
} // namespace gss
