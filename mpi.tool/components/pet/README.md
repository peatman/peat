# PET - Performance Estimation Tool

Part of peat.

## What it does

Consumes `tractor` traces together with network/hardware profiles to model and estimate MPI application performance (per-rank/thread timelines, communicator, GPU, OpenMP and fabric events), 
helping estimate behaviour under different transport/network configurations.

Available on Linux (GNU Makefile) and Windows (MSVC solution) and CMake where applicable.
Used for estimation purposes. Usually you don't need this utility for performance analysis.

## Layout

- `pet_core.cpp`/`.h` - core estimation engine and orchestration.
- `pet_node.cpp`/`.h`, `pet_rank.cpp`/`.h`, `pet_thread.cpp`/`.h` - per-node/rank/thread modelling.
- `pet_event.h`, `pet_fabric_event.h`, `pet_defines.h` - event and fabric-related type definitions.
- `te_timeline.cpp`/`.h`, `timeline.cpp`/`.h`, `te_event.h` - timeline construction from trace events.
- `fabric.cpp`/`.h` - the switches and links between the target nodes (`--fabric-file`).
- `pet_events/` - per-event-kind estimation handlers: `collective.cpp`/`coll.cpp`, `comm.cpp`, `completion.cpp`, `gpu.cpp`, `local.cpp`/`localbuf.cpp`, `ompt.cpp` (OpenMP regions), `start.cpp`, `tar.cpp`/`tor.cpp`, `base.cpp`.
- `collstorage.cpp`/`.h`, `events.cpp`, `stat.cpp`/`.h`, `requests.cpp`/`.h` - collective/statistic/request bookkeeping.
- `main.cpp` - CLI entry point, argument parsing and driving the estimation run.
- `profiles/` - transport and function split profiles of machines; [profiles/README.md](profiles/README.md) tells how to make and use them and what is inside.
- `Build.sh`/`Makefile` - build scripts producing the `pet` binary.

Note:
It is being developed without access to a cluster. The estimates have been compared with measurements only in shared memory
and between two nodes over tcp (2.5 Gbit/s). The models of switches (--fabric-file), of many nodes sending to one and of RDMA networks
are theoretical and may differ from real hardware.


## Switches for one MPI

The model keeps to what holds for any MPI. What only one implementation does is under a define, off by default: uncomment it in
`src/Makefile` (or add it to `CONTROLS`), `make clean`, `make`. CMake has an option for each: `-DPET_MPICH_EXTRA_PASS=ON`. With MSVC add it to
the preprocessor definitions of the project `pet`.

| MPI of the trace | Recommended defines |
| --- | --- |
| MPICH 5.0, engineering build (the trace has `MPIC_Isend`, `MPIC_Irecv`, `MPID_Request_Release`) | `-D_PET_MPICH_EXTRA_PASS_` |
| MPICH without these records, MPICH before 5.0, Intel MPI, MVAPICH | none (not checked) |
| Open MPI | none (checked with 5.0.11: the define changes nothing) |

`_PET_MPICH_EXTRA_PASS_` - the pass of the MPICH progress engine that ends a nonblocking collective leaves without a look at the queue of
messages, so the next message is handled one pass later. Costs of a pass: an empty message of the function split file (`-f`).
- Needs the internal records named above and a function split file; without them it changes nothing. Works with `--progress-engine=0` only.
- Checked with MPICH 5.0.2 in shared memory, 4 ranks, nonblocking collectives in flight during other calls. With it the
  estimate of all MPI calls of that test is 1.5-2.2 % longer and closer to the trace; programs without nonblocking collectives do not notice it.
- Not checked over a network and with other versions of MPICH: compare `MPIDI_progress_test()` of the version first.

PET usage guideline:
usage: pet <options> 
Options:

Long format 
--options=value or (depending on format)
--options=comma_separated_values

short format 
-o value or 
-o comma_separated_values

