#include "renderer/ui/ui.hpp"

#include "client/env/hooks/hooks.hpp"
#include "client/env/libs/drawing/drawing.hpp"
#include "core/autoexec/autoexec.hpp"
#include "core/diagnostics/log.hpp"
#include "core/emulator/emu_bridge.hpp"
#include "core/features/feature_gates.hpp"
#include "core/globals.hpp"
#include "core/instances/instance_manager.hpp"
#include "core/module_info.hpp"
#include "core/saveinstance_config.hpp"
#include "core/scheduler/scheduler.hpp"
#include "core/updater/updater.hpp"
#include "renderer/anti_afk.hpp"
#include "renderer/graphics.hpp"
#include "renderer/ui/script_check.hpp"

#include <Windows.h>

#include <commdlg.h>
#include <cpr/cpr.h>
#include <imgui/addons/imgui_notify.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_set>

std::deque<module::core::graphics::ui::ui_instruction_t> module::core::graphics::ui::ui_queue;
std::mutex module::core::graphics::ui::ui_queue_mutex;

namespace
{
constexpr int kSnapKeys = 512;
uint64_t g_keysDown[kSnapKeys / 64] = {};
uint64_t g_keysPressed[kSnapKeys / 64] = {};
uint64_t g_keysReleased[kSnapKeys / 64] = {};
uint64_t g_keysRepeated[kSnapKeys / 64] = {};
std::atomic<float> g_availX{0.f}, g_availY{0.f};
std::atomic<float> g_cursorX{0.f}, g_cursorY{0.f};
std::atomic<float> g_cursorScreenX{0.f}, g_cursorScreenY{0.f};
std::atomic<int> g_keyGeneration{0};
std::atomic<bool> g_mouseState[5][5];

bool bit_get(const uint64_t* bits, int key)
{
    if (key < 0 || key >= kSnapKeys)
        return false;
    return (bits[key / 64] >> (key % 64)) & 1u;
}

bool key_query(const uint64_t* bits, int key)
{
    const int before = g_keyGeneration.load(std::memory_order_acquire);
    const bool v = bit_get(bits, key);
    const int after = g_keyGeneration.load(std::memory_order_acquire);
    if (before == after)
        return v;
    return bit_get(bits, key);
}
}

void module::core::graphics::ui::snapshot_lua_frame_state()
{
    using namespace ImGui;
    ImGuiIO& io = GetIO();
    uint64_t down[kSnapKeys / 64] = {};
    uint64_t repeated[kSnapKeys / 64] = {};
    int keyCount = ImGuiKey_COUNT;
    if (keyCount > kSnapKeys)
        keyCount = kSnapKeys;
    for (int i = 0; i < keyCount; ++i)
    {
        bool isDown = io.KeysDown[i];
        if (i < ImGuiKey_KeysData_SIZE)
            isDown = isDown || io.KeysData[i].Down;
        if (isDown)
            down[i / 64] |= 1ull << (i % 64);
        if (ImGui::IsKeyPressed(i, true))
            repeated[i / 64] |= 1ull << (i % 64);
    }
    g_keyGeneration.fetch_add(1, std::memory_order_acq_rel);
    for (int i = 0; i < kSnapKeys / 64; ++i)
    {
        g_keysPressed[i] = down[i] & ~g_keysDown[i];
        g_keysReleased[i] = ~down[i] & g_keysDown[i];
        g_keysRepeated[i] = repeated[i];
        g_keysDown[i] = down[i];
    }
    g_keyGeneration.fetch_add(1, std::memory_order_acq_rel);
    for (int b = 0; b < 5; ++b)
    {
        g_mouseState[0][b].store(ImGui::IsMouseDown(b), std::memory_order_relaxed);
        g_mouseState[1][b].store(ImGui::IsMouseClicked(b), std::memory_order_relaxed);
        g_mouseState[2][b].store(ImGui::IsMouseReleased(b), std::memory_order_relaxed);
        g_mouseState[3][b].store(ImGui::IsMouseDoubleClicked(b), std::memory_order_relaxed);
        g_mouseState[4][b].store(ImGui::IsMouseDragging(b), std::memory_order_relaxed);
    }
}

void module::core::graphics::ui::snapshot_lua_window_state()
{
    using namespace ImGui;
    const ImVec2 avail = GetContentRegionAvail();
    const ImVec2 cursor = GetCursorPos();
    const ImVec2 screen = GetCursorScreenPos();
    g_availX.store(avail.x, std::memory_order_relaxed);
    g_availY.store(avail.y, std::memory_order_relaxed);
    g_cursorX.store(cursor.x, std::memory_order_relaxed);
    g_cursorY.store(cursor.y, std::memory_order_relaxed);
    g_cursorScreenX.store(screen.x, std::memory_order_relaxed);
    g_cursorScreenY.store(screen.y, std::memory_order_relaxed);
}

module::core::graphics::ui::TextureResolverFn module::core::graphics::ui::resolve_texture_ref = nullptr;

namespace
{
std::mutex g_popupMutex;
std::unordered_map<std::string, bool> g_popupOpen;
std::unordered_map<std::string, uint32_t> g_ids;
float g_styleColors[ImGuiCol_COUNT][4] = {};
std::unordered_map<std::string, std::string> g_payloads;
std::unordered_map<std::string, std::pair<float, float>> g_textSizes;
std::mutex g_itemMutex;
struct ItemState
{
    float minX = 0.f, minY = 0.f, maxX = 0.f, maxY = 0.f;
    uint8_t hover = 0, active = 0, clicked = 0, edited = 0, focused = 0, visible = 0;
    uint8_t activated = 0, deactivated = 0, deactivatedAfterEdit = 0, toggledOpen = 0;
};
std::unordered_map<std::string, std::vector<ItemState>> g_items;
struct WindowState
{
    bool focused = false;
    bool hovered = false;
    bool appearing = false;
    bool collapsed = false;
};
std::unordered_map<std::string, WindowState> g_windowState;
std::atomic<int> g_mouseCursor{0};
std::atomic<float> g_fontSize{0.f};
std::atomic<float> g_textLineHeight{0.f};
std::atomic<float> g_winPosX{0.f}, g_winPosY{0.f}, g_winW{0.f}, g_winH{0.f};
std::atomic<float> g_scrollX{0.f}, g_scrollY{0.f};
std::atomic<float> g_contentMaxX{0.f}, g_contentMaxY{0.f}, g_cursorStartX{0.f}, g_cursorStartY{0.f};
std::atomic<float> g_scrollMaxX{0.f}, g_scrollMaxY{0.f};
std::atomic<float> g_frameH{0.f}, g_frameHS{0.f}, g_textLineSpacing{0.f};
std::atomic<int> g_anyItem[3];
}

bool module::core::graphics::ui::lua_any_item(int which)
{
    if (which < 0 || which > 2)
        return false;
    return g_anyItem[which].load(std::memory_order_relaxed) != 0;
}

void module::core::graphics::ui::lua_frame_metrics(float& frameHeight, float& frameHeightSpacing,
                                                   float& textLineSpacing)
{
    frameHeight = g_frameH.load(std::memory_order_relaxed);
    frameHeightSpacing = g_frameHS.load(std::memory_order_relaxed);
    textLineSpacing = g_textLineSpacing.load(std::memory_order_relaxed);
}

void module::core::graphics::ui::lua_window_metrics(float& contentMaxX, float& contentMaxY, float& cursorStartX,
                                                    float& cursorStartY, float& scrollMaxX, float& scrollMaxY)
{
    contentMaxX = g_contentMaxX.load(std::memory_order_relaxed);
    contentMaxY = g_contentMaxY.load(std::memory_order_relaxed);
    cursorStartX = g_cursorStartX.load(std::memory_order_relaxed);
    cursorStartY = g_cursorStartY.load(std::memory_order_relaxed);
    scrollMaxX = g_scrollMaxX.load(std::memory_order_relaxed);
    scrollMaxY = g_scrollMaxY.load(std::memory_order_relaxed);
}

void module::core::graphics::ui::lua_window_pos(float& x, float& y)
{
    x = g_winPosX.load(std::memory_order_relaxed);
    y = g_winPosY.load(std::memory_order_relaxed);
}

void module::core::graphics::ui::lua_window_size(float& w, float& h)
{
    w = g_winW.load(std::memory_order_relaxed);
    h = g_winH.load(std::memory_order_relaxed);
}

void module::core::graphics::ui::lua_scroll_pos(float& x, float& y)
{
    x = g_scrollX.load(std::memory_order_relaxed);
    y = g_scrollY.load(std::memory_order_relaxed);
}

bool module::core::graphics::ui::lua_window_focused(const char* window)
{
    std::lock_guard<std::mutex> lock(g_itemMutex);
    auto it = window ? g_windowState.find(window) : g_windowState.end();
    return it != g_windowState.end() && it->second.focused;
}

bool module::core::graphics::ui::lua_window_hovered(const char* window)
{
    std::lock_guard<std::mutex> lock(g_itemMutex);
    auto it = window ? g_windowState.find(window) : g_windowState.end();
    return it != g_windowState.end() && it->second.hovered;
}

bool module::core::graphics::ui::lua_window_appearing(const char* window)
{
    std::lock_guard<std::mutex> lock(g_itemMutex);
    auto it = window ? g_windowState.find(window) : g_windowState.end();
    return it != g_windowState.end() && it->second.appearing;
}

bool module::core::graphics::ui::lua_window_collapsed(const char* window)
{
    std::lock_guard<std::mutex> lock(g_itemMutex);
    auto it = window ? g_windowState.find(window) : g_windowState.end();
    return it != g_windowState.end() && it->second.collapsed;
}

int module::core::graphics::ui::lua_mouse_cursor()
{
    return g_mouseCursor.load(std::memory_order_relaxed);
}

void module::core::graphics::ui::lua_item_rect(const char* window, int ordinal, float& minX, float& minY, float& maxX,
                                               float& maxY)
{
    minX = minY = maxX = maxY = 0.f;
    if (!window || ordinal < 1)
        return;
    std::lock_guard<std::mutex> lock(g_itemMutex);
    auto it = g_items.find(window);
    if (it == g_items.end() || ordinal > (int)it->second.size())
        return;
    const ItemState& r = it->second[ordinal - 1];
    minX = r.minX;
    minY = r.minY;
    maxX = r.maxX;
    maxY = r.maxY;
}

int module::core::graphics::ui::lua_item_flag(const char* window, int ordinal, int which)
{
    if (!window || ordinal < 1)
        return 0;
    std::lock_guard<std::mutex> lock(g_itemMutex);
    auto it = g_items.find(window);
    if (it == g_items.end() || ordinal > (int)it->second.size())
        return 0;
    const ItemState& r = it->second[ordinal - 1];
    switch (which)
    {
    case 0:
        return r.hover;
    case 1:
        return r.active;
    case 2:
        return r.clicked;
    case 3:
        return r.edited;
    case 4:
        return r.focused;
    case 5:
        return r.visible;
    case 6:
        return r.activated;
    case 7:
        return r.deactivated;
    case 8:
        return r.deactivatedAfterEdit;
    case 9:
        return r.toggledOpen;
    default:
        return 0;
    }
}

float module::core::graphics::ui::lua_font_size()
{
    return g_fontSize.load(std::memory_order_relaxed);
}

float module::core::graphics::ui::lua_text_line_height()
{
    return g_textLineHeight.load(std::memory_order_relaxed);
}

namespace
{
struct TableState
{
    int columnCount = 0;
    int currentColumn = -1;
    int rowIndex = -1;
    int columnFlags = 0;
    std::vector<std::string> columnNames;
    std::vector<int> columnFlagsList;
};
std::mutex g_tableStateMutex;
std::unordered_map<std::string, TableState> g_tableState;
TableState table_state_copy(const char* window)
{
    if (!window)
        return {};
    std::lock_guard<std::mutex> lock(g_tableStateMutex);
    auto it = g_tableState.find(window);
    return it == g_tableState.end() ? TableState{} : it->second;
}
}

int module::core::graphics::ui::lua_table_column_count(const char* window)
{
    return table_state_copy(window).columnCount;
}

int module::core::graphics::ui::lua_table_column_index(const char* window)
{
    return table_state_copy(window).currentColumn + 1;
}

int module::core::graphics::ui::lua_table_row_index(const char* window)
{
    return table_state_copy(window).rowIndex;
}

int module::core::graphics::ui::lua_table_column_flags(const char* window, int column)
{
    const TableState st = table_state_copy(window);
    if (column > 0 && column <= (int)st.columnFlagsList.size())
        return st.columnFlagsList[column - 1];
    return st.columnFlags;
}

int module::core::graphics::ui::lua_table_column_name(const char* window, int column, char* out, size_t outSize)
{
    if (!out || outSize == 0)
        return 0;
    out[0] = '\0';
    const TableState state = table_state_copy(window);
    if (column < 1 || column > (int)state.columnNames.size())
        return 0;
    const std::string& name = state.columnNames[column - 1];
    strncpy_s(out, outSize, name.c_str(), _TRUNCATE);
    return (int)name.size();
}

bool module::core::graphics::ui::lua_item_hovered(const char* window, int ordinal)
{
    return lua_item_flag(window, ordinal, 0) != 0;
}

bool module::core::graphics::ui::lua_popup_open(const char* name)
{
    if (!name)
        return false;
    std::lock_guard<std::mutex> lock(g_popupMutex);
    auto it = g_popupOpen.find(name);
    return it != g_popupOpen.end() && it->second;
}

uint32_t module::core::graphics::ui::lua_get_id(const char* name)
{
    if (!name)
        return 0;
    std::lock_guard<std::mutex> lock(g_popupMutex);
    auto it = g_ids.find(name);
    return it == g_ids.end() ? 0 : it->second;
}

bool module::core::graphics::ui::lua_text_size(const char* text, float& x, float& y)
{
    x = y = 0.f;
    if (!text)
        return false;
    std::lock_guard<std::mutex> lock(g_popupMutex);
    auto it = g_textSizes.find(text);
    if (it == g_textSizes.end())
        return false;
    x = it->second.first;
    y = it->second.second;
    return true;
}

bool module::core::graphics::ui::lua_drag_source_open(const char* window)
{
    if (!window)
        return false;
    std::lock_guard<std::mutex> lock(g_popupMutex);
    auto it = g_popupOpen.find(std::string("drag:") + window);
    return it != g_popupOpen.end() && it->second;
}

bool module::core::graphics::ui::lua_drag_target_open(const char* window)
{
    if (!window)
        return false;
    std::lock_guard<std::mutex> lock(g_popupMutex);
    auto it = g_popupOpen.find(std::string("target:") + window);
    return it != g_popupOpen.end() && it->second;
}

bool module::core::graphics::ui::lua_accept_payload(const char* type, char* out, size_t outSize)
{
    if (!type || !out || outSize == 0)
        return false;
    out[0] = '\0';
    std::lock_guard<std::mutex> lock(g_popupMutex);
    auto it = g_payloads.find(type);
    if (it == g_payloads.end())
        return false;
    strncpy_s(out, outSize, it->second.c_str(), _TRUNCATE);
    return true;
}

bool module::core::graphics::ui::lua_style_color(int index, float& r, float& g, float& b, float& a)
{
    r = g = b = a = 0.f;
    if (index < 0 || index >= ImGuiCol_COUNT)
        return false;
    std::lock_guard<std::mutex> lock(g_popupMutex);
    r = g_styleColors[index][0];
    g = g_styleColors[index][1];
    b = g_styleColors[index][2];
    a = g_styleColors[index][3];
    return true;
}

bool module::core::graphics::ui::lua_key_down(int key)
{
    return key_query(g_keysDown, key);
}

bool module::core::graphics::ui::lua_key_pressed(int key)
{
    return key_query(g_keysPressed, key);
}

bool module::core::graphics::ui::lua_key_released(int key)
{
    return key_query(g_keysReleased, key);
}

bool module::core::graphics::ui::lua_key_repeated(int key)
{
    return key_query(g_keysRepeated, key);
}

bool module::core::graphics::ui::lua_mouse_state(int kind, int button)
{
    if (kind < 0 || kind > 4 || button < 0 || button > 4)
        return false;
    return g_mouseState[kind][button].load(std::memory_order_relaxed);
}

void module::core::graphics::ui::lua_content_avail(float& x, float& y)
{
    x = g_availX.load(std::memory_order_relaxed);
    y = g_availY.load(std::memory_order_relaxed);
}

void module::core::graphics::ui::lua_cursor_pos(float& x, float& y)
{
    x = g_cursorX.load(std::memory_order_relaxed);
    y = g_cursorY.load(std::memory_order_relaxed);
}

void module::core::graphics::ui::lua_cursor_screen_pos(float& x, float& y)
{
    x = g_cursorScreenX.load(std::memory_order_relaxed);
    y = g_cursorScreenY.load(std::memory_order_relaxed);
}

static std::unordered_map<std::string, bool> checkbox_states;
static std::unordered_map<std::string, float> slider_states;
static std::unordered_map<std::string, int> combo_states;
static std::unordered_map<std::string, int> listbox_states;

std::vector<module::core::graphics::ui::editor_tab_t> module::core::graphics::ui::c_ui::editor_tabs;
int module::core::graphics::ui::c_ui::active_tab = 0;
int module::core::graphics::ui::c_ui::tab_counter = 0;
int module::core::graphics::ui::c_ui::current_script = 0;
float module::core::graphics::ui::c_ui::ui_alpha = 0.0f;

static const char* script_labels[] = {"Infinite Yield.lua",  "UNC Check.lua", "Vuln Test.lua",   "Unnamed ESP.lua",
                                      "Myriad.lua",          "sUNC.lua",      "Cobalt.lua",      "Dex.lua",
                                      "Executor Tester.lua", "debUNC.lua",    "Thoroughtest.lua"};

static const char* script_sources[] = {
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/EdgeIY/infiniteyield/master/source\"))()"),
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/unified-naming-convention/NamingStandard/refs/heads/"
     "main/UNCCheckEnv.lua\"))()"),
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/zryr/Vulnerability-Check/refs/heads/main/"
     "Script\"))()"),
    ("pcall(function() "
     "loadstring(game:HttpGet('https://raw.githubusercontent.com/ic3w0lf22/Unnamed-ESP/master/UnnamedESP.lua'))() "
     "end)"),
    ("loadstring(game:HttpGetAsync(\"https://github.com/Proton-Utilities/Myriad/releases/latest/download/"
     "myriad.luau\"))()"),
    ("getgenv().sUNCDebug = {[\"printcheckpoints\"] = false, [\"delaybetweentests\"] = 0, [\"printtesttimetaken\"] = "
     "false} loadstring(game:HttpGet(\"https://script.sunc.su/\"))()"),
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/Wortexios/CobaltSpy/refs/heads/main/Cobalt\"))()"),
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/infyiff/backup/main/dex.lua\"))()"),
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/GmilerlolYT/ExecutorTester/refs/heads/main/"
     "Hi\"))()"),
    ("loadstring(game:HttpGet(\"https://github.com/alyssagithub/debUNC/raw/main/debUNC.luau\"))()"),
    ("loadstring(game:HttpGet(\"https://thoroughtest.lol/script\"))()")};

namespace
{
void seed_builtin_script(const std::filesystem::path& folder, const char* name, const char* source)
{
    if (!name || !name[0] || !source)
        return;
    std::error_code ec;
    const std::filesystem::path path = folder / name;
    if (std::filesystem::exists(path, ec) && !ec)
        return;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return;
    out << source << '\n';
}
}

void module::core::graphics::ui::ensure_builtin_scripts()
{
    if (Shared::scripts_folder.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(Shared::scripts_folder, ec);
    if (ec)
        return;
    for (int i = 0; i < IM_ARRAYSIZE(script_labels) && i < IM_ARRAYSIZE(script_sources); ++i)
        seed_builtin_script(Shared::scripts_folder, script_labels[i], script_sources[i]);
}

namespace
{
constexpr size_t kMaxQueuedCallbacks = 512;
constexpr size_t kMaxQueuedToasts = 32;

std::mutex& callback_mutex()
{
    static std::mutex mutex;
    return mutex;
}

std::deque<std::function<void(lua_State*)>>& callback_queue()
{
    static std::deque<std::function<void(lua_State*)>> queue;
    return queue;
}

struct toast_record_t
{
    std::string title;
    std::string content;
    std::chrono::steady_clock::time_point when;
};

std::deque<toast_record_t>& toast_history()
{
    static std::deque<toast_record_t> history;
    return history;
}

bool g_toasts_unread = false;

struct pending_toast_t
{
    std::string title;
    std::string content;
};

std::mutex& toast_mutex()
{
    static std::mutex mutex;
    return mutex;
}

std::deque<pending_toast_t>& toast_queue()
{
    static std::deque<pending_toast_t> queue;
    return queue;
}
}

void module::core::graphics::ui::c_ui::queue_callback(std::function<void(lua_State*)> callback)
{
    if (!callback)
        return;
    std::lock_guard<std::mutex> lock(callback_mutex());
    if (callback_queue().size() >= kMaxQueuedCallbacks)
        callback_queue().pop_front();
    callback_queue().push_back(std::move(callback));
}

void module::core::graphics::ui::c_ui::run_pending_callbacks(lua_State* L)
{
    std::deque<std::function<void(lua_State*)>> batch;
    {
        std::lock_guard<std::mutex> lock(callback_mutex());
        batch.swap(callback_queue());
    }

    if (!L)
        return;

    for (auto& callback : batch)
        callback(L);
}

void module::core::graphics::ui::c_ui::queue_toast(const std::string& title, const std::string& content)
{
    std::lock_guard<std::mutex> lock(toast_mutex());
    if (toast_queue().size() >= kMaxQueuedToasts)
        toast_queue().pop_front();
    toast_queue().push_back({title, content});
}

void module::core::graphics::ui::c_ui::flush_toasts()
{
    std::deque<pending_toast_t> batch;
    {
        std::lock_guard<std::mutex> lock(toast_mutex());
        batch.swap(toast_queue());
    }

    for (auto& toast : batch)
    {
        toast_history().push_back({toast.title, toast.content, std::chrono::steady_clock::now()});
        if (toast_history().size() > 8)
            toast_history().pop_front();
        g_toasts_unread = true;
        ImGuiToast entry(ImGuiToastType_Info, 5000);
        entry.set_title("%s", toast.title.c_str());
        entry.set_content("%s", toast.content.c_str());
        ImGui::InsertNotification(entry);
    }
}

void module::core::graphics::ui::c_ui::fire_callback_void(int ref)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pcall(L, 0, 0, 0);
        });
}

void module::core::graphics::ui::c_ui::fire_callback_bool(int ref, bool val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pushboolean(L, val);
            lua_pcall(L, 1, 0, 0);
        });
}

void module::core::graphics::ui::c_ui::fire_callback_float(int ref, float val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pushnumber(L, val);
            lua_pcall(L, 1, 0, 0);
        });
}

void module::core::graphics::ui::c_ui::fire_callback_str(int ref, const std::string& val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pushstring(L, val.c_str());
            lua_pcall(L, 1, 0, 0);
        });
}

void module::core::graphics::ui::c_ui::fire_callback_int(int ref, int val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pushinteger(L, val);
            lua_pcall(L, 1, 0, 0);
        });
}

void module::core::graphics::ui::c_ui::fire_callback_color(int ref, float r, float g, float b, float a)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, r, g, b, a](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pushnumber(L, r);
            lua_pushnumber(L, g);
            lua_pushnumber(L, b);
            lua_pushnumber(L, a);
            lua_pcall(L, 4, 0, 0);
        });
}

namespace
{
void apply_oled_lua_palette(TextEditor& editor)
{
    editor.SetLanguageDefinition(TextEditor::Lua());
    editor.SetShowWhitespaces(false);
    editor.SetTabSize(4);

    TextEditor::Palette pal = TextEditor::GetDarkPalette();
    pal[static_cast<int>(TextEditor::PaletteIndex::Default)] = IM_COL32(204, 204, 204, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Keyword)] = IM_COL32(248, 109, 124, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Number)] = IM_COL32(255, 198, 0, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::String)] = IM_COL32(173, 241, 149, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::CharLiteral)] = IM_COL32(173, 241, 149, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Punctuation)] = IM_COL32(204, 204, 204, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Preprocessor)] = IM_COL32(204, 204, 204, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Identifier)] = IM_COL32(204, 204, 204, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::KnownIdentifier)] = IM_COL32(132, 214, 247, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::PreprocIdentifier)] = IM_COL32(204, 204, 204, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Comment)] = IM_COL32(102, 102, 102, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::MultiLineComment)] = IM_COL32(102, 102, 102, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::FunctionName)] = IM_COL32(253, 251, 172, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Builtin)] = IM_COL32(132, 214, 247, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Property)] = IM_COL32(97, 161, 241, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Literal)] = IM_COL32(255, 198, 0, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Background)] = IM_COL32(9, 15, 25, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Cursor)] = IM_COL32(241, 245, 249, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Selection)] = IM_COL32(86, 130, 190, 80);
    pal[static_cast<int>(TextEditor::PaletteIndex::ErrorMarker)] = IM_COL32(239, 92, 108, 44);
    pal[static_cast<int>(TextEditor::PaletteIndex::Breakpoint)] = IM_COL32(255, 68, 68, 128);
    pal[static_cast<int>(TextEditor::PaletteIndex::LineNumber)] = IM_COL32(84, 100, 124, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::CurrentLineFill)] = IM_COL32(17, 25, 38, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::CurrentLineFillInactive)] = IM_COL32(14, 21, 33, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::CurrentLineEdge)] = IM_COL32(0, 0, 0, 0);
    editor.SetPalette(pal);
}
}

namespace
{
Instances::DispatchMode g_execute_mode = Instances::DispatchMode::All;
std::unordered_set<std::string> g_selected_instance_ids;
bool g_tabs_dirty = false;
std::chrono::steady_clock::time_point g_tabs_dirty_since{};

std::filesystem::path get_tabs_state_path()
{
    if (!Shared::workspace_folder.empty())
        return Shared::workspace_folder.parent_path() / "tabs.json";
    return {};
}

std::string editor_text(const TextEditor& editor)
{
    std::string text = editor.GetText();
    if (!text.empty() && text.back() == '\n')
        text.pop_back();
    return text;
}

void save_editor_tabs_now()
{
    const auto path = get_tabs_state_path();
    if (path.empty())
        return;
    try
    {
        nlohmann::json root;
        root["active_tab"] = module::core::graphics::ui::c_ui::active_tab;
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& tab : module::core::graphics::ui::c_ui::editor_tabs)
        {
            nlohmann::json item;
            item["name"] = tab.name;
            item["content"] = editor_text(tab.editor);
            arr.push_back(std::move(item));
        }
        root["tabs"] = std::move(arr);

        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (out)
        {
            const std::string dumped = root.dump();
            out.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
        }
    }
    catch (...)
    {
    }
    g_tabs_dirty = false;
}

namespace script_check = module::core::graphics::ui::script_check;

struct editor_check_t
{
    uint64_t tab = 0;
    uint64_t revision = 0;
    uint64_t globals = 0;
    bool queued = false;
    std::chrono::steady_clock::time_point due{};
    std::shared_ptr<const script_check::report> shown;
} g_check;

void queue_script_check(int delay_ms)
{
    ++g_check.revision;
    g_check.queued = true;
    g_check.due = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
}

std::string first_line(const std::string& text)
{
    return text.substr(0, text.find('\n'));
}

void update_script_check(module::core::graphics::ui::editor_tab_t& tab)
{
    const uint64_t globals = script_check::globals_version();
    if (g_check.tab != tab.id || g_check.globals != globals)
    {
        if (g_check.tab != tab.id)
        {
            g_check.shown.reset();
            tab.editor.SetErrorMarkers({});
        }
        g_check.tab = tab.id;
        g_check.globals = globals;
        queue_script_check(0);
    }
    if (g_check.queued && std::chrono::steady_clock::now() >= g_check.due)
    {
        g_check.queued = false;
        script_check::submit(tab.id, g_check.revision, editor_text(tab.editor));
    }
    const auto result = script_check::latest();
    if (!result || result == g_check.shown || result->tab != tab.id || result->revision != g_check.revision)
        return;
    g_check.shown = result;
    TextEditor::ErrorMarkers markers;
    const int last_line = (std::max)(1, tab.editor.GetTotalLines());
    for (const auto& problem : result->problems)
    {
        std::string& text = markers[std::clamp(problem.line + 1, 1, last_line)];
        if (!text.empty())
            text += '\n';
        text += problem.message;
    }
    tab.editor.SetErrorMarkers(markers);
}

void jump_to_problem(TextEditor& editor, const script_check::problem& problem)
{
    const auto lines = editor.GetTextLines();
    if (lines.empty())
        return;
    const int line = std::clamp(problem.line, 0, static_cast<int>(lines.size()) - 1);
    const std::string& text = lines[line];
    const int tab_size = (std::max)(1, editor.GetTabSize());
    int column = 0;
    for (int i = 0; i < problem.column && i < static_cast<int>(text.size()); ++i)
    {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c == '\t')
            column = (column / tab_size + 1) * tab_size;
        else if ((c & 0xC0) != 0x80)
            ++column;
    }
    const TextEditor::Coordinates target(line, column);
    editor.SetSelection(target, target);
    editor.SetCursorPosition(target);
}

void mark_tabs_dirty()
{
    queue_script_check(300);
    g_tabs_dirty = true;
    g_tabs_dirty_since = std::chrono::steady_clock::now();
}

void maybe_autosave_editor_tabs()
{
    if (!g_tabs_dirty)
        return;
    if (std::chrono::steady_clock::now() - g_tabs_dirty_since >= std::chrono::milliseconds(1500))
        save_editor_tabs_now();
}

bool load_editor_tabs_from_disk()
{
    const auto path = get_tabs_state_path();
    if (path.empty())
        return false;
    try
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return false;
        std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (raw.empty())
            return false;
        const auto root = nlohmann::json::parse(raw);
        if (!root.is_object() || !root.contains("tabs") || !root["tabs"].is_array() || root["tabs"].empty())
            return false;

        module::core::graphics::ui::c_ui::editor_tabs.clear();
        for (const auto& item : root["tabs"])
        {
            if (!item.is_object())
                continue;
            const std::string name = item.value("name", std::string("Untitled"));
            const std::string content = item.value("content", std::string{});
            module::core::graphics::ui::c_ui::editor_tabs.emplace_back(name);
            apply_oled_lua_palette(module::core::graphics::ui::c_ui::editor_tabs.back().editor);
            if (!content.empty())
                module::core::graphics::ui::c_ui::editor_tabs.back().editor.SetText(content);
            ++module::core::graphics::ui::c_ui::tab_counter;
        }
        if (module::core::graphics::ui::c_ui::editor_tabs.empty())
            return false;
        int saved_active = root.value("active_tab", 0);
        if (saved_active < 0 || saved_active >= static_cast<int>(module::core::graphics::ui::c_ui::editor_tabs.size()))
            saved_active = 0;
        module::core::graphics::ui::c_ui::active_tab = saved_active;
        return true;
    }
    catch (...)
    {
        return false;
    }
}

const char* dispatch_mode_label(Instances::DispatchMode mode)
{
    switch (mode)
    {
    case Instances::DispatchMode::All:
        return "Execute All";
    case Instances::DispatchMode::Selected:
        return "Execute Selected";
    case Instances::DispatchMode::Current:
    default:
        return "Execute Current";
    }
}
}

void module::core::graphics::ui::c_ui::add_tab(const std::string& name, const std::string& content)
{
    tab_counter++;
    std::string tab_name = name.empty() ? ("Untitled-" + std::to_string(tab_counter)) : name;
    editor_tabs.emplace_back(tab_name);
    apply_oled_lua_palette(editor_tabs.back().editor);
    if (!content.empty())
        editor_tabs.back().editor.SetText(content);
    active_tab = static_cast<int>(editor_tabs.size()) - 1;
    save_editor_tabs_now();
}

void module::core::graphics::ui::c_ui::close_tab(int index)
{
    if (index < 0 || index >= (int)editor_tabs.size())
        return;
    if (editor_tabs.size() <= 1)
        return;
    editor_tabs.erase(editor_tabs.begin() + index);
    if (active_tab >= (int)editor_tabs.size())
        active_tab = (int)editor_tabs.size() - 1;
    save_editor_tabs_now();
}

void module::core::graphics::ui::c_ui::initialize()
{
    if (!load_editor_tabs_from_disk())
        add_tab("Untitled-1", std::string("print(\"") + ModuleInfo::ExecutorName + " ready\")");
}

