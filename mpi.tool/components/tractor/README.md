# tractor - Trace Collector Runtime

Part of peat.

## What it does

A low-intrusion, `LD_PRELOAD`-based shared library that intercepts MPI (and optionally OpenMP/OMPT, OpenACC, GPU, and the transport APIs PSM2/PSM3/verbs/UCX/OFI) calls and records them into the trace files consumed by `mat`, `ctt`, `urpu`, `pet` and `qTV`. Also drives the PTP Daemon (PTPD) used to synchronise timings across nodes. Supports Intel MPI, MPICH, MVAPICH and Open MPI on Linux.

It comes as a few libraries (see [BUILD.md](BUILD.md)): the core `libtractor.core.so` (records, nesting, counters, the trace
writer; no MPI, one for every MPI), the MPI layer of each MPI `libtractor.<mpi>[.eng].so` (the MPI wrappers and communicator
tracking; it loads the core next to it), and the shims of the transport APIs (`libtractor.transport.<api>.so`) and of the event
classes (`libtractor.<class>.so`: OMPT, OpenACC, OpenCL, Level Zero, CUDA, llama.cpp, ggml CPU kernels; each records when it is loaded). The MPI layer and the shims reach the core
through one plain C structure only (`t_shared`, `src/t_shim_state.h`), the core reaches the MPI layer through `t_mpi_layer`
(`src/t_mpi_iface.h`), so a shim or an MPI layer fits every variant of the core. An MPI program preloads its MPI layer and
the shims it wants, e.g. `LD_PRELOAD=libtractor.mpich5.eng.so:libtractor.transport.ofi.so`; a program without MPI preloads the
core and the shims.

See [doc/README.md](doc/README.md) for older build/usage/trace-format documentation (note: marked outdated there, kept for reference).

### MPI versions

The MPI layer has the functions of the MPI version of the library (`MPI_VERSION` of its `mpi.h`) and those of MPI 4.0 a library with an older version
declares: Open MPI 5.0 calls itself MPI 3.1, yet has persistent collectives, partitioned communication, `MPI_Isendrecv`, sessions, 46 functions in all. Both builds,
`src/Makefile` and `src/CMakeLists.txt`, give the preprocessed `mpi.h` to `src/mpi_layer.pl` (`-H mpi_h.i`), which looks the functions up there.

## Layout

- `src/tractor.cpp`/`.h` - the core: set-up, end, the trace writer.
- `src/t_shim_state.h` - `t_shared`, what the MPI layer and the shims use of the core; `src/t_class_shim.h` - the event classes' view of it.
- `src/t_mpi_iface.h` - `t_mpi_layer`, what the core uses of the MPI layer (collectives of `nodes_info`, PTPD, communicator and rank translation, the parameters of the MPI records); `src/t_mpi.cpp` implements it, `src/t_mpi_event.h` is the MPI layer's view of a record (`msl_mpi_event`).
- `src/t_comm.cpp`/`.h` - communicator tracking (MPI layer).
- `src/t_transport.cpp`/`.h` - transport-API (PSM2/PSM3/Verbs/UCX/OFI) event profiling.
- `src/t_alloc.cpp`/`.h` - internal allocator/memory tracking used by the library itself.
- `src/t_base_event.cpp`/`.h`, `src/t_stat.cpp`/`.h` - base trace-event and statistic record types.
- `src/t_ompt.cpp` - OpenMP (OMPT) callback hooks for combined MPI+OpenMP tracing.
- `src/t_acc.cpp` - OpenACC profiling-interface callback hooks for combined MPI+OpenACC tracing (the OpenACC shim of `TARGET=class_layers`, not built with the Intel compilers).
- `src/t_topo.cpp` - node/CPU topology capture via `hwloc`.
- `src/t_signals.cpp`/`.h` - signal handling for clean trace flushing on crash/termination.
- `src/elf_parser.cpp`/`.h` - ELF/debug-info symbol resolution for call-site addresses.
- `src/hwcounter.cpp`/`.h` - PAPI hardware performance counter sampling.
- `src/memprofile.cpp`/`.h` - memory allocation profiling hooks.
- `src/virt2phys.cpp` - virtual-to-physical address resolution engine.
- `src/src-ptpd.cpp` - the PTP Daemon (PTPD) used to synchronise clocks across nodes.
- `src/mpi_layer.cpp.in`(`.end`), `src/mpi_layer.pl`, `src/mpi_layer_comm_begin/end.prolog/epilog.h` - templated/generated MPI interception layer.
- `src/cl_layer.pl`/`cl_proto.pl`, `src/ze_layer.pl`/`ze_proto.pl`, `src/ze_api.h` - code generators for OpenCL and Level Zero (GPU) interception layers.
- `src/transport_func_layers.pl`, `src/funcids_convert.pl`(`.old`) - code generators for transport-API functions and MPI function-ID tables.
- `src/pinc/` - per-call-category C++ code snippets included by the generated MPI layer (collectives, requests, local/buffer handling, transport-API direct/poll/ipeek, GPU).
- `doc/` - README and trace format description documents.
- `tests/ci/smoke.sh` - CI end-to-end test of the MPI tracing (func-classes tests under tractor -> mat -> ctt); `tests/ci/llama.sh` - the same for llama.cpp and CUDA: llama-simple under tractor (stages, ggml CPU kernels, llama off, CUDA) -> mat -> ctt, output unchanged, Modules remark; with a GPU also kernel/copy records and their binds. CI runs it on a pinned llama.cpp and Ubuntu's CUDA 12.0 packages, with the CMake (GCC, clang) and make libraries.
- `Build.sh`/`BuildAll.sh` - build scripts: one variant / every library (core, shims, MPI layers; plain and DIAG) for a compiler (gnu, intel, nvidia, clang, amd) across supported MPI.

