# mat - Matching Tool

Part of peat.

## What it does

Reads the raw trace files produced by `tractor` (P2P, collective, GPU and communicator records), matches send/receive and collective calls across ranks, and builds per-function timing and message-size statistics (occurrences, durations, transferred bytes).

Buildable in two flavors from the same sources (`Makefile` `TARGET=`):
- `serial` - plain single-process `mat` binary, simplest option for traces that fit in one system's RAM.
- `impi`/`mvapich2`/`ompi` - MPI-parallelised `pmat.<target>` ("parallel mat") binary that distributes matching/statistics work across ranks, for extremely large traces where a single system's RAM isn't sufficient.

Available on Linux (GNU Makefile) and Windows (MSVC solution).

## Modes

- Default (binding only): writes the `.bind` files and `.trace.info` next to the trace (or into `-o <dir>`), without reading the
  timestamps of the trace. pet reads them together with the raw trace: `mat -i tractor_t`, then
  `pet -w <trace dir> -i tractor_t ...`. `-m`/`--matching-only` selects this mode too; it is kept for old command lines.
- `-f`/`--full`: also rewrites the `.mpi` files with absolute times into `out` under the input directory (or `-o <dir>`), corrects negative times and
  calculates the imbalance statistics. `.trace.info` tells where the `.mpi` files are and which times they have (line
  `87|<0 relative, 1 absolute>|<dir>`): qTV opens the rewritten files by the `.trace.info` in `out`.
- `--check-trace` (with either mode): warnings about what is suspicious in the trace though not an error of the program.
  Now: communicators that `MPI_Comm_free` was called for on some of their ranks only, or on none (`MPI_Comm_free` is
  local, so pet treats it as a local call); nonblocking requests (`MPI_Irecv`, `MPI_Isend`, `MPI_I*` collectives, ...)
  never completed: no `MPI_Test`/`MPI_Wait*`, `MPI_Request_free` or `MPI_Cancel` of them in the trace (for example the
  completions were excluded from tracing), one warning per rank and function with the ids of the first such call. pet
  cannot estimate such a trace. Point-to-point records left without a peer and collectives not entered on all their
  ranks, one warning per record; mat reports them only with this option.


## Layout

- `mat.cpp`/`mat.h` - core matching/statistic engine.
- `collectives.cpp`/`.h` - collective-operation specific matching logic.
- `p2pal.cpp`/`.h` - point-to-point (send/recv) matching logic.
- `gpu.cpp`/`.h` - GPU activity record handling.
- `comm.cpp`/`.h`, `requests.cpp`/`.h`, `tevent.cpp`/`.h` - communicator, request and timed-event bookkeeping.
- `main.cpp` - CLI entry point, argument parsing and output file generation.
- `Build.sh`/`BuildAll.sh`/`Makefile` - build scripts; `Makefile TARGET=` selects `serial` (`mat`) or `impi`/`mvapich2`/`ompi` (`pmat.<target>`).

