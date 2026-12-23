#pragma once

#include <Windows.h>
#include <winternl.h>

#pragma comment(lib, "ntdll.lib")

typedef enum _SECTION_INHERIT {
    ViewShare = 1,
    ViewUnmap = 2
} SECTION_INHERIT;

extern "C" {

NTSTATUS NTAPI NtUnmapViewOfSection(
    HANDLE process,
    PVOID base_address);

NTSTATUS NTAPI NtCreateSection(
    PHANDLE section,
    ACCESS_MASK desired_access,
    POBJECT_ATTRIBUTES object_attributes,
    PLARGE_INTEGER maximum_size,
    ULONG page_protection,
    ULONG allocation_attributes,
    HANDLE file);

NTSTATUS NTAPI NtMapViewOfSection(
    HANDLE section,
    HANDLE process,
    PVOID* base_address,
    ULONG_PTR zero_bits,
    SIZE_T commit_size,
    PLARGE_INTEGER section_offset,
    PSIZE_T view_size,
    SECTION_INHERIT inherit,
    ULONG allocation_type,
    ULONG page_protection);

}