Estimated trace:
tractor_t.mpi.<rank>.out.gz has a comment after ';' in every record, for the reader (times in ticks of the trace, traced>estimated):
  ef, of - meat estimated and traced, their ratio and the one of the whole calls; st - tool overhead taken out; se - time
  the estimation took off the call (and off everything before it); head, tail - shift of its begin and end against the trace;
  pr, ep - prolog and epilog; in - time of the records of other calls inside of them; wt - waiting for the transfer to begin;
  by - where the prolog and epilog come from: transport records, nested records, profile (--function-split-file) or
  option (--no-pe-split); then the function and its transport calls
In all files of a trace ';' ends the line for every tool, the rest of it is a comment.
The times of the estimated trace are absolute: begin and end of the MPI call, begin and end of its transfer part. Its trace.info
tells it by the line 87|1|<dir of the .mpi files> (87|0: the four relative times of tractor): qTV opens it by this trace.info, and pet takes it as an input.
mat -f writes such files too, mat, ctt and urpu do not read them.

Options list:
--verbose - produce debug output (a line on stderr for every event written and destroyed among it: large on big traces)
--func-id-print - print func ids at the begining
--progress-engine= [0,1,2] - when a rank handles its messages: 0 (default) in blocking calls, MPI_Test* and probes only, 1 in any MPI call, 2 all the time
  (a progress thread). Data moved by an adapter waits for no call of the receiver
