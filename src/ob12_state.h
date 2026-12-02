// A machine snapshot as bytes. One walk over the state serves both ways: each part has a single
// state(StateIO&) that names its values in order, and the StateIO either appends them or reads
// them back. Values go as the bytes they are in memory, and only types that are the same size on every
// system we build for go that way: a long goes through wide(). So a snapshot made on Windows is read on
// macOS and the other way. Engine::save_state stamps the layout and load_state refuses another.
#pragma once
#include <cstdint>
#include <cstring>
#include <deque>
#include <type_traits>
#include <vector>

struct StateIO {
    std::vector<uint8_t>* out = nullptr;  // saving when set
    const uint8_t* in = nullptr;
    size_t left = 0;
    bool ok = true;

    bool saving() const { return out != nullptr; }
    void bytes(void* p, size_t n) {
        if (out) { out->insert(out->end(), (const uint8_t*)p, (const uint8_t*)p + n); return; }
        if (!ok || left < n) { ok = false; return; }
        memcpy(p, in, n);
        in += n;
        left -= n;
    }
    template <typename T> void pod(T& value) {
        static_assert(std::is_trivially_copyable<T>::value, "plain values only");
        bytes(&value, sizeof value);
    }
    // A value whose type is not the same size everywhere (long): eight bytes in the snapshot.
    template <typename T> void wide(T& value) {
        int64_t w = (int64_t)value;
        pod(w);
        if (!out) value = (T)w;
    }
    // A buffer whose size is part of the machine (RAM, a display's memory): other code holds
    // pointers into it, so it is never resized here; another size is another machine.
    template <typename T> void fixed(std::vector<T>& v) {
        uint32_t n = (uint32_t)v.size();
        pod(n);
        if (!out && n != v.size()) { ok = false; return; }
        if (n) bytes(v.data(), n * sizeof(T));
    }
    // A list that grows and shrinks.
    template <typename T> void list(std::vector<T>& v) {
        uint32_t n = (uint32_t)v.size();
        pod(n);
        if (!out) {
            if (!ok || (size_t)n * sizeof(T) > left) { ok = false; return; }
            v.resize(n);
        }
        if (n) bytes(v.data(), n * sizeof(T));
    }
    template <typename T> void list(std::deque<T>& q) {
        std::vector<T> v(q.begin(), q.end());
        list(v);
        if (!out && ok) q.assign(v.begin(), v.end());
    }
};

namespace ob12state {

// Runs of zero bytes shortened: most of a machine's memory is empty. A stream of pairs, each a count
// of bytes that follow as they are and a count of zero bytes after them, counts as 7 bits a byte.
inline void put_count(std::vector<uint8_t>& out, size_t n) {
    while (n >= 0x80) { out.push_back((uint8_t)(n | 0x80)); n >>= 7; }
    out.push_back((uint8_t)n);
}
inline bool get_count(const uint8_t*& p, const uint8_t* end, size_t& n) {
    n = 0;
    for (int shift = 0; shift < 35; shift += 7) {
        if (p >= end) return false;
        uint8_t b = *p++;
        n |= (size_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) return true;
    }
    return false;
}
inline void pack(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
    size_t at = 0, size = in.size();
    while (at < size) {
        size_t plain = at;
        // a run of zeros is worth leaving the plain bytes for from 4 on
        while (plain < size) {
            if (in[plain] == 0) {
                size_t z = plain;
                while (z < size && in[z] == 0) z++;
                if (z - plain >= 4 || z == size) break;
                plain = z;
            } else plain++;
        }
        size_t zeros = plain;
        while (zeros < size && in[zeros] == 0) zeros++;
        put_count(out, plain - at);
        out.insert(out.end(), in.begin() + at, in.begin() + plain);
        put_count(out, zeros - plain);
        at = zeros;
    }
}
inline bool unpack(const uint8_t* p, size_t count, size_t expect, std::vector<uint8_t>& out) {
    const uint8_t* end = p + count;
    out.clear();
    out.reserve(expect);
    while (p < end) {
        size_t plain, zeros;
        if (!get_count(p, end, plain) || (size_t)(end - p) < plain || out.size() + plain > expect) return false;
        out.insert(out.end(), p, p + plain);
        p += plain;
        if (!get_count(p, end, zeros) || out.size() + zeros > expect) return false;
        out.insert(out.end(), zeros, 0);
    }
    return out.size() == expect;
}
inline uint64_t hash(const uint8_t* p, size_t n, uint64_t h = 1469598103934665603ull) {  // FNV-1a
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

}  // namespace ob12state
