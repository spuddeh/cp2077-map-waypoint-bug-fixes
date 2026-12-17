# Changelog — Map Waypoint Bug Fixes

## [1.2.1] - 2026-12-18

- **[MapWaypointBugFixes] [plugin/src/Main.cpp] v1.2.1**:
    - [Fix] Waypoint marker controllers are kept in the plugin behind a mutex (global native
      `MWBF_AddWaypointMarker`). Controllers update on several job threads, and the script array that held
      them had no lock: access violation in `MWBFWaypointMarkers.Add`. After a tracked-slot change the
      plugin calls `MWBF_SyncWaypointVisibility` on each live controller, on the main thread.
    - [New] Game 2.51, from the same DLL: `Query` declares 2.5 on 2.5 and 2.51 on anything else. 2.51
      inlines `Push`, `~SharedStorage<IMappinRequest>` and `ChangeTracking_Internal`. The queue is
      emptied into the kept list at 3,072 requests from a hook on
      `AllocateStaticPool::Invoke<PoolGMPL_MappinDynamic>` (393355617), which all 28 pushers call first,
      and `Pop` serves the kept list first. Slot changes come from `OnMappinTracked` (1089345531) and
      `OnMappinUntracked` (2069174494). 2.5 keeps its own hooks.
    - [Change] RED4ext.SDK `a8387fdd`, builds.json game `2.5-2.51`.
- **[MapWaypointBugFixes] [r6/scripts/MapWaypointBugFixes/ArrivalPhantomFix.reds] v1.2.1**:
    - [Refactor] `MWBFWaypointMarkers` and `MWBFTrackedSlotListener` removed; a controller registers with
      `MWBF_AddWaypointMarker`.

## [1.2.0] - 2026-12-07

- **[MapWaypointBugFixes] [plugin/src/Main.cpp] v1.2.0**:
    - [New] `MappinSystem.TrackMappinByID(id, opt force)`, a native registered on
      `gamemappinsMappinSystem`, calls the engine's queued `MappinSystem::SetMappinTracked`
      (`0x9010191B`). The request rides the mappin request queue behind `RegisterMappin`, so a pin
      registered and tracked in the same frame is flagged once it exists and the GPS builds its route
      with no world map opened. `MapWaypointBugFixes_Version()` returns major * 10000 + minor * 100 + patch.
    - [New] Hook on `MappinSystem::ChangeTracking_Internal` (`0x72E71C0D`, every tracked-slot change,
      on job threads too). It sets a flag; the plugin's Running-state update calls
      `MWBFTrackedSlotListener.OnTrackedSlotChanged` on the main thread the next frame.
    - [Change] Declares the 2.5 runtime (`RED4EXT_V1_RUNTIME_VERSION_LATEST`, SDK `5246e659`, builds.json
      game `2.5`): registering natives uses the SDK's RTTI types. 2.31 stays on 1.1.1.
- **[MapWaypointBugFixes] [r6/scripts/MapWaypointBugFixes/Tracking.reds] v1.2.0**:
    - [New] Declarations in module `MapWaypointBugFixes.Tracking`, so a consumer guards with
      `@if(ModuleExists("MapWaypointBugFixes.Tracking"))`. Documents that a track requested during a
      save load is replaced by the save's own tracked waypoint.
- **[MapWaypointBugFixes] [r6/scripts/MapWaypointBugFixes/ArrivalPhantomFix.reds] v1.2.0**:
    - [Fix] A script `UntrackMappin` on a pin that stays registered sends its marker controllers no
      `OnUpdate`, so the slot check never ran and the marker stayed. Waypoint controllers register with
      the `MWBFWaypointMarkers` scriptable system, and `MWBFTrackedSlotListener` re-checks them all on
      the plugin's signal.
    - [Fix] A new marker's `SetShouldHideWhenClamped(false)` runs `UpdateVisibility` after its first
      `OnUpdate` and showed an untracked waypoint again. Quest and Gameplay mappin controllers run the
      slot check after `UpdateVisibility` too.
- **[MapWaypointBugFixes] [dev/track-probe] (never shipped)**:
    - [New] `MWBFTrackProbe`, the API called from redscript behind the module guard; both branches compile.

## [1.1.1] - 2026-11-02

