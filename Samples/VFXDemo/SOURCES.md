# VFXDemo Sample Assets & Third-Party Sources (CC0)

All external source textures and environment maps bundled in `Samples/VFXDemo/` are **CC0 1.0 Universal (Public Domain)**:

- **Particle Sprites (`assets/textures/vfx_*.png`)**:
  - Derived/extracted as 32-bit RGBA PNGs and 4x4 flipbook atlases from **Kenney Particle Pack (v1.1)** (`fire_01`, `fire_02`, `smoke_01..10`, `magic_02`, `twirl_03`, `spark_06`, `circle_05`, `star_08`, `trace_05`).
  - Source: https://kenney.nl/assets/particle-pack (mirror: https://github.com/Calinou/kenney-particle-pack)
  - License: CC0 1.0 Public Domain.
- **Night Courtyard HDRI Skybox (`assets/lighting/rogland_clear_night_1k.hdr`)**:
  - **Rogland Clear Night** (1K HDR) from **Poly Haven**.
  - Source: https://polyhaven.com/a/rogland_clear_night
  - License: CC0 1.0 Public Domain.
- **Courtyard Floor PBR Textures (`assets/textures/concrete_diff.jpg`, `concrete_nor.jpg`, `concrete_rough.jpg`)**:
  - **Concrete Floor Worn 001** (1K JPG) from **Poly Haven**.
  - Source: https://polyhaven.com/a/concrete_floor_worn_001
  - License: CC0 1.0 Public Domain.

## Included Effects (`scenes/VFXGallery.kitescene`)

1. **`01_CampfirePyre.kiteasset`**: 4x4 GPU flipbook fire + volumetric curl-noise smoke + glowing embers.
2. **`02_ArcaneVortexPortal.kiteasset`**: Spinning twirl vortex core + glowing rune rings + vortex force-field mana wisps.
3. **`03_OrbitalRibbonComets.kiteasset`**: Native CPU ribbon comet trails with orbital velocity + flare heads.
4. **`04_SparkFountainCollision.kiteasset`**: 3D faceted shard mesh debris (`debris_shard.kiteasset`) + gold spark fountain bouncing on the concrete floor via `CollisionPlane` & firing a Collision `SubEmitter` burst on impact.
5. **`05_FloatingCourtyardFireflies.kiteasset`**: Ambient courtyard box emitter with curl noise drift.
