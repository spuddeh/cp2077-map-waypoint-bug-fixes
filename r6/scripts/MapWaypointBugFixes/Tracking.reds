// ======================================================================================
// Mod Name: Map Waypoint Bug Fixes
// File: Tracking.reds
// Author: Spuddeh
// Description: Script declarations of the tracking API the RED4ext plugin registers.
//
//              TrackMappinByID queues a track request behind any register request already
//              queued, so a pin registered and tracked in the same frame draws its GPS route
//              without the world map being opened. force = true re-flags a pin whose id the
//              tracked slot already holds, as after a save loads. Untrack and read are vanilla:
//              UntrackMappin, GetManuallyTrackedMappinID.
//
//              Call it once the game is running. While a save loads, the save's own tracked
//              waypoint is restored last and replaces any track requested during the load. A save
//              keeps a registered pin and its tracking, so a pin tracked before saving needs no call
//              after loading.
//
//              A consumer guards with @if(ModuleExists("MapWaypointBugFixes.Tracking")), which
//              is true only from 1.2.0. MapWaypointBugFixes_Version() returns
//              major * 10000 + minor * 100 + patch.
// Mod Version: 1.2.0
// ======================================================================================
module MapWaypointBugFixes.Tracking

@addMethod(MappinSystem)
public final native func TrackMappinByID(id: NewMappinID, opt force: Bool) -> Void

public native func MapWaypointBugFixes_Version() -> Int32
