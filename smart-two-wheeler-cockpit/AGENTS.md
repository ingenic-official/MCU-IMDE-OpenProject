# Smart Two-Wheeler Cockpit Working Contract

## Documentation stays current

- `CURRENT_STATUS.md` is the source of truth for implemented behavior,
  hardware configuration, measured performance, verified images, and known
  limitations.
- `FEATURE_PLAN.md` is the source of truth for requested features, acceptance
  criteria, priority, dependencies, and explicit exclusions.
- `TECHNICAL_PLAN.md` records the implementation route, platform constraints,
  controlled performance experiments, and current architectural decisions.
- A change that affects behavior, requirements, hardware configuration,
  resources, measurements, or known issues must update the matching document
  in the same turn.
- A change to a hardware engine, rendering mode, memory policy, or measured
  optimization must update `TECHNICAL_PLAN.md` with the evidence and decision.
- Do not mark an item `DONE` without evidence. Use `VERIFY` when the code is
  implemented but the physical acceptance test is incomplete.
- Replace obsolete product README claims with links to these documents
  when they conflict.
- Use [AI_DEVELOPMENT_GUIDE.md](AI_DEVELOPMENT_GUIDE.md) for agent workflow
  and validation rules, and [IMDE_INTEGRATION_GUIDE.md](IMDE_INTEGRATION_GUIDE.md)
  for SDK setup, overrides, and build integration.

## Product boundaries

- Product code lives under this directory.
- The SDK is consumed as a clean baseline. Product-owned SDK and component
  source/header replacements live under `sdk_overrides/code` (including
  `components/...`) and are wired into the build by `sdk_overrides.cmake`.
  Project configuration lives in `config/`, `Kconfig`, and
  `imde-extension.json`.
- Build outputs are generated through the SDK `imde` CLI under
  `<SDK>/proj/build/smart-two-wheeler-cockpit/`. Do not copy firmware, ELF,
  map, archive, or other build products into Hermes.
- Non-build durable evidence, previews, and logs may use the workspace's
  approved artifact directory (`<workspace>/Hermes/artifacts` for the current
  local Codex setup); use the matching `tmp` directory for scratch.
- The production runtime does not include the permanent development monitor.
  Use temporary diagnostic builds when new performance evidence is required.

## Map and turn semantics

- The map contains layout, roads, buildings, labels, and lanes only.
- Do not draw navigation routes, destinations, NAV/GPS badges, map speed,
  ETA, map turn lamps, or turn arrows.
- The left/right turn lamps belong to the instrument.
- The MPU6050 gyro is now the production bench input for automatic turn
  detection. The disabled three-second schedule is historical test code only
  and must not be restored as the default runtime source.
- V0 owns map-space vehicle position, route progress, heading, and the sample
  sequence. V1 may interpolate presentation, but must not own a second map
  turn timeline.
- The default camera policy keeps the vehicle marker near the viewport center,
  moves map content under it with speed-integrated distance, and rotates the
  camera with heading. Geometry must not invent turns.
- The map remains deferred by current product decision. If it is reopened, the
  latest accepted reference places it in the central instrument area; the
  obsolete upper-right card is not a target layout.
- The first MCU implementation is an authored corridor larger than the central
  viewport, with a bounded viewport compositor and one V0-owned pose source.
  Generic GPU map engines are not assumed to be portable to this target.
- Map source/style/layer data, camera state, vehicle pose, and instrument
  overlays remain separate contracts.

## Real-data interface

- Source drivers never include LVGL or mutate dashboard widgets. Normalize the
  signal first, then feed the V0 authoritative vehicle state.
- Use the versioned message family for fast state, powertrain, pose, summary,
  events, commands, and acknowledgements. Do not keep expanding the legacy
  64-byte packet.
- Each stream has fixed-size serialization, independent sequence/freshness and
  explicit field-valid bits. Missing data is unavailable, not zero.
- UI, voice, physical controls, CAN, and sensor heuristics submit intents to
  the V0 command service. V0 arbitrates, applies, and acknowledges.

## Verification

- Run the project build after source, build, or override changes.
- Flash and cold boot changes that affect display, V0/V1 communication,
  assets, clocks, or memory only when board access is authorized.
- For a docs-only change, validate links and internal status counts; a full
  firmware rebuild is not required.
- Record build, flash, cold-boot, FPS, underrun, and visible-state evidence
  appropriate to the change.
- A PSRAM/CPU optimization must not improve a benchmark by creating an
  unknown display state.

