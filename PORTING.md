# mousemaster → warpd full-feature port

Goal: reimplement mousemaster's entire feature set (combos, modes, config,
hints, grid, zoom, indicator, history, app conditions, macros) in C on top
of warpd's user-privilege platform layer. No root, no Karabiner, no Qt.

Sources: `~/workspace/mousemaster` (Java, ~38k LOC core). Behavioural spec:
`docs/combo-reference.md`, `docs/configuration-reference.md`, sample configs
in `configuration/` (including `warpd.properties`), conformance scripts in
`macos/test/` (driven by `--simulation-key-events`).

## Architecture decisions

- warpd's `struct platform` (event tap, hint drawing, screens, mouse) stays
  the substrate; mousemaster's Qt renderer, Windows layer, and Karabiner HID
  layer are NOT ported.
- New engine lives in `src/mm/`, replacing warpd's config.c/mode-loop.c
  pipeline once mature. Standalone-testable modules, tests in `tests/mm/`.
- Follow mousemaster's data model names (ComboMove/MoveSet/ComboPreparation/
  ComboWatcher/Mode/ModeController) so the Java source stays usable as the
  reference while porting.

## Key facts from the architecture recon (agent report, 2026-08-28)

- Single-threaded tick loop (`Mousemaster.run()`): config reload → platform
  pump → mode/mouse/keyboard/indicator/zoom/macro update, delta-timed.
  warpd equivalent: extend the logic thread with a tick loop; wall-clock
  (`Instant`) deadlines for combo waits, delta time for velocities/timeouts.
- Matching core: `ComboPreparation.match()` (1146 LOC) — backtracking
  suffix matcher over the rolling event buffer; longest match wins; taps
  cost 2 slots; partial matches keep keys eaten; alias/negation bindings
  with save/restore. Port next, against `ComboPreparationTest.java` (1381).
- Orchestration: `ComboWatcher` (1935 LOC) owns preparation trimming,
  leading waits, combos-waiting-for-last-move deadlines, precondition-only
  mutations, second-pass matching after mode switch, command ordering
  (hints first w/ supersede, mutations batched, SwitchMode last, longest
  combo wins). See §7 of the recon for the 15 subtle-semantics traps
  (auto-repeat reuse of eat verdicts, regurgitation in press order,
  unhandled-key contagion, release asymmetry, preparation lifetime).
- Config: `ConfigurationParser.java` (4187 LOC) — modes with extends
  (topological fill), conditional values `default | combo -> value`,
  screen-filtered keys, live reload = full engine rebuild (platform layer
  long-lived). Every property has a default.
- Mode = flat immutable record; mutation rebuilds it from a property-path
  setter table; history stack pops to target if already present.

## Status (2026-08-28)

The engine core is COMPLETE and conformance-verified: mousemaster's own
combo test suite (macos/test, 11 phases, 56 scenarios) passes against
the C engine (tests/mm/suite_test.c), all six official presets load and
run E2E, and seven module test suites are ASan-clean. warpd runs it via
`warpd --mm <config.properties> -f`.

Done: combo parser+matcher+watcher (eat/regurgitate/preconditions/
virtual keys/macros/remaps/history stack/timeouts), .properties config
with extends and conditional values (resolved live against key state),
motion+wheel velocity model, hint meshes (grid, ui-accessibility via AX,
position-history) with selection capture, recursive 2x2 grid, position
history, live reload, built-in virtual keys, cursor indicator, synthetic
key repeat, permission-revocation safety.

Not ported (deliberate): zoom and vision hints (need Screen Recording
permission and a capture/render stack), Qt-grade visual polish
(transitions/shadows/fonts), Windows layer, multi-screen hint meshes and
screen filters, value-on-combo (non-precondition) mutations. Real-device
keyboard-grab testing still pending — do it with the CPU watchdog armed
and an SSH escape available.

## Phases (original plan)

1. **Combo model + parser** — DONE (src/mm/mm.h, keys.c, combo.h, combo.c;
   tests/mm/combo_test.c, 49 cases from the spec doc, ASan-clean).
2. Combo preparation + matcher (port `ComboPreparation.match`), tests
   transliterated from `ComboPreparationTest.java`.
3. ComboWatcher + eat/regurgitate semantics (`PressKeyEventProcessing`
   enum ported literally) + virtual keys + variables.
4. Mode system: mode registry, extends resolution, switch/timeout/history
   stack, property mutation via setter table.
5. Config parser (.properties) + defaults + conditional values + live
   reload (warpd `monitor_file` exists).
6. Engine loop replacing warpd's daemon/mode-loop; wire commands to
   warpd's existing mouse/scroll; port velocity curves (polynomial/log/
   exp/smoothstep/smootherstep, sub-pixel accumulation, exp deceleration).
7. Hints: mesh generation + column-prefix/row-suffix label assignment +
   prefix filtering on warpd's hint drawing; recursive grid (level stack).
8. UI hints via AX API (AXUIElementCopyAttributeValue walk, depth 16,
   occlusion via CGWindowListCopyWindowInfo) — async, with timeout.
9. Position history, indicator (warpd cursor box as the primitive), app
   detection (NSWorkspace.frontmostApplication), screen filters.
10. Zoom (needs Screen Recording permission — keep optional), macros with
    text typing, key remapping/regurgitation parity.
11. Conformance: run mousemaster's `macos/test` combo suite semantics via
    a simulation-input mode in the C engine.

## Safety rules (why this port exists)

- Everything stays user-privilege; never require root.
- Any wait on external state (AX queries, app enumeration) gets a timeout;
  no mode may hold the keyboard grab without a reachable exit path.
- The accessibility-permission watchdog (input.m) and the CPU watchdog
  LaunchAgent stay in place.
