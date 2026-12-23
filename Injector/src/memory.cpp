#include "memory.h"
#include "ntdll.h"

#include <vector>
#include <cstring>
#include <cstdio>

static bool read_section_header(HANDLE process, uintptr_t base, const char* section_name, IMAGE_SECTION_HEADER& out)
{
    IMAGE_DOS_HEADER dos{};
    if (!ReadProcessMemory(process, (LPCVOID)base, &dos, sizeof(dos), nullptr))
        return false;

    if (dos.e_magic != IMAGE_DOS_SIGNATURE)
        return false;

    uintptr_t nt_address = base + dos.e_lfanew;

    IMAGE_NT_HEADERS nt{};
    if (!ReadProcessMemory(process, (LPCVOID)nt_address, &nt, sizeof(nt), nullptr))
        return false;

    WORD count = nt.FileHeader.NumberOfSections;
    if (!count || count > 0x60)
        return false;

    uintptr_t table = nt_address + FIELD_OFFSET(IMAGE_NT_HEADERS, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;

    std::vector<IMAGE_SECTION_HEADER> sections(count);
    if (!ReadProcessMemory(process, (LPCVOID)table, sections.data(), count * sizeof(IMAGE_SECTION_HEADER), nullptr))
        return false;

    for (WORD i = 0; i < count; i++) {
        if (strncmp((const char*)sections[i].Name, section_name, IMAGE_SIZEOF_SHORT_NAME) == 0) {
            out = sections[i];
            return true;
        }
    }

    return false;
}

bool write_bytes(HANDLE process, uintptr_t address, const std::vector<uint8_t>& bytes, DWORD protect)
{
    if (!address || bytes.empty())
        return false;

    DWORD old = 0;
    if (!VirtualProtectEx(process, (PVOID)address, bytes.size(), protect, &old))
        return false;

    SIZE_T written = 0;
    BOOL ok = WriteProcessMemory(process, (PVOID)address, bytes.data(), bytes.size(), &written);

    DWORD ignored = 0;
    VirtualProtectEx(process, (PVOID)address, bytes.size(), old, &ignored);

    return ok && written == bytes.size();
}

bool remap_section(HANDLE process, uintptr_t base, const char* section_name)
{
    IMAGE_SECTION_HEADER header{};
    if (!read_section_header(process, base, section_name, header))
        return false;

    uintptr_t start = base + header.VirtualAddress;
    SIZE_T size = header.Misc.VirtualSize;

    if (!start || !size)
        return false;

    std::vector<uint8_t> original(size);
    if (!ReadProcessMemory(process, (LPCVOID)start, original.data(), size, nullptr))
        return false;

    if (!NT_SUCCESS(NtUnmapViewOfSection(process, (PVOID)start)))
        return false;

    PVOID mapped = VirtualAllocEx(process, (PVOID)start, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!mapped)
        return false;

    if (!WriteProcessMemory(process, mapped, original.data(), size, nullptr))
        return false;

    DWORD old = 0;
    VirtualProtectEx(process, mapped, size, PAGE_EXECUTE_READ, &old);

    return true;
}

bool remap_section_file(HANDLE process, uintptr_t base, const char* section_name)
{
    IMAGE_SECTION_HEADER header{};
    if (!read_section_header(process, base, section_name, header))
        return false;

    uintptr_t start = base + header.VirtualAddress;
    SIZE_T size = header.Misc.VirtualSize;

    if (!start || !size)
        return false;

    std::vector<uint8_t> original(size);
    if (!ReadProcessMemory(process, (LPCVOID)start, original.data(), size, nullptr))
        return false;

    char temp_path[MAX_PATH]{};
    char temp_file[MAX_PATH]{};

    if (!GetTempPathA(MAX_PATH, temp_path))
        return false;

    if (!GetTempFileNameA(temp_path, "rem", 0, temp_file))
        return false;

    HANDLE file = CreateFileA(temp_file, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_TEMPORARY, nullptr);

    if (file == INVALID_HANDLE_VALUE)
        return false;

    DWORD written = 0;
    if (!WriteFile(file, original.data(), (DWORD)size, &written, nullptr)) {
        CloseHandle(file);
        DeleteFileA(temp_file);
        return false;
    }

    FlushFileBuffers(file);

    HANDLE section = nullptr;
    LARGE_INTEGER maximum{};
    maximum.QuadPart = size;

    NTSTATUS status = NtCreateSection(&section, SECTION_ALL_ACCESS, nullptr, &maximum,
        PAGE_EXECUTE_WRITECOPY, SEC_COMMIT, file);

    if (!NT_SUCCESS(status)) {
        CloseHandle(file);
        DeleteFileA(temp_file);
        return false;
    }

    status = NtUnmapViewOfSection(process, (PVOID)start);

    if (!NT_SUCCESS(status)) {
        CloseHandle(section);
        CloseHandle(file);
        DeleteFileA(temp_file);
        return false;
    }

    PVOID target = (PVOID)start;
    SIZE_T view = 0;

    status = NtMapViewOfSection(section, process, &target, 0, 0, nullptr, &view,
        ViewUnmap, 0, PAGE_EXECUTE_WRITECOPY);

    CloseHandle(section);
    CloseHandle(file);
    DeleteFileA(temp_file);

    if (!NT_SUCCESS(status))
        return false;

    DWORD old = 0;
    VirtualProtectEx(process, target, view, PAGE_EXECUTE_READ, &old);

    return true;
}
