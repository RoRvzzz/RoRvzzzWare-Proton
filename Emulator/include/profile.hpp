#pragma once

#include <cstddef>
#include <cstdint>

namespace profile {

inline constexpr const char* CLIENT_VERSION = "dad5a61e875c45b3";
inline constexpr const char* CLIENT_BUILD = "0.751.0.7511608";
inline constexpr const char* SOURCE_SHA256 = "fccbfea6a91c3f51fe2dfae22c5002b5d5c7ea224afe416eaaf552b72d40311d";
inline constexpr const char* TRAP_PAYLOAD_SHA256 = "fccbfea6a91c3f51fe2dfae22c5002b5d5c7ea224afe416eaaf552b72d40311d";
inline constexpr const char* PAYLOAD_RESTORE_SHA256 = "36579cc5523f50a0773c1e725ec6d27b0a4402dc90597310813359221174e617";
inline constexpr const char* PAYLOAD_ARCHIVE = "payload.zst";

inline constexpr bool PROTECTED_SERVICES_VERIFIED = false;
inline constexpr bool SERVICE_SUCCESS_VALUES_VERIFIED = false;
inline constexpr bool TLS_CALLBACK_ORDER_VERIFIED = false;
inline constexpr bool CHALLENGE_CONSTANTS_VERIFIED = false;
inline constexpr bool ORIGINAL_HOST_HEADERS_VERIFIED = false;
inline constexpr bool RUNTIME_VERIFIED = false;

inline constexpr uint32_t DECRYPTED_IMAGE_SIZE = 0x09980000;
inline constexpr uint32_t IMAGE_SIZE = 0x09977000;
inline constexpr uint32_t ORIGINAL_ENTRY = 0x09975004;
inline constexpr uint32_t IMAGE_TIMESTAMP = 0x07E43E8F;
inline constexpr uint32_t TEXT_RVA = 0x00001000;
inline constexpr uint32_t TEXT_MAP = 0x0693A200;
inline constexpr uint32_t PAYLOAD_TEXT = 0x0693A200;
inline constexpr uint32_t PROFILE_PAD_BYTES = 0x00000200;
inline constexpr uint32_t UNWIND_RVA = 0x09456000;
inline constexpr uint32_t UNWIND_COUNT = 0x00042CB7;
inline constexpr uint32_t LUA_RVA = 0x02019370;
inline constexpr uint32_t PNG_RVA = 0x04E34352;
inline constexpr uint32_t IDENTITY_RVA = 0x0390C860;
inline constexpr uint32_t MUX_RVA = 0x00000000;
inline constexpr uint32_t PROXY_RVA = 0x00000000;
inline constexpr uint32_t RAW_TASKSCHEDULER = 0x0939FA88;
inline constexpr uint32_t HEARTBEAT_NAME = 0x00000000;
inline constexpr uint32_t JOB_START = 0x000000C8;
inline constexpr uint32_t HEARTBEAT_NAME_OFFSET = 0x00000018;
inline constexpr uint32_t RESTORED_ENTRY = 0x064F60BC;
inline constexpr uint32_t WATERMARK_ENTRY = 0x064F6230;
inline constexpr uint32_t TEXT_VSIZE = 0x0693A11C;
inline constexpr uint32_t TEXT_PAD = TEXT_MAP - TEXT_VSIZE;
inline constexpr uint32_t UNWIND_SIZE = UNWIND_COUNT * 12;
inline constexpr uint32_t PAYLOAD_SIZE = TEXT_MAP + 8 + UNWIND_SIZE;
inline constexpr uint32_t DEVICE_IO_RVA = 0x0693D4E0;
inline constexpr uint32_t GETPROC_RVA = 0x0693DCB0;
inline constexpr uint64_t PAYLOAD_COUNT = static_cast<uint64_t>(UNWIND_COUNT);

inline constexpr uint32_t TLS_RVAS[5] = { 0x00751D00, 0x064F5A30, 0x064F5E80, 0x00751D10, 0x00001290 };
inline constexpr uint32_t REQUIRE_BYPASS = 0x00000B58;
inline constexpr uint32_t STATE_MODE = 0x00001738;
inline constexpr uint32_t LUA_STATE_SLOTS[2] = { 0x00000438, 0x00000758 };
inline constexpr uint32_t LUA_STATE_GLOBAL = 0x00000020;
inline constexpr uint32_t GLOBAL_DET_FLAGS = 0x00000630;
inline constexpr uint8_t TEXT_HEAD[32] = { 0xC9, 0x18, 0x06, 0x16, 0xB1, 0xF3, 0x72, 0xB9, 0xED, 0x7E, 0x1D, 0x25, 0xBD, 0xC2, 0x19, 0x46, 0x5B, 0x4C, 0xEF, 0x8D, 0x81, 0x87, 0x9B, 0x9B, 0x28, 0x8C, 0x7C, 0xFA, 0x6E, 0x35, 0x69, 0xE8 };
inline constexpr uint8_t PNG_EXPECTED[7] = { 0x44, 0x8B, 0x6D, 0xAF, 0x45, 0x0B, 0xEA };
inline constexpr uint8_t PNG_REPLACEMENT[7] = { 0x41, 0xBD, 0x07, 0x00, 0x00, 0x00, 0x90 };
inline constexpr uint8_t LUA_EXPECTED[10] = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xDA, 0x48 };
inline constexpr uint8_t TRAY_SPAWN_EXPECTED[6] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
inline constexpr uint8_t TRAY_CLOSE_EXPECTED[6] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
inline constexpr uint8_t TRAY_CLOSE_REPLACEMENT[6] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };

enum class Service : uint8_t {
    Acknowledge1,
    Acknowledge2,
    Acknowledge3,
    Acknowledge4,
    Acknowledge5,
    Acknowledge6,
    Acknowledge7,
    Timing1,
    Notice1,
    Challenge1,
    Callbacks1,
    Callbacks2,
    Callbacks3,
    Callbacks4,
    Callbacks5,
    Callbacks6,
    Records1,
    Records2,
};

struct Import {
    const char* module;
    const char* symbol;
    uint32_t slot_rva;
};

struct Rule {
    int32_t fault;
    uint32_t ret_rva;
    uint32_t rcx_match;
    bool rcx_required;
    Service service;
    uint32_t ok_rax;
};

inline constexpr size_t IMPORT_COUNT = 855;
inline constexpr size_t RULE_COUNT = 18;

extern const Import IMPORTS[IMPORT_COUNT];
extern const Rule RULES[RULE_COUNT];
extern const uint8_t CHALLENGE[128];

size_t import_modules();
const char* service_name(Service s);

}