--use-up - turns on unreliable protocol (usualy UD). In this case ack packets will be produced.
--input= (-i) - name of input file mask (tractor_t is the default)
--transport-file= (-t) - name of transport profile file (required)
--user-region-file= (-u) - name of user region file (optional)
--gather-transport-stat (-g) write a new transport profile, 0.transport_stat.trc.txt in the current directory, at the end;
  it can be given to --transport-file. The trace does not tell the parallelism, packet and unit sizes, chains,
  left/right ratios and cross-packet delay of a transport: its line 80 has default values for them, to be tuned by hand:
  messages do not hinder each other in memory (DDR, HBM: parallel 1) and share the channel elsewhere (parallel 0, units of 4096 bytes).
  The messages of several nodes to one share the network channel of the receiving node too.
  chains is the number of messages that share the channel at once, 0 - any number, 1 - one message after another.
  The latency is the time from the end of a short eager MPI_Send to the end of the MPI_Recv waiting for it, taken from
  round trips (the clocks of the ranks differ). With the transport records of shared memory the receive has its message when it finds the cell:
  the copy out of the cell is in the epilog of the receive, not in the latency. The trace needs a ping-pong, mask 20000 (hex) of Tune/tune_pet.c (it goes over the sizes
  PET_TUNE_PASSES times, default 5, so that a slow moment of the machine does not spoil a size). Without one it is 100 ns, with a warning.
  The messages of a rank to itself have a transport of their own, 5 (mask 40000 (hex) of Tune/tune_pet.c): its processor copies them into the
  queue and out of it, a message of another rank is copied once. A profile without its line 80 takes the memory of the node for them.
  PET_TUNE_SPREAD=<KB> makes Tune/tune_pet.c send from and receive into other places every time, going round regions of this size: for
  programs with more data than their caches hold, whose copies are slower (by default every message is in the same buffer).
  Tune/tune_pet.c touches its buffers between the calls as a program does (PET_TUNE_TOUCH=0 switches it off) and keeps its messages on 4 KB pages (PET_TUNE_PAGES=small, the default). Copies of large messages between processes are up to
  twice faster on huge pages: make a second profile with PET_TUNE_PAGES=huge for programs whose data are there (large malloc'ed arrays, as a rule).
  The bandwidth and the CPU time of a send come from a line through the shortest times of all its eager sizes (20 at least; with fewer
  the size with the best bandwidth stands for all, a rendezvous one less the two latencies its send waits). The CPU time of a rendezvous send is taken from that line too, the rest of its
  median time is the transfer, less the two latencies the model adds itself: the shortest one is that of data that happened to be in the cache.
  Delays are CPU work and are written in clocks of the CPU, with its frequency in the freq field of lines 80 and 81; the bandwidth is in
  bytes per ns and the latency in ns. The tables in the remarks are in ticks of the timer.
  The eager threshold is the size where the shortest time of MPI_Send jumps by more than the latency; --eager-thresholds overrides it.
  The field after the eager threshold in line 80 tells whose CPU copies the data of rendezvous messages, one message after another: 0 nobody's (the network
  adapter moves them), 1 the receiver's (it copies as soon as it knows of the message: one latency, not three), 2 the sender's. -g writes 1 for memory and 0 for a network. Set it by hand for a network that is
  shared memory in fact: with libfabric shm it is 1, also for MPIR_CVAR_CH4_OFI_RNDV_PROTOCOL=write and direct of MPICH, and 2 for
  read (the side fi_read addresses copies).
  These protocols work only from MPIR_CVAR_CH4_OFI_EAGER_THRESHOLD on, by default never.
  The next field of line 80 (line of the network only, set by hand, -g writes 0) is 1 for a network that sends the data of messages from the
  threshold on at once, without RTS and CTS: the message takes one latency, not three, and its send ends with the answer of the receiver.
  The progress engine answers: as soon as the data is there and the receiving rank is in a call that polls, its receive may begin later.
  So does MPICH over libfabric tcp from 129 bytes on.
  The last field of line 80 (set by hand, -g writes 0) is the number of messages of one rank to another that share the channel at once, the later
  ones wait for them: 0 - any number, 1 - one after another, as in the one connection tcp has for a pair of ranks. With 1 a rank that sends
  another one several large messages at a time takes one share of the channel with them, not one for each. For parallel 0 only.
  With 1 or 2 in the field before it the processor also handles the short messages one after another: each one takes the time of the epilog of MPI_Recv
  for its size in the function split file (-f), the copy is in it; without the file only a copy is counted, for those that have waited (the size by the bandwidth of the transport).
  Profiles written by an earlier pet -g do not have the copy in that epilog: make them again, both files from one run. The receiver spends that epilog on the RTS of a
  rendezvous message too when that finds it busy (an idle one does it within the latency), and the sender on the news that the
  copy is over. A copy of the receiver begins only when a call of its rank polls (MPI_Wait*, MPI_Test*, blocking calls), not in
  MPI_Start(all) or a nonblocking call; with --progress-engine 1 in any call, with 2 at once. The messages of nonblocking and persistent collectives follow the same rules, and so do
  those that a blocking collective sends and receives with nonblocking calls inside (MPIC_Isend, MPIC_Irecv, MPIC_Waitall); for its
  blocking calls the handling is in the trace already. When a message ends a nonblocking collective inside another call, the next one
  handled in that call, its own one included, costs this time once more: MPICH leaves such a pass of its progress engine early. A
  call that sends handles the messages of others after the post of its receive and its own send, the copy of a short message included.
  On a trace without transport-API records use it with --no-pe-split=meat, otherwise the profile is empty (pet tells it)
--no-pe-split= (-p) [prolog,meat,epilog] the part that gets the whole time of a call without transport-API records
  (default epilog: CPU time; meat: transfer time)