- **[MapWaypointBugFixes] [plugin/src/Main.cpp] v1.1.1**:
    - [Fix] `Query` declares `RED4EXT_V1_RUNTIME_VERSION_INDEPENDENT`. 1.1.0 declared
      `RED4EXT_V1_RUNTIME_VERSION_LATEST` from an SDK where that meant 2.31, so RED4ext refused it on
      2.5 (`incompatible with the current patch`). The plugin resolves its four functions by name
      hash and uses no SDK engine type; all four hashes (`0x0B4A5D27`, `0x05FD5C5E`, `0xF7D023D1`,
      `0xAF3E3A1F`) resolve on 2.31 and 2.5, and Push/Pop disassemble to the same 4,096-slot queue
      on both. Loaded on both instances; a 4,096-dummy overflow on 2.5 recovered 832 requests and
      lost nothing (151 fast-travel pins missing without the plugin).
    - [Change] `RED4EXT_V1_SEMVER(1, 1, 1)` and the source headers.
- **[MapWaypointBugFixes] [plugin/] v1.1.1**:
    - [Refactor] Build moved to the portfolio plugin standard (`MyMods/_shared/plugin/`):
      `plugin/build.ps1` and `plugin/red4ext-plugin.cmake` copied from canonical, `plugin/builds.json`
      pins RED4ext.SDK `5246e659` for one `any` build, `plugin/CMakeLists.txt` replaces the root one.
      Release with a PDB, the PDB recorded by file name only, no incremental linking: the DLL is
      57 KB (was 330 KB), and its DLL and PDB are kept in `symbols/1.1.1/any/`. The root
      `build.ps1` (Ninja, RelWithDebInfo, live SDK) is removed.

## [1.1.0] - 2026-10-17

- **New: mappin request overflow fix** (`plugin/src/Main.cpp`, RED4ext plugin, first native code in
  the mod). `MappinSystem` queues every mappin add/remove request in a
  `red::MultipleProducersSingleConsumerLockFreeQueue<SharedStorage<IMappinRequest>, 4096>` at
  `MappinSystem + 0x2C0`. Nothing drains it while a save loads; once it is full `Push` returns
  `false`, and every `Register*` caller ignores that, so the request is destroyed while its
  `NewMappinID` has already been returned to script. The fast-travel rebuild
  (`FastTravelSystem.RestoreFastTravelMappins`) is queued last, so fast-travel and NCART pins are
  lost first; a larger overflow takes every load-time pin type.
  - Hooks `Push` (`0x0B4A5D27`) and `Pop` (`0x05FD5C5E`) by address-library hash, covering all 28
    callers. A refused request is moved into a per-queue overflow list; while the list is non-empty,
    new requests go behind it, keeping order. `Pop` hands the oldest kept request to the consumer
    once the ring is empty, releasing the out slot's previous content with
    `SharedStorage<IMappinRequest>::~SharedStorage` (`0xF7D023D1`) as the engine's Pop does. The
    queue destructor (`0xAF3E3A1F`) releases anything still kept.
  - Logs `Recovered N mappin requests the queue refused` through the RED4ext logger when a burst is
    handed back.
  - Verified: Testing, clean load unchanged (82 / 347 / 586 world / minimap / map pins); 300-dummy
    overflow 158 fast-travel pins lost -> 0 (`Recovered 219`); 4,096-dummy teardown overflow world
    map 586 -> 0 without, 586 with (`Recovered 4017`). Gameplay, QuickSave-9 with VendorsXL: missing
    fast-travel pins 95 -> 1 (a mod point with no loaded record), `Recovered 154`.
  - Build: `build.ps1` (VS 2022 Build Tools, CMake + Ninja, header-only RED4ext.SDK from `_source`);
    the DLL is committed at `red4ext/plugins/MapWaypointBugFixes/` and `release-manifest.json` ships
    `red4ext` + `r6`.
- New requirement: RED4ext.

## [1.0.0] — first public release

- First public release. Ships two fixes: `InputLeakFix.reds` (world-map input leak) and
  `ArrivalPhantomFix.reds` (stuck HUD/minimap markers on every path a custom waypoint leaves the
  tracked slot — untrack, switch, on-foot arrival, autodrive arrival). Both verified in-game on
  Testing; `release-check` PASS; compiles clean both configs. The 0.x entries below are internal
  pre-release dev history and were never published.

## [0.3.0] — 2026-08-02

