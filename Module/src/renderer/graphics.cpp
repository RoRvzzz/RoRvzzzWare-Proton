#include "renderer/graphics.hpp"

#include "client/env/libs/drawing/drawing.hpp"
#include "client/env/libs/drawing/helpers/immediate.hpp"
#include "client/env/libs/luaui/luaui.hpp"
#include "core/diagnostics/log.hpp"
#include "core/features/feature_gates.hpp"
#include "core/scheduler/scheduler.hpp"
#include "renderer/render_chain.hpp"
#include "renderer/ui/ui.hpp"
#include "renderer/ui/platform_logo.hpp"
#include "renderer/ui/platform_logo_pixels.hpp"

#include <imgui/addons/imgui_notify.h>
#include <intrin.h>
#include <tlhelp32.h>
#include <wincodec.h>

#include <algorithm>
#include <cfloat>
#include <cstring>
#include <filesystem>
#include <fstream>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

std::unique_ptr<module::core::graphics::c_graphics> graphics = std::make_unique<module::core::graphics::c_graphics>();

float module::core::graphics::c_graphics::dpi_scale = 1.0f;
bool module::core::graphics::c_graphics::show_ui = false;
int module::core::graphics::c_graphics::vsync_override = -1;
std::atomic<bool> module::core::graphics::c_graphics::capturing_toggle_key{false};

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace
{
std::atomic<UINT> g_toggle_key{VK_INSERT};
std::atomic<bool> g_text_input_active{false};
std::atomic<bool> g_toggle_key_loaded{false};

std::filesystem::path get_toggle_key_path()
{
    if (!Shared::workspace_folder.empty())
        return Shared::workspace_folder.parent_path() / "toggle_key.txt";
    return {};
}
}

UINT module::core::graphics::c_graphics::get_toggle_key()
{
    if (!g_toggle_key_loaded.exchange(true, std::memory_order_acq_rel))
    {
        const auto path = get_toggle_key_path();
        if (!path.empty())
        {
            std::ifstream in(path);
            unsigned int saved = 0;
            if (in >> saved && saved >= 0x08 && saved <= 0xFE)
                g_toggle_key.store(static_cast<UINT>(saved), std::memory_order_release);
        }
    }
    return g_toggle_key.load(std::memory_order_acquire);
}

void module::core::graphics::c_graphics::set_toggle_key(UINT vk)
{
    if (vk < 0x08 || vk > 0xFE)
        return;
    g_toggle_key.store(vk, std::memory_order_release);
    g_toggle_key_loaded.store(true, std::memory_order_release);
    const auto path = get_toggle_key_path();
    if (!path.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::trunc);
        if (out)
            out << static_cast<unsigned int>(vk);
    }
}

std::string module::core::graphics::c_graphics::get_toggle_key_name(UINT vk)
{
    switch (vk)
    {
    case VK_INSERT:
        return "Insert";
    case VK_DELETE:
        return "Delete";
    case VK_HOME:
        return "Home";
    case VK_END:
        return "End";
    case VK_PRIOR:
        return "PageUp";
    case VK_NEXT:
        return "PageDown";
    case VK_RSHIFT:
        return "Right Shift";
    case VK_LSHIFT:
        return "Left Shift";
    case VK_SHIFT:
        return "Shift";
    case VK_RCONTROL:
        return "Right Ctrl";
    case VK_CONTROL:
        return "Ctrl";
    case VK_RMENU:
        return "Right Alt";
    case VK_MENU:
        return "Alt";
    case VK_TAB:
        return "Tab";
    case VK_OEM_3:
        return "~";
    default:
        break;
    }
    if (vk >= VK_F1 && vk <= VK_F12)
        return "F" + std::to_string(vk - VK_F1 + 1);
    const UINT scan = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC);
    char name[64] = {};
    if (scan && GetKeyNameTextA(static_cast<LONG>(scan << 16), name, sizeof(name)) > 0)
        return std::string(name);
    char buf[32] = {};
    snprintf(buf, sizeof(buf), "VK 0x%02X", vk);
    return buf;
}

