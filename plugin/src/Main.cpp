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
//              On game 2.51 Push is inlined into its 28 callers. Every one of them allocates its
//              request from PoolGMPL_MappinDynamic first, so the hook sits on that allocator and
//              empties a nearly full queue into the kept list. Kept requests are then older than
//              the queued ones, and Pop serves them first.
//
//              MappinSystem.TrackMappinByID(id, opt force) gives script the engine's queued
//              SetMappinTracked, which the game binds to nothing. Its request rides the same queue
//              as RegisterMappin, so a pin registered and tracked in the same frame is flagged once
//              it exists and the GPS builds its route without the world map being opened. force
//              re-flags a pin whose id the slot already holds, as after a save loads.
//              MapWaypointBugFixes_Version() returns the version as major * 10000 + minor * 100 + patch.
//
//              When the tracked slot changes, the next frame on the main thread runs
//              MWBF_SyncWaypointVisibility on every waypoint marker, which re-checks whether it is
//              still the tracked pin. A script UntrackMappin on a pin that stays registered sends its
//              marker controllers no update of their own. On 2.5 the change comes from a hook on
//              MappinSystem::ChangeTracking_Internal; on 2.51 that is inlined, so the hooks are on
//              OnMappinTracked and OnMappinUntracked, which it calls after writing the slot. Marker controllers update on several job threads, so the list of them is
//              kept here behind a lock, which script does not have.
// Mod Version: 1.2.1
// Credits: Spuddeh. Fixes a base-game (vanilla) bug.
// ======================================================================================
#include <Windows.h>

#include <RED4ext/RED4ext.hpp>
#include <RED4ext/Scripting/Natives/Generated/game/NewMappinID.hpp>
#include <RED4ext/Scripting/Utils.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <vector>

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
// Resolve ends the process on a hash the running build lacks, so each group marked with a build is
// resolved on that build only.
namespace Fn
{
// ?Push@?$MultipleProducersSingleConsumerLockFreeQueue@V?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@red@@$0BAAA@@red@@QEAA_N$$QEAV?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@2@@Z
// 2.5 only.
constexpr std::uint32_t Push = 0x0B4A5D27;
using Push_t = bool (*)(void* aQueue, Request* aRequest);

// ?Pop@?$MultipleProducersSingleConsumerLockFreeQueue@V?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@red@@$0BAAA@@red@@QEAA_NAEAV?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@2@@Z
constexpr std::uint32_t Pop = 0x05FD5C5E;
using Pop_t = bool (*)(void* aQueue, Request* aOut);

// ??1?$SharedStorage@UIMappinRequest@mappins@game@@VAtomicSharedStorage@internal@red@@X@red@@QEAA@XZ
// 2.5 only.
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
// the queued TrackRequest, TrackDelamainMappin. 2.5 only.
constexpr std::uint32_t ChangeTracking = 0x72E71C0D;
using ChangeTracking_t = void (*)(void* aSystem, std::uint64_t aOld, std::uint64_t aNew, bool aForce);

// MappinSystem::OnMappinTracked(id) and OnMappinUntracked(id). 2.51 only.
constexpr std::uint32_t OnTracked = 1089345531;
constexpr std::uint32_t OnUntracked = 2069174494;
using OnTracking_t = void (*)(void* aSystem, std::uint64_t aId);

// ??$Invoke@VPoolGMPL_MappinDynamic@game@@@AllocateStaticPool@internal@memory@red@@SAPEAXIII@Z
// 2.51 only. The compiler passes the size alone.
constexpr std::uint32_t AllocateDynamic = 393355617;
using AllocateDynamic_t = void* (*)(std::uint32_t aSize);

// ??0MappinSystem@mappins@game@@QEAA@XZ
constexpr std::uint32_t Construct = 12651829;
using Construct_t = void* (*)(void* aSystem);

// ?InternalRelease@AtomicSharedStorage@internal@red@@AEAA_NXZ
// Drops one reference; true when it was the last and the instance is the caller's to delete.
constexpr std::uint32_t InternalRelease = 2816742918;
using InternalRelease_t = bool (*)(Request* aRequest);
} // namespace Fn

Fn::Push_t g_push = nullptr;
Fn::Pop_t g_pop = nullptr;
Fn::Release_t g_release = nullptr;
Fn::Destroy_t g_destroy = nullptr;
Fn::SetMappinTracked_t g_setMappinTracked = nullptr;
Fn::ChangeTracking_t g_changeTracking = nullptr;
Fn::OnTracking_t g_onTracked = nullptr;
Fn::OnTracking_t g_onUntracked = nullptr;
Fn::AllocateDynamic_t g_allocateDynamic = nullptr;
Fn::Construct_t g_construct = nullptr;
Fn::InternalRelease_t g_internalRelease = nullptr;

