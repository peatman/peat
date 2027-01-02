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

#include <algorithm>
#include <assert.h>
#include <errno.h>
#include <fstream>
#include <limits.h>
#include <numeric> //std::accumulate
#include <set>
#include <stdexcept>
#include <stdlib.h>

#include "pet_core.h"
#include "stat.h"
#include "utils.h"

#ifdef PEAT_MPI
#include <mpi.h>
#endif

PEAT_Num PET_ToR_Event::check_for_outstanding_progress_messages(PEAT_Clock clk)
{
    PEAT_Signed_Num pe_type = get_core()->get_pe_type();
    if (!is_non_block() || pe_type > 0)
        return handle_progress_messages(clk, true);
    return 0;
}

PEAT_Bool PET_ToR_Event::waits_for_receiver(PET_DIRECTION direction) const
{
    // assert( !(check_rx() && !check_tx()) ); //mpi_recv must not call this
    PEAT_Bool r;
    if (direction == PET_DIRECTION_TX && check_tx()) {
        r = (t_bytes >= get_core()->get_eager_threshold(is_smp(direction), global_func_id.check_property(func_id, PEAT_PROP_NON_BLOCK))) || global_func_id.check_property(func_id, PEAT_PROP_DATA_SYNC);
        return r;
    }
    if (direction == PET_DIRECTION_RX && check_rx()) {
        r = (t_bytes >= get_core()->get_eager_threshold(is_smp(direction), global_func_id.check_property(peer_func_id, PEAT_PROP_NON_BLOCK))) || global_func_id.check_property(peer_func_id, PEAT_PROP_DATA_SYNC);
        return r;
    }
    // warning(pet_core, this, NULL, "Wrong rdv direction selector.\n");
    return false;
}
PEAT_Bool PET_ToR_Event::is_rdv(PET_DIRECTION direction) const
{
    return waits_for_receiver(direction) && !is_answered(direction);
}
PEAT_Bool PET_ToR_Event::is_answered(PET_DIRECTION direction) const
{
    return get_core()->network_data_at_once() && !is_smp(direction) && waits_for_receiver(direction);
}
/* A message sent at once has come: the progress engine of this rank answers it, the receive may begin later. A rank outside of MPI
   answers with its next call that polls */
void PET_ToR_Event::answer_arrived(PEAT_Clock clk)
{
    if (!rank_in_call()) {
        get_rank()->held_arrivals.push_back(this);
        return;
    }
    submit(clk, EET_ACK, this, this, NULL);
}
PEAT_Bool PET_ToR_Event::is_smp(PET_DIRECTION direction) const
{
    return get_core()->get_ptp()->is_SMP_tgt(rank, peer_rank);
};

PEAT_Bool PET_ToR_Event::get_up_status(PET_DIRECTION direction) const
{
    if (is_smp(direction))
        return is_rdv(direction); // smp transfers are acked
    return get_core()->get_up_status() || is_answered(direction);
}
PEAT_Bool PET_ToR_Event::check_up_status() const
{
    if (check_tx()) {
        if (is_smp(PET_DIRECTION_TX))
            return is_rdv(PET_DIRECTION_TX); // smp transfers are acked
        for (std::list<PET_Transport_Event>::const_iterator transport_event_it = transport_events.cbegin(); transport_event_it != transport_events.cend(); ++transport_event_it) {
            if (transport_event_it->is_any_rx() && !transport_event_it->is_peek() && !transport_event_it->is_poll())
                return true;
        }
    }
    if (check_rx()) {
        if (is_smp(PET_DIRECTION_RX))
            return is_rdv(PET_DIRECTION_RX); // smp transfers are acked
        for (std::list<PET_Transport_Event>::const_iterator transport_event_it = transport_events.cbegin(); transport_event_it != transport_events.cend(); ++transport_event_it) {
            if (transport_event_it->is_any_tx() && !transport_event_it->is_peek() && !transport_event_it->is_poll())
                return true;
        }
    }
    return false;
}

PEAT_Bool PET_ToR_Event::is_short(PET_Transports t) const
{
    PEAT_Bool r = t_bytes < get_core()->get_short_threshold(t);
    return r;
}

PEAT_Bool PET_ToR_Event::is_null_peer(const PEAT_Rank &r) const
{
    PEAT_Rank peer;
#pragma omp atomic read
    peer = r; // the completion of a MPI_ANY_SOURCE receive sets it
    return peer == static_cast<PEAT_Rank>(get_core()->get_comm()->get_MPI_PROC_NULL());
}

PEAT_Bool PET_ToR_Event::read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr)
{
    PET_Local_Event::read_event(r_rank, mpi_string, trace_string, host, hdr);
    extract(comm, mpi_string.at(hdr.payload + 1), 16);
    extract(peer_rank, mpi_string.at(hdr.payload + 2));
    extract(request, mpi_string.at(hdr.payload + 3), 16);
    extract(message, mpi_string.at(hdr.payload + 4), 16);
    extract(tag, mpi_string.at(hdr.payload + 5));
    extract(t_bytes, mpi_string.at(hdr.payload + 6));
    if ((func_id == MPI_PSEND_INIT_ID || func_id == MPI_PRECV_INIT_ID) && mpi_string.size() > static_cast<size_t>(hdr.payload + 7))
        extract(partitions, mpi_string.at(hdr.payload + 7));
    if (global_func_id.check_property(func_id, PEAT_PROP_MESSAGE) && PET_Local_Event::check_rx()) {
        // MPI_(I)mrecv names a message only, its record has 0 for the source and the tag: the sender is known from mat
        const PET_Bind_Key *send_key = get_core()->get_bind_store().find_recv_peer(bind_key());
        if (send_key)
            peer_rank = send_key->rank;
        if (is_non_block())
            tag = PEAT_ERROR_INVALID_PARAM; // its completion tells
    }
    adjust_message_size();
    if (moves_nothing())
        set_treat_as_local(); // before the copy: what the persistent request starts is local too
    if (global_func_id.check_property(func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT)) {
        get_core()->add_persistent_request(rank, request, new PET_ToR_Event(*this));
    }
    return true;
}
/* A nonblocking receive is traced with the size of its buffer, the real one is known when its wait or test is read. The protocol, the copy
   and the handling of the message go by the size sent. It comes from mat's bind files (the one of
   this rank is read up to the line of the receive), so neither the record of the sender nor bind() is needed for it. mat names the
   started operation, a line of a persistent init does not exist */
void PET_ToR_Event::adjust_message_size()
{
    PEAT_MPI_Func_ID send_func_id = TMPI_FUNC_ID_NONE;
    PEAT_LNum size = PEAT_INVALID_SIZE;
    if (check_rx() && partitions <= 0 && !is_persistent_init() && get_core()->get_bind_store().find_send_info(bind_key(), send_func_id, size))
        set_t_bytes(size);
}
PEAT_Bool PET_ToR_Event::write_bind(File_Storage_GZ *gz_bind)
{
    if (check_tx()) {
        gz_bind->printf(rank, "%d:%s:%d:%s:%s:%d:%s:%lld\n", PEAT_RT_Bind_Peer,
                        global_func_id.name_by_idx(bind_func_id()),
                        rank, bind_ids_str().c_str(),
                        global_func_id.name_by_idx(peer_bind_func_id),
                        peer_rank, peat_bind_ids_string(peer_ids, peer_init_ids).c_str(), t_bytes);
        get_core()->messages_bound[rank]++;

    } /*else {
        gz_bind->printf(rank, "%d:%s:%s:%d:%lld:%lld:%s:%s:%d:%lld:%lld\n", PEAT_RT_Bind_Peer,
            global_func_id.name_by_idx(peer_completion_func_id),
            global_func_id.name_by_idx(peer_func_id),
            peer_rank, peat_ids_string(peer_ids).c_str(),
            global_func_id.name_by_idx(request > 0 ? get_completion()->func_id : func_id),
            global_func_id.name_by_idx(func_id),
            rank, ids_str().c_str());
    }*/
    // if (global_func_id.check_property(func_id, PEAT_PROP_DATA_TX)) get_peer()->src_written();
    // if (global_func_id.check_property(func_id, PEAT_PROP_DATA_RX)) get_peer()->dst_written();
    get_core()->get_imbalance().enter_pair(*this);
    if (request > 0 && is_ended_by_local_call())
        write_completion_bind(gz_bind);
    return true;
}
PET_Event *PET_ToR_Event::write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind)
{
    is_written = true;
    if (host_event && !host_event->force_write)
        return this;
    write_function_head(gz_MPI);
    gz_MPI->printf(rank, ":%llx:%d:%llx:%llx:%d:%lld",
                   comm, peer_rank, request, message, tag, t_bytes);
    if (partitions > 0)
        gz_MPI->printf(rank, ":%lld", (long long)partitions);
    gz_MPI->printf(rank, "\n");
    write_trace_line(gz_MPI, peat_format("({})", t_bytes).c_str());
    if (!second_function_line.empty()) {
        gz_MPI->printf(rank, "%s\n", second_function_line.c_str());
    }
    if (!is_persistent_init()) {
        write_bind(gz_bind);
        //		get_peer()->remote_written(check_tx());
    }
    write_nested_records(gz_MPI, gz_bind); // progress engine records issued inside this call
    return this;
}