- **New: arrival phantom fix.** `ArrivalPhantomFix.reds`. When a custom waypoint is *reached*
  (walked or driven to), vanilla untracks and destroys it, but never tears down its HUD/minimap
  marker controller — so the marker strands until an Inventory/Stats open or an autosave rebuilds
  the HUD. This hides the stranded widget directly.
  - Marker controllers wrap `UpdateTrackedState` (`BaseMappinBaseController` + the
    `GameplayMappinController` override) and compare their mappin id to the **manually-tracked
    slot** (`GetManuallyTrackedMappinID`). A custom-position pin that is no longer the tracked slot
    gets `SetRootVisible(false)`; the slot drives visibility both ways, so a re-tracked pin returns.
  - **Why `SetRootVisible`, not `SetMappinActive`:** measured that `SetMappinActive(false)` only
    releases the widget when called *before* the untrack (as `PhantomWaypointFix` does on the
    scripted map path). The on-foot untrack is native with no pre-hook, and post-untrack
    deactivation does not release the widget even while the mappin is still registered.
    `SetRootVisible` hides the already-stranded widget directly, so timing is irrelevant.
  - **Never dereferences the mappin in the tracked hook.** `UpdateTrackedState` is also called while mappins are being
    destroyed, where dereferencing the mappin crashes the game. Variant + id are cached only in the
    icon path (`UpdateIcon`, mappin guaranteed live); the tracked hook reads those fields and the
    slot id — never the mappin.
  - Scope is every `CustomPositionVariant` (21): the player's own waypoint and mod Set Pins alike.
  - **Verified in-game** (Testing): marker clears on arrival, both on foot and by
    autodrive. Compiles clean both configs; release-check PASS.
- **Removed `PhantomWaypointFix.reds`** — the arrival fix's slot watch also covers the manual
  untrack/switch path it handled, and covers it *better*: the old fix left a world-map marker until
  the next map open, the slot watch removes it immediately. Verified the manual path is still clean
  with the arrival fix alone. `TryTrackQuestOrSetWaypoint` is no longer wrapped.

## [0.2.0] — 2026-08-02

- Renamed the mod from **World Map Input Leak Fix** to **Map Waypoint Bug Fixes** — an
  umbrella for base-game bugs a player experiences as broken waypoints / mappins / tracked
  locations. The input-leak fix is now one of two fixes it carries.
- **New: phantom waypoint fix.** `@wrapMethod(WorldMapMenuGameController) TryTrackQuestOrSetWaypoint`.
  Cyberpunk strands a mappin's HUD/minimap widget when a mappin that has ever been tracked is
  destroyed (untracking a waypoint, or switching the tracked slot to a quest/POI from the
  world map). The stranded "phantom" marker persists until an event that rebuilds the player
  model (autosave, Inventory, Stats) clears it — so with autosaves off it lingers.
  - The wrap deactivates the manually-tracked mappin *before* vanilla's native
    `UntrackCustomPositionMappin` runs, so its widget tears down through the normal deactivate
    path instead of being orphaned, then re-activates it only if it survived the call.
  - Safe against the exact manual-slot semantics: a destroyed mappin reads back as null and
    stays gone (no ghost route); a survivor is restored, at worst a one-frame flicker.
  - No census, no per-frame work — runs only on the Track-Waypoint press. Signatures verified
    against the RTTI dump. Compiles clean (`redscript-check` PASS, both configs).
  - **Verified in-game** (A/B, Testing): fix off → phantom HUD/minimap marker
    stranded after untrack; fix on → no leftover marker.
- Split the source into `InputLeakFix.reds` and `PhantomWaypointFix.reds` under
  `r6/scripts/MapWaypointBugFixes/`.

## [0.1.0] — 2026-07-16 — Initial (as World Map Input Leak Fix)

- `@wrapMethod(WorldMapMenuGameController) OnUninitialize`: unregisters the four global
  input callbacks (`OnAxisInput`, `OnPressInput`, `OnHoldInput`, `OnReleaseInput`) that
  vanilla registers in `OnEntityAttached` (`worldMap.swift:482-485`) and only ever
  unregisters in `OnEntityDetached` (`:519-522`), which never fires.
- Root cause is a base-game leak: every world-map open leaves a `WorldMapMenuGameController`
  registered in the global input callback list. Harmless alone (leaked controllers are
  dead), but any mod that keeps one alive turns it into a "ghost" that re-fires Track
  Waypoint on a single press → stray waypoints that steal the tracked slot and break the
  GPS trail.
- Reproduced minimally with **worldBuilder - Akiway + Native Interactions Framework**
  loaded together (neither alone). See wiki `concepts/mappin-system-reference` §6.
- Zero dependencies; pure redscript; `@wrapMethod` for compatibility.
- **Verified in-game.** One-variable A/B on the reproducing stack (worldBuilder + NIF +
  probe), same drill: fix OFF → one Track press dispatches to 5 controllers (4 ghosts); fix ON → 1
  dispatch (0 ghosts), at identical `live=5`. Compiles clean against GOG 2.31 (`redscript-check` PASS).
