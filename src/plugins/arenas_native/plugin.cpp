#include "runtime.h"
#include "host_role.h"
#include "pluginsdk/ifactory.h"
#include <atomic>
#include "vpc/interfaces.h"
#include "vstdlib/random.h"
#include "filesystem/filesystem.h"

// Dependencies of the SDK's tier1 and math libraries are host interfaces.
IUniformRandomStream* g_randomStream = nullptr;
static CFileSystem_Stdio* fileSystem = nullptr;
CFileSystem_Stdio* FileSystem() { return fileSystem; }

namespace
{
IPluginSystem* plugins = nullptr;
bool client = false;
bool server = false;
bool attached = false;
std::atomic<bool> registered{false};

void Log(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    plugins->CoreMsgV(LogType_t::LOG_INFO, LogLevel_t::LEVEL_CONSOLE,
        eDLL_T::COMMON, "sdk", format, args, 0, nullptr);
    va_end(args);
}

bool ChangeHooks(bool attach)
{
    if (DetourTransactionBegin() != NO_ERROR) return false;
    if (DetourUpdateThread(GetCurrentThread()) != NO_ERROR || !SpreadHooks(attach) ||
        (client && !ClientHooks(attach)))
    {
        DetourTransactionAbort();
        return false;
    }
    return DetourTransactionCommit() == NO_ERROR;
}

void OnWeaponClass(ScriptClassDescriptor_t* descriptor, bool isServer)
{
    if (!descriptor) return;
    registered = true;
    if (isServer) WeaponSpread_RegisterServerFunctions(descriptor);
    else WeaponSpread_RegisterClientFunctions(descriptor);
    Log("Registered %s weapon class extensions (%d typed methods)\n",
        isServer ? "server" : "client", descriptor->m_StrTypedFunctions.Count());
}

void OnClient(CSquirrelVM* vm) { registered = true; RegisterClient(vm); }
void OnUi(CSquirrelVM* vm) { registered = true; RegisterUi(vm); }
void OnServer(CSquirrelVM*) { LevelShutdown(true); }

using Event = PluginOperation_s::PluginCallback_e;
template<class F>
void Subscribe(Event event, const char* name, F function)
{
    PluginOperation_s op{PluginOperation_s::PluginCommand_e::PLUGIN_INSTALL_CALLBACK,
        event, name, reinterpret_cast<void*>(function)};
    plugins->RunOperation(&op);
}
} // namespace

extern "C" __declspec(dllexport) bool PluginInstance_OnLoad(const char*, const char* sdkModule)
{
    if (!sdkModule || attached) return false;
    const HMODULE sdk = GetModuleHandleA(sdkModule);
    const auto factory = sdk ? reinterpret_cast<InstantiateInterfaceFn>(GetProcAddress(sdk, "GetFactorySystem")) : nullptr;
    auto* interfaces = factory ? static_cast<IFactorySystem*>(factory()) : nullptr;
    if (!interfaces || strcmp(interfaces->GetVersion(), "VFactorySystem002")) return false;

    plugins = static_cast<IPluginSystem*>(interfaces->GetFactory(INTERFACEVERSION_PLUGINSYSTEM));
    g_vm = static_cast<CSquirrelVMBridge*>(interfaces->GetFactory(SQUIRRELVM_BRIDGE_INTERFACE_VERSION));
    g_host = static_cast<const PluginGameServices*>(interfaces->GetFactory(PLUGIN_GAME_SERVICES_VERSION));
    if (!plugins || !g_vm || !g_host) return false;

    const auto role = arenas::HostRole::FromModule(sdkModule);
    client = role.client;
    server = role.server;
    if ((!client && !server) || (client && !g_host->ClientEntities)) return false;

    fileSystem = static_cast<CFileSystem_Stdio*>(interfaces->GetFactory(BASEFILESYSTEM_INTERFACE_VERSION));
    g_randomStream = static_cast<IUniformRandomStream*>(interfaces->GetFactory(VENGINE_RANDOM_INTERFACE_VERSION));
    if (!fileSystem || !g_host->InMainThread || !g_host->GetScriptEntity) return false;
    g_GameDll.InitFromBase(reinterpret_cast<QWORD>(GetModuleHandleW(nullptr)));
    if (!WeaponSpread_DiscoverFunctions(client, server))
    {
        Log("Unsupported spread functions for %s\n", sdkModule);
        return false;
    }
    if (client)
    {
        if (!g_host->ClientTrace || !g_host->ValidViewSlot || !g_host->RuiFunctions ||
            !g_host->RuiTracker || !g_host->PakState || !g_host->PakGuid) return false;
        DiscoverClient();
    }
    if (!ChangeHooks(true))
    {
        Log("Required native hooks unavailable for %s\n", sdkModule);
        return false;
    }
    attached = true;
    Subscribe(Event::OnRegisterWeaponClass, "ArenasNative_WeaponClass", OnWeaponClass);
    Subscribe(Event::OnLevelShutdown, "ArenasNative_Shutdown", LevelShutdown);
    if (server) Subscribe(Event::OnRegisterServerScriptFunctions, "ArenasNative_Server", OnServer);
    if (client)
    {
        Subscribe(Event::OnRegisterClientScriptFunctions, "ArenasNative_Client", OnClient);
        Subscribe(Event::OnRegisterUIScriptFunctions, "ArenasNative_UI", OnUi);
        Subscribe(Event::OnClientFrameStage, "ArenasNative_Frame", FrameStage);
        Subscribe(Event::OnParticleSystemInit, "ArenasNative_Particles", ClientParticle_ClearViewModelTraces);
        Subscribe(Event::OnRuiDraw, "ArenasNative_Rui", Rui_AfterDraw);
    }
    Log("Arenas native support loaded for %s\n", sdkModule);
    return true;
}

extern "C" __declspec(dllexport) bool PluginInstance_OnUnload()
{
    if (!attached) return true;
    // Script closures and the native class tables retain function addresses.
    // The SDK keeps a refused module loaded until process exit.
    if (registered.load() || !ChangeHooks(false)) return false;
    attached = false;
    return true;
}