PEAT_Bool PET_ToR_Event::place_rts(PEAT_Clock clk_start)
{
    if (rts.start < 0) {
        TE_Event rts_evt;
        rts_evt.dst = peer_rank;
        rts_evt.src = rank;
        rts_evt.type = TE_Event_RTS;
        rts_evt.owner = this;
        rts_evt.size = PET_CONTROL_SIZE; // special transport for rts
        get_core()->assign_transport(rts_evt, func_id, parent_func_id);
        rts_evt.size = 0;
        rts_evt.start = clk_start + rts_evt.tr_env.pre_delay;
        rts_evt.is_blocking = guess_blocking();
        rts = *(get_core()->insert_te_event(&rts_evt));
    }
    return false;
}
/* Does the handling of this message take time of its own: that of the blocking calls inside a blocking collective is in the trace already,
   between the nested records. MPIC_Isend and MPIC_Irecv are waited for by MPIC_Waitall, and the profile of a wait has no message in it */
PEAT_Bool PET_ToR_Event::costs_handling() const
{
    if (!global_func_id.check_property(func_id, PEAT_PROP_MPI_INTERNAL) || global_func_id.check_property(func_id, PEAT_PROP_NON_BLOCK))
        return true;
    for (const PET_Event *c = container_event; c != NULL; c = c->get_container_event())
        if (c->get_event_type() == PET_EVENT_TYPE_COLLECTIVE && !global_func_id.check_property(c->func_id, PEAT_PROP_NON_BLOCK) && c->init_ids.empty())
            return false;
    return true;
}
/* What the processor of this rank spends on an arrived message besides its copy (copy_time()): the epilog of MPI_Recv
   in the function split profile, nothing without it */
PEAT_Clock PET_ToR_Event::handling_cost(PET_Transports t, PEAT_Message_Size bytes) const
{
    PET_Time_Parts parts;
    if (t == PET_TRANSPORT_SELF) // both copies are in its transfer
        bytes = 0;
    if (get_core()->get_func_split()->get_func_split(t, PET_Func_ID_Pair(MPI_RECV_ID, MPI_RECV_ID), 2, bytes, parts))
        return (PEAT_Clock)(parts.epilog * get_core()->get_mpi_cpu_ratio(rank));
    return 0;
}
/* What the processor of this rank spends in this blocking call before it polls: the post of its receive and the send, a short message is
   copied there */
PEAT_Clock PET_ToR_Event::send_cost()
{
    if (is_non_block() || !check_real_tx())
        return 0;
    const PET_Function_Splitter *profile = get_core()->get_func_split();
    TE_Event copy; // of the send alone: the transfer of a MPI_Sendrecv has a wait for the partner in it
    copy.src = rank;
    copy.dst = peer_rank;
    copy.type = TE_Event_None;
    copy.size = get_tx_bytes();
    copy.owner = this;
    for (PEAT_MPI_Func_ID func : {MPIC_SEND_ID, MPI_SEND_ID}) {
        PET_Time_Parts parts;
        get_core()->assign_transport(copy, func, func);
        if (!profile->get_func_split(copy.tr_env.t_id, PET_Func_ID_Pair(func, func), 2, copy.size, parts))
            continue;
        PEAT_Clock cost = parts.cpu_duration();
        const PEAT_MPI_Func_ID post = func == MPIC_SEND_ID ? MPIC_IRECV_ID : MPI_IRECV_ID;
        if (check_real_rx() && profile->get_func_split(copy.tr_env.t_id, PET_Func_ID_Pair(post, post), 2, get_rx_bytes(), parts))
            cost += parts.cpu_duration(); // the receive is posted first
        cost = (PEAT_Clock)(cost * get_core()->get_mpi_cpu_ratio(rank));
        return is_rdv(PET_DIRECTION_TX) ? cost : cost + copy.tr_env.get_cpu_times(); // the processor puts a short message into the queue
    }
    return 0;
}
#ifdef _PET_MPICH_EXTRA_PASS_
/* The last nested record of a blocking receive has ended a nonblocking collective: one more pass before the message of the call itself is
   handled (see PET_Completion_Event::get_pass_before_message()), no more than the trace has there */
PEAT_Clock PET_ToR_Event::get_pass_before_end() const
{
    if (nested_events.empty() || is_non_block() || !check_real_rx() || get_rank()->schedule_over_in != ids[0] || get_core()->get_pe_type() != 0)
        return 0;
    const PEAT_Clock gap = t_time.func.out - nested_events.back()->t_time.func.out - event_parts.epilog;
    return __max__(__min__(handling_cost(rx_message.tr_env.t_id, 0), gap), (PEAT_Clock)0);
}
#endif
/* The turn of an arrived short message on the processor of this rank (PET_Rank::copy_free), clk: not before. One that has waited for its
   turn is copied only then; the transfer of one that is waited for has the copy in it. The message counts as received when it is copied:
   the time to handle the last one is in the epilog of the waiting call */
void PET_ToR_Event::handle_arrived(PEAT_Clock clk)
{
    const PET_Transports t = rx_message.tr_env.t_id;
    if (is_handled || rx_message.finish <= 0 || !check_real_rx() || is_rdv(PET_DIRECTION_RX) || get_core()->copied_by(t) == PET_COPIED_BY_ADAPTER ||
        !costs_handling())
        return;
    is_handled = true;
    PEAT_Clock &copy_free = get_rank()->copy_free;
    const PEAT_Clock handling = handling_cost(t, get_rx_bytes());
    if (handling <= 0) { // no profile: the copy takes as long as the one of the sender
        rx_message.finish = __max__(__max__(copy_free, clk) + copy_time(rx_message), rx_message.finish);
        copy_free = rx_message.finish;
        return;
    }
    rx_message.finish = __max__(__max__(copy_free, clk), rx_message.finish);
    copy_free = rx_message.finish + handling;
    // the epilog of a blocking receive has the copy in it, so has the work before a release; the epilog of a wait does not
    if (driver_event && driver_event->get_event_type() == PET_EVENT_TYPE_COMPLETION && !static_cast<PET_Completion_Event *>(driver_event)->is_request_release())
        rx_message.finish += __max__(handling - handling_cost(t, 0), (PEAT_Clock)0);
}
PEAT_Clock PET_ToR_Event::copy_time(const TE_Event &message)
{
    return (PEAT_Clock)(message.size / message.tr_env.general_bw);
}
/* The processor of this rank copies the data of rendezvous messages (PET_Copied_By), one message after another: the next one waits
   until the copy before it is over. The delays of a rendezvous send (pre_delay, post_delay) are a part of the time its call waits: they
   do not keep the processor of the receiver busy. Returns when the turn of this message comes */
