# Profiles for pet

This directory is for the measured profiles pet estimates with. There are two kinds of files:

| File | Option | What it tells | Written by `pet -g` as |
|---|---|---|---|
| transport profile, `*.in` | `-t` | bandwidth, latency and CPU time of the messages, for every transport | `0.transport_stat.trc.txt` |
| function split profile, `*.split` | `-f` | prolog and epilog of the MPI calls: the CPU work before and after the transfer | `0.function_split_stat.trc.txt` |

A profile is valid only for the CPU, memory, network, MPI library and transport it was measured on. Tell them in the name:
`<cpu>-<memory>-<network and speed>-<transport>-<mpi>.in`, for example `8260-2993-ddr4_2933-ib_200-verbs-mpich_5.0.1.in`.

## How to make one

Four steps: trace the test `Tune/tune_pet.c`, run mat, run `pet -g`, check the result and set by hand what a trace does not tell.

### 1. Trace tune_pet

Build it with the MPI library to be measured (`mpicc -O2 -o tune_pet tune_pet.c`) and run two ranks under tractor. Both on one node measure
the memory, one on each of two nodes measure the network. Nothing else should run on the machines.

```
export PEAT_TRACTOR_WRITE_TRACE=1 PEAT_TRACTOR_STORE_MAP=1 PEAT_TRACTOR_PRINT_FUNC_NAMES=1
export MPICH_POSIX_NUM_COLLS_THRESHOLD=1000000000        # MPICH, see below
mpiexec -n 2 -bind-to core -genv LD_PRELOAD <dir>/libtractor.<mpi>.so ./tune_pet 16 60401 1f
```

- **Two nodes**: add `PEAT_TRACTOR_USE_PTPD=1`, their clocks differ and the PTP daemon records by how much. Gather the trace files of
  both nodes in one directory.
- **Function split profile**: it needs transport records. Add `PEAT_TRACTOR_COLLECT_TRANSPORT=1` and preload the shim of the transport
  after the MPI layer (`libtractor.transport.{shm,ofi,ucx,psm2,psm3}.so`). Without them only the transport profile is of use.
- **MPICH_POSIX_NUM_COLLS_THRESHOLD**: after so many collectives MPICH takes them through shared memory, where they leave no messages in the
  trace. tune_pet makes tens of thousands of MPI_Bcast, so the number has to be big. The traces to be estimated need it too.

The arguments of tune_pet are the radix of the two masks, the mask of the tests and the mask of the sizes. In hex (radix 16):

| Test | Measures | | Test | Measures |
|---|---|---|---|---|
| 1 | MPI_Send | | 400 | MPI_Bcast: MPIC_Send |
| 2 | MPI_Ssend | | 800 | MPI_Scatter: MPIC_Isend |
| 8 | MPI_Isend | | 1000, 2000 | several MPI_Isend, one way and across |
| 10 | MPI_Issend | | 4000 | MPI_Ibcast: MPIC_Isend |
| 40 | MPI_Start of a send | | 8000 | MPI_Allgather: MPIC_Sendrecv |
| 80 | MPI_Start of a synchronous send | | 10000 | MPI_Iallgather: MPIC_Isend, MPIC_Irecv |
| 200 | MPI_Startall | | **20000** | **ping-pong: the latency, always include it** |
| 40000 | MPI_Sendrecv of a rank to itself, on one node | | 80000 | MPI_Ineighbor_alltoall: 8 short messages at once |

The estimation reads the lines of the blocking sends: MPI_Isend takes the one of MPI_Send, MPIC_Isend and MPIC_Sendrecv the one of MPIC_Send.
So `20401` is enough for most programs, `7ffff` is everything pet -g uses. `80000` is for looking at the trace: the time between the releases
of two requests in MPI_Wait is the work on one message. Run it alone, on as many ranks as the programs have: on 4 ranks of an i9-11900K it
is 290 ns, on 2 ranks 250 (one sender, a higher frequency). Add `40000` (`60401`) to the run on one node for programs with
MPI_Alltoall or other messages of a rank to itself. Take that trace with transport records (see above): without them the whole cost of
MPI_Sendrecv counts as the CPU time of the message.