// MappinSystem on 2.51: the request queue, and in it the count of queued requests.
constexpr std::size_t kQueue = 0x2C0;
constexpr std::size_t kQueueCount = 0x18080;
// Emptying starts below the 4,096 slots because other threads can push between the check and the push.
constexpr std::int32_t kNearlyFull = 3072;

bool g_is250 = false;
std::atomic<std::uint8_t*> g_system{nullptr};  // 2.51 only

// Set wherever the slot changes, which may be off the main thread; read once a frame on it.
std::atomic<bool> g_slotChanged{false};

// Every marker controller that has shown a custom-position waypoint. Controllers are pooled, so the
// list stays small; entries whose controller is gone are dropped as it is used.
std::mutex g_markersLock;
std::vector<RED4ext::WeakHandle<RED4ext::IScriptable>> g_markers;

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

// What ~SharedStorage does, which 2.51 inlines: the instance names its allocator, is destructed without
// being freed, and its block goes back to that allocator.
void ReleaseRequest(Request& aRequest)
{
    if (g_release)
    {
        g_release(&aRequest);
        return;
    }
    if (!g_internalRelease(&aRequest) || !aRequest.instance)
        return;

    struct Block
    {
        void* address;
        std::uint64_t size;
    };
    void* const instance = aRequest.instance;
    auto** const type = *static_cast<void***>(instance);
    void* const allocator = reinterpret_cast<void* (*)(void*)>(type[0])(instance);
    reinterpret_cast<void (*)(void*, std::uint32_t)>(type[1])(instance, 0);
    Block block{instance, 0};
    reinterpret_cast<void (*)(void*, Block*)>((*static_cast<void***>(allocator))[4])(allocator, &block);
}

// 2.51. The lock covers the queue's Pop as well as the kept list, so a request being moved from one to
// the other cannot be overtaken. No request runs or is released under it.
bool PopDetour251(void* aQueue, Request* aOut)
{
    Request next{};
    {
        std::lock_guard guard(g_lock);
        const auto it = g_kept.find(aQueue);
        if (it != g_kept.end() && !it->second.empty())
        {
            next = it->second.front();
            it->second.pop_front();
            ++g_recoveredThisBurst;
            if (it->second.empty())
            {
                g_sdk->logger->InfoF(g_handle, "Delivered %zu mappin requests kept from a nearly full queue",
                                     g_recoveredThisBurst);
                g_recoveredThisBurst = 0;
            }
        }
        else if (!g_pop(aQueue, &next))
        {
            return false;
        }
    }

    Request previous = *aOut;
    *aOut = next;
    if (previous.instance || previous.refCount)
        ReleaseRequest(previous);
    return true;
}

// 2.51. A general mappin allocator with callers that push nothing, so the usual path is one compare.
void* AllocateDynamicDetour(std::uint32_t aSize)
{
    if (std::uint8_t* const system = g_system.load(std::memory_order_acquire))
    {
        void* const queue = system + kQueue;
        const auto* count = reinterpret_cast<const volatile std::int32_t*>(system + kQueue + kQueueCount);
        if (*count >= kNearlyFull)
        {
            std::lock_guard guard(g_lock);
            auto& kept = g_kept[queue];
            for (Request request{}; *count > 0 && g_pop(queue, &request); request = {})
                kept.push_back(request);
        }
    }
    return g_allocateDynamic(aSize);
}

void* ConstructDetour(void* aSystem)
{
    void* const result = g_construct(aSystem);
    g_system.store(static_cast<std::uint8_t*>(aSystem), std::memory_order_release);
    return result;
}

void DestroyDetour(void* aQueue)
{
    std::deque<Request> orphans;
    {
        std::lock_guard guard(g_lock);
        std::uint8_t* system = static_cast<std::uint8_t*>(aQueue) - kQueue;
        g_system.compare_exchange_strong(system, nullptr, std::memory_order_acq_rel);
        const auto it = g_kept.find(aQueue);
        if (it != g_kept.end())
        {
            orphans.swap(it->second);
            g_kept.erase(it);
            if (g_is250)
                g_keptCount.fetch_sub(orphans.size(), std::memory_order_release);
        }
    }
    for (auto& request : orphans)
        ReleaseRequest(request);
    g_destroy(aQueue);
}