PEAT_Clock PET_ToR_Event::queue_copy(PEAT_Clock clk_start, const TE_Event &message)
{
    PEAT_Clock &copy_free = get_rank()->copy_free;
    clk_start = __max__(clk_start, copy_free);
    copy_free = clk_start + copy_time(message);
    if (message.src == rank) // the sender copies, its delays are in its queue
        copy_free += message.tr_env.get_cpu_times();
    return clk_start;
}
PEAT_Bool PET_ToR_Event::place_cts(PEAT_Clock clk_start)
{
    if (cts.start < 0) {
        TE_Event cts_evt;
        cts_evt.dst = get_rx_peer_rank();
        cts_evt.src = rank;
        cts_evt.owner = this;
        cts_evt.size = PET_CONTROL_SIZE; // special transport for cts
        cts_evt.type = TE_Event_CTS;
        get_core()->assign_transport(cts_evt, func_id, parent_func_id);
        cts_evt.size = 0;
        if (get_core()->copied_by(cts_evt.tr_env.t_id) == PET_COPIED_BY_RECEIVER && partitions <= 0) { // the parts of a partitioned one come when they are ready
            TE_Event message; // the one this CTS asks for, with the transport of its send
            message.src = get_rx_peer_rank();
            message.dst = rank;
            message.size = get_rx_bytes();
            message.owner = this;
            const PEAT_MPI_Func_ID send_func_id = translate_func_id(p_rts.tr_env.func_id);
            get_core()->assign_transport(message, send_func_id, send_func_id);
            // the latency of the RTS has its handling by an idle processor in it, a busy one gets to it only now
            if (costs_handling())
                clk_start = __max__(clk_start, get_rank()->copy_free + handling_cost(cts_evt.tr_env.t_id, PET_CONTROL_SIZE));
            clk_start = queue_copy(clk_start, message);
            if (costs_handling())
                get_rank()->copy_free += cts_evt.tr_env.get_cpu_times(); // the sender is told that the copy is over
            cts_evt.tr_env.general_lat = 1; // nothing is asked for: the receiver copies as soon as it knows of the message (a tick: an event can't be due at once on another node)
        }
        cts_evt.start = clk_start + cts_evt.tr_env.pre_delay;
        cts_evt.is_blocking = guess_blocking();
        cts = *(get_core()->insert_te_event(&cts_evt));
    }
    return true;
}
PEAT_Bool PET_ToR_Event::place_message(PEAT_Clock clk_start)
{
    if (tx_message.start < 0) {
        TE_Event send_evt;
        send_evt.dst = peer_rank;
        send_evt.src = rank;
        send_evt.size = t_bytes;
        send_evt.owner = this;
        send_evt.type = TE_Event_Message_TX;
        get_core()->assign_transport(send_evt, translate_func_id(), translate_parent_func_id());
        if (is_rdv(PET_DIRECTION_TX) && get_core()->copied_by(send_evt.tr_env.t_id) == PET_COPIED_BY_SENDER)
            clk_start = queue_copy(clk_start, send_evt);
        if (is_rdv(PET_DIRECTION_TX) && get_core()->copied_by(send_evt.tr_env.t_id) == PET_COPIED_BY_RECEIVER)
            send_evt.tr_env.general_lat = 1; // the receiver has the data when its copy is over
        send_evt.start = clk_start + send_evt.tr_env.pre_delay;
        send_evt.is_blocking = guess_blocking();
        if (get_core()->gathers_transport_stat() && get_event_type() == PET_EVENT_TYPE_TOR && !is_non_block() && !waits_for_receiver(PET_DIRECTION_TX) && init_ids.empty())
            send_evt.o_sent = o_time.pe.out;
        tx_message = *(get_core()->insert_te_event(&send_evt));
    }
    return false;
}
PEAT_Bool PET_ToR_Event::is_partitioned_send() const
{
    return partitions > 0 && !is_persistent_init() && check_tx() && get_core()->get_partitioned_mode() != PET_PARTITIONED_START;
}
void PET_ToR_Event::partitions_ready(PEAT_Num count, PEAT_Clock clk)
{
    part_ready = __min__(partitions, part_ready + count);
    if (estimation_started)
        submit(clk, EET_MSG_TX, this, this, NULL);
}
void PET_ToR_Event::place_partitions(PEAT_Clock clk_start)
{
    if (is_rdv(PET_DIRECTION_TX) && !part_cts)
        return; // the receiver is not there yet: its CTS sends what is ready by then
    const PEAT_Num parts = part_ready - part_sent;
    if (parts <= 0)
        return;
    if (get_core()->get_partitioned_mode() == PET_PARTITIONED_LAST && part_ready < partitions)
        return;
    const PEAT_Bool last = part_sent + parts >= partitions;
    TE_Event send_evt;
    send_evt.dst = peer_rank;
    send_evt.src = rank;
    send_evt.size = last ? t_bytes - part_sent_bytes : t_bytes * parts / partitions;
    send_evt.owner = this;
    send_evt.type = TE_Event_Message_TX;
    send_evt.last_part = last;
    get_core()->assign_transport(send_evt, translate_func_id(), translate_parent_func_id());
    if (is_rdv(PET_DIRECTION_TX) && get_core()->copied_by(send_evt.tr_env.t_id) == PET_COPIED_BY_SENDER)
        clk_start = queue_copy(clk_start, send_evt);
    send_evt.start = clk_start + send_evt.tr_env.pre_delay;
    send_evt.is_blocking = guess_blocking();
    const TE_Event placed = *(get_core()->insert_te_event(&send_evt));
    if (last)
        tx_message = placed; // the transfer is the last part's (get_message_start/finish); before it nothing is sent
    part_sent += parts;
    part_sent_bytes += send_evt.size;
}
PEAT_Bool PET_ToR_Event::place_ack(PEAT_Clock clk_start)
{
    if (ack.start < 0) {
        TE_Event ack_evt;
        ack_evt.dst = get_rx_peer_rank();
        ack_evt.src = rank;
        ack_evt.size = PET_CONTROL_SIZE;
        ack_evt.owner = this;
        ack_evt.type = TE_Event_ACK;
        get_core()->assign_transport(ack_evt, func_id, parent_func_id);
        ack_evt.start = clk_start + ack_evt.tr_env.pre_delay;
        ack_evt.is_blocking = guess_blocking();
        ack = *(get_core()->insert_te_event(&ack_evt));
    }
    return false;
}

PEAT_Bool PET_ToR_Event::bind_own()
{
    if (is_bound())
        return true;
    // mat matched this record against the whole trace already (any nesting depth, any collective): its peer comes
    // from the bind files; none there means mat itself could not resolve it
    if (!ready_to_bind())
        return false;
    PET_Bind_Store &bind_store = get_core()->get_bind_store();
    const PET_Bind_Key *peer_key = check_tx() ? bind_store.find_send_peer(bind_key(), peer_rank) : bind_store.find_recv_peer(bind_key());
    if (!peer_key)
        return false;
    PET_Event *peer_event = get_core()->find_bound_event(*peer_key);
    if (!peer_event)
        return false; // the peer record hasn't been read yet; bind() is retried later as estimation progresses
    PET_ToR_Event *event = static_cast<PET_ToR_Event *>(peer_event);
    PET_Core::Bind_Guard guard(get_core()); // the peer may belong to another node's thread, which may be binding it now
    if (is_bound())
        return true; // the peer bound this one meanwhile
    if (check_tx()) {
        set_peer_for_send(event);
        if (event->get_peer_for_recv() == NULL)
            event->set_peer_for_recv(this);
    }
    if (check_rx()) {
        set_peer_for_recv(event);
        if (event->get_peer_for_send() == NULL)
            event->set_peer_for_send(this);
    }
    return true;
}

PEAT_Bool PET_ToR_Event::safe_to_delete()
{
    PEAT_Bool is_safe = is_written;
    is_safe = is_safe || global_func_id.check_property(func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT); // init functions are like locals
    return is_safe && PET_Local_Event::safe_to_delete();
}

PEAT_Bool PET_ToR_Event::can_be_destroyed()
{
    // if (host_event) return false; // sub event... cannot be destroyed
    PET_Event *completion = get_completion();
    if (!get_core()->no_estimation()) {
        if (!check_completion()) {
            return false;
        }
    }
    if (completion) {
        return completion->is_written && PET_Local_Event::can_be_destroyed();
    } else {
        return PET_Local_Event::can_be_destroyed();
    }
}

PEAT_Bool PET_ToR_Event::estimate(Estimation_Event *event)
{
    if (treat_as_local)
        return PET_Local_Event::estimate(event);
    // if ( event ) {
    handle_event(event);
    // }
    if (is_estimated() || finish_calculations)
        return true;
    if (is_non_block()) {
        return estimate_nonblocked();
    } else {
        return estimate_blocked();
    }
    return false;
}

