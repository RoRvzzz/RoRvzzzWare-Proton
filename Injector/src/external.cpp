#include "external.h"

#include <Psapi.h>
#include <TlHelp32.h>
#include <atomic>
#include <vector>

#include "process.h"
#include "shellcode.h"

#define HOOK_SENTINEL 0x10000000000ull
#define STATUS_DENIED ((NTSTATUS)0xC0000022L)

static const std::vector<uint8_t> open_process_stub = {
    0x49, 0x89, 0xCA,
    0xB8, 0x26, 0x00, 0x00, 0x00,
    0x0F, 0x05,
    0xC3
};

#pragma optimize("", off)
__declspec(noinline) static NTSTATUS NTAPI nt_open_process_hook(
    PHANDLE process_handle,
    ACCESS_MASK desired_access,
    POBJECT_ATTRIBUTES object_attributes,
    PCLIENT_ID client_id)
{
    auto* ctx = (hook_context*)HOOK_SENTINEL;

    if (client_id && desired_access == MAXIMUM_ALLOWED)
        return STATUS_DENIED;

    return ctx->original(process_handle, desired_access, object_attributes, client_id);
}
#pragma optimize("", on)

static bool is_elevated(HANDLE process)
{
    HANDLE token = nullptr;

    if (!OpenProcessToken(process, TOKEN_QUERY, &token))
        return false;

    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    bool elevated = false;

    if (GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size))
        elevated = elevation.TokenIsElevated != 0;

    CloseHandle(token);
    return elevated;
}

static bool is_native(HANDLE process)
{
    BOOL wow64 = FALSE;

    if (!IsWow64Process(process, &wow64))
        return false;

    return wow64 == FALSE;
}

static void scan_targets(std::vector<DWORD>& out)
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);

    if (!Process32FirstW(snapshot, &entry)) {
        CloseHandle(snapshot);
        return;
    }

    do {
        DWORD pid = entry.th32ProcessID;

        if (pid == 0 || pid == 4)
            continue;

        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process)
            continue;

        if (is_native(process) && !is_elevated(process))
            out.push_back(pid);

        CloseHandle(process);
    } while (Process32NextW(snapshot, &entry));

    CloseHandle(snapshot);
}

static bool hook_one(DWORD pid, DWORD target_pid, const std::vector<uint8_t>& stub)
{
    HANDLE process = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    if (!process)
        return false;

    HMODULE local_ntdll = GetModuleHandleA("ntdll.dll");
    uintptr_t target = local_ntdll ? (uintptr_t)GetProcAddress(local_ntdll, "NtOpenProcess") : 0;

    if (!target) {
        CloseHandle(process);
        return false;
    }

    uintptr_t hook_page = (uintptr_t)VirtualAllocEx(process, nullptr, 0x1000,
        MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);

    uintptr_t shared = (uintptr_t)VirtualAllocEx(process, nullptr, sizeof(hook_context),
        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);

    uintptr_t syscall_stub = (uintptr_t)VirtualAllocEx(process, nullptr, open_process_stub.size() + 0x100,
        MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);

    if (!hook_page || !shared || !syscall_stub) {
        CloseHandle(process);
        return false;
    }

    WriteProcessMemory(process, (PVOID)syscall_stub, open_process_stub.data(), open_process_stub.size(), nullptr);

    hook_context ctx{};
    ctx.target_pid = target_pid;
    ctx.original = (open_process_fn)syscall_stub;

    WriteProcessMemory(process, (PVOID)shared, &ctx, sizeof(ctx), nullptr);

    auto code = stub;
    rebase_pointer(code, HOOK_SENTINEL, shared);

    WriteProcessMemory(process, (PVOID)hook_page, code.data(), code.size(), nullptr);

    DWORD old = 0;
    VirtualProtectEx(process, (PVOID)hook_page, 0x1000, PAGE_EXECUTE_READ, &old);

    auto jump = make_jump(target, hook_page);

    VirtualProtectEx(process, (PVOID)target, 0x1000, PAGE_EXECUTE_READWRITE, &old);
    WriteProcessMemory(process, (PVOID)target, jump.data(), jump.size(), nullptr);
    VirtualProtectEx(process, (PVOID)target, 0x1000, old, &old);

    CloseHandle(process);
    return true;
}

struct hook_job {
    DWORD pid;
    DWORD target_pid;
    const std::vector<uint8_t>* stub;
    std::atomic<int>* hooked;
};

static DWORD WINAPI hook_thread(LPVOID param)
{
    auto* job = (hook_job*)param;

    if (hook_one(job->pid, job->target_pid, *job->stub))
        (*job->hooked)++;

    delete job;
    return 0;
}

int hook_external_scanners()
{
    DWORD target = find_process("RobloxPlayerBeta.exe");
    DWORD self = GetCurrentProcessId();

    std::vector<DWORD> targets;
    scan_targets(targets);

    auto stub = copy_function((uintptr_t)nt_open_process_hook);

    std::atomic<int> hooked{ 0 };
    std::vector<HANDLE> threads;
    threads.reserve(targets.size());

    for (DWORD pid : targets) {
        if (pid == target || pid == self)
            continue;

        auto* job = new hook_job{ pid, target, &stub, &hooked };
        HANDLE thread = CreateThread(nullptr, 0, hook_thread, job, 0, nullptr);

        if (thread)
            threads.push_back(thread);
        else
            delete job;
    }

    for (size_t i = 0; i < threads.size(); i += MAXIMUM_WAIT_OBJECTS) {
        size_t left = threads.size() - i;
        DWORD batch = (DWORD)(left > MAXIMUM_WAIT_OBJECTS ? MAXIMUM_WAIT_OBJECTS : left);

        WaitForMultipleObjects(batch, threads.data() + i, TRUE, INFINITE);
    }

    for (HANDLE thread : threads)
        CloseHandle(thread);

    return hooked.load();
}
