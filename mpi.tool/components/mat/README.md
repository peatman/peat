# mat - Matching Tool

Part of peat.

## What it does

Reads the raw trace files produced by `tractor` (P2P, collective, GPU and communicator records), matches send/receive and collective calls across ranks, and builds per-function timing and message-size statistics (occurrences, durations, transferred bytes).

Buildable in two flavors from the same sources (`Makefile` `TARGET=`):
- `serial` - plain single-process `mat` binary, simplest option for traces that fit in one system's RAM.
- `impi`/`mpich`/`mvapich2`/`ompi` - MPI-parallelised `pmat.<target>` ("parallel mat") binary that distributes matching/statistics work across ranks, for extremely large traces where a single system's RAM isn't sufficient.

Available on Linux (GNU Makefile) and Windows (MSVC solution).

## Waits for late partners

`--full` tells how long the calls waited for ranks that had not entered the operation yet. An operation cannot be over before
its partner enters it (posts it, for a nonblocking one), so the time from the entry of a call to the entry of the latest
partner it needed is a wait: `Late partner` in the tables, `% wait` is its share of the time of the calls that could wait. What
follows is the transfer or the progress of the library and is not counted. The table `Waits for late partners` tells which
rank was waited for and by whom.

- The wait of a nonblocking operation is the one of the call that completes it. A call completing several operations
  (`MPI_Waitall`) waits once: its wait goes to the operation with the latest partner, the others get 0.
- Whom a collective waits for: all the ranks; `Bcast` and `Scatter` the root; `Reduce` and `Gather` only the root waits, for
  all; `Scan` and `Exscan` the lower ranks of the communicator.
- `-`: not known. Ordinary sends (they may be over before the receive is posted), neighborhood collectives, collectives on
  intercommunicators.
- Not counted: a partner that entered after the end of the call, the time between unsuccessful `MPI_Test` calls.
- Nested calls are counted in the table of their function, but not in `Waits for late partners`.
- The times of the ranks are brought to one clock by the data of the PTP daemon (PTPD, the `.ptp` file). What error is left between
  the nodes goes to the waits; a run on several nodes traced without PTPD has no correct waits between them.
- pmat: every process prints the calls it has matched. A call completing several requests is not counted for those matched by
  another process.

## MPI_Pcontrol regions

`--full` prints the tables apart for every `MPI_Pcontrol` region found in the trace, nothing has to be listed.

- `MPI_Pcontrol(x)` opens the region `x`, `MPI_Pcontrol(-x)` closes it; `x` is from 1 to 31. Other values are ignored with a
  warning.
- Regions may overlap. A call is counted in every region open at that time, so the sum over the regions may exceed the whole;
  the calls made while no region is open have tables of their own.
- Opening a region that is open already changes nothing: the first `MPI_Pcontrol(-x)` closes it.
- Every rank has its own regions: a collective is counted for each rank in the regions open on that rank.

## Modes

- Default (binding only): writes the `.bind` files and `.trace.info` next to the trace (or into `-o <dir>`), without reading the
  timestamps of the trace. pet reads them together with the raw trace: `mat -i tractor_t`, then
  `pet -w <trace dir> -i tractor_t ...`. `-m`/`--matching-only` selects this mode too; it is kept for old command lines.
- `-f`/`--full`: also rewrites the `.mpi` files with absolute times into `out` under the input directory (or `-o <dir>`), corrects negative times and
  prints the statistics of the calls and the waits for late partners (see below). `.trace.info` tells where the `.mpi` files are and which times they have (line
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
- `Build.sh`/`BuildAll.sh`/`Makefile` - build scripts; `Makefile TARGET=` selects `serial` (`mat`) or `impi`/`mpich`/`mvapich2`/`ompi` (`pmat.<target>`).

