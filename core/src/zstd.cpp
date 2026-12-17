#include "gss/zstd.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gss::zstd
{
    namespace
    {
        constexpr size_t BLOCK_MAX = 128u * 1024;
        constexpr uint64_t WINDOW_LIMIT = 64ull << 20;   // the same bound Carryover's reader uses
        constexpr size_t PAGE = 16u * 1024, PAGES = 16;  // reading older history back from the scratch file

        int high_bit(uint32_t v) { int n = -1; while (v) { v >>= 1; ++n; } return n; }

        // ---- bit readers -------------------------------------------------------------------------------------------

        /// Zstd's entropy streams are written forwards and read backwards, from a marker bit in the last byte.
        class BackBits
        {
            public:
                bool open(const uint8_t *data, size_t size)
                {
                    if (size == 0 || data[size - 1] == 0) { return false; }
                    m_data = data; m_size = size;
                    m_pos = static_cast<int64_t>(size - 1) * 8 + high_bit(data[size - 1]);
                    return true;
                }
                /// The next n (<= 32) bits without taking them; past the start of the stream they read as zero.
                uint32_t peek(int n) const
                {
                    if (n == 0) { return 0; }
                    const int64_t from = m_pos - n;
                    if (from >= 0) { return take(static_cast<uint64_t>(from), n); }
                    if (m_pos <= 0) { return 0; }
                    return static_cast<uint32_t>(static_cast<uint64_t>(take(0, static_cast<int>(m_pos))) << (-from));
                }
                void skip(int n) { m_pos -= n; }
                uint32_t read(int n) { const uint32_t v = peek(n); m_pos -= n; return v; }
                int64_t left() const { return m_pos; }   // negative: more was read than there was

            private:
                uint32_t take(uint64_t bit, int n) const
                {
                    const size_t byte = static_cast<size_t>(bit >> 3);
                    uint64_t word = 0;
                    const size_t count = std::min<size_t>(8, m_size - byte);
                    for (size_t i = 0; i < count; ++i) { word |= static_cast<uint64_t>(m_data[byte + i]) << (8 * i); }
                    return static_cast<uint32_t>((word >> (bit & 7)) & ((1ull << n) - 1));
                }
                const uint8_t *m_data{};
                size_t m_size{};
                int64_t m_pos{};
        };

        /// Table descriptions are read forwards, low bits first.
        struct ForwardBits
        {
            const uint8_t *data;
            size_t size;
            uint64_t pos{0};
            uint32_t peek(int n) const
            {
                uint64_t word = 0;
                const size_t byte = static_cast<size_t>(pos >> 3);
                for (size_t i = 0; i < 8 && byte + i < size; ++i) { word |= static_cast<uint64_t>(data[byte + i]) << (8 * i); }
                return static_cast<uint32_t>((word >> (pos & 7)) & ((1ull << n) - 1));
            }
            uint32_t read(int n) { const uint32_t v = peek(n); pos += static_cast<uint64_t>(n); return v; }
            bool overrun() const { return pos > static_cast<uint64_t>(size) * 8; }
            size_t bytes() const { return static_cast<size_t>((pos + 7) / 8); }
        };

        // ---- FSE ---------------------------------------------------------------------------------------------------
        struct FseCell { uint8_t symbol; uint8_t bits; uint16_t base; };
        struct Fse
        {
            std::vector<FseCell> cells;
            int log{0};
            bool valid{false};
        };

        bool build_fse(Fse &table, const int16_t *norm, int symbols, int log)
        {
            const uint32_t size = 1u << log, mask = size - 1;
            table.cells.assign(size, FseCell{0, 0, 0});
            table.log = log;
            uint16_t next[256] = {};
            uint32_t high = size - 1;
            uint32_t total = 0;
            for (int s = 0; s < symbols; ++s)
            {
                total += norm[s] == -1 ? 1u : static_cast<uint32_t>(norm[s]);
                if (norm[s] == -1) { if (total > size) { return false; } table.cells[high--].symbol = static_cast<uint8_t>(s); next[s] = 1; }
                else { next[s] = static_cast<uint16_t>(norm[s]); }
            }
            if (total != size) { return false; }
            const uint32_t step = (size >> 1) + (size >> 3) + 3;
            uint32_t pos = 0;
            for (int s = 0; s < symbols; ++s)
            {
                for (int i = 0; i < norm[s]; ++i)
                {
                    table.cells[pos].symbol = static_cast<uint8_t>(s);
                    do { pos = (pos + step) & mask; } while (pos > high);
                }
            }
            if (pos != 0) { return false; }
            for (uint32_t u = 0; u < size; ++u)
            {
                const uint8_t s = table.cells[u].symbol;
                const uint32_t x = next[s]++;
                const int bits = log - high_bit(x);
                table.cells[u].bits = static_cast<uint8_t>(bits);
                table.cells[u].base = static_cast<uint16_t>((x << bits) - size);
            }
            table.valid = true;
            return true;
        }

        void rle_fse(Fse &table, uint8_t symbol) { table.cells.assign(1, FseCell{symbol, 0, 0}); table.log = 0; table.valid = true; }

        /// A table description: the share of each symbol. Returns the bytes it took, 0 if it is wrong.
        size_t read_fse(Fse &table, const uint8_t *data, size_t size, int maxSymbol, int maxLog)
        {
            ForwardBits in{data, size};
            const int log = static_cast<int>(in.read(4)) + 5;
            if (log > maxLog) { return 0; }
            int16_t norm[256] = {};
            int remaining = (1 << log) + 1, threshold = 1 << log, bits = log + 1, symbol = 0;
            bool zero = false;
            while (remaining > 1 && symbol <= maxSymbol)
            {
                if (zero)
                {
                    for (;;)
                    {
                        const uint32_t repeat = in.read(2);
                        symbol += static_cast<int>(repeat);
                        if (repeat != 3 || in.overrun()) { break; }
                    }
                    if (symbol > maxSymbol) { return 0; }
                }
                const int max = (2 * threshold - 1) - remaining;
                int count;
                if (static_cast<int>(in.peek(bits - 1)) < max) { count = static_cast<int>(in.read(bits - 1)); }
                else { count = static_cast<int>(in.read(bits)); if (count >= threshold) { count -= max; } }
                --count;
                remaining -= count < 0 ? -count : count;
                norm[symbol++] = static_cast<int16_t>(count);
                zero = count == 0;
                while (remaining < threshold && threshold > 1) { --bits; threshold >>= 1; }
                if (in.overrun()) { return 0; }
            }
            if (remaining != 1 || in.overrun()) { return 0; }
            if (!build_fse(table, norm, symbol, log)) { return 0; }
            return in.bytes();
        }

        // ---- Huffman (literals) --------------------------------------------------------------------------------------
        struct Huffman
        {
            struct Cell { uint8_t symbol; uint8_t bits; };
            std::vector<Cell> cells;
            int log{0};
            bool valid{false};
        };

        /// The tree description. Returns the bytes it took, 0 if it is wrong.
        size_t read_huffman(Huffman &table, const uint8_t *data, size_t size)
        {
            if (size == 0) { return 0; }
            uint8_t weights[256] = {};
            int count = 0;
            size_t used = 0;
            const uint8_t head = data[0];
            if (head >= 128)
            {
                count = head - 127;
                used = 1 + static_cast<size_t>((count + 1) / 2);
                if (used > size) { return 0; }
                for (int i = 0; i < count; ++i) { const uint8_t b = data[1 + i / 2]; weights[i] = i % 2 == 0 ? static_cast<uint8_t>(b >> 4) : static_cast<uint8_t>(b & 15); }
            }
            else
            {
                used = 1 + static_cast<size_t>(head);
                if (head == 0 || used > size) { return 0; }
                Fse fse;
                const size_t table_bytes = read_fse(fse, data + 1, head, 255, 6);
                if (table_bytes == 0 || table_bytes >= head) { return 0; }
                BackBits bits;
                if (!bits.open(data + 1 + table_bytes, head - table_bytes)) { return 0; }
                uint32_t state[2];
                state[0] = bits.read(fse.log);
                state[1] = bits.read(fse.log);
                if (bits.left() < 0) { return 0; }
                // Two states take turns until the stream runs out; the other one then gives the last weight.
                for (int turn = 0;; turn ^= 1)
                {
                    if (count > 253) { return 0; }
                    const FseCell &cell = fse.cells[state[turn]];
                    weights[count++] = cell.symbol;
                    state[turn] = cell.base + bits.read(cell.bits);
                    if (bits.left() < 0) { weights[count++] = fse.cells[state[turn ^ 1]].symbol; break; }
                }
            }
            uint32_t sum = 0;
            for (int i = 0; i < count; ++i) { if (weights[i] > 11) { return 0; } if (weights[i]) { sum += 1u << (weights[i] - 1); } }
            if (sum == 0) { return 0; }
            const int log = high_bit(sum) + 1;
            if (log > 11) { return 0; }
            const uint32_t rest = (1u << log) - sum;
            if (rest == 0 || (rest & (rest - 1)) != 0) { return 0; }
            weights[count++] = static_cast<uint8_t>(high_bit(rest) + 1);   // the last weight is not stored: it fills the table
            uint32_t start[13] = {}, at = 0;
            uint32_t ranks[13] = {};
            for (int i = 0; i < count; ++i) { ++ranks[weights[i]]; }
            for (int w = 1; w <= log; ++w) { start[w] = at; at += ranks[w] << (w - 1); }
            if (at != (1u << log)) { return 0; }
            table.cells.assign(1u << log, Huffman::Cell{0, 0});
            for (int s = 0; s < count; ++s)
            {
                const int w = weights[s];
                if (!w) { continue; }
                const uint32_t length = 1u << (w - 1);
                for (uint32_t i = 0; i < length; ++i) { table.cells[start[w] + i] = {static_cast<uint8_t>(s), static_cast<uint8_t>(log + 1 - w)}; }
                start[w] += length;
            }
            table.log = log;
            table.valid = true;
            return used;
        }

        bool huffman_stream(const Huffman &table, const uint8_t *data, size_t size, uint8_t *out, size_t count)
        {
            BackBits bits;
            if (!bits.open(data, size)) { return false; }
            for (size_t i = 0; i < count; ++i)
            {
                const Huffman::Cell &cell = table.cells[bits.peek(table.log)];
                out[i] = cell.symbol;
                bits.skip(cell.bits);
                if (bits.left() < 0) { return false; }
            }
            return bits.left() == 0;
        }

        // ---- the sequence codes ----------------------------------------------------------------------------------------
        const uint32_t LL_BASE[36] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 20, 22, 24, 28, 32, 40, 48, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536};
        const uint8_t LL_BITS[36]  = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        const uint32_t ML_BASE[53] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 37, 39, 41, 43, 47, 51, 59, 67, 83, 99, 131, 259, 515, 1027, 2051, 4099, 8195, 16387, 32771, 65539};
        const uint8_t ML_BITS[53]  = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        const int16_t LL_DEFAULT[36] = {4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1};
        const int16_t ML_DEFAULT[53] = {1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1};
        const int16_t OF_DEFAULT[29] = {1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1};

        // ---- history ---------------------------------------------------------------------------------------------------
        /// A frame's output: the recent part in a ring, and (only for output longer than the ring) all of it in a scratch file.
        class History
        {
            public:
                History(const Options &options, const ByteSink &out) : m_options(options), m_out(out) {}

                void begin(uint64_t window)
                {
                    m_window = window;
                    const uint64_t memory = std::max<uint64_t>(options_memory(), 2 * BLOCK_MAX);
                    m_cap = static_cast<size_t>(std::max<uint64_t>(std::min<uint64_t>(window, memory), 2 * BLOCK_MAX));
                    m_ring.clear();
                    m_total = m_flushed = 0;
                    m_scratch.reset();
                    m_pages.clear();
                }
                uint64_t total() const { return m_total; }
                uint64_t everything() const { return m_everything; }

                /// Before a block: from here on the ring may overwrite its oldest bytes, so a save longer than the ring starts its scratch file.
                bool prepare(std::string &error)
                {
                    if (m_scratch || m_window <= m_cap || m_total + BLOCK_MAX <= m_cap) { return true; }
                    m_scratch = m_options.scratch ? m_options.scratch() : nullptr;
                    if (!m_scratch) { error = "this save is too big to unpack in this program's memory"; return false; }
                    if (m_flushed && !m_scratch->append(m_ring.data(), static_cast<size_t>(m_flushed))) { error = "could not write a scratch file (is the card full?)"; return false; }
                    return true;
                }
                void append(const char *data, size_t size)
                {
                    while (size)
                    {
                        const size_t at = static_cast<size_t>(m_total % m_cap);
                        const size_t n = std::min(size, m_cap - at);
                        grow(at + n);
                        std::memcpy(&m_ring[at], data, n);
                        data += n; size -= n; m_total += n;
                    }
                }
                void repeat(char byte, size_t count)
                {
                    while (count)
                    {
                        const size_t at = static_cast<size_t>(m_total % m_cap);
                        const size_t n = std::min(count, m_cap - at);
                        grow(at + n);
                        std::memset(&m_ring[at], static_cast<unsigned char>(byte), n);
                        count -= n; m_total += n;
                    }
                }
                bool match(uint64_t offset, size_t length, std::string &error)
                {
                    if (offset == 0 || offset > m_total || offset > m_window) { error = "the compressed data is damaged (a reference before the start)"; return false; }
                    char buffer[512];
                    while (length)
                    {
                        // Never more than `offset` at a time: a match may run into its own output, and then repeats it.
                        size_t n = std::min<size_t>({length, sizeof(buffer), static_cast<size_t>(std::min<uint64_t>(offset, sizeof(buffer)))});
                        const uint64_t from = m_total - offset;
                        if (offset <= m_cap)
                        {
                            const size_t at = static_cast<size_t>(from % m_cap);
                            n = std::min(n, m_cap - at);
                            std::memcpy(buffer, &m_ring[at], n);
                        }
                        else if (!old(from, buffer, n)) { error = "could not read back a scratch file"; return false; }
                        append(buffer, n);
                        length -= n;
                    }
                    return true;
                }
                /// After a block: what it produced goes out.
                bool flush(std::string &error)
                {
                    while (m_flushed < m_total)
                    {
                        const size_t at = static_cast<size_t>(m_flushed % m_cap);
                        const size_t n = static_cast<size_t>(std::min<uint64_t>(m_total - m_flushed, m_cap - at));
                        if (n > m_options.max_output - m_everything) { error = "it unpacks to more than it should"; return false; }
                        if (m_scratch && !m_scratch->append(&m_ring[at], n)) { error = "could not write a scratch file (is the card full?)"; return false; }
                        if (!m_out(&m_ring[at], n)) { error = "the unpacked data could not be written"; return false; }
                        m_flushed += n; m_everything += n;
                    }
                    return true;
                }

            private:
                uint64_t options_memory() const { return m_options.memory; }
                void grow(size_t need)
                {
                    if (need <= m_ring.size()) { return; }
                    if (need > m_ring.capacity()) { m_ring.reserve(std::min(m_cap, std::max(need, m_ring.capacity() * 2))); }
                    m_ring.resize(need);
                }
                bool old(uint64_t from, char *out, size_t size)
                {
                    while (size)
                    {
                        const uint64_t page = from / PAGE;
                        const size_t inside = static_cast<size_t>(from % PAGE);
                        const size_t n = std::min(size, PAGE - inside);
                        auto it = std::find_if(m_pages.begin(), m_pages.end(), [&](const Page &p) { return p.index == page; });
                        if (it == m_pages.end() || it->data.size() < inside + n)
                        {
                            if (it == m_pages.end())
                            {
                                if (m_pages.size() < PAGES) { m_pages.push_back({}); it = m_pages.end() - 1; }
                                else { it = std::min_element(m_pages.begin(), m_pages.end(), [](const Page &a, const Page &b) { return a.used < b.used; }); }
                            }
                            const uint64_t start = page * PAGE;
                            const size_t have = static_cast<size_t>(std::min<uint64_t>(PAGE, m_flushed - start));
                            it->index = page;
                            it->data.resize(have);
                            if (have < inside + n || !m_scratch || !m_scratch->read_at(start, it->data.data(), have)) { it->index = ~0ull; it->data.clear(); return false; }
                        }
                        it->used = ++m_use;
                        std::memcpy(out, it->data.data() + inside, n);
                        out += n; from += n; size -= n;
                    }
                    return true;
                }
                struct Page { uint64_t index{~0ull}; uint64_t used{0}; std::vector<char> data; };
                const Options &m_options;
                const ByteSink &m_out;
                std::vector<char> m_ring;
                std::unique_ptr<Scratch> m_scratch;
                std::vector<Page> m_pages;
                uint64_t m_window{0}, m_total{0}, m_flushed{0}, m_everything{0}, m_use{0};
                size_t m_cap{2 * BLOCK_MAX};
        };

        // ---- blocks ------------------------------------------------------------------------------------------------------
        struct Frame
        {
            Huffman huffman;
            Fse ll, of, ml;
            uint64_t rep[3]{1, 4, 8};
        };

        bool damaged(std::string &error, const char *what) { error = std::string("the compressed data is damaged (") + what + ")"; return false; }

        bool read_literals(Frame &frame, const uint8_t *data, size_t size, std::vector<uint8_t> &literals, size_t &used, std::string &error)
        {
            if (size == 0) { return damaged(error, "an empty block"); }
            const int type = data[0] & 3, format = (data[0] >> 2) & 3;
            if (type < 2)
            {
                size_t head, count;
                if (format == 0 || format == 2) { head = 1; count = data[0] >> 3; }
                else if (format == 1) { head = 2; if (size < 2) { return damaged(error, "literals"); } count = (data[0] >> 4) + (static_cast<size_t>(data[1]) << 4); }
                else { head = 3; if (size < 3) { return damaged(error, "literals"); } count = (data[0] >> 4) + (static_cast<size_t>(data[1]) << 4) + (static_cast<size_t>(data[2]) << 12); }
                if (count > BLOCK_MAX) { return damaged(error, "too many literals"); }
                if (type == 0)
                {
                    if (head + count > size) { return damaged(error, "literals"); }
                    literals.assign(data + head, data + head + count);
                    used = head + count;
                }
                else
                {
                    if (head + 1 > size) { return damaged(error, "literals"); }
                    literals.assign(count, data[head]);
                    used = head + 1;
                }
                return true;
            }
            const size_t head = format < 2 ? 3 : format == 2 ? 4 : 5;
            if (size < head) { return damaged(error, "literals"); }
            uint64_t v = 0;
            for (size_t i = 0; i < head; ++i) { v |= static_cast<uint64_t>(data[i]) << (8 * i); }
            const int width = format < 2 ? 10 : format == 2 ? 14 : 18;
            const size_t count = static_cast<size_t>((v >> 4) & ((1u << width) - 1));
            const size_t packed = static_cast<size_t>((v >> (4 + width)) & ((1u << width) - 1));
            if (count > BLOCK_MAX || packed > size - head) { return damaged(error, "literals"); }
            const uint8_t *body = data + head;
            size_t left = packed;
            if (type == 2)
            {
                frame.huffman.valid = false;
                const size_t tree = read_huffman(frame.huffman, body, left);
                if (!tree) { return damaged(error, "a code table"); }
                body += tree; left -= tree;
            }
            if (!frame.huffman.valid) { return damaged(error, "a code table is missing"); }
            literals.resize(count);
            if (format == 0)
            {
                if (!huffman_stream(frame.huffman, body, left, literals.data(), count)) { return damaged(error, "literals"); }
            }
            else
            {
                if (left < 6) { return damaged(error, "literals"); }
                size_t length[4];
                size_t sum = 0;
                for (int i = 0; i < 3; ++i) { length[i] = body[2 * i] | (static_cast<size_t>(body[2 * i + 1]) << 8); sum += length[i]; }
                body += 6; left -= 6;
                if (sum > left) { return damaged(error, "literals"); }
                length[3] = left - sum;
                const size_t each = (count + 3) / 4;
                if (each * 3 > count) { return damaged(error, "literals"); }
                size_t out = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const size_t n = i < 3 ? each : count - 3 * each;
                    if (!huffman_stream(frame.huffman, body, length[i], literals.data() + out, n)) { return damaged(error, "literals"); }
                    body += length[i]; out += n;
                }
            }
            used = head + packed;
            return true;
        }

        bool sequence_table(Fse &table, int mode, const uint8_t *&data, size_t &size, const int16_t *normal, int normalCount, int normalLog, int maxSymbol, int maxLog, std::string &error)
        {
            if (mode == 0) { return build_fse(table, normal, normalCount, normalLog) || damaged(error, "a table"); }
            if (mode == 1)
            {
                if (size < 1 || data[0] > maxSymbol) { return damaged(error, "a table"); }
                rle_fse(table, data[0]);
                ++data; --size;
                return true;
            }
            if (mode == 2)
            {
                table.valid = false;
                const size_t used = read_fse(table, data, size, maxSymbol, maxLog);
                if (!used || used > size) { return damaged(error, "a table"); }
                data += used; size -= used;
                return true;
            }
            return table.valid || damaged(error, "a table is missing");
        }

        bool compressed_block(Frame &frame, const uint8_t *data, size_t size, History &history, std::vector<uint8_t> &literals, std::string &error)
        {
            size_t used = 0;
            if (!read_literals(frame, data, size, literals, used, error)) { return false; }
            data += used; size -= used;
            if (size == 0) { return damaged(error, "no sequences section"); }
            size_t count = data[0], head = 1;
            if (count >= 128 && count < 255) { if (size < 2) { return damaged(error, "sequences"); } count = ((count - 128) << 8) + data[1]; head = 2; }
            else if (count == 255) { if (size < 3) { return damaged(error, "sequences"); } count = data[1] + (static_cast<size_t>(data[2]) << 8) + 0x7F00; head = 3; }
            data += head; size -= head;
            if (count == 0)
            {
                if (size != 0) { return damaged(error, "bytes after the literals"); }
                history.append(reinterpret_cast<const char *>(literals.data()), literals.size());
                return true;
            }
            if (size < 1) { return damaged(error, "sequences"); }
            const uint8_t modes = data[0];
            if (modes & 3) { return damaged(error, "sequences"); }
            ++data; --size;
            if (!sequence_table(frame.ll, modes >> 6, data, size, LL_DEFAULT, 36, 6, 35, 9, error)) { return false; }
            if (!sequence_table(frame.of, (modes >> 4) & 3, data, size, OF_DEFAULT, 29, 5, 31, 8, error)) { return false; }
            if (!sequence_table(frame.ml, (modes >> 2) & 3, data, size, ML_DEFAULT, 53, 6, 52, 9, error)) { return false; }
            BackBits bits;
            if (!bits.open(data, size)) { return damaged(error, "sequences"); }
            uint32_t llState = bits.read(frame.ll.log), ofState = bits.read(frame.of.log), mlState = bits.read(frame.ml.log);
            size_t literal = 0;
            uint64_t produced = 0;
            for (size_t i = 0; i < count; ++i)
            {
                const FseCell &l = frame.ll.cells[llState], &o = frame.of.cells[ofState], &m = frame.ml.cells[mlState];
                if (o.symbol > 31 || l.symbol > 35 || m.symbol > 52) { return damaged(error, "a code"); }
                const uint64_t value = (1ull << o.symbol) + bits.read(o.symbol);
                const size_t matchLength = ML_BASE[m.symbol] + bits.read(ML_BITS[m.symbol]);
                const size_t literalLength = LL_BASE[l.symbol] + bits.read(LL_BITS[l.symbol]);
                uint64_t offset;
                if (value > 3)
                {
                    offset = value - 3;
                    frame.rep[2] = frame.rep[1]; frame.rep[1] = frame.rep[0]; frame.rep[0] = offset;
                }
                else
                {
                    const uint64_t index = value - 1 + (literalLength == 0 ? 1 : 0);   // 0..3
                    if (index == 0) { offset = frame.rep[0]; }
                    else
                    {
                        offset = index == 3 ? frame.rep[0] - 1 : frame.rep[index];
                        if (offset == 0) { return damaged(error, "a repeat"); }
                        if (index != 1) { frame.rep[2] = frame.rep[1]; }
                        frame.rep[1] = frame.rep[0]; frame.rep[0] = offset;
                    }
                }
                if (literalLength > literals.size() - literal) { return damaged(error, "literals run out"); }
                produced += literalLength + matchLength;
                if (produced > BLOCK_MAX) { return damaged(error, "a block too long"); }
                history.append(reinterpret_cast<const char *>(literals.data()) + literal, literalLength);
                literal += literalLength;
                if (!history.match(offset, matchLength, error)) { return false; }
                if (i + 1 < count)
                {
                    llState = l.base + bits.read(l.bits);
                    mlState = m.base + bits.read(m.bits);
                    ofState = o.base + bits.read(o.bits);
                }
                if (bits.left() < 0) { return damaged(error, "sequences run out"); }
            }
            if (bits.left() != 0) { return damaged(error, "sequences left over"); }
            if (produced + (literals.size() - literal) > BLOCK_MAX) { return damaged(error, "a block too long"); }
            history.append(reinterpret_cast<const char *>(literals.data()) + literal, literals.size() - literal);
            return true;
        }

        /// Exactly `size` bytes, or false.
        bool fill(FileReader &in, void *buffer, size_t size)
        {
            char *at = static_cast<char *>(buffer);
            while (size)
            {
                const size_t got = in.read(at, size);
                if (got == 0 || got > size) { return false; }
                at += got; size -= got;
            }
            return true;
        }
        uint64_t little(const uint8_t *p, size_t n) { uint64_t v = 0; for (size_t i = 0; i < n; ++i) { v |= static_cast<uint64_t>(p[i]) << (8 * i); } return v; }
    } // namespace

    namespace
    {
        class FileScratch : public Scratch
        {
            public:
                FileScratch(std::string path, std::FILE *file) : m_path(std::move(path)), m_file(file) {}
                ~FileScratch() override { std::fclose(m_file); std::remove(m_path.c_str()); }
                bool append(const char *data, size_t size) override
                {
                    return std::fseek(m_file, static_cast<long>(m_size), SEEK_SET) == 0 && std::fwrite(data, 1, size, m_file) == size && (m_size += size, true);
                }
                bool read_at(uint64_t offset, char *out, size_t size) override
                {
                    return offset + size <= m_size && std::fflush(m_file) == 0 && std::fseek(m_file, static_cast<long>(offset), SEEK_SET) == 0 && std::fread(out, 1, size, m_file) == size;
                }

            private:
                std::string m_path;
                std::FILE *m_file;
                uint64_t m_size{0};
        };
    } // namespace

    std::unique_ptr<Scratch> file_scratch(const std::string &path)
    {
        std::FILE *file = std::fopen(path.c_str(), "w+b");
        if (!file) { return nullptr; }
        return std::make_unique<FileScratch>(path, file);
    }

    bool decompress(FileReader &in, const ByteSink &out, const Options &options, std::string &error)
    {
        History history(options, out);
        std::vector<uint8_t> input, literals;
        bool any = false;
        for (;;)
        {
            uint8_t magic[4];
            const size_t first = in.read(reinterpret_cast<char *>(magic), 4);
            if (first == 0) { break; }
            if (first < 4 && !fill(in, magic + first, 4 - first)) { error = "the compressed data is cut short"; return false; }
            const uint32_t id = static_cast<uint32_t>(little(magic, 4));
            if ((id & 0xFFFFFFF0u) == 0x184D2A50u)   // a frame to skip
            {
                uint8_t length[4];
                if (!fill(in, length, 4)) { error = "the compressed data is cut short"; return false; }
                uint64_t left = little(length, 4);
                char bin[1024];
                while (left) { const size_t n = static_cast<size_t>(std::min<uint64_t>(left, sizeof(bin))); if (!fill(in, bin, n)) { error = "the compressed data is cut short"; return false; } left -= n; }
                continue;
            }
            if (id != 0xFD2FB528u) { error = "this is not zstd data"; return false; }
            uint8_t descriptor;
            if (!fill(in, &descriptor, 1)) { error = "the compressed data is cut short"; return false; }
            const bool single = (descriptor & 0x20) != 0, checksum = (descriptor & 0x04) != 0;
            if (descriptor & 0x08) { return damaged(error, "the frame header"); }
            uint64_t window = 0;
            if (!single)
            {
                uint8_t w;
                if (!fill(in, &w, 1)) { error = "the compressed data is cut short"; return false; }
                const uint64_t base = 1ull << (10 + (w >> 3));
                window = base + (base / 8) * (w & 7);
            }
            const size_t dictionary = static_cast<size_t>((descriptor & 3) == 3 ? 4 : (descriptor & 3));
            const int flag = descriptor >> 6;
            const size_t sizeBytes = flag == 0 ? (single ? 1 : 0) : flag == 1 ? 2 : flag == 2 ? 4 : 8;
            uint8_t field[8];
            if (dictionary) { if (!fill(in, field, dictionary)) { error = "the compressed data is cut short"; return false; } if (little(field, dictionary) != 0) { error = "it needs a compression dictionary, which this version does not have"; return false; } }
            uint64_t content = 0;
            if (sizeBytes) { if (!fill(in, field, sizeBytes)) { error = "the compressed data is cut short"; return false; } content = little(field, sizeBytes) + (sizeBytes == 2 ? 256 : 0); }
            if (single) { window = content; }
            if (window > WINDOW_LIMIT && !(single && content <= WINDOW_LIMIT)) { error = "it was compressed with more memory than any save needs"; return false; }
            if (sizeBytes && content > options.max_output) { error = "it unpacks to more than it should"; return false; }

            Frame frame;
            history.begin(sizeBytes ? std::min(window, std::max<uint64_t>(content, 1)) : window);
            const size_t blockLimit = static_cast<size_t>(std::min<uint64_t>(std::max<uint64_t>(window, 1), BLOCK_MAX));
            for (;;)
            {
                uint8_t head[3];
                if (!fill(in, head, 3)) { error = "the compressed data is cut short"; return false; }
                const uint32_t v = static_cast<uint32_t>(little(head, 3));
                const bool last = v & 1;
                const int type = (v >> 1) & 3;
                const size_t size = v >> 3;
                if (type == 3 || size > BLOCK_MAX || (type == 2 && size > blockLimit)) { return damaged(error, "a block header"); }
                if (!history.prepare(error)) { return false; }
                if (type == 1)
                {
                    uint8_t byte;
                    if (!fill(in, &byte, 1)) { error = "the compressed data is cut short"; return false; }
                    history.repeat(static_cast<char>(byte), size);
                }
                else
                {
                    input.resize(size);
                    if (size && !fill(in, input.data(), size)) { error = "the compressed data is cut short"; return false; }
                    if (type == 0) { history.append(reinterpret_cast<const char *>(input.data()), size); }
                    else if (!compressed_block(frame, input.data(), size, history, literals, error)) { return false; }
                }
                if (!history.flush(error)) { return false; }
                if (last) { break; }
            }
            if (sizeBytes && history.total() != content) { return damaged(error, "the wrong length"); }
            if (checksum) { uint8_t sum[4]; if (!fill(in, sum, 4)) { error = "the compressed data is cut short"; return false; } }
            any = true;
        }
        if (!any) { error = "the compressed data is empty"; return false; }
        return true;
    }

    // ---- writing -----------------------------------------------------------------------------------------------------
    StoreWriter::StoreWriter(std::unique_ptr<FileWriter> target) : m_target(std::move(target)) {}

    uint64_t StoreWriter::stored_size(uint64_t size)
    {
        const uint64_t blocks = size == 0 ? 1 : (size + BLOCK_MAX - 1) / BLOCK_MAX;
        return 6 + 3 * blocks + size;
    }

    bool StoreWriter::put(const char *data, size_t size)
    {
        if (!m_ok || (size && !m_target->write(data, size))) { m_ok = false; return false; }
        m_stored += size;
        return true;
    }

    bool StoreWriter::block(bool last)
    {
        if (!m_started)
        {
            // Magic, a descriptor that promises nothing, and a 128 KiB window.
            const char header[6] = {'\x28', '\xB5', '\x2F', '\xFD', '\x00', '\x38'};
            if (!put(header, sizeof(header))) { return false; }
            m_started = true;
        }
        const size_t n = std::min(m_pending.size(), BLOCK_MAX);
        const uint32_t v = static_cast<uint32_t>(n << 3) | (last ? 1u : 0u);
        const char head[3] = {static_cast<char>(v & 255), static_cast<char>((v >> 8) & 255), static_cast<char>((v >> 16) & 255)};
        if (!put(head, 3) || !put(m_pending.data(), n)) { return false; }
        m_pending.erase(0, n);
        return true;
    }

    bool StoreWriter::write(const char *data, size_t size)
    {
        while (size && m_ok)
        {
            // A full block goes out only once more is known to follow: the last one has to say it is the last.
            if (m_pending.size() == BLOCK_MAX && !block(false)) { return false; }
            const size_t n = std::min(size, BLOCK_MAX - m_pending.size());
            m_pending.append(data, n);
            data += n; size -= n;
        }
        return m_ok;
    }

    bool StoreWriter::commit()
    {
        if (!m_ok || !block(true)) { m_target->abort(); return false; }
        return m_target->commit();
    }

    void StoreWriter::abort() { m_target->abort(); }
} // namespace gss::zstd