PEAT_Bool PET_ToR_Event::estimate_blocked()
{
    if (!nested_chain_done())
        return true; // wait for the records issued from progress inside this call
    if (check_tx()) {
        if (estimation_started) {
            PEAT_Clock sub_t = 0;
            PEAT_Clock f_in = e_time.mpi.in + event_parts.prolog;
            // PEAT_Clock m_in = get_message_start(PET_DIRECTION_TX);
            PEAT_Clock f_out = f_in + event_parts.meat;
            PEAT_Clock m_out = get_ack_finish(PET_DIRECTION_TX);
            PEAT_Bool is_blocking = guess_blocking(); //! is_short(tx_message.tr_env.t_id);
            if (!(is_blocking || waits_for_receiver(PET_DIRECTION_TX))) {
                PEAT_Clock cpu_times = get_pre_transport()->get_cpu_times();
                sub_t = f_out - f_in - cpu_times;
                sub_t = clamp_sub_t_to_nested(sub_t, f_out);
                if (sub_t > event_parts.meat)
                    sub_t = event_parts.meat;
                event_parts.adjust(0, sub_t, 0);
                event_parts.stat.overlap = get_overlap();
                event_parts.stat.transport = get_transport();
                concatenate_event();
                finish_calculations = true;
                submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
                return true;
            } else {
                if (m_out > 0) { // || !(tx_message.is_blocking || is_rdv(false)) && tx_message.start > 0) {

                    // event_parts.stat.transport = __max__(m_out - m_in, 0);
                    // set wait stat first
                    /* if (f_in > 0 && f_in < m_in) {
                        event_parts.stat.wait = m_in - f_in;
                    } */
                    // then adjust transport time
                    sub_t = f_out - m_out;
                    sub_t = clamp_sub_t_to_nested(sub_t, f_out);
                    if (sub_t > event_parts.meat)
                        sub_t = event_parts.meat;
                    event_parts.adjust(0, sub_t, 0);
                    event_parts.stat.overlap = get_overlap();
                    event_parts.stat.transport = get_transport();
                    concatenate_event();
                    finish_calculations = true;
                    submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
                    return true;
                }
            }
        }
    }
    if (check_rx()) {
        if (estimation_started) {
            PEAT_Clock f_in = e_time.mpi.in + event_parts.prolog;
            PEAT_Clock m_in = get_message_start(PET_DIRECTION_RX);
            PEAT_Clock f_out = f_in + event_parts.meat;
            PEAT_Clock m_out = get_up_status(PET_DIRECTION_RX) ? get_ack_start() : get_message_finish(PET_DIRECTION_RX);
            PEAT_Clock sub_t = f_out - m_out;
            if (m_out > 0) {
                // event_parts.stat.transport = m_out - m_in;
                if (m_out <= f_in) {
                    // transmission ended before recevider starts, "zero" transport side
                    sub_t = event_parts.meat;
                } else {
                    // set idle time here
                    if (f_in < m_in && f_in > 0) {
                        event_parts.stat.wait = m_in - f_in;
                    }
                }
                sub_t = clamp_sub_t_to_nested(sub_t, f_out);
                if (sub_t > event_parts.meat) {
                    sub_t = event_parts.meat;
                }
                event_parts.adjust(0, sub_t, 0);
                event_parts.stat.overlap = get_overlap();
                event_parts.stat.transport = get_transport();
                concatenate_event();
                finish_calculations = true;
                submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
                return true;
            }
        }
    }
    return true;
}

PEAT_Bool PET_ToR_Event::estimate_nonblocked()
{
    if (!nested_chain_done())
        return true; // wait for the records issued from progress inside this call
    if (is_persistent_init() && estimation_started && !finish_calculations) {
        fit_meat_to_nested();
        concatenate_event();
        submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
        finish_calculations = true;
        return true;
    }
    if (check_tx() && estimation_started && !finish_calculations) {
        PEAT_Clock f_in = e_time.mpi.in + event_parts.prolog;
        PEAT_Clock m_in = is_rdv(PET_DIRECTION_TX) ? get_rts_start() : get_message_start(PET_DIRECTION_TX);
        PEAT_Clock f_out = f_in + event_parts.meat;
        PEAT_Clock m_out = is_rdv(PET_DIRECTION_TX) ? get_rts_finish(PET_DIRECTION_TX) : get_message_finish(PET_DIRECTION_TX);
        PEAT_Bool is_blocking = guess_blocking(); //  is_rdv( PET_DIRECTION_TX ) ? rts.is_blocking : tx_message.is_blocking;
        // PEAT_Clock cpu_times = is_rdv() ? rts.get_cpu_times() : tx_message.get_cpu_times();
        if (m_out > 0 || (!(is_blocking) && m_in > 0)) {
            // warning( pet_core, this, "Abnormal path used...\n" );
            // event_parts.stat.transport = __max__(m_out - m_in, 0);
            /* if (f_in > 0 && f_in < m_in) {
                event_parts.stat.wait = m_in - f_in;
            } */
            if (is_blocking) { // otherwise the NIC protocol assumes no waiting (delayed send)
                PEAT_Clock sub_t = f_out - m_out;
                sub_t = clamp_sub_t_to_nested(sub_t, f_out);
                if (sub_t > event_parts.meat)
                    sub_t = event_parts.meat;
                event_parts.adjust(0, sub_t, 0);
            }
            fit_meat_to_nested();
            concatenate_event();
            finish_calculations = true;
            submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
            return true;
        } else {
            fit_meat_to_nested();
            concatenate_event();
            finish_calculations = true;
            submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
            return true;
        }
    }
    if (check_rx() && estimation_started && !finish_calculations) {
        PEAT_Clock f_in = e_time.mpi.in + event_parts.prolog;
        PEAT_Clock m_in = get_message_start(PET_DIRECTION_RX) < 0 ? get_cts_start() : get_message_start(PET_DIRECTION_RX);
        PEAT_Clock f_out = f_in + event_parts.meat;
        PEAT_Clock m_out = get_message_finish(PET_DIRECTION_RX) < 0 ? get_cts_finish(PET_DIRECTION_RX) : get_message_finish(PET_DIRECTION_RX);
        PEAT_Clock sub_t = f_out - m_out;
        if (m_out > 0) {
            // event_parts.stat.transport = m_out - m_in;
            if (m_out <= f_in) {
                // transmission ended before recevider starts, "zero" transport side
                sub_t = event_parts.meat;
            } else {
                // set idle time here
                if (f_in < m_in && f_in > 0) {
                    event_parts.stat.wait = m_in - f_in;
                }
            }
            if (sub_t < 0) {
                // this medians that the message is actually received LATER than this functions ends
                // zero transport side, handle it later in TEST/WAIT
                sub_t = f_out - f_in;
                // pet_warning( pet_core, this, "Abnormal path used...\n" );
            }
            sub_t = clamp_sub_t_to_nested(sub_t, f_out);
            if (sub_t > event_parts.meat)
                sub_t = event_parts.meat;
            event_parts.adjust(0, sub_t, 0);
            fit_meat_to_nested();
            concatenate_event();
        } else {
            // no actual message received during nonbliocking recv, OK
            // sub_t_ae = 0;
            // sub_t_ae_t += sub_t_ae;
            // event_parts.adjust(0, sub_t_ae, 0);
            // event_parts.stat.wait = event_parts.meat;
            fit_meat_to_nested();
            concatenate_event();
        }
        finish_calculations = true;
        submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
        return true;
    }
    return true;
}

PEAT_Bool PET_ToR_Event::ready_to_estimate()
{
    return PET_Local_Event::ready_to_estimate() && completion_received();
}

PEAT_Clock PET_ToR_Event::get_message_finish(PET_DIRECTION direction) const
{
    if ((check_tx() && direction == PET_DIRECTION_AUTO_SELECT) || direction == PET_DIRECTION_TX) {
        if (get_up_status(direction)) {
            if (p_ack.finish > 0) {
                PEAT_Clock post_delay = p_ack.tr_env.post_delay;
                return p_ack.finish + post_delay;
            }
        } else {
            if (tx_message.finish > 0) {
                PEAT_Clock post_delay = tx_message.tr_env.post_delay;
                return tx_message.finish + post_delay;
            }
        }
    }
    if ((check_rx() && direction == PET_DIRECTION_AUTO_SELECT) || direction == PET_DIRECTION_RX) {
        if (rx_message.finish > 0) {
            PEAT_Clock post_delay = rx_message.tr_env.post_delay;
            return rx_message.finish + post_delay;
        }
    }
    return PEAT_INVALID_CLOCK;
}

PEAT_Clock PET_ToR_Event::get_ack_finish(PET_DIRECTION direction) const
{
    if (moves_nothing())
        return e_time.mpi.out;
    if (check_tx()) {
        if (get_up_status(direction)) {
            if (p_ack.finish > 0) {
                PEAT_Clock post_delay = p_ack.tr_env.post_delay;
                return p_ack.finish + post_delay;
            }
        } else {
            return get_message_finish(direction);
        }
    } else {
        if (get_up_status(direction)) {
            if (ack.finish > 0) {
                PEAT_Clock post_delay = ack.tr_env.post_delay;
                return ack.finish + post_delay;
            }
        } else {
            return get_message_finish(direction);
        }
    }
    return PEAT_INVALID_CLOCK;
}

PEAT_Clock PET_ToR_Event::get_rts_finish(PET_DIRECTION direction) const
{
    if ((check_tx() && direction == PET_DIRECTION_AUTO_SELECT) || direction == PET_DIRECTION_TX) {
        if (rts.finish > 0) {
            return rts.finish + rts.tr_env.post_delay;
        }
    }
    if ((check_rx() && direction == PET_DIRECTION_AUTO_SELECT) || direction == PET_DIRECTION_RX) {
        if (p_rts.finish > 0) {
            return p_rts.finish + p_rts.tr_env.post_delay;
        }
    }
    return PEAT_INVALID_CLOCK;
}

PEAT_Clock PET_ToR_Event::get_cts_finish(PET_DIRECTION direction) const
{
    if ((check_rx() && direction == PET_DIRECTION_AUTO_SELECT) || direction == PET_DIRECTION_RX) {
        if (cts.finish > 0) {
            return cts.finish + cts.tr_env.post_delay;
        }
    }
    if ((check_tx() && direction == PET_DIRECTION_AUTO_SELECT) || direction == PET_DIRECTION_TX) {
        if (p_cts.finish > 0) {
            return p_cts.finish + p_cts.tr_env.post_delay;
        }
    }
    return PEAT_INVALID_CLOCK;
}

