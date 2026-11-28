PEAT - Performance (-Estimation &-) Analysing Toolkit

Status: TECHNICAL PREVIEW!!!

However you're welcome to download/compile and use it in your own work.
Estimation capability (pet/urpu/omp.tool) is excluded in main branch.

Contains: mpi.tool 

## Branches

- `main` (this branch) - MPI analysis only (`mpi.tool`). Trace collection (tractor), matching (mat), call tracing (ctt) and a basic version of the qTV trace viewer. The estimation components are not included.
- [`E&E`](https://github.com/peatman/peat/tree/E%26E) - **Experimental** branch, superset of `main`: it contains everything in `main` and adds the estimation capability. Status: technical preview, experimental. The trace format, MPI patches and other common parts are developed there first and then adopted into `main`, so `E&E` may contain changes not yet in `main`. Extra capabilities:
  - `mpi.tool/components/tractor` - a more feature-rich **tractor** trace collector than the one in `main`. `main` has a single monolithic `libtractor*.so` per MPI; `E&E` splits it into a MPI-independent core plus per-MPI layers and optional shims, and adds new event sources:
    - **Library layout**: `libtractor.core.so` (records, nesting, counters, trace writer; no MPI, one for every MPI), `libtractor.<mpi>[.eng].so` (MPI wrappers and communicator tracking, loads the core), and shims preloaded next to them: transport APIs (`libtractor.transport.{psm2,psm3,ucx,ofi}.so`) and event classes (`libtractor.{ompt,acc,opencl,levelzero,cuda,llama}.so`). Layers and shims talk to the core through one plain C structure (`t_shared`), so any shim fits any core variant. A program without MPI preloads the core and the shims only. OMPT is a shim there (built into the core only with `OMPT=on`).
    - **Transport-API profiling**: PSM2, PSM3, UCX and OFI (libfabric) calls under MPI are recorded into `*.transport` files (`PEAT_TRACTOR_COLLECT_TRANSPORT=1`); native Verbs and shared-memory calls with the patched MVAPICH2 (`.transport.patch`). Polling loops are coalesced into one event.
    - **GPU and AI event classes**: OpenCL, Level Zero, OpenACC, CUDA (CUPTI/cuBLAS) and **llama.cpp** pipeline stages with ggml CPU kernels. Non-MPI programs (e.g. llama.cpp applications) can be traced too.
    - **Extra data**: hardware counters via `perf_event_open` (`HWCOUNTERS=RDPMC`), memory allocation profiling (`MEMPROFILE`), virtual-to-physical address resolution (`VIRT2PHYS`), MPI buffer recording (`MPIBUFFERS`).
    - **Build system**: CMake alongside the Makefile, `BuildAll.sh <compiler>` instead of `BuildAllg.sh`/`BuildAlli.sh`, and more compilers: `gnu`, `intel`, `nvidia` (NVHPC), `clang` and `amd` (ROCm). Checks that MPI and libfabric editions (stock/engineering) match.
    - **MPI patches** (`mpi.tool/patches`): adds Open MPI 5.0.10/5.0.11 (trace hooks, Fortran, Level Zero), MPICH 3.4.3 (hooks, Fortran, autoconf), and the MVAPICH2 `.transport.patch` (verbs/SMP/PSM proxies). Patches for the other MPIs are the same as in `main`.
    - **More tests**: OpenACC, OpenCL, llama.cpp/CUDA and Open MPI imbalance tests, extended smoke tests; the shared function table (`mpi.tool/components/common/mpi_func.inc`) grows accordingly.
  - `mpi.tool/components/qTV` - a much more developed **qTV** trace viewer than the one in `main`. Adds a time axis with an overview bar, view history and bookmarks, search by rank/index or function name, statistics of a view or selected region (time per function, MPI time per rank, P2P messages per rank pair), `Analyse` actions that list views with late sender / late receiver messages, event filtering and highlighting, message-linked event framing, table copy/CSV export, snapshots (PNG/JPEG/PDF), and built-in help. `main` keeps the basic viewer. See the qTV README on `E&E`.
  - `mpi.tool/components/pet` - **PET** (Performance Estimation Tool): models MPI application performance from tractor traces plus network/fabric profiles (per-rank/thread timelines, communicators, GPU, OpenMP and fabric events), to estimate behaviour under different transports/networks. Not actively developed: it follows the current trace format and is kept in compilable state only. Non-blocking collectives are **not** supported.
  - `mpi.tool/components/urpu` - **urpu** (User Regions Processing Utility): aggregates statistics for user-instrumented code regions. Serial build, or MPI-parallel `purpu` for traces too large for one node's RAM.
  - `omp.tool` - OpenMP profiling tool built on OMPT callbacks, producing per-region statistics. No extensive testing so far; verified only with the Intel oneAPI compiler (the GNU OpenMP runtime has no OMPT support, so no hooks are called).

PET and urpu are only needed for estimation; they are not required for performance analysis.

## Repository Layout

- `mpi.tool/` - A set of MPI profiling/tracing/analysis tools (trace collector, statistic modules, GPU/collective analysers, trace viewer). See [mpi.tool/README.md](mpi.tool/README.md).