Sizes, bit by bit: 1 - up to 16 bytes, 2 - 64, 4 - 512, 8 - 4 KB, 10 - 128 KB, 20 - 1 MB, 40 - 64 MB, 80 - 256 MB, 100 - 1 GB. `1f` is up to
128 KB, `3f` up to 1 MB.

Environment of tune_pet:

- `PET_TUNE_PASSES=5` - passes over all sizes, so that a slow moment of the machine does not spoil a size
- `PET_TUNE_PAGES=small|huge|system` - pages of the buffers. Copies of large messages in memory are up to twice faster on huge pages: make a
  profile of each kind if the programs differ in it
- `PET_TUNE_SPREAD=<KB>` - other buffers every time, for programs with more data than their caches hold
- `PET_TUNE_TOUCH=0` - do not touch the buffers between the calls (a program does)
- `PET_SEND_DELAY=<us>` - busy wait before every send (then the buffer is written, then the message is sent), 0 by default; set it for
  a calibration, 5 on one node (on a laptop 2 was enough, 1 was not). Without it the sender of
  a stream overtakes the receiver, waits for a free cell of the shared memory and leaves the call through the progress engine: such an
  MPI_Send has an epilog of 660 ns instead of 30 (a laptop), which pet then takes for the work of every send
- `PET_RECV_DELAY=<us>`, `PET_WAIT_DELAY=<us>` - the same before the receives (before the received data is read) and before the waits

### 2. mat, then pet -g

```
mat -w <trace dir> -i tractor_t
pet -w <trace dir> -i tractor_t -g -p meat
```

Without mat pet stops with "No more events but they are...required". No profile is needed for the first one. `-p meat` is for the calls without
transport records: their whole time is the transfer. Without it such a profile is empty.

pet writes both files to the current directory. A profile has only the transports the trace used: for a machine with both take one trace on a
node and one between nodes, and put the lines 80 and 81 of both into one file.

### 3. Check it

- **Messages of pet -g**: "latency ... is a guess" - there was no ping-pong in the trace. "the eager threshold is unknown" - there is no jump
  in the time of MPI_Send over the measured sizes.
- **Bandwidth and latency** of line 80 against a plain benchmark of the same machines.
- **The estimate of the tuning trace itself**: pet with the new profile and `-p meat` should come close to the traced times.

### 4. Set by hand

`pet -g` writes defaults for what a trace does not tell. For a network look at these fields of line 80 (the numbers are in the table below):

- **whose CPU copies (26)**: 1 or 2 if the "network" is shared memory in fact, as libfabric shm.
- **data at once (27)**: 1 if a large MPI_Send ends without waiting for its receive, once the receiver is inside MPI. So does MPICH over
  libfabric tcp.
- **messages of a pair (28)**: 1 if the messages of one rank to another go one after another, as in a tcp connection. To find it out, measure
  round trips between two ranks while two others, on the same two nodes, keep 1, 2, 4 and 8 large messages in flight. The same time for any
  number means 1, a time that grows with it means 0. If a round trip of 64 bytes grows by as many milliseconds as one of 256 KB, that is a
  common queue in the network and not sharing: it is 1 then too.

## How to use them

```
pet -w <trace dir> -i tractor_t -t <dir>/machine.in -f <dir>/machine.split
```

- **Give a path**: a name without `/` is looked for in the trace directory. A profile that is not found does not stop pet and gives
  no message: look for the line "Eager Thresholds of the transport profile" in the output, it is there only if the profile was read.
- **Trace without transport records**: give `-f`, or `-p meat` if there is no split profile. Otherwise the time of the calls counts as CPU time.
- **`-s min|avg|median|max`** selects which of the measured CPU times to take.
- **Another CPU**: the CPU times are in clocks. `--target-cpu-freq` and `--CPI-scale` rescale them, the profile stays as it is.
- **The eager threshold** may be higher than in the traced run, but not lower: a send that did not wait there would wait for its receiver, and
  the ranks may come to wait for each other. The estimation then stops with a warning. `--eager-thresholds` overrides the profile.

