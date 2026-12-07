// Development only, never shipped (outside release-manifest's contentDir).
// Calls the tracking API from redscript the way a consumer mod does, guarded on the module.

public abstract class MWBFTrackProbe {
  @if(ModuleExists("MapWaypointBugFixes.Tracking"))
  public static func Track(x: Float, y: Float, z: Float) -> Uint64 {
    let ms = GameInstance.GetMappinSystem(GetGameInstance());
    let data: MappinData;
    data.mappinType = t"Mappins.DefaultStaticMappin";
    data.variant = gamedataMappinVariant.CustomPositionVariant;
    data.visibleThroughWalls = true;
    let id = ms.RegisterMappin(data, new Vector4(x, y, z, 1.0));
    ms.TrackMappinByID(id);
    return id.value;
  }

  @if(!ModuleExists("MapWaypointBugFixes.Tracking"))
  public static func Track(x: Float, y: Float, z: Float) -> Uint64 {
    return 0ul;
  }

  @if(ModuleExists("MapWaypointBugFixes.Tracking"))
  public static func HasApi() -> Bool {
    return true;
  }

  @if(!ModuleExists("MapWaypointBugFixes.Tracking"))
  public static func HasApi() -> Bool {
    return false;
  }
}