## Transport-API profiling

Besides MPI/OpenMP/GPU calls, tractor can record events for the transport layer underneath MPI: PSM2, PSM3, UCX and OFI (libfabric), plus, for the patched mvapich2 build, native Verbs (`ibv_*`) and shared-memory (SMPI) channel calls. All layers share the same event/statistics engine (`src/t_transport.cpp`/`.h`, trace output in `*.transport` files) and are code-generated by `src/mpi_layer.pl` from the `CLASS_PSM2`/`CLASS_PSM3`/`CLASS_UCX`/`CLASS_OFI`/`CLASS_VERBS`/`CLASS_SMPI` function entries in `../common/mpi_func.inc`.

- PSM2/PSM3/UCX/OFI calls are intercepted via `dlsym(RTLD_NEXT, ...)`, so they work with any unpatched MPI, provided the process actually calls into the corresponding vendor library.
- Verbs fast-path calls (`ibv_post_send`, `ibv_poll_cq`, ...) are static-inline in `<infiniband/verbs.h>` and can't be `dlsym`-intercepted; they (and SMPI shared-memory calls) are only recorded when built against the patched mvapich2 sources that call `mv2_proxy_ibv_*`/`smpi_*` directly (`TARGET=mvapich2`).
- Hot polling loops (`psm2_mq_ipeek*`, `ibv_poll_cq`, `fi_cq_read`) coalesce consecutive no-op polls into a single event (`num_calls`/`total_clocks_bitween_calls`) instead of one event per call, keeping intrusiveness low.

The core always supports transport records; the wrappers come from:
- `TARGET=transport_layers` - standalone per-layer shim libraries `libtractor.transport.{psm2,psm3,ucx,ofi}.so` (installed under `../../lib/<compiler>/`), added to `LD_PRELOAD` next to the MPI layer. Each shim only ever contains one layer's functions; several can be loaded at once, a layer loaded twice records once (it registers as the class `transport-<layer>`, the second copy stays inert).
- `TARGET=mvapich2` - its MPI layer has verbs (patched `mv2_proxy_ibv_*`/`smpi_*` calls) and psm2 (`dlsym`-intercepted) built in (`src/Makefile`, `TARGET=mvapich2` block: `transport_func_layers+=-l verbs -l smpi -l psm2`), for a mvapich2 build that could in principle run over either its ib-verbs or its opa-psm2 channel.

Runtime switch:
export PEAT_TRACTOR_COLLECT_TRANSPORT=1  - enable transport-API event collection (default: off)

Note: `PEAT_TRACTOR_TRANSPORT_LAYER` is currently non-functional - the env-var parsing in `src/tractor.cpp`, the `t_transport_layer` enum/struct member in `src/tractor.h`, and the runtime `gt_info(transport_layer)!=...` check that `src/mpi_layer.pl`'s `make_class_transport` would generate are all commented out. In practice this means a `TARGET=mvapich2` MPI layer records events for whichever of verbs/psm2 the process actually calls into (nothing is filtered by layer at runtime), and there is currently no way to select a layer for it.

## llama.cpp pipeline profiling

