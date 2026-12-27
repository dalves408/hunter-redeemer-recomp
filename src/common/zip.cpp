#include "zip.h"

#include <array>

namespace zip {

namespace {

uint32_t U16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t U32(const uint8_t* p) { return U16(p) | U16(p + 2) << 16; }

uint32_t Crc(const std::vector<uint8_t>& d) {
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = ~0u;
    for (uint8_t b : d) c = table[(c ^ b) & 255] ^ (c >> 8);
    return ~c;
}

// deflate (RFC 1951)
struct Inflate {
    const uint8_t *p, *end;
    std::vector<uint8_t>& out;
    size_t want;
    uint64_t bits = 0;
    int n = 0;
    bool bad = false;

    void Fill() {
        while (n <= 48) {
            if (p < end) bits |= uint64_t(*p++) << n;
            else if (++over > 16) bad = true;  // zeros past the end: the last codes may look ahead, no more
            n += 8;
        }
    }
    int over = 0;
    uint32_t Bits(int k) {
        if (n < k) Fill();
        uint32_t v = uint32_t(bits & ((1ull << k) - 1));
        bits >>= k;
        n -= k;
        return v;
    }

    struct Codes {
        uint16_t count[16]{}, symbol[288]{};
        bool Make(const uint8_t* len, int num) {
            *this = {};
            for (int i = 0; i < num; i++) count[len[i]]++;
            count[0] = 0;
            int left = 1;
            for (int l = 1; l < 16; l++)
                if ((left = left * 2 - count[l]) < 0) return false;  // more codes than there can be
            uint16_t at[16]{};
            for (int l = 1; l < 15; l++) at[l + 1] = uint16_t(at[l] + count[l]);
            for (int i = 0; i < num; i++)
                if (len[i]) symbol[at[len[i]]++] = uint16_t(i);
            return true;
        }
    };
    int Symbol(const Codes& c) {
        if (n < 15) Fill();
        int code = 0, first = 0, index = 0;
        uint64_t b = bits;
        for (int l = 1; l < 16; l++, b >>= 1) {
            code |= int(b & 1);
            if (code - c.count[l] < first) {
                bits >>= l;
                n -= l;
                return c.symbol[index + code - first];
            }
            index += c.count[l];
            first = (first + c.count[l]) << 1;
            code <<= 1;
        }
        bad = true;
        return 256;
    }

    bool Block(const Codes& lit, const Codes& dist) {
        static const uint16_t kLen[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
                                          31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const uint8_t kLenX[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const uint16_t kDist[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                           1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        for (;;) {
            int s = Symbol(lit);
            if (bad) return false;
            if (s == 256) return true;
            if (s < 256) {
                if (out.size() >= want) return false;
                out.push_back(uint8_t(s));
                continue;
            }
            if ((s -= 257) >= 29) return false;
            size_t len = kLen[s] + Bits(kLenX[s]);
            int d = Symbol(dist);
            if (bad || d >= 30) return false;
            size_t back = kDist[d] + Bits(d < 2 ? 0 : d / 2 - 1);
            if (bad || back > out.size() || len > want - out.size()) return false;
            for (size_t from = out.size() - back; len; len--) out.push_back(out[from++]);  // may overlap itself
        }
    }

    bool Run() {
        for (bool last = false; !last;) {
            last = Bits(1) != 0;
            uint32_t type = Bits(2);
            if (type == 0) {
                Bits(n & 7);  // to the next whole byte
                uint32_t len = Bits(16), inv = Bits(16);
                if (bad || len != (~inv & 0xFFFF) || len > want - out.size()) return false;
                for (; len && !bad; len--) out.push_back(uint8_t(Bits(8)));
            } else if (type == 1) {
                uint8_t l[320];
                for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                for (int i = 288; i < 320; i++) l[i] = 5;
                Codes lit, dist;
                lit.Make(l, 288);
                dist.Make(l + 288, 30);
                if (!Block(lit, dist)) return false;
            } else if (type == 2) {
                static const uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                int nl = int(Bits(5)) + 257, nd = int(Bits(5)) + 1, nc = int(Bits(4)) + 4;
                if (nl > 286 || nd > 30) return false;
                uint8_t l[320]{};
                for (int i = 0; i < nc; i++) l[kOrder[i]] = uint8_t(Bits(3));
                Codes lit, dist;
                if (!lit.Make(l, 19)) return false;
                uint8_t all[320]{};
                for (int i = 0; i < nl + nd;) {
                    int s = Symbol(lit);
                    if (bad || s > 18) return false;
                    if (s < 16) {
                        all[i++] = uint8_t(s);
                        continue;
                    }
                    if (s == 16 && !i) return false;
                    uint8_t v = s == 16 ? all[i - 1] : 0;
                    int times = s == 16 ? 3 + int(Bits(2)) : s == 17 ? 3 + int(Bits(3)) : 11 + int(Bits(7));
                    if (i + times > nl + nd) return false;
                    while (times--) all[i++] = v;
                }
                if (!lit.Make(all, nl) || !dist.Make(all + nl, nd) || !Block(lit, dist)) return false;
            } else {
                return false;
            }
            if (bad) return false;
        }
        return out.size() == want;
    }
};

}  // namespace

bool List(const std::vector<uint8_t>& f, std::vector<Entry>& out) {
    out.clear();
    if (f.size() < 22) return false;
    size_t lowest = f.size() > 22 + 65535 ? f.size() - 22 - 65535 : 0;
    for (size_t at = f.size() - 22;; at--) {  // the end record, before a comment of up to 64 KB
        if (U32(&f[at]) == 0x06054B50) {
            uint32_t num = U16(&f[at + 10]);
            uint64_t p = U32(&f[at + 16]);
            for (uint32_t i = 0; i < num; i++) {
                if (p + 46 > f.size() || U32(&f[p]) != 0x02014B50) return false;
                const uint8_t* h = &f[p];
                uint32_t name = U16(h + 28);
                if (p + 46 + name > f.size()) return false;
                Entry e;
                e.flags = uint16_t(U16(h + 8));
                e.method = uint16_t(U16(h + 10));
                e.crc = U32(h + 16);
                e.packed = U32(h + 20);
                e.size = U32(h + 24);
                e.at = U32(h + 42);
                e.name.assign(reinterpret_cast<const char*>(h) + 46, name);
                for (char& c : e.name)
                    if (c == '\\') c = '/';  // some old Windows tools
                out.push_back(std::move(e));
                p += 46 + uint64_t(name) + U16(h + 30) + U16(h + 32);
            }
            return true;
        }
        if (at == lowest) return false;
    }
}

bool Read(const std::vector<uint8_t>& f, const Entry& e, std::vector<uint8_t>& out) {
    out.clear();
    if ((e.flags & 1) || uint64_t(e.at) + 30 > f.size() || U32(&f[e.at]) != 0x04034B50) return false;
    uint64_t from = uint64_t(e.at) + 30 + U16(&f[e.at + 26]) + U16(&f[e.at + 28]);
    if (from + e.packed > f.size()) return false;
    const uint8_t* p = f.data() + from;
    if (e.method == 0) {
        if (e.packed != e.size) return false;
        out.assign(p, p + e.size);
    } else if (e.method == 8) {
        if (e.size / 1100 > e.packed) return false;  // deflate shrinks to 1/1032 at most: a made-up size
        out.reserve(e.size);
        Inflate in{p, p + e.packed, out, e.size};
        if (!in.Run()) return false;
    } else {
        return false;
    }
    return Crc(out) == e.crc;
}

}  // namespace zip
