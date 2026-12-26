#pragma once

#include "core/roblox/offsets/update.hpp"

#include <Windows.h>

#include <lstate.h>

namespace Utils
{
inline bool IsInGame(uintptr_t DataModel)
{
    __try
    {
        return DataModel && *reinterpret_cast<int64_t*>(DataModel + ClientOffsets::DataModel::PlaceId) > 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

inline bool SafeReadPtr(uintptr_t addr, uintptr_t& out) noexcept
{
    if (addr < 0x10000 || addr > 0x7FFFFFFFFFFFULL)
        return false;
    __try
    {
        out = *reinterpret_cast<const uintptr_t*>(addr);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

inline uintptr_t ResolveIdentityStructSafe(uintptr_t* cachedIdentityData = nullptr) noexcept
{
    uintptr_t identityData = 0;
    if (!SafeReadPtr(Offsets::RobloxThread::IdentityPtr, identityData) || !identityData)
    {
        if (cachedIdentityData)
            identityData = *cachedIdentityData;
    }
    if (!identityData)
        return 0;
    if (cachedIdentityData)
        *cachedIdentityData = identityData;

    __try
    {
        return Roblox::GetIdentityStruct(identityData);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

inline bool ReadIdentityCapsSafe(uintptr_t identityStruct, uint64_t& outIdentity, uint64_t& outCaps) noexcept
{
    if (identityStruct < 0x10000 || identityStruct > 0x7FFFFFFFFFFFULL)
        return false;
    __try
    {
        outIdentity = *reinterpret_cast<const uint64_t*>(identityStruct);
        outCaps = *reinterpret_cast<const uint64_t*>(identityStruct + Offsets::Capabilities::Capabilities);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

inline bool WriteIdentityCapsSafe(uintptr_t identityStruct, uint64_t identity, uint64_t caps) noexcept
{
    if (identityStruct < 0x10000 || identityStruct > 0x7FFFFFFFFFFFULL)
        return false;
    __try
    {
        *reinterpret_cast<uint64_t*>(identityStruct) = identity;
        *reinterpret_cast<uint64_t*>(identityStruct + Offsets::Capabilities::Capabilities) = caps;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

inline bool SafeWriteByte(uintptr_t addr, uint8_t value) noexcept
{
    if (addr < 0x10000 || addr > 0x7FFFFFFFFFFFULL)
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    __try
    {
        *reinterpret_cast<uint8_t*>(addr) = value;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
}
