# scripts/azure — staged AROS nightly pipeline

`azure-pipelines.yml` in this directory is a **staged** re-implementation of the
original single-job nightly Azure pipeline, which it replaces. The auxiliary
pipelines (`update-nightlies.yml`, `gen-unittests.yml`, …) live alongside it and
share the step templates under `templates/`.

The motivation, root-cause analysis and full design rationale are in the
companion document **`aros-nightly-staged-build.md`** (kept with the build
checkout). This README is the quick operational reference.

## Why

The original pipeline runs the **whole** build (cross toolchain → core →
distfiles → contrib → deploy) as **one job on one agent**, so every intermediate
tree shares one storage-constrained disk. That is why:

* the **LLVM/Clang toolchain** runs out of space (and is rebuilt every night), and
* **GNU contrib** runs out of space (it is built on top of core, *plus* a full
  duplicate `AROS.precontrib`, *plus* the base/boot distfiles, all at once).

This pipeline splits the work into dependent **stages on fresh agents** and hands
only the toolchain forward, so no agent holds more than one heavy tree.

## Layout

```
azure-pipelines.yml              orchestrator: defines the stages
templates/
  steps-prepare-host.yml         SSH key, toolchain family, deps, thread count
  steps-darwin-hosttoolchain.yml native host GCC (macOS only; no-op on Linux)
  steps-workspace.yml            dir tree + build id (+ optional contrib clone)
  steps-source-package.yml       Sources stage body
  steps-toolchain.yml            Toolchain stage body (cache-aware)
  steps-core.yml                 Core stage body (core + distfiles + unittests)
  steps-unittests.yml            hosted CUnit testing (used by Core)
  steps-contrib.yml              Contrib stage, build job body (one part of
                                 contrib, self-contained)
  steps-contrib-package.yml      Contrib stage, packaging job body (joins the
                                 parts into the contrib package)
  setup-sf-ssh.yml               SSH key/config for SourceForge (shared with the
                                 aux pipelines)
  rsync-upload.yml               rsync-over-SSH upload step (shared)
  install-deps.yml               apt/pip dependency install step (shared)
  nightlies-update.yml           nightly publish/cleanup logic (used by
                                 update-nightlies.yml / update-dev-nightlies.yml)
aros-stage.sh                    run a single stage locally (developer convenience)
contrib-split.sh                 derives the metatargets of the contrib parts
                                 from the "contrib" metatarget
```

## Stage graph

