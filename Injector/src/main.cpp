#include <Windows.h>
#include <cstdio>
#include <io.h>
#include <Psapi.h>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <numeric>
#include <random>
#include <vector>

#include "patches.h"
#include "process.h"
#include "memory.h"
#include "shellcode.h"
#include "inject.h"
#include "external.h"

#define TARGET_EXE "RobloxPlayerBeta.exe"
#define TARGET_DLL "RobloxPlayerBeta.dll"
#define MODULE_DLL "Module.dll"

static void pause_if_interactive()
{
    const char* nopause = getenv("INTEG_NO_PAUSE");
    if (nopause && nopause[0] == '1')
        return;
    if (_isatty(_fileno(stdin)))
    {
        printf("press enter to close\n");
        getchar();
    }
}

static void die(const char* message)
{
    printf("[!] %s\n", message);
    pause_if_interactive();
    exit(1);
}

int main(int argc, char** argv)
{
    SetConsoleTitleA("Integ Injector - Latest Version");

    const char* logp = getenv("INTEG_LOG");
    if (logp && logp[0]) {
        freopen(logp, "w", stdout);
        setvbuf(stdout, nullptr, _IONBF, 0);
    }

    const char* module_dll = (argc > 2 && argv[2] && argv[2][0]) ? argv[2] : MODULE_DLL;

    DWORD pid = 0;
    HANDLE process = nullptr;
    uintptr_t module = 0;

    if (argc > 1) {
        pid = (DWORD)strtoul(argv[1], nullptr, 10);
        if (!pid)
            die("roblox aint running start it first");
        process = OpenProcess(PROCESS_ALL_ACCESS & ~PROCESS_TERMINATE, FALSE, pid);
        if (!process)
            die("OpenProcess failed run this as admin");
        module = module_base(process, TARGET_DLL);
    } else {
        std::vector<DWORD> pids = find_processes(TARGET_EXE);
        const char* prefix = getenv("WINEPREFIX");
        printf("[*] found %zu %s process(es) (WINEPREFIX=%s)\n", pids.size(), TARGET_EXE,
            prefix && prefix[0] ? prefix : "default");
        if (pids.empty())
            die("no RobloxPlayerBeta.exe in THIS Wine prefix. Under Wine/Proton the injector only "
                "sees processes of its own prefix/wineserver: start Roblox first, and run the injector "
                "with the same WINEPREFIX and wine/proton build as the game (the launcher's Inject "
                "button detects this automatically).");
        for (DWORD candidate : pids) {
            HANDLE h = OpenProcess(PROCESS_ALL_ACCESS & ~PROCESS_TERMINATE, FALSE, candidate);
            if (!h) {
                printf("    pid %lu: OpenProcess failed (err %lu)\n", candidate, GetLastError());
                continue;
            }
            char image[MAX_PATH * 2]{};
            DWORD image_len = sizeof(image);
            if (!QueryFullProcessImageNameA(h, 0, image, &image_len))
                strcpy(image, "?");
            HMODULE mods[1024];
            DWORD needed = 0;
            DWORD count = 0;
            if (EnumProcessModulesEx(h, mods, sizeof(mods), &needed, LIST_MODULES_ALL))
                count = needed / sizeof(HMODULE);
            printf("    pid %lu: %lu modules, image %s\n", candidate, count, image);
            uintptr_t base = module_base(h, TARGET_DLL);
            if (base) {
                pid = candidate;
                process = h;
                module = base;
                break;
            }
            CloseHandle(h);
        }
        if (!pid)
            die("RobloxPlayerBeta.dll (anti-cheat module) is not loaded yet. "
                "It only loads once you JOIN A GAME/experience - do that first, then inject.");
    }

    printf("[*] pid %lu\n", pid);
    if (!module)
        die("RobloxPlayerBeta.dll not found wrong pid?");

    printf("[*] %s at 0x%llX\n", TARGET_DLL, (unsigned long long)module);

    const char* dry = getenv("INTEG_DRY_RUN");
    if (dry && dry[0] == '1') {
        printf("[*] dry run: target found, not touching it\n");
        CloseHandle(process);
        return 0;
    }

    int hooked = hook_external_scanners();
    printf("[*] external scanners hooked: %d\n", hooked);
    suspend_threads(pid, true);

    if (remap_section(process, module, ".byfron"))
        printf("[+] .byfron remapped as private memory\n");
    else
        printf("[!] .byfron remap failed continuing anyway\n");

    auto groups = GetPatches();
    std::vector<std::pair<uintptr_t, std::vector<uint8_t>>> patches;
    for (const Patch& group : groups) {
        for (uintptr_t rva : group.rvas)
            patches.emplace_back(rva, group.bytes);
    }

    const size_t count = patches.size();

    std::vector<size_t> order(count);
    std::iota(order.begin(), order.end(), 0);
    std::mt19937 rng((unsigned)std::chrono::high_resolution_clock::now().time_since_epoch().count());
    std::shuffle(order.begin(), order.end(), rng);

    int applied = 0;

    for (size_t index : order) {
        if (write_bytes(process, module + patches[index].first, patches[index].second))
            applied++;
    }

    printf("[+] patches applied %d/%zu\n", applied, count);

    suspend_threads(pid, false);

    if (!inject_dll(process, module_dll)) {
        CloseHandle(process);
        char failure[256]{};
        snprintf(failure, sizeof(failure),
            "injection failed: %s was not loaded (see the [!] inject: line above for the failing step)", module_dll);
        die(failure);
    }

    printf("[+] %s injected good boy told ya this was tuffn", module_dll);

    CloseHandle(process);
    pause_if_interactive();

    return 0;
}
