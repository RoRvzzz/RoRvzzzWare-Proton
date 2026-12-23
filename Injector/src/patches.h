#pragma once

#include <cstdint>
#include <vector>

struct Patch {
    std::vector<uintptr_t> rvas;
    std::vector<uint8_t> bytes;
};

namespace Update {
    inline const std::vector<uintptr_t> external_check = {
        0x593C31, 0x643F36
    };
    inline const std::vector<uintptr_t> console_check = {
        0x612412
    };
    inline const std::vector<uintptr_t> remap_patch = {
        0x653A9F
    };
    inline const std::vector<uintptr_t> nt_section_block = {
        0xF07961
    };
    inline const std::vector<uintptr_t> whitelist_check = {
        0xB87C25
    };
    inline const std::vector<uintptr_t> trampolines_check = {
        0xB16E4A
    };
    inline const std::vector<uintptr_t> yara_caller = {
        0x305EF9
    };
    inline const std::vector<uintptr_t> process_scan = {
        0xBB9193
    };
    inline const std::vector<uintptr_t> block_encrypt = {
        0xBC209D
    };
    inline const std::vector<uintptr_t> nop_4bytes = {
        0xB08C2B
    };
    inline const std::vector<uintptr_t> nop_6bytes = {
        0x3776E9, 0xACC581, 0xACE1E4, 0xAD073E, 0xADB12A, 0xAF33DE, 0xAFD77D, 0xB1328A,
        0xB85C2F, 0xBB8F9E, 0xBD8917, 0xC00F83
    };
    inline const std::vector<uintptr_t> dll_intercept = {
        0xCF89B0
    };
    inline const std::vector<uintptr_t> cfg = {
        0x2CF3B0
    };
    inline const std::vector<uintptr_t> dll_sig_check = {
        0x3776E4
    };
    inline const std::vector<uintptr_t> dll_check_new = {
        0xA8516F
    };
    inline const std::vector<uintptr_t> jmp_short_eb = {
        0x305B24, 0x379D87, 0x469CA4, 0x485CED, 0x485D05, 0x4E5114, 0x4E5996, 0x4E637C, 0x4E6B4E, 0x4E7DB8, 0x4E8F0E,
        0x4E981E, 0x4EA2CA, 0x597902, 0x5D2E0C, 0x5D4F0C, 0x5D562E, 0x5D8A52, 0x5D9127,
        0x5DA3D1, 0x5DAC2A, 0x5DB5C7, 0x5DBCC7, 0x5DC46B, 0x5DCDC6, 0x5DCEF3, 0x5DD897,
        0x5DE13A, 0x5E0C36, 0x5FF36E, 0x603C96, 0x60AC62, 0x652C6A, 0x66119A, 0x662907,
        0x6631EE, 0x664064, 0x664963, 0x665386, 0x6660C3, 0x668132, 0x68FE8F, 0x69165D,
        0x693A19, 0x69687C, 0x69C690, 0x6A516A, 0x6A517C, 0x6AC633, 0x6BA182, 0x6C0601,
        0x6C0613, 0xA76BEF, 0xA7776D, 0xA77FE3, 0xA787BE, 0xA79113, 0xA79BD8, 0xA7A5C1,
        0xA9AFB9, 0xAABD18, 0xAB065D, 0xAB0678, 0xAC1B9B, 0xAC2458, 0xAC28C6, 0xAC3867, 0xAC41F9,
        0xAC457C, 0xAC4F2D, 0xAC5670, 0xAC59F7, 0xAC5D58, 0xAC60A4, 0xAC61D0, 0xAC6B66,
        0xAC6F4D, 0xAC7E05, 0xAC8593, 0xAC8A2A, 0xAC9292, 0xAC9785, 0xACBC2E, 0xACBBEB, 0xACC729,
        0xACCECB, 0xACD612, 0xACFC8A, 0xAD09AA, 0xADB30C, 0xAF3688, 0xAF6DA8, 0xAF7769,
        0xAF8575, 0xAFCDCD, 0xB100C0, 0xB10131, 0xB1376C, 0xB1696D, 0xB3543E, 0xB35D18,
        0xB36BA3, 0xB37E51, 0xB38AAE, 0xB394CE, 0xB39FE2, 0xB3AC12, 0xB493A5, 0xB4BC71,
        0xB5CB1E, 0xB5EE19, 0xB66C7B, 0xB72387, 0xB77C6D, 0xB86244, 0xB8855C, 0xB8B924,
        0xB91FDA, 0xBB50E6, 0xBB64B8, 0xBB6C29, 0xBB7686, 0xBB8457, 0xBC1175, 0xBE4E24,
        0xBE596F, 0xBE632C, 0xBE6B86, 0xBE7237, 0xBE7B64, 0xBE828D, 0xBF6A35, 0xBF9233,
        0xBFB438, 0xC011B2, 0xC33E83, 0xC3B81F, 0xC3D327, 0xC4EF3C, 0xC6977E, 0xC6F8E4,
        0xC7A080, 0xC891EE, 0xC949E7, 0xC99F67, 0xC99F75, 0xC9F257, 0xC9F777, 0xCAC189,
        0xCAE13B, 0xCB01B8, 0xCB417E, 0xCB530D, 0xCB59FB, 0xCB5A06, 0xCB9564, 0xCB9572,
        0xCFE0AB, 0xDF4ED6, 0xDF648F, 0xDF75DF, 0xE0AAD1, 0xE0DA27, 0xE1A42C, 0xE31628,
        0xE50CF9, 0xE66B1A, 0xE7765B, 0xE9C210, 0xE9D8CE, 0xEA7392, 0xEA756E, 0xEA76BD,
        0xEAC07A, 0xECCCF1, 0xED7803, 0xEDA1BB, 0xEE02A4, 0xF0A737, 0xF6144B, 0x102745A, 0x102A26B,
        0x102ACA2, 0x102AE2E, 0x1036894, 0x104056B, 0x10A0ED3, 0x10A286B, 0x10AB6E1, 0x10B97B3,
        0x10B994C, 0x10B9BF5, 0x10C1234, 0x10E463D
    };