| Stage | dependsOn | Builds | Hands forward |
|-------|-----------|--------|---------------|
| **Sources** | – | source + contrib-source tarballs | `sources-<name>` artifact + SF upload |
| **Toolchain** | – | `make crosstools` (cached across runs) | `toolchain-<name>` artifact (+ SF if `withtoolchain`) |
| **Core** | Toolchain | `make` + `boot-distfiles` + `distfiles`, base/boot packages, unit tests | `distfiles-<name>` + `base-manifest-<name>` artifacts + SF upload |
| **Contrib** | Toolchain, Core | contrib in two parallel jobs (only `includes`+`linklibs`+the part's contrib targets), then a packaging job | `contrib-<part>-<name>` part artifacts, `contrib-<name>` artifact + SF upload |

`Sources` and `Toolchain` run in parallel; `Core` follows `Toolchain`; `Contrib`
follows both (it needs the toolchain artifact and the Core base manifest).

## Key mechanisms

* **Toolchain caching (`Cache@2`).** The toolchain is restored from a cache keyed
  on `arosbuild.name | host OS release | build path | family | gcc.version |
  llvm.version | rust.version | hashFiles('tools/crosstools/**', 'tools/collect-aros/**')`.
  The host release and build path are part of the key because the toolchain
  only works on the kind of host, and at the path, it was built on (see below).
  The cache holds the toolchain **tarball** (preserving filesystem
  permissions/attributes) in a temporary location; on a hit it is unpacked to
  the canonical toolchain path (and the tarball removed) and `make crosstools`
  is skipped entirely — **LLVM is not rebuilt every night**. On a miss, the
  LLVM tree is the only large thing on a fresh agent.
* **Toolchain is not relocatable.** `configure` bakes the absolute
  `CROSSTOOLSDIR` into the generated config, and GCC bakes its `--prefix`. The
  toolchain is always restored to the **same** absolute path
  (`$(Build.BinariesDirectory)/toolchain`) and `configure` is re-run pointing at
  it in the Core/Contrib stages.
* **Agent image changes.** The per-flavour `arosbuild.vmimage` settings say
  `ubuntu-latest`, which Microsoft moves to new Ubuntu releases without notice.
  The toolchain job reads the OS release from the running agent and keys the
  cache on it together with the build path, so an image change rebuilds the
  toolchain once instead of restoring one that cannot run. In Nov 2026
  `ubuntu-latest` moved from 24.04 to 26.04, which changed the agent work path
  from `/home/vsts` to `/home/runner`; before the key included these, every
  build that restored a cached toolchain failed.
* **Contrib packaging without the second tree copy.** The Core stage publishes a
  tiny `*-base.manifest` (a `find` path list of the fully-built base tree). The
  Contrib stage packages exactly the files **not** in that manifest. This is the
  same selection the original `AROS`-vs-`AROS.precontrib` existence diff makes,
  for a few KB instead of a full duplicate of the SDK tree.

* **Contrib is built in parts.** A job on a Microsoft-hosted agent is
  cancelled after 360 minutes; a larger `timeoutInMinutes` has no effect
  there. Contrib as a whole takes longer than that, so the Contrib stage
  builds it in two jobs that run in parallel on an agent each:
  `contrib (development)` builds `contrib-development`, and `contrib (other)`
  builds every other dependency of the `contrib` metatarget. Both first build
  what contrib is built against (`includes`, `linklibs`, ...).
  `contrib-split.sh` derives the two metatargets (`contrib-part-development`,
  `contrib-part-other`) from the `contrib` metatarget in the job's copy of
  `contrib/mmakefile.src`, so a target added to contrib is built without a
  change to the pipeline. Each job publishes the files it added to the tree as
  a part archive and uploads its build log (`contrib-<part>-<name>.log.bz2`).
  The `contrib (package)` job joins the part archives into the one
  `AROS-<date>-<name>-contrib.tar.bz2` and deploys it; when the build of a part
  failed, no contrib package is made. If a part comes close to 360 minutes
  again, move targets between the parts with the `splitTargets` parameter of
  `templates/steps-contrib.yml`, or add a part.

## Pointing an Azure pipeline at this

1. **Reuse the existing project setup** unchanged: the `sf-azure-key` secure
   file and the `SF_RSYNC_USER` / `SF_RSYNC_PASSWORD` variables.
2. Create (or clone) a per-flavour pipeline and set its **YAML path** to
   `scripts/azure/azure-pipelines.yml`.
3. Keep the **same** `arosbuild.*` variables you already use — they now drive
   stages instead of steps. The relevant gates:
   * `arosbuild.withcontrib=yes` → enables the **Contrib** stage.
   * `arosbuild.withtoolchain=yes` → also uploads the toolchain to SourceForge.
   * `arosbuild.withunittests=yes` → runs CUnit in the **Core** stage.
   * `arosbuild.deploy=no` → build without uploading (use for test runs).
4. *(Recommended)* enable pipeline **artifact retention** of only a few days for
   the intermediate `toolchain-*` / `distfiles-*` / `contrib-*` / `base-manifest-*`
   artifacts; the real distribution lives on SourceForge.

The downstream jobs (`scripts/azure/update-nightlies.yml`, `gen-unittests.yml`,
…) are unchanged: this pipeline uploads the same `uploads/nightly2/` layout.

## Scope / caveats

* **Target: Linux Microsoft-hosted agents**, where the disk failures occur. The
  macOS dependency and flag branches are preserved so a Darwin flavour still
  works, but because each stage runs on a fresh agent the native host GCC is
  rebuilt per stage — **expect macOS native-toolchain flavours to be slower than
  they were under the replaced single-job pipeline.**
* Each `Contrib` build job recompiles `includes`+`linklibs` (not the full
  core). That trades a bit of CPU for bounded disk.

## Local builds are unaffected

Developers still build all-in-one exactly as before:

```sh
./configure [options] && make && make contrib
```

`aros-stage.sh` is only a convenience to reproduce one pipeline stage locally
(sharing a prebuilt toolchain + ports sources); it changes nothing in the build
system.
