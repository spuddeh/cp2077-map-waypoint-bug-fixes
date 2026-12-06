// ======================================================================================
// Mod Name: Map Waypoint Bug Fixes
// File: plugin/src/Main.cpp
// Author: Spuddeh
// Description: MappinSystem sends every mappin add/remove request through a 4096-slot
//              red::MultipleProducersSingleConsumerLockFreeQueue. Nothing drains it while a save
//              loads, and once it is full Push returns false; the Register* callers ignore that,
//              so the request is destroyed and its mappin never exists. The fast-travel rebuild
//              is queued last, so its pins go first.
//
//              Push keeps every request the queue refuses, in order, and Pop hands them to the
//              consumer once the queue runs dry. While anything is kept, new requests are kept
//              behind it, so the consumer sees requests in the order they were made.
//
//              MappinSystem.TrackMappinByID(id, opt force) gives script the engine's queued
//              SetMappinTracked, which the game binds to nothing. Its request rides the same queue
//              as RegisterMappin, so a pin registered and tracked in the same frame is flagged once
//              it exists and the GPS builds its route without the world map being opened. force
//              re-flags a pin whose id the slot already holds, as after a save loads.
//              MapWaypointBugFixes_Version() returns the version as major * 10000 + minor * 100 + patch.
//
//              Every change of the tracked slot goes through MappinSystem::ChangeTracking_Internal.
//              The hook marks it, and the next frame on the main thread calls the script's
//              MWBFTrackedSlotListener.OnTrackedSlotChanged, so waypoint markers re-check whether they are
//              still the tracked pin. A script UntrackMappin on a pin that stays registered sends its
//              marker controllers no update of their own.
// Mod Version: 1.2.0
// Credits: Spuddeh. Fixes a base-game (vanilla) bug.
// ======================================================================================
#include <RED4ext/RED4ext.hpp>
#include <RED4ext/Scripting/Natives/Generated/game/NewMappinID.hpp>
#include <RED4ext/Scripting/Utils.hpp>

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <unordered_map>