--transport-selection= (-s) [min,avg,max] select values from (transport) profile
--config-file (-c)  - specifies config file (where options may be specified instead of writing them into command line)
--function-split-file= (-f) - name of function split file: prolog and epilog of the MPI calls, for traces without
  transport records; a call measured in the trace itself keeps its own split. If the trace has the records of the transport the
  messages go through, a point-to-point call, a wait or a test without any has transferred nothing and is cpu time as a whole,
  neither the file nor --no-pe-split applies to it. A function the file does not have falls
  back to --no-pe-split. --transport-selection selects min, avg, median or max of it. -g writes it as 0.function_split_stat.trc.txt in the current
  directory, from a trace with transport records, in clocks of the CPU. The shm layer records only the cells found, so what a wait or
  test spends before its first cell beyond the shortest such time of the rank is waiting, not prolog. It is valid only for the CPU, memory, NIC, transport and MPI it was
  measured on: check the 84: lines at its beginning (tractor records the CPU, the MPI
  and InfiniBand adapters, fill the rest) and tell them in its name, e.g.
  8260-2993-ddr4_2933-ib_200-verbs-mpich_5.0.1.split. cpu_freq is used, so keep it right.
  Lines 85:cpu_freq:function:parent:inner:outer (clocks of the CPU it was measured on) are the tracer's cost of a record that
  its stamps miss; * is any function, the most exact line applies, the parent of a call of the application is the call itself.
  inner is taken out of the window of every call, a half at each end; outer out of the enclosing call after each nested
  record. The functions of the transport layer (mpi_internal_shm_send_cell, process_vm_readv, ...) have to be named, * does not mean
  them: the time of the tracer on their records, stamps and the sum of inner and outer, is taken out of the trace when it is read.
  They are measured apart, by comparing traced and untraced runs; a file may have nothing else (with 84:cpu_freq). For the transport
  records compare a run with them and one without: without these lines their cost stays in the profile.
  The lines 83 of MPID_Request_Release are the work of the progress engine on a short message that is there already, by the number of
  ranks of its collective (epilog; the prolog is 0). -g takes them from calls that wait for nonblocking collectives only:
  MPI_Ineighbor_alltoall of tune_pet (mask 80000). Trace it apart, without transport records, on 2 and on more ranks, and put these lines
  in place of those of the main calibration. A file without them: the epilog of a receive is taken
  -g together with -f copies them to the new file
--CPI-scale= (-a) user_scale[,mpi_scale] - speedup of the user code and of the CPU code of the MPI functions against the
  traced CPU at the same frequency (a single value: the user code only): the time is divided by it, so a value > 1 makes the code FASTER, < 1 slower (it is
  CPI of the traced CPU / CPI of the target one, not the reverse). Default 1,1. It multiplies with --target-cpu-freq
--working-dir= (-w) specifies working directory if omitted current directory will be used
--eager-thresholds=(-e) <smp_eager_threshold,netmod_eager_threshold> messages of this size and longer go by rendezvous: their send
  waits for the receiver. Default: the one of the transport profile (field 25 of its lines 80), 16000,64000 if it does not tell.
  A threshold above that of the traced run is safe. Below it a send that was eager in the trace waits for its receiver: the ranks may come to
  wait for each other, as the program itself would, and the estimation stops there (with a warning)
--target-cpu-freq=freq specifies target CPU frequency in Hz (default: the CPU of the trace). The CPU parts of the calls, the
  pre/post delays of the transport profile and the user code keep their number of CPU clocks; transfer times do not change
--target-ppn=<ppn,numa_pp> specifies target Processes Per Node and Processes Per NUMA Node
--target-map=<file> places the ranks on the target nodes one by one, for what --target-ppn can not tell (round robin, unequal
  nodes); the two exclude each other. A line per rank: rank:node[:numa_node], e.g. 5:n1:0. The node is any name, the NUMA node a
  number (0 if omitted), # starts a comment. Every rank of the trace has to be there once. A name without / is looked for in
  the trace directory, as the one of the transport profile
