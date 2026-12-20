# Building tractor

- **Linux x86_64 only** 

## 1. What gets built

`src/Makefile` (and CMake) produce, installed to `mpi.tool/lib/<COMPILER>/` (`gnu`, `intel`, `nvidia`, `clang` or `amd`):
- `libtractor[_dbg].core[.mem<x>][.<hwc>].so` (`TARGET=core`) - the core: records, nesting, counters, the trace writer. It has
  no MPI and is built with the plain compilers: one core serves every MPI. All its variants have the SONAME
  `libtractor.core.so.0`.
- `libtractor.<mpi>[.mbs][.v2p][.eng].so` (`TARGET=impi|mpich3|mpich4|mpich5|mvapich2|mvapich4|openmpi5`) - the MPI layer of
  that MPI (the MPI wrappers, communicator tracking), and `ptpd.<mpi>`, the PTP daemon, installed to `mpi.tool/bin/<COMPILER>/`.
  It reaches the core through `t_shared` only and needs it: `DT_NEEDED libtractor.core.so.0`, found next to it (RUNPATH
  `$ORIGIN`), so preloading the MPI layer alone loads the core; a core variant (e.g. `libtractor_dbg.core.so`) preloaded
  before it is taken instead.
- `libtractor.transport.{psm2,psm3,ucx,ofi,shm}.so` shims (`TARGET=transport_layers`); `shm` is the shared memory path of the MPI itself:
  the hooks of the patched MPICH 5.0.2 (see `patches/README.md`) and `process_vm_readv/writev` called by the MPI library (not by the transport libraries: those copies are inside of their own records)
- `libtractor.{ompt,acc,opencl,levelzero,cuda,llama,ggml}.so` event-class shims (`TARGET=class_layers`), each one when it can be built

A traced MPI program preloads the MPI layer and the shims it wants, e.g.
`LD_PRELOAD=libtractor.mpich5.eng.so:libtractor.transport.ofi.so:libtractor.ompt.so`; a program without MPI (a llama.cpp
application, ...) preloads the core and the shims: `LD_PRELOAD=libtractor.core.so:libtractor.llama.so` (add `libtractor.ggml.so` for the
ggml CPU kernels). A class is recorded when its shim is loaded: there are no run-time switches (the
`PEAT_TRACTOR_PARSE_*` variables are gone).

## 2. Platform & toolchain prerequisites

- One of:
  - **GNU**: `gcc`/`g++`/`gfortran`. [env.sh](../../scripts/env/env.sh) expects a
    self-built toolchain at `$HOME/gcc/<version>/bin/gccvars.sh` (default version
    `14.1.0`) - if you use your distro's gcc instead, just make sure
    `CC=gcc CXX=g++ FC=gfortran` are on `PATH` and skip/edit that block.
  - **Intel oneAPI**: `icx`/`icpx`/`ifx` via `/opt/intel/oneapi/<version>/setvars.sh`.
  - **NVHPC** (`nvc`/`nvc++`/`nvfortran`): needed to run OpenACC code on an NVIDIA GPU. The CUDA toolkit it compiles with must support
    the architecture of the GPU (newer toolkits drop old architectures); select a suitable one with `compiler=nvc:<CUDA version>`.
  - **Clang/LLVM** (`clang`/`clang++`): the system-wide installation, one version. There is no Fortran front end, `gfortran`
    is used for Fortran. Clang has no OpenACC runtime or `acc_prof.h`, so OpenACC is never built with it.
  - **AMD LLVM** (`amdclang`/`amdclang++` of ROCm, Arch package `rocm-llvm`; `rocm-openmp` adds the OpenMP runtime with OMPT): the
    `clang` family built with AMD's compiler, installed to `lib/amd` so that it does not replace the libraries of the system clang.
    The ROCm root is `$ROCM_PATH`, else `/opt/rocm`. Same limits as clang: no Fortran front end used, no OpenACC. AMD's
    separate CPU compiler AOCC has not been tried.
- **Perl** - required at build time to run the code generators (`mpi_layer.pl`,
  `../../common/mpi_func_ids.pl`, `func_split`, etc.). The generators need the `Switch` module, which is no longer
  part of core Perl: `libswitch-perl` (Debian/Ubuntu), `perl-Switch` (Fedora/RHEL), or `cpan Switch`.
