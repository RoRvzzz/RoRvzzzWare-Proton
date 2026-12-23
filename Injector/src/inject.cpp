#include "inject.h"

#include <filesystem>
#include <cstring>
#include <cstdio>

#include "process.h"
#include "shellcode.h"
#include "thread_pool.h"

#define CONTEXT_SENTINEL 0x1000000000ull

#pragma optimize("", off)
__declspec(noinline) static void loader_stub()
{
    auto* ctx = (inject_context*)CONTEXT_SENTINEL;
    ctx->load_library(ctx->dll_path);
}
#pragma optimize("", on)

bool inject_dll(HANDLE process, const std::string& dll_name)
{
    std::error_code error;
    auto path = std::filesystem::current_path(error) / dll_name;

    if (error || !std::filesystem::exists(path)) {
        printf("[!] inject: %s not found in the injector working directory\n", dll_name.c_str());
        return false;
    }

    std::string full = path.string();

    inject_context ctx{};
    if (full.size() >= sizeof(ctx.dll_path))
        return false;

    strcpy_s(ctx.dll_path, full.c_str());

    uintptr_t remote_ctx = (uintptr_t)VirtualAllocEx(process, nullptr, sizeof(inject_context),
        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);

    if (!remote_ctx) {
        printf("[!] inject: VirtualAllocEx(ctx) failed (err %lu)\n", GetLastError());
        return false;
    }

    uintptr_t kernel32 = module_base(process, "kernel32.dll");
    if (!kernel32) {
        printf("[!] inject: kernel32.dll not found in the target\n");
        return false;
    }

    ctx.load_library = (decltype(&LoadLibraryA))remote_export(process, kernel32, "LoadLibraryA");
    if (!ctx.load_library) {
        printf("[!] inject: LoadLibraryA export not resolved in the target\n");
        return false;
    }

    if (!WriteProcessMemory(process, (PVOID)remote_ctx, &ctx, sizeof(ctx), nullptr))
        return false;

    auto code = copy_function((uintptr_t)loader_stub);

    if (code.size() < 16) {
        printf("[!] inject: loader stub copy too short (%zu bytes)\n", code.size());
        return false;
    }

    rebase_pointer(code, CONTEXT_SENTINEL, remote_ctx);

    uintptr_t remote_code = (uintptr_t)VirtualAllocEx(process, nullptr, code.size(),
        MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);

    if (!remote_code)
        return false;

    if (!WriteProcessMemory(process, (PVOID)remote_code, code.data(), code.size(), nullptr))
        return false;

    if (running_under_wine()) {
        DWORD exit_code = 0;
        if (!run_in_remote_thread(process, (PVOID)remote_code, &exit_code)) {
            printf("[!] inject: CreateRemoteThread failed (err %lu)\n", GetLastError());
            return false;
        }
        printf("[*] loader ran via remote thread (Wine), exit 0x%lX\n", exit_code);
    } else if (!run_in_thread_pool(process, (PVOID)remote_code)) {
        printf("[!] inject: thread-pool dispatch failed (no IoCompletion handle / NtSetIoCompletion)\n");
        return false;
    }

    const ULONGLONG deadline = GetTickCount64() + 10000;
    do {
        if (module_base(process, dll_name.c_str()))
            return true;

        Sleep(10);
    } while (GetTickCount64() < deadline);

    printf("[!] inject: loader ran but %s never appeared in the target (LoadLibraryA failed?)\n", dll_name.c_str());
    return false;
}