--fabric-file=<file> the switches and links between the target nodes. The messages between nodes share every link and switch on their
  way evenly, and the latencies of those are added. Without it a message only shares the adapters of its two nodes. A line per
  statement, # starts a comment:
    switch <names> [latency=ns] [capacity=bytes/ns] [buffer=bytes]
                                                            capacity: of all messages in the switch together (default: no limit)
    link <names> <names> [bw=bytes/ns] [count=N] [latency=ns] [buffer=bytes]
                                                            every left name with every right one, count links each; bw is that
                                                            of a link in each direction (default: the one of the transport profile)
    route static|spread                                     static (default): a pair of nodes has one of the shortest paths, chosen
                                                            by the receiver; spread: its messages use all of them evenly
    profile latency=ns                                      what the transport profile has of the switches already: it is taken out
  Names may have ranges: leaf[1-4,7]. A name that is no switch is a node. The target nodes are called as in --target-map; n0, n1, ...
  with --target-ppn; by their hosts as traced. All of them have to be linked. A full path of the file or one from the current directory. E.g.
  two leaves with 4 nodes each and two spines, half the bandwidth between the leaves:
    switch leaf[1-2] latency=100
    switch spine[1-2] latency=100
    link n[0-3] leaf1
    link n[4-7] leaf2
    link leaf[1-2] spine[1-2] bw=12.5
  A message longer than a unit (field 5 of the lines 80 of the transport profile) goes through all links of its way at once, as fast as
  the busiest of them lets it. A shorter one, RTS, CTS and ACK too, goes from link to link and waits before each for the short ones that
  came there earlier. buffer is the number of bytes that stand before a full link (of the link, at both ends; else of the switch, before each of
  its links): a message that comes there, long or short, waits for them. A unit of every long message that stands there is the least,
  without buffer or with a smaller one it is all: a short message waits for these units, a long one does not, they are in its share of the link.
  A buffer is taken as full as soon as the link is;
  that a jam holds up messages of other links is not estimated.
  The queue may be in the adapter or its driver as well, it is the buffer of the link of the node then: link node1 node2 buffer=360000 for two
  nodes without a switch. Its size is the growth of the time of ping beside a stream, times the bandwidth. So measured, over tcp
  (2.5 Gbit/s), the round trips of MPI messages (64 bytes, 32 KB, 256 KB) beside a stream of two or more messages in flight are within 8 %;
  without buffer those of 64 bytes were 9 times too short. Beside one message at a time they are up to 15 % too long. Networks with switches have not been compared with real ones yet
--garbage-limit=<N> destroy the written events once N per rank have been written since the last time (default 1000): a
  pass of the estimation walks the written events still kept, so on large traces a high limit slows it down, a low one
  makes it destroy them more often
--mat-ranks=<ranks>:<0|1> how mat has been run on the trace: the number of its MPI ranks and 1 if with --print_on_send. It tells in
  whose bind file a line is: mat writes the line of a message into the file of the receiver by default (0), with --print_on_send
  into the one of the sender (1); pet itself writes its bind files the second way (1:1). Needed only if
  trace.info does not have it (pet warns then and assumes 1:0); given, it is used instead of trace.info

After the report of the estimated run pet prints how the transfers of every node used its serial transports (parallel 0), the sending side
and, of the network, the receiving one (Side): Busy is the time (s) with at least one transfer, >1 the one with more than one there or waiting for its turn,
Max the most at once; the percents are of the estimated run time. RTS, CTS and ACK are transfers too, Messages and Bytes have only the data
(a part of a partitioned message is a message). A receiving side with a high >1 has many senders at once.
With --fabric-file a table of the links and switches follows: Busy is the time with a transfer, Full the one with no speed left for one more.

Then come the waits for late partners in the original run and in the estimated one, in clocks: the time from the entry of a call to the entry
of the latest partner it could not be over without, by the rules of mat --full (see its README). The first table tells which rank was waited
for and by whom, the second one in which functions; % is of the time of the calls that could wait, `-` means it is not known. Of the sends only
the synchronous ones are counted in the original run, in the estimated one the rendezvous sends too: do not compare the two there. A loop of
MPI_Test merged into an MPI_Wait is one wait, without the work between the polls. With --no-estimation the loops are not merged and only the
last poll is counted, as mat does.
