// Reads one file out of a zip (a Python wheel): the central directory, stored or deflated entries, CRC32 checked. The
// deflate decoder is the small table-less kind (canonical Huffman codes decoded bit by bit); it is slow for a few
// hundred megabytes and quick enough for the 32 MB the compiler is.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "kit_core.h"

namespace nrkit
{

namespace inflate_detail
{

struct Bits
{
    const uint8_t* src;
    size_t n, pos = 0;
    uint32_t buf = 0;
    int cnt = 0;
    bool eof = false;

    int Get(int need)
    {
        uint32_t v = buf;
        while (cnt < need)
        {
            if (pos >= n)
            {
                eof = true;
                return 0;
            }
            v |= (uint32_t) src[pos++] << cnt;
            cnt += 8;
        }
        buf = v >> need;
        cnt -= need;
        return (int) (v & ((1u << need) - 1));
    }
};

struct Huff
{
    short count[16];
    short symbol[288];
};

inline bool Build(Huff& h, const short* length, int n)
{
    memset(h.count, 0, sizeof h.count);
    for (int s = 0; s < n; s++)
        h.count[length[s]]++;
    int left = 1;
    for (int len = 1; len < 16; len++)
    {
        left <<= 1;
        left -= h.count[len];
        if (left < 0)
            return false; // over-subscribed
    }
    short offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; len++)
        offs[len + 1] = (short) (offs[len] + h.count[len]);
    for (int s = 0; s < n; s++)
        if (length[s])
            h.symbol[offs[length[s]]++] = (short) s;
    return true;
}

inline int Decode(Bits& b, const Huff& h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++)
    {
        code |= b.Get(1);
        if (b.eof)
            return -1;
        const int count = h.count[len];
        if (code - count < first)
            return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

} // namespace inflate_detail

// Raw deflate stream to exactly `dstSize` bytes
inline bool Inflate(const uint8_t* src, size_t srcSize, uint8_t* dst, size_t dstSize)
{
    using namespace inflate_detail;
    static const short lens[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115,
                                    131, 163, 195, 227, 258 };
    static const short lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const short dists[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537,
                                     2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const short dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13,
                                    13 };
    Bits b { src, srcSize };
    size_t out = 0;
    int last;
    do
    {
        last = b.Get(1);
        const int type = b.Get(2);
        if (b.eof)
            return false;
        if (type == 0)
        {
            b.buf = 0, b.cnt = 0; // drop the rest of the byte
            if (b.pos + 4 > b.n)
                return false;
            const unsigned len = src[b.pos] | (unsigned) src[b.pos + 1] << 8;
            const unsigned nlen = src[b.pos + 2] | (unsigned) src[b.pos + 3] << 8;
            b.pos += 4;
            if ((len ^ 0xFFFF) != nlen || b.pos + len > b.n || out + len > dstSize)
                return false;
            memcpy(dst + out, src + b.pos, len);
            b.pos += len, out += len;
        }
        else if (type == 1 || type == 2)
        {
            Huff lit, dist;
            short length[320];
            if (type == 1)
            {
                int s = 0;
                for (; s < 144; s++)
                    length[s] = 8;
                for (; s < 256; s++)
                    length[s] = 9;
                for (; s < 280; s++)
                    length[s] = 7;
                for (; s < 288; s++)
                    length[s] = 8;
                Build(lit, length, 288);
                for (s = 0; s < 30; s++)
                    length[s] = 5;
                Build(dist, length, 30);
            }
            else
            {
                const int nlen = b.Get(5) + 257, ndist = b.Get(5) + 1, ncode = b.Get(4) + 4;
                if (b.eof || nlen > 286 || ndist > 30)
                    return false;
                static const short order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
                int idx = 0;
                for (; idx < ncode; idx++)
                    length[order[idx]] = (short) b.Get(3);
                for (; idx < 19; idx++)
                    length[order[idx]] = 0;
                Huff lencode;
                if (!Build(lencode, length, 19))
                    return false;
                idx = 0;
                while (idx < nlen + ndist)
                {
                    int sym = Decode(b, lencode);
                    if (sym < 0)
                        return false;
                    if (sym < 16)
                        length[idx++] = (short) sym;
                    else
                    {
                        int rep, val = 0;
                        if (sym == 16)
                        {
                            if (idx == 0)
                                return false;
                            val = length[idx - 1];
                            rep = 3 + b.Get(2);
                        }
                        else if (sym == 17)
                            rep = 3 + b.Get(3);
                        else
                            rep = 11 + b.Get(7);
                        if (idx + rep > nlen + ndist)
                            return false;
                        while (rep--)
                            length[idx++] = (short) val;
                    }
                }
                if (b.eof || length[256] == 0 || !Build(lit, length, nlen))
                    return false;
                if (!Build(dist, length + nlen, ndist))
                    return false;
            }
            for (;;)
            {
                int sym = Decode(b, lit);
                if (sym < 0)
                    return false;
                if (sym < 256)
                {
                    if (out >= dstSize)
                        return false;
                    dst[out++] = (uint8_t) sym;
                }
                else if (sym == 256)
                    break;
                else
                {
                    sym -= 257;
                    if (sym >= 29)
                        return false;
                    const int len = lens[sym] + b.Get(lext[sym]);
                    const int ds = Decode(b, dist);
                    if (ds < 0 || ds >= 30)
                        return false;
                    const size_t d = (size_t) dists[ds] + (size_t) b.Get(dext[ds]);
                    if (b.eof || d > out || out + (size_t) len > dstSize)
                        return false;
                    for (int i = 0; i < len; i++, out++)
                        dst[out] = dst[out - d];
                }
            }
        }
        else
            return false;
    } while (!last);
    return out == dstSize;
}

// The bytes of the entry called `name` (compared exactly), checked against the CRC32 the zip records
inline bool ZipExtract(const uint8_t* z, size_t n, const std::string& name, std::vector<uint8_t>& out, std::string& err)
{
    constexpr uint64_t kMax = 512ull << 20;
    // end of central directory: the last 22+ bytes
    size_t eocd = std::string::npos;
    const size_t lo = n > 22 + 65535 ? n - (22 + 65535) : 0;
    if (n >= 22)
    {
        for (size_t i = n - 22;; i--)
        {
            uint32_t sig = 0;
            if (ReadAt(z, n, i, sig) && sig == 0x06054b50)
            {
                eocd = i;
                break;
            }
            if (i <= lo)
                break;
        }
    }
    uint16_t total = 0;
    uint32_t cdSize = 0, cdOff = 0;
    if (eocd == std::string::npos || !ReadAt(z, n, eocd + 10, total) || !ReadAt(z, n, eocd + 12, cdSize) ||
        !ReadAt(z, n, eocd + 16, cdOff) || total == 0xFFFF || cdOff > n || cdSize > n - cdOff)
    {
        err = "not a usable zip file";
        return false;
    }
    size_t q = cdOff;
    for (unsigned i = 0; i < total; i++)
    {
        uint32_t sig = 0, crc = 0, csize = 0, usize = 0, lho = 0;
        uint16_t method = 0, nlen = 0, xlen = 0, clen = 0, flags = 0;
        if (!ReadAt(z, n, q, sig) || sig != 0x02014b50 || !ReadAt(z, n, q + 8, flags) || !ReadAt(z, n, q + 10, method) ||
            !ReadAt(z, n, q + 16, crc) || !ReadAt(z, n, q + 20, csize) || !ReadAt(z, n, q + 24, usize) ||
            !ReadAt(z, n, q + 28, nlen) || !ReadAt(z, n, q + 30, xlen) || !ReadAt(z, n, q + 32, clen) ||
            !ReadAt(z, n, q + 42, lho) || q + 46 + nlen > n)
        {
            err = "damaged zip directory";
            return false;
        }
        if (nlen == name.size() && memcmp(z + q + 46, name.data(), nlen) == 0)
        {
            uint16_t lnlen = 0, lxlen = 0;
            uint32_t lsig = 0;
            if (!ReadAt(z, n, lho, lsig) || lsig != 0x04034b50 || !ReadAt(z, n, (size_t) lho + 26, lnlen) ||
                !ReadAt(z, n, (size_t) lho + 28, lxlen))
            {
                err = "damaged zip entry";
                return false;
            }
            const size_t data = (size_t) lho + 30 + lnlen + lxlen;
            if ((flags & 1) || usize == 0xFFFFFFFFu || csize == 0xFFFFFFFFu || usize > kMax || data > n || csize > n - data)
            {
                err = "the zip entry is encrypted, too large or zip64";
                return false;
            }
            out.assign(usize, 0);
            bool ok = false;
            if (method == 0)
                ok = csize == usize && (memcpy(out.data(), z + data, usize), true);
            else if (method == 8)
                ok = Inflate(z + data, csize, out.data(), usize);
            if (!ok || Crc32(out.data(), out.size()) != crc)
            {
                err = "the zip entry is damaged";
                out.clear();
                return false;
            }
            return true;
        }
        q += 46 + (size_t) nlen + xlen + clen;
    }
    err = "the zip has no file " + name;
    return false;
}

} // namespace nrkit
