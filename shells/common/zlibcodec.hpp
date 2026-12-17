// The compression adapter for the app shells: zlib, which every platform we target already has.
#pragma once
#include "gss/adapters.hpp"

#include <zlib.h>

namespace gss
{
    /// zlib inflate in fixed memory: the output goes to a sink in pieces of at most 8 KB.
    class ZInflateStream : public ByteStream
    {
        public:
            explicit ZInflateStream(ByteSink out, bool raw = false) : m_out(std::move(out)) { m_ok = (raw ? inflateInit2(&m_z, -15) : inflateInit(&m_z)) == Z_OK; }
            ~ZInflateStream() override { if (m_ok) { inflateEnd(&m_z); } }
            bool write(const char *data, size_t size) override
            {
                if (!m_ok) { return false; }
                m_z.next_in  = reinterpret_cast<Bytef *>(const_cast<char *>(data));
                m_z.avail_in = static_cast<uInt>(size);
                unsigned char buffer[8192];
                while (!m_ended && (m_z.avail_in > 0 || m_more))
                {
                    m_z.next_out  = buffer;
                    m_z.avail_out = sizeof(buffer);
                    const int code = ::inflate(&m_z, Z_NO_FLUSH);
                    if (code != Z_OK && code != Z_STREAM_END && code != Z_BUF_ERROR) { m_ok = false; return false; }
                    const size_t got = sizeof(buffer) - m_z.avail_out;
                    if (got > 0 && !m_out(reinterpret_cast<const char *>(buffer), got)) { m_ok = false; return false; }
                    if (code == Z_STREAM_END) { m_ended = true; }
                    m_more = m_z.avail_out == 0;   // the buffer filled up, so there may be more output pending
                    if (code == Z_BUF_ERROR && m_z.avail_in == 0) { break; }
                }
                return true;
            }
            bool finish() override { return m_ok && m_ended; }

        private:
            z_stream m_z{};
            ByteSink m_out;
            bool m_ok{false}, m_ended{false}, m_more{false};
    };

    /// zlib deflate in fixed memory (about 270 KB of state at the default level).
    class ZDeflateStream : public ByteStream
    {
        public:
            explicit ZDeflateStream(ByteSink out) : m_out(std::move(out)) { m_ok = deflateInit(&m_z, 6) == Z_OK; }
            ~ZDeflateStream() override { if (m_ok) { deflateEnd(&m_z); } }
            bool write(const char *data, size_t size) override { return run(data, size, Z_NO_FLUSH); }
            bool finish() override { return run(nullptr, 0, Z_FINISH); }

        private:
            bool run(const char *data, size_t size, int flush)
            {
                if (!m_ok) { return false; }
                m_z.next_in  = reinterpret_cast<Bytef *>(const_cast<char *>(data));
                m_z.avail_in = static_cast<uInt>(size);
                unsigned char buffer[8192];
                int code = Z_OK;
                do
                {
                    m_z.next_out  = buffer;
                    m_z.avail_out = sizeof(buffer);
                    code = ::deflate(&m_z, flush);
                    if (code == Z_STREAM_ERROR) { m_ok = false; return false; }
                    const size_t got = sizeof(buffer) - m_z.avail_out;
                    if (got > 0 && !m_out(reinterpret_cast<const char *>(buffer), got)) { m_ok = false; return false; }
                } while (m_z.avail_out == 0 || (flush == Z_FINISH && code != Z_STREAM_END));
                return true;
            }
            z_stream m_z{};
            ByteSink m_out;
            bool m_ok{false};
    };

    class ZlibCodec : public Codec
    {
        public:
            bool inflate(const std::string &in, std::string &out) override
            {
                z_stream stream{};
                if (inflateInit(&stream) != Z_OK) { return false; }
                stream.next_in  = reinterpret_cast<Bytef *>(const_cast<char *>(in.data()));
                stream.avail_in = static_cast<uInt>(in.size());
                std::string result;
                char buffer[65536];
                int code = Z_OK;
                while (code == Z_OK)
                {
                    stream.next_out  = reinterpret_cast<Bytef *>(buffer);
                    stream.avail_out = sizeof(buffer);
                    code             = ::inflate(&stream, Z_NO_FLUSH);
                    result.append(buffer, sizeof(buffer) - stream.avail_out);
                }
                inflateEnd(&stream);
                if (code != Z_STREAM_END) { return false; }
                out = std::move(result);
                return true;
            }
            bool deflate(const std::string &in, std::string &out) override
            {
                uLongf size = compressBound(static_cast<uLong>(in.size()));
                std::string result(size, '\0');
                if (compress2(reinterpret_cast<Bytef *>(result.data()), &size, reinterpret_cast<const Bytef *>(in.data()), static_cast<uLong>(in.size()), 6) != Z_OK) { return false; }
                result.resize(size);
                out = std::move(result);
                return true;
            }
            std::unique_ptr<ByteStream> inflate_stream(ByteSink out) override { return std::make_unique<ZInflateStream>(std::move(out)); }
            std::unique_ptr<ByteStream> inflate_raw_stream(ByteSink out) override { return std::make_unique<ZInflateStream>(std::move(out), true); }
            std::unique_ptr<ByteStream> deflate_stream(ByteSink out) override { return std::make_unique<ZDeflateStream>(std::move(out)); }
    };
} // namespace gss
