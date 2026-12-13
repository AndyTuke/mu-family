Build the mu-family. Default to **Debug** (a normal code change). Build **Release** only if $ARGUMENTS contains "release" or "full" — never build Release on your own initiative.

## Sequence

0. **Source checks first:** `pwsh tests/scripts/check-comment-refs.ps1 -Quiet` (no backlog numbers in source comments). A FAIL is fixed before building — reword the comment, keep the reason, drop the number.
1. **Reconfigure first, always:** `cmake -B build` (fast ~2s; regenerates icon.ico, versioninfo.rc, and the build-number RC bake — skipping it ships stale artefacts).
2. **Focused Debug** (normal work on one or two apps — owner rule 2026-10-12): `cmake -B build -DMUFAMILY_FOCUSED_BUILD=ON`, then build only those apps' targets (e.g. `cmake --build build --config Debug --target mu-tant_Standalone mu-tant-tests`; add `mu-core-tests` when shared code changed). The number is **not** incremented. Build and test only when really required.
2b. **Stage-boundary Debug** (a ruled stage closing, or when Andy says so; all products): `cmake -B build -DMUFAMILY_FOCUSED_BUILD=OFF`, then `cmake --build build --config Debug`. This increments the number by exactly 1. Do NOT build or run the test targets as part of a build: tests run in the **daily full sweep** (build the test targets then; `mu-clid-tests` and the others are not in ALL) or when a result is needed to decide the next step (owner rule 2026-10-21, docs/workflow-pace.md).
3. **Full build** (only if asked — "full" or "release"): `cmake --build build --config Debug && cmake --build build --config Release`
   - **Always build the whole configuration, never single `_VST3` targets, for a Release or full build** (owner, 2026-11-19: a Release tree with only VST3s shipped incomplete). Expected set: mu-Clid/Tant/Toni/On/Tilate = VST3+CLAP+Standalone; mu-Tronic = Standalone only; mu-Host and both MIDI = VST3+CLAP only; mu-Link exe. **Run the build from the PowerShell tool**: Git Bash rewrites `/m` into `M:/` and MSBuild fails with nothing built. Afterwards `pwsh tests/scripts/check-release-set.ps1` (add `-Config Debug` for Debug) must PASS before reporting done or deploying; also check the MSBuild exit code, not just that it started.
   - **After every Release build, deploy the VST3s and CLAPs** (owner rule, 2026-10-31; CLAP added 2026-12-13): `pwsh tests/scripts/deploy-vst3.ps1` copies each `Release/VST3/*.vst3` bundle into `C:\Program Files\Common Files\VST3\TDP` (TDP subfolder, Andy 2026-11-15) and each `Release/CLAP/*.clap` into `C:\Program Files\Common Files\CLAP\TDP`. Debug builds are never deployed; the OneDrive tester share stays off. If a bundle fails to copy, a DAW has the plugin open: report it, don't force it.

## Build-number policy (owner rules — do not work around)

- **Every full (stage-boundary) Debug build increments the number by exactly 1.** No time/session throttle. A focused build (`-DMUFAMILY_FOCUSED_BUILD=ON`) reuses the current number and never increments.
- **Release never increments** — it reuses the last Debug number and rebuilds only Release artefacts (Debug untouched).
- **Release ≤ last Debug, always.** A Release coming out *higher* than the last Debug means `IncrementBuildNumber.cmake` aborts with FATAL_ERROR — surface it to the owner, don't bypass.
- **Never bump `build_number.txt` manually.**

## If the exe shows a stale version (mu-tant especially)

`cmake --build --target mu-tant` (the aggregate) rebuilds SharedCode.lib but may not relink the exes. Build the explicit format targets instead:
`mu-tant_Standalone mu-tant_VST3 mu-tant_CLAP` (add `mu-tant-tests`). Windows file-properties version only refreshes on reconfigure — trust `BuildNumber.h` / the About panel (`v1.2.0.N`) as source of truth.

## Reporting

- Read the number from `mu-core/BuildNumber.h` **after the final build** — never quote an intermediate build log (goes stale on rebuild).
- Report "Debug clean at v1.2.NNN" or "Debug + Release clean at v1.2.NNN".
- End the response with the `## Debug builds` / `## Release builds` artefact list (the `mu_build_artifacts.ps1` hook injects it as additionalContext). Only list configs that exist on disk.

## After the build

- Hand any compiler warnings the warning-scan hook reported to the `backlog-steward` agent to log; then ask it for the next task and keep working until the next build is worth it (CLAUDE.md, "Keep working until a build is worth it").
- If the work since the last `/notes` fixed/improved anything **user-facing**, run `/notes` once for the batch to add the In-Testing one-liners and push the site.
