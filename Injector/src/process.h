#pragma once

#include <Windows.h>
#include <cstdint>
#include <vector>

DWORD find_process(const char* exe_name);
std::vector<DWORD> find_processes(const char* exe_name);
uintptr_t module_base(HANDLE process, const char* module_name);
uintptr_t remote_export(HANDLE process, uintptr_t module, const char* name);
void set_path_acl(const char* path, bool allow);