namespace
{
void install_raw_input_hooks();
void set_overlay_cursor(bool enabled);

template <typename T> void release_probe_reference(T*& object)
{
    T* owned = object;
    object = nullptr;
    if (!owned)
        return;
    __try
    {
        owned->Release();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

bool acquire_render_device(IDXGISwapChain* swapchain, DXGI_SWAP_CHAIN_DESC& desc, ID3D11Device*& device,
                           ID3D11DeviceContext*& context)
{
    device = nullptr;
    context = nullptr;
    desc = {};
    bool acquired = false;
    __try
    {
        if (SUCCEEDED(swapchain->GetDesc(&desc)) && IsWindow(desc.OutputWindow) &&
            SUCCEEDED(swapchain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))) && device)
        {
            device->GetImmediateContext(&context);
            acquired = context != nullptr;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        acquired = false;
    }
    if (!acquired)
    {
        release_probe_reference(context);
        release_probe_reference(device);
    }
    return acquired;
}

void* upload_drawing_image(const void* data, size_t size, int* out_w, int* out_h)
{
    if (out_w)
        *out_w = 0;
    if (out_h)
        *out_h = 0;

    auto* renderer = module::core::graphics::graphics.get();
    if (!data || size == 0 || size > MAXDWORD || !renderer || !renderer->d3d11_device)
        return nullptr;

    const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool com_initialized = SUCCEEDED(com_result);

    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* view = nullptr;
    std::vector<BYTE> pixels;

    do
    {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
            break;
        if (FAILED(factory->CreateStream(&stream)))
            break;
        if (FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<void*>(data)),
                                                static_cast<DWORD>(size))))
            break;
        if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
            break;
        if (FAILED(decoder->GetFrame(0, &frame)))
            break;
        if (FAILED(factory->CreateFormatConverter(&converter)))
            break;
        if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom)))
            break;

        UINT width = 0;
        UINT height = 0;
        if (FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0 || width > 16384 || height > 16384)
            break;

        const UINT stride = width * 4;
        const UINT byte_count = stride * height;
        pixels.resize(byte_count);
        if (FAILED(converter->CopyPixels(nullptr, stride, byte_count, pixels.data())))
            break;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA sub{};
        sub.pSysMem = pixels.data();
        sub.SysMemPitch = stride;

        if (FAILED(renderer->d3d11_device->CreateTexture2D(&desc, &sub, &texture)))
            break;
        if (FAILED(renderer->d3d11_device->CreateShaderResourceView(texture, nullptr, &view)))
            break;

        if (out_w)
            *out_w = static_cast<int>(width);
        if (out_h)
            *out_h = static_cast<int>(height);
    } while (false);

    if (texture)
        texture->Release();
    if (converter)
        converter->Release();
    if (frame)
        frame->Release();
    if (decoder)
        decoder->Release();
    if (stream)
        stream->Release();
    if (factory)
        factory->Release();
    if (com_initialized)
        CoUninitialize();

    return view;
}

void embolden_font(ImFontAtlas* atlas, ImFont* font, int dx, int dy)
{
    unsigned char* tex = atlas->TexPixelsAlpha8;
    const int tw = atlas->TexWidth, th = atlas->TexHeight;
    if (!tex || !font || tw <= 0 || th <= 0)
        return;
    std::vector<unsigned char> src;
    for (ImFontGlyph& g : font->Glyphs)
    {
        const int x0 = static_cast<int>(g.U0 * tw + 0.5f), x1 = static_cast<int>(g.U1 * tw + 0.5f);
        const int y0 = static_cast<int>(g.V0 * th + 0.5f), y1 = static_cast<int>(g.V1 * th + 0.5f);
        const int w = x1 - x0, h = y1 - y0;
        if (w <= 0 || h <= 0 || x0 - dx < 0 || y0 - dy < 0 || x1 + dx > tw || y1 + dy > th)
            continue;
        const float px = (g.X1 - g.X0) / static_cast<float>(w), py = (g.Y1 - g.Y0) / static_cast<float>(h);
        src.resize(static_cast<size_t>(w) * h);
        for (int y = 0; y < h; ++y)
            memcpy(&src[static_cast<size_t>(y) * w], tex + static_cast<size_t>(y0 + y) * tw + x0, w);
        for (int y = -dy; y < h + dy; ++y)
            for (int x = -dx; x < w + dx; ++x)
            {
                unsigned char v = 0;
                for (int sy = (std::max)(0, y - dy); sy <= (std::min)(h - 1, y + dy); ++sy)
                    for (int sx = (std::max)(0, x - dx); sx <= (std::min)(w - 1, x + dx); ++sx)
                        v = (std::max)(v, src[static_cast<size_t>(sy) * w + sx]);
                tex[static_cast<size_t>(y0 + y) * tw + x0 + x] = v;
            }
        g.X0 -= px * dx;
        g.X1 += px * dx;
        g.Y0 -= py * dy;
        g.Y1 += py * dy;
        g.U0 -= static_cast<float>(dx) / tw;
        g.U1 += static_cast<float>(dx) / tw;
        g.V0 -= static_cast<float>(dy) / th;
        g.V1 += static_cast<float>(dy) / th;
    }
}

void refresh_font_weights()
{
    using module::core::graphics::ui::c_ui;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    ImFont* probe_font = c_ui::font_medium;
    if (!probe_font)
        return;
    const bool rebuilt = !atlas->IsBuilt();
    if (rebuilt)
        atlas->Build();
    static float widened_x0 = FLT_MAX;
    const ImFontGlyph* probe = probe_font->FindGlyphNoFallback('H');
    if (!probe || probe->X0 == widened_x0)
        return;
    embolden_font(atlas, c_ui::font_medium, 1, 0);
    embolden_font(atlas, c_ui::font_brand, 2, 1);
    if (atlas->Fonts.Size > 2 && atlas->Fonts[2] != c_ui::font_medium && atlas->Fonts[2] != c_ui::font_brand)
        embolden_font(atlas, atlas->Fonts[2], 1, 0);
    widened_x0 = probe_font->FindGlyphNoFallback('H')->X0;
    if (atlas->TexPixelsRGBA32)
    {
        IM_FREE(atlas->TexPixelsRGBA32);
        atlas->TexPixelsRGBA32 = nullptr;
    }
    ImGui_ImplDX11_InvalidateDeviceObjects();
}