PEAT_Clock PET_ToR_Event::get_message_start(PET_DIRECTION direction) const
{
    if ((check_tx() && direction == PET_DIRECTION_AUTO_SELECT) || direction == PET_DIRECTION_TX)
        return tx_message.start;
    if ((check_rx() && direction == PET_DIRECTION_AUTO_SELECT) || direction == PET_DIRECTION_RX)
        return rx_message.start;
    return PEAT_INVALID_CLOCK;
}

PEAT_Clock PET_ToR_Event::get_rts_start() const
{
    if (check_tx())
        return rts.start;
    return PEAT_INVALID_CLOCK;
}

PEAT_Clock PET_ToR_Event::get_cts_start() const
{
    if (check_rx())
        return cts.start;
    return PEAT_INVALID_CLOCK;
}

PEAT_Clock PET_ToR_Event::get_ack_start() const
{
    if (check_rx())
        return ack.start;
    return PEAT_INVALID_CLOCK;
}

PET_Transport_Event *PET_ToR_Event::get_send_event(PEAT_UID index)
{
    PEAT_UID i = 0;
    PET_Transport_Event *evt = NULL;
    for (std::list<PET_Transport_Event>::iterator event_it = transport_events.begin(); event_it != transport_events.end(); ++event_it) {
        if (event_it->is_tx()) {
            evt = &(*event_it);
            if (index <= i) { // sometimes index=-1
                return evt;
            } else {
                i++;
            }
        }
    }
    return evt; // last event found
}

PEAT_MPI_Func_ID PET_ToR_Event::translate_func_id(PEAT_MPI_Func_ID func_id)
{
    switch (func_id) {
    case MPI_SENDRECV_ID:
    case MPI_SENDRECV_REPLACE_ID:
    case MPI_SENDRECV_C_ID:
    case MPI_SENDRECV_REPLACE_C_ID:
    case MPI_ISENDRECV_ID:
    case MPI_ISENDRECV_REPLACE_ID:
    case MPI_ISENDRECV_C_ID:
    case MPI_ISENDRECV_REPLACE_C_ID:
    case MPI_ISEND_ID:
        return MPI_SEND_ID;
    case MPI_ISSEND_ID:
        return MPI_SSEND_ID;
    case MPI_IRSEND_ID:
        return MPI_RSEND_ID;
    case MPIC_ISEND_ID:
        return MPIC_SEND_ID;
    case OMPI_COLL_P2P_ISEND_ID:
        return OMPI_COLL_P2P_SEND_ID;
    case MPIC_SSEND_ID:
    case MPIC_SENDRECV_ID:
    case MPIC_SENDRECV_REPLACE_ID:
        return MPIC_SEND_ID;
    default:
        return func_id;
    }
}
PEAT_MPI_Func_ID PET_ToR_Event::translate_parent_func_id() const
{
    switch (parent_func_id) {
    case MPI_SENDRECV_ID:
    case MPI_SENDRECV_REPLACE_ID:
    case MPI_ISEND_ID:
        return MPI_SEND_ID;
    case MPI_ISSEND_ID:
        return MPI_SSEND_ID;
    case MPI_IRSEND_ID:
        return MPI_RSEND_ID;
    case MPIC_ISEND_ID:
        return MPIC_SEND_ID;
    case OMPI_COLL_P2P_ISEND_ID:
        return OMPI_COLL_P2P_SEND_ID;
    case MPIC_SSEND_ID:
    case MPIC_SENDRECV_ID:
    case MPIC_SENDRECV_REPLACE_ID:
        return MPIC_SEND_ID;
    default:
        return func_id;
    }
}