    inline const std::vector<uint8_t> bytes_xor_eax = { 0x31, 0xC0 };
    inline const std::vector<uint8_t> bytes_cmp_eax_nop = { 0x38, 0xC0, 0x90, 0x90, 0x90 };
    inline const std::vector<uint8_t> bytes_nop_2b = { 0x90, 0x90 };
    inline const std::vector<uint8_t> bytes_nop_3b = { 0x90, 0x90, 0x90 };
    inline const std::vector<uint8_t> bytes_nop_4b = { 0x90, 0x90, 0x90, 0x90 };
    inline const std::vector<uint8_t> bytes_nop_6b = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
    inline const std::vector<uint8_t> bytes_jmp_far = { 0x90, 0xE9 };
    inline const std::vector<uint8_t> bytes_ret = { 0xC3 };
    inline const std::vector<uint8_t> bytes_jmp_short = { 0xEB };
    inline const std::vector<uint8_t> bytes_patch_2b = { 0xFF, 0xE0 };
    inline const std::vector<uint8_t> bytes_dll_sig = { 0xB0, 0x01 };
    inline const std::vector<uint8_t> bytes_dll_check_new = { 0x41, 0xB2, 0x01 };
}

inline std::vector<Patch> GetPatches() {
    return {
        { Update::cfg, Update::bytes_patch_2b },
        { Update::remap_patch, Update::bytes_jmp_far },
        { Update::nt_section_block, Update::bytes_jmp_far },
        { Update::whitelist_check, Update::bytes_jmp_far },
        { Update::trampolines_check, Update::bytes_jmp_short },
        { Update::yara_caller, Update::bytes_nop_3b },
        { Update::process_scan, Update::bytes_nop_2b },
        { Update::block_encrypt, Update::bytes_jmp_far },
        { Update::dll_intercept, Update::bytes_ret },
        { Update::dll_sig_check, Update::bytes_nop_2b },
        { Update::dll_check_new, Update::bytes_nop_2b },
        { Update::external_check, Update::bytes_xor_eax },
        { Update::console_check, Update::bytes_cmp_eax_nop },
        { Update::nop_4bytes, Update::bytes_nop_4b },
        { Update::nop_6bytes, Update::bytes_nop_6b },
        { Update::jmp_short_eb, Update::bytes_jmp_short }
    };
}