void release_drawing_image(void* resource)
{
    if (resource)
        static_cast<ID3D11ShaderResourceView*>(resource)->Release();
}
}

ID3D11Device* module::core::graphics::c_graphics::get_device()
{
    return graphics->d3d11_device;
}

void module::core::graphics::c_graphics::initialize()
{
    if (is_initialized)
        return;

    detail::SwapChainCandidate candidate{};
    DXGI_SWAP_CHAIN_DESC desc{};
    ID3D11Device* acquired_device = nullptr;
    ID3D11DeviceContext* acquired_context = nullptr;
    for (size_t attempt = 1;; ++attempt)
    {
        const uintptr_t render_job = task_scheduler::GetJobByTypeName("RenderJob");
        if (detail::resolve_swapchain(render_job, candidate) &&
            acquire_render_device(candidate.swapchain, desc, acquired_device, acquired_context))
        {
            break;
        }
        if (attempt == 300)
            LOGF("Graphics", "RenderJob swapchain is not ready after 30 seconds; still waiting");
        Sleep(100);
    }
    swapchain = candidate.swapchain;
    window_handle = desc.OutputWindow;
    d3d11_device = acquired_device;
    d3d11_devicecontext = acquired_context;

    void** orig_vtable = candidate.vtable;
    constexpr size_t vtable_size = 18;

    static void** shadow_vtable = nullptr;
    if (!shadow_vtable)
    {
        shadow_vtable = new void*[vtable_size];
        memcpy(shadow_vtable, orig_vtable, sizeof(void*) * vtable_size);
    }

    org_present = reinterpret_cast<present_t>(orig_vtable[8]);
    shadow_vtable[8] = reinterpret_cast<void*>(&hk_present);

    org_resize_buffer = reinterpret_cast<resize_buffer_t>(orig_vtable[13]);
    shadow_vtable[13] = reinterpret_cast<void*>(&hk_resize_buffers);

    *reinterpret_cast<void***>(swapchain) = shadow_vtable;

    org_window_proc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(window_handle, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&hk_wndproc)));

    install_raw_input_hooks();

    is_initialized = true;
    LOGF("Graphics", "Renderer initialized with the current RenderView offsets");
}

