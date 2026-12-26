#include "client/env/hooks/hooks.hpp"

#include "client/env/libs/closures/closures.hpp"
#include "client/env/libs/http/http.hpp"
#include "client/env/libs/misc/misc.hpp"
#include "client/env/libs/oth/oth.hpp"
#include "client/env/libs/reflection/reflection.hpp"
#include "client/env/libs/signals/signals.hpp"
#include "core/globals.hpp"
#include "utils/utils.hpp"

#include <lapi.h>
#include <ldebug.h>
#include <lgc.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <unordered_map>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

lua_CFunction original_index = nullptr;
lua_CFunction original_newindex = nullptr;
lua_CFunction original_namecall = nullptr;

static const std::vector<const char*> blocked_func_names = {
    "OpenScreenshotsFolder",
    "OpenVideosFolder",
    "ListFilesInFolderAsync",
    "OpenFileInWebBrowser",
    "OpenFolder",
    "RevealFileInFolder",
    "SendInternalAsync",
    "SendAsync",
    "PromptJoinAsync",
    "AddCoreScriptLocal",
    "SaveScriptProfilingData",
    "GetRobuxBalance",
    "PerformPurchase",
    "PerformPurchaseV2",
    "PerformBulkPurchase",
    "PerformSubscriptionPurchase",
    "PerformSubscriptionPurchaseV2",
    "PerformCancelSubscription",
    "PromptPurchase",
    "PromptProductPurchase",
    "PromptGamePassPurchase",
    "PromptBundlePurchase",
    "PromptBulkPurchase",
    "PromptRobloxPurchase",
    "PromptThirdPartyPurchase",
    "PromptPremiumPurchase",
    "PromptSubscriptionPurchase",
    "PromptCancelSubscription",
    "PromptNativePurchase",
    "PromptNativePurchaseWithLocalPlayer",
    "PromptNativePurchaseWithLocalPlayerWithPaymentSessionId",
    "PromptNativePurchaseWithPaymentSessionId",
    "PromptCollectiblesPurchase",
    "PrepareCollectiblesPurchase",
    "GetUserSubscriptionPaymentHistoryAsync",
    "GetUserSubscriptionDetailsInternalAsync",
    "GetUserSubscriptionStatusAsync",
    "ReportAbuse",
    "ReportAbuseV3",
    "TakeScreenshot",
    "ToggleRecording",
    "OpenBrowserWindow",
    "OpenNativeOverlay",
    "ExecuteJavaScript",
    "ReturnToJavaScript",
    "SendCommand",
    "EmitHybridEvent",
    "OpenWeChatAuthWindow",
    "BroadcastNotification",
    "OpenUrl",
    "DetectUrl",
    "RegisterLuaUrl",
    "StartLuaUrlDelivery",
    "StopLuaUrlDelivery",
    "SwitchToSettingsApp",
    "SupportsSwitchToSettingsApp",
    "GetLastLuaUrl",
    "GetAndClearLastPendingUrl",
    "IsUrlRegistered",
    "StartVideoCaptureAsync",
    "RequestInternal",
    "requestInternal",
    "RequestAsync",
    "GetAsync",
    "PostAsync",
    "GetAsyncFullUrl",
    "PostAsyncFullUrl",
    "RequestLimitedAsync",
    "HttpRequestAsync",
    "GetApiV1",
    "InvokeAsync",
    "RegisterOpenCloud",
    "CaptureScreenshot",
    "CreatePostAsync",
    "DeleteCapture",
    "DeleteCapturesAsync",
    "PromptAgeCheck",
    "GetCaptureFilePathAsync",
    "GetCaptureUploadDataAsync",
    "GetCaptureSizeAsync",
    "GetCaptureStorageSizeAsync",
    "RetrieveCaptures",
    "SaveCaptureToExternalStorage",
    "SaveCapturesToExternalStorageAsync",
    "SaveScreenshotCapture",
    "PromptSaveCapturesToGallery",
    "PromptShareCapture",
    "PostToFeedAsync",
    "Call",
    "GetLast",
    "GetMessageId",
    "GetProtocolMethodRequestMessageId",
    "GetProtocolMethodResponseMessageId",
    "MakeRequest",
    "Publish",
    "PublishProtocolMethodRequest",
    "PublishProtocolMethodResponse",
    "Subscribe",
    "SubscribeToProtocolMethodRequest",
    "SubscribeToProtocolMethodResponse",
    "GetCredentialsHeaders",
    "GetDeviceAccessToken",
    "GetDeviceIntegrityToken",
    "GetDeviceIntegrityTokenYield",
    "NoPromptApplyProfileConfiguration",
    "NoPromptCreateOutfit",
    "NoPromptDeleteOutfit",
    "NoPromptRenameOutfit",
    "NoPromptSaveAvatar",
    "NoPromptSaveAvatarThumbnailCustomization",
    "NoPromptSetFavorite",
    "NoPromptUpdateOutfit",
    "PerformCreateOutfitWithDescription",
    "PerformDeleteOutfit",
    "PerformRenameOutfit",
    "PerformSaveAvatarWithDescription",
    "PerformSetFavorite",
    "PerformUpdateOutfit",
    "PromptCreateOutfit",
    "PromptDeleteOutfit",
    "PromptRenameOutfit",
    "PromptSaveAvatar",
    "PromptSetFavorite",
    "PromptUpdateOutfit",
    "SetAllowInventoryReadAccess",
    "PromptAllowInventoryReadAccess",
    "SignalCreateOutfitFailed",
    "SignalCreateOutfitPermissionDenied",
    "SignalDeleteOutfitFailed",
    "SignalDeleteOutfitPermissionDenied",
    "SignalRenameOutfitFailed",
    "SignalRenameOutfitPermissionDenied",
    "SignalSaveAvatarPermissionDenied",
    "SignalSetFavoriteFailed",
    "SignalSetFavoritePermissionDenied",
    "SignalUpdateOutfitFailed",
    "SignalUpdateOutfitPermissionDenied",
    "GetLocalFileContents",
    "SetBaseUrl",
    "FetchAssetWithFormat",
    "RegisterUGCValidationFunction",
    "PerformManagedUpdate",
    "SetPurchasePromptIsShown",
    "DumpToFileAsync",
    "Run",
};
static bool SafeReadPtr(uintptr_t addr, uintptr_t& out)
{
    if (!addr || addr < 0x10000)
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
        return false;
    if ((mbi.State & MEM_COMMIT) == 0 || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
        return false;
    out = *reinterpret_cast<const uintptr_t*>(addr);
    return true;
}

static const std::unordered_map<std::string_view, std::unordered_set<std::string_view>> blocked_methods = {
    {"AccountService", {"GetCredentialsHeaders", "GetDeviceAccessToken", "GetDeviceIntegrityToken", "GetDeviceIntegrityTokenYield", "MagicLogin"}},
    {"AvatarEditorService", {"NoPromptApplyProfileConfiguration", "NoPromptCreateOutfit", "NoPromptDeleteOutfit", "NoPromptRenameOutfit", "NoPromptSaveAvatar", "NoPromptSaveAvatarThumbnailCustomization", "NoPromptSetFavorite", "NoPromptUpdateOutfit", "PerformCreateOutfitWithDescription", "PerformDeleteOutfit", "PerformRenameOutfit", "PerformSaveAvatarWithDescription", "PerformSetFavorite", "PerformUpdateOutfit", "SetAllowInventoryReadAccess"}},
    {"BrowserService", {"EmitHybridEvent", "ExecuteJavaScript", "OpenBrowserWindow", "OpenNativeOverlay", "ReturnToJavaScript", "SendCommand"}},
    {"CaptureService", {"CreatePostAsync", "DeleteCapture", "DeleteCapturesAsync", "DeleteVideoCapture", "DeleteVideoCaptureAsync", "GetCaptureFilePathAsync", "GetCaptureUploadDataAsync", "RetrieveCaptures", "SaveCaptureObjectToExternalStorage", "SaveCaptureToExternalStorage", "SaveCapturesToExternalStorageAsync", "SaveScreenshotCapture", "SaveVideoCaptureToExternalStorage", "UploadCaptureAndPostMoment", "UploadPostAsync"}},
    {"ContentProvider", {"SetBaseUrl"}},
    {"CreatorStoreService", {"PerformCreatorStorePurchase"}},
    {"DataModel", {"Load", "OpenScreenshotsFolder", "OpenVideosFolder"}},
    {"FileManagerService", {"ListFilesInFolderAsync", "OpenFileInWebBrowser", "OpenFolder", "RevealFileInFolder"}},
    {"FilePickerService", {"PickFilesAsync"}},
    {"FriendsCallingService", {"StartCall"}},
    {"GuiService", {"OpenBrowserWindow", "OpenNativeOverlay"}},
    {"HttpRbxApiService", {"GetAsync", "GetAsyncFullUrl", "PostAsync", "PostAsyncFullUrl", "RequestAsync", "RequestLimitedAsync"}},
    {"HttpService", {"RequestInternal"}},
    {"InsertService", {"GetLocalFileContents", "LoadLocalAsset"}},
    {"LinkingService", {"OpenUrl"}},
    {"LogService", {"ExecuteScript"}},
    {"MarketplaceService", {"GetRobuxBalance", "GetUserSubscriptionDetailsInternalAsync", "GetUserSubscriptionPaymentHistoryAsync", "PerformBulkPurchase", "PerformCancelSubscription", "PerformPurchase", "PerformPurchaseV2", "PerformSubscriptionPurchase", "PerformSubscriptionPurchaseV2", "PerformSubscriptionPurchaseV3Async", "PerformSubscriptionPurchaseWithRobuxAsync", "PrepareCollectiblesPurchase", "PromptBulkPurchase", "PromptBundlePurchase", "PromptCancelSubscription", "PromptCollectiblesPurchase", "PromptGamePassPurchase", "PromptNativePurchase", "PromptNativePurchaseWithContext", "PromptNativePurchaseWithLocalPlayer", "PromptNativePurchaseWithLocalPlayerWithPaymentSessionId", "PromptNativePurchaseWithPaymentSessionId", "PromptPremiumPurchase", "PromptProductPurchase", "PromptPurchase", "PromptRobloxPurchase", "PromptRobloxSubscriptionPurchase", "PromptSubscriptionPurchase", "PromptThirdPartyPurchase", "PromptVIPServerPurchase", "RedeemGamePassFreeTrial"}},
    {"MessageBusService", {"Call", "GetLast", "MakeRequest", "Publish", "PublishProtocolMethodRequest", "PublishProtocolMethodResponse", "SetRequestHandler", "Subscribe", "SubscribeToProtocolMethodRequest", "SubscribeToProtocolMethodResponse"}},
    {"OpenCloudService", {"GetApiV1", "HttpRequestAsync", "InvokeAsync"}},
    {"PermissionsService", {"SetPermissions"}},
    {"PlatformCloudStorageService", {"GetUserDataAsync", "SetUserDataAsync"}},
    {"Player", {"AddToBlockList", "UpdatePlayerBlocked"}},
    {"Players", {"ReportAbuse", "ReportAbuseV3", "ReportAvatarAbuse", "ReportChatAbuse"}},
    {"ScriptContext", {"AddCoreScriptLocal"}},
    {"ScriptProfilerService", {"SaveScriptProfilingData"}},
    {"SocialService", {"InvokeIrisInvite"}},
    {"TextChatService", {"SendUniverseChatMessageAsync", "SendUniverseChatPresetAsync"}},
    {"VirtualFileSystem", {"ListAsync", "ReadAsync", "WriteAsync"}},
    {"WebViewService", {"MutateWindow", "OpenWindow", "OpenWindowV2"}},
};

static const std::unordered_set<std::string_view> blocked_funcs(blocked_func_names.begin(), blocked_func_names.end());

static const std::vector<const char*> blocked_service_names = {
    "BrowserService",      "ScriptContext",  "ScriptProfilerService", "MicroProfilerService", "TestService",
    "StudioService",       "AccountService", "MessageBusService",     "OpenCloudService",     "HttpRbxApiService",
    "AvatarEditorService", "CaptureService", "LinkingService",        "FileManagerService",
    "TextChatService",
};
static const std::unordered_set<std::string_view> blocked_services(blocked_service_names.begin(),
                                                                   blocked_service_names.end());

namespace
{
std::shared_mutex g_blockListMutex;
std::set<std::string, std::less<>> g_disabled_funcs;
std::set<std::string, std::less<>> g_disabled_services;

const char* const kDefaultDisabledFuncNames[] = {
    "SendInternalAsync",
    "SendAsync",
    "PromptJoinAsync",
};
const char* const kDefaultDisabledServiceNames[] = {
    "FileManagerService",
    "TextChatService",
    "CaptureService",
};

std::filesystem::path BlockListConfigPath()
{
    if (!Shared::workspace_folder.empty())
        return Shared::workspace_folder.parent_path() / "blocklist.json";
    return {};
}

void SaveBlockListConfigLocked()
{
    const auto path = BlockListConfigPath();
    if (path.empty())
        return;
    try
    {
        nlohmann::json root;
        root["schema"] = 3;
        root["disabled_functions"] = nlohmann::json::array();
        for (const auto& name : g_disabled_funcs)
            root["disabled_functions"].push_back(name);
        root["disabled_services"] = nlohmann::json::array();
        for (const auto& name : g_disabled_services)
            root["disabled_services"].push_back(name);

        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (out)
            out << root.dump(2);
    }
    catch (...)
    {
    }
}

void LoadBlockListConfig()
{
    std::unique_lock<std::shared_mutex> lock(g_blockListMutex);
    g_disabled_funcs.clear();
    g_disabled_services.clear();

    int schema_version = 0;
    const auto path = BlockListConfigPath();
    if (!path.empty())
    {
        try
        {
            std::ifstream in(path, std::ios::binary);
            if (in)
            {
                const auto root = nlohmann::json::parse(in);
                schema_version = root.value("schema", 0);
                const auto load = [](const nlohmann::json& value, std::set<std::string, std::less<>>& target)
                {
                    if (!value.is_array())
                        return;
                    for (const auto& item : value)
                        if (item.is_string())
                            target.insert(item.get<std::string>());
                };
                if (root.contains("disabled_functions"))
                    load(root["disabled_functions"], g_disabled_funcs);
                if (root.contains("disabled_services"))
                    load(root["disabled_services"], g_disabled_services);
            }
        }
        catch (...)
        {
        }
    }

    if (schema_version < 2)
    {
        for (const char* name : kDefaultDisabledFuncNames)
            g_disabled_funcs.insert(name);
        for (const char* name : kDefaultDisabledServiceNames)
            g_disabled_services.insert(name);
    }
    else if (schema_version == 2)
    {
        g_disabled_services.insert("CaptureService");
    }
}

bool IsBlockedFunction(std::string_view name)
{
    if (blocked_funcs.find(name) == blocked_funcs.end())
        return false;
    std::shared_lock<std::shared_mutex> lock(g_blockListMutex);
    return g_disabled_funcs.find(name) == g_disabled_funcs.end();
}

bool IsBlockedService(std::string_view name)
{
    if (blocked_services.find(name) == blocked_services.end())
        return false;
    std::shared_lock<std::shared_mutex> lock(g_blockListMutex);
    return g_disabled_services.find(name) == g_disabled_services.end();
}
bool IsKnownMethod(std::string_view name)
{
    return std::any_of(blocked_methods.begin(), blocked_methods.end(),
                       [&](const auto& entry) { return entry.second.contains(name); });
}
bool IsHarmlessMember(std::string_view key)
{
    static const std::unordered_set<std::string_view> members = {
        "ClassName", "Name", "Parent", "IsA", "GetFullName", "IsDescendantOf", "IsAncestorOf", "className", "isA",
    };
    return members.contains(key);
}

std::string_view InstanceClassName(lua_State* L, int idx)
{
    if (lua_type(L, idx) != LUA_TUSERDATA)
        return {};
    const char* type = luaL_typename(L, idx);
    const void* ud = lua_touserdata(L, idx);
    if (!ud || !type || std::strcmp(type, "Instance") != 0)
        return {};
    thread_local std::unordered_map<uintptr_t, std::string> names;
    uintptr_t descriptor = 0;
    if (!SafeReadPtr(*static_cast<const uintptr_t*>(ud) + Offsets::Instance::ClassDescriptor, descriptor) || !descriptor)
        return {};
    auto it = names.find(descriptor);
    if (it == names.end())
    {
        char name[128] = {};
        if (!Reflection::ReadObjectClassName(*static_cast<const uintptr_t*>(ud), name, sizeof(name)))
            return {};
        it = names.emplace(descriptor, name).first;
    }
    return it->second;
}
const char* BlockedOnInstance(lua_State* L, int idx, std::string_view key)
{
    if (IsBlockedFunction(key))
        return "function";
    const std::string_view cls = InstanceClassName(L, idx);
    if (cls.empty())
        return nullptr;
    if (IsBlockedService(cls) && !IsHarmlessMember(key))
        return "function";
    const auto entry = blocked_methods.find(cls);
    if (entry == blocked_methods.end())
        return nullptr;
    if (key.empty())
        return nullptr;
    std::string name(key);
    name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    if (!entry->second.contains(name))
        return nullptr;
    std::shared_lock<std::shared_mutex> lock(g_blockListMutex);
    return g_disabled_funcs.find(name) == g_disabled_funcs.end() ? "function" : nullptr;
}

void RaiseIfBlocked(lua_State* L, int idx, std::string_view key)
{
    if (const char* kind = BlockedOnInstance(L, idx, key))
        luaL_error(L, "attempt to access blocked %s '%.*s'", kind, static_cast<int>(key.size()), key.data());
}
}

namespace BlockList
{
const std::vector<const char*>& Functions()
{
    static const std::vector<const char*> all = []
    {
        std::vector<const char*> names = blocked_func_names;
        std::set<std::string_view> added(names.begin(), names.end());
        for (const auto& [service, methods] : blocked_methods)
            for (const std::string_view method : methods)
                if (added.insert(method).second)
                    names.push_back(method.data());
        return names;
    }();
    return all;
}

const std::vector<const char*>& Services()
{
    return blocked_service_names;
}

bool IsFunctionBlocked(std::string_view name)
{
    if (!blocked_funcs.contains(name) && !IsKnownMethod(name))
        return false;
    std::shared_lock<std::shared_mutex> lock(g_blockListMutex);
    return g_disabled_funcs.find(name) == g_disabled_funcs.end();
}

bool IsServiceBlocked(std::string_view name)
{
    return IsBlockedService(name);
}

void SetFunctionBlocked(std::string_view name, bool blocked)
{
    if (!blocked_funcs.contains(name) && !IsKnownMethod(name))
        return;
    std::unique_lock<std::shared_mutex> lock(g_blockListMutex);
    const std::string key(name);
    const bool changed = blocked ? g_disabled_funcs.erase(key) > 0 : g_disabled_funcs.insert(key).second;
    if (changed)
        SaveBlockListConfigLocked();
}

void SetServiceBlocked(std::string_view name, bool blocked)
{
    if (blocked_services.find(name) == blocked_services.end())
        return;
    std::unique_lock<std::shared_mutex> lock(g_blockListMutex);
    const std::string key(name);
    const bool changed = blocked ? g_disabled_services.erase(key) > 0 : g_disabled_services.insert(key).second;
    if (changed)
        SaveBlockListConfigLocked();
}
}

static inline std::string_view sanitize_key_view(const char* str, size_t len, std::string& scratch)
{
    if (!str || len == 0)
        return {};
    if (!std::memchr(str, '\0', len) && !std::memchr(str, '\1', len))
        return std::string_view(str, len);

    scratch.clear();
    scratch.reserve(len);
    for (size_t i = 0; i < len; i++)
    {
        if (str[i] != '\0' && str[i] != '\1')
            scratch += str[i];
    }
    return scratch;
}

static bool is_executor_state(lua_State* L)
{
    if (!L || !L->userdata)
        return false;

    if (Oth::g_trampolineGameThread.load(std::memory_order_acquire) > 0)
        return false;

    auto* data = static_cast<RobloxExtraSpace*>(L->userdata);

    if (!data->Script.expired())
        return false;

    if (Oth::g_inTrampoline.load(std::memory_order_acquire) && data->Capabilities != Shared::MaxCapabilities)
        return false;

    if (data->Capabilities == Shared::MaxCapabilities)
        return true;

    if (Shared::ExploitThread && L == Shared::ExploitThread)
        return true;
    if (L->ci && L->base_ci)
    {
        std::shared_lock<std::shared_mutex> lk(Shared::ExecutorClosuresMutex, std::defer_lock);
        for (CallInfo* ci = L->ci; ci > L->base_ci; --ci)
        {
            if (!ci->func || !ttisfunction(ci->func))
                continue;
            Closure* cl = clvalue(ci->func);
            if (!cl->isC)
            {
                if (cl->l.p && cl->l.p->userdata == &::MaxCapabilities)
                    return true;
            }
            else
            {
                if (!lk.owns_lock())
                    lk.lock();
                if (Shared::ExecutorClosures.contains(cl))
                    return true;
            }
        }
    }

    return false;
}

static int BindToRenderStep_Wrapper(lua_State* L)
{
    Signals::RecordRenderStepBinding(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

static int UnbindFromRenderStep_Wrapper(lua_State* L)
{
    Signals::ForgetRenderStepBindingByArg(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

static bool push_executor_method(lua_State* L, std::string_view key)
{
    if (key.empty() || (key[0] != 'H' && key[0] != 'G'))
        return false;

    lua_CFunction function = nullptr;
    const char* registryKey = nullptr;
    const char* debugName = nullptr;
    if (key == "HttpGet")
    {
        function = module::core::environment::c_http::http_get;
        registryKey = "module.instance_method.HttpGet";
        debugName = "HttpGet";
    }
    else if (key == "HttpGetAsync")
    {
        function = module::core::environment::c_http::http_get;
        registryKey = "module.instance_method.HttpGetAsync";
        debugName = "HttpGetAsync";
    }
    else if (key == "HttpPost")
    {
        function = module::core::environment::c_http::http_post;
        registryKey = "module.instance_method.HttpPost";
        debugName = "HttpPost";
    }
    else if (key == "HttpPostAsync")
    {
        function = module::core::environment::c_http::http_post;
        registryKey = "module.instance_method.HttpPostAsync";
        debugName = "HttpPostAsync";
    }
    else if (key == "GetObjects")
    {
        function = Miscellaneous::GetObjects;
        registryKey = "module.instance_method.GetObjects";
        debugName = "GetObjects";
    }
    else if (key == "GetObjectsAsync")
    {
        function = Miscellaneous::GetObjects;
        registryKey = "module.instance_method.GetObjectsAsync";
        debugName = "GetObjectsAsync";
    }
    else
        return false;

    lua_rawgetfield(L, LUA_REGISTRYINDEX, registryKey);
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 1);
        lua_Continuation cont = (function == module::core::environment::c_http::http_get)
                                    ? module::core::environment::c_http::http_get_cont
                                    : nullptr;
        lua_pushcclosurek(L, function, debugName, 0, cont);
        lua_pushvalue(L, -1);
        lua_rawsetfield(L, LUA_REGISTRYINDEX, registryKey);
    }
    return true;
}

static inline void sync_executor_tls_capabilities(lua_State* L)
{
    if (!L || !L->userdata)
        return;

    auto* data = static_cast<RobloxExtraSpace*>(L->userdata);
    if (data->Capabilities != Shared::MaxCapabilities)
        return;

    const uintptr_t identity_ptr = Utils::ResolveIdentityStructSafe();
    if (!identity_ptr)
        return;

    uint64_t curId = 0;
    uint64_t curCaps = 0;
    if (!Utils::ReadIdentityCapsSafe(identity_ptr, curId, curCaps))
        return;

    if (curId != static_cast<uint64_t>(data->Identity) || (curCaps & 0x3FULL) != 0x3FULL)
        Utils::WriteIdentityCapsSafe(identity_ptr, static_cast<uint64_t>(data->Identity), data->Capabilities);
}

static uintptr_t InstancePtrFromValue(lua_State* L, int idx)
{
    if (!L || lua_type(L, idx) != LUA_TUSERDATA)
        return 0;
    const void* ud = lua_touserdata(L, idx);
    if (!ud)
        return 0;
    return *static_cast<const uintptr_t*>(ud);
}

static bool IsHiddenGuiOrDescendantPtr(uintptr_t instance, uintptr_t hidden)
{
    if (!instance || !hidden)
        return false;
    uintptr_t cur = instance;
    for (int depth = 0; cur && depth < 64; ++depth)
    {
        if (cur == hidden)
            return true;
        uintptr_t parent = 0;
        if (!SafeReadPtr(cur + Offsets::Instance::Parent, parent))
            break;
        cur = parent;
    }
    return false;
}

static bool IsHiddenGuiOrDescendant(lua_State* L, int idx)
{
    const uintptr_t hidden = Shared::HiddenGuiPtr.load(std::memory_order_acquire);
    if (!hidden)
        return false;
    return IsHiddenGuiOrDescendantPtr(InstancePtrFromValue(L, idx), hidden);
}

static lua_CFunction g_origPreloadAsync = nullptr;
static Closure* g_hookedPreloadAsyncClosure = nullptr;

struct ScopedMaxCapabilities
{
    lua_State* L;
    RobloxExtraSpace* data = nullptr;
    int oldIdentity = 0;
    uint64_t oldCaps = 0;
    uintptr_t identityPtr = 0;
    uint64_t oldTlsId = 0;
    uint64_t oldTlsCaps = 0;

    static void WriteTlsCapsSafe(uintptr_t ptr, uint64_t id, uint64_t caps)
    {
        __try
        {
            *reinterpret_cast<uint64_t*>(ptr) = id;
            *reinterpret_cast<uint64_t*>(ptr + Offsets::Capabilities::Capabilities) = caps;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }

    static uintptr_t ResolveTlsIdentitySafe(uintptr_t& outId, uint64_t& outCaps)
    {
        __try
        {
            static uintptr_t cachedRaw = 0;
            uintptr_t raw = *reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr);
            if (!raw)
                raw = cachedRaw;
            if (raw)
                cachedRaw = raw;
            if (!raw || raw > 0xFFFFFFFFFFFFULL)
                return 0;
            uintptr_t idPtr = Roblox::GetIdentityStruct(raw);
            if (!idPtr)
                return 0;
            outId = *reinterpret_cast<uint64_t*>(idPtr);
            outCaps = *reinterpret_cast<uint64_t*>(idPtr + Offsets::Capabilities::Capabilities);
            *reinterpret_cast<uint64_t*>(idPtr) = 8;
            *reinterpret_cast<uint64_t*>(idPtr + Offsets::Capabilities::Capabilities) = MaxCapabilities;
            return idPtr;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return 0;
        }
    }

    explicit ScopedMaxCapabilities(lua_State* state) : L(state)
    {
        if (L && L->userdata)
        {
            data = static_cast<RobloxExtraSpace*>(L->userdata);
            oldIdentity = data->Identity;
            oldCaps = data->Capabilities;
            data->Identity = 8;
            data->Capabilities = MaxCapabilities;
        }
        if (Offsets::RobloxThread::IdentityPtr)
        {
            identityPtr = ResolveTlsIdentitySafe(oldTlsId, oldTlsCaps);
        }
    }

    ~ScopedMaxCapabilities()
    {
        if (data)
        {
            data->Identity = oldIdentity;
            data->Capabilities = oldCaps;
        }
        if (identityPtr)
        {
            WriteTlsCapsSafe(identityPtr, oldTlsId, oldTlsCaps);
        }
    }
};

static void ExpandInstanceExcludingHiddenLua(lua_State* W, int instIdx, uintptr_t hidden, int outTblIdx, int& outPos)
{
    const int absInst = lua_absindex(W, instIdx);
    const int absOut = lua_absindex(W, outTblIdx);

    lua_pushcfunction(
        W,
        [](lua_State* L1) -> int
        {
            lua_getfield(L1, 1, ("GetChildren"));
            lua_pushvalue(L1, 1);
            lua_call(L1, 1, 1);
            return 1;
        },
        ("getChildren"));
    lua_pushvalue(W, absInst);
    if (lua_pcall(W, 1, 1, 0) != LUA_OK || !lua_istable(W, -1))
    {
        lua_pop(W, 1);
        return;
    }

    const int childrenIdx = lua_gettop(W);
    const int n = static_cast<int>(lua_objlen(W, childrenIdx));
    for (int i = 1; i <= n; ++i)
    {
        lua_rawgeti(W, childrenIdx, i);
        const uintptr_t childPtr = InstancePtrFromValue(W, -1);
        if (lua_isuserdata(W, -1) && IsHiddenGuiOrDescendantPtr(childPtr, hidden))
        {
            lua_pop(W, 1);
        }
        else if (lua_isuserdata(W, -1) && childPtr && IsHiddenGuiOrDescendantPtr(hidden, childPtr))
        {
            ExpandInstanceExcludingHiddenLua(W, -1, hidden, absOut, outPos);
            lua_pop(W, 1);
        }
        else
        {
            lua_rawseti(W, absOut, ++outPos);
        }
    }
    lua_pop(W, 1);
}

static void FilterPreloadAsyncList(lua_State* L, int listIdx)
{
    const int absList = lua_absindex(L, listIdx);
    if (!lua_istable(L, absList))
        return;

    const uintptr_t hidden = Shared::HiddenGuiPtr.load(std::memory_order_acquire);
    if (!hidden)
        return;

    const int n = static_cast<int>(lua_objlen(L, absList));
    bool hasUserdata = false;
    for (int i = 1; i <= n; ++i)
    {
        lua_rawgeti(L, absList, i);
        if (lua_isuserdata(L, -1))
            hasUserdata = true;
        lua_pop(L, 1);
        if (hasUserdata)
            break;
    }
    if (!hasUserdata)
        return;

    TString* savedNamecall = L->namecall;
    const int savedSlot = L->cachedslot;
    const int top = lua_gettop(L);

    lua_State* E = Shared::ExploitThread;
    uintptr_t rawE = reinterpret_cast<uintptr_t>(E);
    MEMORY_BASIC_INFORMATION mbi{};
    if (!E || rawE < 0x10000 || rawE > 0x7FFFFFFFFFFFULL ||
        VirtualQuery(E, &mbi, sizeof(mbi)) != sizeof(mbi) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || E->tt != LUA_TTHREAD || E->global != L->global)
    {
        E = L;
    }
    if (!lua_checkstack(E, 4))
        return;
    lua_State* W = lua_newthread(E);
    if (!W)
        return;
    if (!lua_checkstack(W, 8))
    {
        lua_pop(E, 1);
        lua_settop(L, top);
        L->namecall = savedNamecall;
        L->cachedslot = savedSlot;
        return;
    }
    {
        ScopedMaxCapabilities capGuard(W);
        lua_pushvalue(L, absList);
        lua_xmove(L, W, 1);
        const int wListIdx = lua_gettop(W);

        bool needsRewrite = false;
        for (int i = 1; i <= n; ++i)
        {
            lua_rawgeti(W, wListIdx, i);
            if (lua_isuserdata(W, -1))
            {
                const uintptr_t ptr = InstancePtrFromValue(W, -1);
                if (IsHiddenGuiOrDescendantPtr(ptr, hidden) || IsHiddenGuiOrDescendantPtr(hidden, ptr))
                    needsRewrite = true;
            }
            lua_pop(W, 1);
            if (needsRewrite)
                break;
        }

        if (needsRewrite)
        {
            lua_createtable(W, n, 0);
            const int outIdx = lua_gettop(W);
            int outPos = 0;
            for (int i = 1; i <= n; ++i)
            {
                lua_rawgeti(W, wListIdx, i);
                if (lua_isuserdata(W, -1))
                {
                    const uintptr_t ptr = InstancePtrFromValue(W, -1);
                    if (IsHiddenGuiOrDescendantPtr(ptr, hidden))
                    {
                        lua_pop(W, 1);
                    }
                    else if (ptr && IsHiddenGuiOrDescendantPtr(hidden, ptr))
                    {
                        ExpandInstanceExcludingHiddenLua(W, -1, hidden, outIdx, outPos);
                        lua_pop(W, 1);
                    }
                    else
                    {
                        lua_rawseti(W, outIdx, ++outPos);
                    }
                }
                else
                {
                    lua_rawseti(W, outIdx, ++outPos);
                }
            }
            lua_xmove(W, L, 1);
            lua_replace(L, absList);
        }
        lua_settop(W, 0);
    }
    lua_pop(E, 1);
    lua_settop(L, top);
    L->namecall = savedNamecall;
    L->cachedslot = savedSlot;
}

static int PreloadAsync_Hook(lua_State* L)
{
    if (!is_executor_state(L) && Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0 && lua_gettop(L) >= 2 &&
        lua_istable(L, 2))
    {
        FilterPreloadAsyncList(L, 2);
    }
    return g_origPreloadAsync(L);
}

static void EnsurePreloadAsyncHooked(Closure* cl)
{
    if (!cl || !cl->isC || cl->c.f == PreloadAsync_Hook)
        return;
    if (g_origPreloadAsync == nullptr)
        g_origPreloadAsync = cl->c.f;
    if (cl->c.f == g_origPreloadAsync)
    {
        g_hookedPreloadAsyncClosure = cl;
        cl->c.f = PreloadAsync_Hook;
    }
}

static bool IsInputService(std::string_view name)
{
    return name == "VirtualInputManager" || name == "VirtualUser";
}

static bool HidesInputServices(lua_State* L)
{
    return L->userdata && L->userdata->Capabilities != Shared::MaxCapabilities;
}

static bool IsDataModel(lua_State* L, int idx)
{
    return InstanceClassName(L, idx) == "DataModel";
}

static std::string_view StringArg(lua_State* L, int idx)
{
    size_t len = 0;
    const char* str = lua_type(L, idx) == LUA_TSTRING ? lua_tolstring(L, idx, &len) : nullptr;
    return str ? std::string_view(str, len) : std::string_view{};
}

static void RaiseIfHiddenService(lua_State* L)
{
    const std::string_view key = StringArg(L, 2);
    if (!IsInputService(key) || !HidesInputServices(L) || !IsDataModel(L, 1))
        return;
    lua_getfield(L, 1, "Name");
    const char* name = lua_tostring(L, -1);
    lua_pushfstring(L, "%s is not a valid member of DataModel \"%s\"", key.data(), name ? name : "Game");
    lua_error(L);
}
static int HideInputServicesFromCall(lua_State* L)
{
    if (!L->namecall || !HidesInputServices(L))
        return -1;
    const std::string_view method(L->namecall->data, L->namecall->len);
    const bool lookup = method == "FindService" || method == "FindFirstChild" || method == "FindFirstChildOfClass" ||
                        method == "FindFirstChildWhichIsA";
    const bool listing = method == "GetChildren" || method == "GetDescendants";
    if ((!lookup && !listing) || !IsDataModel(L, 1))
        return -1;
    if (lookup)
    {
        if (!IsInputService(StringArg(L, 2)))
            return -1;
        lua_settop(L, 0);
        lua_pushnil(L);
        return 1;
    }
    const int results = original_namecall(L);
    if (results != 1 || !lua_istable(L, -1))
        return results;
    const int list = lua_gettop(L);
    const int count = static_cast<int>(lua_objlen(L, list));
    int kept = 0;
    for (int i = 1; i <= count; ++i)
    {
        lua_rawgeti(L, list, i);
        if (IsInputService(InstanceClassName(L, -1)))
            lua_pop(L, 1);
        else if (++kept != i)
            lua_rawseti(L, list, kept);
        else
            lua_pop(L, 1);
    }
    for (int i = kept + 1; i <= count; ++i)
    {
        lua_pushnil(L);
        lua_rawseti(L, list, i);
    }
    return 1;
}

int index_hook(lua_State* L)
{
    sync_executor_tls_capabilities(L);
    RaiseIfHiddenService(L);

    if (!is_executor_state(L))
    {
        const int res = original_index(L);
        if (res == 1)
        {
            if (Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0 && IsHiddenGuiOrDescendant(L, -1))
            {
                lua_pop(L, 1);
                lua_pushnil(L);
                return 1;
            }
            if (lua_isstring(L, 2) && lua_isfunction(L, -1))
            {
                const char* keyStr = lua_tostring(L, 2);
                if (keyStr && std::strcmp(keyStr, ("PreloadAsync")) == 0)
                    EnsurePreloadAsyncHooked(clvalue(luaA_toobject(L, -1)));
            }
        }
        return res;
    }

    std::string scratch;
    std::string_view key;
    if (lua_isstring(L, 2))
    {
        size_t len = 0;
        const char* str = lua_tolstring(L, 2, &len);
        if (str)
            key = sanitize_key_view(str, len, scratch);
    }

    if (key.empty())
        return original_index(L);

    RaiseIfBlocked(L, 1, key);

    if (push_executor_method(L, key))
        return 1;
    else if (key == "BindToRenderStep")
    {
        int res = original_index(L);
        if (res == 1 && lua_isfunction(L, -1))
        {
            lua_pushcclosure(L, BindToRenderStep_Wrapper, "BindToRenderStep", 1);
            return 1;
        }
        return res;
    }
    else if (key == "UnbindFromRenderStep")
    {
        int res = original_index(L);
        if (res == 1 && lua_isfunction(L, -1))
        {
            lua_pushcclosure(L, UnbindFromRenderStep_Wrapper, "UnbindFromRenderStep", 1);
            return 1;
        }
        return res;
    }

    const char* keyCStr = scratch.empty() ? key.data() : scratch.c_str();
    if (Reflection::try_push_overridden_property(L, 1, keyCStr))
        return 1;
    Reflection::ScopedScriptable scopedScriptable(L, 1, keyCStr);
    return original_index(L);
}

int newindex_hook(lua_State* L)
{
    sync_executor_tls_capabilities(L);

    if (!is_executor_state(L) || !lua_isstring(L, 2))
        return original_newindex(L);

    size_t len = 0;
    const char* str = lua_tolstring(L, 2, &len);
    std::string scratch;
    std::string_view key = str ? sanitize_key_view(str, len, scratch) : std::string_view{};
    if (lua_isfunction(L, 3))
        Reflection::TrackCallbackValue(L, 1, 2, 3);
    else if (lua_isnil(L, 3))
        Reflection::ClearTrackedCallback(L, 1, 2);

    const char* keyCStr = scratch.empty() ? (key.empty() ? "" : key.data()) : scratch.c_str();
    Reflection::ScopedScriptable scopedScriptable(L, 1, keyCStr);
    return original_newindex(L);
}

static std::mutex g_namecallYieldMutex;
static std::unordered_map<uint64_t, int> g_namecallYieldNargs;

static inline uint64_t MakeNamecallYieldKey(lua_State* L) noexcept
{
    const int depth = (L && L->ci && L->base_ci) ? static_cast<int>(L->ci - L->base_ci) : 0;
    return reinterpret_cast<uintptr_t>(L) ^ (static_cast<uint64_t>(depth & 0xFFFF) << 48);
}

static inline int RecordNamecallResult(lua_State* L, int nargs, int ret)
{
    if (ret < 0 || L->status == LUA_YIELD)
    {
        std::lock_guard<std::mutex> lk(g_namecallYieldMutex);
        g_namecallYieldNargs[MakeNamecallYieldKey(L)] = nargs;
    }
    return ret;
}

int namecall_hook(lua_State* L)
{
    Closures::RestoreNamecallAtom(L);
    sync_executor_tls_capabilities(L);
    const int entryNargs = lua_gettop(L);
    if (const int hidden = HideInputServicesFromCall(L); hidden >= 0)
        return RecordNamecallResult(L, entryNargs, hidden);
    const bool executorState = is_executor_state(L);

    if (!executorState && Shared::HiddenGuiPtr.load(std::memory_order_acquire) == 0)
        return RecordNamecallResult(L, entryNargs, original_namecall(L));

    std::string scratch;
    std::string_view key;
    if (L->namecall)
    {
        const char* str = L->namecall->data;
        size_t len = L->namecall->len;
        if (str)
            key = sanitize_key_view(str, len, scratch);
    }

    if (key.empty())
        return RecordNamecallResult(L, entryNargs, original_namecall(L));

    if (!executorState && Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0)
    {
        if (key == "GetChildren" || key == "GetDescendants" || key == "children")
        {
            const int res = original_namecall(L);
            if (res == 1 && lua_istable(L, -1))
            {
                if (!lua_checkstack(L, 4))
                    return RecordNamecallResult(L, entryNargs, res);
                const int tblIdx = lua_gettop(L);
                const int n = static_cast<int>(lua_objlen(L, tblIdx));
                lua_createtable(L, n, 0);
                const int outIdx = lua_gettop(L);
                int outPos = 0;
                for (int i = 1; i <= n; ++i)
                {
                    lua_rawgeti(L, tblIdx, i);
                    if (!IsHiddenGuiOrDescendant(L, -1))
                        lua_rawseti(L, outIdx, ++outPos);
                    else
                        lua_pop(L, 1);
                }
                lua_remove(L, tblIdx);
            }
            return RecordNamecallResult(L, entryNargs, res);
        }
        if (key == "FindFirstChild" || key == "FindFirstChildOfClass" || key == "FindFirstChildWhichIsA" ||
            key == "WaitForChild")
        {
            const int res = original_namecall(L);
            if (res == 1 && IsHiddenGuiOrDescendant(L, -1))
            {
                lua_pop(L, 1);
                lua_pushnil(L);
            }
            return RecordNamecallResult(L, entryNargs, res);
        }
        if (key == "PreloadAsync" && lua_isuserdata(L, 1) && lua_gettop(L) >= 2 && lua_istable(L, 2))
        {
            FilterPreloadAsyncList(L, 2);
            return RecordNamecallResult(L, entryNargs, original_namecall(L));
        }
    }

    if (!executorState)
        return RecordNamecallResult(L, entryNargs, original_namecall(L));

    if (executorState)
    {
        RaiseIfBlocked(L, 1, key);

        if (lua_checkstack(L, 5) && push_executor_method(L, key))
        {
            Closure* method = clvalue(luaA_toobject(L, -1));
            bool isHooked = false;
            {
                std::shared_lock<std::shared_mutex> lk(Closures::HookRecordsMutex);
                isHooked = Closures::HookRecords.contains(method);
            }
            if (isHooked)
            {
                lua_insert(L, 1);
                luaD_callint(L, L->base, LUA_MULTRET, lua_isyieldable(L) != 0);
                return RecordNamecallResult(L, entryNargs, Closures::finish_yieldable_call(L));
            }
            lua_pop(L, 1);
        }
        if (key == "HttpGet" || key == "HttpGetAsync")
            return RecordNamecallResult(L, entryNargs, module::core::environment::c_http::http_get(L));
        else if (key == "HttpPost" || key == "HttpPostAsync")
            return RecordNamecallResult(L, entryNargs, module::core::environment::c_http::http_post(L));
        else if (key == "GetObjects" || key == "GetObjectsAsync")
            return RecordNamecallResult(L, entryNargs, Miscellaneous::GetObjects(L));
        else if (key == "BindToRenderStep")
        {
            Signals::RecordRenderStepBinding(L);
            return RecordNamecallResult(L, entryNargs, original_namecall(L));
        }
        else if (key == "UnbindFromRenderStep")
        {
            Signals::ForgetRenderStepBindingByArg(L);
            return RecordNamecallResult(L, entryNargs, original_namecall(L));
        }
    }

    return RecordNamecallResult(L, entryNargs, original_namecall(L));
}

static int namecall_cont(lua_State* L, int status)
{
    int savedNargs = 0;
    {
        std::lock_guard<std::mutex> lk(g_namecallYieldMutex);
        const uint64_t key = MakeNamecallYieldKey(L);
        auto it = g_namecallYieldNargs.find(key);
        if (it != g_namecallYieldNargs.end())
        {
            savedNargs = it->second;
            g_namecallYieldNargs.erase(it);
        }
    }
    module::core::environment::c_http::check_http_error(L, status);
    const int top = lua_gettop(L);
    return (top > savedNargs) ? (top - savedNargs) : 0;
}

static std::unordered_map<Closure*, lua_CFunction> g_extraIndexOriginals;
static std::shared_mutex g_extraIndexMutex;

static int extra_index_hook(lua_State* L)
{
    sync_executor_tls_capabilities(L);

    Closure* cl = curr_func(L);
    lua_CFunction orig = nullptr;
    {
        std::shared_lock<std::shared_mutex> lk(g_extraIndexMutex);
        auto it = g_extraIndexOriginals.find(cl);
        if (it != g_extraIndexOriginals.end())
            orig = it->second;
    }

    if (!orig)
        return 0;

    if (!is_executor_state(L) || !lua_isstring(L, 2))
        return orig(L);

    size_t len = 0;
    const char* str = lua_tolstring(L, 2, &len);
    std::string scratch;
    std::string_view key = str ? sanitize_key_view(str, len, scratch) : std::string_view{};
    if (key.empty())
        return orig(L);

    const char* keyCStr = scratch.empty() ? key.data() : scratch.c_str();
    if (Reflection::try_push_overridden_property(L, 1, keyCStr))
        return 1;
    Reflection::ScopedScriptable scopedScriptable(L, 1, keyCStr);
    return orig(L);
}

void EnsureExtraIndexHook(lua_State* L, int udIndex)
{
    udIndex = lua_absindex(L, udIndex);
    if (!lua_getmetatable(L, udIndex))
        return;
    lua_rawgetfield(L, -1, "__index");
    if (lua_isfunction(L, -1))
    {
        Closure* idxCl = clvalue(luaA_toobject(L, -1));
        if (idxCl && idxCl->isC && idxCl->c.f != index_hook && idxCl->c.f != extra_index_hook)
        {
            std::unique_lock<std::shared_mutex> lk(g_extraIndexMutex);
            if (!g_extraIndexOriginals.contains(idxCl))
            {
                g_extraIndexOriginals[idxCl] = idxCl->c.f;
                idxCl->c.f = extra_index_hook;
            }
        }
    }
    lua_pop(L, 2);
}

bool IsInstanceNamecallFunction(lua_CFunction function)
{
    return function == namecall_hook || function == original_namecall;
}

bool IsInstanceMetamethodFunction(lua_CFunction function)
{
    return function == index_hook || function == original_index || function == newindex_hook ||
           function == original_newindex || function == namecall_hook || function == original_namecall;
}

void initialize_hooks(lua_State* L)
{
    LoadBlockListConfig();
    int original_top = lua_gettop(L);

    lua_getglobal(L, "game");

    luaL_getmetafield(L, -1, "__index");
    if (lua_type(L, -1) == LUA_TFUNCTION)
    {
        Closure* index_closure = clvalue(luaA_toobject(L, -1));
        if (original_index == nullptr)
            original_index = index_closure->c.f;
        index_closure->c.f = index_hook;
    }
    lua_pop(L, 1);

    luaL_getmetafield(L, -1, "__newindex");
    if (lua_type(L, -1) == LUA_TFUNCTION)
    {
        Closure* newindex_closure = clvalue(luaA_toobject(L, -1));
        if (original_newindex == nullptr)
            original_newindex = newindex_closure->c.f;
        newindex_closure->c.f = newindex_hook;
    }
    lua_pop(L, 1);

    luaL_getmetafield(L, -1, "__namecall");
    if (lua_type(L, -1) == LUA_TFUNCTION)
    {
        Closure* namecall_closure = clvalue(luaA_toobject(L, -1));
        if (original_namecall == nullptr)
            original_namecall = namecall_closure->c.f;
        namecall_closure->c.f = namecall_hook;
        if (namecall_closure->c.cont == nullptr)
            namecall_closure->c.cont = namecall_cont;
    }
    lua_pop(L, 1);

    lua_settop(L, original_top);
}

static int actor_hook(lua_State* L, lua_CFunction original, std::string_view key)
{
    if (!key.empty() && is_executor_state(L))
    {
        std::string scratch;
        RaiseIfBlocked(L, 1, sanitize_key_view(key.data(), key.size(), scratch));
    }
    return original(L);
}
static int actor_index_hook(lua_State* L)
{
    size_t len = 0;
    const char* str = lua_type(L, 2) == LUA_TSTRING ? lua_tolstring(L, 2, &len) : nullptr;
    return actor_hook(L, original_index, str ? std::string_view(str, len) : std::string_view{});
}
static int actor_namecall_hook(lua_State* L)
{
    return actor_hook(L, original_namecall,
                      L->namecall ? std::string_view(L->namecall->data, L->namecall->len) : std::string_view{});
}

bool InstallActorHooks(lua_State* L)
{
    const struct
    {
        const char* event;
        lua_CFunction original, thunk;
    } hooks[] = {{"__index", original_index, actor_index_hook}, {"__namecall", original_namecall, actor_namecall_hook}};

    const int top = lua_gettop(L);
    lua_getglobal(L, "game");
    for (const auto& hook : hooks)
    {
        bool installed = false;
        if (luaL_getmetafield(L, -1, hook.event) && lua_iscfunction(L, -1))
        {
            Closure* closure = clvalue(luaA_toobject(L, -1));
            if (hook.thunk && hook.original && closure->c.f == hook.original)
                closure->c.f = hook.thunk;
            installed = hook.thunk && closure->c.f == hook.thunk;
        }
        if (!installed)
        {
            lua_settop(L, top);
            return false;
        }
        lua_pop(L, 1);
    }
    lua_settop(L, top);
    return true;
}
