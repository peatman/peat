/*
 * This file is part of PEAT (Performance Estimation & Analysing Toolkit).
 * Copyright (C) 2026 by Alex Knyazev
 *
 * PEAT is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * PEAT is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with PEAT.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef __PET_DEFINES_H__
#define __PET_DEFINES_H__
/* Records the MPI progress engine runs inside a call on behalf of another, still outstanding nonblocking collective (the
   steps of its schedule) belong to that call: it estimates them as its nested records and its statistics include their
   time. The collective ends with its own records; its completion comes later in its thread anyway.
   Off: such records are matched by communicator and tag to the collective they progress (PET_Core::
   attribute_progress_records), the collective ends no earlier than the last of them and gets their time in statistics. */
#define PET_HOST_OWNS_PROGRESS
/* A call is split into prolog, meat and epilog by its own work: transport calls made inside a nested record are that
   record's, not the call's. Nested records of a point-to-point call are progress of somebody else: the prolog ends with the
   first transport call of its own, and the time of the records before it is not its cpu time (nested_in_prolog). For the
   other calls their records are their own work. A completion begins to wait with its first poll, not with its first record.
   Off: a transport call belongs to every record around it, a completion is split by its nested records only. */
#define PET_SPLIT_OWN_PARTS
/* The tracer's cost of a record that its stamps miss (PEAT_RT_Record_Cost of the function split profile) is taken out by remove_tractor_overhead():
   the inner one from both ends of the window of every call, the outer one from the code after a nested record; at most what
   is there. Off: only the stamps are removed. */
#define PET_RECORD_COST
/* The time the tracer spends on the transport records is taken out of the trace: the clock of a thread runs without it, for its calls and
   for the transport records alike, so prologs, epilogs, the latency and the bandwidth of pet -g have none of it. Besides the stamps it is
   the PEAT_RT_Record_Cost of the transport function, both parts of it. Off: it counts as work of the MPI call. */
#define PET_TRANSPORT_RECORD_COST
/* pet -g, transfer and CPU time of the blocking sends: the bandwidth and the CPU time come from a line through the shortest times
   of all eager sizes, and the CPU time stays the same for the larger ones. The two latencies the model itself adds to a rendezvous
   (RTS, then CTS or the news that the receiver has copied) are taken out of its time. Off: both come from the one size with the
   best bandwidth, the CPU time of the larger ones is a constant share of their time, the latencies stay in it. */
#define PET_FIT_EAGER_SENDS
/* A processor that copies the data of rendezvous messages (PET_Copied_By) handles the short ones too, everything one after another: an
   arrived short message takes the time of the epilog of MPI_Recv (function split profile; none: no time) before the next message or
   copy gets its turn. So does the RTS of a rendezvous message that finds the processor busy, before its copy: an idle one handles it
   within the latency. The news that a copy is over takes the time of a short send from the receiver and, if the sender is busy, of the
   same epilog from the sender. For the blocking calls inside a blocking collective all this is in the trace already, between the nested
   records; for MPIC_Isend and MPIC_Irecv, which MPIC_Waitall waits for, it is not. A message handled after one that has ended a
   nonblocking collective (its last receive or rendezvous send) in the same call costs one more epilog: MPICH leaves such a pass of its
   progress engine without a look at the queue of messages (PET_Completion_Event::get_pass_before_message(), for the message of the call
   itself PET_ToR_Event::get_pass_before_end()). A call that sends handles the messages of others after its own send
   (PET_ToR_Event::send_cost()). And a message is copied or handled only when a call of the rank polls: MPI_Wait*, MPI_Test* and the
   blocking calls do, MPI_Start(all) and the nonblocking calls do not (--progress-engine 0); with 1 every call does, with 2 nothing waits for a call. Off: nothing of it takes time, a copy may
   start in any call. */
#define PET_QUEUE_HANDLING
/* Sanity check, off by default (-DPET_CHECK_REFS): a transfer in a TE timeline is counted in the events it names
   as an estimation event is, and pet aborts where an event is destroyed that a transfer or an estimation event still
   names or whose transfer is not over. Without it nothing is counted for the transfers: check_completion() (a transfer
   not over has no finish in its event) and remaining_ee_events keep such events, if they are asked. */
// #define PET_CHECK_REFS
void pet_throw_error(const void *pet_core_ptr, const void *event_ptr, const void *aux_event_ptr, const char *str);
void pet_warning(const void *pet_core_ptr, const void *event_ptr, const char *str); // prints a text once (every time with --verbose)
void pet_print_repeated_warnings();                                              // how often those given more than once came
#endif
