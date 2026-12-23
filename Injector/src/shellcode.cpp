#include "shellcode.h"

#include <TlHelp32.h>
#include <cstring>

std::vector<uint8_t> copy_function(uintptr_t function)
{
    std::vector<uint8_t> code;

    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery((LPCVOID)function, &info, sizeof(info)))
        return code;

    uintptr_t region_end = (uintptr_t)info.BaseAddress + info.RegionSize;
    uintptr_t available = region_end - function;
    size_t limit = available < 0x400 ? (size_t)available : 0x400;

    const uint8_t* bytes = (const uint8_t*)function;

    for (size_t i = 0; i < limit; i++) {
        code.push_back(bytes[i]);

        size_t size = code.size();
        if (size >= 3 && code[size - 1] == 0xCC && code[size - 2] == 0xCC && code[size - 3] == 0xCC) {
            code.resize(size - 3);
            break;
        }
    }

    return code;
}

void rebase_pointer(std::vector<uint8_t>& code, uint64_t placeholder, uint64_t replacement)
{
    if (code.size() < 10)
        return;

    for (size_t i = 0; i + 10 <= code.size(); i++) {
        if ((code[i] == 0x48 || code[i] == 0x49) && code[i + 1] >= 0xB8 && code[i + 1] <= 0xBF) {
            uint64_t immediate = 0;
            memcpy(&immediate, &code[i + 2], sizeof(immediate));

            if (immediate == placeholder) {
                memcpy(&code[i + 2], &replacement, sizeof(replacement));
                i += 9;
            }

            continue;
        }

        if (code[i] == 0xA1 || code[i] == 0xA2 || code[i] == 0xA3) {
            uint64_t immediate = 0;
            memcpy(&immediate, &code[i + 1], sizeof(immediate));

            if (immediate == placeholder) {
                memcpy(&code[i + 1], &replacement, sizeof(replacement));
                i += 8;
            }
        }
    }
}

std::vector<uint8_t> make_jump(uint64_t from, uint64_t to)
{
    int64_t delta = (int64_t)to - (int64_t)from - 5;

    if (delta >= INT32_MIN && delta <= INT32_MAX) {
        std::vector<uint8_t> jump(5);
        jump[0] = 0xE9;

        int32_t relative = (int32_t)delta;
        memcpy(&jump[1], &relative, sizeof(relative));

        return jump;
    }

    std::vector<uint8_t> jump(14);
    jump[0] = 0xFF;
    jump[1] = 0x25;

    memcpy(&jump[6], &to, sizeof(to));

    return jump;
}

void suspend_threads(DWORD pid, bool suspend)
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return;

    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);

    if (Thread32First(snapshot, &entry)) {
        do {
            if (entry.th32OwnerProcessID != pid)
                continue;

            HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID);

            if (thread) {
                suspend ? SuspendThread(thread) : ResumeThread(thread);
                CloseHandle(thread);
            }
        } while (Thread32Next(snapshot, &entry));
    }

    CloseHandle(snapshot);
}
