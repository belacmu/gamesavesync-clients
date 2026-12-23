#include "gss/cloud.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace gss
{
    size_t StringReader::read(char *buffer, size_t size)
    {
        const size_t take = std::min(size, m_data.size() - m_pos);
        std::copy(m_data.data() + m_pos, m_data.data() + m_pos + take, buffer);
        m_pos += take;
        return take;
    }

    namespace
    {
        // The default writer: pieces are collected and written whole at commit().
        class BufferedCloudWriter : public FileWriter
        {
            public:
                BufferedCloudWriter(Cloud &cloud, std::string path) : m_cloud(cloud), m_path(std::move(path)) {}
                bool write(const char *data, size_t size) override { if (m_done) { return false; } m_data.append(data, size); return true; }
                bool commit() override { if (m_done) { return false; } m_done = true; return m_cloud.write(m_path, m_data); }
                void abort() override { m_done = true; m_data.clear(); }

            private:
                Cloud &m_cloud;
                std::string m_path;
                std::string m_data;
                bool m_done{false};
        };
    } // namespace

    Result Cloud::open_read(const std::string &path, std::unique_ptr<FileReader> &out)
    {
        std::string data;
        const Result result = read(path, data);
        if (result != Result::Ok) { out.reset(); return result; }
        out = std::make_unique<StringReader>(std::move(data));
        return Result::Ok;
    }

    std::unique_ptr<FileWriter> Cloud::begin_write(const std::string &path) { return std::make_unique<BufferedCloudWriter>(*this, path); }

    Result FolderCloud::open_read(const std::string &path, std::unique_ptr<FileReader> &out)
    {
        out.reset();
        if (!m_files.exists(m_root)) { return Result::NotFound; }
        std::vector<FileEntry> entries;
        if (!m_files.list(m_root, entries)) { return Result::Error; }
        bool found = false;
        for (const FileEntry &entry : entries) { if (entry.path == path) { found = true; break; } }
        if (!found) { return Result::NotFound; }
        out = m_files.begin_read(m_root, path);
        if (out) { return Result::Ok; }
        return Cloud::open_read(path, out);   // this storage cannot read in pieces
    }

    std::unique_ptr<FileWriter> FolderCloud::begin_write(const std::string &path)
    {
        if (std::unique_ptr<FileWriter> writer = m_files.begin_write(m_root, path)) { return writer; }
        return Cloud::begin_write(path);
    }

    Result FolderCloud::list(const std::string &dir, std::vector<CloudEntry> &out)
    {
        out.clear();
        std::vector<FileEntry> entries;
        if (!m_files.exists(m_root)) { return Result::NotFound; }
        if (!m_files.list(m_root, entries)) { return Result::Error; }

        const std::string prefix = dir.empty() ? std::string() : dir + "/";
        std::set<std::string> dirs;
        std::map<std::string, const FileEntry *> files;
        bool found = dir.empty();
        for (const FileEntry &entry : entries)
        {
            if (entry.path.compare(0, prefix.size(), prefix) != 0) { continue; }
            found = true;
            const std::string rest = entry.path.substr(prefix.size());
            const size_t slash     = rest.find('/');
            if (slash == std::string::npos) { files[rest] = &entry; }
            else { dirs.insert(rest.substr(0, slash)); }
        }
        if (!found) { return Result::NotFound; }
        for (const std::string &name : dirs) { out.push_back({name, true}); }
        for (const auto &[name, entry] : files) { out.push_back({name, false, entry->size, static_cast<double>(entry->mtime)}); }
        return Result::Ok;
    }

    Result FolderCloud::read(const std::string &path, std::string &out)
    {
        if (!m_files.exists(m_root)) { return Result::NotFound; }
        std::vector<FileEntry> entries;
        if (!m_files.list(m_root, entries)) { return Result::Error; }
        for (const FileEntry &entry : entries)
        {
            if (entry.path == path) { return m_files.read(m_root, path, out) ? Result::Ok : Result::Error; }
        }
        return Result::NotFound;
    }

    bool FolderCloud::write(const std::string &path, const std::string &data) { return m_files.write(m_root, path, data); }

    bool FolderCloud::remove(const std::string &path)
    {
        std::vector<FileEntry> entries;
        if (!m_files.exists(m_root)) { return true; }
        if (!m_files.list(m_root, entries)) { return false; }
        const std::string prefix = path + "/";
        bool ok = true;
        for (const FileEntry &entry : entries)
        {
            if (entry.path == path || entry.path.compare(0, prefix.size(), prefix) == 0) { ok = m_files.remove(m_root, entry.path) && ok; }
        }
        return ok;
    }
} // namespace gss
