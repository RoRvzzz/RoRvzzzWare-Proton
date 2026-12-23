#pragma once

#include <Windows.h>
#include <winternl.h>
#include <cstdint>

struct tp_task {
    void* callbacks;
    uint32_t numa_node;
    uint8_t ideal_processor;
    char padding[3];
    LIST_ENTRY list_entry;
};

struct tp_direct {
    tp_task task;
    uint64_t lock;
    LIST_ENTRY io_completion_list;
    void* callback;
    uint32_t numa_node;
    uint8_t ideal_processor;
    char padding[3];
};

struct handle_table_entry {
    HANDLE handle;
    ULONG_PTR handle_count;
    ULONG_PTR pointer_count;
    ACCESS_MASK granted_access;
    ULONG object_type_index;
    ULONG handle_attributes;
    ULONG reserved;
};

struct handle_snapshot {
    ULONG_PTR count;
    ULONG_PTR reserved;
    handle_table_entry entries[1];
};

struct object_type_info {
    UNICODE_STRING type_name;
};

static_assert(sizeof(tp_direct) == 72, "size change check tp_direct");

bool run_in_thread_pool(HANDLE process, PVOID function);
bool running_under_wine();
bool run_in_remote_thread(HANDLE process, PVOID function, DWORD* exit_code);
