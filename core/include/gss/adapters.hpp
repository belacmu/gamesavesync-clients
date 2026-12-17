// The four things the core needs from the outside world (plus a clock). Each platform implements these.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace gss
{
    // ---- 1. File access --------------------------------------------------------------------------------------
    struct FileEntry
    {
        std::string path;   // relative to the root, '/' separators
        uint64_t size{};
        int64_t mtime{};    // seconds since the Unix epoch, 0 if unknown
    };

    struct DirEntry
    {
        std::string name;
        bool is_dir{};
    };

    /// Where the pieces of a stream go. Returns false to stop the stream.
    using ByteSink = std::function<bool(const char *, size_t)>;

    /// Bytes in, transformed bytes out through a ByteSink, in fixed-size pieces. For files too big to hold whole.
    class ByteStream
    {
        public:
            virtual ~ByteStream() = default;
            virtual bool write(const char *data, size_t size) = 0;
            /// No more input. Flushes the rest to the sink. False if the data was incomplete or damaged.
            virtual bool finish() = 0;
    };

    /// A file being written piece by piece. Nothing is visible at the final path until commit().
    class FileWriter
    {
        public:
            virtual ~FileWriter() = default;
            virtual bool write(const char *data, size_t size) = 0;
            virtual bool commit() = 0;   // replace the real file (atomic where the platform allows)
            virtual void abort() = 0;    // throw the partial file away
    };

    /// A file being read piece by piece.
    class FileReader
    {
        public:
            virtual ~FileReader() = default;
            virtual uint64_t size() const = 0;
            /// Up to `size` bytes; 0 at the end (or on a read error).
            virtual size_t read(char *buffer, size_t size) = 0;
    };

    /// A temporary file that is added to at the end and read back from anywhere; it is gone when the object is.
    class Scratch
    {
        public:
            virtual ~Scratch() = default;
            virtual bool append(const char *data, size_t size) = 0;
            /// All `size` bytes from `offset` (which have been appended), or false.
            virtual bool read_at(uint64_t offset, char *out, size_t size) = 0;
    };

    /// A "root" is any place that behaves like a folder: an SD-card directory, a mounted Switch save, a desktop folder.
    class FileAccess
    {
        public:
            virtual ~FileAccess() = default;
            virtual bool exists(const std::string &root) = 0;
            virtual bool make_dirs(const std::string &root) = 0;
            /// Every regular file under root, recursively. Returns false if the root cannot be read.
            virtual bool list(const std::string &root, std::vector<FileEntry> &out) = 0;
            virtual bool read(const std::string &root, const std::string &path, std::string &out) = 0;
            /// Must be atomic: write a temporary file, then replace. Creates parent folders.
            virtual bool write(const std::string &root, const std::string &path, const std::string &data) = 0;
            virtual bool remove(const std::string &root, const std::string &path) = 0;
            /// Optional: write a file in pieces so it never has to be held whole. Null means the platform cannot, and the
            /// core falls back to write().
            /// Optional: read a file in pieces. Null means the platform cannot, and the core falls back to read().
            virtual std::unique_ptr<FileReader> begin_read(const std::string &root, const std::string &path) { (void)root; (void)path; return nullptr; }
            virtual std::unique_ptr<FileWriter> begin_write(const std::string &root, const std::string &path) { (void)root; (void)path; return nullptr; }
            /// A scratch file at root/path, for unpacking a save that is longer than unpack_memory(). Null means the platform cannot.
            virtual std::unique_ptr<Scratch> begin_scratch(const std::string &root, const std::string &path) { (void)root; (void)path; return nullptr; }
            /// How much of a compressed save's recent output may be held in memory while unpacking it (Carryover's compressor looks back up to 8 MiB). A program short of
            /// memory returns less and provides begin_scratch.
            virtual size_t unpack_memory() const { return 8u << 20; }
            /// Drop whatever the platform caches for a root and open it again, so a check reads what was really stored (a Switch save
            /// is unmounted and mounted again). The default does nothing.
            virtual void reopen(const std::string &root) { (void)root; }
            /// Called when the core is finished with a root for now. A Switch save is unmounted here, because a game cannot open its own
            /// save while another process holds it. The default does nothing.
            virtual void release(const std::string &root) { (void)root; }
            /// What is directly inside a folder (for a folder picker). Optional: the default says it cannot.
            virtual bool children(const std::string &dir, std::vector<DirEntry> &out) { (void)dir; out.clear(); return false; }
    };

    // ---- 2. HTTP ---------------------------------------------------------------------------------------------
    using Headers = std::vector<std::pair<std::string, std::string>>;

    struct HttpRequest
    {
        std::string method{"GET"};
        std::string url;
        Headers headers;
        std::string body;
    };

    struct HttpResponse
    {
        int status{};          // 0 means the request itself failed
        Headers headers;
        std::string body;
        std::string error;
    };

    class Http
    {
        public:
            virtual ~Http() = default;
            virtual HttpResponse perform(const HttpRequest &request) = 0;
    };

    // ---- 3. Secret store -------------------------------------------------------------------------------------
    class SecretStore
    {
        public:
            virtual ~SecretStore() = default;
            virtual bool get(const std::string &key, std::string &out) = 0;
            virtual bool set(const std::string &key, const std::string &value) = 0;
            virtual void erase(const std::string &key) = 0;
    };

    // ---- 4. User interface (messages only; decisions come back through the sync steps, see sync.hpp) ----------
    enum class Level { Info, Warning, Error };

    class Ui
    {
        public:
            virtual ~Ui() = default;
            virtual void message(Level level, const std::string &text) = 0;
            virtual void progress(const std::string &what, uint64_t done, uint64_t total) { (void)what; (void)done; (void)total; }
    };

    // ---- 5. Compression (only needed by recipes that convert between formats) ---------------------------------
    /// zlib streams, the format the Switch version of Stardew Valley uses for its farm file.
    class Codec
    {
        public:
            virtual ~Codec() = default;
            virtual bool inflate(const std::string &zlibData, std::string &out) = 0;
            virtual bool deflate(const std::string &data, std::string &zlibOut) = 0;
            /// Optional streaming versions (fixed memory). Null means not supported; the core then uses the whole-buffer calls.
            virtual std::unique_ptr<ByteStream> inflate_stream(ByteSink out) { (void)out; return nullptr; }
            virtual std::unique_ptr<ByteStream> deflate_stream(ByteSink out) { (void)out; return nullptr; }
            /// Optional: inflate a raw deflate stream (no zlib header or checksum), the way a zip file stores a compressed entry. Null means not supported.
            virtual std::unique_ptr<ByteStream> inflate_raw_stream(ByteSink out) { (void)out; return nullptr; }
    };

    // ---- time ------------------------------------------------------------------------------------------------
    class Clock
    {
        public:
            virtual ~Clock() = default;
            virtual double now() = 0;                 // seconds since the Unix epoch
            virtual std::string stamp() = 0;          // "YYYYmmdd-HHMMSS-mmm", must differ on every call
            virtual void sleep(double seconds) { (void)seconds; }   // used for retry back-off
    };
} // namespace gss