bool module::core::graphics::c_graphics::initialize_imgui()
{
    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigDockingWithShift = false;
    io.ConfigDockingTransparentPayload = true;
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;

    HDC hdc = GetDC(window_handle);
    int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
    ReleaseDC(window_handle, hdc);
    dpi_scale = dpi / 96.0f;

    if (!d3d11_rendertargetview)
    {
        ID3D11Texture2D* bb = nullptr;
        if (SUCCEEDED(swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))))
        {
            d3d11_device->CreateRenderTargetView(bb, nullptr, &d3d11_rendertargetview);
            bb->Release();
        }
        else
            return false;
    }

    ImGui_ImplWin32_Init(window_handle);
    ImGui_ImplDX11_Init(d3d11_device, d3d11_devicecontext);

    const auto first_font = [](std::initializer_list<const char*> paths) -> const char*
    {
        for (const char* path : paths)
            if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES)
                return path;
        return nullptr;
    };
    const char* sans = first_font({"Z:\\usr\\share\\fonts\\Adwaita\\AdwaitaSans-Regular.ttf",
                                   "Z:\\run\\host\\usr\\share\\fonts\\Adwaita\\AdwaitaSans-Regular.ttf",
                                   "C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\tahoma.ttf"});
    const char* mono = first_font({"Z:\\usr\\share\\fonts\\Adwaita\\AdwaitaMono-Regular.ttf",
                                   "Z:\\run\\host\\usr\\share\\fonts\\Adwaita\\AdwaitaMono-Regular.ttf",
                                   "C:\\Windows\\Fonts\\consola.ttf", "C:\\Windows\\Fonts\\lucon.ttf",
                                   "C:\\Windows\\Fonts\\cour.ttf"});
    const char* symbols = first_font({"C:\\Windows\\Fonts\\segmdl2.ttf"});

    static const ImWchar ui_ranges[] = {
        0x0020, 0x00FF,
        0x0100, 0x024F,
        0x0370, 0x03FF,
        0x0400, 0x04FF,
        0x2000, 0x206F,
        0x20A0, 0x20CF,
        0x2190, 0x21FF,
        0x2200, 0x22FF,
        0x2500, 0x257F,
        0,
    };
    static const ImWchar icon_ranges[] = {
        0xE700,
        0xEC00,
        0,
    };

    const float font_size = 15.5f * dpi_scale;

    ImFontConfig main_cfg;
    main_cfg.OversampleH = 3;
    main_cfg.OversampleV = 2;
    main_cfg.PixelSnapH = true;
    main_cfg.RasterizerMultiply = 1.12f;

    ImFont* ui_font = sans ? io.Fonts->AddFontFromFileTTF(sans, font_size, &main_cfg, ui_ranges) : nullptr;
    if (!ui_font)
        ui_font = io.Fonts->AddFontDefault();
    if (symbols)
    {
        ImFontConfig icon_cfg;
        icon_cfg.MergeMode = true;
        icon_cfg.OversampleH = 2;
        icon_cfg.OversampleV = 2;
        icon_cfg.PixelSnapH = true;
        io.Fonts->AddFontFromFileTTF(symbols, font_size, &icon_cfg, icon_ranges);
    }

    ImFontConfig mono_cfg;
    mono_cfg.OversampleH = 3;
    mono_cfg.OversampleV = 2;
    mono_cfg.PixelSnapH = true;
    ImFont* mono_font = mono ? io.Fonts->AddFontFromFileTTF(mono, 14.5f * dpi_scale, &mono_cfg, ui_ranges) : nullptr;
    if (!mono_font)
        mono_font = io.Fonts->AddFontDefault();

    ImFontConfig weight_cfg;
    weight_cfg.OversampleH = 3;
    weight_cfg.OversampleV = 2;
    weight_cfg.PixelSnapH = true;
    ImFont* bold_font = sans ? io.Fonts->AddFontFromFileTTF(sans, 16.0f * dpi_scale, &weight_cfg,
                                                            io.Fonts->GetGlyphRangesDefault())
                             : nullptr;
    ImFont* system_font = sans ? io.Fonts->AddFontFromFileTTF(sans, font_size, &main_cfg, ui_ranges) : nullptr;
    weight_cfg.PixelSnapH = false;
    weight_cfg.GlyphExtraSpacing.x = 0.15f;
    ui::c_ui::font_medium =
        sans ? io.Fonts->AddFontFromFileTTF(sans, 17.0f * dpi_scale, &weight_cfg, ui_ranges) : nullptr;
    weight_cfg.GlyphExtraSpacing.x = 0.8f;
    ui::c_ui::font_brand =
        sans ? io.Fonts->AddFontFromFileTTF(sans, 22.0f * dpi_scale, &weight_cfg, io.Fonts->GetGlyphRangesDefault())
             : nullptr;

    io.Fonts->TexGlyphPadding = 4;
    io.Fonts->Build();
    refresh_font_weights();
    LOGF("Graphics", "fonts: ui=%s mono=%s", sans ? sans : "(builtin)", mono ? mono : "(builtin)");

    Drawing::g_dpiScale = 1.0f;
    Drawing::g_UploadImageFn = &upload_drawing_image;
    Drawing::g_ReleaseImageFn = &release_drawing_image;
    ImFont* fallback_font = ui_font ? ui_font : (io.Fonts->Fonts.Size > 0 ? io.Fonts->Fonts[0] : nullptr);
    Drawing::g_Fonts[0] = fallback_font;
    Drawing::g_Fonts[1] = system_font ? system_font : fallback_font;
    Drawing::g_Fonts[2] = system_font ? system_font : fallback_font;
    Drawing::g_Fonts[3] = mono_font ? mono_font : fallback_font;
    (void)bold_font;

    ImGuiStyle& style = ImGui::GetStyle();

    style.WindowPadding = ImVec2(16.0f, 12.0f);
    style.FramePadding = ImVec2(10.0f, 5.0f);
    style.CellPadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
    style.IndentSpacing = 16.0f;
    style.ScrollbarSize = 9.0f;
    style.GrabMinSize = 9.0f;

    style.WindowRounding = 8.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 6.0f;
    style.PopupRounding = 8.0f;
    style.ScrollbarRounding = 12.0f;
    style.GrabRounding = 5.0f;
    style.TabRounding = 6.0f;

    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;

    style.Alpha = 1.0f;
    style.AntiAliasedLines = true;
    style.AntiAliasedLinesUseTex = true;
    style.AntiAliasedFill = true;
    style.CircleTessellationMaxError = 0.18f;
    style.CurveTessellationTol = 0.6f;

    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text] = ImVec4(0.945f, 0.961f, 0.976f, 1.00f);
    colors[ImGuiCol_TextDisabled] = ImVec4(0.424f, 0.486f, 0.580f, 1.00f);
    colors[ImGuiCol_WindowBg] = ImVec4(0.039f, 0.059f, 0.102f, 1.00f);
    colors[ImGuiCol_ChildBg] = ImVec4(0.039f, 0.059f, 0.102f, 1.00f);
    colors[ImGuiCol_PopupBg] = ImVec4(0.051f, 0.078f, 0.129f, 1.00f);
    colors[ImGuiCol_Border] = ImVec4(0.118f, 0.169f, 0.239f, 1.00f);
    colors[ImGuiCol_BorderShadow] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_FrameBg] = ImVec4(0.051f, 0.078f, 0.129f, 1.00f);
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.071f, 0.110f, 0.169f, 1.00f);
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.094f, 0.141f, 0.212f, 1.00f);
    colors[ImGuiCol_TitleBg] = ImVec4(0.039f, 0.059f, 0.102f, 1.00f);
    colors[ImGuiCol_TitleBgActive] = ImVec4(0.051f, 0.078f, 0.129f, 1.00f);
    colors[ImGuiCol_TitleBgCollapsed] = ImVec4(0.039f, 0.059f, 0.102f, 1.00f);
    colors[ImGuiCol_MenuBarBg] = ImVec4(0.039f, 0.059f, 0.102f, 1.00f);
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.137f, 0.196f, 0.278f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.188f, 0.263f, 0.369f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.247f, 0.337f, 0.463f, 1.00f);
    colors[ImGuiCol_CheckMark] = ImVec4(0.494f, 0.667f, 0.878f, 1.00f);
    colors[ImGuiCol_SliderGrab] = ImVec4(0.494f, 0.667f, 0.878f, 1.00f);
    colors[ImGuiCol_SliderGrabActive] = ImVec4(0.627f, 0.769f, 0.941f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.071f, 0.106f, 0.165f, 1.00f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.098f, 0.149f, 0.220f, 1.00f);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.122f, 0.180f, 0.259f, 1.00f);
    colors[ImGuiCol_Header] = ImVec4(0.098f, 0.149f, 0.220f, 1.00f);
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.122f, 0.180f, 0.259f, 1.00f);
    colors[ImGuiCol_HeaderActive] = ImVec4(0.149f, 0.220f, 0.314f, 1.00f);
    colors[ImGuiCol_Separator] = ImVec4(0.118f, 0.169f, 0.239f, 1.00f);
    colors[ImGuiCol_SeparatorHovered] = ImVec4(1.00f, 1.00f, 1.00f, 0.16f);
    colors[ImGuiCol_SeparatorActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.24f);
    colors[ImGuiCol_ResizeGrip] = ImVec4(1.00f, 1.00f, 1.00f, 0.00f);
    colors[ImGuiCol_ResizeGripHovered] = ImVec4(1.00f, 1.00f, 1.00f, 0.12f);
    colors[ImGuiCol_ResizeGripActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.20f);
    colors[ImGuiCol_Tab] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_TabHovered] = ImVec4(1.00f, 1.00f, 1.00f, 0.08f);
    colors[ImGuiCol_TabActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.10f);
    colors[ImGuiCol_TabUnfocused] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_TabUnfocusedActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.06f);
    colors[ImGuiCol_PlotLines] = ImVec4(0.85f, 0.85f, 0.86f, 1.00f);
    colors[ImGuiCol_PlotLinesHovered] = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_PlotHistogram] = ImVec4(0.75f, 0.75f, 0.77f, 1.00f);
    colors[ImGuiCol_PlotHistogramHovered] = ImVec4(0.92f, 0.92f, 0.93f, 1.00f);
    colors[ImGuiCol_TableHeaderBg] = ImVec4(1.00f, 1.00f, 1.00f, 0.04f);
    colors[ImGuiCol_TableBorderStrong] = ImVec4(1.00f, 1.00f, 1.00f, 0.12f);
    colors[ImGuiCol_TableBorderLight] = ImVec4(1.00f, 1.00f, 1.00f, 0.06f);
    colors[ImGuiCol_TableRowBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_TableRowBgAlt] = ImVec4(1.00f, 1.00f, 1.00f, 0.03f);
    colors[ImGuiCol_TextSelectedBg] = ImVec4(1.00f, 1.00f, 1.00f, 0.16f);
    colors[ImGuiCol_DragDropTarget] = ImVec4(0.95f, 0.95f, 0.96f, 0.90f);
    colors[ImGuiCol_NavHighlight] = ImVec4(1.00f, 1.00f, 1.00f, 0.24f);
    colors[ImGuiCol_NavWindowingHighlight] = ImVec4(1.00f, 1.00f, 1.00f, 0.70f);
    colors[ImGuiCol_NavWindowingDimBg] = ImVec4(0.05f, 0.05f, 0.05f, 0.40f);
    colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.05f, 0.05f, 0.05f, 0.55f);

    style.ScaleAllSizes(dpi_scale);

    auto create_texture = [&](const unsigned char* pixels, int width, int height) -> void*
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = (UINT)width;
        desc.Height = (UINT)height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = pixels;
        data.SysMemPitch = (UINT)width * 4;

        ID3D11Texture2D* texture = nullptr;
        if (FAILED(d3d11_device->CreateTexture2D(&desc, &data, &texture)))
            return nullptr;
        ID3D11ShaderResourceView* view = nullptr;
        if (FAILED(d3d11_device->CreateShaderResourceView(texture, nullptr, &view)))
            view = nullptr;
        texture->Release();
        return view;
    };

    std::vector<unsigned char> icons(sizeof(ui::icon_atlas_alpha) * 4, 255);
    for (size_t i = 0; i < sizeof(ui::icon_atlas_alpha); ++i)
        icons[i * 4 + 3] = ui::icon_atlas_alpha[i];
    ui::c_ui::icon_atlas = create_texture(icons.data(), ui::icon_atlas_width, ui::icon_atlas_height);
    ui::platform_logo_texture =
        create_texture(ui::platform_logo_rgba, ui::platform_logo_width, ui::platform_logo_height);

    ui::c_ui::initialize();

    return true;
}

