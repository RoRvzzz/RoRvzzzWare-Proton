#pragma once

#include <Windows.h>
#include <string>

struct inject_context {
    char dll_path[MAX_PATH];
    decltype(&LoadLibraryA) load_library;
};

bool inject_dll(HANDLE process, const std::string& dll_name);