pet writes `<name of the transport profile>.stat` to the trace directory, so that has to be writable.

## What is inside

Text lines of fields separated by `:`. The first field is the number of the record, 0 is a remark. In the files of `pet -g` the remarks are the
tables of all measured sizes, in ticks of the timer. pet does not read them.

### Transport profile

**Line 80**, one for each transport:

| Field | Meaning | Written by `pet -g` |
|---|---|---|
| 1 | 80 | |
| 2 | transport: 0 DDR, 1 HBM, 2 link between sockets, 3 network, 5 messages of a rank to itself (without this line: the memory, 0 or 1). 4 is not used here | |
| 3 | parallel: 1 - messages do not hinder each other, 0 - they share the channel, for a network that of the receiving node too | 1 for memory, 0 for others |
| 4 | packet, bytes: a message takes whole packets | default |
| 5 | unit, bytes: the messages in a shared channel take turns by units | default, 4096 for a network |
| 6 | chains: messages that share the channel at once, 0 - any number, 1 - one after another | 0 |
| 7 | frequency of the CPU times of this line, Hz | measured |
| 8 | frequency of the bandwidth and the latency, Hz: 1000000000 makes them bytes per ns and ns | 1000000000 |
| 9 | bandwidth | measured |
| 10 | latency | measured, needs the ping-pong; 1 for transport 5, a rank waits for nobody there |
| 11-14 | left number, left ratio, right number, right ratio: factor of the bandwidth by the ranks on a NUMA node, a line between the two | 0:1.00:1:1.00, no correction |
| 15 | delay added to every unit when several messages share the channel | 0.0 |
| 16-23 | CPU time before and after the transfer: min, avg, median, max, a pair each | measured |
| 24 | frequency of the CPU it was measured on, Hz, 0 - unknown | measured |
| 25 | eager threshold, bytes: messages of this size and longer go by rendezvous, 0 - unknown | measured |
| 26 | whose CPU copies the data of rendezvous messages: 0 - nobody's (an adapter), 1 - the receiver's, 2 - the sender's | 1 for memory, 0 for a network |
| 27 | network only, 1 - the data of messages from the threshold on goes at once, without RTS and CTS, and the send ends with the answer of the receiver | 0 |
| 28 | messages of one rank to another that share the channel at once, 0 - any number, 1 - one after another. For parallel 0 | 0 |

Fields 24-28 may be missing at the end of the line (older profiles) and count as 0 then. They must not be empty: to add field 28 to a line of 23
fields, fill 24-27 with zeros.

**Line 81**, one for each function of a transport:

```
81:transport:frequency:function:parent  then for each size  :size:bw ratio:latency ratio:<8 CPU times as in fields 16-23>
```

- `size` -1 is for the service messages (RTS, CTS, ACK).
- `bw ratio` and `latency ratio` are factors of the bandwidth and the latency of line 80.
- `parent` is the MPI call the function works for, the function itself if it is called by the program. `0:0` is for the functions without a line.

A line may be tens of KB long. Editors that wrap or cut lines spoil the file, change the fields with awk or sed:

```
awk -F: -v OFS=: '$1 == 80 && $2 == 3 { $27 = 1; $28 = 1 } { print }' measured.in > machine.in
```

### Function split profile

- **`84:key:value`**: where it was measured: cpu_freq, cpu, memory, nic, transport, mpi. Fill in what is `unknown`. cpu_freq is used in the
  estimation, keep it right.
- **`83:transport:frequency:function:parent:ranks`**, then for each size `:size:calls` and prolog and epilog of min, avg, median and max: the CPU
  clocks of the call before and after the transfer. The epilog of a receive has the copy of a short message out of the queue of shared memory in it, so it
  grows with the size up to the eager threshold. The latency of the `*.in` file does not have this copy: use the two files of one run together.
- **`85:cpu_freq:function:parent:inner:outer`**: the cost of a trace record that its own stamps miss, in clocks. It is measured apart, by comparing
  traced and untraced runs, and is not written by `pet -g` (with `-f` it copies the lines it was given). `*` is any function.

The options are described in [../README.md](../README.md).
