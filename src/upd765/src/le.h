// SPDX-License-Identifier: GPL-3.0-or-later
// Little-endian field by field serialisation of saved states. Every read is
// bounds checked: past the end it yields zeros and sets ok = false.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace upd765::detail {

class Writer {
public:
    std::vector<std::uint8_t> bytes;

    void operator()(std::uint8_t v) { bytes.push_back(v); }
    void operator()(std::uint16_t v) { number(v, 2); }
    void operator()(std::uint32_t v) { number(v, 4); }
    void operator()(std::uint64_t v) { number(v, 8); }
    template <std::size_t N>
    void operator()(const std::array<std::uint8_t, N>& a)
    {
        bytes.insert(bytes.end(), a.begin(), a.end());
    }
    void blob(const std::uint8_t* data, std::size_t size)
    {
        bytes.insert(bytes.end(), data, data + size);
    }
    void tag(const char* t) { blob(reinterpret_cast<const std::uint8_t*>(t), 4); }

private:
    void number(std::uint64_t v, int size)
    {
        for (int i = 0; i < size; ++i)
            bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
};

class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}
    bool ok = true;

    std::size_t left() const { return size_ - at_; }
    void operator()(std::uint8_t& v) { v = static_cast<std::uint8_t>(number(1)); }
    void operator()(std::uint16_t& v) { v = static_cast<std::uint16_t>(number(2)); }
    void operator()(std::uint32_t& v) { v = static_cast<std::uint32_t>(number(4)); }
    void operator()(std::uint64_t& v) { v = number(8); }
    template <std::size_t N>
    void operator()(std::array<std::uint8_t, N>& a)
    {
        for (auto& v : a)
            (*this)(v);
    }
    // `size` bytes in place, or nullptr when there are not that many.
    const std::uint8_t* blob(std::size_t size)
    {
        if (size > left()) {
            ok = false;
            at_ = size_;
            return nullptr;
        }
        const std::uint8_t* p = data_ + at_;
        at_ += size;
        return p;
    }
    bool tag(const char* t)
    {
        const std::uint8_t* p = blob(4);
        return p && std::memcmp(p, t, 4) == 0;
    }

private:
    std::uint64_t number(int size)
    {
        const std::uint8_t* p = blob(static_cast<std::size_t>(size));
        std::uint64_t v = 0;
        for (int i = 0; p && i < size; ++i)
            v |= std::uint64_t{p[i]} << (8 * i);
        return v;
    }
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t at_ = 0;
};

// a + b, or all ones (kNever) when the sum does not fit.
inline std::uint64_t add_time(std::uint64_t a, std::uint64_t b)
{
    return a > ~std::uint64_t{0} - b ? ~std::uint64_t{0} : a + b;
}

// Move a stored time to a restarted clock (see rebase()). kNever stays; a time
// that would fall before the new origin becomes 0.
inline void shift_time(std::uint64_t& t, std::uint64_t old_now, std::uint64_t new_now)
{
    if (t == ~std::uint64_t{0})
        return;
    if (new_now >= old_now)
        t += new_now - old_now;
    else
        t = t > old_now - new_now ? t - (old_now - new_now) : 0;
}

}  // namespace upd765::detail