static void execute_script(const std::string& src)
{
    if (src.empty())
        return;
    if (g_execute_mode == Instances::DispatchMode::Selected)
    {
        std::vector<std::string> ids(g_selected_instance_ids.begin(), g_selected_instance_ids.end());
        if (ids.empty())
        {
            module::core::graphics::ui::c_ui::queue_toast("Instances",
                                                          "No instances selected — select targets in Instances tab");
            return;
        }
        Instances::DispatchScriptToTargets(src, ids);
        return;
    }
    Instances::DispatchScript(src, g_execute_mode);
}

namespace
{
std::vector<bool> g_menuOpen;
std::vector<bool> g_tableOpen;
std::vector<bool> g_popupOpenStack;
std::vector<bool> g_listBoxOpenStack;
std::vector<bool> g_comboOpenStack;
std::vector<bool> g_dragSourceStack;
std::vector<bool> g_dragTargetStack;
bool g_menuBarOpen = false;
bool g_mainMenuBarOpen = false;
}

static void render_instruction(module::core::graphics::ui::ui_instruction_t* inst, const std::string& window_name)
{
    using namespace ImGui;
    switch (inst->type)
    {
    case module::core::graphics::ui::ui_instruction_t::TEXT_COLORED:
    {
        TextColored(ImVec4(inst->color[0], inst->color[1], inst->color[2], inst->color[3]), ("%s"),
                    inst->text_content.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TEXT_WRAPPED:
    {
        TextWrapped(("%s"), inst->text_content.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TEXT_DISABLED:
    {
        TextDisabled(("%s"), inst->text_content.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BULLET:
    {
        Bullet();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BULLET_TEXT:
    {
        BulletText(("%s"), inst->text_content.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TEXT:
    {
        if (!inst->text_title.empty() && !inst->text_content.empty())
            Text((("%s %s")), inst->text_title.c_str(), inst->text_content.c_str());
        else if (!inst->text_content.empty())
            Text((("%s")), inst->text_content.c_str());
        else
            Text((("%s")), inst->text_title.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BUTTON:
    {
        if (Button(inst->button_title.c_str()))
            module::core::graphics::ui::c_ui::fire_callback_void(inst->button_callback);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::CHECKBOX:
    {
        std::string id = window_name + ("/") + inst->checkbox_title;
        bool& s = checkbox_states[id];
        if (Checkbox(inst->checkbox_title.c_str(), &s))
            module::core::graphics::ui::c_ui::fire_callback_bool(inst->checkbox_callback, s);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::INPUT:
    {
        if (!inst->input_title.empty())
            Text((("%s")), inst->input_title.c_str());
        char buf[512];
        strncpy_s(buf, inst->input_text.c_str(), sizeof(buf) - 1);
        std::string label = (("##input") + std::to_string(reinterpret_cast<uintptr_t>(inst)));
        if (InputText(label.c_str(), buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            inst->input_text = buf;
            module::core::graphics::ui::c_ui::fire_callback_str(inst->input_callback, inst->input_text);
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SLIDER:
    {
        std::string id = window_name + ("/") + inst->slider_title;
        float& v = slider_states[id];
        if (SliderFloat(inst->slider_title.c_str(), &v, inst->slider_min, inst->slider_max))
            module::core::graphics::ui::c_ui::fire_callback_float(inst->slider_callback, v);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::LISTBOX:
    {
        std::string id = window_name + ("/") + inst->listbox_title;
        if (!listbox_states.count(id))
            listbox_states[id] = inst->current_item - 1;
        int& sel = listbox_states[id];
        if (BeginListBox(inst->listbox_title.c_str(), ImVec2(200, 100)))
        {
            for (int i = 0; i < (int)inst->items.size(); i++)
            {
                if (Selectable(inst->items[i].c_str(), sel == i))
                {
                    sel = i;
                    module::core::graphics::ui::c_ui::fire_callback_int(inst->listbox_callback, sel + 1);
                }
                if (sel == i)
                    SetItemDefaultFocus();
            }
            EndListBox();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::COMBO:
    {
        std::string id = window_name + ("/") + inst->combo_title;
        if (!combo_states.count(id))
            combo_states[id] = inst->current_item - 1;
        int& sel = combo_states[id];
        std::vector<const char*> items_c;
        for (auto& item : inst->items)
            items_c.push_back(item.c_str());
        if (!items_c.empty())
        {
            if (Combo(inst->combo_title.c_str(), &sel, items_c.data(), (int)items_c.size()))
                module::core::graphics::ui::c_ui::fire_callback_int(inst->combo_callback, sel + 1);
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::COLOR_EDIT3:
    {
        if (ColorEdit3(inst->text_title.c_str(), inst->color))
            module::core::graphics::ui::c_ui::fire_callback_color(inst->color_callback, inst->color[0], inst->color[1],
                                                                  inst->color[2], inst->color[3]);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::COLOR_PICKER3:
    {
        if (ColorPicker3(inst->text_title.c_str(), inst->color))
            module::core::graphics::ui::c_ui::fire_callback_color(inst->color_callback, inst->color[0], inst->color[1],
                                                                  inst->color[2], inst->color[3]);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TREE_NODE_EX:
    {
        if (TreeNodeEx(inst->treename_title.c_str(), inst->table_flags))
        {
            module::core::graphics::ui::c_ui::fire_callback_void(inst->treenode_callback);
            TreePop();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::COLOR_PICKER:
    {
        if (ColorEdit4(inst->text_title.c_str(), inst->color))
            module::core::graphics::ui::c_ui::fire_callback_color(inst->color_callback, inst->color[0], inst->color[1],
                                                                  inst->color[2], inst->color[3]);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PROGRESS_BAR:
    {
        std::string overlay = std::to_string((int)(inst->progress_value * 100)) + ("%");
        ProgressBar(inst->progress_value, ImVec2(-1, 0), overlay.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SEPARATOR:
    {
        Separator();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SAME_LINE:
    {
        SameLine();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SPACING:
    {
        Spacing();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TREE_NODE:
    {
        if (TreeNode(inst->treename_title.c_str()))
        {
            module::core::graphics::ui::c_ui::fire_callback_void(inst->treenode_callback);
            TreePop();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TOOLTIP:
    {
        if (IsItemHovered())
        {
            BeginTooltip();
            Text(("%s"), inst->tooltip_text.c_str());
            EndTooltip();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::COLUMNS:
    {
        Columns(inst->columns_count);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::NEXT_COLUMN:
    {
        NextColumn();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SELECTABLE:
    {
        if (Selectable(inst->selectable_title.c_str(), inst->selectable_selected,
                       (ImGuiSelectableFlags)inst->selectable_flags))
            module::core::graphics::ui::c_ui::fire_callback_void(inst->selectable_callback);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_CURSOR_POS:
    {
        SetCursorPos(ImVec2(inst->window_pos[0], inst->window_pos[1]));
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_SCROLL_X:
    {
        SetScrollX(inst->float_value);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_SCROLL_Y:
    {
        SetScrollY(inst->float_value);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::IMAGE:
    case module::core::graphics::ui::ui_instruction_t::IMAGE_BUTTON:
    {
        void* tex = module::core::graphics::ui::resolve_texture_ref
                        ? module::core::graphics::ui::resolve_texture_ref(Shared::ExploitThread, inst->texture_ref)
                        : nullptr;
        if (!tex)
            break;
        const ImVec2 size(inst->image_size[0], inst->image_size[1]);
        const ImVec2 uv0(inst->uv0[0], inst->uv0[1]);
        const ImVec2 uv1(inst->uv1[0], inst->uv1[1]);
        const ImVec4 tint(inst->tint[0], inst->tint[1], inst->tint[2], inst->tint[3]);
        const ImVec4 border(inst->border[0], inst->border[1], inst->border[2], inst->border[3]);
        if (inst->type == module::core::graphics::ui::ui_instruction_t::IMAGE)
        {
            Image(reinterpret_cast<ImTextureID>(tex), size, uv0, uv1, tint, border);
        }
        else if (ImageButton(reinterpret_cast<ImTextureID>(tex), size, uv0, uv1, -1, border, tint))
        {
            module::core::graphics::ui::c_ui::fire_callback_void(inst->button_callback);
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SMALL_BUTTON:
    {
        if (SmallButton(inst->button_title.c_str()))
            module::core::graphics::ui::c_ui::fire_callback_void(inst->button_callback);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::ARROW_BUTTON:
    {
        ArrowButton(inst->menu_title.c_str(), (ImGuiDir)inst->style_index);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::INVISIBLE_BUTTON:
    {
        if (InvisibleButton(inst->child_id.c_str(), ImVec2(inst->image_size[0], inst->image_size[1])))
            module::core::graphics::ui::c_ui::fire_callback_void(inst->button_callback);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_ITEM_TOOLTIP:
    {
        if (IsItemHovered())
        {
            BeginTooltip();
            TextUnformatted(inst->tooltip_text.c_str());
            EndTooltip();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TABLE_SET_BG_COLOR:
    {
        TableSetBgColor((ImGuiTableBgTarget)inst->table_flags,
                        GetColorU32(ImVec4(inst->color[0], inst->color[1], inst->color[2], inst->color[3])),
                        inst->columns_count);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TABLE_SET_COLUMN_ENABLED:
    {
        TableSetColumnEnabled(inst->columns_count, inst->window_flag);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TABLE_HEADER:
    {
        TableHeader(inst->menu_title.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TABLE_NEXT_ROW_FLAGS:
    {
        TableNextRow((ImGuiTableRowFlags)inst->table_flags, inst->float_value);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TAB_ITEM_BUTTON:
    {
        if (TabItemButton(inst->menu_title.c_str(), (ImGuiTabItemFlags)inst->table_flags))
            module::core::graphics::ui::c_ui::fire_callback_void(inst->button_callback);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BUTTON_EX:
    {
        if (ButtonEx(inst->button_title.c_str(), ImVec2(inst->image_size[0], inst->image_size[1]),
                     (ImGuiButtonFlags)inst->table_flags))
            module::core::graphics::ui::c_ui::fire_callback_void(inst->button_callback);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::ARROW_BUTTON_EX:
    {
        ArrowButtonEx(inst->menu_title.c_str(), (ImGuiDir)inst->style_index,
                      ImVec2(inst->image_size[0], inst->image_size[1]), (ImGuiButtonFlags)inst->table_flags);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_TOOLTIP_EX:
    {
        BeginTooltipEx((ImGuiTooltipFlags)inst->table_flags, (ImGuiWindowFlags)inst->style_index);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_GROUP:
    {
        BeginGroup();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_GROUP:
    {
        EndGroup();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_LIST_BOX:
    {
        g_listBoxOpenStack.push_back(
            BeginListBox(inst->menu_title.c_str(), ImVec2(inst->child_size[0], inst->child_size[1])));
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_LIST_BOX:
    {
        if (!g_listBoxOpenStack.empty())
        {
            if (g_listBoxOpenStack.back())
                EndListBox();
            g_listBoxOpenStack.pop_back();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_TOOLTIP:
    {
        BeginTooltip();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_TOOLTIP:
    {
        EndTooltip();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_ITEM_ALLOW_OVERLAP:
    {
        SetItemAllowOverlap();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_CURSOR_SCREEN_POS:
    {
        SetCursorScreenPos(ImVec2(inst->window_pos[0], inst->window_pos[1]));
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::OPEN_POPUP_ON_ITEM_CLICK:
    {
        OpenPopupOnItemClick(inst->menu_title.empty() ? nullptr : inst->menu_title.c_str(),
                             (ImGuiPopupFlags)inst->table_flags);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_TAB_ITEM_CLOSED:
    {
        SetTabItemClosed(inst->menu_title.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_DRAG_SOURCE:
    {
        const bool open = BeginDragDropSource(inst->table_flags);
        g_dragSourceStack.push_back(open);
        {
            std::lock_guard<std::mutex> lock(g_popupMutex);
            g_popupOpen[std::string("drag:") + window_name] = open;
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_DRAG_SOURCE:
    {
        if (!g_dragSourceStack.empty())
        {
            if (g_dragSourceStack.back())
                EndDragDropSource();
            g_dragSourceStack.pop_back();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_DRAG_PAYLOAD:
    {
        if (!g_dragSourceStack.empty() && g_dragSourceStack.back())
            SetDragDropPayload(inst->menu_title.c_str(), inst->text_content.data(), inst->text_content.size());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_DRAG_TARGET:
    {
        const bool open = BeginDragDropTarget();
        g_dragTargetStack.push_back(open);
        {
            std::lock_guard<std::mutex> lock(g_popupMutex);
            g_popupOpen[std::string("target:") + window_name] = open;
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_DRAG_TARGET:
    {
        if (!g_dragTargetStack.empty())
        {
            if (g_dragTargetStack.back())
                EndDragDropTarget();
            g_dragTargetStack.pop_back();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::ALIGN_TEXT:
    {
        AlignTextToFramePadding();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SLIDER_ANGLE:
    {
        std::string id = window_name + ("/angle/") + inst->slider_title;
        float& rad = slider_states[id];
        if (SliderAngle(inst->slider_title.c_str(), &rad, inst->slider_min, inst->slider_max))
            module::core::graphics::ui::c_ui::fire_callback_float(inst->slider_callback, rad);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::CALC_TEXT_SIZE:
    {
        const ImVec2 sz = CalcTextSize(inst->text_content.c_str());
        std::lock_guard<std::mutex> lock(g_popupMutex);
        g_textSizes[inst->text_content] = {sz.x, sz.y};
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::DRAW_CIRCLE:
    case module::core::graphics::ui::ui_instruction_t::DRAW_CIRCLE_FILLED:
    {
        ImDrawList* dl = GetWindowDrawList();
        const ImVec2 center(inst->window_pos[0], inst->window_pos[1]);
        const ImU32 col = GetColorU32(ImVec4(inst->color[0], inst->color[1], inst->color[2], inst->color[3]));
        if (inst->type == module::core::graphics::ui::ui_instruction_t::DRAW_CIRCLE)
            dl->AddCircle(center, inst->float_value, col, 0, 1.5f);
        else
            dl->AddCircleFilled(center, inst->float_value, col);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::DRAW_LINE:
    {
        ImDrawList* dl = GetWindowDrawList();
        const ImU32 col = GetColorU32(ImVec4(inst->color[0], inst->color[1], inst->color[2], inst->color[3]));
        dl->AddLine(ImVec2(inst->window_pos[0], inst->window_pos[1]), ImVec2(inst->image_size[0], inst->image_size[1]),
                    col, 1.5f);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::DRAW_RECT:
    case module::core::graphics::ui::ui_instruction_t::DRAW_RECT_FILLED:
    {
        ImDrawList* dl = GetWindowDrawList();
        const ImU32 col = GetColorU32(ImVec4(inst->color[0], inst->color[1], inst->color[2], inst->color[3]));
        const ImVec2 p1(inst->window_pos[0], inst->window_pos[1]);
        const ImVec2 p2(inst->image_size[0], inst->image_size[1]);
        if (inst->type == module::core::graphics::ui::ui_instruction_t::DRAW_RECT)
            dl->AddRect(p1, p2, col, 0.f, 0, 1.5f);
        else
            dl->AddRectFilled(p1, p2, col);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::DRAW_TEXT:
    {
        ImDrawList* dl = GetWindowDrawList();
        const ImU32 col = GetColorU32(ImVec4(inst->color[0], inst->color[1], inst->color[2], inst->color[3]));
        dl->AddText(ImVec2(inst->window_pos[0], inst->window_pos[1]), col, inst->text_content.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::DOCK_SPACE:
    {
        DockSpace(GetID(inst->menu_title.c_str()), ImVec2(inst->window_size[0], inst->window_size[1]),
                  (ImGuiDockNodeFlags)inst->table_flags);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::ACCEPT_DRAG_PAYLOAD:
    {
        const ImGuiPayload* payload = AcceptDragDropPayload(inst->menu_title.c_str(), inst->table_flags);
        if (payload && payload->Data && payload->DataSize > 0)
        {
            std::lock_guard<std::mutex> lock(g_popupMutex);
            g_payloads[inst->menu_title] =
                std::string(static_cast<const char*>(payload->Data), (size_t)payload->DataSize);
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::GET_STYLE_COLOR:
    {
        if (inst->style_index >= 0 && inst->style_index < ImGuiCol_COUNT)
        {
            const ImVec4 col = GetStyleColorVec4((ImGuiCol)inst->style_index);
            std::lock_guard<std::mutex> lock(g_popupMutex);
            g_styleColors[inst->style_index][0] = col.x;
            g_styleColors[inst->style_index][1] = col.y;
            g_styleColors[inst->style_index][2] = col.z;
            g_styleColors[inst->style_index][3] = col.w;
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::INPUT_MULTILINE:
    {
        char buf[512];
        strncpy_s(buf, inst->input_text.c_str(), sizeof(buf) - 1);
        if (InputTextMultiline(inst->input_title.c_str(), buf, sizeof(buf), ImVec2(0, 0)))
        {
            inst->input_text = buf;
            module::core::graphics::ui::c_ui::fire_callback_str(inst->input_callback, inst->input_text);
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::INPUT_WITH_HINT:
    {
        char buf[512] = {};
        if (InputTextWithHint(inst->input_title.c_str(), inst->text_title.c_str(), buf, sizeof(buf)))
            module::core::graphics::ui::c_ui::fire_callback_str(inst->input_callback, buf);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::COLOR_BUTTON:
    {
        if (ColorButton(inst->text_title.c_str(),
                        ImVec4(inst->color[0], inst->color[1], inst->color[2], inst->color[3])))
            module::core::graphics::ui::c_ui::fire_callback_void(inst->button_callback);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SEPARATOR_TEXT:
    {
        TextUnformatted(inst->text_title.c_str());
        Separator();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::INDENT:
    {
        Indent();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::UNINDENT:
    {
        Unindent();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_NEXT_ITEM_OPEN:
    {
        SetNextItemOpen(inst->window_flag);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_SCROLL_HERE_Y:
    {
        SetScrollHereY(inst->float_value);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_ITEM_DEFAULT_FOCUS:
    {
        SetItemDefaultFocus();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::STYLE_COLORS:
    {
        switch (inst->style_index)
        {
        case 0:
            StyleColorsDark();
            break;
        case 1:
            StyleColorsClassic();
            break;
        case 2:
            StyleColorsLight();
            break;
        default:
            break;
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::RADIO:
    {
        if (RadioButton(inst->radio_title.c_str(), inst->radio_selected))
            module::core::graphics::ui::c_ui::fire_callback_void(inst->radio_callback);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PLOT_LINES:
    {
        if (!inst->plot_values.empty())
            PlotLines(inst->plot_title.c_str(), inst->plot_values.data(), (int)inst->plot_values.size(), 0, nullptr,
                      inst->plot_min, inst->plot_max);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PLOT_HISTOGRAM:
    {
        if (!inst->plot_values.empty())
            PlotHistogram(inst->plot_title.c_str(), inst->plot_values.data(), (int)inst->plot_values.size(), 0, nullptr,
                          inst->plot_min, inst->plot_max);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PUSH_FONT:
    {
        ImFont* f = inst->font_ptr ? static_cast<ImFont*>(inst->font_ptr) : nullptr;
        ImFontAtlas* fonts = GetIO().Fonts;
        if (!f && fonts && !inst->font_name.empty())
        {
            for (int i = 0; i < fonts->Fonts.Size; ++i)
            {
                ImFont* candidate = fonts->Fonts[i];
                if (candidate && candidate->ConfigData && candidate->ConfigData->Name[0] &&
                    inst->font_name == candidate->ConfigData->Name)
                {
                    f = candidate;
                    break;
                }
            }
        }
        if (!f && fonts && inst->font_index >= 0 && inst->font_index < fonts->Fonts.Size)
            f = fonts->Fonts[inst->font_index];
        if (f)
            PushFont(f);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::POP_FONT:
    {
        PopFont();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PUSH_STYLE_COLOR:
    {
        PushStyleColor(inst->style_index,
                       ImVec4(inst->style_color[0], inst->style_color[1], inst->style_color[2], inst->style_color[3]));
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::POP_STYLE_COLOR:
    {
        PopStyleColor(inst->pop_count);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_CHILD:
    {
        BeginChild(inst->child_id.c_str(), ImVec2(inst->child_size[0], inst->child_size[1]), inst->child_border,
                   (ImGuiWindowFlags)inst->child_flags);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_CHILD:
    {
        EndChild();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PUSH_ITEM_WIDTH:
    {
        PushItemWidth(inst->item_width);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::POP_ITEM_WIDTH:
    {
        PopItemWidth();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_NEXT_ITEM_WIDTH:
    {
        SetNextItemWidth(inst->item_width);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_MENU_BAR:
    {
        g_menuBarOpen = BeginMenuBar();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_MENU_BAR:
    {
        if (g_menuBarOpen)
            EndMenuBar();
        g_menuBarOpen = false;
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_MENU:
    {
        g_menuOpen.push_back(ImGui::BeginMenu(inst->menu_title.c_str()));
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_MENU:
    {
        if (!g_menuOpen.empty())
        {
            if (g_menuOpen.back())
                ImGui::EndMenu();
            g_menuOpen.pop_back();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::MENU_ITEM:
    {
        if (MenuItem(inst->menu_title.c_str()))
            module::core::graphics::ui::c_ui::fire_callback_void(inst->button_callback);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_TABLE:
    {
        const bool open = BeginTable(inst->table_id.c_str(), inst->table_columns, (ImGuiTableFlags)inst->table_flags);
        g_tableOpen.push_back(open);
        if (open)
        {
            std::lock_guard<std::mutex> lock(g_tableStateMutex);
            TableState& st = g_tableState[window_name];
            st.columnCount = inst->table_columns;
            st.currentColumn = -1;
            st.rowIndex = -1;
            st.columnNames.clear();
            st.columnFlagsList.clear();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_TABLE:
    {
        if (!g_tableOpen.empty())
        {
            if (g_tableOpen.back())
                EndTable();
            g_tableOpen.pop_back();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TABLE_NEXT_ROW:
    {
        TableNextRow();
        std::lock_guard<std::mutex> lock(g_tableStateMutex);
        TableState& st = g_tableState[window_name];
        ++st.rowIndex;
        st.currentColumn = -1;
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TABLE_NEXT_COLUMN:
    {
        TableNextColumn();
        std::lock_guard<std::mutex> lock(g_tableStateMutex);
        TableState& st = g_tableState[window_name];
        ++st.currentColumn;
        st.columnFlags = (int)TableGetColumnFlags();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TABLE_SET_COLUMN_INDEX:
    {
        TableSetColumnIndex((int)inst->style_index);
        std::lock_guard<std::mutex> lock(g_tableStateMutex);
        TableState& st = g_tableState[window_name];
        st.currentColumn = (int)inst->style_index;
        st.columnFlags = (int)TableGetColumnFlags();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TABLE_SETUP_SCROLL_FREEZE:
    {
        TableSetupScrollFreeze(inst->columns_count, inst->table_columns);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PUSH_CLIP_RECT:
    {
        PushClipRect(ImVec2(inst->window_pos[0], inst->window_pos[1]),
                     ImVec2(inst->window_size[0], inst->window_size[1]), inst->window_flag);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::POP_CLIP_RECT:
    {
        PopClipRect();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_SCROLL_HERE_X:
    {
        SetScrollHereX(inst->float_value);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PUSH_ALLOW_KEYBOARD_FOCUS:
    {
        PushAllowKeyboardFocus(inst->window_flag);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::POP_ALLOW_KEYBOARD_FOCUS:
    {
        PopAllowKeyboardFocus();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TABLE_SETUP_COLUMN:
    {
        TableSetupColumn(inst->column_name.c_str(), (ImGuiTableColumnFlags)inst->table_flags, inst->float_value);
        std::lock_guard<std::mutex> lock(g_tableStateMutex);
        TableState& st = g_tableState[window_name];
        st.columnNames.push_back(inst->column_name);
        st.columnFlagsList.push_back((int)TableGetColumnFlags((int)st.columnNames.size()));
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TABLE_HEADERS_ROW:
    {
        TableHeadersRow();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::OPEN_POPUP:
    {
        OpenPopup(inst->menu_title.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_POPUP:
    {
        const bool open = BeginPopup(inst->menu_title.c_str());
        g_popupOpenStack.push_back(open);
        {
            std::lock_guard<std::mutex> lock(g_popupMutex);
            g_popupOpen[inst->menu_title] = open;
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_POPUP:
    {
        if (!g_popupOpenStack.empty())
        {
            if (g_popupOpenStack.back())
                EndPopup();
            g_popupOpenStack.pop_back();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::CLOSE_CURRENT_POPUP:
    {
        CloseCurrentPopup();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PUSH_TEXT_WRAP:
    {
        PushTextWrapPos(inst->float_value);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::POP_TEXT_WRAP:
    {
        PopTextWrapPos();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::KEYBOARD_FOCUS:
    {
        SetKeyboardFocusHere();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::DRAG_FLOAT:
    {
        std::string id = window_name + ("/drag/") + inst->slider_title;
        float& v = slider_states[id];
        if (DragFloat(inst->slider_title.c_str(), &v, 0.1f, inst->slider_min, inst->slider_max))
            module::core::graphics::ui::c_ui::fire_callback_float(inst->slider_callback, v);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::DRAG_INT:
    {
        std::string id = window_name + ("/dragi/") + inst->slider_title;
        int& v = combo_states[id];
        if (DragInt(inst->slider_title.c_str(), &v, 1, (int)inst->slider_min, (int)inst->slider_max))
            module::core::graphics::ui::c_ui::fire_callback_int(inst->slider_callback, v);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::INPUT_FLOAT:
    {
        std::string id = window_name + ("/inf/") + inst->input_title;
        float& v = slider_states[id];
        if (InputFloat(inst->input_title.c_str(), &v))
            module::core::graphics::ui::c_ui::fire_callback_float(inst->input_callback, v);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::INPUT_INT:
    {
        std::string id = window_name + ("/ini/") + inst->input_title;
        int& v = combo_states[id];
        if (InputInt(inst->input_title.c_str(), &v))
            module::core::graphics::ui::c_ui::fire_callback_int(inst->input_callback, v);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::GET_ID:
    {
        const uint32_t id = GetID(inst->menu_title.c_str());
        std::lock_guard<std::mutex> lock(g_popupMutex);
        g_ids[inst->menu_title] = id;
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TEXT_EX:
    {
        TextUnformatted(inst->text_title.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_POPUP_CONTEXT:
    {
        const char* id = inst->menu_title.empty() ? nullptr : inst->menu_title.c_str();
        bool open = false;
        if (inst->style_index == 1)
            open = BeginPopupContextWindow(id, (ImGuiPopupFlags)inst->table_flags);
        else if (inst->style_index == 2)
            open = BeginPopupContextVoid(id, (ImGuiPopupFlags)inst->table_flags);
        else
            open = BeginPopupContextItem(id, (ImGuiPopupFlags)inst->table_flags);
        g_popupOpenStack.push_back(open);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_COMBO:
    {
        const bool open = BeginCombo(inst->menu_title.c_str(), inst->text_title.c_str());
        g_comboOpenStack.push_back(open);
        {
            std::lock_guard<std::mutex> lock(g_popupMutex);
            g_popupOpen[("combo:") + inst->menu_title] = open;
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_COMBO:
    {
        if (!g_comboOpenStack.empty())
        {
            if (g_comboOpenStack.back())
                EndCombo();
            g_comboOpenStack.pop_back();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PUSH_ITEM_FLAG:
    {
        PushItemFlag((ImGuiItemFlags)inst->style_index, inst->window_flag);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::POP_ITEM_FLAG:
    {
        PopItemFlag();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SET_MOUSE_CURSOR:
    {
        SetMouseCursor((ImGuiMouseCursor)inst->style_index);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_POPUP_MODAL:
    {
        bool open = inst->window_flag;
        const bool shown = BeginPopupModal(inst->menu_title.c_str(), &open);
        g_popupOpenStack.push_back(shown);
        {
            std::lock_guard<std::mutex> lock(g_popupMutex);
            g_popupOpen[inst->menu_title] = shown;
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BEGIN_MAIN_MENU_BAR:
    {
        g_mainMenuBarOpen = BeginMainMenuBar();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::END_MAIN_MENU_BAR:
    {
        if (g_mainMenuBarOpen)
            EndMainMenuBar();
        g_mainMenuBarOpen = false;
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PUSH_STYLE_VAR:
    {
        if (inst->style_var_is_vec)
            PushStyleVar((ImGuiStyleVar)inst->style_var_index, ImVec2(inst->style_var_vec[0], inst->style_var_vec[1]));
        else
            PushStyleVar((ImGuiStyleVar)inst->style_var_index, inst->style_var_value);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::POP_STYLE_VAR:
    {
        PopStyleVar(inst->pop_count);
        break;
    }
    default:
        break;
    }

    bool isItem = false;
    switch (inst->type)
    {
    case module::core::graphics::ui::ui_instruction_t::BUTTON:
    case module::core::graphics::ui::ui_instruction_t::CHECKBOX:
    case module::core::graphics::ui::ui_instruction_t::INPUT:
    case module::core::graphics::ui::ui_instruction_t::SLIDER:
    case module::core::graphics::ui::ui_instruction_t::LISTBOX:
    case module::core::graphics::ui::ui_instruction_t::COMBO:
    case module::core::graphics::ui::ui_instruction_t::COLOR_PICKER:
    case module::core::graphics::ui::ui_instruction_t::SELECTABLE:
    case module::core::graphics::ui::ui_instruction_t::RADIO:
    case module::core::graphics::ui::ui_instruction_t::MENU_ITEM:
    case module::core::graphics::ui::ui_instruction_t::TABITEM:
    case module::core::graphics::ui::ui_instruction_t::DRAG_FLOAT:
    case module::core::graphics::ui::ui_instruction_t::DRAG_INT:
    case module::core::graphics::ui::ui_instruction_t::INPUT_FLOAT:
    case module::core::graphics::ui::ui_instruction_t::INPUT_INT:
    case module::core::graphics::ui::ui_instruction_t::IMAGE_BUTTON:
    case module::core::graphics::ui::ui_instruction_t::TAB_ITEM_BUTTON:
    case module::core::graphics::ui::ui_instruction_t::SMALL_BUTTON:
    case module::core::graphics::ui::ui_instruction_t::ARROW_BUTTON:
    case module::core::graphics::ui::ui_instruction_t::INVISIBLE_BUTTON:
        isItem = true;
        break;
    default:
        break;
    }
    if (isItem)
    {
        ItemState st;
        const ImVec2 mn = GetItemRectMin();
        const ImVec2 mx = GetItemRectMax();
        st.minX = mn.x;
        st.minY = mn.y;
        st.maxX = mx.x;
        st.maxY = mx.y;
        st.hover = IsItemHovered() ? 1 : 0;
        st.active = IsItemActive() ? 1 : 0;
        st.clicked = IsItemClicked() ? 1 : 0;
        st.edited = IsItemEdited() ? 1 : 0;
        st.focused = IsItemFocused() ? 1 : 0;
        st.visible = IsItemVisible() ? 1 : 0;
        st.activated = IsItemActivated() ? 1 : 0;
        st.deactivated = IsItemDeactivated() ? 1 : 0;
        st.deactivatedAfterEdit = IsItemDeactivatedAfterEdit() ? 1 : 0;
        st.toggledOpen = IsItemToggledOpen() ? 1 : 0;
        std::lock_guard<std::mutex> lock(g_itemMutex);
        g_items[window_name].push_back(st);
    }
}

void module::core::graphics::ui::c_ui::draw_lua_ui()
{
    using namespace ImGui;
    std::lock_guard<std::mutex> queueLock(module::core::graphics::ui::ui_queue_mutex);
    std::unordered_map<std::string, std::vector<module::core::graphics::ui::ui_instruction_t*>> window_map;
    for (auto& inst : ui_queue)
        window_map[inst.ui_title].push_back(&inst);
    for (auto& [window_name, instructions] : window_map)
    {
        g_menuOpen.clear();
        g_tableOpen.clear();
        g_popupOpenStack.clear();
        g_listBoxOpenStack.clear();
        g_comboOpenStack.clear();
        g_dragSourceStack.clear();
        g_dragTargetStack.clear();
        g_menuBarOpen = false;
        g_mainMenuBarOpen = false;
        {
            std::lock_guard<std::mutex> itemLock(g_itemMutex);
            g_items[window_name].clear();
            WindowState ws;
            ws.focused = IsWindowFocused();
            ws.hovered = IsWindowHovered();
            ws.appearing = IsWindowAppearing();
            ws.collapsed = IsWindowCollapsed();
            g_windowState[window_name] = ws;
        }
        g_fontSize.store(GetFontSize(), std::memory_order_relaxed);
        g_textLineHeight.store(GetTextLineHeight(), std::memory_order_relaxed);
        {
            const ImVec2 wp = GetWindowPos();
            const ImVec2 ws = GetWindowSize();
            g_winPosX.store(wp.x, std::memory_order_relaxed);
            g_winPosY.store(wp.y, std::memory_order_relaxed);
            g_winW.store(ws.x, std::memory_order_relaxed);
            g_winH.store(ws.y, std::memory_order_relaxed);
        }
        for (auto* pre : instructions)
        {
            if (pre->type == module::core::graphics::ui::ui_instruction_t::SET_WINDOW_SIZE)
                SetNextWindowSize(ImVec2(pre->window_size[0], pre->window_size[1]), (ImGuiCond)pre->window_cond);
            else if (pre->type == module::core::graphics::ui::ui_instruction_t::SET_WINDOW_POS)
                SetNextWindowPos(ImVec2(pre->window_pos[0], pre->window_pos[1]), (ImGuiCond)pre->window_cond,
                                 ImVec2(pre->window_pivot[0], pre->window_pivot[1]));
            else if (pre->type == module::core::graphics::ui::ui_instruction_t::SET_WINDOW_COLLAPSED)
                SetNextWindowCollapsed(pre->window_flag);
            else if (pre->type == module::core::graphics::ui::ui_instruction_t::SET_WINDOW_FOCUS)
                SetNextWindowFocus();
            else if (pre->type == module::core::graphics::ui::ui_instruction_t::SET_WINDOW_BG_ALPHA)
                SetNextWindowBgAlpha(pre->float_value);
            else if (pre->type == module::core::graphics::ui::ui_instruction_t::SET_WINDOW_CONTENT_SIZE)
                SetNextWindowContentSize(ImVec2(pre->window_size[0], pre->window_size[1]));
            else if (pre->type == module::core::graphics::ui::ui_instruction_t::SET_NEXT_WINDOW_SCROLL)
                SetNextWindowScroll(ImVec2(pre->window_pos[0], pre->window_pos[1]));
            else if (pre->type == module::core::graphics::ui::ui_instruction_t::SET_WINDOW_SIZE_CONSTRAINTS)
                SetNextWindowSizeConstraints(ImVec2(pre->window_pos[0], pre->window_pos[1]),
                                             ImVec2(pre->window_size[0], pre->window_size[1]), nullptr, nullptr);
        }
        if (!Begin(window_name.c_str()))
        {
            End();
            continue;
        }
        snapshot_lua_window_state();
        using Type = module::core::graphics::ui::ui_instruction_t::Type;
        int popupSkip = 0;
        bool tabBarOpen = false;
        bool tabOpen = false;
        bool tabSelected = false;
        for (auto* inst : instructions)
        {
            if (inst->type == Type::TABBAR)
            {
                if (tabOpen)
                {
                    EndTabItem();
                    tabOpen = false;
                }
                if (tabBarOpen)
                    EndTabBar();
                tabBarOpen = BeginTabBar(inst->tabbar_title.c_str());
                tabSelected = false;
                continue;
            }
            if (inst->type == Type::TABITEM)
            {
                if (!tabBarOpen)
                    continue;
                if (tabOpen)
                {
                    EndTabItem();
                    tabOpen = false;
                }
                tabOpen = BeginTabItem(inst->tabitem_title.c_str()) != 0;
                tabSelected = tabOpen;
                continue;
            }
            if (tabBarOpen && !tabSelected)
                continue;

            const bool isPopupBegin = inst->type == Type::BEGIN_POPUP || inst->type == Type::BEGIN_POPUP_MODAL ||
                                      inst->type == Type::BEGIN_POPUP_CONTEXT;
            const bool isBlockBegin = isPopupBegin || inst->type == Type::BEGIN_COMBO;
            const bool isBlockEnd = inst->type == Type::END_POPUP || inst->type == Type::END_COMBO;
            if (popupSkip > 0)
            {
                if (isBlockBegin)
                    ++popupSkip;
                else if (isBlockEnd)
                {
                    --popupSkip;
                    if (popupSkip == 0)
                        render_instruction(inst, window_name);
                }
                continue;
            }
            render_instruction(inst, window_name);
            if (isPopupBegin && !g_popupOpenStack.empty() && !g_popupOpenStack.back())
                popupSkip = 1;
            else if (inst->type == Type::BEGIN_COMBO && !g_comboOpenStack.empty() && !g_comboOpenStack.back())
                popupSkip = 1;
        }
        if (tabOpen)
            EndTabItem();
        if (tabBarOpen)
            EndTabBar();
        g_scrollX.store(GetScrollX(), std::memory_order_relaxed);
        g_scrollY.store(GetScrollY(), std::memory_order_relaxed);
        {
            const ImVec2 cm = GetContentRegionMax();
            const ImVec2 cs = GetCursorStartPos();
            g_contentMaxX.store(cm.x, std::memory_order_relaxed);
            g_contentMaxY.store(cm.y, std::memory_order_relaxed);
            g_cursorStartX.store(cs.x, std::memory_order_relaxed);
            g_cursorStartY.store(cs.y, std::memory_order_relaxed);
            g_scrollMaxX.store(GetScrollMaxX(), std::memory_order_relaxed);
            g_scrollMaxY.store(GetScrollMaxY(), std::memory_order_relaxed);
        }
        End();
    }

    g_frameH.store(GetFrameHeight(), std::memory_order_relaxed);
    g_frameHS.store(GetFrameHeightWithSpacing(), std::memory_order_relaxed);
    g_textLineSpacing.store(GetTextLineHeightWithSpacing(), std::memory_order_relaxed);
    g_anyItem[0].store(IsAnyItemHovered() ? 1 : 0, std::memory_order_relaxed);
    g_anyItem[1].store(IsAnyItemActive() ? 1 : 0, std::memory_order_relaxed);
    g_anyItem[2].store(IsAnyItemFocused() ? 1 : 0, std::memory_order_relaxed);
    g_mouseCursor.store((int)GetMouseCursor(), std::memory_order_relaxed);
}

namespace
{
constexpr ImU32 kBgBlack = IM_COL32(8, 12, 21, 255);
constexpr ImU32 kBgSurface = IM_COL32(13, 20, 33, 255);
constexpr ImU32 kBgActive = IM_COL32(31, 46, 66, 255);
constexpr ImU32 kBgHover = IM_COL32(20, 31, 47, 255);
constexpr ImU32 kBgPrimary = IM_COL32(44, 66, 95, 255);
constexpr ImU32 kBgPrimaryHover = IM_COL32(56, 82, 117, 255);
constexpr ImU32 kBorder = IM_COL32(28, 41, 58, 255);
constexpr ImU32 kBorderStrong = IM_COL32(47, 65, 89, 255);
constexpr ImU32 kTextPrimary = IM_COL32(241, 245, 249, 255);
constexpr ImU32 kTextSecondary = IM_COL32(168, 183, 204, 255);
constexpr ImU32 kTextMuted = IM_COL32(108, 124, 148, 255);
constexpr ImU32 kBlue = IM_COL32(126, 170, 224, 255);
constexpr ImU32 kGreen = IM_COL32(110, 205, 150, 255);
constexpr ImU32 kRed = IM_COL32(239, 110, 120, 255);

constexpr ImU32 kShellTop = IM_COL32(9, 13, 24, 255);
constexpr ImU32 kShellBottom = IM_COL32(12, 18, 31, 255);
constexpr ImU32 kPaneBg = IM_COL32(10, 16, 27, 255);
constexpr ImU32 kDockBg = IM_COL32(15, 23, 37, 255);
constexpr ImU32 kButtonBg = IM_COL32(18, 27, 42, 255);
constexpr ImU32 kCardBg = IM_COL32(14, 21, 35, 255);
constexpr ImU32 kEditorBg = IM_COL32(9, 15, 25, 255);
constexpr ImU32 kInputBg = IM_COL32(13, 20, 33, 255);
constexpr ImU32 kToggleOff = IM_COL32(30, 42, 60, 255);
constexpr ImU32 kToggleKnobOff = IM_COL32(140, 156, 180, 255);
constexpr ImU32 kToggleKnobOn = IM_COL32(250, 252, 255, 255);

inline ImU32 mix_color(ImU32 a, ImU32 b, float t)
{
    t = ImClamp(t, 0.0f, 1.0f);
    const int ar = (a >> IM_COL32_R_SHIFT) & 0xFF, ag = (a >> IM_COL32_G_SHIFT) & 0xFF,
              ab = (a >> IM_COL32_B_SHIFT) & 0xFF, aa = (a >> IM_COL32_A_SHIFT) & 0xFF;
    const int br = (b >> IM_COL32_R_SHIFT) & 0xFF, bg = (b >> IM_COL32_G_SHIFT) & 0xFF,
              bb = (b >> IM_COL32_B_SHIFT) & 0xFF, ba = (b >> IM_COL32_A_SHIFT) & 0xFF;
    return IM_COL32(static_cast<int>(ar + (br - ar) * t + 0.5f), static_cast<int>(ag + (bg - ag) * t + 0.5f),
                    static_cast<int>(ab + (bb - ab) * t + 0.5f), static_cast<int>(aa + (ba - aa) * t + 0.5f));
}

inline ImU32 with_alpha(ImU32 c, float a)
{
    const int alpha = static_cast<int>(((c >> IM_COL32_A_SHIFT) & 0xFF) * ImClamp(a, 0.0f, 1.0f) + 0.5f);
    return (c & ~IM_COL32_A_MASK) | (static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT);
}

float anim_dt()
{
    return ImClamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
}

float anim_k(float speed)
{
    return 1.0f - std::exp(-speed * anim_dt());
}

float ease_out_cubic(float t)
{
    t = ImClamp(t, 0.0f, 1.0f);
    const float u = 1.0f - t;
    return 1.0f - u * u * u;
}

float ease_in_out_cubic(float t)
{
    t = ImClamp(t, 0.0f, 1.0f);
    return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f;
}

float approach(float current, float target, float speed)
{
    current += (target - current) * anim_k(speed);
    if (ImFabs(target - current) < 0.0005f)
        current = target;
    return current;
}

struct spring_t
{
    float x = 0.0f;
    float v = 0.0f;
    bool init = false;
};

float spring_step(spring_t& s, float target, float stiffness = 320.0f, float damping = 26.0f)
{
    if (!s.init)
    {
        s.x = target;
        s.v = 0.0f;
        s.init = true;
        return s.x;
    }
    const float dt = anim_dt();
    const int steps = ImMax(1, static_cast<int>(std::ceil(dt / (1.0f / 240.0f))));
    const float h = dt / static_cast<float>(steps);
    for (int i = 0; i < steps; ++i)
    {
        const float a = stiffness * (target - s.x) - damping * s.v;
        s.v += a * h;
        s.x += s.v * h;
    }
    if (ImFabs(target - s.x) < 0.01f && ImFabs(s.v) < 0.01f)
    {
        s.x = target;
        s.v = 0.0f;
    }
    return s.x;
}

float smooth_value(const char* id, float target, float speed)
{
    static std::unordered_map<std::string, float> values;
    auto it = values.find(id);
    if (it == values.end())
        it = values.emplace(id, target).first;
    it->second = approach(it->second, target, speed);
    return it->second;
}

float smooth_value_key(ImGuiID id, float target, float speed)
{
    static std::unordered_map<ImGuiID, float> values;
    auto it = values.find(id);
    if (it == values.end())
        it = values.emplace(id, target).first;
    it->second = approach(it->second, target, speed);
    return it->second;
}

float spring_value_key(ImGuiID id, float target, float stiffness = 320.0f, float damping = 26.0f)
{
    static std::unordered_map<ImGuiID, spring_t> springs;
    return spring_step(springs[id], target, stiffness, damping);
}

struct widget_anim_t
{
    float hover = 0.0f;
    float press = 0.0f;
};

widget_anim_t widget_anim(const char* id, bool hovered, bool held)
{
    const ImGuiID key = ImGui::GetID(id);
    widget_anim_t a;
    a.hover = smooth_value_key(key, hovered ? 1.0f : 0.0f, 18.0f);
    a.press = smooth_value_key(key ^ 0x9E3779B9u, held ? 1.0f : 0.0f, held ? 40.0f : 14.0f);
    return a;
}

void inset_rect(ImVec2& a, ImVec2& b, float amount)
{
    const float sx = (b.x - a.x) * amount * 0.5f;
    const float sy = (b.y - a.y) * amount * 0.5f;
    const float s = ImMin(sx, sy);
    a.x += s;
    a.y += s;
    b.x -= s;
    b.y -= s;
}

void gradient_round_rect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 top, ImU32 bottom, float rounding,
                         ImDrawFlags flags = 0)
{
    const float r = ImMin(rounding, ImMin((b.x - a.x), (b.y - a.y)) * 0.5f);
    const int vtx_start = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32_WHITE, r, flags);
    const int vtx_end = dl->VtxBuffer.Size;
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, vtx_start, vtx_end, a, ImVec2(a.x, b.y), top, bottom);
    const float ta = ((top >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
    const float ba = ((bottom >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
    if (ta < 0.999f || ba < 0.999f)
    {
        const float h = ImMax(1.0f, b.y - a.y);
        for (int i = vtx_start; i < vtx_end; ++i)
        {
            ImDrawVert& v = dl->VtxBuffer[i];
            const float t = ImClamp((v.pos.y - a.y) / h, 0.0f, 1.0f);
            const float k = ta + (ba - ta) * t;
            const ImU32 al = static_cast<ImU32>(((v.col >> IM_COL32_A_SHIFT) & 0xFF) * k + 0.5f);
            v.col = (v.col & ~IM_COL32_A_MASK) | (al << IM_COL32_A_SHIFT);
        }
    }
}

void soft_shadow(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, float spread, ImU32 color, int layers = 12,
                 ImVec2 offset = ImVec2(0.0f, 0.0f), bool unclipped = false)
{
    const float base_a = static_cast<float>((color >> IM_COL32_A_SHIFT) & 0xFF);
    if (base_a <= 0.5f || spread <= 0.0f)
        return;
    if (unclipped)
        dl->PushClipRectFullScreen();
    for (int i = layers; i >= 1; --i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(layers);
        const float grow = spread * t;
        const float falloff = (1.0f - t) * (1.0f - t);
        const int alpha = static_cast<int>(base_a * falloff / static_cast<float>(layers) * 2.6f + 0.5f);
        if (alpha <= 0)
            continue;
        dl->AddRectFilled(ImVec2(a.x - grow + offset.x, a.y - grow + offset.y),
                          ImVec2(b.x + grow + offset.x, b.y + grow + offset.y),
                          (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(ImMin(alpha, 255)) << IM_COL32_A_SHIFT),
                          rounding + grow);
    }
    if (unclipped)
        dl->PopClipRect();
}

struct window_fx_t
{
    ImGuiWindow* window = nullptr;
    float alpha = 1.0f;
    float scale = 1.0f;
    ImVec2 pivot = ImVec2(0.0f, 0.0f);
    ImVec2 offset = ImVec2(0.0f, 0.0f);
};

std::vector<window_fx_t>& window_fx_list()
{
    static std::vector<window_fx_t> list;
    return list;
}

void push_window_fx(float alpha, float scale, ImVec2 pivot, ImVec2 offset)
{
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (!w)
        return;
    if (alpha >= 0.999f && ImFabs(scale - 1.0f) < 0.0005f && ImFabs(offset.x) < 0.01f && ImFabs(offset.y) < 0.01f)
        return;
    window_fx_list().push_back({w, alpha, scale, pivot, offset});
}

struct pending_file_open_t
{
    std::string name;
    std::string content;
};

std::mutex& file_open_mutex()
{
    static std::mutex m;
    return m;
}

std::deque<pending_file_open_t>& file_open_queue()
{
    static std::deque<pending_file_open_t> q;
    return q;
}

void launch_open_file_dialog()
{
    std::thread(
        []()
        {
            wchar_t path[MAX_PATH] = {};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFilter = L"Lua Scripts (*.lua;*.luau;*.txt)\0*.lua;*.luau;*.txt\0All Files (*.*)\0*.*\0";
            ofn.lpstrFile = path;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (!GetOpenFileNameW(&ofn))
                return;

            std::ifstream in(path, std::ios::binary);
            if (!in)
                return;
            std::ostringstream ss;
            ss << in.rdbuf();
            std::filesystem::path p(path);
            std::lock_guard<std::mutex> lk(file_open_mutex());
            file_open_queue().push_back({p.filename().string(), ss.str()});
        })
        .detach();
}

void launch_save_file_dialog(std::string default_name, std::string content)
{
    std::thread(
        [name = std::move(default_name), data = std::move(content)]()
        {
            wchar_t path[MAX_PATH] = {};
            std::wstring wname(name.begin(), name.end());
            wcsncpy_s(path, wname.c_str(), _TRUNCATE);

            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFilter = L"Lua Scripts (*.lua)\0*.lua\0All Files (*.*)\0*.*\0";
            ofn.lpstrDefExt = L"lua";
            ofn.lpstrFile = path;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
            if (!GetSaveFileNameW(&ofn))
                return;

            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            if (out)
                out.write(data.data(), static_cast<std::streamsize>(data.size()));
        })
        .detach();
}

bool contains_icase(const std::string& haystack, const char* needle)
{
    if (!needle || needle[0] == '\0')
        return true;
    const size_t nlen = std::strlen(needle);
    if (nlen > haystack.size())
        return false;
    for (size_t i = 0; i + nlen <= haystack.size(); ++i)
    {
        bool match = true;
        for (size_t j = 0; j < nlen; ++j)
        {
            if (std::tolower(static_cast<unsigned char>(haystack[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j])))
            {
                match = false;
                break;
            }
        }
        if (match)
            return true;
    }
    return false;
}

template <typename... Args> void show_tip(const char* fmt, Args... args)
{
    const float s = module::core::graphics::c_graphics::dpi_scale;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(9.0f * s, 6.0f * s));
    ImGui::SetTooltip(fmt, args...);
    ImGui::PopStyleVar();
}

void draw_icon(ImDrawList* dl, int icon, ImVec2 center, float size, ImU32 tint)
{
    using namespace module::core::graphics::ui;
    if (!c_ui::icon_atlas || icon < 0 || icon >= ICON_COUNT)
        return;
    const float u0 = static_cast<float>(icon) / ICON_COUNT;
    const float u1 = static_cast<float>(icon + 1) / ICON_COUNT;
    const ImVec2 a(ImFloor(center.x - size * 0.5f + 0.5f), ImFloor(center.y - size * 0.5f + 0.5f));
    dl->AddImage(reinterpret_cast<ImTextureID>(c_ui::icon_atlas), a, ImVec2(a.x + size, a.y + size), ImVec2(u0, 0.0f),
                 ImVec2(u1, 1.0f), tint);
}

enum class script_folder
{
    workspace,
    scripts,
    autoexec
};

struct explorer_entry_t
{
    std::string name;
    std::filesystem::path disk_path;
    script_folder folder = script_folder::workspace;
};

std::vector<explorer_entry_t> collect_explorer_scripts()
{
    std::vector<explorer_entry_t> out;
    auto scan_folder = [&](const std::filesystem::path& folder, script_folder kind)
    {
        if (folder.empty())
            return;
        std::error_code ec;
        if (!std::filesystem::exists(folder, ec) || ec)
            return;
        std::vector<explorer_entry_t> local;
        for (const auto& entry : std::filesystem::directory_iterator(folder, ec))
        {
            if (ec)
                break;
            std::error_code entry_ec;
            if (!entry.is_regular_file(entry_ec) || entry_ec)
                continue;
            std::string ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext != ".lua" && ext != ".luau" && !(kind != script_folder::workspace && ext == ".txt"))
                continue;
            local.push_back({entry.path().filename().string(), entry.path(), kind});
        }
        std::sort(local.begin(), local.end(),
                  [](const explorer_entry_t& a, const explorer_entry_t& b) { return a.name < b.name; });
        out.insert(out.end(), local.begin(), local.end());
    };
    scan_folder(Shared::workspace_folder, script_folder::workspace);
    scan_folder(Shared::scripts_folder, script_folder::scripts);
    scan_folder(Shared::autoexecute_folder, script_folder::autoexec);
    return out;
}

struct browser_script_t
{
    std::string title;
    std::string game;
    std::string author;
    std::string slug;
    std::string source;
    std::string image_url;
    int views = 0;
    int likes = 0;
    bool verified = false;
    bool key = false;
    bool keyless = false;
    bool patched = false;
};

struct browser_state_t
{
    std::mutex mutex;
    std::vector<browser_script_t> items;
    bool loading = false;
    std::string error;
    unsigned long long generation = 0;
    std::string query;
    int next_page = 1;
    int total_pages = 1;
    std::unordered_map<std::string, bool> seen;
};

browser_state_t& browser_state()
{
    static browser_state_t state;
    return state;
}

std::string browser_url_encode(const std::string& value)
{
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (const unsigned char c : value)
    {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~')
            out.push_back(static_cast<char>(c));
        else
        {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

bool browser_http_get(const std::string& url, std::string& body, std::string& error)
{
    const cpr::Response response = cpr::Get(
        cpr::Url{url},
        cpr::Header{{"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
                                   "Chrome/131.0.0.0 Safari/537.36"},
                    {"Accept", "application/json,text/html;q=0.9,*/*;q=0.8"},
                    {"Accept-Language", "en-US,en;q=0.9"}},
        cpr::Timeout{20000});
    if (response.status_code != 200)
    {
        error = "HTTP " + std::to_string(response.status_code);
        return false;
    }
    body = response.text;
    return true;
}

struct browser_thumb_t
{
    void* srv = nullptr;
    int width = 0;
    int height = 0;
    int state = 0;
};

std::mutex& browser_thumb_mutex()
{
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, browser_thumb_t>& browser_thumbs()
{
    static std::unordered_map<std::string, browser_thumb_t> cache;
    return cache;
}

bool browser_thumb_ready(const std::string& url, void*& srv)
{
    if (url.empty())
        return false;
    std::lock_guard<std::mutex> lock(browser_thumb_mutex());
    const auto it = browser_thumbs().find(url);
    if (it == browser_thumbs().end() || it->second.state != 2 || !it->second.srv)
        return false;
    srv = it->second.srv;
    return true;
}

void browser_fetch_thumbnails(std::vector<std::string> urls)
{
    for (const std::string& url : urls)
    {
        {
            std::lock_guard<std::mutex> lock(browser_thumb_mutex());
            if (browser_thumbs().size() >= 120)
                break;
            const auto inserted = browser_thumbs().emplace(url, browser_thumb_t{});
            if (!inserted.second)
                continue;
            inserted.first->second.state = 1;
        }

        std::string body;
        std::string error;
        void* srv = nullptr;
        int width = 0;
        int height = 0;
        if (browser_http_get(url, body, error) && !body.empty() && Drawing::g_UploadImageFn)
            srv = Drawing::g_UploadImageFn(body.data(), body.size(), &width, &height);

        std::lock_guard<std::mutex> lock(browser_thumb_mutex());
        const auto it = browser_thumbs().find(url);
        if (it == browser_thumbs().end())
        {
            if (srv && Drawing::g_ReleaseImageFn)
                Drawing::g_ReleaseImageFn(srv);
            continue;
        }
        it->second.srv = srv;
        it->second.width = width;
        it->second.height = height;
        it->second.state = srv ? 2 : 3;
    }
}

std::string browser_json_string(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string())
        return {};
    return it->get<std::string>();
}

int browser_json_int(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number())
        return 0;
    return it->get<int>();
}

bool browser_json_bool(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    if (it == object.end() || !it->is_boolean())
        return false;
    return it->get<bool>();
}

std::string browser_count_label(int value)
{
    char buffer[32];
    if (value >= 1000000)
        snprintf(buffer, sizeof(buffer), "%.1fM", static_cast<double>(value) / 1000000.0);
    else if (value >= 1000)
        snprintf(buffer, sizeof(buffer), "%.1fK", static_cast<double>(value) / 1000.0);
    else
        snprintf(buffer, sizeof(buffer), "%d", value);
    return buffer;
}

std::string browser_tab_name(const std::string& title)
{
    std::string name;
    name.reserve(title.size());
    for (const char c : title)
    {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' ||
            c == '\n' || c == '\r' || c == '\t')
            name.push_back('_');
        else
            name.push_back(c);
        if (name.size() >= 48)
            break;
    }
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    if (name.empty())
        name = "script";
    return name + ".lua";
}

std::vector<browser_script_t> browser_parse_scriptblox(const std::string& body, std::string& error, int& total_pages)
{
    total_pages = 1;
    const nlohmann::json root = nlohmann::json::parse(body, nullptr, false);
    if (root.is_discarded())
    {
        error = "Invalid ScriptBlox response";
        return {};
    }

    const auto result = root.find("result");
    if (result == root.end() || !result->is_object())
    {
        error = "ScriptBlox returned no results";
        return {};
    }
    const auto scripts = result->find("scripts");
    if (scripts == result->end() || !scripts->is_array())
    {
        error = "ScriptBlox returned no results";
        return {};
    }

    const auto total = result->find("totalPages");
    if (total != result->end() && total->is_number())
        total_pages = (std::max)(1, total->get<int>());

    std::vector<browser_script_t> out;
    out.reserve(scripts->size());
    for (const auto& item : *scripts)
    {
        if (!item.is_object())
            continue;
        browser_script_t script;
        script.title = browser_json_string(item, "title");
        if (script.title.empty())
            script.title = "Untitled";
        script.slug = browser_json_string(item, "slug");
        const auto game = item.find("game");
        if (game != item.end() && game->is_object())
            script.game = browser_json_string(*game, "name");
        script.views = browser_json_int(item, "views");
        script.likes = browser_json_int(item, "likeCount");
        script.verified = browser_json_bool(item, "verified");
        script.key = browser_json_bool(item, "key");
        script.patched = browser_json_bool(item, "isPatched");
        script.keyless = browser_json_bool(item, "keyless") || !script.key;
        script.source = browser_json_string(item, "script");

        std::string image = browser_json_string(item, "image");
        if (image.empty() && game != item.end() && game->is_object())
            image = browser_json_string(*game, "imageUrl");
        if (!image.empty())
        {
            if (image.rfind("http", 0) == 0)
                script.image_url = image;
            else if (image[0] == '/')
                script.image_url = "https://scriptblox.com" + image;
            else
                script.image_url = "https://scriptblox.com/" + image;
        }

        const auto credits = item.find("credits");
        if (credits != item.end() && credits->is_array() && !credits->empty() && (*credits)[0].is_string())
            script.author = (*credits)[0].get<std::string>();
        if (script.source.empty() && !script.slug.empty())
            script.source = "loadstring(game:HttpGet(\"https://scriptblox.com/raw/" + script.slug + "\"))()";
        out.push_back(std::move(script));
    }
    return out;
}

std::vector<browser_script_t> browser_fetch(const std::string& query, int page, std::string& error, int& total_pages)
{
    total_pages = 1;
    std::string body;
    std::string url;
    if (query.empty())
        url = "https://scriptblox.com/api/script/fetch?page=" + std::to_string(page);
    else
        url = "https://scriptblox.com/api/script/search?q=" + browser_url_encode(query) +
              "&page=" + std::to_string(page) + "&mode=free";
    if (!browser_http_get(url, body, error))
        return {};
    return browser_parse_scriptblox(body, error, total_pages);
}

void browser_start_search(std::string query)
{
    browser_state_t& state = browser_state();
    unsigned long long generation = 0;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        generation = ++state.generation;
        state.loading = true;
        state.error.clear();
        state.items.clear();
        state.seen.clear();
        state.query = query;
        state.next_page = 1;
        state.total_pages = 1;
    }

    std::thread(
        [query = std::move(query), generation]()
        {
            std::string error;
            int total_pages = 1;
            std::vector<browser_script_t> items = browser_fetch(query, 1, error, total_pages);

            std::vector<std::string> images;
            images.reserve(items.size());
            for (const auto& item : items)
                if (!item.image_url.empty())
                    images.push_back(item.image_url);

            browser_state_t& state = browser_state();
            {
                std::lock_guard<std::mutex> lock(state.mutex);
                if (generation != state.generation)
                    return;
                state.items = std::move(items);
                for (const auto& item : state.items)
                    if (!item.slug.empty())
                        state.seen[item.slug] = true;
                state.error = std::move(error);
                state.loading = false;
                state.next_page = 2;
                state.total_pages = total_pages;
            }

            if (!images.empty())
                std::thread([images = std::move(images)]() { browser_fetch_thumbnails(std::move(images)); }).detach();
        })
        .detach();
}

void browser_start_load_more()
{
    browser_state_t& state = browser_state();
    std::string query;
    unsigned long long generation = 0;
    int page = 1;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.loading || state.next_page > state.total_pages)
            return;
        state.loading = true;
        query = state.query;
        generation = state.generation;
        page = state.next_page;
    }

    std::thread(
        [query = std::move(query), generation, page]()
        {
            std::string error;
            int total_pages = 1;
            std::vector<browser_script_t> fetched = browser_fetch(query, page, error, total_pages);

            std::vector<std::string> images;
            browser_state_t& state = browser_state();
            {
                std::lock_guard<std::mutex> lock(state.mutex);
                if (generation != state.generation)
                    return;
                for (auto& item : fetched)
                {
                    if (!item.slug.empty() && state.seen.find(item.slug) != state.seen.end())
                        continue;
                    if (!item.slug.empty())
                        state.seen[item.slug] = true;
                    if (!item.image_url.empty())
                        images.push_back(item.image_url);
                    state.items.push_back(std::move(item));
                }
                state.next_page = page + 1;
                state.total_pages = total_pages;
                if (state.items.empty() && !error.empty())
                    state.error = std::move(error);
                state.loading = false;
            }

            if (!images.empty())
                std::thread([images = std::move(images)]() { browser_fetch_thumbnails(std::move(images)); }).detach();
        })
        .detach();
}

float browser_badge(ImDrawList* dl, ImVec2 pos, const char* text, ImU32 fg, ImU32 bg, float scale)
{
    const ImVec2 size = ImGui::CalcTextSize(text);
    const float h = 18.0f * scale;
    const float w = size.x + 14.0f * scale;
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), bg, h * 0.5f);
    dl->AddText(ImVec2(pos.x + 7.0f * scale, pos.y + (h - size.y) * 0.5f), fg, text);
    return w + 5.0f * scale;
}

void rotate_verts(ImDrawList* dl, int vtx_start, float angle, ImVec2 c)
{
    if (ImFabs(angle) < 0.0001f)
        return;
    const float s = std::sin(angle);
    const float co = std::cos(angle);
    for (int i = vtx_start; i < dl->VtxBuffer.Size; ++i)
    {
        ImVec2& p = dl->VtxBuffer[i].pos;
        const float dx = p.x - c.x;
        const float dy = p.y - c.y;
        p = ImVec2(c.x + dx * co - dy * s, c.y + dx * s + dy * co);
    }
}

void draw_primary_surface(ImDrawList* dl, ImVec2 a, ImVec2 b, float round, float hover, float press, float alpha)
{
    if (alpha <= 0.001f)
        return;
    const ImU32 fill = mix_color(mix_color(kBgPrimary, kBgPrimaryHover, hover), kBgActive, press);
    dl->AddRectFilled(a, b, with_alpha(fill, alpha), round);
    dl->AddRect(a, b, with_alpha(mix_color(IM_COL32(66, 92, 126, 255), IM_COL32(88, 120, 162, 255), hover), alpha),
                round, 0, 1.0f);
}

void draw_secondary_surface(ImDrawList* dl, ImVec2 a, ImVec2 b, float round, float hover, float press, float alpha,
                            bool enabled = true)
{
    if (alpha <= 0.001f)
        return;
    const ImU32 fill = enabled ? mix_color(mix_color(kButtonBg, kBgActive, hover), kBgHover, press) : kPaneBg;
    dl->AddRectFilled(a, b, with_alpha(fill, alpha), round);
    dl->AddRect(a, b, with_alpha(enabled ? mix_color(kBorder, kBorderStrong, hover) : kBorder, alpha), round, 0, 1.0f);
}

bool browser_button(const char* id, const char* label, float w, float h, bool primary, bool enabled = true)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered() && enabled;
    const bool held = ImGui::IsItemActive() && enabled;
    const widget_anim_t an = widget_anim(id, hovered, held);
    const float sel = smooth_value_key(ImGui::GetID(id) ^ 0x51ED27u, primary && enabled ? 1.0f : 0.0f, 16.0f);
    const float round = 6.0f * module::core::graphics::c_graphics::dpi_scale;

    ImVec2 a = p;
    ImVec2 b(p.x + w, p.y + h);
    inset_rect(a, b, 0.05f * an.press);

    draw_secondary_surface(dl, a, b, round, an.hover, an.press, 1.0f - sel, enabled);
    draw_primary_surface(dl, a, b, round, an.hover, an.press, sel);

    const ImVec2 text = ImGui::CalcTextSize(label);
    const ImU32 fg = !enabled ? kTextMuted
                              : mix_color(mix_color(kTextSecondary, kTextPrimary, an.hover), kTextPrimary, sel);
    dl->AddText(ImVec2(p.x + (w - text.x) * 0.5f, p.y + (h - text.y) * 0.5f), fg, label);
    return clicked && enabled;
}

bool draw_toggle(const char* id, bool* value, float scale)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = 38.0f * scale;
    const float h = 22.0f * scale;
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    if (clicked)
        *value = !*value;

    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const widget_anim_t an = widget_anim(id, hovered, held);
    const float spring = spring_value_key(ImGui::GetID(id) ^ 0x7F4A7C15u, *value ? 1.0f : 0.0f, 300.0f, 24.0f);
    const float t = ImClamp(spring, 0.0f, 1.0f);
    const float pos_t = ImClamp(spring, -0.06f, 1.06f);

    const ImVec2 a(p.x, p.y + 1.0f * scale);
    const ImVec2 b(p.x + w, p.y + h - 1.0f * scale);
    const float radius = (b.y - a.y) * 0.5f;

    if (an.hover > 0.01f)
        dl->AddRect(ImVec2(a.x - 2.5f * scale, a.y - 2.5f * scale), ImVec2(b.x + 2.5f * scale, b.y + 2.5f * scale),
                    IM_COL32(255, 255, 255, static_cast<int>(26.0f * an.hover)), radius + 2.5f * scale, 0, 1.2f);

    const ImU32 off_top = mix_color(kToggleOff, IM_COL32(42, 58, 82, 255), an.hover);
    const ImU32 off_bot = mix_color(kToggleOff, IM_COL32(42, 58, 82, 255), an.hover);
    const ImU32 on_top = IM_COL32(84, 130, 190, 255);
    const ImU32 on_bot = IM_COL32(84, 130, 190, 255);
    gradient_round_rect(dl, a, b, mix_color(off_top, on_top, t), mix_color(off_bot, on_bot, t), radius);
    dl->AddRect(a, b, IM_COL32(255, 255, 255, static_cast<int>(18.0f + 22.0f * an.hover)), radius, 0, 1.0f);

    const float knob_r = radius - 3.0f * scale;
    const float stretch = 5.0f * scale * an.press;
    const float travel = (w - 6.0f * scale) - knob_r * 2.0f - stretch;
    const float kx0 = p.x + 3.0f * scale + travel * pos_t;
    const float ky = p.y + h * 0.5f;
    const ImVec2 k_min(kx0, ky - knob_r);
    const ImVec2 k_max(kx0 + knob_r * 2.0f + stretch, ky + knob_r);
    soft_shadow(dl, k_min, k_max, knob_r, 3.5f * scale, IM_COL32(0, 0, 0, 150), 6, ImVec2(0.0f, 1.0f * scale));
    dl->AddRectFilled(k_min, k_max, mix_color(kToggleKnobOff, kToggleKnobOn, t), knob_r);
    return clicked;
}

float chip_btn_width(const char* label, float scale)
{
    return ImGui::CalcTextSize(label).x + 24.0f * scale;
}

bool chip_btn(const char* id, const char* label, float scale, bool primary = false, bool danger = false,
              bool enabled = true)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 ts = ImGui::CalcTextSize(label);
    const float w = ts.x + 24.0f * scale;
    const float h = 28.0f * scale;
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered() && enabled;
    const bool held = ImGui::IsItemActive() && enabled;
    const widget_anim_t an = widget_anim(id, hovered, held);
    const float round = 6.0f * scale;

    ImVec2 a = p;
    ImVec2 b(p.x + w, p.y + h);
    inset_rect(a, b, 0.05f * an.press);

    if (primary && enabled)
    {
        draw_primary_surface(dl, a, b, round, an.hover, an.press, 1.0f);
    }
    else if (danger && enabled)
    {
        soft_shadow(dl, a, b, round, 8.0f * scale, IM_COL32(236, 96, 88, static_cast<int>(40.0f * an.hover)), 8);
        gradient_round_rect(dl, a, b, mix_color(IM_COL32(52, 28, 28, 255), IM_COL32(82, 36, 36, 255), an.hover),
                            mix_color(IM_COL32(40, 22, 22, 255), IM_COL32(62, 28, 28, 255), an.hover), round);
        dl->AddRect(a, b, with_alpha(IM_COL32(214, 110, 102, 255), 0.35f + 0.35f * an.hover), round, 0, 1.0f);
    }
    else
    {
        draw_secondary_surface(dl, a, b, round, an.hover, an.press, 1.0f, enabled);
    }

    const ImU32 fg = !enabled  ? kTextMuted
                     : primary ? kTextPrimary
                     : danger  ? mix_color(IM_COL32(224, 122, 114, 255), IM_COL32(250, 146, 138, 255), an.hover)
                               : mix_color(kTextSecondary, kTextPrimary, an.hover);
    dl->AddText(ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), fg, label);
    return clicked && enabled;
}

bool tile_icon_btn(const char* id, int icon, float size, float scale, const char* tip)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();
    const widget_anim_t an = widget_anim(id, hovered, ImGui::IsItemActive());
    ImVec2 a = p;
    ImVec2 b(p.x + size, p.y + size);
    inset_rect(a, b, 0.06f * an.press);
    draw_secondary_surface(dl, a, b, 6.0f * scale, an.hover, an.press, 1.0f);

    const ImVec2 c(p.x + size * 0.5f, p.y + size * 0.5f);
    const int vtx_start = dl->VtxBuffer.Size;
    draw_icon(dl, icon, c, 16.0f * scale, mix_color(kTextSecondary, kTextPrimary, an.hover));
    if (icon == module::core::graphics::ui::ICON_REFRESH)
        rotate_verts(dl, vtx_start, ease_in_out_cubic(an.hover) * 1.5707963f, c);
    if (hovered && tip && tip[0])
        show_tip("%s", tip);
    return clicked;
}

constexpr float kLabelSize = 17.0f;

ImFont* medium_font()
{
    ImFont* f = module::core::graphics::ui::c_ui::font_medium;
    return f ? f : ImGui::GetFont();
}

ImFont* brand_font()
{
    ImFont* f = module::core::graphics::ui::c_ui::font_brand;
    return f ? f : ImGui::GetFont();
}

ImVec2 label_size(const char* text, float size)
{
    return medium_font()->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
}

void draw_label(ImDrawList* dl, ImVec2 p, float size, ImU32 col, const char* text)
{
    dl->AddText(medium_font(), size, ImVec2(ImFloor(p.x + 0.5f), ImFloor(p.y + 0.5f)), col, text);
}

float spaced_caption(ImDrawList* dl, ImVec2 p, float size, float spacing, ImU32 col, const char* text)
{
    float x = p.x;
    for (const char* c = text; *c; ++c)
    {
        const char glyph[2] = {*c, '\0'};
        if (dl)
            dl->AddText(medium_font(), size, ImVec2(x, p.y), col, glyph);
        x += label_size(glyph, size).x + spacing;
    }
    return x - p.x - spacing;
}

void draw_panel(ImDrawList* dl, ImVec2 a, ImVec2 b, float scale, ImU32 fill = kPaneBg)
{
    dl->AddRectFilled(a, b, fill, 6.0f * scale);
    dl->AddRect(a, b, kBorder, 6.0f * scale, 0, 1.0f);
}

bool group_icon_btn(const char* id, int icon, ImVec2 size, float icon_size, float scale, const char* tip,
                    bool active = false, bool danger = false)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, size);
    const bool hovered = ImGui::IsItemHovered();
    const widget_anim_t an = widget_anim(id, hovered, ImGui::IsItemActive());
    ImVec2 a(p.x + 3.0f * scale, p.y + 3.0f * scale);
    ImVec2 b(p.x + size.x - 3.0f * scale, p.y + size.y - 3.0f * scale);
    inset_rect(a, b, 0.08f * an.press);
    if (an.hover > 0.005f)
        dl->AddRectFilled(a, b, with_alpha(danger ? IM_COL32(190, 60, 70, 255) : kBgActive, an.hover), 5.0f * scale);
    const ImU32 idle = active ? kTextPrimary : kTextSecondary;
    draw_icon(dl, icon, ImVec2(p.x + size.x * 0.5f, p.y + size.y * 0.5f), icon_size * scale,
              mix_color(idle, kTextPrimary, an.hover));
    if (hovered && tip && tip[0])
        show_tip("%s", tip);
    return clicked;
}

float action_btn_width(const char* label, float scale)
{
    return ImFloor(11.0f * scale + 16.0f * scale + 6.0f * scale + label_size(label, kLabelSize * scale).x +
                   11.0f * scale);
}

bool action_btn(const char* id, int icon, const char* label, float w, float h, float scale, const char* tip = nullptr,
                bool enabled = true)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    const widget_anim_t an = widget_anim(id, hovered && enabled, ImGui::IsItemActive() && enabled);
    ImVec2 a = p;
    ImVec2 b(p.x + w, p.y + h);
    inset_rect(a, b, 0.05f * an.press);
    dl->AddRectFilled(a, b, mix_color(kButtonBg, kBgActive, an.hover), 6.0f * scale);
    dl->AddRect(a, b, mix_color(kBorder, kBorderStrong, an.hover), 6.0f * scale, 0, 1.0f);

    const float sz = kLabelSize * scale;
    const float icon_sz = 16.0f * scale;
    const float gap = 6.0f * scale;
    const ImVec2 ts = label_size(label, sz);
    const float x = p.x + (w - icon_sz - gap - ts.x) * 0.5f;
    const ImU32 col = enabled ? kTextPrimary : kTextMuted;
    draw_icon(dl, icon, ImVec2(x + icon_sz * 0.5f, p.y + h * 0.5f), icon_sz, col);
    draw_label(dl, ImVec2(x + icon_sz + gap, p.y + (h - ts.y) * 0.5f), sz, col, label);
    if (hovered && tip && tip[0])
        show_tip("%s", tip);
    return clicked && enabled;
}

bool begin_menu_popup(const char* id, ImVec2 anchor, ImVec2 pivot, float scale)
{
    if (ImGui::IsPopupOpen(id))
        ImGui::SetNextWindowPos(anchor, ImGuiCond_Always, pivot);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5.0f * scale, 5.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 1.0f * scale));
    const bool open = ImGui::BeginPopup(id, ImGuiWindowFlags_NoMove);
    if (!open)
        ImGui::PopStyleVar(2);
    return open;
}

void end_menu_popup()
{
    ImGui::EndPopup();
    ImGui::PopStyleVar(2);
}

bool menu_row(const char* id, int icon, const char* label, float scale, bool checked = false, bool enabled = true,
              bool close_on_click = true)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = 214.0f * scale;
    const float h = 30.0f * scale;
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h)) && enabled;
    const float ht = smooth_value_key(ImGui::GetID(id), ImGui::IsItemHovered() && enabled ? 1.0f : 0.0f, 24.0f);
    if (ht > 0.01f)
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), with_alpha(kBgActive, ht), 5.0f * scale);
    const ImU32 col = enabled ? mix_color(kTextSecondary, kTextPrimary, checked ? 1.0f : ht) : kTextMuted;
    const float sz = 16.0f * scale;
    draw_icon(dl, icon, ImVec2(p.x + 17.0f * scale, p.y + h * 0.5f), 16.0f * scale, col);
    draw_label(dl, ImVec2(p.x + 33.0f * scale, p.y + (h - sz) * 0.5f), sz, col, label);
    if (checked)
        draw_icon(dl, module::core::graphics::ui::ICON_CHECK, ImVec2(p.x + w - 15.0f * scale, p.y + h * 0.5f),
                  14.0f * scale, kBlue);
    if (clicked && close_on_click)
        ImGui::CloseCurrentPopup();
    return clicked;
}

void menu_caption(const char* text, float scale)
{
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(1.0f, 22.0f * scale));
    spaced_caption(ImGui::GetWindowDrawList(), ImVec2(p.x + 9.0f * scale, p.y + 6.0f * scale), 11.0f * scale,
                   1.0f * scale, kTextMuted, text);
}

constexpr ImU32 kProblemError = IM_COL32(239, 92, 108, 255);
constexpr ImU32 kProblemWarning = IM_COL32(240, 180, 84, 255);
}

void module::core::graphics::ui::c_ui::draw()
{
    using namespace ImGui;

    window_fx_list().clear();

    const float fade_target = c_graphics::show_ui ? 1.0f : 0.0f;
    ui_alpha = approach(ui_alpha, fade_target, c_graphics::show_ui ? 14.0f : 20.0f);
    if (ImFabs(fade_target - ui_alpha) < 0.003f)
        ui_alpha = fade_target;
    static spring_t open_spring;
    if (!open_spring.init)
        open_spring.init = true;
    if (ui_alpha <= 0.001f && !c_graphics::show_ui)
    {
        open_spring.x = 0.0f;
        open_spring.v = 0.0f;
        return;
    }
    const float open_t = spring_step(open_spring, fade_target, 210.0f, 21.0f);

    {
        std::deque<pending_file_open_t> opened;
        {
            std::lock_guard<std::mutex> lk(file_open_mutex());
            opened.swap(file_open_queue());
        }
        for (auto& f : opened)
            add_tab(f.name, f.content);
    }

    static int active_view = 0;
    static size_t instances_batch_offset = 0;
    static char explorer_filter[64] = "";
    static char browser_query[128] = "";
    static bool browser_loaded = false;
    static bool browser_scroll_reset = false;
    static std::vector<explorer_entry_t> cached_scripts;
    static auto last_scan = std::chrono::steady_clock::time_point{};

    const auto now = std::chrono::steady_clock::now();
    if (cached_scripts.empty() || now - last_scan > std::chrono::seconds(1))
    {
        cached_scripts = collect_explorer_scripts();
        last_scan = now;
    }

    const float scale = c_graphics::dpi_scale;
    const float topbar_h = 49.0f * scale;
    const float margin = 6.0f * scale;
    const float gap = 4.0f * scale;
    const float row = 35.0f * scale;
    const float side_w = 288.0f * scale;
    const float panel_round = 6.0f * scale;
    const ImVec2 min_size(720.0f * scale, 430.0f * scale);

    ImGuiViewport* viewport = GetMainViewport();
    static bool placed_once = false;
    static bool maximized = false;
    static ImVec2 normal_size(0.0f, 0.0f);
    static ImVec2 drag_target(0.0f, 0.0f);
    static ImVec2 drag_current(0.0f, 0.0f);
    static ImVec2 size_current(0.0f, 0.0f);

    const ImVec2 work_pos = viewport->WorkPos;
    const ImVec2 work_size = viewport->WorkSize;
    normal_size = ImVec2(ImMax(min_size.x, ImMin(1120.0f * scale, work_size.x - 40.0f * scale)),
                         ImMax(min_size.y, ImMin(560.0f * scale, work_size.y - 40.0f * scale)));
    if (!placed_once)
    {
        placed_once = true;
        drag_target = ImVec2(work_pos.x + (work_size.x - normal_size.x) * 0.5f,
                             work_pos.y + (work_size.y - normal_size.y) * 0.5f);
        drag_current = drag_target;
        size_current = normal_size;
    }
    drag_target.x = ImClamp(drag_target.x, work_pos.x, work_pos.x + ImMax(0.0f, work_size.x - normal_size.x));
    drag_target.y = ImClamp(drag_target.y, work_pos.y, work_pos.y + ImMax(0.0f, work_size.y - normal_size.y));

    {
        const ImVec2 pos_goal = maximized ? work_pos : drag_target;
        const ImVec2 size_goal = maximized ? ImVec2(ImMax(min_size.x, work_size.x), ImMax(min_size.y, work_size.y))
                                           : normal_size;
        const float k = anim_k(24.0f);
        auto ease_to = [k](float& v, float goal)
        {
            v += (goal - v) * k;
            if (ImFabs(goal - v) < 0.05f)
                v = goal;
        };
        ease_to(drag_current.x, pos_goal.x);
        ease_to(drag_current.y, pos_goal.y);
        ease_to(size_current.x, size_goal.x);
        ease_to(size_current.y, size_goal.y);
    }
    SetNextWindowPos(ImVec2(ImFloor(drag_current.x), ImFloor(drag_current.y)), ImGuiCond_Always);
    SetNextWindowSize(ImVec2(ImFloor(size_current.x), ImFloor(size_current.y)), ImGuiCond_Always);

    PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(kBorder));
    PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

    if (Begin("##orion_root", nullptr,
              ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
                  ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoResize))
    {
        PopStyleVar();
        ImDrawList* dl = GetWindowDrawList();
        const ImVec2 origin = GetWindowPos();
        const ImVec2 size = GetWindowSize();
        const float shell_round = 8.0f * scale;
        const ImVec2 win_min = origin;
        const ImVec2 win_max = ImVec2(origin.x + size.x, origin.y + size.y);

        static bool side_open = true;
        const float side_t = smooth_value("##side_open", side_open ? 1.0f : 0.0f, 18.0f);

        const float body_x = origin.x + margin;
        const float body_y = origin.y + topbar_h + margin;
        const float body_h = size.y - topbar_h - margin * 2.0f;
        const float body_w = size.x - margin * 2.0f;
        const float main_w = active_view == 0 ? ImFloor(body_w - (side_w + gap) * side_t) : body_w;

        push_window_fx(1.0f, 0.96f + 0.04f * open_t, ImVec2(origin.x + size.x * 0.5f, origin.y + size.y * 0.5f),
                       ImVec2(0.0f, (1.0f - open_t) * 14.0f * scale));

        soft_shadow(dl, win_min, win_max, shell_round, 26.0f * scale, IM_COL32(0, 0, 0, 150), 16,
                    ImVec2(0.0f, 6.0f * scale), true);
        gradient_round_rect(dl, win_min, win_max, kShellTop, kShellBottom, shell_round);

        {
            const float mid_y = origin.y + topbar_h * 0.5f;
            const float box_y = origin.y + margin;
            const float box_h = topbar_h - margin * 2.0f;

            const float logo_sz = 24.0f * scale;
            const float logo_x = origin.x + 12.0f * scale;
            const float logo_y = mid_y - logo_sz * 0.5f;
            {
                auto pt = [&](float sx, float sy)
                { return ImVec2(logo_x + (sx / 64.0f) * logo_sz, logo_y + (sy / 64.0f) * logo_sz); };
                const ImVec2 bot_left_arm[] = {pt(6.49f, 26.67f), pt(24.32f, 31.61f), pt(22.66f, 37.62f),
                                               pt(4.82f, 32.68f)};
                const ImVec2 bot_right_arm[] = {pt(38.42f, 35.51f), pt(56.60f, 40.54f), pt(54.93f, 46.56f),
                                                pt(36.75f, 41.53f)};
                const ImVec2 bot_base[] = {pt(4.82f, 32.68f),  pt(54.93f, 46.56f), pt(51.18f, 60.13f),
                                           pt(46.26f, 62.92f), pt(3.86f, 51.18f),  pt(1.07f, 46.26f)};
                const ImVec2 top_left_arm[] = {pt(9.07f, 17.44f), pt(27.25f, 22.47f), pt(25.19f, 28.48f),
                                               pt(7.35f, 23.54f)};
                const ImVec2 top_right_arm[] = {pt(41.34f, 26.38f), pt(59.18f, 31.32f), pt(57.47f, 37.41f),
                                                pt(39.29f, 32.38f)};
                const ImVec2 top_base[] = {pt(12.80f, 3.86f),  pt(17.73f, 1.07f),  pt(60.13f, 12.80f),
                                           pt(62.92f, 17.73f), pt(59.18f, 31.32f), pt(9.07f, 17.44f)};
                dl->AddConvexPolyFilled(bot_left_arm, IM_ARRAYSIZE(bot_left_arm), kTextPrimary);
                dl->AddConvexPolyFilled(bot_right_arm, IM_ARRAYSIZE(bot_right_arm), kTextPrimary);
                dl->AddConvexPolyFilled(bot_base, IM_ARRAYSIZE(bot_base), kTextPrimary);
                dl->AddConvexPolyFilled(top_left_arm, IM_ARRAYSIZE(top_left_arm), kTextPrimary);
                dl->AddConvexPolyFilled(top_right_arm, IM_ARRAYSIZE(top_right_arm), kTextPrimary);
                dl->AddConvexPolyFilled(top_base, IM_ARRAYSIZE(top_base), kTextPrimary);
            }

            ImFont* brand = brand_font();
            const float brand_sz = 20.0f * scale;
            const ImVec2 brand_ts = brand->CalcTextSizeA(brand_sz, FLT_MAX, 0.0f, ModuleInfo::BrandTitle);
            const float brand_x = logo_x + logo_sz + 10.0f * scale;
            const float brand_y = ImFloor(mid_y - brand_ts.y * 0.5f);
            dl->AddText(brand, brand_sz, ImVec2(brand_x, brand_y), kTextPrimary, ModuleInfo::BrandTitle);

            const float ver_sz = 12.5f * scale;
            const float ver_x = brand_x + brand_ts.x + 7.0f * scale;
            const ImVec2 ver_ts = label_size(ModuleInfo::VersionLabel, ver_sz);
            draw_label(dl, ImVec2(ver_x, brand_y + brand_ts.y - ver_ts.y - 2.0f * scale), ver_sz, kTextSecondary,
                       ModuleInfo::VersionLabel);
            float left_end = ver_x + ver_ts.x + 12.0f * scale;

            const float ctrl_w = 35.0f * scale;
            const float win_box_x = win_max.x - margin - ctrl_w * 3.0f;
            const float util_box_x = win_box_x - margin - ctrl_w * 2.0f;

            static const char* nav_labels[5] = {"Home", "Editor", "Scripts", "Instances", "Settings"};
            static const int nav_icons[5] = {ICON_HOME, ICON_CODE, ICON_LAYERS, ICON_USERS, ICON_SETTINGS};
            static const int nav_views[5] = {1, 0, 3, 4, 2};
            const float nav_pad = 4.0f * scale;
            const float nav_sz = kLabelSize * scale;
            const float nav_icon = 18.0f * scale;
            float nav_w[5];
            float nav_total = 0.0f;
            bool nav_compact = false;
            for (int pass = 0; pass < 2; ++pass)
            {
                nav_total = nav_pad * 2.0f;
                for (int i = 0; i < 5; ++i)
                {
                    nav_w[i] = nav_compact ? 42.0f * scale
                                           : ImFloor(18.0f * scale + nav_icon + 5.0f * scale +
                                                     label_size(nav_labels[i], nav_sz).x + 18.0f * scale);
                    nav_total += nav_w[i];
                }
                if (nav_compact || nav_total <= util_box_x - margin - left_end)
                    break;
                nav_compact = true;
            }
            const float nav_x = ImFloor(ImClamp(origin.x + (size.x - nav_total) * 0.5f, left_end,
                                                ImMax(left_end, util_box_x - margin - nav_total)));

            const std::string update_status = Updater::GetStatusMessage();
            if (!update_status.empty())
            {
                const ImVec2 upd_ts = label_size(update_status.c_str(), ver_sz);
                if (left_end + 12.0f * scale + upd_ts.x + 8.0f * scale < nav_x)
                {
                    dl->AddCircleFilled(ImVec2(left_end + 3.0f * scale, mid_y), 3.0f * scale, kGreen);
                    draw_label(dl, ImVec2(left_end + 11.0f * scale, mid_y - upd_ts.y * 0.5f), ver_sz, kTextSecondary,
                               update_status.c_str());
                }
            }

            draw_panel(dl, ImVec2(nav_x, box_y), ImVec2(nav_x + nav_total, box_y + box_h), scale);
            float nav_starts[5];
            float target_off = nav_pad;
            float target_w = nav_w[0];
            {
                float cx = nav_x + nav_pad;
                for (int i = 0; i < 5; ++i)
                {
                    nav_starts[i] = cx;
                    if (nav_views[i] == active_view)
                    {
                        target_off = cx - nav_x;
                        target_w = nav_w[i];
                    }
                    cx += nav_w[i];
                }
            }
            static spring_t nav_pill_off;
            static spring_t nav_pill_w;
            const float pill_x = nav_x + spring_step(nav_pill_off, target_off, 420.0f, 36.0f);
            const float pill_w = ImMax(8.0f * scale, spring_step(nav_pill_w, target_w, 420.0f, 36.0f));
            dl->AddRectFilled(ImVec2(pill_x, box_y + nav_pad), ImVec2(pill_x + pill_w, box_y + box_h - nav_pad),
                              kBgActive, 5.0f * scale);
            for (int i = 0; i < 5; ++i)
            {
                char nav_id[24];
                snprintf(nav_id, sizeof(nav_id), "##nav_%d", i);
                SetCursorScreenPos(ImVec2(nav_starts[i], box_y));
                if (InvisibleButton(nav_id, ImVec2(nav_w[i], box_h)))
                    active_view = nav_views[i];
                const bool hovered = IsItemHovered();
                const bool active = active_view == nav_views[i];
                const float lit = smooth_value(nav_id, active || hovered ? 1.0f : 0.0f, 18.0f);
                const ImU32 tint = mix_color(kTextSecondary, kTextPrimary, lit);
                const float icon_x = nav_compact ? nav_starts[i] + nav_w[i] * 0.5f
                                                 : nav_starts[i] + 18.0f * scale + nav_icon * 0.5f;
                draw_icon(dl, nav_icons[i], ImVec2(icon_x, mid_y), nav_icon, tint);
                if (!nav_compact)
                    draw_label(dl,
                               ImVec2(nav_starts[i] + 18.0f * scale + nav_icon + 5.0f * scale, mid_y - nav_sz * 0.5f),
                               nav_sz, tint, nav_labels[i]);
                else if (hovered)
                    show_tip("%s", nav_labels[i]);
            }

            const ImVec2 ctrl_sz(ctrl_w, box_h);
            draw_panel(dl, ImVec2(util_box_x, box_y), ImVec2(util_box_x + ctrl_w * 2.0f, box_y + box_h), scale);
            SetCursorScreenPos(ImVec2(util_box_x, box_y));
            if (group_icon_btn("##side_toggle", ICON_PANEL, ctrl_sz, 18.0f, scale,
                               side_open ? "Hide side panel" : "Show side panel", side_open))
                side_open = !side_open;
            SetCursorScreenPos(ImVec2(util_box_x + ctrl_w, box_y));
            if (group_icon_btn("##bell", ICON_BELL, ctrl_sz, 18.0f, scale, "Notifications", true))
            {
                OpenPopup("##bell_menu");
                g_toasts_unread = false;
            }
            if (g_toasts_unread)
                dl->AddCircleFilled(ImVec2(util_box_x + ctrl_w * 1.5f + 6.0f * scale, mid_y - 6.0f * scale),
                                    3.0f * scale, kRed);
            if (begin_menu_popup("##bell_menu", ImVec2(util_box_x + ctrl_w * 2.0f, box_y + box_h + gap),
                                 ImVec2(1.0f, 0.0f), scale))
            {
                const float list_w = 290.0f * scale;
                menu_caption("NOTIFICATIONS", scale);
                std::deque<toast_record_t>& history = toast_history();
                if (history.empty())
                {
                    const ImVec2 p = GetCursorScreenPos();
                    Dummy(ImVec2(list_w, 34.0f * scale));
                    GetWindowDrawList()->AddText(ImVec2(p.x + 9.0f * scale, p.y + 6.0f * scale), kTextMuted,
                                                 "Nothing yet");
                }
                for (auto it = history.rbegin(); it != history.rend(); ++it)
                {
                    const ImVec2 p = GetCursorScreenPos();
                    const float wrap = list_w - 18.0f * scale;
                    const float text_sz = 14.5f * scale;
                    const float text_h =
                        GetFont()->CalcTextSizeA(text_sz, FLT_MAX, wrap, it->content.c_str()).y;
                    Dummy(ImVec2(list_w, 30.0f * scale + text_h));
                    ImDrawList* pdl = GetWindowDrawList();
                    draw_label(pdl, ImVec2(p.x + 9.0f * scale, p.y + 5.0f * scale), 16.0f * scale, kTextPrimary,
                               it->title.c_str());
                    const long long secs =
                        std::chrono::duration_cast<std::chrono::seconds>(now - it->when).count();
                    char age[24];
                    if (secs < 60)
                        snprintf(age, sizeof(age), "now");
                    else if (secs < 3600)
                        snprintf(age, sizeof(age), "%lldm", secs / 60);
                    else
                        snprintf(age, sizeof(age), "%lldh", secs / 3600);
                    const float age_w = label_size(age, 12.0f * scale).x;
                    draw_label(pdl, ImVec2(p.x + list_w - 9.0f * scale - age_w, p.y + 6.0f * scale), 12.0f * scale,
                               kTextMuted, age);
                    pdl->AddText(GetFont(), text_sz, ImVec2(p.x + 9.0f * scale, p.y + 23.0f * scale), kTextSecondary,
                                 it->content.c_str(), nullptr, wrap);
                }
                if (!history.empty() && menu_row("##bell_clear", ICON_TRASH, "Clear all", scale))
                    history.clear();
                end_menu_popup();
            }

            draw_panel(dl, ImVec2(win_box_x, box_y), ImVec2(win_box_x + ctrl_w * 3.0f, box_y + box_h), scale);
            const std::string hide_tip =
                "Hide (" + c_graphics::get_toggle_key_name(c_graphics::get_toggle_key()) + ")";
            SetCursorScreenPos(ImVec2(win_box_x, box_y));
            if (group_icon_btn("##win_min", ICON_MINIMIZE, ctrl_sz, 17.0f, scale, hide_tip.c_str(), true))
                c_graphics::show_ui = false;
            SetCursorScreenPos(ImVec2(win_box_x + ctrl_w, box_y));
            if (group_icon_btn("##win_max", maximized ? ICON_RESTORE : ICON_MAXIMIZE, ctrl_sz, 16.0f, scale,
                               maximized ? "Restore" : "Maximize", true))
                maximized = !maximized;
            SetCursorScreenPos(ImVec2(win_box_x + ctrl_w * 2.0f, box_y));
            if (group_icon_btn("##win_close", ICON_CLOSE, ctrl_sz, 18.0f, scale, "Close", true, true))
                c_graphics::show_ui = false;

            auto drag_handle = [&](const char* id, float x0, float x1)
            {
                if (x1 - x0 < 4.0f * scale)
                    return;
                SetCursorScreenPos(ImVec2(x0, origin.y));
                InvisibleButton(id, ImVec2(x1 - x0, topbar_h));
                if (IsItemHovered() && IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    maximized = !maximized;
                else if (IsItemActive() && !maximized && IsMouseDragging(ImGuiMouseButton_Left))
                {
                    drag_target.x += GetIO().MouseDelta.x;
                    drag_target.y += GetIO().MouseDelta.y;
                }
            };
            drag_handle("##topbar_drag_l", origin.x, nav_x - margin);
            drag_handle("##topbar_drag_r", nav_x + nav_total + margin, util_box_x - margin);

            dl->AddLine(ImVec2(origin.x + 1.0f, origin.y + topbar_h - 0.5f),
                        ImVec2(win_max.x - 1.0f, origin.y + topbar_h - 0.5f), kBorder, 1.0f);
        }

        static int fx_last_view = -1;
        static float view_t = 1.0f;
        if (fx_last_view != active_view)
        {
            if (fx_last_view != -1)
                view_t = 0.0f;
            fx_last_view = active_view;
        }
        view_t = approach(view_t, 1.0f, 12.0f);
        const float view_ease = ease_out_cubic(view_t);

        if (active_view != 0)
            draw_panel(dl, ImVec2(body_x, body_y), ImVec2(body_x + body_w, body_y + body_h), scale);

        const int view = active_view;
        SetCursorScreenPos(ImVec2(body_x, body_y));
        BeginChild("##main_pane", ImVec2(main_w, body_h), false,
                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        push_window_fx(view_ease, 1.0f, ImVec2(0.0f, 0.0f), ImVec2(0.0f, (1.0f - view_ease) * 8.0f * scale));
        {
            ImDrawList* mdl = GetWindowDrawList();
            const ImVec2 m_org = GetWindowPos();

            if (view == 0)
            {
                const bool can_run = active_tab >= 0 && active_tab < static_cast<int>(editor_tabs.size());

                const float tabs_area_w = main_w - row - gap;
                SetCursorScreenPos(m_org);
                BeginChild("##tabstrip", ImVec2(tabs_area_w, row), false,
                           ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_HorizontalScrollbar);
                {
                    if (IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && GetIO().MouseWheel != 0.0f)
                        SetScrollX(GetScrollX() - GetIO().MouseWheel * 48.0f * scale);
                    ImDrawList* tdl = GetWindowDrawList();
                    const ImVec2 t_org = GetWindowPos();
                    static int last_active_tab = -1;
                    static size_t last_tab_count = 0;
                    const bool reveal_active = last_active_tab != active_tab || last_tab_count != editor_tabs.size();
                    last_active_tab = active_tab;
                    last_tab_count = editor_tabs.size();
                    const float tab_sz = kLabelSize * scale;
                    const float t_mid = t_org.y + row * 0.5f;
                    float tx = t_org.x - ImFloor(GetScrollX());
                    int tab_to_close = -1;

                    for (int i = 0; i < static_cast<int>(editor_tabs.size()); ++i)
                    {
                        const std::string& label = editor_tabs[i].name;
                        const bool is_active = i == active_tab;
                        const float pad = 10.0f * scale;
                        const float icon_sz = 16.0f * scale;
                        const float close_w = 30.0f * scale;
                        const float text_w = ImMin(ImCeil(label_size(label.c_str(), tab_sz).x), 180.0f * scale);
                        const float tab_w = pad + icon_sz + 4.0f * scale + text_w + 4.0f * scale + close_w;
                        const ImVec2 t_min(tx, t_org.y);
                        const ImVec2 t_max(tx + tab_w, t_org.y + row);

                        char tab_id[32];
                        char close_id[32];
                        snprintf(tab_id, sizeof(tab_id), "##tab_%d", i);
                        snprintf(close_id, sizeof(close_id), "##tabx_%d", i);
                        SetCursorScreenPos(t_min);
                        if (InvisibleButton(tab_id, ImVec2(tab_w - close_w, row)))
                            active_tab = i;
                        const bool tab_hov = IsItemHovered();
                        if (tab_hov && IsMouseReleased(ImGuiMouseButton_Middle))
                            tab_to_close = i;
                        SetCursorScreenPos(ImVec2(t_max.x - close_w, t_min.y));
                        if (InvisibleButton(close_id, ImVec2(close_w, row)))
                            tab_to_close = i;
                        const float x_t = smooth_value(close_id, IsItemHovered() ? 1.0f : 0.0f, 20.0f);
                        const float hov_t = smooth_value(tab_id, tab_hov ? 1.0f : 0.0f, 20.0f);
                        const float act_t =
                            smooth_value_key(GetID(tab_id) ^ 0x3C6EF372u, is_active ? 1.0f : 0.0f, 18.0f);

                        tdl->AddRectFilled(t_min, t_max,
                                           mix_color(mix_color(kPaneBg, kBgHover, hov_t), kBgActive, act_t),
                                           panel_round);
                        tdl->AddRect(t_min, t_max, mix_color(kBorder, kBgActive, act_t), panel_round, 0, 1.0f);
                        const ImU32 tint = mix_color(kTextSecondary, kTextPrimary, ImMax(hov_t, act_t));
                        draw_icon(tdl, ICON_SCRIPT, ImVec2(tx + pad + icon_sz * 0.5f, t_mid), icon_sz, tint);
                        const float text_x = tx + pad + icon_sz + 4.0f * scale;
                        tdl->PushClipRect(ImVec2(text_x, t_min.y), ImVec2(text_x + text_w + 1.0f, t_max.y), true);
                        draw_label(tdl, ImVec2(text_x, t_mid - tab_sz * 0.5f), tab_sz, tint, label.c_str());
                        tdl->PopClipRect();
                        const ImVec2 xc(t_max.x - close_w * 0.5f - 1.0f * scale, t_mid);
                        if (x_t > 0.01f)
                            tdl->AddRectFilled(ImVec2(xc.x - 10.0f * scale, xc.y - 10.0f * scale),
                                               ImVec2(xc.x + 10.0f * scale, xc.y + 10.0f * scale),
                                               IM_COL32(255, 255, 255, static_cast<int>(22.0f * x_t)), 5.0f * scale);
                        draw_icon(tdl, ICON_CLOSE, xc, 14.0f * scale, mix_color(tint, kTextPrimary, x_t));

                        if (is_active && reveal_active)
                        {
                            const float left = t_min.x - t_org.x;
                            const float right = t_max.x + gap + row - t_org.x;
                            if (left < 0.0f)
                                SetScrollX(GetScrollX() + left);
                            else if (right > tabs_area_w)
                                SetScrollX(GetScrollX() + right - tabs_area_w);
                        }
                        tx += tab_w + gap;
                    }

                    SetCursorScreenPos(ImVec2(tx, t_org.y));
                    const bool add_clicked = InvisibleButton("##tab_add", ImVec2(row, row));
                    const float add_t = smooth_value("##tab_add", IsItemHovered() ? 1.0f : 0.0f, 20.0f);
                    if (IsItemHovered())
                        show_tip("New script");
                    const ImVec2 add_max(tx + row, t_org.y + row);
                    tdl->AddRectFilled(ImVec2(tx, t_org.y), add_max, mix_color(kPaneBg, kBgActive, add_t), panel_round);
                    tdl->AddRect(ImVec2(tx, t_org.y), add_max, kBorder, panel_round, 0, 1.0f);
                    draw_icon(tdl, ICON_PLUS, ImVec2(tx + row * 0.5f, t_mid), 16.0f * scale,
                              mix_color(kTextSecondary, kTextPrimary, add_t));

                    if (tab_to_close != -1)
                    {
                        if (editor_tabs.size() == 1)
                            add_tab();
                        close_tab(tab_to_close);
                    }
                    else if (add_clicked)
                        add_tab();
                }
                EndChild();

                {
                    const ImVec2 p(m_org.x + main_w - row, m_org.y);
                    draw_panel(mdl, p, ImVec2(p.x + row, p.y + row), scale);
                    SetCursorScreenPos(p);
                    if (group_icon_btn("##editor_more", ICON_MORE, ImVec2(row, row), 17.0f, scale, "More", true))
                        OpenPopup("##editor_menu");
                    if (begin_menu_popup("##editor_menu", ImVec2(p.x + row, p.y + row + gap), ImVec2(1.0f, 0.0f),
                                         scale))
                    {
                        const bool has_tab = active_tab >= 0 && active_tab < static_cast<int>(editor_tabs.size());
                        if (menu_row("##em_copy", ICON_COPY, "Copy script", scale, false, has_tab))
                            SetClipboardText(editor_tabs[active_tab].editor.GetText().c_str());
                        if (menu_row("##em_clip", ICON_CLIPBOARD, "Execute clipboard", scale))
                        {
                            if (const char* clip = GetClipboardText())
                                execute_script(clip);
                        }
                        if (menu_row("##em_autoexec", ICON_SAVE, "Save to AutoExec", scale, false, has_tab))
                        {
                            const bool saved = AutoExec::SaveScript(editor_tabs[active_tab].name,
                                                                    editor_tabs[active_tab].editor.GetText(), 0);
                            queue_toast("AutoExec", saved ? "Saved to global autoexec" : "Could not save the script");
                        }
                        menu_caption("EXECUTE ON", scale);
                        using Mode = Instances::DispatchMode;
                        if (menu_row("##em_all", ICON_CLIENTS, "All instances", scale, g_execute_mode == Mode::All))
                            g_execute_mode = Mode::All;
                        if (menu_row("##em_sel", ICON_USERS, "Selected instances", scale,
                                     g_execute_mode == Mode::Selected))
                            g_execute_mode = Mode::Selected;
                        if (menu_row("##em_cur", ICON_PLAY, "This instance", scale, g_execute_mode == Mode::Current))
                            g_execute_mode = Mode::Current;
                        end_menu_popup();
                    }
                }

                static bool dock_open = false;
                static int dock_tab = 0;
                static char log_filter[64] = "";
                static bool auto_scroll = true;
                const float dock_bar_h = 32.0f * scale;
                const float dock_t = smooth_value("##dock_open", dock_open ? 1.0f : 0.0f, 18.0f);
                const float dock_full = ImMin(210.0f * scale, body_h * 0.5f);
                const float dock_h = ImFloor(dock_bar_h + (dock_full - dock_bar_h) * dock_t);
                const float actions_y = m_org.y + body_h - row;
                const float dock_y = actions_y - gap - dock_h;

                {
                    const ImVec2 ed_min(m_org.x, m_org.y + row + gap);
                    const ImVec2 ed_max(m_org.x + main_w, dock_y - gap);
                    draw_panel(mdl, ed_min, ed_max, scale, kEditorBg);
                    ImFont* mono = GetIO().Fonts->Fonts.Size > 1 ? GetIO().Fonts->Fonts[1] : nullptr;
                    if (mono)
                        PushFont(mono);
                    if (active_tab >= 0 && active_tab < static_cast<int>(editor_tabs.size()))
                    {
                        const float inset = 2.0f * scale;
                        SetCursorScreenPos(ImVec2(ed_min.x + inset, ed_min.y + inset));
                        PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
                        editor_tabs[active_tab].editor.Render(
                            "##editor",
                            ImVec2(ed_max.x - ed_min.x - inset * 2.0f, ed_max.y - ed_min.y - inset * 2.0f), false);
                        PopStyleColor();
                        if (editor_tabs[active_tab].editor.IsTextChanged())
                            mark_tabs_dirty();
                        maybe_autosave_editor_tabs();
                        update_script_check(editor_tabs[active_tab]);
                    }
                    if (mono)
                        PopFont();
                }

                {
                    const auto logs = log_mgr.snapshot();
                    const auto checked = g_check.shown;
                    const int problem_count = checked ? static_cast<int>(checked->problems.size()) : 0;

                    const ImVec2 d_min(m_org.x, dock_y);
                    const ImVec2 d_max(m_org.x + main_w, dock_y + dock_h);
                    const float bar_mid = d_min.y + dock_bar_h * 0.5f;
                    draw_panel(mdl, d_min, d_max, scale, kDockBg);
                    draw_icon(mdl, ICON_TERMINAL, ImVec2(d_min.x + 16.0f * scale, bar_mid), 15.0f * scale,
                              kTextSecondary);

                    const float cap_sz = 13.0f * scale;
                    const float cap_sp = 0.9f * scale;
                    const float chip_h = 20.0f * scale;
                    float dx = d_min.x + 30.0f * scale;
                    for (int t = 0; t < 2; ++t)
                    {
                        char caption[32];
                        if (t == 1 && problem_count > 0)
                            snprintf(caption, sizeof(caption), "PROBLEMS %d", problem_count);
                        else
                            snprintf(caption, sizeof(caption), "%s", t == 0 ? "OUTPUT" : "PROBLEMS");
                        const float cw = spaced_caption(nullptr, ImVec2(0.0f, 0.0f), cap_sz, cap_sp, 0, caption);
                        const float w = cw + 16.0f * scale;
                        const char* id = t == 0 ? "##dock_output" : "##dock_problems";
                        SetCursorScreenPos(ImVec2(dx, bar_mid - chip_h * 0.5f));
                        if (InvisibleButton(id, ImVec2(w, chip_h)))
                        {
                            dock_open = !(dock_open && dock_tab == t);
                            dock_tab = t;
                        }
                        const float hov = smooth_value(id, IsItemHovered() ? 1.0f : 0.0f, 20.0f);
                        const float act = smooth_value_key(GetID(id) ^ 0x51ED27u, dock_tab == t ? 1.0f : 0.0f, 18.0f);
                        if (act > 0.01f)
                            mdl->AddRectFilled(ImVec2(dx, bar_mid - chip_h * 0.5f),
                                               ImVec2(dx + w, bar_mid + chip_h * 0.5f), with_alpha(kBgActive, act),
                                               5.0f * scale);
                        spaced_caption(mdl, ImVec2(dx + 8.0f * scale, ImFloor(bar_mid - cap_sz * 0.5f)), cap_sz, cap_sp,
                                       mix_color(kTextSecondary, kTextPrimary, ImMax(hov, act)), caption);
                        dx += w + 2.0f * scale;
                    }

                    const float more_sz = 26.0f * scale;
                    const ImVec2 more_p(d_max.x - more_sz - 3.0f * scale, bar_mid - more_sz * 0.5f);
                    SetCursorScreenPos(more_p);
                    if (group_icon_btn("##dock_more", ICON_MORE, ImVec2(more_sz, more_sz), 15.0f, scale,
                                       "Output options"))
                        OpenPopup("##dock_menu");
                    if (begin_menu_popup("##dock_menu", ImVec2(d_max.x, d_min.y - gap), ImVec2(1.0f, 1.0f), scale))
                    {
                        if (menu_row("##dm_toggle", dock_open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_UP,
                                     dock_open ? "Collapse" : "Expand", scale))
                            dock_open = !dock_open;
                        if (menu_row("##dm_auto", ICON_REFRESH, "Auto scroll", scale, auto_scroll, true, false))
                            auto_scroll = !auto_scroll;
                        if (menu_row("##dm_copy", ICON_COPY, dock_tab == 1 ? "Copy problems" : "Copy output", scale))
                        {
                            std::string out;
                            if (dock_tab == 1 && checked)
                                for (const auto& p : checked->problems)
                                    out += std::to_string(p.line + 1) + ":" + std::to_string(p.column + 1) + ": " +
                                           p.message + "\n";
                            if (dock_tab == 0)
                                for (const auto& l : *logs)
                                    out += l.content + "\n";
                            SetClipboardText(out.c_str());
                        }
                        if (menu_row("##dm_clear", ICON_TRASH, "Clear output", scale))
                            log_mgr.clear_log_info();
                        end_menu_popup();
                    }

                    const float right_edge = more_p.x - 8.0f * scale;
                    if (dock_t < 0.5f)
                    {
                        if (active_tab >= 0 && active_tab < static_cast<int>(editor_tabs.size()))
                        {
                            const auto caret = editor_tabs[active_tab].editor.GetCursorPosition();
                            char pos[64];
                            snprintf(pos, sizeof(pos), "Ln %d, Col %d", caret.mLine + 1, caret.mColumn + 1);
                            const ImVec2 ps = label_size(pos, 13.5f * scale);
                            draw_label(mdl, ImVec2(right_edge - ps.x, bar_mid - ps.y * 0.5f), 13.5f * scale,
                                       with_alpha(kTextMuted, 1.0f - dock_t * 2.0f), pos);
                        }
                    }
                    else
                    {
                        const float fw = ImMin(200.0f * scale, right_edge - dx - 8.0f * scale);
                        if (fw > 60.0f * scale)
                        {
                            PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f * scale, 3.0f * scale));
                            PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f * scale);
                            SetCursorScreenPos(ImVec2(right_edge - fw, bar_mid - GetFrameHeight() * 0.5f));
                            SetNextItemWidth(fw);
                            InputTextWithHint("##log_filter", "Filter", log_filter, sizeof(log_filter));
                            PopStyleVar(2);
                        }
                    }

                    const float list_h = dock_h - dock_bar_h - 2.0f * scale;
                    if (list_h > 8.0f * scale)
                    {
                        mdl->AddLine(ImVec2(d_min.x + 1.0f, d_min.y + dock_bar_h - 0.5f),
                                     ImVec2(d_max.x - 1.0f, d_min.y + dock_bar_h - 0.5f), kBorder, 1.0f);
                        SetCursorScreenPos(ImVec2(d_min.x + 1.0f, d_min.y + dock_bar_h));
                        PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * scale, 8.0f * scale));
                        PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * scale, 3.0f * scale));
                        if (BeginChild("##log_scroll", ImVec2(main_w - 2.0f, list_h), false,
                                       ImGuiWindowFlags_HorizontalScrollbar |
                                           ImGuiWindowFlags_AlwaysUseWindowPadding))
                        {
                            ImFont* mono = GetIO().Fonts->Fonts.Size > 1 ? GetIO().Fonts->Fonts[1] : nullptr;
                            if (mono)
                                PushFont(mono);
                            bool any = false;
                            if (dock_tab == 1 && checked)
                            {
                                int row_id = 0;
                                for (const auto& p : checked->problems)
                                {
                                    PushID(row_id++);
                                    if (contains_icase(p.message, log_filter))
                                    {
                                        any = true;
                                        const ImVec2 at = GetCursorScreenPos();
                                        const float text_h = GetTextLineHeight();
                                        if (Selectable("##problem", false, 0, ImVec2(0.0f, text_h)) &&
                                            active_tab >= 0 && active_tab < static_cast<int>(editor_tabs.size()))
                                            jump_to_problem(editor_tabs[active_tab].editor, p);
                                        if (p.message.find('\n') != std::string::npos && IsItemHovered())
                                            show_tip("%s", p.message.c_str());
                                        char where[32];
                                        snprintf(where, sizeof(where), "%d:%d", p.line + 1, p.column + 1);
                                        ImDrawList* pdl = GetWindowDrawList();
                                        const bool is_error = p.level == script_check::severity::error;
                                        pdl->AddCircleFilled(ImVec2(at.x + 5.0f * scale, at.y + text_h * 0.5f),
                                                             3.5f * scale, is_error ? kProblemError : kProblemWarning);
                                        pdl->AddText(ImVec2(at.x + 18.0f * scale, at.y), kTextMuted, where);
                                        pdl->AddText(ImVec2(at.x + 86.0f * scale, at.y), kTextPrimary,
                                                     first_line(p.message).c_str());
                                    }
                                    PopID();
                                }
                                if (!checked->note.empty())
                                {
                                    any = true;
                                    TextDisabled("%s", checked->note.c_str());
                                }
                            }
                            for (const auto& l : *logs)
                            {
                                if (dock_tab == 1)
                                    break;
                                if (!l.visible || !contains_icase(l.content, log_filter))
                                    continue;
                                any = true;
                                PushStyleColor(ImGuiCol_Text, l.color);
                                TextUnformatted(l.content.c_str());
                                PopStyleColor();
                            }
                            if (mono)
                                PopFont();
                            if (!any)
                                TextDisabled("%s", log_filter[0]    ? "No matches"
                                                   : dock_tab == 1 ? (checked ? "No problems" : "Checking...")
                                                                   : "No output yet");
                            if (dock_tab == 0 && auto_scroll && GetScrollY() >= GetScrollMaxY() - 10.0f)
                                SetScrollHereY(1.0f);
                        }
                        EndChild();
                        PopStyleVar(2);
                    }
                }

                {
                    const bool all_mode = g_execute_mode == Instances::DispatchMode::All;
                    const bool sel_mode = g_execute_mode == Instances::DispatchMode::Selected;
                    char exec_label[48];
                    if (sel_mode)
                        snprintf(exec_label, sizeof(exec_label), "Execute (%zu)", g_selected_instance_ids.size());
                    else if (all_mode && Instances::ConnectedCount() > 1)
                        snprintf(exec_label, sizeof(exec_label), "Execute All");
                    else
                        snprintf(exec_label, sizeof(exec_label), "Execute");
                    float bx = m_org.x;
                    auto action = [&](const char* id, int icon, const char* label, const char* tip, bool enabled)
                    {
                        const float w = action_btn_width(label, scale);
                        SetCursorScreenPos(ImVec2(bx, actions_y));
                        bx += w + gap;
                        return action_btn(id, icon, label, w, row, scale, tip, enabled);
                    };
                    const bool has_tab =
                        can_run && active_tab >= 0 && active_tab < static_cast<int>(editor_tabs.size());
                    if (action("##act_exec", ICON_PLAY, exec_label,
                               all_mode   ? "Run on all connected instances"
                               : sel_mode ? "Run on the selected instances"
                                          : "Run on this instance",
                               has_tab))
                        execute_script(editor_tabs[active_tab].editor.GetText());
                    if (action("##act_clear", ICON_CLEAR, "Clear", nullptr, has_tab))
                    {
                        editor_tabs[active_tab].editor.SetText("");
                        mark_tabs_dirty();
                    }
                    if (action("##act_open", ICON_FOLDER_OPEN, "Open", nullptr, true))
                        launch_open_file_dialog();
                    if (action("##act_save", ICON_SAVE, "Save", nullptr, has_tab))
                        launch_save_file_dialog(editor_tabs[active_tab].name,
                                                editor_tabs[active_tab].editor.GetText());
                }
            }
            else if (view == 1)
            {
                const auto self_info = Instances::GetSelf();
                const float pad = 22.0f * scale;
                const float hx = m_org.x + pad;
                const float hw = main_w - pad * 2.0f;
                float hy = m_org.y + 20.0f * scale;

                char hello[96];
                if (self_info.username.empty())
                    snprintf(hello, sizeof(hello), "Welcome back");
                else
                    snprintf(hello, sizeof(hello), "Welcome back, %s", self_info.username.c_str());
                mdl->AddText(brand_font(), 22.0f * scale, ImVec2(hx, hy), kTextPrimary, hello);
                hy += 30.0f * scale;
                mdl->AddText(ImVec2(hx, hy), kTextSecondary,
                             self_info.placeId != 0 ? "Connected to a game" : "Not in a game yet");
                hy += 34.0f * scale;

                {
                    char place[32];
                    char clients[16];
                    if (self_info.placeId != 0)
                        snprintf(place, sizeof(place), "%llu", static_cast<unsigned long long>(self_info.placeId));
                    else
                        snprintf(place, sizeof(place), "-");
                    snprintf(clients, sizeof(clients), "%zu", Instances::ConnectedCount());
                    const std::string job = self_info.jobId.empty() ? "-" : self_info.jobId.substr(0, 13);
                    const char* names[4] = {"Place", "Server", "Instances", "Version"};
                    const char* values[4] = {place, job.c_str(), clients, ModuleInfo::VersionLabel};
                    const float card_w = ImFloor((hw - gap * 6.0f) / 4.0f);
                    const float card_h = 66.0f * scale;
                    for (int i = 0; i < 4; ++i)
                    {
                        const ImVec2 p(hx + i * (card_w + gap * 2.0f), hy);
                        const ImVec2 e(p.x + card_w, p.y + card_h);
                        draw_panel(mdl, p, e, scale, kCardBg);
                        mdl->PushClipRect(p, ImVec2(e.x - 8.0f * scale, e.y), true);
                        draw_label(mdl, ImVec2(p.x + 14.0f * scale, p.y + 13.0f * scale), 14.5f * scale, kTextMuted,
                                   names[i]);
                        draw_label(mdl, ImVec2(p.x + 14.0f * scale, p.y + 34.0f * scale), 17.0f * scale, kTextPrimary,
                                   values[i]);
                        mdl->PopClipRect();
                    }
                    hy += card_h + 22.0f * scale;
                }

                draw_label(mdl, ImVec2(hx, hy), 16.0f * scale, kTextSecondary, "Start");
                hy += 24.0f * scale;
                {
                    const float w = ImFloor((hw - gap * 6.0f) / 4.0f);
                    const float h = 40.0f * scale;
                    auto shortcut = [&](int i, const char* id, int icon, const char* label)
                    {
                        SetCursorScreenPos(ImVec2(hx + i * (w + gap * 2.0f), hy));
                        return action_btn(id, icon, label, w, h, scale);
                    };
                    if (shortcut(0, "##home_new", ICON_PLUS, "New script"))
                    {
                        add_tab();
                        active_view = 0;
                    }
                    if (shortcut(1, "##home_open", ICON_FOLDER_OPEN, "Open file"))
                    {
                        launch_open_file_dialog();
                        active_view = 0;
                    }
                    if (shortcut(2, "##home_browse", ICON_LAYERS, "Browse scripts"))
                        active_view = 3;
                    if (shortcut(3, "##home_settings", ICON_SETTINGS, "Settings"))
                        active_view = 2;
                    hy += h + 22.0f * scale;
                }

                draw_label(mdl, ImVec2(hx, hy), 16.0f * scale, kTextSecondary, "Open scripts");
                hy += 24.0f * scale;
                SetCursorScreenPos(ImVec2(hx, hy));
                BeginChild("##home_tabs", ImVec2(hw, ImMax(1.0f, m_org.y + body_h - 10.0f * scale - hy)), false);
                {
                    ImDrawList* hdl = GetWindowDrawList();
                    const float rh = 34.0f * scale;
                    for (int i = 0; i < static_cast<int>(editor_tabs.size()); ++i)
                    {
                        char id[32];
                        snprintf(id, sizeof(id), "##home_tab_%d", i);
                        SetCursorPos(ImVec2(0.0f, i * (rh + 2.0f * scale)));
                        const ImVec2 p = GetCursorScreenPos();
                        const float rw = GetContentRegionAvail().x;
                        if (InvisibleButton(id, ImVec2(ImMax(1.0f, rw), rh)))
                        {
                            active_tab = i;
                            active_view = 0;
                        }
                        const float ht = smooth_value(id, IsItemHovered() ? 1.0f : 0.0f, 20.0f);
                        hdl->AddRectFilled(p, ImVec2(p.x + rw, p.y + rh), with_alpha(kBgActive, ht), panel_round);
                        const ImU32 tint = mix_color(kTextSecondary, kTextPrimary, ht);
                        draw_icon(hdl, ICON_SCRIPT, ImVec2(p.x + 18.0f * scale, p.y + rh * 0.5f), 16.0f * scale, tint);
                        draw_label(hdl, ImVec2(p.x + 34.0f * scale, p.y + (rh - kLabelSize * scale) * 0.5f),
                                   kLabelSize * scale, tint, editor_tabs[i].name.c_str());
                    }
                }
                EndChild();
            }
            else if (view == 2)
            {
                static int settings_section = 0;
                static bool settings_reset_scroll = false;
                static const char* kSettingsTabs[] = {"Interface", "Performance", "SaveInstance", "Auto-Exec",
                                                      "Libraries", "Emulator",    "Updates",      "Blocklist"};
                static const char* kSettingsSubtitles[] = {
                    "Overlay, keybind and diagnostic options",
                    "FPS cap, AFK rendering and server tools",
                    "Save place defaults, filters and performance",
                    "Global and per-place auto-exec scripts",
                    "Runtime library toggles",
                    "Emulator flags, console and HWID profile",
                    "Module updates and unloading",
                    "Choose which APIs and services are blocked for scripts",
                };
                constexpr int kSettingsTabCount = static_cast<int>(sizeof(kSettingsTabs) / sizeof(kSettingsTabs[0]));
                const float settings_nav_w = 170.0f * scale;
                const float settings_content_w = main_w - settings_nav_w;

                PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
                BeginChild("##settings_nav", ImVec2(settings_nav_w, body_h), false,
                           ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                {
                    ImDrawList* ndl = GetWindowDrawList();
                    const ImVec2 n_org = GetWindowPos();
                    ndl->AddLine(ImVec2(n_org.x + settings_nav_w - 1.0f, n_org.y),
                                 ImVec2(n_org.x + settings_nav_w - 1.0f, n_org.y + body_h), kBorder, 1.0f);
                    const float nav_pad_x = 12.0f * scale;
                    const float tab_h = 34.0f * scale;
                    const float tab_gap = 3.0f * scale;
                    const float tab_w = settings_nav_w - nav_pad_x * 2.0f - 1.0f;
                    const float tabs_top_rel = 50.0f * scale;
                    float ty = n_org.y + 26.0f * scale;
                    ndl->AddText(GetFont(), 12.0f * scale, ImVec2(n_org.x + nav_pad_x + 4.0f * scale, ty), kTextMuted,
                                 "SETTINGS");
                    ty += 24.0f * scale;

                    static float settings_active_rel = tabs_top_rel;
                    static bool settings_active_rel_init = false;
                    const float target_rel = tabs_top_rel + settings_section * (tab_h + tab_gap);
                    if (!settings_active_rel_init)
                    {
                        settings_active_rel = target_rel;
                        settings_active_rel_init = true;
                    }
                    else
                    {
                        static spring_t settings_spring;
                        settings_active_rel = spring_step(settings_spring, target_rel, 320.0f, 26.0f);
                    }
                    const ImVec2 pill_p(n_org.x + nav_pad_x, n_org.y + settings_active_rel);
                    ndl->AddRectFilled(pill_p, ImVec2(pill_p.x + tab_w, pill_p.y + tab_h), kBgActive, 5.0f * scale);

                    for (int i = 0; i < kSettingsTabCount; ++i)
                    {
                        char id[32];
                        char activeId[48];
                        snprintf(id, sizeof(id), "##settings_tab_%d", i);
                        snprintf(activeId, sizeof(activeId), "##settings_tab_active_%d", i);
                        const ImVec2 p(n_org.x + nav_pad_x, ty);
                        SetCursorScreenPos(p);
                        const bool clicked = InvisibleButton(id, ImVec2(tab_w, tab_h));
                        const bool hovered = IsItemHovered();
                        const bool active = settings_section == i;
                        const float hover_t = smooth_value_key(GetID(id), hovered ? 1.0f : 0.0f, 20.0f);
                        const float active_t = smooth_value_key(GetID(activeId), active ? 1.0f : 0.0f, 20.0f);
                        if (!active && hover_t > 0.01f)
                        {
                            ndl->AddRectFilled(p, ImVec2(p.x + tab_w, p.y + tab_h),
                                               IM_COL32(255, 255, 255, static_cast<int>(10.0f * hover_t)),
                                               9.0f * scale);
                        }
                        const float highlight = active_t > hover_t ? active_t : hover_t;
                        const ImU32 text_col = mix_color(kTextSecondary, kTextPrimary, highlight);
                        const float shift = 2.0f * scale * highlight;
                        draw_label(ndl, ImVec2(p.x + 12.0f * scale + shift, p.y + (tab_h - kLabelSize * scale) * 0.5f),
                                   kLabelSize * scale, text_col, kSettingsTabs[i]);
                        if (clicked && settings_section != i)
                        {
                            settings_section = i;
                            settings_reset_scroll = true;
                        }
                        ty += tab_h + tab_gap;
                    }
                }
                EndChild();
                SameLine(0.0f, 0.0f);
                BeginChild("##settings_scroll", ImVec2(settings_content_w, body_h), false);
                {
                    static int fx_last_section = -1;
                    static float section_t = 1.0f;
                    if (fx_last_section != settings_section)
                    {
                        if (fx_last_section != -1)
                            section_t = 0.0f;
                        fx_last_section = settings_section;
                    }
                    section_t = approach(section_t, 1.0f, 12.0f);
                    const float st = ease_out_cubic(section_t);
                    push_window_fx(st, 1.0f, ImVec2(0.0f, 0.0f), ImVec2((1.0f - st) * 10.0f * scale, 0.0f));
                }
                if (settings_reset_scroll)
                {
                    SetScrollY(0.0f);
                    settings_reset_scroll = false;
                }
                {
                    ImDrawList* sdl = GetWindowDrawList();
                    const ImVec2 s_org = GetWindowPos();
                    const float scroll = GetScrollY();
                    const float pad_x = 28.0f * scale;
                    const float max_col = 660.0f * scale;
                    const float w = ImMin(max_col, settings_content_w - pad_x * 2.0f);
                    const float x = s_org.x + (settings_content_w - w) * 0.5f;
                    float y = s_org.y + 28.0f * scale - scroll;

                    ImFont* bold_font = brand_font();
                    const int active_section =
                        (settings_section >= 0 && settings_section < kSettingsTabCount) ? settings_section : 0;
                    const char* active_title = kSettingsTabs[active_section];
                    const char* active_subtitle = kSettingsSubtitles[active_section];
                    const float title_sz = 22.0f * scale;
                    const ImVec2 title_ts = bold_font->CalcTextSizeA(title_sz, FLT_MAX, 0.0f, active_title);
                    sdl->AddText(bold_font, title_sz, ImVec2(x, y), kTextPrimary, active_title);
                    y += title_ts.y + 2.0f * scale;
                    sdl->AddText(ImVec2(x + 1.0f * scale, y), kTextMuted, active_subtitle);
                    y += GetFontSize() + 12.0f * scale;

                    const float card_pad = 18.0f * scale;
                    const float row_h = 62.0f * scale;
                    const float toggle_w = 38.0f * scale;
                    const float toggle_h = 22.0f * scale;
                    const float card_radius = 6.0f * scale;
                    const float chip_h = 28.0f * scale;

                    auto section_label = [&](const char* text)
                    {
                        y += 14.0f * scale;
                        const float cap_sz = 12.0f * scale;
                        sdl->AddText(GetFont(), cap_sz, ImVec2(x + 2.0f * scale, y), kTextMuted, text);
                        y += cap_sz + 9.0f * scale;
                    };
                    auto card = [&](float height)
                    {
                        sdl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + height), kCardBg, card_radius);
                        sdl->AddRect(ImVec2(x, y), ImVec2(x + w, y + height), kBorder, card_radius);
                    };
                    auto sep = [&](float top)
                    { sdl->AddLine(ImVec2(x + card_pad, top), ImVec2(x + w - card_pad, top), kBorder, 1.0f); };
                    auto row_text = [&](const char* title, const char* desc, float top)
                    {
                        const float clip_w = w - card_pad * 2.0f - 110.0f * scale;
                        sdl->PushClipRect(ImVec2(x + card_pad, top + 6.0f * scale),
                                          ImVec2(x + card_pad + clip_w, top + row_h), true);
                        sdl->AddText(ImVec2(x + card_pad, top + 13.0f * scale), kTextPrimary, title);
                        if (desc && desc[0])
                            sdl->AddText(ImVec2(x + card_pad, top + 33.0f * scale), kTextMuted, desc);
                        sdl->PopClipRect();
                    };
                    auto toggle_row =
                        [&](const char* id, const char* title, const char* desc, bool* value, float top, bool last)
                    {
                        SetCursorScreenPos(ImVec2(x + w - card_pad - toggle_w, top + (row_h - toggle_h) * 0.5f));
                        const bool changed = draw_toggle(id, value, scale);
                        row_text(title, desc, top);
                        if (!last)
                            sep(top + row_h);
                        return changed;
                    };

                    if (settings_section == 0)
                    {
                        section_label("INTERFACE");
                        {
                            const int rows = 5;
                            const float top = y;
                            card(rows * row_h + 8.0f * scale);
                            float ry = top + 4.0f * scale;

                            bool afk = antiafk::enabled.load();
                            if (toggle_row("##set_antiafk", "Anti-AFK", "Prevent idle disconnect while in game", &afk,
                                           ry, false))
                                antiafk::set_enabled(afk);
                            ry += row_h;

                            bool autoexec = FeatureGates::AutoExecEnabled();
                            if (toggle_row("##set_autoexec", "Auto-exec scripts",
                                           "Run global & per-game autoexec scripts when joining", &autoexec, ry, false))
                                FeatureGates::SetAutoExecEnabled(autoexec);
                            ry += row_h;

                            bool internal = FeatureGates::InternalUI();
                            const std::string toggle_key_name =
                                c_graphics::get_toggle_key_name(c_graphics::get_toggle_key());
                            const std::string internal_desc = "Show the overlay (" + toggle_key_name + " / End)";
                            if (toggle_row("##set_internal", "Internal UI", internal_desc.c_str(), &internal, ry,
                                           false))
                                FeatureGates::SetInternalUIEnabled(internal);
                            ry += row_h;

                            {
                                const bool listening = c_graphics::capturing_toggle_key.load(std::memory_order_acquire);
                                row_text("Toggle keybind",
                                         listening ? "Press any key to bind (Esc to cancel)"
                                                   : "Primary key to show/hide the overlay",
                                         ry);
                                const std::string btn_label = listening ? "Press key..." : toggle_key_name;
                                const float kb_w = 96.0f * scale;
                                const float kb_h = 26.0f * scale;
                                SetCursorScreenPos(ImVec2(x + w - card_pad - kb_w, ry + (row_h - kb_h) * 0.5f));
                                if (browser_button("##set_toggle_key", btn_label.c_str(), kb_w, kb_h, listening))
                                    c_graphics::capturing_toggle_key.store(!listening, std::memory_order_release);
                                sep(ry + row_h);
                            }
                            ry += row_h;

                            bool logs_enabled = FeatureGates::Logs();
                            if (toggle_row("##set_logs", "Diagnostic logs", "Write diagnostic logs to disk",
                                           &logs_enabled, ry, true))
                                FeatureGates::SetLogsEnabled(logs_enabled);

                            y = top + rows * row_h + 8.0f * scale;
                        }
                    }

                    if (settings_section == 1)
                    {
                        section_label("PERFORMANCE & SERVER TOOLS");
                        {
                            static bool disable_3d_render = false;
                            static int fps_cap_val = 0;
                            const int rows = 3;
                            const float top = y;
                            card(rows * row_h + 8.0f * scale);
                            float ry = top + 4.0f * scale;

                            if (toggle_row("##set_3d_render", "Disable 3D rendering (AFK mode)",
                                           "Drops GPU/CPU usage when farming or running multi-instance",
                                           &disable_3d_render, ry, false))
                            {
                                const std::string lua =
                                    disable_3d_render
                                        ? "pcall(function() game:GetService('RunService'):Set3dRenderingEnabled(false) "
                                          "end)"
                                        : "pcall(function() game:GetService('RunService'):Set3dRenderingEnabled(true) "
                                          "end)";
                                execute_script(lua);
                            }
                            ry += row_h;

                            {
                                char fps_desc[64];
                                if (fps_cap_val == 0)
                                    snprintf(fps_desc, sizeof(fps_desc), "Current target: Uncapped");
                                else
                                    snprintf(fps_desc, sizeof(fps_desc), "Current target: %d FPS", fps_cap_val);
                                sdl->AddText(ImVec2(x + card_pad, ry + 13.0f * scale), kTextPrimary, "FPS cap");
                                sdl->AddText(ImVec2(x + card_pad, ry + 33.0f * scale), kTextMuted, fps_desc);

                                static const int presets[] = {0, 30, 60, 120, 240};
                                static const char* preset_labels[] = {"Max", "30", "60", "120", "240"};
                                const float pb_w = 42.0f * scale;
                                const float pb_h = 24.0f * scale;
                                const float pb_gap = 4.0f * scale;
                                float px = x + w - card_pad - (pb_w * 5.0f + pb_gap * 4.0f);
                                for (int pi = 0; pi < 5; ++pi)
                                {
                                    char pid[32];
                                    snprintf(pid, sizeof(pid), "##fps_preset_%d", presets[pi]);
                                    SetCursorScreenPos(ImVec2(px, ry + (row_h - pb_h) * 0.5f));
                                    if (browser_button(pid, preset_labels[pi], pb_w, pb_h, fps_cap_val == presets[pi]))
                                    {
                                        fps_cap_val = presets[pi];
                                        execute_script("if setfpscap then setfpscap(" + std::to_string(fps_cap_val) +
                                                       ") end");
                                    }
                                    px += pb_w + pb_gap;
                                }
                                sep(ry + row_h);
                            }
                            ry += row_h;

                            {
                                const auto self_info = Instances::GetSelf();
                                sdl->AddText(ImVec2(x + card_pad, ry + 13.0f * scale), kTextPrimary, "Server tools");
                                char srv_desc[96];
                                if (self_info.placeId != 0 && !self_info.jobId.empty())
                                    snprintf(srv_desc, sizeof(srv_desc), "Place %llu  \xC2\xB7  Job %.12s...",
                                             static_cast<unsigned long long>(self_info.placeId),
                                             self_info.jobId.c_str());
                                else
                                    snprintf(srv_desc, sizeof(srv_desc),
                                             "Rejoin, hop to another server, or copy JobId");
                                sdl->AddText(ImVec2(x + card_pad, ry + 33.0f * scale), kTextMuted, srv_desc);

                                const float sb_h = 26.0f * scale;
                                const float sb_y = ry + (row_h - sb_h) * 0.5f;
                                const float copy_w = 80.0f * scale;
                                const float hop_w = 84.0f * scale;
                                const float rej_w = 64.0f * scale;
                                float sx = x + w - card_pad;

                                sx -= copy_w;
                                SetCursorScreenPos(ImVec2(sx, sb_y));
                                if (browser_button("##srv_copy_job", "Copy JobId", copy_w, sb_h, false,
                                                   !self_info.jobId.empty()))
                                {
                                    SetClipboardText(self_info.jobId.c_str());
                                    queue_toast("Server", "Copied JobId to clipboard");
                                }
                                sx -= 5.0f * scale + hop_w;
                                SetCursorScreenPos(ImVec2(sx, sb_y));
                                if (browser_button("##srv_hop", "Server Hop", hop_w, sb_h, false))
                                {
                                    static const char* kServerHopLua =
                                        "task.spawn(function() "
                                        "local HS=game:GetService('HttpService') local "
                                        "TS=game:GetService('TeleportService') "
                                        "local ok,body=pcall(function() return "
                                        "game:HttpGet('https://games.roblox.com/v1/games/'..game.PlaceId..'/servers/"
                                        "Public?sortOrder=Asc&limit=100') end) "
                                        "if not ok or not body then return end "
                                        "local data=HS:JSONDecode(body) "
                                        "if data and data.data then for _,s in ipairs(data.data) do "
                                        "if s.id~=game.JobId and s.playing<s.maxPlayers then "
                                        "TS:TeleportToPlaceInstance(game.PlaceId,s.id) return end "
                                        "end end end)";
                                    Instances::DispatchScript(kServerHopLua, Instances::DispatchMode::Current);
                                    queue_toast("Server", "Searching for another server...");
                                }
                                sx -= 5.0f * scale + rej_w;
                                SetCursorScreenPos(ImVec2(sx, sb_y));
                                if (browser_button("##srv_rejoin", "Rejoin", rej_w, sb_h, true))
                                {
                                    Instances::DispatchScript(
                                        "game:GetService('TeleportService'):TeleportToPlaceInstance("
                                        "game.PlaceId, game.JobId)",
                                        Instances::DispatchMode::Current);
                                    queue_toast("Server", "Rejoining current server...");
                                }
                            }

                            y = top + rows * row_h + 8.0f * scale;
                        }
                    }

                    if (settings_section == 2)
                    {
                        section_label("SAVEINSTANCE");
                        {
                            static bool si_init = false;
                            static SaveInstanceSettings::Config si_cfg;
                            static char si_custom_name[128] = {};
                            static char si_subfolder[128] = {};
                            static char si_ignore_names[1024] = {};
                            static char si_ignore_classes[1024] = {};
                            static char si_skip_props[1024] = {};
                            static char si_decompiler_flags[256] = {};
                            static bool si_dirty = false;
                            static std::chrono::steady_clock::time_point si_dirty_since{};

                            auto si_copy_buf = [](char* dst, size_t cap, const std::string& src)
                            { snprintf(dst, cap, "%s", src.c_str()); };
                            auto si_sync_buffers = [&]()
                            {
                                si_copy_buf(si_custom_name, sizeof(si_custom_name), si_cfg.customFileName);
                                si_copy_buf(si_subfolder, sizeof(si_subfolder), si_cfg.outputSubfolder);
                                si_copy_buf(si_ignore_names, sizeof(si_ignore_names), si_cfg.ignoreNames);
                                si_copy_buf(si_ignore_classes, sizeof(si_ignore_classes), si_cfg.ignoreClasses);
                                si_copy_buf(si_skip_props, sizeof(si_skip_props), si_cfg.skipProperties);
                                si_copy_buf(si_decompiler_flags, sizeof(si_decompiler_flags), si_cfg.decompilerFlags);
                            };
                            auto si_mark_dirty = [&]()
                            {
                                si_dirty = true;
                                si_dirty_since = std::chrono::steady_clock::now();
                            };
                            auto si_flush_save = [&]()
                            {
                                si_cfg.customFileName = si_custom_name;
                                si_cfg.outputSubfolder = si_subfolder;
                                si_cfg.ignoreNames = si_ignore_names;
                                si_cfg.ignoreClasses = si_ignore_classes;
                                si_cfg.skipProperties = si_skip_props;
                                si_cfg.decompilerFlags = si_decompiler_flags;
                                SaveInstanceSettings::Store(si_cfg);
                                si_cfg = SaveInstanceSettings::Get();
                                si_sync_buffers();
                                si_dirty = false;
                            };

                            if (!si_init)
                            {
                                si_cfg = SaveInstanceSettings::Get();
                                si_sync_buffers();
                                si_init = true;
                            }

                            auto si_apply_input_style = [&]()
                            {
                                PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f * scale);
                                PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f * scale, 6.0f * scale));
                                PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.051f, 0.078f, 0.129f, 1.0f));
                                PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.071f, 0.110f, 0.169f, 1.0f));
                                PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.094f, 0.141f, 0.212f, 1.0f));
                                PushStyleColor(ImGuiCol_Text, ImVec4(0.941f, 0.945f, 0.957f, 1.0f));
                                PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0.424f, 0.486f, 0.580f, 1.0f));
                            };
                            auto si_pop_input_style = [&]()
                            {
                                PopStyleColor(5);
                                PopStyleVar(2);
                            };

                            auto si_input_row = [&](const char* id, const char* title, const char* desc,
                                                    const char* hint, char* buf, size_t buf_sz, std::string& target,
                                                    float top, bool last) -> bool
                            {
                                const float input_w = ImMin(220.0f * scale, (w - card_pad * 2.0f) * 0.48f);
                                const float input_h = 30.0f * scale;
                                const float clip_w = w - card_pad * 2.0f - input_w - 12.0f * scale;
                                sdl->PushClipRect(
                                    ImVec2(x + card_pad, top + 6.0f * scale),
                                    ImVec2(x + card_pad + (clip_w > 80.0f * scale ? clip_w : 80.0f * scale),
                                           top + row_h),
                                    true);
                                sdl->AddText(ImVec2(x + card_pad, top + 13.0f * scale), kTextPrimary, title);
                                sdl->AddText(ImVec2(x + card_pad, top + 33.0f * scale), kTextMuted, desc);
                                sdl->PopClipRect();

                                SetCursorScreenPos(ImVec2(x + w - card_pad - input_w, top + (row_h - input_h) * 0.5f));
                                si_apply_input_style();
                                SetNextItemWidth(input_w);
                                const bool changed = InputTextWithHint(id, hint, buf, buf_sz);
                                const bool committed = IsItemDeactivatedAfterEdit();
                                si_pop_input_style();
                                if (changed)
                                {
                                    target = buf;
                                    si_mark_dirty();
                                }
                                if (committed)
                                    si_flush_save();
                                if (!last)
                                    sep(top + row_h);
                                return changed;
                            };

                            auto si_multiline_row = [&](const char* id, const char* title, const char* desc, char* buf,
                                                        size_t buf_sz, std::string& target, float top,
                                                        bool last) -> bool
                            {
                                const float ml_row_h = 92.0f * scale;
                                const float box_w = w - card_pad * 2.0f;
                                const float box_h = 38.0f * scale;
                                sdl->AddText(ImVec2(x + card_pad, top + 10.0f * scale), kTextPrimary, title);
                                sdl->AddText(ImVec2(x + card_pad, top + 27.0f * scale), kTextMuted, desc);
                                SetCursorScreenPos(ImVec2(x + card_pad, top + 46.0f * scale));
                                si_apply_input_style();
                                const bool changed = InputTextMultiline(id, buf, buf_sz, ImVec2(box_w, box_h));
                                const bool committed = IsItemDeactivatedAfterEdit();
                                si_pop_input_style();
                                if (changed)
                                {
                                    target = buf;
                                    si_mark_dirty();
                                }
                                if (committed)
                                    si_flush_save();
                                if (!last)
                                    sep(top + ml_row_h);
                                return changed;
                            };

                            auto si_slider_row = [&](const char* id, const char* title, const char* desc, int* value,
                                                     int vmin, int vmax, const char* fmt, float top, bool last) -> bool
                            {
                                const float slider_w = ImMin(190.0f * scale, (w - card_pad * 2.0f) * 0.42f);
                                const float clip_w = w - card_pad * 2.0f - slider_w - 12.0f * scale;
                                sdl->PushClipRect(
                                    ImVec2(x + card_pad, top + 6.0f * scale),
                                    ImVec2(x + card_pad + (clip_w > 80.0f * scale ? clip_w : 80.0f * scale),
                                           top + row_h),
                                    true);
                                sdl->AddText(ImVec2(x + card_pad, top + 13.0f * scale), kTextPrimary, title);
                                sdl->AddText(ImVec2(x + card_pad, top + 33.0f * scale), kTextMuted, desc);
                                sdl->PopClipRect();

                                const float slider_h = 28.0f * scale;
                                SetCursorScreenPos(
                                    ImVec2(x + w - card_pad - slider_w, top + (row_h - slider_h) * 0.5f));
                                PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f * scale);
                                PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f * scale, 4.0f * scale));
                                PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.051f, 0.078f, 0.129f, 1.0f));
                                PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.071f, 0.110f, 0.169f, 1.0f));
                                PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.094f, 0.141f, 0.212f, 1.0f));
                                PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0.494f, 0.667f, 0.878f, 1.0f));
                                PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0.627f, 0.769f, 0.941f, 1.0f));
                                SetNextItemWidth(slider_w);
                                const bool changed = SliderInt(id, value, vmin, vmax, fmt);
                                const bool committed = IsItemDeactivatedAfterEdit();
                                PopStyleColor(5);
                                PopStyleVar(2);
                                if (changed)
                                {
                                    SaveInstanceSettings::Normalize(si_cfg);
                                    si_mark_dirty();
                                }
                                if (committed)
                                    si_flush_save();
                                if (!last)
                                    sep(top + row_h);
                                return changed;
                            };

                            {
                                static const struct
                                {
                                    const char* label;
                                    int start;
                                    int step;
                                    int max;
                                } kPresets[] = {
                                    {"Balanced", 5, 1, 22},
                                    {"Fast", 10, 2, 56},
                                    {"Turbo", 16, 4, 96},
                                    {"Max", 24, 6, 160},
                                };
                                const float top = y;
                                const float card_h = 100.0f * scale;
                                card(card_h);
                                sdl->AddText(ImVec2(x + card_pad, top + 13.0f * scale), kTextPrimary, "Quick profiles");
                                sdl->AddText(ImVec2(x + card_pad, top + 33.0f * scale), kTextMuted,
                                             "Frame-budget presets; changes apply on the next saveinstance() call.");
                                const float preset_w = 68.0f * scale;
                                const float preset_h = 26.0f * scale;
                                const float chip_y = top + 60.0f * scale;
                                float cx = x + card_pad;
                                for (int pi = 0; pi < 4; ++pi)
                                {
                                    char pid[32];
                                    snprintf(pid, sizeof(pid), "##si_preset_%d", pi);
                                    const bool active = si_cfg.chunkStartMs == kPresets[pi].start &&
                                                        si_cfg.chunkStepMs == kPresets[pi].step &&
                                                        si_cfg.chunkMaxMs == kPresets[pi].max;
                                    SetCursorScreenPos(ImVec2(cx, chip_y));
                                    if (browser_button(pid, kPresets[pi].label, preset_w, preset_h, active))
                                    {
                                        si_cfg.chunkStartMs = kPresets[pi].start;
                                        si_cfg.chunkStepMs = kPresets[pi].step;
                                        si_cfg.chunkMaxMs = kPresets[pi].max;
                                        si_flush_save();
                                    }
                                    cx += preset_w + 5.0f * scale;
                                }
                                const float reset_w = 112.0f * scale;
                                SetCursorScreenPos(ImVec2(x + w - card_pad - reset_w, chip_y));
                                if (browser_button("##si_reset", "Reset defaults", reset_w, preset_h, false))
                                {
                                    si_cfg = SaveInstanceSettings::Defaults();
                                    si_sync_buffers();
                                    si_flush_save();
                                    queue_toast("SaveInstance", "Settings reset to defaults");
                                }
                                y = top + card_h;
                            }

                            {
                                const float top = y;
                                const float card_h = 7.0f * row_h + 8.0f * scale;
                                card(card_h);
                                float ry = top + 4.0f * scale;
                                if (toggle_row("##si_use_game_name", "Use game name",
                                               "Resolve experience name from Roblox APIs for default file names",
                                               &si_cfg.useGameName, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_add_timestamp", "Add timestamp",
                                               "Append _YYYY-MM-DD_HH-MM-SS to generated file names",
                                               &si_cfg.addTimestamp, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_unique_names", "Unique file names",
                                               "Append _2, _3 instead of overwriting existing saves",
                                               &si_cfg.uniqueFileNames, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_clipboard", "Copy to clipboard",
                                               "Copy serialized place XML to clipboard instead of writing a file",
                                               &si_cfg.copyToClipboard, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_open_folder", "Open folder after save",
                                               "Open the output folder in Explorer when saving finishes",
                                               &si_cfg.openFolderAfterSave, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                si_input_row("##si_custom_name", "Custom file name",
                                             "Optional name override (without .rbxl)", "game name", si_custom_name,
                                             sizeof(si_custom_name), si_cfg.customFileName, ry, false);
                                ry += row_h;
                                si_input_row("##si_subfolder", "Output subfolder",
                                             "Relative folder inside workspace (empty = workspace root)",
                                             "workspace root", si_subfolder, sizeof(si_subfolder),
                                             si_cfg.outputSubfolder, ry, true);
                                y = top + card_h;
                            }

                            {
                                const float top = y;
                                const float card_h = 9.0f * row_h + 8.0f * scale;
                                card(card_h);
                                float ry = top + 4.0f * scale;
                                if (toggle_row(
                                        "##si_skip_save", "Skip save (fake file)",
                                        "Don't serialize the game; only write a tiny placeholder file (for tests)",
                                        &si_cfg.skipSaveInstance, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_decompile", "Decompile scripts",
                                               "Decompile script bytecode during save (slower)",
                                               &si_cfg.decompileScripts, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                si_slider_row("##si_decompile_limit", "Decompile limit",
                                              "Maximum scripts decompiled per save", &si_cfg.decompileLimit, 0, 256,
                                              "%d scripts", ry, false);
                                ry += row_h;
                                si_input_row("##si_decompiler_flags", "Decompiler flags",
                                             "Optional x-decompile-flags value used when decompiling", "optional flags",
                                             si_decompiler_flags, sizeof(si_decompiler_flags), si_cfg.decompilerFlags,
                                             ry, false);
                                ry += row_h;
                                if (toggle_row("##si_save_players", "Save Players service",
                                               "Include the Players service and its children", &si_cfg.savePlayers, ry,
                                               false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_save_characters", "Save player characters",
                                               "Include character models currently parented to Workspace",
                                               &si_cfg.savePlayerCharacters, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_save_nil", "Save nil instances",
                                               "Include instances from getnilinstances()", &si_cfg.saveNilInstances, ry,
                                               false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_ignore_archivable", "Skip non-Archivable",
                                               "Omit instances with Archivable = false", &si_cfg.ignoreArchivable, ry,
                                               false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_noscripts", "Omit scripts", "Skip all script instances entirely",
                                               &si_cfg.noscripts, ry, true))
                                    si_flush_save();
                                y = top + card_h;
                            }

                            {
                                const float ml_row_h = 92.0f * scale;
                                const float top = y;
                                const float card_h = 5.0f * row_h + 3.0f * ml_row_h + 8.0f * scale;
                                card(card_h);
                                float ry = top + 4.0f * scale;
                                if (toggle_row("##si_skip_derived", "Skip derived & internal",
                                               "Absolute*, __* and _xml* computed property descriptors",
                                               &si_cfg.skipDerivedProps, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_skip_part", "Skip part noise",
                                               "Mass/inertia, friction, surface inputs and duplicate BasePart fields",
                                               &si_cfg.skipPartNoise, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_skip_legacy", "Skip legacy surface & joint",
                                               "Legacy surfaces, joints, collision-group and old flags",
                                               &si_cfg.skipLegacyNoise, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_skip_ui", "Skip UI state noise",
                                               "Derived layout/text state Studio recomputes", &si_cfg.skipUiNoise, ry,
                                               false))
                                    si_flush_save();
                                ry += row_h;
                                if (toggle_row("##si_skip_visual", "Skip cosmetic extras",
                                               "Transparency, ZIndex, LayoutOrder, border size and similar",
                                               &si_cfg.skipVisualExtras, ry, false))
                                    si_flush_save();
                                ry += row_h;
                                si_multiline_row("##si_ignore_names", "Ignore instance names",
                                                 "Exact instance.Name matches, comma or newline separated",
                                                 si_ignore_names, sizeof(si_ignore_names), si_cfg.ignoreNames, ry,
                                                 false);
                                ry += ml_row_h;
                                si_multiline_row("##si_ignore_classes", "Ignore classes",
                                                 "Exact ClassName matches (whole subtrees skipped)", si_ignore_classes,
                                                 sizeof(si_ignore_classes), si_cfg.ignoreClasses, ry, false);
                                ry += ml_row_h;
                                si_multiline_row("##si_skip_props", "Extra skipped properties",
                                                 "Exact property names to omit, comma or newline separated",
                                                 si_skip_props, sizeof(si_skip_props), si_cfg.skipProperties, ry, true);
                                y = top + card_h;
                            }

                            {
                                const float top = y;
                                const float card_h = 5.0f * row_h + 8.0f * scale;
                                card(card_h);
                                float ry = top + 4.0f * scale;
                                si_slider_row("##si_chunk_max", "Frame budget max",
                                              "Maximum Lua time per frame while saving (ms)", &si_cfg.chunkMaxMs, 8,
                                              200, "%d ms", ry, false);
                                ry += row_h;
                                si_slider_row("##si_chunk_step", "Budget ramp",
                                              "Milliseconds added each chunk until the cap", &si_cfg.chunkStepMs, 0, 20,
                                              "%d ms", ry, false);
                                ry += row_h;
                                si_slider_row("##si_chunk_start", "Initial budget", "First chunk time budget (ms)",
                                              &si_cfg.chunkStartMs, 4, 80, "%d ms", ry, false);
                                ry += row_h;
                                si_slider_row("##si_timeout", "Slow-instance timeout",
                                              "Skip an instance taking longer than this (ms)",
                                              &si_cfg.instanceTimeoutMs, 100, 10000, "%d ms", ry, false);
                                ry += row_h;
                                if (toggle_row("##si_progress_window", "Progress window",
                                               "Show the floating ORION SAVE INSTANCE window with cancel button",
                                               &si_cfg.showProgressWindow, ry, true))
                                    si_flush_save();
                                y = top + card_h;
                            }

                            y += 10.0f * scale;
                            sdl->AddText(
                                ImVec2(x + 2.0f * scale, y), kTextMuted,
                                "Settings persist in saveinstance.json next to tabs.json and apply to the next save.");
                            y += GetFontSize() + 6.0f * scale;

                            if (si_dirty &&
                                std::chrono::steady_clock::now() - si_dirty_since >= std::chrono::milliseconds(400))
                                si_flush_save();
                        }
                    }

                    if (settings_section == 3)
                    {
                        section_label("AUTO-EXEC MANAGER");
                        {
                            const auto self_info = Instances::GetSelf();
                            const auto ae_scripts = AutoExec::ListScripts(self_info.placeId);
                            const float ae_row_h = 34.0f * scale;
                            const float hdr_h = 40.0f * scale;
                            const int item_count = static_cast<int>(ae_scripts.size());
                            const float total_h =
                                hdr_h + (item_count > 0 ? item_count * ae_row_h : ae_row_h) + 8.0f * scale;
                            const float top = y;
                            card(total_h);

                            float ry = top + 4.0f * scale;
                            const float ab_h = 24.0f * scale;
                            const float ab_y = ry + (hdr_h - ab_h) * 0.5f;
                            sdl->AddText(ImVec2(x + card_pad, ry + (hdr_h - GetFontSize()) * 0.5f), kTextSecondary,
                                         "Global & per-PlaceId scripts");

                            const bool has_tab = active_tab >= 0 && active_tab < static_cast<int>(editor_tabs.size());
                            const float save_game_w = 128.0f * scale;
                            const float save_glob_w = 114.0f * scale;
                            float ax = x + w - card_pad;
                            ax -= save_game_w;
                            SetCursorScreenPos(ImVec2(ax, ab_y));
                            if (browser_button("##ae_save_game", "+ Save (This Game)", save_game_w, ab_h, false,
                                               has_tab && self_info.placeId != 0))
                            {
                                if (AutoExec::SaveScript(editor_tabs[active_tab].name,
                                                         editor_tabs[active_tab].editor.GetText(), self_info.placeId))
                                    queue_toast("AutoExec", "Saved to autoexec/" + std::to_string(self_info.placeId));
                            }
                            ax -= 5.0f * scale + save_glob_w;
                            SetCursorScreenPos(ImVec2(ax, ab_y));
                            if (browser_button("##ae_save_global", "+ Save (Global)", save_glob_w, ab_h, true, has_tab))
                            {
                                if (AutoExec::SaveScript(editor_tabs[active_tab].name,
                                                         editor_tabs[active_tab].editor.GetText(), 0))
                                    queue_toast("AutoExec", "Saved to global autoexec");
                            }
                            sep(ry + hdr_h);
                            ry += hdr_h;

                            if (ae_scripts.empty())
                            {
                                sdl->AddText(ImVec2(x + card_pad, ry + (ae_row_h - GetFontSize()) * 0.5f), kTextMuted,
                                             "No scripts in autoexec folder yet.");
                            }
                            else
                            {
                                for (int i = 0; i < item_count; ++i)
                                {
                                    const auto& sc = ae_scripts[i];
                                    char tag[32];
                                    if (sc.placeId == 0)
                                        snprintf(tag, sizeof(tag), "GLOBAL");
                                    else
                                        snprintf(tag, sizeof(tag), "%llu", static_cast<unsigned long long>(sc.placeId));

                                    const ImVec2 tag_sz = CalcTextSize(tag);
                                    const float tag_w = tag_sz.x + 10.0f * scale;
                                    const float tag_h = 16.0f * scale;
                                    const ImVec2 tp(x + card_pad, ry + (ae_row_h - tag_h) * 0.5f);
                                    sdl->AddRectFilled(tp, ImVec2(tp.x + tag_w, tp.y + tag_h),
                                                       sc.placeId == 0 ? kBgActive
                                                                       : IM_COL32(28, 42, 62, 255),
                                                       3.0f * scale);
                                    sdl->AddText(ImVec2(tp.x + 5.0f * scale, tp.y + (tag_h - tag_sz.y) * 0.5f),
                                                 kTextSecondary, tag);

                                    sdl->AddText(
                                        ImVec2(tp.x + tag_w + 8.0f * scale, ry + (ae_row_h - GetFontSize()) * 0.5f),
                                        sc.enabled ? kTextPrimary : kTextMuted, sc.name.c_str());

                                    const float eb_h = 22.0f * scale;
                                    const float eb_y = ry + (ae_row_h - eb_h) * 0.5f;
                                    const float tog_w = 62.0f * scale;
                                    const float open_w = 48.0f * scale;
                                    float ex = x + w - card_pad - tog_w;

                                    char tog_id[48];
                                    char open_id[48];
                                    snprintf(tog_id, sizeof(tog_id), "##ae_tog_%d", i);
                                    snprintf(open_id, sizeof(open_id), "##ae_open_%d", i);

                                    SetCursorScreenPos(ImVec2(ex, eb_y));
                                    if (browser_button(tog_id, sc.enabled ? "Enabled" : "Off", tog_w, eb_h, sc.enabled))
                                        AutoExec::SetScriptEnabled(sc.fullPath, !sc.enabled);

                                    ex -= 5.0f * scale + open_w;
                                    SetCursorScreenPos(ImVec2(ex, eb_y));
                                    if (browser_button(open_id, "Open", open_w, eb_h, false))
                                    {
                                        std::string src;
                                        if (AutoExec::ReadScript(sc.fullPath, src))
                                        {
                                            add_tab(sc.name, src);
                                            active_view = 0;
                                        }
                                    }

                                    if (i + 1 < item_count)
                                        sep(ry + ae_row_h);
                                    ry += ae_row_h;
                                }
                            }

                            y = top + total_h;
                        }
                    }

                    if (settings_section == 4)
                    {
                        section_label("LIBRARIES");
                        {
                            const int rows = 2;
                            const float top = y;
                            card(rows * row_h + 8.0f * scale);
                            float ry = top + 4.0f * scale;

                            bool oth = FeatureGates::OthEnabled();
                            if (toggle_row("##set_oth", "OTH library",
                                           "Applies next inject / teleport; hookfunction stays enabled", &oth, ry,
                                           false))
                                FeatureGates::SetOthEnabled(oth);
                            ry += row_h;

                            bool raknet = FeatureGates::RaknetEnabled();
                            if (toggle_row("##set_raknet", "RakNet library",
                                           "Applies next inject / teleport; packet hooks stay off when disabled",
                                           &raknet, ry, true))
                                FeatureGates::SetRaknetEnabled(raknet);

                            y = top + rows * row_h + 8.0f * scale;
                        }
                    }

                    if (settings_section == 5)
                    {
                        section_label("EMULATOR");
                        const orion::emu_api::Api* emu_api = EmuBridge::Api();
                        if (emu_api)
                        {
                            static char emu_status[4096] = {};
                            const int emu_status_len =
                                emu_api->status ? emu_api->status(emu_status, sizeof(emu_status)) : 0;
                            emu_status[sizeof(emu_status) - 1] = '\0';

                            int flag_count = 0;
                            for (uint32_t i = 0; i < emu_api->flag_count; ++i)
                                if (emu_api->flags[i].name)
                                    ++flag_count;

                            const float header_h = 64.0f * scale;
                            const float flag_h = 48.0f * scale;
                            const float control_row_h = 52.0f * scale;
                            const float wrap_w = w - card_pad * 2.0f;
                            const ImVec2 status_sz = emu_status_len > 0
                                                         ? CalcTextSize(emu_status, nullptr, false, wrap_w)
                                                         : ImVec2(0.0f, 0.0f);
                            const float status_block = emu_status_len > 0 ? status_sz.y + 14.0f * scale : 0.0f;
                            const float card_h =
                                header_h + flag_count * flag_h + control_row_h * 2.0f + status_block + 8.0f * scale;

                            const float top = y;
                            card(card_h);
                            float ry = top + 4.0f * scale;

                            sdl->AddText(ImVec2(x + card_pad, ry + 12.0f * scale), kTextPrimary, "Emulator");
                            sdl->AddText(ImVec2(x + card_pad, ry + 33.0f * scale), kTextMuted,
                                         emu_api->build ? emu_api->build : "attached");
                            {
                                const char* badge = "Attached";
                                const ImVec2 bs = CalcTextSize(badge);
                                const float bw = bs.x + 32.0f * scale;
                                const float bh = 24.0f * scale;
                                const float bx = x + w - card_pad - bw;
                                const float by = ry + (header_h - bh) * 0.5f;
                                sdl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(26, 44, 34, 255),
                                                   bh * 0.5f);
                                sdl->AddRect(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(58, 108, 74, 255),
                                             bh * 0.5f);
                                sdl->AddCircleFilled(ImVec2(bx + 13.0f * scale, by + bh * 0.5f), 3.0f * scale, kGreen);
                                sdl->AddText(ImVec2(bx + 22.0f * scale, by + (bh - bs.y) * 0.5f),
                                             IM_COL32(150, 222, 174, 255), badge);
                            }
                            ry += header_h;
                            sep(ry);

                            for (uint32_t i = 0; i < emu_api->flag_count; ++i)
                            {
                                const orion::emu_api::FlagInfo& flag = emu_api->flags[i];
                                if (!flag.name)
                                    continue;
                                PushID(flag.name);
                                bool on = emu_api->flag_get(flag.name) > 0;
                                SetCursorScreenPos(
                                    ImVec2(x + w - card_pad - toggle_w, ry + (flag_h - toggle_h) * 0.5f));
                                const bool changed = draw_toggle("##emu_flag", &on, scale);
                                const bool hovered = IsItemHovered();
                                PopID();
                                if (changed)
                                    emu_api->flag_set(flag.name, on ? 1 : 0);

                                const float ty = ry + (flag_h - GetFontSize()) * 0.5f;
                                sdl->AddText(ImVec2(x + card_pad, ty), kTextPrimary, flag.name);
                                if (flag.effect == orion::emu_api::Effect::NextAttach)
                                {
                                    const float name_w = CalcTextSize(flag.name).x;
                                    sdl->AddText(ImVec2(x + card_pad + name_w + 8.0f * scale, ty + 2.0f * scale),
                                                 kTextMuted, "next launch");
                                }
                                if (hovered && flag.note && flag.note[0])
                                    show_tip("%s", flag.note);
                                ry += flag_h;
                                sep(ry);
                            }

                            {
                                const char* close_label = "Close console";
                                const char* open_label = "Open console";
                                const float close_w = chip_btn_width(close_label, scale);
                                const float open_w = chip_btn_width(open_label, scale);
                                const float by = ry + (control_row_h - chip_h) * 0.5f;
                                SetCursorScreenPos(ImVec2(x + w - card_pad - close_w, by));
                                if (chip_btn("##emu_console_close", close_label, scale))
                                    emu_api->console(0);
                                SetCursorScreenPos(ImVec2(x + w - card_pad - close_w - 8.0f * scale - open_w, by));
                                if (chip_btn("##emu_console_open", open_label, scale))
                                    emu_api->console(1);
                                sdl->AddText(ImVec2(x + card_pad, ry + (control_row_h - GetFontSize()) * 0.5f),
                                             kTextSecondary, "Console");
                                ry += control_row_h;
                                sep(ry);
                            }

                            {
                                static char hwid_profile[256] = {};
                                const float apply_w = chip_btn_width("Apply", scale);
                                const float field_x = x + card_pad;
                                const float field_w = w - card_pad * 2.0f - apply_w - 10.0f * scale;
                                const float field_y = ry + (control_row_h - chip_h) * 0.5f;
                                SetCursorScreenPos(ImVec2(field_x, field_y));
                                PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f * scale);
                                PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f * scale, 6.0f * scale));
                                PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.051f, 0.078f, 0.129f, 1.0f));
                                PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.071f, 0.110f, 0.169f, 1.0f));
                                PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.094f, 0.141f, 0.212f, 1.0f));
                                SetNextItemWidth(field_w);
                                InputTextWithHint("##hwid_profile", "HWID profile", hwid_profile, sizeof(hwid_profile));
                                PopStyleColor(3);
                                PopStyleVar(2);
                                SetCursorScreenPos(ImVec2(field_x + field_w + 10.0f * scale, field_y));
                                if (chip_btn("##emu_apply", "Apply", scale, true) && hwid_profile[0])
                                    emu_api->seed_set(hwid_profile);
                                ry += control_row_h;
                            }

                            if (emu_status_len > 0)
                            {
                                sep(ry);
                                sdl->AddText(GetFont(), GetFontSize(), ImVec2(x + card_pad, ry + 12.0f * scale),
                                             kTextMuted, emu_status, nullptr, wrap_w);
                                ry += status_block;
                            }

                            y = top + card_h;
                        }
                        else
                        {
                            const float top = y;
                            card(66.0f * scale);
                            sdl->AddText(ImVec2(x + card_pad, top + 19.0f * scale), kTextPrimary, "Emulator");
                            sdl->AddText(ImVec2(x + card_pad, top + 40.0f * scale), kTextMuted,
                                         "Emulator not attached");
                            y = top + 66.0f * scale;
                        }
                    }

                    if (settings_section == 6)
                    {
                        section_label("UPDATES");
                        {
                            const int rows = 3;
                            const float top = y;
                            card(rows * row_h + 8.0f * scale);
                            float ry = top + 4.0f * scale;

                            bool auto_update = FeatureGates::AutoUpdateEnabled();
                            if (toggle_row("##set_autoupdate", "Auto-update",
                                           "Automatically download new builds on startup", &auto_update, ry, false))
                            {
                                FeatureGates::SetAutoUpdateEnabled(auto_update);
                                if (auto_update && Updater::IsUpdateAvailable() && !Updater::IsUpdating())
                                    Updater::TriggerUpdate();
                            }
                            ry += row_h;

                            const bool update_avail = Updater::IsUpdateAvailable();
                            const bool updating = Updater::IsUpdating();
                            const std::string upd_msg = Updater::GetStatusMessage();
                            const char* action = updating ? "Updating..." : (update_avail ? "Update" : "Check");
                            const float action_w = chip_btn_width(action, scale);
                            SetCursorScreenPos(ImVec2(x + w - card_pad - action_w, ry + (row_h - chip_h) * 0.5f));
                            if (chip_btn("##set_update", action, scale, update_avail, false, !updating))
                            {
                                if (update_avail)
                                    Updater::TriggerUpdate();
                                else
                                    Updater::TriggerUpdate(false);
                            }
                            row_text("Module update", upd_msg.empty() ? "Up to date" : upd_msg.c_str(), ry);
                            sep(ry + row_h);
                            ry += row_h;

                            const float unload_w = chip_btn_width("Unload", scale);
                            SetCursorScreenPos(ImVec2(x + w - card_pad - unload_w, ry + (row_h - chip_h) * 0.5f));
                            if (chip_btn("##set_unload", "Unload", scale, false, true))
                                exit(0);
                            row_text("Unload module", "Detach and exit process", ry);

                            y = top + rows * row_h + 8.0f * scale;
                        }
                    }

                    if (settings_section == 7)
                    {
                        section_label("BLOCKLIST");
                        {
                            static char blocklist_filter[128] = {};

                            const float info_h = 64.0f * scale;
                            const float top = y;
                            card(info_h);
                            sdl->AddText(ImVec2(x + card_pad, top + 14.0f * scale), kTextPrimary, "API blocklist");
                            sdl->AddText(ImVec2(x + card_pad, top + 35.0f * scale), kTextMuted,
                                         "Toggle what executor scripts are blocked from using. Changes apply "
                                         "immediately and persist in blocklist.json.");
                            y = top + info_h + 8.0f * scale;

                            {
                                const float search_h = 38.0f * scale;
                                SetCursorScreenPos(ImVec2(x, y));
                                PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f * scale);
                                PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f * scale, 8.0f * scale));
                                PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.051f, 0.078f, 0.129f, 1.0f));
                                PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.071f, 0.110f, 0.169f, 1.0f));
                                PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.094f, 0.141f, 0.212f, 1.0f));
                                PushStyleColor(ImGuiCol_Text, ImVec4(0.941f, 0.945f, 0.957f, 1.0f));
                                PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0.424f, 0.486f, 0.580f, 1.0f));
                                SetNextItemWidth(w);
                                InputTextWithHint("##blocklist_search", "Search functions and services...",
                                                  blocklist_filter, sizeof(blocklist_filter));
                                PopStyleColor(5);
                                PopStyleVar(2);
                                y += search_h + 8.0f * scale;
                            }

                            const auto draw_group =
                                [&](const char* title, const std::vector<const char*>& names, bool services)
                            {
                                if (names.empty())
                                    return;
                                const float compact_row_h = 32.0f * scale;
                                const float group_head_h = 42.0f * scale;

                                std::vector<std::pair<size_t, const char*>> shown;
                                for (size_t i = 0; i < names.size(); ++i)
                                    if (contains_icase(std::string(names[i]), blocklist_filter))
                                        shown.push_back({i, names[i]});

                                const float group_top = y;
                                if (shown.empty())
                                {
                                    const float empty_h = group_head_h + 34.0f * scale;
                                    card(empty_h);
                                    char heading[96];
                                    snprintf(heading, sizeof(heading), "%s  (0 matches)", title);
                                    sdl->AddText(ImVec2(x + card_pad, group_top + 13.0f * scale), kTextPrimary,
                                                 heading);
                                    sdl->AddText(ImVec2(x + card_pad, group_top + group_head_h + 4.0f * scale),
                                                 kTextMuted, "No matches");
                                    y = group_top + empty_h + 8.0f * scale;
                                    return;
                                }

                                int active = 0;
                                for (const auto& entry : shown)
                                {
                                    const bool blocked = services ? BlockList::IsServiceBlocked(entry.second)
                                                                  : BlockList::IsFunctionBlocked(entry.second);
                                    if (blocked)
                                        ++active;
                                }

                                char heading[160];
                                if (blocklist_filter[0])
                                    snprintf(heading, sizeof(heading), "%s  (%d/%zu blocked, %zu shown)", title, active,
                                             shown.size(), names.size());
                                else
                                    snprintf(heading, sizeof(heading), "%s  (%d/%zu blocked)", title, active,
                                             names.size());
                                const float group_h = group_head_h + shown.size() * compact_row_h + 6.0f * scale;
                                card(group_h);
                                sdl->AddText(ImVec2(x + card_pad, group_top + 13.0f * scale), kTextPrimary, heading);

                                float gy = group_top + group_head_h;
                                for (size_t row = 0; row < shown.size(); ++row)
                                {
                                    const size_t original_index = shown[row].first;
                                    const char* name = shown[row].second;
                                    bool blocked = services ? BlockList::IsServiceBlocked(name)
                                                            : BlockList::IsFunctionBlocked(name);
                                    char id[64];
                                    snprintf(id, sizeof(id), "##blk_%s_%zu", services ? "svc" : "fn", original_index);
                                    SetCursorScreenPos(
                                        ImVec2(x + w - card_pad - toggle_w, gy + (compact_row_h - toggle_h) * 0.5f));
                                    if (draw_toggle(id, &blocked, scale))
                                    {
                                        if (services)
                                            BlockList::SetServiceBlocked(name, blocked);
                                        else
                                            BlockList::SetFunctionBlocked(name, blocked);
                                    }
                                    sdl->AddText(ImVec2(x + card_pad, gy + (compact_row_h - GetFontSize()) * 0.5f),
                                                 blocked ? kTextPrimary : kTextMuted, name);
                                    if (row + 1 < shown.size())
                                        sep(gy + compact_row_h);
                                    gy += compact_row_h;
                                }
                                y = group_top + group_h + 8.0f * scale;
                            };

                            draw_group("SERVICES", BlockList::Services(), true);
                            draw_group("FUNCTIONS", BlockList::Functions(), false);
                        }
                    }

                    y += 24.0f * scale;
                    SetCursorScreenPos(ImVec2(s_org.x, y));
                    Dummy(ImVec2(1.0f, 1.0f));
                }
                EndChild();
                PopStyleVar();
            }
            else if (view == 4)
            {
                const float bar_pad = 14.0f * scale;
                const float bar_h = 46.0f * scale;
                const float btn_h = 26.0f * scale;
                const float ctrl_y = m_org.y + (bar_h - btn_h) * 0.5f;
                const auto instances = Instances::GetInstances();
                const size_t connected_count = instances.size();
                const size_t batch_count = Instances::BatchCount();
                if (batch_count == 0)
                    instances_batch_offset = 0;
                else if (instances_batch_offset >= batch_count)
                    instances_batch_offset = batch_count - 1;

                Instances::DispatchBatch selected_batch;
                const bool has_batch =
                    batch_count > 0 && Instances::GetBatchFromLatest(instances_batch_offset, selected_batch);

                ImFont* ibold = GetIO().Fonts->Fonts.Size > 2 ? GetIO().Fonts->Fonts[2] : GetFont();
                const float ititle_sz = ibold->FontSize;
                mdl->AddText(ibold, ititle_sz, ImVec2(m_org.x + bar_pad, m_org.y + (bar_h - ititle_sz) * 0.5f),
                             kTextPrimary, "Instances");
                const float ititle_w = ibold->CalcTextSizeA(ititle_sz, FLT_MAX, 0.0f, "Instances").x;
                const float idot_x = m_org.x + bar_pad + ititle_w + 14.0f * scale;
                mdl->AddCircleFilled(ImVec2(idot_x, m_org.y + bar_h * 0.5f), 2.8f * scale,
                                     connected_count > 1 ? kGreen : kTextMuted);
                char conn_label[64];
                snprintf(conn_label, sizeof(conn_label), "%zu connected", connected_count);
                mdl->AddText(ImVec2(idot_x + 8.0f * scale, m_org.y + (bar_h - GetFontSize()) * 0.5f),
                             connected_count > 1 ? kTextPrimary : kTextSecondary, conn_label);

                float rx = m_org.x + main_w - bar_pad;
                const auto self_inst = Instances::GetSelf();
                if (connected_count > 1 && self_inst.placeId != 0 && !self_inst.jobId.empty())
                {
                    const float join_w = 114.0f * scale;
                    rx -= join_w;
                    SetCursorScreenPos(ImVec2(rx, ctrl_y));
                    if (browser_button("##inst_join_same", "Join Same Server", join_w, btn_h, true))
                    {
                        std::vector<std::string> others;
                        for (const auto& info : instances)
                        {
                            if (!info.isSelf)
                                others.push_back(info.id);
                        }
                        if (!others.empty())
                        {
                            const std::string tpLua = "game:GetService('TeleportService'):TeleportToPlaceInstance(" +
                                                      std::to_string(self_inst.placeId) + ", '" + self_inst.jobId +
                                                      "')";
                            Instances::DispatchScriptToTargets(tpLua, others);
                            queue_toast("Instances", "Teleporting other instances to this server");
                        }
                    }
                    rx -= 6.0f * scale;
                }
                if (has_batch)
                {
                    const float copy_w = 78.0f * scale;
                    rx -= copy_w;
                    SetCursorScreenPos(ImVec2(rx, ctrl_y));
                    if (browser_button("##inst_copy_logs", "Copy logs", copy_w, btn_h, false))
                    {
                        std::string out;
                        char line[256];
                        const char* mode_text = dispatch_mode_label(selected_batch.mode);
                        snprintf(line, sizeof(line), "Batch #%llu (%s) - %u target(s)\n",
                                 static_cast<unsigned long long>(selected_batch.batchId), mode_text,
                                 selected_batch.targetCount);
                        out += line;
                        for (const auto& run : selected_batch.instances)
                        {
                            snprintf(line, sizeof(line), "Instance %d%s [PID %lu]: %s - %s\n",
                                     run.ordinal > 0 ? run.ordinal : 0, run.isSelf ? " (this instance)" : "",
                                     static_cast<unsigned long>(run.pid), Instances::RunStatusLabel(run.status),
                                     run.message.c_str());
                            out += line;
                            for (const auto& entry : run.logs)
                            {
                                out += "    ";
                                if (!entry.timestamp.empty())
                                {
                                    out += "[";
                                    out += entry.timestamp;
                                    out += "] ";
                                }
                                out += entry.message;
                                out += "\n";
                            }
                        }
                        SetClipboardText(out.c_str());
                    }
                    rx -= 4.0f * scale;

                    const float nav_w = 24.0f * scale;
                    rx -= nav_w;
                    SetCursorScreenPos(ImVec2(rx, ctrl_y));
                    if (browser_button("##inst_newer", ">", nav_w, btn_h, false, instances_batch_offset > 0))
                        --instances_batch_offset;
                    rx -= 3.0f * scale;

                    rx -= nav_w;
                    SetCursorScreenPos(ImVec2(rx, ctrl_y));
                    if (browser_button("##inst_older", "<", nav_w, btn_h, false,
                                       instances_batch_offset + 1 < batch_count))
                        ++instances_batch_offset;
                    rx -= 8.0f * scale;

                    char batch_label[64];
                    snprintf(batch_label, sizeof(batch_label), "Batch %zu/%zu", batch_count - instances_batch_offset,
                             batch_count);
                    const float batch_label_w = CalcTextSize(batch_label).x;
                    if (rx - batch_label_w > m_org.x + bar_pad + ititle_w + 130.0f * scale)
                    {
                        mdl->AddText(ImVec2(rx - batch_label_w, m_org.y + (bar_h - GetFontSize()) * 0.5f),
                                     kTextSecondary, batch_label);
                    }
                }

                mdl->AddLine(ImVec2(m_org.x, m_org.y + bar_h), ImVec2(m_org.x + main_w, m_org.y + bar_h), kBorder,
                             1.0f);

                SetCursorScreenPos(ImVec2(m_org.x, m_org.y + bar_h));
                PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * scale, 10.0f * scale));
                PushStyleVar(ImGuiStyleVar_ScrollbarSize, 10.0f * scale);
                PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(0.137f, 0.196f, 0.278f, 1.0f));
                PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ImVec4(0.188f, 0.263f, 0.369f, 1.0f));
                if (BeginChild("##instances_scroll", ImVec2(main_w, body_h - bar_h), false,
                               ImGuiWindowFlags_AlwaysUseWindowPadding))
                {
                    ImDrawList* cdl = GetWindowDrawList();
                    const float avail_w = GetContentRegionAvail().x;
                    auto run_status_color = [](Instances::RunStatus status) -> ImU32
                    {
                        switch (status)
                        {
                        case Instances::RunStatus::Success:
                            return IM_COL32(110, 220, 145, 255);
                        case Instances::RunStatus::Failed:
                            return IM_COL32(248, 81, 73, 255);
                        case Instances::RunStatus::Queued:
                            return IM_COL32(240, 190, 110, 255);
                        case Instances::RunStatus::Running:
                        case Instances::RunStatus::Sending:
                            return kTextSecondary;
                        case Instances::RunStatus::Pending:
                        default:
                            return kTextMuted;
                        }
                    };

                    TextDisabled("CONNECTED INSTANCES (click row to toggle selection for Selected mode)");
                    Spacing();
                    if (instances.empty())
                    {
                        TextDisabled("No instances registered.");
                    }
                    else
                    {
                        for (const auto& info : instances)
                        {
                            const ImVec2 rp = GetCursorScreenPos();
                            const float row_h = 34.0f * scale;
                            const ImVec2 re(rp.x + avail_w, rp.y + row_h);
                            const bool is_selected = g_selected_instance_ids.count(info.id) > 0;

                            char row_id[96];
                            snprintf(row_id, sizeof(row_id), "##inst_row_%s", info.id.c_str());
                            SetCursorScreenPos(rp);
                            if (InvisibleButton(row_id, ImVec2(avail_w, row_h)))
                            {
                                if (is_selected)
                                    g_selected_instance_ids.erase(info.id);
                                else
                                    g_selected_instance_ids.insert(info.id);
                            }
                            const bool row_hov = IsItemHovered();

                            cdl->AddRectFilled(rp, re, row_hov ? kBgHover : kCardBg, 5.0f * scale);
                            cdl->AddRect(rp, re, is_selected ? kGreen : (info.isSelf ? kBorderStrong : kBorder),
                                         5.0f * scale);

                            const float cb_sz = 14.0f * scale;
                            const ImVec2 cb_p(rp.x + 10.0f * scale, rp.y + (row_h - cb_sz) * 0.5f);
                            cdl->AddRectFilled(cb_p, ImVec2(cb_p.x + cb_sz, cb_p.y + cb_sz),
                                               is_selected ? kGreen : kInputBg, 3.0f * scale);
                            cdl->AddRect(cb_p, ImVec2(cb_p.x + cb_sz, cb_p.y + cb_sz),
                                         is_selected ? kGreen : kBorderStrong, 3.0f * scale);
                            if (is_selected)
                            {
                                cdl->AddLine(ImVec2(cb_p.x + 3.0f * scale, cb_p.y + cb_sz * 0.52f),
                                             ImVec2(cb_p.x + cb_sz * 0.44f, cb_p.y + cb_sz - 3.0f * scale),
                                             IM_COL32(255, 255, 255, 255), 1.6f * scale);
                                cdl->AddLine(ImVec2(cb_p.x + cb_sz * 0.44f, cb_p.y + cb_sz - 3.0f * scale),
                                             ImVec2(cb_p.x + cb_sz - 2.5f * scale, cb_p.y + 3.0f * scale),
                                             IM_COL32(255, 255, 255, 255), 1.6f * scale);
                            }

                            cdl->AddCircleFilled(ImVec2(cb_p.x + cb_sz + 10.0f * scale, rp.y + row_h * 0.5f),
                                                 3.0f * scale, kGreen);

                            char title[128];
                            if (!info.username.empty())
                                snprintf(title, sizeof(title), "Instance %d  \xC2\xB7  %s", info.ordinal,
                                         info.username.c_str());
                            else
                                snprintf(title, sizeof(title), "Instance %d", info.ordinal);

                            const float title_x = cb_p.x + cb_sz + 19.0f * scale;
                            cdl->AddText(ImVec2(title_x, rp.y + (row_h - GetFontSize()) * 0.5f), kTextPrimary, title);
                            float meta_x = title_x + CalcTextSize(title).x + 8.0f * scale;
                            if (info.isSelf)
                            {
                                const char* self_tag = "THIS";
                                const ImVec2 tag_sz = CalcTextSize(self_tag);
                                const float tag_w = tag_sz.x + 10.0f * scale;
                                const float tag_h = 16.0f * scale;
                                const ImVec2 tp(meta_x, rp.y + (row_h - tag_h) * 0.5f);
                                cdl->AddRectFilled(tp, ImVec2(tp.x + tag_w, tp.y + tag_h), kBgActive,
                                                   3.0f * scale);
                                cdl->AddText(ImVec2(tp.x + 5.0f * scale, tp.y + (tag_h - tag_sz.y) * 0.5f),
                                             kTextSecondary, self_tag);
                                meta_x += tag_w + 6.0f * scale;
                            }
                            char meta_right[160];
                            if (info.placeId != 0)
                            {
                                snprintf(meta_right, sizeof(meta_right), "Place %llu  \xC2\xB7  PID %lu  \xC2\xB7  :%u",
                                         static_cast<unsigned long long>(info.placeId),
                                         static_cast<unsigned long>(info.pid), static_cast<unsigned>(info.port));
                            }
                            else
                            {
                                snprintf(meta_right, sizeof(meta_right), "PID %lu  \xC2\xB7  %s:%u",
                                         static_cast<unsigned long>(info.pid), ModuleInfo::CommHost,
                                         static_cast<unsigned>(info.port));
                            }
                            const float right_w = CalcTextSize(meta_right).x;
                            if (meta_x + right_w + 12.0f * scale < re.x)
                            {
                                cdl->AddText(
                                    ImVec2(re.x - 10.0f * scale - right_w, rp.y + (row_h - GetFontSize()) * 0.5f),
                                    kTextSecondary, meta_right);
                            }
                            SetCursorScreenPos(ImVec2(rp.x, rp.y + row_h + 5.0f * scale));
                        }
                    }

                    Spacing();
                    TextDisabled("EXECUTION RESULTS");
                    Spacing();
                    if (!has_batch)
                    {
                        TextDisabled("No execution requests yet. Use Execute or Execute All in the editor.");
                    }
                    else
                    {
                        const char* mode_text = dispatch_mode_label(selected_batch.mode);
                        char summary[192];
                        if (selected_batch.finished())
                        {
                            snprintf(summary, sizeof(summary),
                                     "Batch #%llu  \xC2\xB7  %s  \xC2\xB7  %u target(s)  "
                                     "\xC2\xB7  %zu bytes  \xC2\xB7  finished in %llu ms",
                                     static_cast<unsigned long long>(selected_batch.batchId), mode_text,
                                     selected_batch.targetCount, selected_batch.payloadBytes,
                                     static_cast<unsigned long long>(
                                         selected_batch.finishedMs >= selected_batch.startedMs
                                             ? selected_batch.finishedMs - selected_batch.startedMs
                                             : 0));
                        }
                        else
                        {
                            snprintf(summary, sizeof(summary),
                                     "Batch #%llu  \xC2\xB7  %s  \xC2\xB7  %u target(s)  \xC2\xB7  %zu bytes  "
                                     "\xC2\xB7  in progress",
                                     static_cast<unsigned long long>(selected_batch.batchId), mode_text,
                                     selected_batch.targetCount, selected_batch.payloadBytes);
                        }
                        PushStyleColor(ImGuiCol_Text, ImVec4(0.659f, 0.718f, 0.800f, 1.0f));
                        TextWrapped("%s", summary);
                        PopStyleColor();
                        Spacing();

                        if (!selected_batch.instances.empty())
                        {
                            std::string result_line;
                            for (const auto& run : selected_batch.instances)
                            {
                                if (!result_line.empty())
                                    result_line += "   ";
                                char part[96];
                                snprintf(part, sizeof(part), "Instance %d: %s", run.ordinal > 0 ? run.ordinal : 0,
                                         Instances::RunStatusLabel(run.status));
                                result_line += part;
                            }
                            TextWrapped("%s", result_line.c_str());
                            Spacing();
                        }

                        for (size_t idx = 0; idx < selected_batch.instances.size(); ++idx)
                        {
                            const Instances::InstanceRunState& run = selected_batch.instances[idx];
                            const ImU32 status_col = run_status_color(run.status);
                            const ImVec2 hp = GetCursorScreenPos();
                            const float head_h = ImMax(GetFontSize(), ibold->FontSize) + 6.0f * scale;
                            cdl->AddCircleFilled(ImVec2(hp.x + 4.5f * scale, hp.y + head_h * 0.5f), 3.5f * scale,
                                                 status_col);
                            char header[128];
                            snprintf(header, sizeof(header), "Instance %d: %s", run.ordinal > 0 ? run.ordinal : 0,
                                     Instances::RunStatusLabel(run.status));
                            const float head_sz = ibold->FontSize;
                            cdl->AddText(ibold, head_sz, ImVec2(hp.x + 14.0f * scale, hp.y + (head_h - head_sz) * 0.5f),
                                         status_col, header);
                            char run_meta[96];
                            snprintf(run_meta, sizeof(run_meta), "PID %lu%s", static_cast<unsigned long>(run.pid),
                                     run.isSelf ? "  \xC2\xB7  this instance" : "");
                            const float run_meta_w = CalcTextSize(run_meta).x;
                            const float header_w = ibold->CalcTextSizeA(head_sz, FLT_MAX, 0.0f, header).x;
                            if (hp.x + 14.0f * scale + header_w + 12.0f * scale + run_meta_w < hp.x + avail_w)
                            {
                                cdl->AddText(
                                    ImVec2(hp.x + avail_w - run_meta_w, hp.y + (head_h - GetFontSize()) * 0.5f),
                                    kTextSecondary, run_meta);
                            }
                            SetCursorScreenPos(hp);
                            Dummy(ImVec2(avail_w, head_h));

                            Indent(14.0f * scale);
                            const float inner_w = GetContentRegionAvail().x;
                            if (!run.message.empty())
                            {
                                PushStyleColor(ImGuiCol_Text, run.status == Instances::RunStatus::Failed
                                                                  ? ImVec4(0.973f, 0.318f, 0.286f, 1.0f)
                                                                  : ImVec4(0.659f, 0.718f, 0.800f, 1.0f));
                                PushTextWrapPos(GetCursorPosX() + ImMax(120.0f * scale, inner_w));
                                TextWrapped("%s", run.message.c_str());
                                PopTextWrapPos();
                                PopStyleColor();
                            }
                            if (!run.logs.empty())
                            {
                                const float line_h = GetTextLineHeight() + 3.0f * scale;
                                const float log_h =
                                    ImClamp(static_cast<float>(run.logs.size()) * line_h + 12.0f * scale, 30.0f * scale,
                                            112.0f * scale);
                                char log_id[64];
                                snprintf(log_id, sizeof(log_id), "##inst_log_%llu_%zu",
                                         static_cast<unsigned long long>(selected_batch.batchId), idx);
                                PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.035f, 0.059f, 0.098f, 1.0f));
                                PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * scale, 6.0f * scale));
                                if (BeginChild(log_id, ImVec2(ImMax(120.0f * scale, inner_w), log_h), true))
                                {
                                    ImFont* mono = GetIO().Fonts->Fonts.Size > 1 ? GetIO().Fonts->Fonts[1] : nullptr;
                                    if (mono)
                                        PushFont(mono);
                                    for (const auto& entry : run.logs)
                                    {
                                        std::string line = entry.timestamp.empty()
                                                               ? entry.message
                                                               : "[" + entry.timestamp + "] " + entry.message;
                                        PushStyleColor(ImGuiCol_Text, entry.error ? ImVec4(0.973f, 0.318f, 0.286f, 1.0f)
                                                                                  : ImVec4(0.72f, 0.75f, 0.80f, 1.0f));
                                        TextUnformatted(line.c_str());
                                        PopStyleColor();
                                    }
                                    if (mono)
                                        PopFont();
                                }
                                EndChild();
                                PopStyleVar();
                                PopStyleColor();
                            }
                            Unindent(14.0f * scale);
                            Spacing();
                        }
                    }
                }
                EndChild();
                PopStyleColor(3);
                PopStyleVar(2);
            }
            else
            {
                static int browser_filter = 0;
                const float bpad = 14.0f * scale;
                ImDrawList* bdl = GetWindowDrawList();
                const ImVec2 b_org = GetWindowPos();
                const float bar_h = 46.0f * scale;

                const float control_h = 30.0f * scale;
                const float control_y = b_org.y + (bar_h - control_h) * 0.5f;
                const float refresh_sz = control_h;
                const float refresh_x = b_org.x + main_w - bpad - refresh_sz;
                const float search_x = b_org.x + bpad;
                const float search_w = ImMax(120.0f * scale, refresh_x - 8.0f * scale - search_x);
                SetCursorScreenPos(ImVec2(search_x, control_y));
                PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f * scale);
                PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f * scale, 6.0f * scale));
                PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.051f, 0.078f, 0.129f, 1.0f));
                PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.071f, 0.110f, 0.169f, 1.0f));
                PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.094f, 0.141f, 0.212f, 1.0f));
                SetNextItemWidth(search_w);
                const bool submit = InputTextWithHint("##browser_search", "Search ScriptBlox...", browser_query,
                                                      sizeof(browser_query), ImGuiInputTextFlags_EnterReturnsTrue);
                PopStyleColor(3);
                PopStyleVar(2);

                SetCursorScreenPos(ImVec2(refresh_x, control_y));
                const bool refresh_clicked =
                    tile_icon_btn("##browser_refresh", ICON_REFRESH, refresh_sz, scale, "Refresh");

                if (!browser_loaded)
                {
                    browser_loaded = true;
                    browser_scroll_reset = true;
                    browser_start_search(browser_query);
                }
                if (submit)
                {
                    browser_scroll_reset = true;
                    browser_start_search(browser_query);
                }
                else if (refresh_clicked)
                {
                    browser_scroll_reset = true;
                    browser_start_search(browser_query);
                }

                const float filter_row_h = 38.0f * scale;
                const float chip_h = 24.0f * scale;
                const float chip_y = b_org.y + bar_h + (filter_row_h - chip_h) * 0.5f;
                const char* filter_labels[4] = {"All", "Keyless", "Verified", "Key System"};
                float chip_x = b_org.x + bpad;
                for (int f = 0; f < 4; ++f)
                {
                    const ImVec2 label = CalcTextSize(filter_labels[f]);
                    const float chip_w = label.x + 22.0f * scale;
                    SetCursorScreenPos(ImVec2(chip_x, chip_y));
                    char chip_id[32];
                    snprintf(chip_id, sizeof(chip_id), "##browser_filter_%d", f);
                    const bool clicked = InvisibleButton(chip_id, ImVec2(chip_w, chip_h));
                    const bool hovered = IsItemHovered();
                    const bool active = browser_filter == f;
                    const float ct = smooth_value(chip_id, hovered ? 1.0f : 0.0f, 20.0f);
                    bdl->AddRectFilled(ImVec2(chip_x, chip_y), ImVec2(chip_x + chip_w, chip_y + chip_h),
                                       active ? kBgActive
                                              : mix_color(kInputBg, kBgHover, ct),
                                       chip_h * 0.5f);
                    bdl->AddRect(ImVec2(chip_x, chip_y), ImVec2(chip_x + chip_w, chip_y + chip_h),
                                 active ? kBorderStrong : mix_color(kBorder, kBorderStrong, ct),
                                 chip_h * 0.5f);
                    bdl->AddText(ImVec2(chip_x + (chip_w - label.x) * 0.5f, chip_y + (chip_h - label.y) * 0.5f),
                                 active ? kTextPrimary : mix_color(kTextSecondary, kTextPrimary, ct), filter_labels[f]);
                    if (clicked && browser_filter != f)
                    {
                        browser_filter = f;
                        browser_scroll_reset = true;
                        browser_start_search(browser_query);
                    }
                    chip_x += chip_w + 6.0f * scale;
                }

                bdl->AddLine(ImVec2(b_org.x + 1.0f, b_org.y + bar_h - 0.5f),
                             ImVec2(b_org.x + main_w - 1.0f, b_org.y + bar_h - 0.5f), kBorder, 1.0f);
                bdl->AddLine(ImVec2(b_org.x + 1.0f, b_org.y + bar_h + filter_row_h - 0.5f),
                             ImVec2(b_org.x + main_w - 1.0f, b_org.y + bar_h + filter_row_h - 0.5f), kBorder, 1.0f);

                browser_state_t& bstate = browser_state();
                std::vector<browser_script_t> items;
                bool loading = false;
                std::string error;
                int next_page = 1;
                int total_pages = 1;
                {
                    std::lock_guard<std::mutex> lock(bstate.mutex);
                    items = bstate.items;
                    loading = bstate.loading;
                    error = bstate.error;
                    next_page = bstate.next_page;
                    total_pages = bstate.total_pages;
                }

                const float list_top = b_org.y + bar_h + filter_row_h;
                SetCursorScreenPos(ImVec2(b_org.x, list_top));
                PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(bpad, 12.0f * scale));
                PushStyleVar(ImGuiStyleVar_ScrollbarSize, 9.0f * scale);
                BeginChild("##browser_scroll", ImVec2(main_w, body_h - bar_h - filter_row_h), false,
                           ImGuiWindowFlags_AlwaysUseWindowPadding);
                {
                    ImDrawList* ldl = GetWindowDrawList();
                    if (browser_scroll_reset)
                    {
                        SetScrollY(0.0f);
                        browser_scroll_reset = false;
                    }
                    const float avail_w = GetContentRegionAvail().x;

                    auto passes_filter = [&](const browser_script_t& item)
                    {
                        switch (browser_filter)
                        {
                        case 1:
                            return item.keyless;
                        case 2:
                            return item.verified;
                        case 3:
                            return item.key;
                        default:
                            return true;
                        }
                    };

                    std::vector<size_t> visible;
                    visible.reserve(items.size());
                    for (size_t i = 0; i < items.size(); ++i)
                        if (passes_filter(items[i]))
                            visible.push_back(i);

                    if (loading && items.empty())
                    {
                        const int dots = static_cast<int>(GetTime() * 2.0) % 4;
                        std::string text = "Searching";
                        text.append(static_cast<size_t>(dots), '.');
                        TextDisabled("%s", text.c_str());
                    }
                    else if (!error.empty() && items.empty())
                    {
                        PushStyleColor(ImGuiCol_Text, ImVec4(0.925f, 0.439f, 0.408f, 1.0f));
                        TextWrapped("%s", error.c_str());
                        PopStyleColor();
                        Spacing();
                        if (Button("Retry", ImVec2(80.0f * scale, 26.0f * scale)))
                        {
                            browser_scroll_reset = true;
                            browser_start_search(browser_query);
                        }
                    }
                    else if (items.empty())
                    {
                        TextDisabled("No scripts found. Type a query and press Enter.");
                    }
                    else if (visible.empty())
                    {
                        TextDisabled("No scripts match this filter.");
                        Spacing();
                        if (Button("Clear filter", ImVec2(100.0f * scale, 26.0f * scale)))
                        {
                            browser_filter = 0;
                            browser_scroll_reset = true;
                            browser_start_search(browser_query);
                        }
                        if (next_page <= total_pages)
                        {
                            SameLine();
                            if (Button(loading ? "Loading..." : "Load more", ImVec2(100.0f * scale, 26.0f * scale)) &&
                                !loading)
                                browser_start_load_more();
                        }
                    }
                    else
                    {
                        char status[96];
                        snprintf(status, sizeof(status), "%d scripts  ·  ScriptBlox%s",
                                 static_cast<int>(visible.size()), loading ? "  ·  loading..." : "");
                        TextDisabled("%s", status);
                        Spacing();

                        const int cols = avail_w >= 860.0f * scale ? 4 : (avail_w >= 620.0f * scale ? 3 : 2);
                        const float gap = 12.0f * scale;
                        const float tile_w = (avail_w - gap * (cols - 1)) / cols;
                        const float img_pad = 8.0f * scale;
                        const float img_w = tile_w - img_pad * 2.0f;
                        const float img_h = img_w * 0.5625f;
                        const float tile_h = img_h + 94.0f * scale;
                        const float img_round = 5.0f * scale;

                        const ImVec2 grid_origin = GetCursorScreenPos();
                        float row_y = grid_origin.y;
                        for (size_t v = 0; v < visible.size(); v += cols)
                        {
                            for (int c = 0; c < cols && v + c < visible.size(); ++c)
                            {
                                const size_t i = visible[v + c];
                                const browser_script_t& item = items[i];
                                const ImVec2 p(grid_origin.x + c * (tile_w + gap), row_y);
                                const ImVec2 e(p.x + tile_w, p.y + tile_h);
                                const bool hovered = IsMouseHoveringRect(p, e) && IsWindowHovered();

                                ldl->AddRectFilled(p, e, hovered ? kBgHover : kCardBg, 6.0f * scale);
                                ldl->AddRect(p, e, hovered ? kBorderStrong : kBorder, 6.0f * scale);

                                const ImVec2 img_min(p.x + img_pad, p.y + img_pad);
                                const ImVec2 img_max(img_min.x + img_w, img_min.y + img_h);
                                void* srv = nullptr;
                                if (browser_thumb_ready(item.image_url, srv))
                                {
                                    ldl->AddImageRounded(reinterpret_cast<ImTextureID>(srv), img_min, img_max,
                                                         ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), IM_COL32_WHITE,
                                                         img_round);
                                }
                                else
                                {
                                    ldl->AddRectFilled(img_min, img_max, kBgHover, img_round);
                                    ImFont* mark_src =
                                        GetIO().Fonts->Fonts.Size > 2 ? GetIO().Fonts->Fonts[2] : GetFont();
                                    const float mark_sz = 26.0f * scale;
                                    const ImVec2 mark_dims = mark_src->CalcTextSizeA(mark_sz, FLT_MAX, 0.0f, "S");
                                    ldl->AddText(mark_src, mark_sz,
                                                 ImVec2((img_min.x + img_max.x - mark_dims.x) * 0.5f,
                                                        (img_min.y + img_max.y - mark_dims.y) * 0.5f),
                                                 kTextMuted, "S");
                                }

                                float badge_x = img_min.x + 7.0f * scale;
                                const float badge_y = img_max.y - 24.0f * scale;
                                const ImU32 badge_bg = IM_COL32(10, 12, 16, 220);
                                if (item.verified)
                                    badge_x += browser_badge(ldl, ImVec2(badge_x, badge_y), "VERIFIED",
                                                             IM_COL32(126, 222, 152, 255), badge_bg, scale);
                                if (item.keyless)
                                    badge_x += browser_badge(ldl, ImVec2(badge_x, badge_y), "KEYLESS",
                                                             IM_COL32(130, 190, 255, 255), badge_bg, scale);
                                if (item.key)
                                    badge_x += browser_badge(ldl, ImVec2(badge_x, badge_y), "KEY",
                                                             IM_COL32(240, 190, 110, 255), badge_bg, scale);
                                if (item.patched)
                                    badge_x += browser_badge(ldl, ImVec2(badge_x, badge_y), "PATCHED",
                                                             IM_COL32(250, 120, 112, 255), badge_bg, scale);

                                const float text_x = p.x + 12.0f * scale;
                                const float title_y = img_max.y + 8.0f * scale;
                                ldl->PushClipRect(ImVec2(text_x, title_y + 1.0f * scale),
                                                  ImVec2(e.x - 10.0f * scale, title_y + 18.0f * scale), true);
                                ldl->AddText(ImVec2(text_x, title_y), kTextPrimary, item.title.c_str());
                                ldl->PopClipRect();

                                std::string meta = item.game;
                                if (meta.empty())
                                    meta = item.author.empty() ? "" : "@" + item.author;
                                if (!meta.empty())
                                {
                                    ldl->PushClipRect(ImVec2(text_x, title_y + 17.0f * scale),
                                                      ImVec2(e.x - 10.0f * scale, title_y + 34.0f * scale), true);
                                    ldl->AddText(ImVec2(text_x, title_y + 17.0f * scale), kTextSecondary, meta.c_str());
                                    ldl->PopClipRect();
                                }

                                const float footer_y = e.y - 30.0f * scale;
                                const std::string views_text = browser_count_label(item.views) + " views";
                                ldl->AddText(ImVec2(text_x, footer_y + 4.0f * scale), kTextMuted, views_text.c_str());

                                const float btn_h = 22.0f * scale;
                                const float btn_w = 46.0f * scale;
                                const float btn_y = footer_y + 1.0f * scale;
                                const float run_x = e.x - 10.0f * scale - btn_w;
                                const float open_x = run_x - 4.0f * scale - btn_w;
                                const float save_x = open_x - 4.0f * scale - btn_w;

                                char save_id[32];
                                char open_id[32];
                                char run_id[32];
                                snprintf(save_id, sizeof(save_id), "##browser_save_%zu", i);
                                snprintf(open_id, sizeof(open_id), "##browser_open_%zu", i);
                                snprintf(run_id, sizeof(run_id), "##browser_run_%zu", i);

                                SetCursorScreenPos(ImVec2(save_x, btn_y));
                                if (browser_button(save_id, "Save", btn_w, btn_h, false))
                                {
                                    if (item.source.empty())
                                        queue_toast("Script browser", "Script source is empty");
                                    else if (!Shared::workspace_folder.empty())
                                    {
                                        std::string fname = browser_tab_name(item.title);
                                        for (char& ch : fname)
                                        {
                                            if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' ||
                                                ch == '"' || ch == '<' || ch == '>' || ch == '|')
                                                ch = '_';
                                        }
                                        if (fname.size() < 4 || fname.substr(fname.size() - 4) != ".lua")
                                            fname += ".lua";
                                        std::error_code ec;
                                        std::filesystem::create_directories(Shared::workspace_folder, ec);
                                        std::ofstream out(Shared::workspace_folder / fname,
                                                          std::ios::binary | std::ios::trunc);
                                        if (out)
                                        {
                                            out.write(item.source.data(),
                                                      static_cast<std::streamsize>(item.source.size()));
                                            queue_toast("Script browser", "Saved " + fname + " to workspace");
                                        }
                                        else
                                        {
                                            queue_toast("Script browser", "Failed to save script");
                                        }
                                    }
                                }

                                SetCursorScreenPos(ImVec2(open_x, btn_y));
                                if (browser_button(open_id, "Open", btn_w, btn_h, false))
                                {
                                    if (item.source.empty())
                                        queue_toast("Script browser", "Script source is empty");
                                    else
                                    {
                                        add_tab(browser_tab_name(item.title), item.source);
                                        active_view = 0;
                                    }
                                }

                                SetCursorScreenPos(ImVec2(run_x, btn_y));
                                if (browser_button(run_id, "Run", btn_w, btn_h, true))
                                {
                                    if (item.source.empty())
                                        queue_toast("Script browser", "Script source is empty");
                                    else
                                        execute_script(item.source);
                                }
                            }
                            row_y += tile_h + gap;
                        }

                        const bool can_load_more = next_page <= total_pages;
                        SetCursorScreenPos(ImVec2(grid_origin.x, row_y));
                        if (can_load_more)
                        {
                            const float lm_w = 120.0f * scale;
                            const float lm_h = 26.0f * scale;
                            const ImVec2 lm_p(grid_origin.x + (avail_w - lm_w) * 0.5f, row_y + 2.0f * scale);
                            if (loading)
                            {
                                const char* text = "Loading more...";
                                const ImVec2 ts = CalcTextSize(text);
                                ldl->AddText(ImVec2(lm_p.x + (lm_w - ts.x) * 0.5f, lm_p.y + (lm_h - ts.y) * 0.5f),
                                             kTextMuted, text);
                            }
                            else
                            {
                                SetCursorScreenPos(lm_p);
                                if (browser_button("##load_more", "Load more", lm_w, lm_h, false))
                                    browser_start_load_more();
                            }
                            row_y += lm_h + 12.0f * scale;
                        }
                        else
                        {
                            const char* end_text = "You've reached the end";
                            const ImVec2 ts = CalcTextSize(end_text);
                            ldl->AddText(ImVec2(grid_origin.x + (avail_w - ts.x) * 0.5f, row_y + 6.0f * scale),
                                         kTextMuted, end_text);
                            row_y += ts.y + 20.0f * scale;
                        }

                        SetCursorScreenPos(ImVec2(grid_origin.x, row_y));
                        Dummy(ImVec2(1.0f, 1.0f));

                        const float scroll_max = GetScrollMaxY();
                        if (!loading && can_load_more && scroll_max > 0.0f &&
                            GetScrollY() >= scroll_max - 80.0f * scale)
                            browser_start_load_more();
                    }
                }
                EndChild();
                PopStyleVar(2);
            }
        }
        EndChild();

        if (view == 0 && side_t > 0.01f)
        {
            SetCursorScreenPos(ImVec2(body_x + main_w + gap, body_y));
            BeginChild("##sidebar", ImVec2(side_w, body_h), false,
                       ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            push_window_fx(view_ease * side_t, 1.0f, ImVec2(0.0f, 0.0f), ImVec2((1.0f - view_ease) * 10.0f * scale, 0.0f));
            {
                ImDrawList* sdl = GetWindowDrawList();
                const ImVec2 s_org = GetWindowPos();
                const float s_right = s_org.x + side_w;
                static int side_tab = 0;
                static std::filesystem::path selected_file;

                {
                    static const char* labels[3] = {"Files", "Open tabs", "Targets"};
                    static const int icons[3] = {ICON_FOLDER, ICON_FOLDER_CODE, ICON_BRANCH};
                    draw_panel(sdl, s_org, ImVec2(s_right, s_org.y + row), scale);
                    const float seg_pad = 4.0f * scale;
                    const float small_w = 37.0f * scale;
                    const float big_w = side_w - seg_pad * 2.0f - small_w * 2.0f;
                    float sx = s_org.x + seg_pad;
                    for (int i = 0; i < 3; ++i)
                    {
                        char id[24];
                        snprintf(id, sizeof(id), "##side_tab_%d", i);
                        const float t = smooth_value_key(GetID(id) ^ 0x2545F491u, side_tab == i ? 1.0f : 0.0f, 20.0f);
                        const float w = small_w + (big_w - small_w) * t;
                        SetCursorScreenPos(ImVec2(sx, s_org.y));
                        if (InvisibleButton(id, ImVec2(w, row)))
                            side_tab = i;
                        const bool hovered = IsItemHovered();
                        const float hov = smooth_value(id, hovered ? 1.0f : 0.0f, 20.0f);
                        if (hovered && side_tab != i)
                            show_tip("%s", labels[i]);
                        const float mid = s_org.y + row * 0.5f;
                        if (t > 0.01f)
                            sdl->AddRectFilled(ImVec2(sx, s_org.y + seg_pad), ImVec2(sx + w, s_org.y + row - seg_pad),
                                               with_alpha(kBgActive, t), 5.0f * scale);
                        const float lsz = kLabelSize * scale;
                        const float text_w = (label_size(labels[i], lsz).x + 5.0f * scale) * t;
                        const float icon_sz = (16.0f + 1.0f * t) * scale;
                        const float ix = sx + (w - icon_sz - text_w) * 0.5f;
                        const ImU32 tint = mix_color(kTextMuted, kTextPrimary, ImMax(hov, t));
                        draw_icon(sdl, icons[i], ImVec2(ix + icon_sz * 0.5f, mid), icon_sz, tint);
                        if (t > 0.6f)
                            draw_label(sdl, ImVec2(ix + icon_sz + 5.0f * scale, mid - lsz * 0.5f), lsz,
                                       with_alpha(kTextPrimary, (t - 0.6f) / 0.4f), labels[i]);
                        sx += w;
                    }
                }

                const float search_y = s_org.y + row + gap;
                {
                    draw_panel(sdl, ImVec2(s_org.x, search_y), ImVec2(s_right, search_y + row), scale);
                    const float mid = search_y + row * 0.5f;
                    draw_icon(sdl, ICON_SEARCH, ImVec2(s_org.x + 17.0f * scale, mid), 17.0f * scale, kTextSecondary);
                    const bool files = side_tab == 0;
                    PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * scale, 5.0f * scale));
                    PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    PushStyleColor(ImGuiCol_TextDisabled, ColorConvertU32ToFloat4(kTextSecondary));
                    SetCursorScreenPos(ImVec2(s_org.x + 29.0f * scale, mid - GetFrameHeight() * 0.5f));
                    SetNextItemWidth(side_w - 29.0f * scale - (files ? row : 8.0f * scale));
                    InputTextWithHint("##exp_search", "Search", explorer_filter, sizeof(explorer_filter));
                    PopStyleColor(4);
                    PopStyleVar();

                    if (files)
                    {
                        SetCursorScreenPos(ImVec2(s_right - row - 1.0f * scale, search_y));
                        const std::string tip = selected_file.empty()
                                                    ? std::string("Select a file to delete it")
                                                    : "Delete " + selected_file.filename().string();
                        if (group_icon_btn("##file_delete", ICON_TRASH, ImVec2(row, row), 16.0f, scale, tip.c_str(),
                                           false, !selected_file.empty()) &&
                            !selected_file.empty())
                            OpenPopup("##delete_file");
                    }

                    SetNextWindowPos(ImVec2(origin.x + size.x * 0.5f, origin.y + size.y * 0.5f), ImGuiCond_Always,
                                     ImVec2(0.5f, 0.5f));
                    PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f * scale, 18.0f * scale));
                    if (BeginPopupModal("##delete_file", nullptr,
                                        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize |
                                            ImGuiWindowFlags_NoMove))
                    {
                        const std::string file_name = selected_file.filename().string();
                        PushFont(medium_font());
                        Text("Delete %s?", file_name.c_str());
                        PopFont();
                        TextDisabled("The file is removed from disk. This can't be undone.");
                        Dummy(ImVec2(1.0f, 4.0f * scale));
                        if (chip_btn("##delete_yes", "Delete file", scale, false, true))
                        {
                            std::error_code ec;
                            const bool removed = std::filesystem::remove(selected_file, ec) && !ec;
                            queue_toast("Files", (removed ? "Deleted " : "Could not delete ") + file_name);
                            selected_file.clear();
                            last_scan = {};
                            CloseCurrentPopup();
                        }
                        SameLine();
                        if (chip_btn("##delete_no", "Keep file", scale) || IsKeyPressed(ImGuiKey_Escape, false))
                            CloseCurrentPopup();
                        EndPopup();
                    }
                    PopStyleVar();
                }

                const float foot_y = s_org.y + body_h - row;
                const float list_y = search_y + row + gap;
                const float list_h = foot_y - gap - list_y;
                draw_panel(sdl, ImVec2(s_org.x, list_y), ImVec2(s_right, list_y + list_h), scale);
                SetCursorScreenPos(ImVec2(s_org.x + 1.0f, list_y + 1.0f));
                PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
                PushID(side_tab);
                BeginChild("##side_list", ImVec2(side_w - 2.0f, list_h - 2.0f), false);
                {
                    ImDrawList* ldl = GetWindowDrawList();
                    const ImVec2 l_org = GetWindowPos();
                    const float rx = l_org.x + 6.0f * scale;
                    const float rw = GetContentRegionAvail().x - 12.0f * scale;
                    const float lsz = kLabelSize * scale;
                    float y = l_org.y + 4.0f * scale - GetScrollY();

                    auto list_row = [&](const char* id, int icon, const char* label, float h, float indent, bool selected,
                                        bool strong, const char* right) -> bool
                    {
                        const ImVec2 p(rx, y);
                        SetCursorScreenPos(p);
                        const bool clicked = InvisibleButton(id, ImVec2(rw, h));
                        const float ht = smooth_value(id, IsItemHovered() ? 1.0f : 0.0f, 20.0f);
                        const float st = smooth_value_key(GetID(id) ^ 0x1B873593u, selected ? 1.0f : 0.0f, 18.0f);
                        const float lit = ImMax(ht * 0.55f, st);
                        if (lit > 0.01f)
                            ldl->AddRectFilled(ImVec2(p.x, p.y + 1.0f), ImVec2(p.x + rw, p.y + h - 1.0f),
                                               with_alpha(kBgActive, lit), 5.0f * scale);
                        const ImU32 tint = strong ? kTextPrimary : mix_color(kTextSecondary, kTextPrimary, ImMax(ht, st));
                        const float mid = p.y + h * 0.5f;
                        draw_icon(ldl, icon, ImVec2(p.x + indent + 18.0f * scale, mid), 17.0f * scale, tint);
                        const float right_w = right && right[0] ? label_size(right, 13.5f * scale).x : 0.0f;
                        if (right_w > 0.0f)
                            draw_label(ldl, ImVec2(p.x + rw - 9.0f * scale - right_w, mid - 6.75f * scale), 13.5f * scale,
                                       kTextMuted, right);
                        ldl->PushClipRect(p, ImVec2(p.x + rw - 14.0f * scale - right_w, p.y + h), true);
                        draw_label(ldl, ImVec2(p.x + indent + 30.0f * scale, mid - lsz * 0.5f), lsz, tint, label);
                        ldl->PopClipRect();
                        y += h;
                        return clicked;
                    };
                    auto hint = [&](const char* text, float indent)
                    {
                        ldl->AddText(ImVec2(rx + indent, y + 5.0f * scale), kTextMuted, text);
                        y += 28.0f * scale;
                    };

                    if (side_tab == 0)
                    {
                        auto open_entry = [&](const explorer_entry_t& item)
                        {
                            for (int t = 0; t < static_cast<int>(editor_tabs.size()); ++t)
                                if (editor_tabs[t].name == item.name)
                                {
                                    active_tab = t;
                                    return;
                                }
                            std::ostringstream content;
                            std::ifstream in(item.disk_path, std::ios::binary);
                            if (!in)
                            {
                                queue_toast("Files", "Could not read " + item.name);
                                return;
                            }
                            content << in.rdbuf();
                            add_tab(item.name, content.str());
                        };

                        static bool folder_open[3] = {true, false, false};
                        static const char* folder_names[3] = {"Scripts", "Workspace", "AutoExec"};
                        static const script_folder folders[3] = {script_folder::scripts, script_folder::workspace,
                                                                 script_folder::autoexec};
                        const bool filtering = explorer_filter[0] != '\0';
                        for (int f = 0; f < 3; ++f)
                        {
                            std::vector<const explorer_entry_t*> entries;
                            for (const auto& entry : cached_scripts)
                                if (entry.folder == folders[f] && contains_icase(entry.name, explorer_filter))
                                    entries.push_back(&entry);
                            const bool open = folder_open[f] || (filtering && !entries.empty());
                            char id[32];
                            char count[16];
                            snprintf(id, sizeof(id), "##folder_%d", f);
                            snprintf(count, sizeof(count), "%zu", entries.size());
                            if (list_row(id, open ? ICON_FOLDER_OPEN : ICON_FOLDER, folder_names[f], 38.0f * scale, 0.0f,
                                         false, true, entries.empty() ? nullptr : count))
                                folder_open[f] = !folder_open[f];
                            if (open)
                            {
                                if (entries.empty())
                                    hint(filtering ? "No matches" : "Empty", 30.0f * scale);
                                for (size_t i = 0; i < entries.size(); ++i)
                                {
                                    snprintf(id, sizeof(id), "##file_%d_%zu", f, i);
                                    if (list_row(id, ICON_SCRIPT, entries[i]->name.c_str(), 30.0f * scale, 16.0f * scale,
                                                 entries[i]->disk_path == selected_file, false, nullptr))
                                    {
                                        selected_file = entries[i]->disk_path;
                                        open_entry(*entries[i]);
                                    }
                                }
                            }
                            y += 5.0f * scale;
                        }
                    }
                    else if (side_tab == 1)
                    {
                        bool any = false;
                        for (int i = 0; i < static_cast<int>(editor_tabs.size()); ++i)
                        {
                            if (!contains_icase(editor_tabs[i].name, explorer_filter))
                                continue;
                            any = true;
                            char id[32];
                            char lines[24];
                            snprintf(id, sizeof(id), "##open_tab_%d", i);
                            snprintf(lines, sizeof(lines), "%d ln", editor_tabs[i].editor.GetTotalLines());
                            if (list_row(id, ICON_SCRIPT, editor_tabs[i].name.c_str(), 32.0f * scale, 0.0f,
                                         i == active_tab, false, lines))
                                active_tab = i;
                        }
                        if (!any)
                            hint("No matches", 10.0f * scale);
                    }
                    else
                    {
                        using Mode = Instances::DispatchMode;
                        static const struct
                        {
                            const char* id;
                            int icon;
                            const char* label;
                            Mode mode;
                        } modes[3] = {{"##tg_all", ICON_CLIENTS, "All instances", Mode::All},
                                      {"##tg_sel", ICON_USERS, "Selected instances", Mode::Selected},
                                      {"##tg_cur", ICON_PLAY, "This instance", Mode::Current}};
                        for (const auto& m : modes)
                            if (list_row(m.id, m.icon, m.label, 32.0f * scale, 0.0f, g_execute_mode == m.mode, false,
                                         nullptr))
                                g_execute_mode = m.mode;
                        y += 6.0f * scale;
                        ldl->AddLine(ImVec2(rx, y), ImVec2(rx + rw, y), kBorder, 1.0f);
                        y += 6.0f * scale;
                        const auto instances = Instances::GetInstances();
                        for (const auto& info : instances)
                        {
                            char label[128];
                            if (info.username.empty())
                                snprintf(label, sizeof(label), "Instance %d", info.ordinal);
                            else
                                snprintf(label, sizeof(label), "%s", info.username.c_str());
                            if (!contains_icase(label, explorer_filter))
                                continue;
                            const std::string id = "##tg_" + info.id;
                            const bool picked = g_selected_instance_ids.count(info.id) != 0;
                            if (list_row(id.c_str(), picked ? ICON_CHECK : ICON_CLIENTS, label, 32.0f * scale, 0.0f,
                                         picked, false, info.isSelf ? "this" : nullptr))
                            {
                                if (picked)
                                    g_selected_instance_ids.erase(info.id);
                                else
                                {
                                    g_selected_instance_ids.insert(info.id);
                                    g_execute_mode = Mode::Selected;
                                }
                            }
                        }
                        if (instances.empty())
                            hint("No instances registered", 10.0f * scale);
                    }

                    SetCursorScreenPos(ImVec2(l_org.x, y));
                    Dummy(ImVec2(1.0f, 4.0f * scale));
                }
                EndChild();
                PopID();
                PopStyleVar();

                {
                    const float w = ImFloor((side_w - gap) * 0.5f);
                    static auto rejoin_armed_until = std::chrono::steady_clock::time_point{};
                    const bool armed = now < rejoin_armed_until;
                    const auto self_info = Instances::GetSelf();
                    const bool in_game = self_info.placeId != 0 && !self_info.jobId.empty();
                    SetCursorScreenPos(ImVec2(s_org.x, foot_y));
                    if (action_btn("##side_rejoin", ICON_PLAY, armed ? "Click again" : "Rejoin", w, row, scale,
                                   in_game ? "Rejoin this server" : "Join a game first", in_game))
                    {
                        if (armed)
                        {
                            rejoin_armed_until = {};
                            Instances::DispatchScript("game:GetService('TeleportService'):TeleportToPlaceInstance("
                                                      "game.PlaceId, game.JobId)",
                                                      Instances::DispatchMode::Current);
                            queue_toast("Server", "Rejoining current server...");
                        }
                        else
                            rejoin_armed_until = now + std::chrono::milliseconds(2500);
                    }
                    SetCursorScreenPos(ImVec2(s_right - w, foot_y));
                    if (action_btn("##side_clients", ICON_CLIENTS, "Clients", w, row, scale, "Connected instances"))
                        active_view = 4;
                }
            }
            EndChild();
        }

        dl->AddRect(win_min, win_max, kBorderStrong, shell_round, 0, 1.0f);
    }
    else
    {
        PopStyleVar();
    }
    End();

    PopStyleColor(3);
    PopStyleVar();
}

void module::core::graphics::ui::c_ui::apply_draw_fx()
{
    const std::vector<window_fx_t>& fx = window_fx_list();
    if (fx.empty() || !GImGui)
        return;

    auto apply = [](ImDrawList* list, const window_fx_t& e)
    {
        const bool transform = ImFabs(e.scale - 1.0f) > 0.0005f || e.offset.x != 0.0f || e.offset.y != 0.0f;
        const bool fade = e.alpha < 0.999f;
        const float alpha = ImClamp(e.alpha, 0.0f, 1.0f);
        auto map = [&](float v, float pivot, float off) { return pivot + (v - pivot) * e.scale + off; };
        for (int i = 0; i < list->VtxBuffer.Size; ++i)
        {
            ImDrawVert& v = list->VtxBuffer[i];
            if (transform)
                v.pos = ImVec2(map(v.pos.x, e.pivot.x, e.offset.x), map(v.pos.y, e.pivot.y, e.offset.y));
            if (fade)
            {
                const ImU32 a = static_cast<ImU32>(((v.col >> IM_COL32_A_SHIFT) & 0xFF) * alpha + 0.5f);
                v.col = (v.col & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
            }
        }
        if (transform)
        {
            for (int i = 0; i < list->CmdBuffer.Size; ++i)
            {
                ImVec4& r = list->CmdBuffer[i].ClipRect;
                r = ImVec4(map(r.x, e.pivot.x, e.offset.x), map(r.y, e.pivot.y, e.offset.y),
                           map(r.z, e.pivot.x, e.offset.x), map(r.w, e.pivot.y, e.offset.y));
            }
        }
    };

    ImGuiContext& g = *GImGui;
    for (ImGuiWindow* w : g.Windows)
    {
        if (!w || !w->Active || w->Hidden || !w->DrawList || w->DrawList->VtxBuffer.Size == 0)
            continue;
        for (ImGuiWindow* a = w; a; a = a->ParentWindow)
        {
            for (const window_fx_t& e : fx)
                if (e.window == a)
                    apply(w->DrawList, e);
            if (a == a->RootWindow)
                break;
        }
    }
}