PET_Transports PET_ToR_Event::get_msg_transport_id() const
{
    if (check_real_tx()) {
        if (tx_message.start > 0) {
            return tx_message.tr_env.t_id;
        }
        if (rts.start > 0) {
            return rts.tr_env.t_id;
        }
        return PET_TRANSPORT_MAX; // No actual transmit occured yet.
    }
    if (check_real_rx()) {
        if (rx_message.start > 0) {
            return rx_message.tr_env.t_id;
        }
        if (cts.start > 0) {
            return cts.tr_env.t_id;
        }
        return PET_TRANSPORT_MAX; // No actual receive occured yet.
    }
    if (!is_persistent_init() && !moves_nothing()) {
        pet_throw_error(pet_core, this, NULL, "No assigned transport (Invalid function:Neither TX nor RX).\n");
    }
    return PET_TRANSPORT_MAX;
}
PET_Transport_Environment *PET_ToR_Event::get_pre_transport()
{
    fake_evt.dst = check_tx() ? peer_rank : get_rx_peer_rank(); // a sendrecv may send to MPI_PROC_NULL
    fake_evt.src = rank;
    fake_evt.type = TE_Event_None;
    fake_evt.size = t_bytes;
    fake_evt.owner = this;
    get_core()->assign_transport(fake_evt, func_id, parent_func_id);
    return &fake_evt.tr_env;
}
PEAT_Bool PET_ToR_Event::get_bounds()
{
    if (is_persistent_init())
        return PET_Local_Event::get_bounds();
    if (transport_events.empty()) {
        if (get_core()->is_transport_traced(*this)) {
            if (!is_non_block() && !moves_nothing())
                pet_warning(pet_core, this, "No transport records during a blocking transfer: all of it is taken as cpu time.\n");
        } else if (get_core()->has_transport_records(rank) && is_send() && !is_non_block())
            pet_warning(pet_core, this, "No transport records during a blocking send: split by the profile or the option.\n");
        return PET_Local_Event::get_bounds();
    }
    PEAT_Bool up_status = check_up_status();
    PEAT_Ratio r = (PEAT_Ratio)e_time.mpi.duration() / (PEAT_Ratio)ut_time.mpi.duration();
    PEAT_Bool copied_by_kernel = false; // rendezvous: the cell has only the RTS in it
    for (const PET_Transport_Event &transport_event : transport_events)
        copied_by_kernel = copied_by_kernel || transport_event.func_id == PROCESS_VM_READV_ID;
    for (std::list<PET_Transport_Event>::const_iterator transport_event_it = transport_events.cbegin(); transport_event_it != transport_events.cend(); ++transport_event_it) {
        PEAT_Bool is_any_tx = transport_event_it->is_any_tx();
        PEAT_Bool is_any_rx = transport_event_it->is_any_rx();
        PEAT_Bool is_any_tx_rx = is_any_tx || is_any_rx;
        // a blocking send that handles a cell waits for the receiver (rendezvous), whatever the eager threshold is set to
        if (transport_event_it->func_id == MPI_INTERNAL_SHM_RECV_CELL_ID && check_tx() && !is_non_block())
            is_any_tx = true;

        if (((is_any_tx_rx && up_status) || (is_any_tx && check_tx()) || (is_any_rx && check_rx())) && is_TT_match(transport_event_it->get_t_type())) {
            PEAT_Clock d2 = ut_time.mpi.out - (transport_event_it->ut_time.func.out - (transport_event_it->ut_time.func.out - transport_event_it->ut_time.mpi.out) / transport_event_it->l_num_calls);
            if (d2 < 0)
                d2 = 0;
            // the message has come when its cell is found: the record of the cell is the copy out of it, work of this processor
            if (transport_event_it->func_id == MPI_INTERNAL_SHM_RECV_CELL_ID && check_rx() && !copied_by_kernel)
                d2 = __min__(d2 + transport_event_it->ut_time.mpi.duration() / transport_event_it->l_num_calls, ut_time.mpi.duration());
            if (ut_time.pe.in <= 0) {
                PEAT_Clock d = transport_event_it->ut_time.func.in + (transport_event_it->ut_time.mpi.in - transport_event_it->ut_time.func.in) / transport_event_it->l_num_calls - ut_time.mpi.in;
                if (d < 0)
                    d = 0;
                ut_time.pe.in = ut_time.mpi.in + d;
                t_time.pe.in = t_time.func.in + (PEAT_Clock)(d * r);
                e_time.pe.in = e_time.func.in + (PEAT_Clock)(d * r);
            }
            if (ut_time.mpi.out - d2 > ut_time.pe.out) {
                ut_time.pe.out = ut_time.mpi.out - d2;
                t_time.pe.out = t_time.mpi.out - (PEAT_Clock)(d2 * r);
                e_time.pe.out = e_time.mpi.out - (PEAT_Clock)(d2 * r);
            }
            // PEAT_Clock dur = e_time.pe.duration();
            // PEAT_Clock u_dur = ut_time.pe.duration();
            if (e_time.pe.in < e_time.mpi.in) {
                pet_throw_error(pet_core, this, NULL, peat_format("PE Time (in) is outside function time bounds. ({})\n", e_time.mpi.out - e_time.pe.out).c_str());
            }
            if (e_time.pe.out > e_time.mpi.out) {
                pet_throw_error(pet_core, this, NULL, peat_format("PE Time (out) is outside function time bounds. ({})\n", e_time.pe.out - e_time.mpi.out).c_str());
            }
        }
    }
    return true;
}
void PET_ToR_Event::handle_event(Estimation_Event *event)
{
    PEAT_Signed_Num pe_type = get_core()->get_pe_type();

    switch (event->type) {
    case EET_FUNC_START:
        estimation_started = true;
        initiate_nested(); // records issued from progress while this call was spinning run alongside it
        if (get_core()->no_estimation()) {
            // concatenate_event();
            finish_calculations = true;
            submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
        } else {
            split_event();
            if (!is_persistent_init()) {
                if (is_partitioned_send()) { // a rendezvous one asks for the CTS now, the data waits for its partitions
                    if (is_rdv(PET_DIRECTION_TX)) {
                        submit(__max__(e_time.mpi.in + event_parts.prolog, event->start), EET_RTS, this, this, NULL);
                    } else if (part_ready > 0) { // marked ready before this call was estimated (other threads)
                        submit(__max__(e_time.mpi.in + event_parts.prolog, event->start), EET_MSG_TX, this, this, NULL);
                    }
                } else if (check_tx()) {
                    PEAT_Clock appx = 0; // is_non_block() ? event_parts.meat : 0;
                    if (is_rdv(PET_DIRECTION_TX)) {
                        submit(__max__(e_time.mpi.in + event_parts.prolog + appx, event->start), EET_RTS, this, this, NULL);
                    } else {
                        submit(__max__(e_time.mpi.in + event_parts.prolog + appx, event->start), EET_MSG_TX, this, this, NULL);
                    }
                }
                if (check_rx()) {
                    if (p_rts.finish > 0) {
                        PEAT_Clock start = __max__(__max__(e_time.mpi.in + event_parts.prolog, get_rts_finish(PET_DIRECTION_RX)), event->start);
                        submit(start, EET_CTS, this, this, NULL);
                    }
                    if (rx_message.finish > 0) {
                        if (get_up_status(PET_DIRECTION_RX) && !is_answered(PET_DIRECTION_RX)) {
                            PEAT_Clock start = __max__(__max__(e_time.mpi.in + event_parts.prolog, get_message_finish(PET_DIRECTION_RX)), event->start);
                            submit(start, EET_ACK, this, this, NULL);
                        }
                    }
                }
                if (!is_non_block() || pe_type > 0) {
                    handle_progress_messages(__max__(e_time.mpi.in + event_parts.prolog, event->start), false);
                }
            }
        }
        break;
    case EET_FUNC_END:
        // assert(estimation_started);
        if (!estimation_started) {
            pet_throw_error(pet_core, this, event, "Estimation not started.\n");
        }
        set_estimated();
#ifdef _PET_MPICH_EXTRA_PASS_
        if (get_pass_before_end() > 0) // the pass is in this call
            get_rank()->schedule_over_in = PEAT_INVALID_INDEX;
#endif
        if (!is_persistent_init())
            put_transport_event_stat();
        if (container_event && is_non_block()) { // issued by the progress inside of another call: the processor does not copy meanwhile
            PEAT_Clock &copy_free = get_rank()->copy_free;
            copy_free = __max__(copy_free, e_time.func.in) + e_time.func.duration();
        }
        // a short message the receive was waiting for: its latency, see Event_Set_Stat::get_latency()
        if (rx_message.o_sent > 0 && rx_message.size <= 512 && get_event_type() == PET_EVENT_TYPE_TOR && !is_non_block() && init_ids.empty())
            get_core()->add_latency_sample(rx_message.tr_env.t_id, rx_message.src, rank, rx_message.o_sent, o_time.pe.in, o_time.pe.out);
        if (get_completion_target()) {
            submit(event->start, EET_CHILD_COMPLETED, get_completion_target(), this, NULL);
        } else if (!init_ids.empty() && driver_event) { // started by MPI_Start(all), which waits for all it started
            submit(event->start, EET_NOTIFY, driver_event, this, NULL);
        }
        break;
    case EET_CHILD_COMPLETED:
        // a nested record (issued from progress inside this call) has been estimated
        if (!handle_nested_completed(event)) {
            pet_throw_error(pet_core, this, event, "Unknown child completed.\n");
        }
        break;

    case EET_RTS:
        // assert(estimation_started);
        // assert(!is_persistent_init());
        if (!estimation_started) {
            pet_throw_error(pet_core, this, event, "Estimation not started.\n");
        }
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        {
            PET_Transport_Event *send = get_send_event(send_event_index());
            PEAT_Clock start = event->start;
            if (send && send->is_non_block()) {
                PEAT_Clock d = send->ut_time.mpi.out - ut_time.mpi.in;
                start = e_time.mpi.in + d;
            }
            place_rts(__max__(event->start, start));

            if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
                handle_progress_messages(__max__(event->start, start), false);
            }
        }
        break;
    case EET_RTS_RECV_NOTIFY:
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
            handle_progress_messages(event->start, false);
        }
        break;
    case EET_RTS_RECV:
        // assert(!is_persistent_init());
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
            handle_progress_messages(event->start, false);
        }
        p_rts = event->info;
        if (estimation_started) {
            PEAT_Clock rts_finish = get_rts_finish(PET_DIRECTION_RX);
            PEAT_Clock start = __max__(__max__(e_time.mpi.in + event_parts.prolog, rts_finish), event->start);
            submit(start, EET_CTS, this, this, NULL);
        }
        break;
    case EET_CTS:
        // assert(!is_persistent_init());
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        if (((driver_event && driver_event->get_event_type() == PET_EVENT_TYPE_START) || (is_non_block() && costs_handling())) &&
            get_core()->copied_by(p_rts.tr_env.t_id) == PET_COPIED_BY_RECEIVER && !rank_in_call()) {
            get_rank()->held_arrivals.push_back(this); // the call that polls sends this event again
            break;
        }
        {
            PEAT_Clock start = event->start;
#if 0
				PET_Transport_Event* send = get_send_event(send_event_index());
				if ( send && send->is_non_block() ) {
					PEAT_Clock d = send->ut_time.mpi.out - ut_time.mpi.in;
					start = e_time.mpi.in + d;
				}
#endif
            place_cts(__max__(event->start, start));
            if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
                handle_progress_messages(__max__(event->start, start), false);
            }
        }
        break;
    case EET_CTS_RECV_NOTIFY:
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
            handle_progress_messages(event->start, false);
        }
        break;
    case EET_CTS_RECV:
        // assert(!is_persistent_init());
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        p_cts = event->info;
        part_cts = true;
        {
            PEAT_Clock cts_finish = get_cts_finish(PET_DIRECTION_TX);
            PEAT_Clock start = __max__(__max__(e_time.mpi.in + event_parts.prolog, cts_finish), event->start);
            submit(start, EET_MSG_TX, this, this, NULL);
        }
        if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
            handle_progress_messages(event->start, false);
        }
        break;

    case EET_MSG_TX:
        // assert(!is_persistent_init());
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        if (is_partitioned_send()) {
            place_partitions(event->start);
            if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
                handle_progress_messages(event->start, false);
            }
        } else {
            PET_Transport_Event *send = get_send_event(send_event_index());
            PEAT_Clock start = event->start;
            if (send && send->is_non_block()) {
                PEAT_Clock d = send->ut_time.mpi.out - ut_time.mpi.in;
                start = e_time.mpi.in + d;
            }
            place_message(__max__(event->start, start));
            if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
                handle_progress_messages(__max__(event->start, start), false);
            }
        }
        break;
    case EET_MSG_RECV_NOTIFY:
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
            handle_progress_messages(event->start, false);
        }
        break;
    case EET_MSG_RECV:
        // assert(!is_persistent_init());
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        rx_message = event->info;
        if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
            handle_progress_messages(event->start, false);
        }
        if (get_up_status(PET_DIRECTION_RX) && !is_answered(PET_DIRECTION_RX)) {
            PEAT_Clock start = __max__(__max__(e_time.mpi.in + event_parts.prolog, get_message_finish(PET_DIRECTION_RX)), event->start);
            submit(start, EET_ACK, this, this, NULL);
        }
        break;

    case EET_ACK:
        // assert(!is_persistent_init());
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        {
            place_ack(event->start);
            if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
                handle_progress_messages(event->start, false);
            }
        }
        break;
    case EET_ACK_RECV_NOTIFY:
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
            handle_progress_messages(event->start, false);
        }
        break;

    case EET_ACK_RECV:
        if (is_persistent_init()) {
            pet_throw_error(pet_core, this, event, "Persistent requests inits handled other way.\n");
        }
        p_ack = event->info;
        if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
            handle_progress_messages(event->start, false);
        }
        break;
    case EET_PROGRESS_NOTIFY:
        if ((!is_non_block() || pe_type > 0) && estimation_started && !finish_calculations) {
            handle_progress_messages(event->start, false);
        }
        ping_progress(event);
        break;
    case EET_NOTIFY:
        /*if ( is_persistent_init() ) {
            pet_throw_error( pet_core, this, event, "Persistent requests inits handled other way.\n" );
        }*/
        break;
    default:
        pet_throw_error(pet_core, this, event, "Wrong Code.\n");
        break;
    }
    PET_Event *current_event = get_current_event();
    /*
        if (current_event != NULL && current_event != this && current_event->ids[0] <= ids[0] && (PET_Event*)current_event->host_event != this) {
            submit(event->start, EET_NOTIFY, current_event,  this, NULL);
        }
    */
    if (host_event && event->type != EET_FUNC_END) {
        submit(event->start, EET_NOTIFY, host_event, this, NULL);
    }
    if (driver_event && driver_event != host_event && driver_event != current_event) {
        submit(event->start, EET_NOTIFY, driver_event, this, NULL);
    } else if (driver_event && driver_event != host_event && driver_event == current_event && finish_calculations &&
               (event->type == EET_MSG_RECV || event->type == EET_ACK_RECV || event->type == EET_CTS_RECV || event->type == EET_RTS_RECV ||
                (event->type == EET_NOTIFY && event->info.owner == this))) {
        // this call is over and its completion (MPI_Wait & co.) waits for it: an arrival delivered through someone
        // else's progress (the sender's progress ping came before this call started and went to the then-current
        // call) must still wake the completion up, or it never sees the transfer finish. So must the end of its own
        // sending, which the transport timeline reports to it alone (EET_NOTIFY carrying the transport event)
        submit(event->start, EET_NOTIFY, driver_event, this, NULL);
    }
    get_core()->delete_ee_entry(event);
}
#if 0
PEAT_Bool PET_ToR_Event::on_update(TE_Event* te_event)
{
	PEAT_Signed_Num pe_type = get_core()->get_pe_type();
	PET_ToR_Event* peer;
	switch(te_event->type) {
		case TE_Event_Message_TX:
			tx_message = *te_event;
			peer = (PET_ToR_Event*)get_peer_for_send();
			get_core()->repeat_last_ee_entry(this);
			submit(te_event->finish, EET_NOTIFY, this, this, te_event);
			peer->rx_message = *te_event;
			if(pe_type == 2) {
				if(peer->estimation_started) {
					submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_MSG_RECV, peer, this, te_event);
				}
			} else {
				post(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_MSG_RECV, peer, this, te_event);
				submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_PROGRESS_NOTIFY, peer, this, te_event);
			}
			break;
		case TE_Event_RTS:
			rts = *te_event;
			peer = (PET_ToR_Event*)get_peer_for_send();
			peer->p_rts = *te_event;
			submit(te_event->finish, EET_NOTIFY, this, this, te_event);
			if(pe_type == 2) {
				if(peer->estimation_started) {
					submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_RTS_RECV, peer, this, te_event);
				}
			} else {
				if(peer->estimation_started) {
					post(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_RTS_RECV, peer, this, te_event);
					submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_PROGRESS_NOTIFY, peer, this, te_event);
				}
			}
			break;
		case TE_Event_CTS:
		{
			cts = *te_event;
			peer = (PET_ToR_Event*)get_peer_for_recv();
			// post(te_event->finish, EET_CTS_END, this, this, te_event);
			submit(te_event->finish, EET_NOTIFY, this, this, te_event);
			if(pe_type == 2) {
				submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_CTS_RECV, peer, this, te_event);
			} else {
				post(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_CTS_RECV, peer, this, te_event);
				submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_PROGRESS_NOTIFY, peer, this, te_event);
			}
		}
		break;
		case TE_Event_ACK:
		{
			ack = *te_event;
			peer = (PET_ToR_Event*)get_peer_for_recv();
			submit(te_event->finish, EET_NOTIFY, this, this, te_event);
			if(pe_type == 2) {
				submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_ACK_RECV, peer, this, te_event);
			} else {
				post(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_ACK_RECV, peer, this, te_event);
				submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_PROGRESS_NOTIFY, peer, this, te_event);
			}
		}
		break;
		default:
			pet_throw_error(pet_core, this, te_event, "Wrong code.\n");
			break;
	}
	return false;
}
#else
PEAT_Bool PET_ToR_Event::on_update(TE_Event *te_event)
{
    PEAT_Signed_Num pe_type = get_core()->get_pe_type();
    PET_ToR_Event *peer;
    switch (te_event->type) {
    case TE_Event_Message_TX:
        if (te_event->last_part) // a part of a partitioned send: the transfer is over with its last part
            tx_message = *te_event;
        peer = (PET_ToR_Event *)get_peer_for_send();
        get_core()->repeat_last_ee_entry(this);
        if (te_event->last_part && is_rdv(PET_DIRECTION_TX) && get_core()->copied_by(te_event->tr_env.t_id) == PET_COPIED_BY_RECEIVER) {
            tx_message.finish += rts.tr_env.general_lat; // the receiver has copied the data, the sender has yet to hear of it
            tx_message.ideal_finish += rts.tr_env.general_lat; // on a free channel too: no overlap
            PEAT_Clock &copy_free = get_rank()->copy_free;
            if (copy_free > tx_message.finish && costs_handling()) { // a busy processor gets to the news only when its turn comes
                const PEAT_Clock delay = copy_free + handling_cost(te_event->tr_env.t_id, PET_CONTROL_SIZE) - tx_message.finish;
                tx_message.finish += delay;
                tx_message.ideal_finish += delay;
                copy_free = tx_message.finish;
            }
        }
        submit(te_event->last_part ? tx_message.finish : te_event->finish, EET_NOTIFY, this, this, te_event);
        if (pe_type == 2) {
            if (peer->estimation_started) {
                peer->submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_MSG_RECV_NOTIFY, peer, this, te_event);
            }
        } else {
            peer->post(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_MSG_RECV_NOTIFY, peer, this, te_event);
            peer->submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_PROGRESS_NOTIFY, peer, this, te_event);
        }
        break;
    case TE_Event_Message_RX:
        if (!te_event->last_part) // the receive is complete with the last part of a partitioned send
            break;
        rx_message = *te_event;
        if (driver_event ? driver_event->get_event_type() == PET_EVENT_TYPE_COMPLETION && driver_event->is_running() : estimation_started && !is_non_block())
            handle_arrived(0);
        else if (!is_handled && !is_rdv(PET_DIRECTION_RX) && (container_event || pe_type == 1) && costs_handling()) { // a nonblocking or persistent collective; any message if every call handles them
            if (rank_polls())
                handle_arrived(0);
            else
                get_rank()->held_arrivals.push_back(this);
        }
        get_core()->repeat_last_ee_entry(this);
        if (estimation_started) {
            submit(rx_message.finish + te_event->tr_env.post_delay, EET_MSG_RECV, this, this, &rx_message); // with the delay of handle_arrived()
        }
        if (is_answered(PET_DIRECTION_RX))
            answer_arrived(rx_message.finish + te_event->tr_env.post_delay);
        break;
    case TE_Event_RTS:
        rts = *te_event;
        peer = (PET_ToR_Event *)get_peer_for_send();
        submit(te_event->finish, EET_NOTIFY, this, this, te_event);
        if (pe_type == 2) {
            if (peer->estimation_started) {
                peer->submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_RTS_RECV_NOTIFY, peer, this, te_event);
            }
        } else {
            if (peer->estimation_started) {
                peer->post(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_RTS_RECV_NOTIFY, peer, this, te_event);
                peer->submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_PROGRESS_NOTIFY, peer, this, te_event);
            }
        }
        break;
    case TE_Event_RTS_R:
        p_rts = *te_event;
        if (estimation_started) {
            submit(te_event->finish + te_event->tr_env.post_delay, EET_RTS_RECV, this, this, te_event);
        }
        for (size_t i = 0; i < waiting_probes.size(); i++) // probes blocked on this message: its RTS is there
            submit(te_event->finish + te_event->tr_env.post_delay, EET_NOTIFY, waiting_probes[i], this, NULL);
        break;
    case TE_Event_CTS: {
        cts = *te_event;
        peer = (PET_ToR_Event *)get_peer_for_recv();
        submit(te_event->finish, EET_NOTIFY, this, this, te_event);
        if (pe_type == 2) {
            peer->submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_CTS_RECV_NOTIFY, peer, this, te_event);
        } else {
            peer->post(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_CTS_RECV_NOTIFY, peer, this, te_event);
            peer->submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_PROGRESS_NOTIFY, peer, this, te_event);
        }
    } break;
    case TE_Event_CTS_R: {
        p_cts = *te_event;
        submit(te_event->finish + te_event->tr_env.post_delay, EET_CTS_RECV, this, this, te_event);
    } break;
    case TE_Event_ACK: {
        ack = *te_event;
        peer = (PET_ToR_Event *)get_peer_for_recv();
        submit(te_event->finish, EET_NOTIFY, this, this, te_event);
        if (pe_type == 2) {
            peer->submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_ACK_RECV_NOTIFY, peer, this, te_event);
        } else {
            peer->post(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_ACK_RECV_NOTIFY, peer, this, te_event);
            peer->submit(te_event->finish + te_event->tr_env.general_lat + te_event->tr_env.post_delay, EET_PROGRESS_NOTIFY, peer, this, te_event);
        }
    } break;
    case TE_Event_ACK_R: {
        p_ack = *te_event;
        submit(te_event->finish + te_event->tr_env.post_delay, EET_ACK_RECV, this, this, te_event);
    } break;
    default:
        pet_throw_error(pet_core, this, te_event, "Wrong code.\n");
        break;
    }
    return false;
}