llama.cpp is a shim (`TARGET=class_layers`, `libtractor.llama.so`, preloaded next to the core; the core and the MPI layers never have these wrappers): `LLAMA_PARSE=auto` (default; CMake `-DLLAMA=AUTO`) builds it when llama.cpp's headers are found - `LLAMA_ROOT=<llama.cpp source tree or install prefix>` (default: the `contrib/llama.cpp` submodule when it is checked out), else the installed ones (`pkg-config llama`, `/usr/local/include`, `/usr/include`) - and have the API of the wrappers (checked by `src/t_llama_probe.cpp`: a llama.cpp with another API is left out); `LLAMA_PARSE=on|off` (CMake `-DLLAMA=ON|OFF`) forces it. It adds wrappers for the coarse llama.cpp stages, the `CLASS_LLAMA` entries of `../common/mpi_func.inc` (no change of the library name): `llama_model_load_from_file`, `llama_init_from_model`, `llama_tokenize`, `llama_process`, `llama_get_logits_ith`, `llama_sampler_sample`, `llama_token_to_piece`, `llama_free`, `llama_model_free` and the scheduler calls libllama makes into libggml-base, `ggml_backend_sched_alloc_graph`, `ggml_backend_sched_graph_compute_async`, `ggml_backend_sched_synchronize` (the same for every ggml backend; with a GPU backend the device time shows up in `synchronize`). Besides: the KV cache (`llama_memory_clear`, `_seq_rm/cp/keep/add/div`), state and sessions (`llama_state_*`), `llama_synchronize` and the getters that wait for the computation (`llama_get_logits`, `llama_get_embeddings[_ith|_seq]`), every sampler of a chain (`llama_sampler_apply`, `_accept`) and the costly sampler set-ups (grammar, DRY), model loading from splits or a `FILE`, `llama_model_save_to_file`, `llama_model_quantize`, LoRA and control-vector adapters, `llama_detokenize`, `llama_chat_apply_template`, `llama_opt_init/_epoch`, and in libggml-base `ggml_backend_sched_reserve`, `ggml_backend_sched_graph_compute` and the host <-> backend copies `ggml_backend_tensor_set/get[_async]`. Encoder and decoder passes of `llama_process` are told apart by its first argument, the type; a shim built with `-D_T_LLAMA_PROCESS_ENCODE_ID_` (`src/t_llama_batch.h`) records the encoder pass under an id of its own, `llama_process_encode`. Short per-token setters (`llama_batch_ext_*`) and getters (`llama_n_ctx`, `llama_vocab_*`) are not recorded: a record costs more than the call.

- They are found with `dlsym(RTLD_NEXT, ...)`, so llama.cpp has to be built with shared libraries (`-DBUILD_SHARED_LIBS=ON`), and compiled against the `llama.h` found (two of them take structures by value): use the headers of the llama.cpp the traced llama.cpp was built from.
- Records are nested (`llama_process` -> `ggml_backend_sched_graph_compute_async`, ...; calls a stage makes through the PLT, such as `llama_sampler_sample` -> `llama_sampler_apply`, are its children) and are read as local events by mat/ctt/pet/qTV. Generated from `pinc/llama.code.inc`. The stages nest deeper than the default limit: set `PEAT_TRACTOR_MAX_NESTING_LEVELS=8` (`llama_opt_epoch` > `ggml_backend_sched_graph_compute` > `..._graph_compute_async` > `ggml_backend_tensor_get_async` > `ggml_backend_tensor_get` is five levels).
- Arguments: the records have the class dependent part of the GPU class (`:num_arguments:num_out_arguments:0`, then the values in hex), the values the fields 4 (before the call) and 5 (after it, `rv` the return value) of their `mpi_func.inc` entries list, e.g. `llama_process:3:1:0:<type>:<tokens>:<outputs>:<rv>`, `ggml_backend_tensor_set:2:0:0:<offset>:<bytes>`, `llama_sampler_apply:1:2:0:<candidates in>:<candidates out>:<selected>`, the graph node count for the `ggml_backend_sched_*` calls. The tokens and outputs of a `llama_batch_ext` are counted by the shim, which wraps the calls that fill a batch without recording them (`src/t_llama_batch.h`; -1 when unknown). mat, ctt and pet read them (pet keeps them in its output); the ggml CPU kernel records stay plain.
- `LLAMA_DEPRECATED=on` (CMake `-DLLAMA_DEPRECATED=ON`) adds `llama_decode`/`llama_encode`, deprecated in llama.cpp in favour of `llama_process`; they are under `#ifdef _PARSE_LLAMA_DEPRECATED_` in `mpi_func.inc`.
- A llama.cpp process does not need MPI: the trace is written at exit when it recorded any llama.cpp stage.
- The second remark of the com file lists the modules of the run: the MPI layer and every event-class shim that was loaded, e.g. `0:Modules: MPI 3.1(.openmpi5) OpenCL LevelZero OpenACC CUDA 13.5/CUPTI 130500(recording on) llama.cpp ggml CPU PTPD timer=nano`. CUDA says `recording failed` when CUPTI did not start (reported on stderr once, e.g. no driver); the run goes on without CUDA records.

### ggml CPU kernels

