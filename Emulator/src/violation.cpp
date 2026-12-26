#include "violation.hpp"
#include "config.hpp"
#include "profile.hpp"
#include "state.hpp"
#include "win.hpp"

#include <atomic>
#include <cstring>

namespace violation {

namespace {

constexpr size_t JOB_END_DELTA = 8;
constexpr size_t JOB_SCRIPT_CONTEXT = 0x1C0;
constexpr size_t JOB_STRIDE = 0x18;
constexpr size_t JOB_SCAN = 64;
constexpr size_t ARBITER_TO_DATAMODEL = 0x1F0;
constexpr size_t CHILDREN = 0x70;
constexpr size_t SCRIPT_CONTEXT_FROM_CHILD = 0x440;
constexpr uint32_t PING_HEALTHY = 0x7;

std::atomic<bool> g_ctx_found{false};
std::atomic<uint8_t> g_req_bypass{0};
std::atomic<uint32_t> g_state_mode{0};
std::atomic<uint32_t> g_lua_flags0{0};
std::atomic<uint32_t> g_lua_flags1{0};
std::atomic<uint32_t> g_ping_mask{0};
std::atomic<uint32_t> g_fixes_applied{0};

bool committed_rw(uintptr_t addr, size_t size, bool& already_writable) {
    already_writable = false;
    if (addr < 0x10000 || addr > 0x00007FFFFFFFFFFFULL) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) != sizeof(mbi)) {
        return false;
    }
    if (mbi.State != MEM_COMMIT || mbi.RegionSize == 0) return false;
    uintptr_t start = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
    uintptr_t end = start + mbi.RegionSize;
    if (!(addr >= start && (addr + size) >= addr && (addr + size) <= end)) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    DWORD prot = mbi.Protect & 0xFF;
    already_writable = (prot == PAGE_READWRITE || prot == PAGE_WRITECOPY ||
                        prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY);
    return true;
}

bool committed(uintptr_t addr, size_t size) {
    bool unused = false;
    return committed_rw(addr, size, unused);
}

