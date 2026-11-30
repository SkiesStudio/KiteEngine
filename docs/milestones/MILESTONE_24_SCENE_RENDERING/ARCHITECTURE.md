# Milestone 24 — Advanced Scene Rendering Architecture

## 1. Shared material and route unification

Reuse M16's Studio and graph publication contracts for authoring, preview, diagnostics, and raster/RT surface evaluation. Use M21's scene codecs, asset dependencies, and cooker for both loose and packaged views. [M16 architecture](../MILESTONE_16_RAY_TRACING/ARCHITECTURE.md#material-graph-studio) · [M21 architecture](../MILESTONE_21_COOKER/ARCHITECTURE.md)

Use the shared material compiler and M15 surface evaluation across Studio Preview, Editor Scene/Game, and Runtime. Resolve geometry, lighting, material, and RT capability decisions independently. Visibility and Forward consumers can share the same Clustered Forward+ grid. Preserve the M23 eligibility policy for opaque, cutout, and refractive graphs, including compatible Forward fallback on unsupported visibility combinations. Report the executed route and any downgrade through view and Studio diagnostics. [M23 architecture](../MILESTONE_23_GEOMETRY_VISIBILITY/ARCHITECTURE.md#6-effective-renderer-routes)

## 2. Reflection probes and decal volumes

### Reflection probes

Reuse M15's `ReflectionProbeComponent`, Box/Sphere placement, codecs, gizmos, and capture scheduling. Feed the same probe selection and weighting into shared indirect-specular evaluation for Forward and Visibility. Use M16's existing RT confidence and fallback evaluation for RT, planar, SSR, probe, and sky inputs. Keep capture scheduling and recursion governed by the accepted M23 view policy. [M15 reflection architecture](../MILESTONE_15_LIGHTING_MATERIALS/ARCHITECTURE.md#7-reflection-architecture) · [M16 RT reflections](../MILESTONE_16_RAY_TRACING/PLAN.md)

Evaluate octahedral encoding as a versioned derived representation of the cubemap capture. Compare seam artifacts, parallax and probe blending, roughness mip behavior, conversion and sampling time, and resident VRAM at equivalent quality. Publish a complete generation only after capture and filtering succeed. Retain the last complete representation during replacement and use cubemap sampling when octahedral resources are unavailable. Record the effective representation and fallback reason per probe.

### Decal volumes

Author a projected box with a scene transform, local projection bounds, receiver mask, sort priority, and stable reference to a `Material` asset with supported decal inputs. Keep these fields in CPU scene/prefab data and enumerate material/texture dependencies through the existing cooker path. `Engine/SceneRendering` owns extraction, material resource resolution, per-view lists, and GPU lifetimes. Use the existing Inspector, viewport gizmo, and scene transaction paths for editing.

Project onto opaque and alpha-tested samples that own final depth and match the receiver mask. Clip in decal-local box space before sampling. Sort in ascending priority with stable entity identity as the tie-breaker, with later layers composited over earlier ones. Enforce per-view work and descriptor bounds before recording, keep the highest-priority valid layers on overflow, and report omitted layers. Treat transparent and refractive draws as Forward consumers of the finished opaque scene color.

Resolve a single view-local decal contribution from the sorted list and the M23 receiver inputs. Composite linear base color, normal, and roughness using the material's decal opacity and channel masks. Use a common surface composition implementation for both shading routes. Preserve coverage, depth, picking identity, geometric normal, and motion. Missing or unsupported material inputs leave the affected channels on the base surface. Track decal correspondence through the M23 receiver validity contract so changed contributions reject stale history, including samples that a decal has just uncovered.

Declare the production graph edges and resource generations in this order.

1. **Final opaque coverage and receiver preparation** publish depth, normal, material inputs, motion, and receiver identity after Visibility and Forward depth arbitration.
2. **Decal projection and composition** read final ownership and receiver data, sample the resolved material resources, and publish the decal-modified shading inputs before lighting.
3. **RT receiver and opaque shading** consume the modified terms where their existing contracts use shading normal or material parameters. M16 ray origin and hit/coverage policy continue to use the geometric surface. Forward and Visibility combine the accepted direct and indirect lighting using the same modified surface. M16 secondary-hit shaders evaluate the hit material directly.
4. **Reflection resolve and transparency** use the shared M16/M23 reflection policy and the completed opaque color for refraction.

Bind view-local generations and retain texture, descriptor, and buffer leases through frame completion. The initial native decal route uses single-sample views with the complete receiver contract, including eligible probe and planar captures. Multisample views, OpenGL 4.5, and other unsupported configurations evaluate the base material and report the fallback reason. Failed allocation or reload retains the last compatible complete generation when available and otherwise uses the base surface.

## 3. Handoff

Ship reproducible fixtures for accepted opaque, cutout, and refractive Material Graphs, overlapping Box/Sphere probes, and layered decal volumes. Include a moving camera across overlapping decals, a forced route downgrade, an RT secondary hit, and loose/packaged comparisons. Record probe representation, decal overflow, fallback reasons, pass timings, and measured memory for the accepted [M24 verification matrix](PLAN.md#3-verification-matrix) and the [M26 production rollout](../MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md).