namespace
{
RED4ext::v1::PluginHandle g_handle = nullptr;
const RED4ext::v1::Sdk* g_sdk = nullptr;

// red::SharedStorage<game::mappins::IMappinRequest, AtomicSharedStorage>: an instance pointer and a
// reference-count pointer. Moving one is copying both and nulling the source, which is what the
// engine's own Push and Pop do with it.
struct Request
{
    void* instance;
    void* refCount;
};
static_assert(sizeof(Request) == 16);

// Name hash -> function. The comment above each is the mangled name the hash belongs to.
namespace Fn
{
// ?Push@?$MultipleProducersSingleConsumerLockFreeQueue@V?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@red@@$0BAAA@@red@@QEAA_N$$QEAV?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@2@@Z
constexpr std::uint32_t Push = 0x0B4A5D27;
using Push_t = bool (*)(void* aQueue, Request* aRequest);

// ?Pop@?$MultipleProducersSingleConsumerLockFreeQueue@V?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@red@@$0BAAA@@red@@QEAA_NAEAV?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@2@@Z
constexpr std::uint32_t Pop = 0x05FD5C5E;
using Pop_t = bool (*)(void* aQueue, Request* aOut);

// ??1?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@red@@QEAA@XZ
constexpr std::uint32_t Release = 0xF7D023D1;
using Release_t = void (*)(Request* aRequest);

// ??1?$MultipleProducersSingleConsumerLockFreeQueue@V?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@red@@$0BAAA@@red@@QEAA@XZ
constexpr std::uint32_t Destroy = 0xAF3E3A1F;
using Destroy_t = void (*)(void* aQueue);

// ?SetMappinTracked@MappinSystem@mappins@game@@EEAAXVNewMappinID@3@_N@Z
// Queues a mappins::TrackRequest {id, system, force}; the id travels by value.
constexpr std::uint32_t SetMappinTracked = 0x9010191B;
using SetMappinTracked_t = void (*)(void* aSystem, std::uint64_t aId, bool aForce);

// MappinSystem::ChangeTracking_Internal(old, new, force). Its callers: TrackMappin, UntrackMappin,
// the queued TrackRequest, TrackDelamainMappin.
constexpr std::uint32_t ChangeTracking = 0x72E71C0D;
using ChangeTracking_t = void (*)(void* aSystem, std::uint64_t aOld, std::uint64_t aNew, bool aForce);
} // namespace Fn

Fn::Push_t g_push = nullptr;
Fn::Pop_t g_pop = nullptr;
Fn::Release_t g_release = nullptr;
Fn::Destroy_t g_destroy = nullptr;
Fn::SetMappinTracked_t g_setMappinTracked = nullptr;
Fn::ChangeTracking_t g_changeTracking = nullptr;

// Set wherever the slot changes, which may be off the main thread; read once a frame on it.
std::atomic<bool> g_slotChanged{false};
// A script class's static functions are not in its RTTI function lists, so the callback is an
// instance method on an object the plugin creates once and keeps.
RED4ext::CBaseFunction* g_onSlotChanged = nullptr;
void* g_slotListener = nullptr;
bool g_onSlotChangedResolved = false;

// Kept requests per queue. Only MappinSystem owns a queue of this type, but keying by queue keeps
// a second instance correct instead of crossing their requests.
std::mutex g_lock;
std::unordered_map<void*, std::deque<Request>> g_kept;
std::atomic<std::size_t> g_keptCount{0};
std::size_t g_recoveredThisBurst = 0;

bool PushDetour(void* aQueue, Request* aRequest)
{
    if (g_keptCount.load(std::memory_order_acquire) == 0 && g_push(aQueue, aRequest))
        return true;

    std::lock_guard guard(g_lock);
    g_kept[aQueue].push_back(*aRequest);
    aRequest->instance = nullptr;
    aRequest->refCount = nullptr;
    g_keptCount.fetch_add(1, std::memory_order_release);
    return true;
}

bool PopDetour(void* aQueue, Request* aOut)
{
    if (g_pop(aQueue, aOut))
        return true;
    if (g_keptCount.load(std::memory_order_acquire) == 0)
        return false;

    Request next{};
    {
        std::lock_guard guard(g_lock);
        const auto it = g_kept.find(aQueue);
        if (it == g_kept.end() || it->second.empty())
            return false;
        next = it->second.front();
        it->second.pop_front();
        g_keptCount.fetch_sub(1, std::memory_order_release);
        ++g_recoveredThisBurst;
        if (it->second.empty())
        {
            g_sdk->logger->InfoF(g_handle, "Recovered %zu mappin requests the queue refused",
                                 g_recoveredThisBurst);
            g_recoveredThisBurst = 0;
        }
    }

    // The engine's Pop releases whatever the out slot held before it moves the request in.
    Request previous = *aOut;
    *aOut = next;
    if (previous.instance || previous.refCount)
        g_release(&previous);
    return true;
}

void DestroyDetour(void* aQueue)
{
    std::deque<Request> orphans;
    {
        std::lock_guard guard(g_lock);
        const auto it = g_kept.find(aQueue);
        if (it != g_kept.end())
        {
            orphans.swap(it->second);
            g_kept.erase(it);
            g_keptCount.fetch_sub(orphans.size(), std::memory_order_release);
        }
    }
    for (auto& request : orphans)
        g_release(&request);
    g_destroy(aQueue);
}

void ChangeTrackingDetour(void* aSystem, std::uint64_t aOld, std::uint64_t aNew, bool aForce)
{
    g_changeTracking(aSystem, aOld, aNew, aForce);
    g_slotChanged.store(true, std::memory_order_release);
}

bool NotifySlotChanged(RED4ext::CGameApplication*)
{
    if (!g_slotChanged.exchange(false, std::memory_order_acq_rel))
        return false;

    if (!g_onSlotChangedResolved)
    {
        g_onSlotChangedResolved = true;
        if (auto* listener = RED4ext::CRTTISystem::Get()->GetClass("MWBFTrackedSlotListener"))
        {
            g_onSlotChanged = listener->GetFunction("OnTrackedSlotChanged");
            if (g_onSlotChanged)
                g_slotListener = listener->CreateInstance(true);
        }
        if (!g_onSlotChanged || !g_slotListener)
            g_sdk->logger->Error(g_handle, "MWBFTrackedSlotListener.OnTrackedSlotChanged is missing; "
                                           "an untracked waypoint keeps its marker until the HUD updates it");
    }
    if (g_onSlotChanged && g_slotListener)
        RED4ext::ExecuteFunction(g_slotListener, g_onSlotChanged, nullptr);
    return false;
}

template<typename T>
bool Resolve(T& aOut, std::uint32_t aHash, const char* aName)
{
    aOut = reinterpret_cast<T>(RED4ext::UniversalRelocBase::Resolve(aHash));
    if (!aOut)
        g_sdk->logger->ErrorF(g_handle, "%s did not resolve", aName);
    return aOut != nullptr;
}

bool Hook(std::uint32_t aHash, void* aDetour, void** aOriginal, const char* aName)
{
    const auto target = RED4ext::UniversalRelocBase::Resolve(aHash);
    if (!target || !g_sdk->hooking->Attach(g_handle, reinterpret_cast<void*>(target), aDetour, aOriginal))
    {
        g_sdk->logger->ErrorF(g_handle, "Hooking %s failed", aName);
        return false;
    }
    return true;
}

bool AttachHooks()
{
    if (!Resolve(g_release, Fn::Release, "SharedStorage<IMappinRequest>::~SharedStorage"))
        return false;
    return Hook(Fn::Push, reinterpret_cast<void*>(&PushDetour), reinterpret_cast<void**>(&g_push), "Push") &&
           Hook(Fn::Pop, reinterpret_cast<void*>(&PopDetour), reinterpret_cast<void**>(&g_pop), "Pop") &&
           Hook(Fn::Destroy, reinterpret_cast<void*>(&DestroyDetour), reinterpret_cast<void**>(&g_destroy),
                "~MultipleProducersSingleConsumerLockFreeQueue") &&
           Hook(Fn::ChangeTracking, reinterpret_cast<void*>(&ChangeTrackingDetour),
                reinterpret_cast<void**>(&g_changeTracking), "MappinSystem::ChangeTracking_Internal");
}
constexpr std::int32_t kVersion = 1 * 10000 + 2 * 100 + 0;

// The script context of a MappinSystem native is the system itself: vanilla's UntrackMappin native
// jumps straight to MappinSystem::UntrackMappin with it.
void TrackMappinByID(RED4ext::IScriptable* aContext, RED4ext::CStackFrame* aFrame, void* aOut, std::int64_t)
{
    RED4ext::game::NewMappinID id{};
    bool force = false;
    RED4ext::GetParameter(aFrame, &id);
    RED4ext::GetParameter(aFrame, &force);
    aFrame->code++;

    if (aContext && id.value != 0)
        g_setMappinTracked(aContext, id.value, force);
}

void Version(RED4ext::IScriptable*, RED4ext::CStackFrame* aFrame, std::int32_t* aOut, std::int64_t)
{
    aFrame->code++;
    if (aOut)
        *aOut = kVersion;
}

// Registered after every type exists, so the class is there to extend. CET reads a native's return
// value correctly only when it is registered here rather than in the register callback.
void RegisterNatives()
{
    auto* rtti = RED4ext::CRTTISystem::Get();

    auto* mappinSystem = rtti->GetClass("gamemappinsMappinSystem");
    if (!mappinSystem)
    {
        g_sdk->logger->Error(g_handle, "gamemappinsMappinSystem is not registered; TrackMappinByID is unavailable");
    }
    else
    {
        RED4ext::CBaseFunction::Flags flags{};
        flags.isNative = true;
        flags.isFinal = true;
        auto* track = RED4ext::CClassFunction::Create(mappinSystem, "TrackMappinByID", "TrackMappinByID",
                                                      &TrackMappinByID, flags);
        track->AddParam("gameNewMappinID", "id");
        track->AddParam("Bool", "force", false, true);
        mappinSystem->RegisterFunction(track);
    }

    auto* version = RED4ext::CGlobalFunction::Create("MapWaypointBugFixes.Tracking.MapWaypointBugFixes_Version",
                                                     "MapWaypointBugFixes_Version", &Version);
    version->flags.isNative = true;
    version->SetReturnType("Int32");
    rtti->RegisterFunction(version);
}
} // namespace