A shim of its own, `libtractor.ggml.so` (built together with `libtractor.llama.so`), wraps the ggml CPU backend (`CLASS_GGML_CPU`, generated from the declarations in llama.cpp's `ggml/src/ggml-cpu/*.h`): `ggml_graph_compute` (once per graph), every `ggml_compute_forward_<op>` kernel, `ggml_cpu_extra_compute_forward` (the extra buffer types' own kernels - repacked Q4_0/Q4_K/IQ4_NL weights (`CPU_REPACK`), AMX, ...: their matmuls never call `ggml_compute_forward_mul_mat`) and `ggml_barrier` between nodes.

- Recorded when `libtractor.ggml.so` is preloaded (as well as `libtractor.llama.so` for the stages): every worker thread records its share of every node (some thousands of records per generated token). Measured on an 8-core desktop: about 5% slower generation; the stages alone are within noise.
- Set `PEAT_TRACTOR_MAX_THREADS` to the number of CPUs + 8 (every worker thread of the CPU backend records) and `PEAT_TRACTOR_MAX_NESTING_LEVELS=8` (the main thread nests `llama_process` > `ggml_backend_sched_graph_compute_async` > `ggml_graph_compute` > kernel > `ggml_barrier`). Too low limits abort the run with a message naming the setting.
- Calls inside libggml-cpu are only intercepted when they go through the PLT: GCC's default for `-fPIC` code. Check a build with `objdump -d libggml-cpu.so | grep 'call.*ggml_compute_forward_rope@plt'`; clang and icx call (or inline) them directly unless built with `-fsemantic-interposition`.
- `ggml_cpu_extra_compute_forward` is tried first for every node: a short record when the node is not one of an extra buffer type.

## CUDA profiling (CUPTI) and cuBLAS