HRESULT WINAPI module::core::graphics::c_graphics::hk_present(IDXGISwapChain* swapchain, UINT sync, UINT flags)
{
    static std::once_flag imgui_init;
    std::shared_lock<std::shared_mutex> fontLock(Drawing::g_fontMutex);
    std::call_once(imgui_init, []() { graphics->is_imgui_initialized = graphics->initialize_imgui(); });
    if (!graphics->is_imgui_initialized)
    {
        fontLock.unlock();
        return graphics->org_present(swapchain, sync, flags);
    }

    if (!graphics->d3d11_rendertargetview)
    {
        ID3D11Texture2D* bb = nullptr;
        if (SUCCEEDED(swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))))
        {
            graphics->d3d11_device->CreateRenderTargetView(bb, nullptr, &graphics->d3d11_rendertargetview);
            bb->Release();
        }
    }

    refresh_font_weights();
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        Luaui::note_frame(mouse.x, mouse.y);
        ui::snapshot_lua_frame_state();
    }

    ui::c_ui::flush_toasts();

    Drawing::RenderAll(ImGui::GetBackgroundDrawList());
    DrawingImmediate::RenderOverlay();

    if (!FeatureGates::InternalUI())
        show_ui = false;

    ui::c_ui::draw();

    if (FeatureGates::InternalUI())
        ui::c_ui::draw_lua_ui();

    static bool last_show_ui = false;
    if (show_ui != last_show_ui && graphics->org_window_proc && graphics->window_handle)
    {
        last_show_ui = show_ui;
        set_overlay_cursor(show_ui);
        if (show_ui)
            CallWindowProc(graphics->org_window_proc, graphics->window_handle, WM_KILLFOCUS, 0, 0);
        else
            CallWindowProc(graphics->org_window_proc, graphics->window_handle, WM_SETFOCUS, 0, 0);
    }

    ImGui::RenderNotifications();

    ImGui::Render();
    g_text_input_active.store(ImGui::GetIO().WantTextInput, std::memory_order_release);

    ui::c_ui::apply_draw_fx();

    const float ui_alpha = ui::c_ui::ui_alpha;
    if (ui_alpha < 0.999f && ImGui::GetDrawData())
    {
        ImDrawData* draw_data = ImGui::GetDrawData();
        const float clamped = ui_alpha < 0.0f ? 0.0f : ui_alpha;
        for (int list_index = 0; list_index < draw_data->CmdListsCount; ++list_index)
        {
            ImDrawList* list = draw_data->CmdLists[list_index];
            if (ImGui::IsNotificationDrawList(list))
                continue;
            for (int v = 0; v < list->VtxBuffer.Size; ++v)
            {
                ImDrawVert& vertex = list->VtxBuffer[v];
                const ImU32 alpha = (vertex.col >> IM_COL32_A_SHIFT) & 0xFF;
                const ImU32 scaled = static_cast<ImU32>(alpha * clamped + 0.5f);
                vertex.col = (vertex.col & ~IM_COL32_A_MASK) | (scaled << IM_COL32_A_SHIFT);
            }
        }
    }

    if (graphics->d3d11_rendertargetview)
    {
        graphics->d3d11_devicecontext->OMSetRenderTargets(1, &graphics->d3d11_rendertargetview, nullptr);
        {
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            Drawing::RenderShaders(graphics->d3d11_device, graphics->d3d11_devicecontext, static_cast<int>(display.x),
                                   static_cast<int>(display.y), static_cast<float>(ImGui::GetTime()));
        }
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    }

    fontLock.unlock();
    if (c_graphics::vsync_override >= 0)
        sync = static_cast<UINT>(c_graphics::vsync_override);
    return graphics->org_present(swapchain, sync, flags);
}

