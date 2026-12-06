# Spline System 2.0 (`kite.spline`)

Select `kite.spline` in **Plugins -> Apply, Build & Restart**. Both `SplineRuntime` and `SplineEditor` compile strictly against `Engine/PluginSDK` (`KITE_PLUGIN_SDK_STRICT`, zero private Engine, Jolt, EnTT, or ImGui header leakage outside the host-provided SDK boundary).

## Architecture & Modules

- **`SplineRuntime` (`Plugins/Spline/Runtime`):**
  - **Math & Cache (`SplineCurve.cpp`):** Right-handed (`det(Basis) = +1`) Bézier, Centripetal Catmull-Rom (`alpha = 0.5` + configurable tension), and Linear evaluation; Rotation-Minimizing Frame (RMF) twist transport; O(log N) distance/closest-point lookup via cached `SplineArcLengthTable` & segment BVH; interpolated custom scalar attributes (`CustomAttributes`).
  - **Serialization (`spline-native-v3`):** Versioned codec supporting v1/v2 backward-compatible reads and deterministic v3 writes (knot handles, widths, twist angles, surface/material IDs, profiles, `MaterialSlots`, custom attributes).
  - **Extrusion & Mesh Deformation (`SplineExtruder.cpp`, `SplineMeshDeformer.cpp`):** Chunked (`ChunkLength`) multi-LOD (`LOD0/1/2`) and multi-material (`MaterialSlots[]`) road extrusion (`FlatRoad`, `CrownedRoadWithCurbs`, `TrenchChannel`, `CustomPolyline`), start/end caps, sharp-angle UV continuity, and `SplineMeshDeformer` axis/range mapping + caps.
  - **Gameplay & Open-World Systems (`SplineFollower.cpp`, `SplineJunction.cpp`, `SplineWaterRibbon.cpp`, `SplineScatter.cpp`):**
    - `kite.spline/Spline`: Core curve, collision mesh, chunked/custom extruded geometry.
    - `kite.spline/SplineFollower`: Time/speed modes, `Clamp` / `Loop` / `PingPong` / `PauseAtEnd`, easing curves, `SplineFollowerEventV1` bus events, physics/kinematic velocity support.
    - `kite.spline/SplineJunction`: T/Y/X/Roundabout mesh + nav/collider generation with rotated offset frame (`Orientation`), raised slab anti-Z-fighting offset, and `Snap Connected Arms`.
    - `kite.spline/SplineWaterRibbon`: Open/closed river ribbons with `ShorelineBlendWidth` vertex alpha attenuation and zero-allocation volume-proportional Archimedes buoyancy + drag + downstream current flow.
    - `kite.spline/SplineScatter`: GPU-instanced curve/area prop placement via `WorldInstancedBatchPOD`, random yaw/scale jitter, terrain conformity, and obstacle exclusion.
  - **World Query & ScriptableEntity ABI v5 (`SplineRuntimeBusAndQueries.cpp`):** Implements `WorldSplineExtendedProviderPOD` exposing read and dynamic mutation endpoints (`GetSplineLength`, `SampleSplineAtParam`, `GetSplinePointCount`, `GetSplineControlPoint`, `SampleSplineAttribute`, `ClearSplinePoints`, `AddSplinePoint`, `SetSplinePoint`, `RebuildSpline`).

- **`SplineEditor` (`Plugins/Spline/Editor`):**
  - Interactive viewport authoring tool (`kite.spline/EditMode`): pick/select knots, `Translate/Rotate/Scale` gizmo manipulation, `Ctrl+Click` curve split/append, handle break/mirror modes, `Delete`, `Undo/Redo`, height-snap to terrain/physics, `Reverse`, `Smooth Tangents`, `Mirror X`.
  - Inspectors and scene creation templates for all 5 components (`Spline`, `SplineFollower`, `Junction`, `WaterRibbon`, `SplineScatter`) keeping `kite.spline/Spline` first.

- **Headless Cooker, NavMesh & Cooked Physics (`Engine/Cooker`, `Engine/PluginServices`):**
  - `SplineCooker` maintains parity with runtime Centripetal Catmull-Rom, profile extrusion, `CookGraph` asset dependencies (materials, caps, scatter/junction refs), `NavigationGeometryAdapter` road/junction nav triangles, 3D vertical bridge self-intersection checks, and pre-cooked `.kitephys` `SplineRoadMesh` fast-path restoration at Play start via `CookManifest`.
