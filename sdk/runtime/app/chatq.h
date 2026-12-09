// One PC's chat queue for the lobby (lobby.cpp) and the online game (netplay.cpp): lines to it go one at a time,
// resent until acknowledged, so none is lost or doubled.
//   on the wire: [seq 4][name 32][len 1][text len]
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace chatq {

constexpr int kMax = 60;  // characters in a line
constexpr int kQueue = 16;

// what may be shown: printable ASCII
inline void Clean(char* t) {
    for (; *t; t++)
        if (static_cast<unsigned char>(*t) < 32 || static_cast<unsigned char>(*t) > 126) *t = '?';
}

struct Chan {
    char name[kQueue][33] = {};
    char text[kQueue][kMax + 1] = {};
    unsigned head = 0, n = 0;
    uint32_t out_seq = 1, in_seq = 0, last = 0;

    void Reset() { *this = Chan{}; }
    bool Push(const char* who, const char* line) {
        if (n >= kQueue) return false;
        unsigned k = (head + n) % kQueue;
        std::snprintf(name[k], sizeof(name[k]), "%s", who);
        std::snprintf(text[k], sizeof(text[k]), "%s", line);
        n++;
        return true;
    }
    // the line at the head, packed; its length
    int Pack(uint8_t* b) const {
        const char* t = text[head];
        size_t len = std::strlen(t);
        std::memcpy(b, &out_seq, 4);
        std::memset(b + 4, 0, 32);
        std::memcpy(b + 4, name[head], std::strlen(name[head]));
        b[36] = uint8_t(len);
        std::memcpy(b + 37, t, len);
        return 37 + int(len);
    }
    // the other side has the head
    void Acked(uint32_t seq) {
        if (n && seq == out_seq) {
            head = (head + 1) % kQueue;
            n--;
            out_seq++;
            last = 0;
        }
    }
    // a line came in (b, n bytes): true, and its name and text, when it is the next one
    bool Take(const uint8_t* b, int len_in, char* who, char* line) {
        if (len_in < 37) return false;
        uint32_t seq;
        std::memcpy(&seq, b, 4);
        int len = b[36];
        if (len > kMax || 37 + len > len_in || seq != in_seq + 1) return false;
        std::memcpy(who, b + 4, 32);
        who[32] = 0;
        Clean(who);
        std::memcpy(line, b + 37, size_t(len));
        line[len] = 0;
        Clean(line);
        in_seq = seq;
        return true;
    }
};

}  // namespace chatq