#endif
PEAT_Bool PET_ToR_Event::check_completion()
{
    if (is_cancelled())
        return true;
    if (check_real_tx()) {
        if (waits_for_receiver(PET_DIRECTION_TX) && get_up_status(PET_DIRECTION_TX)) {
            if (p_ack.finish < 0)
                return false;
        } else {
            if (tx_message.finish < 0)
                return false;
        }
    }
    if (check_real_rx()) {
        if (waits_for_receiver(PET_DIRECTION_RX) && get_up_status(PET_DIRECTION_RX)) {
            if (ack.finish < 0)
                return false;
        } else {
            if (rx_message.finish < 0)
                return false;
        }
    }
    return true;
}
PET_ToR_Event::~PET_ToR_Event()
{
#ifdef PET_CHECK_REFS
    if (!get_core()->no_estimation() && !check_completion()) // its peer may still have the transfer to start
        refs_error("destroyed before its transfer is over");
#endif
    if (driver_event)
        driver_event->notify_before_destroy(this);
    if (starter_event && starter_event != driver_event) // its completion destroys it first
        starter_event->notify_before_destroy(this);
    for (size_t i = 0; i < waiting_probes.size(); i++)
        waiting_probes[i]->recv_destroyed();
    if (get_rank()) // the record of a persistent init has none
        std::erase(get_rank()->held_arrivals, this);
    if (!is_persistent_init()) { // its end is looked up by the MPI_Request_free (PET_Core::remove_persistent_request)
        get_core()->get_bind_store().drop_operation(bind_key());
        if (PET_Local_Event::check_tx()) // no check_tx(): the communicators may be gone at the end
            get_core()->get_bind_store().drop_send(bind_key(), peer_rank);
    }
}