CUDA is a shim (`TARGET=class_layers`, `libtractor.cuda.so`): it is built when a CUDA toolkit is found (`CUPTI_PARSE=auto`), `CUPTI_PARSE=on|off [CUDA_ROOT=<CUDA toolkit>]` (CMake: `-DCUPTI=ON|OFF|AUTO [-DCUDA_ROOT=...]`, which also selects `PEAT_TIMER=nano`) sets it explicitly. It consists of `src/t_cupti.cpp` and the `CLASS_CUDA`/`CLASS_CUBLAS` entries of `../common/mpi_func.inc` (linked to that toolkit's `libcupti`: use the CUDA version the application runs with). It records when it is loaded. Independent of `LLAMA_PARSE`, works for any CUDA application.

- Compilers: only host CUDA headers are compiled (`cupti.h`, `cublas_v2.h`, `cublasLt.h`), so it is not tied to a compiler or to nvcc. Checked with g++ 16, clang 23, nvc++ 26.9 (`TARGET=openmpi`; `openmpi5` adds `-fms-extensions`, which nvc++ rejects) and icpx 2026.1 (`COMPILER=intel`, Intel MPI, Makefile and CMake: `libtractor.impi.so` and the llama.cpp and CUDA shims), CUDA 12.0 (CUPTI API 18, Debian/Ubuntu packages), 12.9 and 13.5: the activity records are read through layouts every CUPTI from CUDA 11.8 on has (`Kernel9`, `Memset4`, and `Memcpy5`/`Synchronization`/`GraphTrace`, whose newer versions only add fields at the end). `auto` decides with a probe compiled by the MPI wrapper with the compiler's own options, so a compiler or a machine that cannot build it just builds without it (without the CUDA layer then; `PARSE_GPU=on` with no GPU API found at all gives the usual warning); `on` stops with what was missing.
- Toolkit: `CUDA_ROOT`, else `NVHPC_CUDA_HOME` (set by env.sh for `compiler=nvc:<cuda version>`), `CUDA_HOME`, `CUDA_PATH`, `/opt/cuda`, `/usr/local/cuda`, `/usr`. CUPTI is found in all three layouts: `extras/CUPTI/{include,lib64}` (NVIDIA installers, NVHPC), `targets/x86_64-linux/{include,lib}` (e.g. Arch's `cuda`) and `include`, `lib/<multiarch>` (Debian/Ubuntu `nvidia-cuda-dev` + `libcupti-dev`, found as `/usr`; system directories are not added to `-I`/`-L`/rpath). The library is tied to that toolkit's `libcupti.so.<major>`: with several CUDA versions installed, set `CUDA_ROOT` to the one the application is built with (a CUDA 12 application, e.g. for pre-Turing GPUs, is not traced by a library built against `/opt/cuda` = CUDA 13).
- Build scripts: `src/Makefile` and `src/CMakeLists.txt` read `LLAMA_PARSE`, `LLAMA_ROOT`, `LLAMA_DEPRECATED`, `CUPTI_PARSE` and `CUDA_ROOT` from the environment themselves (CMake: where the `-D` option is not given; a `LLAMA_ROOT` from the environment alone makes it `-DLLAMA=ON`), so `Build.sh` and `Build-cmake.sh` pass nothing. In the `BuildAll.sh` builds the llama.cpp and CUDA shims are there whenever their headers/toolkit are found.

- GPU activity (CUPTI activity API): every kernel, copy (`cuda_memcpy_htod`/`dtoh`/`dtod`/`ptop`/`htoh`), `cuda_memset` and synchronization (`cuda_sync_context`/`stream`/`event`/`stream_wait_event`), as top-level records on a thread lane of its own per CUDA context and stream. CUPTI takes its timestamps from tractor's clock, so they are on the host time line. A kernel record is written with the kernel's own name - demangled, without return type and parameter list, `::` as `.` (`:` separates the fields), e.g. `mul_mat_vec_q<(ggml_type)2, 1, false, false, false>` - instead of `cuda_kernel`; the tools give a name they do not know an id of its own (`Func_ID::add_by_name()`), so the kernels are reported one by one. `PEAT_TRACTOR_CUDA_GRAPH_TRACE=1` records whole CUDA graphs (`cuda_graph`) instead of their kernels.
- Host CUDA runtime calls (CUPTI callback API): `cudaLaunchKernel`, `cudaMemcpyAsync`, `cudaStreamSynchronize`, ... (the `cuda*` entries of `mpi_func.inc`), nested where they are made (`llama_process` > `ggml_backend_sched_graph_compute_async` > `cudaLaunchKernel`). No call site address: from a CUPTI callback only libcupti's frames are at hand.
- cuBLAS: `dlsym` wrappers of the compute calls ggml-cuda makes (`cublasGemmEx`, `cublasGemmBatchedEx`, `cublasGemmStridedBatchedEx`, `cublasSgemm_v2`, `cublasSgemmBatched`, `cublasSgemmStridedBatched`, `cublasStrsmBatched`, `cublasLtMatmul`); their GPU kernels are recorded by CUPTI under cuBLAS's names (e.g. `maxwell_sgemm_128x64_tn`).
- Record layout: every CUDA and cuBLAS record has the class dependent part of the GPU class (`:num_arguments:num_out_arguments:num_extra_arguments`, see doc/Tractor.Trace.Format.Description.pdf), its arguments (hex) are:

  | record | arguments |
  |---|---|
  | host CUDA call (`cuda*`) | correlation |
  | kernel (written by its name) | correlation, stream, grid x, y, z, block x, y, z, shared memory bytes |
  | `cuda_memcpy_*`, `cuda_memset` | correlation, stream, bytes |
  | `cuda_sync_*` | correlation, stream (`ffffffff`: device wide) |
  | `cuda_graph` | correlation, stream, graph id |
  | cuBLAS call | none |

  The correlation id is CUPTI's: a GPU record and the host call that caused it (`cudaLaunchKernel`, `cudaMemcpyAsync`, ...) have the same one. mat pairs them (`GPU::parse_cuda()`): one `PEAT_RT_Bind_Completion` line per pair in the bind file (call -> GPU record), and the time from the start of the call to the end of the GPU work in its GPU statistics (transfers keyed by bytes, executions by stream). qTV draws the pairs as GPU execution (launches, `cudaGraphLaunch`), GPU transfer (`cudaMemcpy*Async`, `cudaMemset*`) or completion (synchronizations) messages. The readers take every record of the CUDA group and every function they only know by the name in the record (`peat_is_cuda_func_id()` in `common/mpi_func_ids.h`) as a GPU class one.
- Every CUDA stream's GPU records take a thread of their own: set `PEAT_TRACTOR_MAX_THREADS` to the number of CPUs + 24 and, under llama.cpp, `PEAT_TRACTOR_MAX_NESTING_LEVELS=8`. Too low limits abort the run with a message naming the setting.
- The GPU records still buffered by CUPTI are flushed from an exit handler registered at the first CUDA call (it runs before the CUDA runtime's own ones) and again before the trace is written.
- Measured on a GTX 1080 with llama.cpp (1B model, every layer on the GPU): about 5-10% slower generation, 68k kernels per 128 tokens.

## Processes without MPI rank

A process not started by an MPI launcher (no `PMI_RANK`/`OMPI_COMM_WORLD_RANK`, e.g. a llama.cpp application) is written as rank 0 of a one-rank, one-node run, under the per-process template `<PEAT_TRACTOR_FILE>_<pid>`: `tractor_t_<pid>.app.gz`, `tractor_t_<pid>.{mpi,com}.0.gz`. The node records of the `.app` file (host, frequencies, sync points) are filled from the process itself, so ctt/mat/qTV read it as any other trace: `ctt -i tractor_t_<pid>`. An MPI program started without a launcher gets the same names; that it is an MPI program is known from its call of `MPI_Init`, and from there on it is traced as a run on one rank, communicators and transport included. (The pid is joined with `_`, not `.`: the tools take the rank from the first dot-separated part of a file name that starts with a digit.)

The trace is written when the process took records of a class that needs no MPI: llama.cpp stages, CUDA, or any record of an event-class shim (OMPT, OpenACC, OpenCL, Level Zero). So an OpenMP program without MPI is traced by preloading the core and the OMPT shim, `LD_PRELOAD=libtractor.core.so:libtractor.ompt.so ./app` (`libtractor.core.so` and the shim must come from the same build, the shim takes its timestamps with the core's clock), and its `.com` file says `Modules: no MPI OMPT ...`. A process that took no such record (e.g. a launcher such as `mpiexec.hydra` run with the MPI layer preloaded) writes no trace. The OMPT records of such a process are the thread, parallel-region and synchronization events only; there is no MPI time to relate them to. Checked with Intel- and AMD-built (ROCm `amdclang`, the `clang` family) libraries.

No run-time switches of the event classes: a class records when its shim is preloaded, and is not recorded when it is not (see the removed `PEAT_TRACTOR_PARSE_*` variables below).

## Not supported: MPI_Comm_spawn

Processes the application starts by `MPI_Comm_spawn` or `MPI_Comm_spawn_multiple` are not traced, and there are no plans to
support them: they have an `MPI_COMM_WORLD` of their own, so theirs would be a second, unrelated trace. tractor switches itself
off in them with one message. The processes that spawn them are traced as usual; in their trace the spawned processes are
rank -1 in the communicators that have them (`MPI_Intercomm_merge`), and messages to and from them have no peer.

## Known issues

### MPI-IO on stock (unpatched) MPICH-based MPIs: ROMIO's internal calls leak into the trace

ROMIO is meant to make all its internal MPI calls through `PMPI_*` (`src/mpi/romio/adio/include/mpipr.h` renames them), so the trace shows the application's `MPI_File_*` call only. In older releases that list is incomplete, and the missing calls reach tractor's `MPI_*` wrappers. They run on a communicator ROMIO created with `PMPI_Comm_dup`, which a stock tractor never sees created. Result:

- `Can't find communicator <handle>` errors on stderr when the trace is written;
- records of those calls carry the raw communicator handle instead of a global id, and their peer ranks are wrong (negated);
- the application itself is not affected.

| MPI (stock)                     | calls that leak                                                                                                                           |
|---------------------------------|-------------------------------------------------------------------------------------------------------------------------------------------|
| MPICH 5.0.1, 5.0.2              | none                                                                                                                                      |
| MPICH 4.3.x, MVAPICH 4.1        | the large-count `_c` calls of collective I/O (`MPI_Isend_c`, `MPI_Irecv_c`, `MPI_Issend_c`, `MPI_Bcast_c`, `MPI_Alltoallv_c`, `MPI_Get_c`, `MPI_Put_c`, ...) |
| MPICH 3.4.x, MVAPICH2 2.3.x     | `MPI_Iallgather`/`MPI_Iallreduce`/`MPI_Ialltoall`/`MPI_Ibcast` (`MPI_File_iread_all`, `MPI_File_iwrite_all`), `MPI_Win_*`/`MPI_Get`/`MPI_Put` (one-sided aggregation) |

All MPIs also leak one `MPI_File_set_errhandler(MPI_FILE_NULL, ...)` at finalize (ROMIO's `ad_end.c`); `mpipr.h` deliberately leaves ROMIO's own `MPI_File_*` names alone.

Workaround: use an MPI built with the hook patches from `mpi.tool/patches` (they complete `mpipr.h`, see note 3 in its README) and the engineering tractor (`*.eng.so`), or MPICH >= 5.0.1. The engineering tractor alone (on an MPI patched before `mpipr.h` was completed) already resolves the communicator - it learns it from the `mpi_internal_comm_create` hook - but the calls still appear in the trace.



Tractor usage guideline:
1. Required
1.1. General 
PEAT_ROOT=<PEAT_ROOT>

Fortran calls: the Fortran bindings of an out of the box MPI call PMPI_xxx, which tractor does not wrap, so they are not traced.
- MPICH, MVAPICH and Open MPI: apply the MPI's `<name>.fortran.patch` (see mpi.tool/patches and BUILD.md) and export its redirect variable at run time
  (`MPICH_FORTRAN_MPI_REDIRECT`, `MV2_FORTRAN_MPI_REDIRECT`, `MVP_FORTRAN_MPI_REDIRECT` or `OMPI_FORTRAN_MPI_REDIRECT`):
  the Fortran wrappers then call the C MPI_xxx entry points and every Fortran call is traced once.
- Intel MPI (cannot be patched): a custom libmpifort (which calls MPI_xxx instead of PMPI_xxx) has to be compiled (for Intel MPI the one from mpich 3.4.2 is ok):
  export LD_LIBRARY_PATH=<PATH_TO_libmpifort.so_DIRECTORY>:$LD_LIBRARY_PATH


mpi={impi, mpich5.eng, openmpi5, ...} (the MPI layer; it loads libtractor.core.so next to it)

LD_PRELOAD=$PEAT_ROOT/mpi.tool/lib/<compiler>/libtractor.${mpi}.so
(a core variant first: LD_PRELOAD=.../libtractor_dbg.core.so:.../libtractor.${mpi}.so)

If you want to execute PTP Daemon please do it manually. (needed for traces of several nodes: for the estimation (pet), the waits for late partners (mat, pet) and the common time line (qTV); mat matches the calls without it)
1.2. PControl related.
export PEAT_TRACTOR_PCONTROL={0 or 1} 1 if pcontrol is used, 0 (default) pcontrol is not used.
export PEAT_TRACTOR_PCONTROL_FUNCS={comma separated list}  (no spaces or other delimiters allowed) a list of mpi functions with will be 
    traced even outside of any pcontrol (MPI_Init, MPI_Init_thread, MPI_Finalize  and MPI_Pcontrol are included anyway). 
export PEAT_TRACTOR_PC_LEVELS=<comma_separated_list> list of pcontrol levels to handle (default: all).
    Levels are numbers from 1 to 31: MPI_Pcontrol(x) opens level x, MPI_Pcontrol(-x) closes it. Only x has to be listed. Other values are ignored
    with a warning, both in this list and in the calls of the program (MPI_Pcontrol(0), MPI_Pcontrol(100)).

!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!
!!!! No matter what PCONTROL options are used MPI_INIT,MPI_INIT_THREAD_MPI_FINALIZE and MPI_PCONTROL are recorded ANYWAY! !!!!!
!!! It's essential to use pinning that explicitly "nails" ranks to cores (i.e. DO NOT allow ranks to migrate accross cores !!!!
!!!!!!!!! otherwise there may be discrepancies in event timings (rdtsc returns different results for different cores) !!!!!!!!!
!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!

2. Optional:
export PEAT_TRACTOR_FILE=<trace_file_name_template>  - main file(s) template. If omitted tractor will use "tractor_t"
export PEAT_TRACTOR_DIR=<working_directory>  - Directory where trace files will be locared. If omitted tractor will use current one.
export PEAT_TRACTOR_TMP_DIR=<temp_directory>  - Directory for temporal files (realtime dumping). If omitted equals PEAT_TRACTOR_DIR. 
    Use as fast FS as possible. /tmp seems to be OK.

export PEAT_TRACTOR_PRINT_FUNC_NAMES=0 - places function IDs instead of names in the trace file
export PEAT_TRACTOR_STORE_MAP=1 store map files (useful for debugging or manual symbol resolution)
export PEAT_TRACTOR_WRITE_TRACE=0 Do not write main trace file if you want only statistic.
export PEAT_TRACTOR_USE_REALTIME_DUMP=1 dump events once the buffer is full. Decreases tractor memory footprint but increases 
intrusiveness.
export PEAT_TRACTOR_RETURN_LEVELS={comma separated list} (no spaces or other delimiters allowed), Return levels for stack unwind 
    recording. Example: "0,3,7" will save 3 levels 0-th, 3-rd and 7-th (from the lowest one up, whatever the order given). Default "0".
    Levels > 0 walk the frame-pointer chain, so the application (and any library between it and MPI) must be
    compiled with -fno-omit-frame-pointer; without it the stack walk crashes.
export PEAT_TRACTOR_INCLUDE_EVENTS={comma separated list} (no spaces or other delimiters allowed) a list of mpi functions with will be 
    traced other will be ignored (MPI_Init, MPI_Init_thread, MPI_Finalize  and MPI_Pcontrol are included anyway). 
export PEAT_TRACTOR_EXCLUDE_EVENTS={comma separated list} (no spaces or other delimiters allowed) a list of mpi functions with won't be 
    traced  (MPI_Init, MPI_Init_thread, MPI_Finalize  and MPI_Pcontrol are included anyway). 

export PEAT_TRACTOR_INCLUDE_FULL_STACK_EVENTS, PEAT_TRACTOR_EXCLUDE_FULL_STACK_EVENTS - select (include or exclude) events for full or partial (level 0) 
stack unwind (useful if some functions like MPI_Init is located on top and others deep down - avoids crashing) 

export PEAT_TRACTOR_COLLECT_TRANSPORT=1 - collect transport-API (PSM2/PSM3/UCX/OFI/Verbs) events, when tractor was built with transport-API 
    support. See "Transport-API profiling" above for build details (PEAT_TRACTOR_TRANSPORT_LAYER is currently non-functional, see there).

export PEAT_TRACTOR_RESOLVE=0 - do not resolve communicators and ranks i.e. write them "as is". Sometimes usefull for debugging purposes. 
export PEAT_TRACTOR_BOUNDARIES={comma separated list} (no spaces or other delimiters allowed) a list of boundaries which groups message 
    sizes (for statistic section in ".com" file), in any order; 0 and LLONG_MAX are added, so every size has a group.
    Default is {0,16,64,256,16384,262144,LLONG_MAX}.
export PEAT_TRACTOR_MIN_ADDRESS=<min_adress>
export PEAT_TRACTOR_MAX_ADDRESS=<max_adress>
    are system specific. Usualy user should leave them blank.
export PEAT_TRACTOR_USE_SIGNALS=1 - Install handlers for some system signals to catch exceptions or MPI daemon termination signals
export PEAT_TRACTOR_MAX_THREADS=<value> maximum allowed threads (default 6, safe selection is OMP_NUM_THREADS+5)
export PEAT_TRACTOR_FULL_<CLASS>_UNWIND full (1) or partial (1st caller on every level) (0) stack unwind of the records of an
    event class, CLASS: OMPT, ACC, OPENCL, LEVELZERO, CUDA, GGML (default 0: their functions are called by runtimes or
    run in runtime worker threads, which may have no frame pointers, a full unwind can crash there) and LLAMA (default 1,
    called by the application). A record gets the full stack only if its class allows it and the
    PEAT_TRACTOR_INCLUDE/EXCLUDE_FULL_STACK_EVENTS selection includes it; the MPI records follow the selection only.
Removed, no effect: PEAT_TRACTOR_PARSE_OPENMP, PEAT_TRACTOR_PARSE_OPENACC, PEAT_TRACTOR_PARSE_LLAMA,
    PEAT_TRACTOR_PARSE_GGML_CPU, PEAT_TRACTOR_PARSE_CUDA. An event class records when its shim is preloaded and not
    otherwise: libtractor.ompt.so (OpenMP), libtractor.acc.so (OpenACC; it registers itself with the OpenACC runtime and
    appends itself to ACC_PROFLIB), libtractor.llama.so (llama.cpp stages), libtractor.ggml.so (ggml CPU kernels),
    libtractor.cuda.so (CUDA and cuBLAS).
export PEAT_TRACTOR_CUDA_GRAPH_TRACE=1 record whole CUDA graphs instead of their kernels

PTP Daemon can be executed either by hand using "&" or by tractor itself using values below

export PEAT_TRACTOR_PTPD_EXECUTABLE=<ptpd_daemon_executable> - if omitted tractor will attempt to identify correct daemon by itself
export PEAT_TRACTOR_PTPD_OUTPUT=<output_file> - if omitted, <trace name>.ptp in the trace directory; mat, pet and qTV read only that name
export PEAT_TRACTOR_PTPD_NODEFILE=<nodefile> - the file must exist and contains correct nodes list. if omitted tractor will build it by itself.  
export PEAT_TRACTOR_PTPD_TIMENODE=<timenode_hostname> - if omitted timenode won't be used.
export PEAT_TRACTOR_PTPD_UI=<update_interval_in_microseconds> - default (if omitted) 100000 usec (0.1 sec)
export PEAT_TRACTOR_USE_PTPD=1 enables starting PTP Daemon by tractor (otherwise it has to be executed manually). 

Usualy PTPD is not required unless trace will later be used in qTV or PET, so you may switch it off. 
Tractor PTPD starting functionality was not thoroughly tested so use it with caution.

3. Executing 
a. without PTPD or with "auto" PTPD
mpiexec.hydra -launcher ssh -genvall -genv LD_PRELOAD $LD_PRELOAD <your_usual_parameters>
(adding -genvall and -launcher ssh is strongly suggested)

b. (with ptpd executed manually)
  mpiexec.hydra -launcher ssh -genvall -ppn 1 -f <PEAT_TRACTOR_PTPD_NODEFILE> -n `cat <PEAT_TRACTOR_PTPD_NODEFILE> | uniq |wc -l` <PEAT_TRACTOR_PTPD_EXECUTABLE> <PTPD_UI>  <PEAT_TRACTOR_PTPD_OUTPUT> wb <time_node_used> &
  mpiexec.hydra -launcher ssh -genvall -genv LD_PRELOAD $LD_PRELOAD <your_usual_parameters>
  where
  time_node_used = 1 if first entry in nodefile is time node host (otherwise 0).
  All other names between <> are corresponded to environment variables above. 
  After main program finishes PTPD daemon must be terminated.
  ssh `cat <PEAT_TRACTOR_PTPD_NODEFILE> | uniq | head -1` killall <PEAT_TRACTOR_PTPD_EXECUTABLE>
