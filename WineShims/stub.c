#include <windows.h>

typedef struct _VALID_CALL_TARGET_INFO {
    ULONG_PTR StartOffset;
    ULONG     Flags;
} VALID_CALL_TARGET_INFO;

BOOL WINAPI SetProcessValidCallTargets(
        HANDLE ProcessHandle,
        PVOID  BaseAddress,
        SIZE_T RegionSize,
        ULONG  Count,
        const VALID_CALL_TARGET_INFO* ValidTargets)
{
    (void)ProcessHandle;
    (void)BaseAddress;
    (void)RegionSize;
    (void)Count;
    (void)ValidTargets;
    return TRUE;
}