/* What mat knows of the message is asked for now: the receive that got it follows the probe in the trace, its lines are
   dropped with it. */
PEAT_Bool PET_Probe_Event::read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr)
{
    PET_ToR_Event::read_event(r_rank, mpi_string, trace_string, host, hdr);
    const PEAT_Bool found = request != 0 || (func_id != MPI_IPROBE_ID && func_id != MPI_IMPROBE_ID); // the flag: mat binds no probe that saw nothing
    if (host != NULL || !found || moves_nothing())
        return true; // inside a collective its container models it
    PET_Bind_Store &bind_store = get_core()->get_bind_store();
    const PET_Bind_Key *key = bind_store.find_probe_recv(bind_key(), &recv_func_id);
    if (key == NULL)
        return true; // never received
    recv_ids = key->ids; // passed on to the output bind file whatever the model does with the probe
    recv_init_ids = key->init_ids;
    bind_store.drop_probe(bind_key());
    const PET_Bind_Key recv_key(rank, recv_ids, recv_init_ids);
    const PET_Bind_Key *send_key = bind_store.find_recv_peer(recv_key);
    if (send_key && bind_store.find_send_info(recv_key, send_func_id, send_size))
        send_rank = send_key->rank;
    return true;
}

void PET_Probe_Event::detach()
{
    if (probe_recv == NULL)
        return;
    std::vector<PET_Probe_Event *> &w = probe_recv->waiting_probes;
    for (size_t i = 0; i < w.size(); i++) {
        if (w[i] == this) {
            w.erase(w.begin() + i);
            break;
        }
    }
}

PEAT_Bool PET_Probe_Event::bind_own()
{
    if (is_bound())
        return true;
    // no message found or never received, its sender is not known, or a probe inside a collective
    if (host_event != NULL || recv_ids.empty() || send_func_id == TMPI_FUNC_ID_NONE) {
        set_treat_as_local();
        return true;
    }
    // eager or rendezvous, as the sender decides it (PET_ToR_Event::is_rdv(TX)) - from mat's binding of the receive: the
    // send itself may be estimated and gone by now
    const PEAT_Bool smp = get_core()->get_ptp()->is_SMP_tgt(send_rank, rank);
    const PEAT_Bool rdv = (send_size >= get_core()->get_eager_threshold(smp, global_func_id.check_property(send_func_id, PEAT_PROP_NON_BLOCK)) ||
                           global_func_id.check_property(send_func_id, PEAT_PROP_DATA_SYNC)) &&
                          (smp || !get_core()->network_data_at_once());
    if (!rdv) { // no RTS: the message is there as soon as it is sent - nothing to wait for
        set_treat_as_local();
        return true;
    }
    PET_Event *recv = get_core()->find_bound_event(PET_Bind_Key(rank, recv_ids, recv_init_ids));
    if (recv == NULL) {
        wait_rank = rank; // the receive follows the probe: read on
        return false;
    }
    if (recv->get_event_type() != PET_EVENT_TYPE_TOR && recv->get_event_type() != PET_EVENT_TYPE_TAR) { // e.g. a persistent receive's start
        set_treat_as_local();
        return true;
    }
    probe_recv = static_cast<PET_ToR_Event *>(recv);
    probe_recv->waiting_probes.push_back(this);
    return true;
}

PEAT_Bool PET_Probe_Event::estimate(Estimation_Event *event)
{
    if (treat_as_local)
        return PET_Local_Event::estimate(event);
    handle_event(event); // start/end/nested like any blocking point-to-point call; neither direction sends anything
    if (is_estimated() || finish_calculations || !estimation_started)
        return true;
    if (!nested_chain_done())
        return true;
    if (probe_recv == NULL || probe_recv->p_rts.finish < 0)
        return true; // the RTS of the message isn't there yet: the receive wakes this probe when it arrives
    // as a blocking receive waiting for its message, the message being the RTS
    PEAT_Clock f_in = e_time.mpi.in + event_parts.prolog;
    PEAT_Clock f_out = f_in + event_parts.meat;
    PEAT_Clock m_in = probe_recv->p_rts.start;
    PEAT_Clock m_out = probe_recv->p_rts.finish + probe_recv->p_rts.tr_env.post_delay;
    PEAT_Clock sub_t = f_out - m_out;
    if (m_out <= f_in) {
        sub_t = event_parts.meat; // the RTS came before the probe was called
    } else if (f_in < m_in && f_in > 0) {
        event_parts.stat.wait = m_in - f_in;
    }
    sub_t = clamp_sub_t_to_nested(sub_t, f_out);
    if (sub_t > event_parts.meat)
        sub_t = event_parts.meat;
    event_parts.adjust(0, sub_t, 0);
    concatenate_event();
    finish_calculations = true;
    detach();
    probe_recv = NULL;
    submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
    return true;
}

PET_Event *PET_Probe_Event::write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind)
{
    is_written = true;
    if (host_event && !host_event->force_write)
        return this;
    write_function_head(gz_MPI);
    gz_MPI->printf(rank, ":%llx:%d:%llx:%llx:%d:%lld\n",
                   comm, peer_rank, request, message, tag, t_bytes);
    write_trace_line(gz_MPI, peat_format("({})", t_bytes).c_str());
    if (!recv_ids.empty()) {
        gz_bind->printf(rank, "%d:%s:%s:%s:%s\n", PEAT_RT_Bind_Probe,
                        global_func_id.name_by_idx(func_id), bind_ids_str().c_str(),
                        global_func_id.name_by_idx(recv_func_id), peat_bind_ids_string(recv_ids, recv_init_ids).c_str());
    }
    write_nested_records(gz_MPI, gz_bind);
    return this;
}

void PET_ToR_Event::notify_before_destroy(PET_Event *event)
{
    if (driver_event == event) {
        driver_event = NULL;
    }
    PET_Event *completion = get_completion();
    if (completion == event) {
        set_completion(NULL);
    }
}
