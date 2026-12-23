// The cloud as the core sees it: a tree of folders and files addressed by '/' paths. Google Drive, a plain folder
// (NAS, Syncthing, a mounted drive), or anything else implements this.
#pragma once
#include "gss/adapters.hpp"

#include <memory>
#include <functional>
#include <string>
#include <vector>

namespace gss
{
    enum class Result { Ok, NotFound, Error };

    struct CloudEntry
    {
        std::string name;
        bool is_dir{};
        uint64_t size{};    // of a file; 0 where the cloud does not say
        double mtime{};     // when it was last changed, in seconds since the epoch; 0 where the cloud does not say
    };

    /// A FileReader over a string (what a cloud that cannot stream gives back).
    class StringReader : public FileReader
    {
        public:
            explicit StringReader(std::string data) : m_data(std::move(data)) {}
            uint64_t size() const override { return m_data.size(); }
            size_t read(char *buffer, size_t size) override;

        private:
            std::string m_data;
            size_t m_pos{0};
    };

    class Cloud
    {
        public:
            virtual ~Cloud() = default;
            /// Immediate children of a folder. NotFound if the folder does not exist.
            virtual Result list(const std::string &dir, std::vector<CloudEntry> &out) = 0;
            virtual Result read(const std::string &path, std::string &out) = 0;
            /// Creates parent folders as needed and replaces an existing file.
            virtual bool write(const std::string &path, const std::string &data) = 0;
            /// Removes a file or a whole folder. Succeeds if it is already gone.
            virtual bool remove(const std::string &path) = 0;
            virtual std::string last_error() const { return {}; }

            /// Reads a file in pieces, so a big file never has to be held whole. The default reads it whole with read() and hands it out in pieces; a cloud that can
            /// really stream (a folder on a card, Drive with range requests) overrides this.
            virtual Result open_read(const std::string &path, std::unique_ptr<FileReader> &out);
            /// Writes a file in pieces. Nothing is visible at the path until commit() (and abort() leaves the old file as it was). The default collects the pieces and
            /// writes them with write() at commit; a cloud that can stream (resumable uploads) overrides this.
            virtual std::unique_ptr<FileWriter> begin_write(const std::string &path);

            /// Set when this device does not share the game library (Carryover's "Library sharing", off): the list of games is kept here instead of in the cloud's
            /// library.json, which is then only read once, to start from. The saves are not affected.
            struct OwnLibrary
            {
                std::function<Result(std::string &)> read;
                std::function<bool(const std::string &)> write;
            };
            std::shared_ptr<OwnLibrary> own_library;
    };

    /// A cloud that is just a folder reachable through a FileAccess root.
    class FolderCloud : public Cloud
    {
        public:
            FolderCloud(FileAccess &files, std::string root) : m_files(files), m_root(std::move(root)) {}
            Result list(const std::string &dir, std::vector<CloudEntry> &out) override;
            Result read(const std::string &path, std::string &out) override;
            bool write(const std::string &path, const std::string &data) override;
            bool remove(const std::string &path) override;
            Result open_read(const std::string &path, std::unique_ptr<FileReader> &out) override;
            std::unique_ptr<FileWriter> begin_write(const std::string &path) override;

        private:
            FileAccess &m_files;
            std::string m_root;
    };
} // namespace gss