HRESULT WINAPI module::core::graphics::c_graphics::hk_resize_buffers(IDXGISwapChain* swapchain, UINT buffer_count,
                                                                     UINT width, UINT height, DXGI_FORMAT fmt,
                                                                     UINT flags)
{
    graphics->safe_release(graphics->d3d11_rendertargetview);
    return graphics->org_resize_buffer(swapchain, buffer_count, width, height, fmt, flags);
}

namespace
{
using get_raw_input_data_t = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using get_raw_input_buffer_t = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
using get_async_key_state_t = SHORT(WINAPI*)(int);
using get_key_state_t = SHORT(WINAPI*)(int);

get_raw_input_data_t org_get_raw_input_data = nullptr;
get_raw_input_buffer_t org_get_raw_input_buffer = nullptr;
get_async_key_state_t org_get_async_key_state = nullptr;
get_key_state_t org_get_key_state = nullptr;

const uintptr_t g_self_base = reinterpret_cast<uintptr_t>(&__ImageBase);
const uintptr_t g_self_end = g_self_base + reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_self_base + __ImageBase.e_lfanew)
                                               ->OptionalHeader.SizeOfImage;

__forceinline bool caller_is_overlay()
{
    const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
    return ret >= g_self_base && ret < g_self_end;
}

UINT WINAPI hk_get_raw_input_data(HRAWINPUT raw_input, UINT command, LPVOID data, PUINT size, UINT header_size)
{
    if (module::core::graphics::c_graphics::show_ui && !caller_is_overlay())
    {
        if (size)
            *size = 0;
        return 0;
    }
    return org_get_raw_input_data ? org_get_raw_input_data(raw_input, command, data, size, header_size) : 0;
}