- **`omp-tools.h`** (OpenMP Tools/OMPT header) - needed for the OMPT shim (`libtractor.ompt.so`, `TARGET=class_layers`;
  the core never has OMPT built in). GCC's libgomp does not ship it; it comes with LLVM's OpenMP (`openmp` on Arch,
  `libomp-dev` on Debian/Ubuntu, under `/usr/lib/llvm-*`). If it is not on the default include path, point `CPATH` at a
  directory containing it.
- **GNU Make**, `cpp` (comes with gcc), `bash`/`sh`.

## 3. Required third-party libraries

| Library | Why | Notes |
|---|---|---|
| **zlib** (`-lz`, `zlib.h`) | trace compression | system `zlib1g-dev`/`zlib-devel`, or build [../contrib/zlib](../contrib/zlib) yourself |
| **hwloc** (headers + `libhwloc`) | node/CPU topology capture | `Makefile` references `$(HWLOC_PATH)/include` and `$(HWLOC_PATH)/lib` 
| **An MPI implementation** | the MPI layers are built with `MPICC`/`MPICXX`/`MPIFC` (the core with `CC`/`CXX`) | see section 5 below |

`../contrib/libfabric` and `../contrib/psm3` in this repo are vendored **sources for building those libraries yourself**, not prebuilt - see section 4.

## 4. Optional libraries (only needed for specific Build.sh switches)

| Feature flag | Extra dependency | Notes |
|---|---|---|
| `TARGET=class_layers` | OpenCL (`CL/cl.h`, `-lOpenCL`), Level Zero (`level_zero/ze_api.h`, `-lze_loader`), OpenACC (`acc_prof.h`), CUDA/CUPTI, llama.cpp headers | the event-class shims; each one is only built when its API is found, see section 8 |
| `HWCOUNTERS=RDPMC` (core) | Linux kernel headers (`linux/perf_event.h`) | no PAPI needed - uses `perf_event_open` directly |
| `TARGET=transport_layers` | libfabric, PSM2, PSM3, UCX headers | PSM2/PSM3/UCX/OFI calls are `dlsym(RTLD_NEXT,...)`-intercepted, so only headers are strictly needed to build; the real `.so` must be on `LD_LIBRARY_PATH` at run time. Build [../contrib/libfabric](../contrib/libfabric) yourself (or use system libfabric); headers for [../contrib/psm3](../contrib/psm3) are bundled but the actual PSM3/UCX/PSM2 runtime libs are not - install separately. |
| `TARGET=mvapich2` (verbs/smpi) | `libibverbs`-dev | `VERBSPATH` defaults to `/usr` in `Build.sh`; install e.g. `libibverbs-dev`/`rdma-core-devel` |

## 5. MPI implementation - build first

Each MPI layer is built *against* one MPI
(`TARGET=impi|mpich3|mpich4|mpich5|mvapich2|mvapich4|openmpi5`; CMake calls the Open MPI one `openmpi`); the core needs none.
Build/install the MPI(s) you need before building their MPI layers:

| MPI | Build script | Notes |
|---|---|---|
| Intel MPI | n/a (use oneAPI installer) | `TARGET=impi`; closed source, so there is no patch (Fortran calls: see "Fortran" below) |
| Open MPI 5.0.10 | build/install normally (no build script here) | `TARGET=openmpi`; patches in [../../patches/openmpi-5.0.10](../../patches/openmpi-5.0.10): `openmpi-5.0.10.patch` (trace hooks, for the "engineering" build), `openmpi-5.0.10.fortran.patch` (Fortran interception), `openmpi-5.0.10.ze.patch` (Level Zero). Untested, experimental. The engineering features (`PARSE_MPI_INTERNAL`, `PARSE_COLT`) need the patched MPI; see [../../patches/README.md](../../patches/README.md) |
| MPICH 4.3.2 | [../../scripts/mpich-4.3.2/Build-{ofi,tcp,ucx}-m.sh](../../scripts/mpich-4.3.2) | `TARGET=mpich4`; patches in [../../patches/mpich-4.3.2](../../patches/mpich-4.3.2): `mpich-4.3.2.patch` for the "engineering" (`PARSE_COLT`) build, `mpich-4.3.2.fortran.patch` for Fortran interception |
| MPICH 5.0.1 / 5.0.2 | [../../scripts/mpich-5.0.1](../../scripts/mpich-5.0.1) | `TARGET=mpich5`; patches in [../../patches/mpich-5.0.2](../../patches/mpich-5.0.2) ([../../patches/mpich-5.0.1](../../patches/mpich-5.0.1) is deprecated): `.patch` for the "engineering" build, `.fortran.patch` for Fortran interception |
| MVAPICH2 2.3.7-1 | [../../scripts/mvapich-2.3.5/Build-ibv-m.sh](../../scripts/mvapich-2.3.5/Build-ibv-m.sh) (2.3.5 example: change the version) | `TARGET=mvapich2`; patches in [../../patches/mvapich-2.3.7-1](../../patches/mvapich-2.3.7-1): `.patch` (hooks), `.transport.patch` (verbs/SMP/PSM proxies), `.fortran.patch` ([../../patches/mvapich-2.3.5](../../patches/mvapich-2.3.5) is deprecated) |
| MVAPICH 4.1 | [../../scripts/mvapich-4.1](../../scripts/mvapich-4.1) | `TARGET=mvapich4`; patches in [../../patches/mvapich-4.1](../../patches/mvapich-4.1): `mvapich-4.1.patch`, `mvapich-4.1.fortran.patch` (Fortran interception) |

These `Build-*.sh` scripts are examples - edit `--prefix=$HOME/<mpi>/<version>` paths for your system.

The patches are independent (`<name>.patch` trace hooks, `<name>.fortran.patch` Fortran, and for some MPIs `.transport.patch`/`.autoconf.patch`); apply
them with `patch -p1` from the top of the MPI source tree, in any order. [../../patches/README.md](../../patches/README.md) lists them per MPI.

**Fortran:** apply `<name>.fortran.patch` to every MPI you build, otherwise Fortran calls are not intercepted. The patched Fortran
wrappers call the C `MPI_*` entry points (which tractor wraps) instead of `PMPI_*` only when the redirect variable is set to anything
except an empty string or `0`, so export it when tracing Fortran programs: `MPICH_FORTRAN_MPI_REDIRECT` (MPICH),
`MV2_FORTRAN_MPI_REDIRECT` (MVAPICH2), `MVP_FORTRAN_MPI_REDIRECT` (MVAPICH 4), `OMPI_FORTRAN_MPI_REDIRECT` (Open MPI). Intel MPI cannot be
patched; see [README.md](README.md) for the custom `libmpifort` used with it.

**Open MPI engineering builds**: configure with `--with-ofi=$HOME/libfabric-eng --with-hwloc=internal --with-libevent=internal`
(and the other options of your usual configure). Without the `internal` switches configure picks up the system hwloc/libevent, puts
`-Wl,-rpath,/usr/lib` first in the RUNPATH and the library then loads the *system* `libopen-pal`/`libpmix`/`libfabric` (an
installed distro Open MPI) instead of its own. Check with `readelf -d libmpi.so | grep RUNPATH` and
`env -i ldd libmpi.so`. Do not use one source tree for two compilers at the same time, run `make distclean` before re-configuring
it, and make the build script stop when `./configure` fails: otherwise `make` and `make install` go on with the configuration
left from the previous run (and install it).

### mpivars.sh

`env.sh` sources `$HOMEINIT/<mpich|mvapich>/$mpi_version/bin/mpivars.sh` after
building each MPI. **This file is not generated by MPICH/MVAPICH's `make install`** - it's a generic template at
[../../scripts/env/mpivars.sh](../../scripts/env/mpivars.sh) that must be copied manually into each MPI install's `bin/` directory after installing:

```sh
cp mpi.tool/scripts/env/mpivars.sh $HOME/mpich/4.3.2g-mt-ofi/bin/mpivars.sh
cp mpi.tool/scripts/env/mpivars.sh $HOME/mvapich/4.1g-mt-ofi/bin/mpivars.sh
# one copy per installed MPI prefix/version
```

