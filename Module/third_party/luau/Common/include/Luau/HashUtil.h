#pragma once

#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <type_traits>
#include <utility>

namespace Luau
{

struct DenseHashPointer
{
    size_t operator()(const void* key) const
    {
        uint64_t u = static_cast<uint64_t>(uintptr_t(key));
        u *= 0xbf58476d1ce4e5b9u;
        u ^= u >> 31;
        return static_cast<size_t>(u);
    }
};

struct DenseHashAddress
{
    size_t operator()(const void* key) const noexcept
    {
        return uintptr_t(key);
    }
};

namespace detail
{

template<typename T>
using DenseHashDefault = std::conditional_t<std::is_same_v<T, void*> || std::is_same_v<T, const void*>, DenseHashAddress, std::hash<T>>;

}

inline void hashCombine(size_t& seed, size_t hash)
{
    seed ^= hash + 0x9e3779b9 + (seed << 6) + (seed >> 2);
}

template<typename T1, typename T2, typename H1 = detail::DenseHashDefault<T1>, typename H2 = detail::DenseHashDefault<T2>>
struct PairHash
{
    std::size_t operator()(const std::pair<T1, T2>& p) const noexcept
    {
        std::size_t seed = 0;
        hashCombine(seed, h1(p.first));
        hashCombine(seed, h2(p.second));
        return seed;
    }

private:
    H1 h1;
    H2 h2;
};

}