bool safe_copy_in(uintptr_t addr, void* out, size_t size) {
    if (!committed(addr, size)) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(addr), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_copy_out(uintptr_t addr, const void* in, size_t size) {
    bool writable = false;
    if (!committed_rw(addr, size, writable)) return false;
    if (writable) {
        __try {
            std::memcpy(reinterpret_cast<void*>(addr), in, size);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<LPVOID>(addr), size, PAGE_READWRITE, &old)) return false;
    bool ok = false;
    __try {
        std::memcpy(reinterpret_cast<void*>(addr), in, size);
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    DWORD tmp = 0;
    VirtualProtect(reinterpret_cast<LPVOID>(addr), size, old, &tmp);
    return ok;
}

bool read_u64(uintptr_t addr, uint64_t& out) {
    return safe_copy_in(addr, &out, 8);
}

bool read_u32(uintptr_t addr, uint32_t& out) {
    return safe_copy_in(addr, &out, 4);
}

bool read_u8(uintptr_t addr, uint8_t& out) {
    return safe_copy_in(addr, &out, 1);
}

bool write_u8(uintptr_t addr, uint8_t value) {
    return safe_copy_out(addr, &value, 1);
}

bool write_u32(uintptr_t addr, uint32_t value) {
    return safe_copy_out(addr, &value, 4);
}

uintptr_t decrypt_lua_state(uintptr_t slot_addr, uint64_t raw) {
    uint32_t key = static_cast<uint32_t>(slot_addr);
    uint32_t lo = static_cast<uint32_t>(raw) ^ key;
    uint32_t hi = static_cast<uint32_t>(raw >> 32) ^ key;
    return (static_cast<uintptr_t>(hi) << 32) | static_cast<uintptr_t>(lo);
}

bool plausible_script_context(uintptr_t ctx) {
    uint8_t bypass = 0;
    uint32_t mode = 0;
    if (!read_u8(ctx + profile::REQUIRE_BYPASS, bypass)) return false;
    if (!read_u32(ctx + profile::STATE_MODE, mode)) return false;
    return bypass <= 1 && mode <= 16;
}

void tick() {
    uintptr_t base = reinterpret_cast<uintptr_t>(state::base());
    if (base == 0) return;
    uintptr_t ctx = 0;
    if (!from_heartbeat_job(base, ctx) && !from_arbiter(base, ctx)) {
        g_ctx_found.store(false, std::memory_order_release);
        return;
    }
    g_ctx_found.store(true, std::memory_order_release);

    uint8_t bypass = 0;
    if (read_u8(ctx + profile::REQUIRE_BYPASS, bypass)) {
        g_req_bypass.store(bypass, std::memory_order_release);
    }

    uint32_t mode = 0;
    if (read_u32(ctx + profile::STATE_MODE, mode)) {
        g_state_mode.store(mode, std::memory_order_release);
    }

    for (size_t idx = 0; idx < 2; ++idx) {
        size_t slot_off = profile::LUA_STATE_SLOTS[idx];
        uintptr_t slot_addr = ctx + slot_off;
        uint64_t raw = 0;
        if (!read_u64(slot_addr, raw)) continue;
        uintptr_t lua_state = decrypt_lua_state(slot_addr, raw);
        uint64_t global = 0;
        if (!read_u64(lua_state + profile::LUA_STATE_GLOBAL, global)) continue;
        uintptr_t flags_addr = static_cast<uintptr_t>(global) + profile::GLOBAL_DET_FLAGS;
        uint32_t flags = 0;
        if (!read_u32(flags_addr, flags)) continue;
        if (idx == 0)
            g_lua_flags0.store(flags, std::memory_order_release);
        else
            g_lua_flags1.store(flags, std::memory_order_release);
        g_ping_mask.store((flags >> 28) & 0xFu, std::memory_order_release);
    }
}

DWORD WINAPI fixer_thread(LPVOID) {
    state::add_hidden_tid(GetCurrentThreadId());
    for (;;) {
        tick();
        Sleep(250);
    }
}

}

bool scan_job_range(uint64_t begin, uint64_t end, uintptr_t& ctx_out) {
    if (begin == 0 || end <= begin || (end - begin) > JOB_STRIDE * JOB_SCAN) return false;
    for (uintptr_t at = static_cast<uintptr_t>(begin); at < static_cast<uintptr_t>(end); at += 8) {
        uint64_t job = 0;
        if (!read_u64(at, job)) continue;
        uint64_t ctx = 0;
        if (read_u64(static_cast<uintptr_t>(job) + JOB_SCRIPT_CONTEXT, ctx) &&
            plausible_script_context(static_cast<uintptr_t>(ctx))) {
            ctx_out = static_cast<uintptr_t>(ctx);
            return true;
        }
    }
    return false;
}

bool from_heartbeat_job(uintptr_t base, uintptr_t& ctx_out) {
    if constexpr (profile::RAW_TASKSCHEDULER == 0) return false;
    uint64_t v0 = 0, v1 = 0;
    if (read_u64(base + profile::RAW_TASKSCHEDULER, v0) &&
        read_u64(base + profile::RAW_TASKSCHEDULER + JOB_END_DELTA, v1) && scan_job_range(v0, v1, ctx_out)) {
        return true;
    }

    uint64_t scheduler = v0;
    if (scheduler == 0) return false;
    uint64_t begin = 0, end = 0;
    if (!read_u64(static_cast<uintptr_t>(scheduler) + profile::JOB_START, begin)) return false;
    if (!read_u64(static_cast<uintptr_t>(scheduler) + profile::JOB_START + JOB_END_DELTA, end)) return false;
    return scan_job_range(begin, end, ctx_out);
}

bool from_arbiter(uintptr_t base, uintptr_t& ctx_out) {
    uint64_t arbiter = 0;
    if (!read_u64(base + profile::RAW_TASKSCHEDULER, arbiter)) return false;
    uint64_t native = 0;
    if (!read_u64(static_cast<uintptr_t>(arbiter) + ARBITER_TO_DATAMODEL, native)) return false;
    uintptr_t instance = static_cast<uintptr_t>(native) + ARBITER_TO_DATAMODEL;
    uint64_t children_root = 0;
    if (!read_u64(instance + CHILDREN, children_root) &&
        !read_u64(static_cast<uintptr_t>(native) + CHILDREN, children_root)) {
        return false;
    }
    uint64_t first_child = 0;
    if (!read_u64(static_cast<uintptr_t>(children_root), first_child)) return false;
    uint64_t ctx = 0;
    if (!read_u64(static_cast<uintptr_t>(first_child) + SCRIPT_CONTEXT_FROM_CHILD, ctx)) return false;
    if (!plausible_script_context(static_cast<uintptr_t>(ctx))) return false;
    ctx_out = static_cast<uintptr_t>(ctx);
    return true;
}

void spawn() {
    if (!config::violation_enable()) return;
    HANDLE t = CreateThread(nullptr, 0, fixer_thread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}

void snapshot(Snapshot& out) {
    out.ctx_found = g_ctx_found.load(std::memory_order_acquire);
    out.require_bypass = g_req_bypass.load(std::memory_order_acquire);
    out.state_mode = g_state_mode.load(std::memory_order_acquire);
    out.lua_flags[0] = g_lua_flags0.load(std::memory_order_acquire);
    out.lua_flags[1] = g_lua_flags1.load(std::memory_order_acquire);
    out.ping_mask = g_ping_mask.load(std::memory_order_acquire);
    out.fixes_applied = g_fixes_applied.load(std::memory_order_acquire);
}

}
