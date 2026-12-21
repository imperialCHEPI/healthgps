# HPC Linux build with vcpkg

**Author:** Mahima Ghosh

| [Technical docs](../README.md) | [Developer Guide](../../developer/development.md) | [vcpkg baseline](vcpkg-baseline-2026-11.md) |

Short build pack for Imperial HPC. Do the one-time vcpkg update on the **login node**, then submit the PBS build job.

Each person builds their own Health-GPS tree. Replace `USERNAME` with that person's HPC username. CMake and Ninja are shared from `BossMahima/tools`.

---

## What this pack contains

| File | Role |
| ---- | ---- |
| This note | Login-node setup, checks, and common failures |
| [hpc-build-healthgps.pbs](hpc-build-healthgps.pbs) | Build job: bootstrap vcpkg, configure, compile, install |

```mermaid
flowchart TD
  Login[Login node: update vcpkg]
  Curl[curl must use system libcurl]
  Boot[bootstrap-vcpkg.sh]
  Job[qsub build job]
  Bin[HealthGPS.Console]
  Login --> Curl --> Boot --> Job --> Bin
```

---

## 1. One-time setup on the login node

Health-GPS pins vcpkg to baseline `9290f1a` (November 2026). An old `~/vcpkg` clone cannot install those ports.

```bash
cd $HOME/vcpkg
git fetch origin
git pull
git log -1 --oneline
head versions/c-/curl.json
```

`curl.json` should list `8.23.0` or newer.

PBS puts a newer `libcurl` ahead of the system library. Default `curl` on the login node is then mismatched (`curl 7.61.1` with `libcurl/8.14.1`) and bootstrap fails with `curl: (48)`.

Check:

```bash
curl --version
LD_LIBRARY_PATH=/usr/lib64 curl --version
```

The second command should show **matching** curl and libcurl versions, for example both `7.61.1`.

Then bootstrap with the system library:

```bash
cd $HOME/vcpkg
LD_LIBRARY_PATH=/usr/lib64 ./bootstrap-vcpkg.sh -disableMetrics
./vcpkg version
```

`./vcpkg version` should **not** still be `2025-07-16`. A current tool looks like `2026-11-30` or newer.

`LD_LIBRARY_PATH=/usr/lib64` on one command applies to that command only. The next plain `curl --version` will show the mismatch again. That is expected.

---

## 2. Edit the jobscript paths

In [hpc-build-healthgps.pbs](hpc-build-healthgps.pbs):

- `hgps_dir` is the person's own source tree: replace `USERNAME`
- `PATH` uses the shared CMake and Ninja under `BossMahima/tools`

```text
/rds/general/project/healthgps/live/USERNAME/main
/rds/general/project/healthgps/live/BossMahima/tools
```

The script uses `/usr/lib64` only for `bootstrap-vcpkg.sh`, then restores the module `LD_LIBRARY_PATH`. GCC 12 must load its own `libstdc++`. If `/usr/lib64` stays first, `HealthGPS.Tests` fails with `GLIBCXX_3.4.30 not found`.

---

## 3. Submit the build

```bash
qsub documentation/technical/guides/hpc-build-healthgps.pbs
```

Or copy the `.pbs` file next to the source tree and `qsub` it there.

Build resources in the script: `walltime=4:00:00`, `ncpus=8`, `mem=16gb`. The first vcpkg install compiles OpenSSL and the other ports, so raise walltime or memory if the job hits the limit.

---

## 4. Check the job output

In the `.o` file:

```text
vcpkg package management program version 2026-11-30
```

Then CMake should get past `Running vcpkg install`. The binary is installed under:

```text
<hgps_dir>/out/install/linux-release/bin/HealthGPS.Console
```

---

## 5. If the build fails

| Symptom | Cause | What to do |
| ------- | ----- | ---------- |
| `failed to git show versions/baseline.json` | `~/vcpkg` does not contain commit `9290f1a` | `git fetch` and `git pull` on the login node |
| `no version database entry for curl at 8.23.0` | vcpkg tree or tool is still old | `git pull`, then bootstrap again |
| `curl: (48) An unknown option was passed in to libcurl` | `curl` 7.61.1 loaded PBS `libcurl` 8.14.1 | `LD_LIBRARY_PATH=/usr/lib64` before bootstrap |
| `./vcpkg version` still `2025-07-16` | bootstrap did not replace the tool | fix curl, rerun bootstrap, check version |
| CMake cannot find a C++ compiler | compiler module not loaded | `module load GCCcore/12.2.0` |
| `GLIBCXX_3.4.30 not found` while discovering tests | `/usr/lib64` stayed first, so the binary loaded the old system `libstdc++` | use `/usr/lib64` only for bootstrap, then restore the module library path |

---

## Related notes

- Dependency pin: [vcpkg baseline, November 2026](vcpkg-baseline-2026-11.md)
- General Linux build: [Developer Guide](../../developer/development.md)
- Running a finished binary: [User Guide HPC](../../user/userguide.md#hpc-running)

**Author:** Mahima Ghosh