UINT WINAPI hk_get_raw_input_buffer(PRAWINPUT data, PUINT size, UINT header_size)
{
    if (module::core::graphics::c_graphics::show_ui && !caller_is_overlay())
    {
        if (size)
            *size = 0;
        return 0;
    }
    return org_get_raw_input_buffer ? org_get_raw_input_buffer(data, size, header_size) : 0;
}

SHORT WINAPI hk_get_async_key_state(int vk)
{
    if (module::core::graphics::c_graphics::show_ui && !caller_is_overlay())
        return 0;
    return org_get_async_key_state ? org_get_async_key_state(vk) : 0;
}

SHORT WINAPI hk_get_key_state(int vk)
{
    if (module::core::graphics::c_graphics::show_ui && !caller_is_overlay())
        return 0;
    return org_get_key_state ? org_get_key_state(vk) : 0;
}

void** find_jmp_thunk_slot(void* fn)
{
    static constexpr uint8_t hotpatch_lea[] = {0x48, 0x8D, 0xA4, 0x24, 0x00, 0x00, 0x00, 0x00};
    auto* bytes = static_cast<uint8_t*>(fn);
    if (memcmp(bytes, hotpatch_lea, sizeof(hotpatch_lea)) == 0)
        bytes += sizeof(hotpatch_lea);
    if (bytes[0] != 0xFF || bytes[1] != 0x25)
        return nullptr;
    int32_t rel = 0;
    memcpy(&rel, bytes + 2, sizeof(rel));
    return reinterpret_cast<void**>(bytes + 6 + rel);
}

bool install_jump_detour(void* target, void* replacement, size_t patch_len, void** out_trampoline)
{
    if (!target || !replacement || !out_trampoline || patch_len < 14)
        return false;
    const auto* entry = static_cast<const uint8_t*>(target);
    if (find_jmp_thunk_slot(target) || entry[0] == 0xE9 || entry[0] == 0xEB || entry[0] == 0xE8)
        return false;
    auto* trampoline =
        static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!trampoline)
        return false;
    memcpy(trampoline, target, patch_len);
    uint8_t* jmp_back = trampoline + patch_len;
    jmp_back[0] = 0xFF;
    jmp_back[1] = 0x25;
    jmp_back[2] = jmp_back[3] = jmp_back[4] = jmp_back[5] = 0;
    void* resume = static_cast<uint8_t*>(target) + patch_len;
    memcpy(jmp_back + 6, &resume, sizeof(resume));

    uint8_t patch[14] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(patch + 6, &replacement, sizeof(replacement));

    DWORD previous = 0;
    if (!VirtualProtect(target, patch_len, PAGE_EXECUTE_READWRITE, &previous))
    {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        return false;
    }
    memcpy(target, patch, sizeof(patch));
    FlushInstructionCache(GetCurrentProcess(), target, patch_len);
    VirtualProtect(target, patch_len, previous, &previous);
    *out_trampoline = trampoline;
    return true;
}

bool redirect_jmp_thunk(void* thunk, void* replacement, void** out_original)
{
    void** slot = find_jmp_thunk_slot(thunk);
    if (!slot)
        return false;
    DWORD previous = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &previous))
        return false;
    *out_original = *slot;
    *slot = replacement;
    VirtualProtect(slot, sizeof(void*), previous, &previous);
    return true;
}

