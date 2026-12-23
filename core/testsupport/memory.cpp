#include "memory.hpp"

#include <algorithm>
#include <cstdio>

namespace gss
{
    bool MemoryFiles::exists(const std::string &root)
    {
        std::lock_guard<std::recursive_mutex> guard(lock);
        if (roots.count(root) || data.count(root)) { return true; }   // a folder or, as on a real disk, a file
        const std::string prefix = root + "/";
        for (const auto &[key, value] : data)
        {
            if (key.compare(0, prefix.size(), prefix) == 0) { return true; }
        }
        return false;
    }

    bool MemoryFiles::list(const std::string &root, std::vector<FileEntry> &out)
    {
        std::lock_guard<std::recursive_mutex> guard(lock);
        out.clear();
        const std::string prefix = root + "/";
        for (const auto &[key, value] : data)
        {
            if (key.compare(0, prefix.size(), prefix) != 0) { continue; }
            auto m = mtimes.find(key);
            out.push_back({key.substr(prefix.size()), value.size(), m == mtimes.end() ? 1'700'000'000 : m->second});
        }
        return true;
    }

    bool MemoryFiles::read(const std::string &root, const std::string &path, std::string &out)
    {
        std::lock_guard<std::recursive_mutex> guard(lock);
        auto found = data.find(root + "/" + path);
        if (found == data.end() || unreadable.count(found->first)) { return false; }
        ++reads;
        ++reads_by_root[root];
        out = found->second;
        return true;
    }

    namespace
    {
        class MemoryReader : public FileReader
        {
            public:
                explicit MemoryReader(std::string data) : m_data(std::move(data)) {}
                uint64_t size() const override { return m_data.size(); }
                size_t read(char *buffer, size_t size) override
                {
                    const size_t got = std::min(size, m_data.size() - m_pos);
                    std::copy(m_data.data() + m_pos, m_data.data() + m_pos + got, buffer);
                    m_pos += got;
                    return got;
                }

            private:
                std::string m_data;
                size_t m_pos{0};
        };
    } // namespace

    namespace
    {
        // Pieces are collected and written through write() at commit, so a test that makes writes fail or counts them sees them.
        class MemoryWriter : public FileWriter
        {
            public:
                MemoryWriter(MemoryFiles &files, std::string root, std::string path) : m_files(files), m_root(std::move(root)), m_path(std::move(path)) {}
                bool write(const char *data, size_t size) override { m_data.append(data, size); return true; }
                bool commit() override { return m_files.write(m_root, m_path, m_data); }
                void abort() override { m_data.clear(); }

            private:
                MemoryFiles &m_files;
                std::string m_root, m_path, m_data;
        };
    } // namespace

    std::unique_ptr<FileWriter> MemoryFiles::begin_write(const std::string &root, const std::string &path) { return std::make_unique<MemoryWriter>(*this, root, path); }

    std::unique_ptr<FileReader> MemoryFiles::begin_read(const std::string &root, const std::string &path)
    {
        std::lock_guard<std::recursive_mutex> guard(lock);
        auto found = data.find(root + "/" + path);
        if (found == data.end()) { return nullptr; }
        ++reads;
        ++reads_by_root[root];
        return std::make_unique<MemoryReader>(found->second);
    }

    bool MemoryFiles::write(const std::string &root, const std::string &path, const std::string &contents)
    {
        std::lock_guard<std::recursive_mutex> guard(lock);
        if (fail_writes) { return false; }
        if (writes_until_failure == 0) { return false; }
        if (writes_until_failure > 0) { --writes_until_failure; }
        roots.insert(root);
        data[root + "/" + path] = contents;
        mtimes[root + "/" + path] = ++clock;
        return true;
    }

    bool MemoryFiles::children(const std::string &dir, std::vector<DirEntry> &out)
    {
        std::lock_guard<std::recursive_mutex> guard(lock);
        out.clear();
        const std::string prefix = dir.empty() || dir.back() == '/' ? dir : dir + "/";
        std::set<std::string> dirs, files;
        for (const auto &[key, value] : data)
        {
            if (key.compare(0, prefix.size(), prefix) != 0) { continue; }
            const std::string rest = key.substr(prefix.size());
            const size_t slash     = rest.find('/');
            if (slash == std::string::npos) { files.insert(rest); } else { dirs.insert(rest.substr(0, slash)); }
        }
        for (const std::string &root : roots)
        {
            if (root.compare(0, prefix.size(), prefix) == 0 && root.size() > prefix.size())
            {
                const std::string rest = root.substr(prefix.size());
                dirs.insert(rest.substr(0, rest.find('/')));
            }
        }
        for (const std::string &name : dirs) { out.push_back({name, true}); }
        for (const std::string &name : files) { out.push_back({name, false}); }
        return true;
    }

    bool MemoryFiles::remove(const std::string &root, const std::string &path) { std::lock_guard<std::recursive_mutex> guard(lock); return data.erase(root + "/" + path) > 0; }

    std::string FakeClock::stamp()
    {
        char buffer[48];
        std::snprintf(buffer, sizeof(buffer), "20261024-120000-%03d", counter++);
        return buffer;
    }
} // namespace gss
