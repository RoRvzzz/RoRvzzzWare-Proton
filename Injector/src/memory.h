#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>
#include <vector>

bool write_bytes(HANDLE process, uintptr_t address, const std::vector<uint8_t>& bytes,
    DWORD protect = PAGE_EXECUTE_READWRITE);

bool remap_section(HANDLE process, uintptr_t base, const char* section_name);
bool remap_section_file(HANDLE process, uintptr_t base, const char* section_name);
