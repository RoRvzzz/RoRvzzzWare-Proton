#include "core/communication/communication.hpp"

#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "core/module_info.hpp"
#include "core/roblox/security/xorstr.hpp"
#include "core/scheduler/scheduler.hpp"

#include <cstring>
#include <filesystem>
#include <random>
#include <thread>

namespace
{
constexpr size_t kTokenBytes = 32;

std::string g_token;

std::string GenerateToken()
{
    static const char* const hex = "0123456789abcdef";
    std::random_device device;
    std::string token;
    token.reserve(kTokenBytes);
    for (size_t index = 0; index < kTokenBytes; ++index)
        token += hex[device() & 0xF];
    return token;
}

void WriteTokenFile(const std::string& token)
{
    char appdata[MAX_PATH]{};
    auto write_to = [&](const std::string& p) -> bool {
        HANDLE f = CreateFileA(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE)
            return false;
        DWORD written = 0;
        WriteFile(f, token.data(), static_cast<DWORD>(token.size()), &written, nullptr);
        CloseHandle(f);
        return true;
    };

    bool wrote = false;

    // Primary: the Orion root captured at startup (before stealth unlinks the
    // module). This is the only path that reliably resolves from the detached
    // server thread under Wine/Proton, where LOCALAPPDATA is empty and the
    // hidden module has no queryable file path.
    if (!Shared::workspace_folder.empty())
    {
        const std::string root = Shared::workspace_folder.parent_path().string();
        wrote |= write_to(root + XORSTR("\\port.token"));
    }

    if (GetEnvironmentVariableA("LOCALAPPDATA", appdata, MAX_PATH) && appdata[0] != '\0')
    {
        const std::string folder = std::string(appdata) + XORSTR("\\Orion");
        CreateDirectoryA(folder.c_str(), nullptr);
        wrote |= write_to(folder + XORSTR("\\port.token"));
    }

    // Also write the token next to this module. Under Wine/Proton the detached
    // server thread can observe an empty LOCALAPPDATA, so the module directory
    // is the reliable place for an on-demand client to read the port token.
    char modPath[MAX_PATH]{};
    HMODULE self = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&WriteTokenFile), &self) &&
        self && GetModuleFileNameA(self, modPath, MAX_PATH))
    {
        char* slash = std::strrchr(modPath, '\\');
        if (slash)
        {
            slash[1] = '\0';
            wrote |= write_to(std::string(modPath) + XORSTR("port.token"));
        }
    }

    if (!wrote)
        LOGF("Communication", "Could not write token file: %d", GetLastError());
}

bool TokenMatches(const char* received)
{
    if (g_token.size() != kTokenBytes)
        return false;

    unsigned char difference = 0;
    for (size_t index = 0; index < kTokenBytes; ++index)
        difference |= static_cast<unsigned char>(received[index]) ^ static_cast<unsigned char>(g_token[index]);
    return difference == 0;
}
}

bool ReadExactSocket(SOCKET Socket, void* Buffer, size_t Size)
{
    size_t Total = 0;
    char* Out = static_cast<char*>(Buffer);
    while (Total < Size)
    {
        int Received = recv(Socket, Out + Total, static_cast<int>(Size - Total), 0);
        if (Received <= 0)
            return false;

        Total += static_cast<size_t>(Received);
    }

    return true;
}

void TcpServer()
{
    WSADATA Wsa;
    if (WSAStartup(MAKEWORD(2, 2), &Wsa) != 0)
        return;

    SOCKET ListenSocket = INVALID_SOCKET;
    SOCKET ClientSocket = INVALID_SOCKET;

    addrinfo Hints{};
    addrinfo* Result = nullptr;

    Hints.ai_family = AF_INET;
    Hints.ai_socktype = SOCK_STREAM;
    Hints.ai_protocol = IPPROTO_TCP;
    Hints.ai_flags = AI_PASSIVE;

    if (getaddrinfo(ModuleInfo::CommHost, ModuleInfo::CommPort, &Hints, &Result) != 0)
    {
        WSACleanup();
        return;
    }

    ListenSocket = socket(Result->ai_family, Result->ai_socktype, Result->ai_protocol);
    if (ListenSocket == INVALID_SOCKET)
    {
        freeaddrinfo(Result);
        WSACleanup();
        return;
    }

    if (bind(ListenSocket, Result->ai_addr, static_cast<int>(Result->ai_addrlen)) == SOCKET_ERROR)
    {
        LOGF("Communication", "TCP bind failed: %d", WSAGetLastError());
        closesocket(ListenSocket);
        freeaddrinfo(Result);
        WSACleanup();
        return;
    }

    freeaddrinfo(Result);
    if (listen(ListenSocket, SOMAXCONN) == SOCKET_ERROR)
    {
        closesocket(ListenSocket);
        WSACleanup();
        return;
    }

    g_token = GenerateToken();
    WriteTokenFile(g_token);

    LOGF("Communication", "Listening on %s:%s", ModuleInfo::CommHost, ModuleInfo::CommPort);

    while (true)
    {
        ClientSocket = accept(ListenSocket, nullptr, nullptr);
        if (ClientSocket == INVALID_SOCKET)
        {
            Sleep(100);
            continue;
        }

        const DWORD rcvTimeoutMs = 3000;
        setsockopt(ClientSocket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcvTimeoutMs),
                   sizeof(rcvTimeoutMs));

        char ReceivedToken[kTokenBytes]{};
        if (!ReadExactSocket(ClientSocket, ReceivedToken, sizeof(ReceivedToken)) || !TokenMatches(ReceivedToken))
        {
            LOGF("Communication", "Rejected connection with a bad token");
            closesocket(ClientSocket);
            continue;
        }

        uint32_t NetLen = 0;
        if (!ReadExactSocket(ClientSocket, &NetLen, sizeof(NetLen)))
        {
            closesocket(ClientSocket);
            continue;
        }

        uint32_t ScriptLen = ntohl(NetLen);
        if (ScriptLen == 0 || ScriptLen > (8 * 1024 * 1024))
        {
            closesocket(ClientSocket);
            continue;
        }

        std::vector<char> Buffer(ScriptLen);
        if (!ReadExactSocket(ClientSocket, Buffer.data(), ScriptLen))
        {
            closesocket(ClientSocket);
            continue;
        }

        std::string Script(Buffer.data(), Buffer.size());
        task_scheduler::RequestExecution(Script);

        closesocket(ClientSocket);
    }

    closesocket(ListenSocket);
    WSACleanup();
}

void Communication::Initialize()
{
    std::thread(TcpServer).detach();
}