void ChangeTrackingDetour(void* aSystem, std::uint64_t aOld, std::uint64_t aNew, bool aForce)
{
    g_changeTracking(aSystem, aOld, aNew, aForce);
    g_slotChanged.store(true, std::memory_order_release);
}

void OnTrackedDetour(void* aSystem, std::uint64_t aId)
{
    g_onTracked(aSystem, aId);
    g_slotChanged.store(true, std::memory_order_release);
}

void OnUntrackedDetour(void* aSystem, std::uint64_t aId)
{
    g_onUntracked(aSystem, aId);
    g_slotChanged.store(true, std::memory_order_release);
}

// Script runs outside the lock: a marker it touches may register another one.
bool SyncMarkers(RED4ext::CGameApplication*)
{
    if (!g_slotChanged.exchange(false, std::memory_order_acq_rel))
        return false;

    std::vector<RED4ext::Handle<RED4ext::IScriptable>> live;
    {
        std::lock_guard guard(g_markersLock);
        std::erase_if(g_markers, [](const auto& aMarker) { return aMarker.Expired(); });
        live.reserve(g_markers.size());
        for (const auto& marker : g_markers)
            live.push_back(marker.Lock());
    }
    for (const auto& marker : live)
    {
        if (!marker)
            continue;
        if (auto* sync = marker->GetType()->GetFunction("MWBF_SyncWaypointVisibility"))
            RED4ext::ExecuteFunction(marker.GetPtr(), sync, nullptr);
    }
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
    const auto destroy = []
    {
        return Hook(Fn::Destroy, reinterpret_cast<void*>(&DestroyDetour), reinterpret_cast<void**>(&g_destroy),
                    "~MultipleProducersSingleConsumerLockFreeQueue");
    };
    if (g_is250)
    {
        return Resolve(g_release, Fn::Release, "SharedStorage<IMappinRequest>::~SharedStorage") &&
               Hook(Fn::Push, reinterpret_cast<void*>(&PushDetour), reinterpret_cast<void**>(&g_push), "Push") &&
               Hook(Fn::Pop, reinterpret_cast<void*>(&PopDetour), reinterpret_cast<void**>(&g_pop), "Pop") &&
               destroy() &&
               Hook(Fn::ChangeTracking, reinterpret_cast<void*>(&ChangeTrackingDetour),
                    reinterpret_cast<void**>(&g_changeTracking), "MappinSystem::ChangeTracking_Internal");
    }
    // The constructor goes last: until it runs, the allocator hook has no queue and does nothing.
    return Resolve(g_internalRelease, Fn::InternalRelease, "AtomicSharedStorage::InternalRelease") &&
           Hook(Fn::Pop, reinterpret_cast<void*>(&PopDetour251), reinterpret_cast<void**>(&g_pop), "Pop") &&
           destroy() &&
           Hook(Fn::OnTracked, reinterpret_cast<void*>(&OnTrackedDetour), reinterpret_cast<void**>(&g_onTracked),
                "MappinSystem::OnMappinTracked") &&
           Hook(Fn::OnUntracked, reinterpret_cast<void*>(&OnUntrackedDetour),
                reinterpret_cast<void**>(&g_onUntracked), "MappinSystem::OnMappinUntracked") &&
           Hook(Fn::AllocateDynamic, reinterpret_cast<void*>(&AllocateDynamicDetour),
                reinterpret_cast<void**>(&g_allocateDynamic), "AllocateStaticPool<PoolGMPL_MappinDynamic>") &&
           Hook(Fn::Construct, reinterpret_cast<void*>(&ConstructDetour), reinterpret_cast<void**>(&g_construct),
                "MappinSystem::MappinSystem");
}

constexpr std::int32_t kVersion = 1 * 10000 + 2 * 100 + 1;

// The script context of a MappinSystem native is the system itself: vanilla's UntrackMappin native
// jumps straight to MappinSystem::UntrackMappin with it.
void TrackMappinByID(RED4ext::IScriptable* aContext, RED4ext::CStackFrame* aFrame, void* aOut, const RED4ext::rtti::IType*)
{
    RED4ext::game::NewMappinID id{};
    bool force = false;
    RED4ext::GetParameter(aFrame, &id);
    RED4ext::GetParameter(aFrame, &force);
    aFrame->code++;

    if (aContext && id.value != 0)
        g_setMappinTracked(aContext, id.value, force);
}

