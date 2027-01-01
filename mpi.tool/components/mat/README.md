# mat - Matching Tool

Part of peat.

## What it does

Reads the raw trace files produced by `tractor` (P2P, collective, GPU and communicator records), matches send/receive and collective calls across ranks, and builds per-function timing and message-size statistics (occurrences, durations, transferred bytes).

Buildable in two flavours from the same sources (`Makefile` `TARGET=`):
- `serial` - plain single-process `mat` binary, simplest option for traces that fit in one system's RAM.
- `impi`/`mpich`/`mvapich2`/`ompi` - MPI-parallelized `pmat.<target>` ("parallel mat") binary that distributes matching/statistics work across ranks, for extremely large traces where a single system's RAM isn't sufficient.

Available on Linux (GNU Makefile) and Windows (MSVC solution).


## Layout

- `mat.cpp`/`mat.h` - core matching/statistic engine.
- `collectives.cpp`/`.h` - collective-operation specific matching logic.
- `p2pal.cpp`/`.h` - point-to-point (send/recv) matching logic.
- `gpu.cpp`/`.h` - GPU activity record handling.
- `comm.cpp`/`.h`, `requests.cpp`/`.h`, `tevent.cpp`/`.h` - communicator, request and timed-event bookkeeping.
- `main.cpp` - CLI entry point, argument parsing and output file generation.
- `Build.sh`/`BuildAll.sh`/`Makefile` - build scripts; `Makefile TARGET=` selects `serial` (`mat`) or `impi`/`mpich`/`mvapich2`/`ompi` (`pmat.<target>`).


## Waits for late partners

mat (not with `-m`) tells how long the calls waited for ranks that had not entered the operation yet. An operation cannot be over before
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


## Output

- `.bind` files: which records belong together. A record is named by its ids followed by the ids of the `MPI_*_init` call its
  operation was started from (`-1` in every id column if there is none).
- `.mpi` files with absolute times (not with `-m`, which writes only the `.bind` files and `.trace.info`).
- `.trace.info`: line `86|<number of mat ranks>|<1 with --print_on_send>`; line `87|<0 relative, 1 absolute>|<dir>` tells where the
  `.mpi` files are and which times they have.

The files have the format of the E&E branch: its pet and qTV read them.