RED4EXT_C_EXPORT bool RED4EXT_CALL Main(RED4ext::v1::PluginHandle aHandle, RED4ext::v1::EMainReason aReason,
                                        const RED4ext::v1::Sdk* aSdk)
{
    if (aReason == RED4ext::v1::EMainReason::Load)
    {
        g_handle = aHandle;
        g_sdk = aSdk;
        if (!AttachHooks() || !Resolve(g_setMappinTracked, Fn::SetMappinTracked, "MappinSystem::SetMappinTracked"))
            return false;
        RED4ext::CRTTISystem::Get()->AddPostRegisterCallback(&RegisterNatives);
        static RED4ext::v1::GameState running{.OnEnter = nullptr, .OnUpdate = NotifySlotChanged, .OnExit = nullptr};
        aSdk->gameStates->Add(aHandle, RED4ext::EGameStateType::Running, &running);
        return true;
    }
    return true;
}

RED4EXT_C_EXPORT void RED4EXT_CALL Query(RED4ext::v1::PluginInfo* aInfo)
{
    aInfo->name = L"MapWaypointBugFixes";
    aInfo->author = L"Spuddeh";
    aInfo->version = RED4EXT_V1_SEMVER(1, 2, 0);
    // Registering natives uses the SDK's RTTI types, whose layouts belong to one game build, so the DLL
    // declares the build its pinned SDK targets and RED4ext refuses it on any other.
    aInfo->runtime = RED4EXT_V1_RUNTIME_VERSION_LATEST;
    aInfo->sdk = RED4EXT_V1_SDK_VERSION_CURRENT;
}

RED4EXT_C_EXPORT std::uint32_t RED4EXT_CALL Supports()
{
    return RED4EXT_API_VERSION_1;
}
