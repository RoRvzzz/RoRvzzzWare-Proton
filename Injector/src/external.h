#pragma once

#include <Windows.h>
#include <winternl.h>
#include <vector>

typedef CLIENT_ID* PCLIENT_ID;

using open_process_fn = NTSTATUS(__fastcall*)(
    PHANDLE process_handle,
    ACCESS_MASK desired_access,
    POBJECT_ATTRIBUTES object_attributes,
    PCLIENT_ID client_id);

struct hook_context {
    DWORD target_pid;
    open_process_fn original;
};

int hook_external_scanners();
