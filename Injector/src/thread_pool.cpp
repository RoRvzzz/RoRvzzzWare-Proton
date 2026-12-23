#include "thread_pool.h"

#include <vector>
#include <cstring>

#ifndef STATUS_INFO_LENGTH_MISMATCH
#define STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004L)
#endif

using set_io_completion_fn = NTSTATUS(NTAPI*)(HANDLE, PVOID, PVOID, NTSTATUS, ULONG_PTR);

static HANDLE find_completion_handle(HANDLE process)
{
    std::vector<uint8_t> buffer(0x20000);
    ULONG returned = 0;
    NTSTATUS status = STATUS_INFO_LENGTH_MISMATCH;

    while (status == STATUS_INFO_LENGTH_MISMATCH) {
        status = NtQueryInformationProcess(process, (PROCESSINFOCLASS)51,
            buffer.data(), (ULONG)buffer.size(), &returned);

        if (status == STATUS_INFO_LENGTH_MISMATCH)
            buffer.resize(returned ? returned + 0x1000 : buffer.size() * 2);
    }

    if (!NT_SUCCESS(status))
        return nullptr;

    auto* snapshot = (handle_snapshot*)buffer.data();
    if (!snapshot->count)
        return nullptr;

    std::vector<uint8_t> type_buffer(0x4000);
    auto* type = (object_type_info*)type_buffer.data();

    for (ULONG_PTR i = 0; i < snapshot->count; i++) {
        HANDLE duplicate = nullptr;

        if (!DuplicateHandle(process, snapshot->entries[i].handle, GetCurrentProcess(),
            &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS))
            continue;

        memset(type_buffer.data(), 0, type_buffer.size());

        status = NtQueryObject(duplicate, (OBJECT_INFORMATION_CLASS)2,
            type_buffer.data(), (ULONG)type_buffer.size(), nullptr);

        if (NT_SUCCESS(status) && type->type_name.Buffer &&
            wcscmp(type->type_name.Buffer, L"IoCompletion") == 0)
            return duplicate;

        CloseHandle(duplicate);
    }

    return nullptr;
}

static PVOID find_zero_block(HANDLE process, SIZE_T needed)
{
    MEMORY_BASIC_INFORMATION info{};
    uintptr_t address = 0;

    while (VirtualQueryEx(process, (LPCVOID)address, &info, sizeof(info)) == sizeof(info)) {
        address = (uintptr_t)info.BaseAddress + info.RegionSize;

        if (info.State != MEM_COMMIT)
            continue;

        if ((info.Protect & 0xFF) != PAGE_READWRITE)
            continue;

        if (info.RegionSize < needed)
            continue;

        std::vector<uint8_t> chunk(0x1000);
        uintptr_t region = (uintptr_t)info.BaseAddress;

        for (SIZE_T offset = 0; offset < info.RegionSize; offset += chunk.size()) {
            SIZE_T left = info.RegionSize - offset;
            SIZE_T take = left < chunk.size() ? left : chunk.size();
            SIZE_T got = 0;

            if (!ReadProcessMemory(process, (LPCVOID)(region + offset), chunk.data(), take, &got))
                break;

            for (SIZE_T i = 0; i + needed <= got; i++) {
                bool zero = true;

                for (SIZE_T j = 0; j < needed; j++) {
                    if (chunk[i + j] != 0) {
                        zero = false;
                        break;
                    }
                }

                if (zero)
                    return (PVOID)(region + offset + i);
            }
        }
    }

    return nullptr;
}

bool running_under_wine()
{
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
}

bool run_in_remote_thread(HANDLE process, PVOID function, DWORD* exit_code)
{
    if (!process || !function)
        return false;

    DWORD thread_id = 0;
    HANDLE thread = CreateRemoteThread(process, nullptr, 0, (LPTHREAD_START_ROUTINE)function,
        nullptr, 0, &thread_id);
    if (!thread)
        return false;

    DWORD wait = WaitForSingleObject(thread, 15000);
    if (exit_code && wait == WAIT_OBJECT_0)
        GetExitCodeThread(thread, exit_code);

    CloseHandle(thread);
    return true;
}

bool run_in_thread_pool(HANDLE process, PVOID function)
{
    if (!process || !function)
        return false;

    if (running_under_wine())
        return false;

    HANDLE completion = find_completion_handle(process);
    if (!completion)
        return false;

    PVOID block = find_zero_block(process, sizeof(tp_direct));
    if (!block) {
        CloseHandle(completion);
        return false;
    }

    tp_direct direct{};
    direct.callback = function;

    if (!WriteProcessMemory(process, block, &direct, sizeof(direct), nullptr)) {
        CloseHandle(completion);
        return false;
    }

    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (!ntdll) {
        CloseHandle(completion);
        return false;
    }

    auto set_io_completion = (set_io_completion_fn)GetProcAddress(ntdll, "NtSetIoCompletion");
    if (!set_io_completion) {
        CloseHandle(completion);
        return false;
    }

    NTSTATUS status = set_io_completion(completion, block, nullptr, 0, 0);

    CloseHandle(completion);
    return NT_SUCCESS(status);
}