It derives `MPI_ROOT` from its own location (`bin/..`) and scrapes
`CC=`/`CXX=`/`FC=` out of the installed `mpicc`/`mpicxx`/`mpif90` wrapper
scripts, so it must live inside that specific MPI's `bin/` directory.

Intel MPI and Open MPI don't need this: Intel MPI ships its own `vars.sh`
(sourced directly by `env.sh`), and Open MPI's `PATH`/`LD_LIBRARY_PATH` are set
directly in `env.sh`.

## 6. Environment setup (env.sh)

`Build.sh` does `. env.sh` from the $PATH.  Copy or symlink it in before building.

`env.sh` expects (adjust or export overrides before running `Build.sh`):
- `HOMEINIT`/`WORKINIT` (default `$HOME`) - root under which it looks for   `gcc/<ver>`, `mpich/<ver>`, `mvapich/<ver>`, `openmpi/<ver>`, `libfabric`,
  `ucx`, `psm2`, `psm3`.
- `compiler=<oneAPI:VER|gcc|nvc[:VER[:VER]]|clang|amd[:ROCM_ROOT]>` and `mpi_type=<impi|openmpi:VER|mvapich:VER|mpich:VER>` - normally set as
  env vars right before invoking `Build.sh` (see `BuildAll.sh` for an example).
  - `oneAPI:<version>` sources that oneAPI's `setvars.sh`; `gcc` is the default (anything else); `clang` is handled like gcc
    (system-wide, one version); `amd` is the same with ROCm's `amdclang` (`amd:<ROCm root>` for another place than
    `$ROCM_PATH` or `/opt/rocm`; its `lib/llvm/lib`, with the OpenMP runtime, is put in `LD_LIBRARY_PATH`).
  - `nvc` puts the NVHPC compilers in `PATH`. Each version is looked up as an NVHPC release
    (`$NVHPC_ROOT_PATH/Linux_x86_64/<version>`, default root `/opt/nvidia/hpc_sdk`) or, if there is none, as a CUDA toolkit
    (`/opt/cuda-<version>`, `/usr/local/cuda-<version>`; exported as `NVHPC_CUDA_HOME`): `nvc`, `nvc:<CUDA version>`,
    `nvc:<NVHPC version>`, `nvc:<NVHPC version>:<CUDA version>`. No NVHPC version means the newest installed.
  - For `nvc`, `clang` and `amd`, `env.sh` also sets `MPICH_CC/CXX/FC`, `OMPI_CC/CXX/FC` and `I_MPI_CC/CXX/FC`, so the MPI wrappers
    (`mpicc` ...) and `mpivars.sh` use the selected compiler; `CC`/`CXX`/`FC` follow.
- `libfabric_eng='-eng'` - selects `$HOME/libfabric-eng` (the engineering libfabric, `OFIPATH`) instead of `$HOME/libfabric`.
- **`HWLOC_PATH`** - not set by `env.sh`; export it yourself.

`Build.sh` also hardcodes `PSM2PATH=$HOME/psm2`, `PSM3PATH=$HOME/psm3`, `UCXPATH=$HOME/ucx`, `OFI_PATH=$HOME/libfabric[-eng]`, `VERBSPATH=/usr` -
place those libraries there, or edit `Build.sh`.

## 7. Build steps

```sh
export HWLOC_PATH=/usr                         # or your hwloc prefix

# Option A: adapt and run the example "build everything" script: every library for one compiler, DIAG and non-DIAG
./BuildAll.sh gnu       # or intel, nvidia, clang, amd; builds up to 4 variants in parallel (-j <n>)

# Option B: build one variant directly
#                                          mpi_type[:version]   TARGET  [DIAG=off*|on]
compiler=gcc COMPILER=gnu ./Build.sh mpich:4.3.2g-mt-ofi mpich4  on
```

Output: `mpi.tool/lib/<COMPILER>/libtractor*.core*.so`, `libtractor.<mpi>*.so`, the shims, and `mpi.tool/bin/<COMPILER>/ptpd.<mpi>`.

