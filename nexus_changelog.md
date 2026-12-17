### [1.2.1]

- New: Works on game 2.51 as well as 2.5, from one download.
- Fix: A crash that could happen when a waypoint was placed.

### [1.2.0]

- New: Mods can track a waypoint with its GPS route straight away, without the world map being opened.
- Fix: A mod waypoint's HUD and minimap marker no longer stays after the waypoint stops being tracked.
- Note: Now requires game version 2.5. On game version 2.31, keep version 1.1.1.

### [1.1.1]

- Fix: Now loads on game versions 2.5 and 2.31.
- Minor code improvements

### [1.1.0]

- Fix: Discovered fast travel points no longer go missing from the map after loading a save.
- Note: Now requires RED4ext.

### [1.0.0] first public release

Fixes two base-game bugs you see as broken waypoints and stuck map markers:

- **Stuck HUD and minimap markers.** A custom waypoint's marker can stay on your HUD and minimap
  after the waypoint is gone: after you reach it (on foot or by autodrive), un-track it from the
  map, or switch your tracked location to a quest or point of interest. Vanilla only clears it on
  an Inventory or Stats open, or an autosave. This clears it the moment the waypoint is gone.
- **World-map input leak.** Opening the world map repeatedly leaves "ghost" copies of the map
  controller running in the background. With some other mods installed, pressing Track Waypoint
  then drops several stray waypoints at once, one of which silently takes your tracked marker and
  kills the GPS route line. This cleans up the map's input hooks every time you close it.

No dependencies beyond Redscript, safe with everything, no gameplay change.