// Global native for ArrivalPhantomFix.reds, called from whichever job thread updates the marker.
void AddWaypointMarker(RED4ext::IScriptable*, RED4ext::CStackFrame* aFrame, void*, const RED4ext::rtti::IType*)
{
    RED4ext::Handle<RED4ext::IScriptable> marker;
    RED4ext::GetParameter(aFrame, &marker);
    aFrame->code++;
    if (!marker)
        return;

    std::lock_guard guard(g_markersLock);
    std::erase_if(g_markers, [](const auto& aMarker) { return aMarker.Expired(); });
    g_markers.emplace_back(marker);
}

void Version(RED4ext::IScriptable*, RED4ext::CStackFrame* aFrame, std::int32_t* aOut, const RED4ext::rtti::IType*)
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

    auto* add = RED4ext::CGlobalFunction::Create("MWBF_AddWaypointMarker", "MWBF_AddWaypointMarker", &AddWaypointMarker);
    add->flags.isNative = true;
    add->AddParam("handle:IScriptable", "marker");
    rtti->RegisterFunction(add);

    auto* version = RED4ext::CGlobalFunction::Create("MapWaypointBugFixes.Tracking.MapWaypointBugFixes_Version",
                                                     "MapWaypointBugFixes_Version", &Version);
    version->flags.isNative = true;
    version->SetReturnType("Int32");
    rtti->RegisterFunction(version);
}

// The running game's file version, which RED4ext compares with the one a plugin declares.
RED4ext::v1::FileVer GameFileVersion()
{
    const HMODULE image = GetModuleHandleW(nullptr);
    const HRSRC found = FindResourceW(image, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16));  // RT_VERSION
    const HGLOBAL loaded = found ? LoadResource(image, found) : nullptr;
    const auto* data = loaded ? static_cast<const std::uint8_t*>(LockResource(loaded)) : nullptr;
    const std::size_t size = found ? SizeofResource(image, found) : 0;
    for (std::size_t i = 0; data && i + sizeof(VS_FIXEDFILEINFO) <= size; i += sizeof(DWORD))
    {
        VS_FIXEDFILEINFO info;
        std::memcpy(&info, data + i, sizeof(info));
        if (info.dwSignature == 0xFEEF04BD)
        {
            return RED4EXT_V1_FILEVER(HIWORD(info.dwFileVersionMS), LOWORD(info.dwFileVersionMS),
                                      HIWORD(info.dwFileVersionLS), LOWORD(info.dwFileVersionLS));
        }
    }
    return RED4EXT_V1_FILEVER(0, 0, 0, 0);
}

bool Is250()
{
    const RED4ext::v1::FileVer game = GameFileVersion();
    const RED4ext::v1::FileVer v250 = RED4EXT_V1_RUNTIME_VERSION_2_50;
    return game.major == v250.major && game.minor == v250.minor && game.build == v250.build &&
           game.revision == v250.revision;
}
} // namespace

RED4EXT_C_EXPORT bool RED4EXT_CALL Main(RED4ext::v1::PluginHandle aHandle, RED4ext::v1::EMainReason aReason,
                                        const RED4ext::v1::Sdk* aSdk)
{
    if (aReason == RED4ext::v1::EMainReason::Load)
    {
        g_handle = aHandle;
        g_sdk = aSdk;
        g_is250 = Is250();
        if (!AttachHooks() || !Resolve(g_setMappinTracked, Fn::SetMappinTracked, "MappinSystem::SetMappinTracked"))
            return false;
        RED4ext::CRTTISystem::Get()->AddPostRegisterCallback(&RegisterNatives);
        static RED4ext::v1::GameState running{.OnEnter = nullptr, .OnUpdate = SyncMarkers, .OnExit = nullptr};
        aSdk->gameStates->Add(aHandle, RED4ext::EGameStateType::Running, &running);
        return true;
    }
    return true;
}

RED4EXT_C_EXPORT void RED4EXT_CALL Query(RED4ext::v1::PluginInfo* aInfo)
{
    aInfo->name = L"MapWaypointBugFixes";
    aInfo->author = L"Spuddeh";
    aInfo->version = RED4EXT_V1_SEMVER(1, 2, 1);
    // RED4ext loads a plugin only on the exact version it declares, and this one supports two: 2.5 is
    // declared on 2.5, and 2.51 everywhere else, so any other game still refuses it.
    aInfo->runtime = Is250() ? RED4EXT_V1_RUNTIME_VERSION_2_50 : RED4EXT_V1_RUNTIME_VERSION_2_51;
    aInfo->sdk = RED4EXT_V1_SDK_VERSION_CURRENT;
}

RED4EXT_C_EXPORT std::uint32_t RED4EXT_CALL Supports()
{
    return RED4EXT_API_VERSION_1;
}