`BuildAll.sh <compiler>` builds, for the plain and the DIAG (`_dbg`) variant: the core (MPI independent), the transport shims
(MPI independent) and one MPI layer per MPI (`.eng` in a name means the engineering MPI); the event-class shims (OMPT,
OpenACC, OpenCL, Level Zero, CUDA, llama.cpp, ggml CPU kernels: MPI independent, each one built when its headers are found) are built once, they
fit the core of either variant. The GNU `g` MPIs are used, the Intel compiler uses the `x` ones. The variants with MPI buffers
(`.mbs`), virtual->physical addresses (`.v2p`), memory profiling and hardware counters are not in the list: set `MPIBUFFERS=on`,
`VIRT2PHYS=on`, `MEMPROFILE=<x>`, `HWCOUNTERS=<x>` in the environment of `Build.sh`. OMPT is always a shim, never built into the core.
A failed build is reported at the end of `BuildAll.sh`; the details are in `Build.<COMPILER>.log`.

## 8. Key Makefile switches

Pass as `make` vars (`Build.sh` takes only the MPI, the target and DIAG; the others come from its environment, see above).

| Switch | Values | Meaning |
|---|---|---|
| `TARGET` | `core, impi*, mpich3, mpich4, mpich5, mvapich2, mvapich4, openmpi5, transport_layers, class_layers` | what is built, see section 1 |
| `COMPILER` | `gnu*, intel, nvidia, clang, amd` | toolchain (the directory name under `lib/` and `bin/`). `nvidia`, `clang` and `amd` take the GCC options; with `nvidia` the `.c` sources are built with `nvc++` (done by the Makefile) |
| `PTPD` | `on*, off` | build PTP daemon support |
| `DIAG` | `off*, on` | debug build (`-O0`, `_dbg` suffix) |
| `OCL_PARSE`, `LZE_PARSE`, `ACC_PARSE` | `auto*, on, off` | `TARGET=class_layers`: build the OpenCL / Level Zero / OpenACC shim (`auto` when found, `on` = missing is an error) - see "GPU APIs" below |
| `LLAMA_PARSE`, `LLAMA_ROOT`, `LLAMA_DEPRECATED` | `auto*, on, off`; path (default: `contrib/llama.cpp` if checked out, else installed headers); `off*, on` | llama.cpp pipeline stage and ggml CPU kernel interception, the llama.cpp and ggml shims of `TARGET=class_layers`: `auto` when llama.cpp's headers are found and have the wrappers' API (`t_llama_probe.cpp`), any compiler, no change of the library name - see README "llama.cpp pipeline profiling" |
| `CUPTI_PARSE`, `CUDA_ROOT` | `auto*, on, off`; path (default: searched) | CUDA (CUPTI) and cuBLAS interception, the CUDA shim of `TARGET=class_layers`: `auto` when the toolkit is found and its host headers compile with this compiler (all four compilers can), `on` = missing is an error - see README "CUDA profiling" |
| `PARSE_COLT` | `off*, on` | collective-timeline engine ("engineering" build, needs patched MPI) |
| `HWCOUNTERS` | `off*, RDPMC` | hardware counters via `perf_event_open` (`TARGET=core`) |
| `MEMPROFILE` | `off*, ...` | allocation profiling (`TARGET=core`) |
| `VIRT2PHYS` | `off*, on` | virtual->physical address resolution |

Run `make install TARGET=... DIAG=on ...` directly from `src/` if you don't
want to go through `Build.sh`'s temp-directory copy dance.

### Compilers with CMake

CMake detects the compiler family from `CMAKE_CXX_COMPILER_ID` (`GNU` - gnu, `Intel`/`IntelLLVM` - intel, `NVHPC`/`PGI` - nvidia,
`Clang` - clang, or amd when the compiler is named `amdclang*`) and installs to `lib/<family>`; `-DTRACTOR_COMPILER=gnu|intel|nvidia|clang|amd` overrides it. Select the toolchain with
`compiler=<name>` before sourcing `env.sh` (e.g. `compiler=nvc:<CUDA version>`, `compiler=clang`) and pass the MPI wrappers
(`-DCMAKE_C_COMPILER=$MPICC -DCMAKE_CXX_COMPILER=$MPICXX`); `env.sh` points the wrappers to the selected compiler. The core
(`-DTRACTOR_TARGET=core`) is configured with the plain compilers instead (`-DCMAKE_C_COMPILER=$CC -DCMAKE_CXX_COMPILER=$CXX`):
an MPI wrapper would link `libmpi` into it, which the configuration refuses.