void install_raw_input_hooks()
{
    static std::once_flag once;
    std::call_once(once,
                   []()
                   {
                       HMODULE user32 = GetModuleHandleW(L"user32.dll");
                       if (!user32)
                           return;
                       int installed = 0;
                       int via_thunk = 0;

                       auto hook = [&](const char* name, void* replacement, size_t patch_len, void** original)
                       {
                           void* fn = reinterpret_cast<void*>(GetProcAddress(user32, name));
                           if (!fn)
                               return;
                           if (redirect_jmp_thunk(fn, replacement, original))
                           {
                               ++installed;
                               ++via_thunk;
                           }
                           else if (install_jump_detour(fn, replacement, patch_len, original))
                               ++installed;
                           else
                               LOGF("Graphics", "raw input hook skipped: %s", name);
                       };
                       hook("GetRawInputData", reinterpret_cast<void*>(&hk_get_raw_input_data), 14,
                            reinterpret_cast<void**>(&org_get_raw_input_data));
                       hook("GetRawInputBuffer", reinterpret_cast<void*>(&hk_get_raw_input_buffer), 20,
                            reinterpret_cast<void**>(&org_get_raw_input_buffer));
                       hook("GetAsyncKeyState", reinterpret_cast<void*>(&hk_get_async_key_state), 19,
                            reinterpret_cast<void**>(&org_get_async_key_state));
                       hook("GetKeyState", reinterpret_cast<void*>(&hk_get_key_state), 15,
                            reinterpret_cast<void**>(&org_get_key_state));
                       LOGF("Graphics", "raw input hooks installed: %d user32 functions hooked (%d via thunk slot)",
                            installed, via_thunk);
                   });
}

int g_cursor_hidden_increments = 0;

void set_overlay_cursor(bool enabled)
{
    static bool unlocked = false;
    if (enabled == unlocked)
        return;
    unlocked = enabled;

    if (enabled)
    {
        ClipCursor(nullptr);
        g_cursor_hidden_increments = 0;
        int display_count = ShowCursor(TRUE);
        while (display_count < 0 && g_cursor_hidden_increments < 32)
        {
            ++g_cursor_hidden_increments;
            display_count = ShowCursor(TRUE);
        }
        ++g_cursor_hidden_increments;
    }
    else
    {
        for (int i = 0; i < g_cursor_hidden_increments; ++i)
            ShowCursor(FALSE);
        g_cursor_hidden_increments = 0;
    }
}

void release_held_game_inputs(HWND hwnd, WNDPROC org_proc)
{
    if (!org_proc)
        return;

    const UINT toggle_vk = module::core::graphics::c_graphics::get_toggle_key();
    for (UINT vk = 0x08; vk < 0xFF; ++vk)
    {
        if (vk == toggle_vk || vk == VK_END || vk == VK_F2)
            continue;
        if (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000)
        {
            const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
            const LPARAM up_lparam = static_cast<LPARAM>(1u | ((sc & 0xFFu) << 16) | (1u << 30) | (1u << 31));
            CallWindowProc(org_proc, hwnd, WM_KEYUP, vk, up_lparam);
        }
    }

    if (GetAsyncKeyState(VK_LBUTTON) & 0x8000)
        CallWindowProc(org_proc, hwnd, WM_LBUTTONUP, 0, 0);
    if (GetAsyncKeyState(VK_RBUTTON) & 0x8000)
        CallWindowProc(org_proc, hwnd, WM_RBUTTONUP, 0, 0);
    if (GetAsyncKeyState(VK_MBUTTON) & 0x8000)
        CallWindowProc(org_proc, hwnd, WM_MBUTTONUP, 0, 0);

    CallWindowProc(org_proc, hwnd, WM_KILLFOCUS, 0, 0);
}
}

LRESULT CALLBACK module::core::graphics::c_graphics::hk_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_KEYDOWN)
    {
        if (capturing_toggle_key.load(std::memory_order_acquire))
        {
            if (wparam == VK_ESCAPE)
            {
                capturing_toggle_key.store(false, std::memory_order_release);
                return true;
            }
            if (wparam >= 0x08 && wparam <= 0xFE)
            {
                set_toggle_key(static_cast<UINT>(wparam));
                capturing_toggle_key.store(false, std::memory_order_release);
                return true;
            }
        }
        const UINT toggle_vk = get_toggle_key();
        const bool is_edit_key = wparam < VK_F1 || wparam > VK_F24;
        const bool typing = show_ui && g_text_input_active.load(std::memory_order_acquire);
        const bool is_toggle = wparam == toggle_vk || wparam == VK_END || (toggle_vk == VK_INSERT && wparam == VK_F2);
        if (is_toggle && !(typing && is_edit_key) && FeatureGates::InternalUI())
        {
            if (lparam & (1 << 30))
                return true;
            show_ui = !show_ui;
            if (show_ui)
                release_held_game_inputs(hwnd, graphics->org_window_proc);
            else if (graphics->org_window_proc)
                CallWindowProc(graphics->org_window_proc, hwnd, WM_SETFOCUS, 0, 0);
            return true;
        }
    }

    if (msg == WM_DPICHANGED)
    {
        dpi_scale = LOWORD(wparam) / 96.0f;
    }

    if (show_ui && ImGui::GetCurrentContext())
    {
        ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam);

        switch (msg)
        {
        case WM_KEYDOWN:
            if (wparam == VK_F9)
                break;
            return true;
        case WM_SYSKEYDOWN:
        case WM_CHAR:
        case WM_DEADCHAR:
        case WM_SYSCHAR:
        case WM_INPUT:
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_SETCURSOR:
            return TRUE;
        default:
            break;
        }
    }

    return CallWindowProc(graphics->org_window_proc, hwnd, msg, wparam, lparam);
}