### GPU APIs

The GPU APIs are shims (`TARGET=class_layers`): each is looked for with the compiler that builds the shims, and only the ones
that are found are built; the choice is printed as `tractor: GPU shims: OpenCL=.. LevelZero=.. OpenACC=..`. The headers
count as present when the compiler can include them (also through `CPATH`, the oneAPI `${CMPLR_ROOT}/include` for Intel, ...),
the libraries must be linkable. Each API has its own switch (CMake spells the values in upper case):

| Switch | Values | Needs |
|---|---|---|
| `OCL_PARSE` | `AUTO*, ON, OFF` | `CL/cl.h` and `libOpenCL` |
| `LZE_PARSE` | `AUTO*, ON, OFF` | `level_zero/ze_api.h` and `libze_loader` |
| `ACC_PARSE` | `AUTO*, ON, OFF` | `acc_prof.h` (GCC >= 9 or NVHPC); always off with the Intel compilers |

`AUTO` enables an API when it is found, `ON` makes a missing one an error, `OFF` skips it. The `Makefile` uses the same
names (`make TARGET=class_layers OCL_PARSE=off ...`) and probes by compiling a one-line program. The OpenACC shim is never
built with the Intel compilers (no `acc_prof.h`), and not with clang either (the probe fails).

### libfabric and MPI editions

The engineering libfabric exports functions (`fi_close`, ...) that the stock one only has as `static inline` in its headers,
and an engineering `libmpi` references them as undefined symbols. Both `Makefile` and CMake read the editions with `nm` and
stop with a "version mismatch" error when the MPI and `$OFIPATH` (system libfabric if unset) do not match. An MPI also counts as
engineering when it defines the patched `mpi_internal_comm_create`. The check is skipped for an MPI that does not link
libfabric (stock Open MPI, MVAPICH 2 verbs), and for the core (no MPI). `TARGET=transport_layers` needs the engineering libfabric (the shims redefine those
functions). The CMake check runs before `find_package(MPI)`, which is why the CMake call has to use the MPI compiler wrappers
(`-DCMAKE_C_COMPILER=$MPICC -DCMAKE_CXX_COMPILER=$MPICXX`, `Build-cmake.sh` does that).

## 9. Sanity check

After building, verify with `ldd` that `libtractor.core.so` resolves `libhwloc`/`libz` (and no MPI) and that
`libtractor.<mpi>.so` resolves the MPI runtime and `libtractor.core.so.0`, then smoke-test:

```sh
LD_PRELOAD=$PEAT_ROOT/mpi.tool/lib/<COMPILER>/libtractor.<mpi>[.eng].so mpirun -n 2 ./your_mpi_app
```

The `com` file written by the library starts with `PEAT TRACTOR V<major>.<minor>. Build Date <date>(<compile date>) by <compiler>`
(compiler name and version), which tells which compiler built the library that was preloaded.

### Tests

- `tests/func-classes/run.sh [p2p|coll|comm|rma|fio|all] [iterations] [ranks]` - the MPI function classes under tractor. The
  toolchain is selected with `TOOLCHAIN=intel|gcc|nvc|clang|amd` (default `intel`) and the libraries come from `lib/<toolchain>`
  (`TRACTOR_LIBDIR=<dir>` overrides, `mpi_type=` replaces the MPICH); the test programs are rebuilt when the toolchain changes.
  The function sets collected are the same for all the toolchains; only the counts of polling calls (`MPI_Test*`, `MPI_Iprobe`,
  ...) vary with timing.
- `tests/openacc/run.sh` - OpenACC under tractor with `gcc -fopenacc` (runs on the host), plus `acc_sim_test`, which raises the
  OpenACC device events itself. `tests/openacc/run_nvc.sh` builds `acc_test` with nvc (`NVC_COMPILER` selects the `compiler=` value, see the script for the default) and runs
  it on the GPU. Both default to `lib/gnu/libtractor.mpich5.eng.so` and the OpenACC shim `lib/gnu/libtractor.acc.so`
  (`TRACTOR_LIB=<lib>[:<lib>...]` selects other libraries).

See [README.md](README.md) sections 1-3 for the full runtime env-var reference.
