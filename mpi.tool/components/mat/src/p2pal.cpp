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

#include "p2pal.h"
#include "requests.h"
#include "utils.h"

#include <assert.h>
#include <iterator>
#include <limits>

MAT_P2P_Record::MAT_P2P_Record(const Tractor_Event& s): MAT_Record()
{
    rank = s.rank;
    pc_level = s.PControl.ctl;
    comm = s.P2P.comm;
    size = s.P2P.transfered_bytes;
    tag = s.P2P.tag;
    message = s.P2P.message;
    peer_rank = s.P2P.peer;
    request = s.P2P.request;
    peer_assigned = false;
    completed = false;
    is_send = (s.func_class == PEAT_PROP_CLASS_P2P && global_func_id.check_property(s.func_id, PEAT_PROP_DATA_TX));
}   


P2PAL::P2PAL(File_Storage_GZ *f, int s, int pos,
#ifdef PEAT_MPI
             std::list<PEAT_Event_Delivery> *ad, const std::vector<PEAT_Rank> &wR, const std::vector<PEAT_Rank> &mRs, const MPI_Comm mat_cc, const PEAT_Rank m_r,
#endif
             int v, const std::string &/*bl*/, const char /*dl*/) :
                                                            skip_locals(s), print_on_send(pos), verbose(v)
#ifdef PEAT_MPI
                                                            , active_deliveries(ad), mat_compute_comm(mat_cc), whole_ranks(wR), my_ranks(mRs), my_rank(m_r)
#endif
 
{
    q_name_s[qt_send] = "Send";
    q_name_s[qt_recv] = "Recv";
    comm_store = NULL;
    input_MPI = f;
    ptp = NULL;
    req_store = NULL;
    request_func_store = NULL;
    gpu = NULL;
}

void P2PAL::initialize(PTP *p, Communicators *c, Request_Store *rs, Requests *r, GPU *g, File_Storage_GZ *MPI, File_Storage_GZ *bind)
{
    assert(c);
    assert(p);
    assert(g);
    comm_store = c;
    ptp = p;
    req_store = rs;
    request_func_store = r;
    gpu = g;
    messages_bound.resize(ptp->get_rank_num());
    Outputs::initialize(MPI, bind);
}

P2PAL::~P2PAL()
{
    ptp = 0;
    comm_store = 0;
}

void P2PAL::print_func(const Tractor_Event &event)
{
#ifdef MAT_PROCESS_MPI_OUTPUT
    output_MPI->printf(event.rank, "%s:%llx:%d:%llx:%llx:%d:%lld\n", global_func_id.name_by_idx(event.func_id),
                       event.P2P.comm, event.P2P.peer, event.P2P.request, event.P2P.message, event.P2P.tag, event.P2P.transfered_bytes);

    event.write_trace_line(output_MPI);
#endif
}
void P2PAL::print_func_err(const MAT_P2P_Record &event)
{
    // gzFile Bind = output_bind->get_file_ptr(rec.rank);
    fprintf(stderr, "%d:%s:%s\n",
            event.rank,
            global_func_id.name_by_idx(event.ph.func_id),
            peat_ids_string(event.ph.ids).c_str());
}

#if _DEBUG
static long long max_dif = 0;
#endif
void P2PAL::count_wait(MAT_P2P_Record &record)
{
    if (!record.wait || !record.stat)
        return;
    late_partners->add(*record.wait, record.ph.func_id, record.peer_rank, record.peer_entered, record.stat->imb_c, record.stat->wait_c);
    record.wait.reset(); // a completed record with a request is not deleted
    record.stat = NULL;
}
#define PRINT_STAT
void P2PAL::print_bind(MAT_P2P_Record &left, MAT_P2P_Record &right)
{
#if 0 //_DEBUG
    if (right.ph.tsc_time.func.out < left.ph.tsc_time.func.in) {
        long long diff = left.ph.tsc_time.func.in - right.ph.tsc_time.func.out;
        if (max_dif < diff) { // less recording
            peat_print(stderr, "Receive ended earlier than Transmit (tsc diff:{}) {{\nSend(host:{}): {}\nRecv(host:{}): {}\n}}\n", diff, ptp->get_host_name(left.rank), peat_ids_string(left.ph.ids), ptp->get_host_name(right.rank), peat_ids_string(right.ph.ids));
            max_dif = diff;
        }
    }
#endif
    // phase[1] (post: Isend/Irecv itself) for both sides - what pet registers events under. The receiver's
    // completion (phase[2]: Wait/Test/Request_Release/...) is NOT duplicated here: it's already written as a
    // same-rank PEAT_RT_Bind_Completion line (post -> completion), which always precedes this line in the
    // same file, so qTV chases that instead of carrying a second copy of it in every peer line.
    const std::string line = peat_format("{}:{}:{}:{}:{}:{}:{}:{}\n", (int)PEAT_RT_Bind_Peer,
                                         global_func_id.name_by_idx(left.ph.func_id), left.rank, peat_bind_ids_string(left.ph.ids, left.ph.init_ids),
                                         global_func_id.name_by_idx(right.ph.func_id), right.rank, peat_bind_ids_string(right.ph.ids, right.ph.init_ids),
                                         left.size);
    // assert(left.size == right.size);
    if (print_on_send) {
#ifdef PEAT_MPI
        const PEAT_Signed_Num size = (PEAT_Signed_Num)line.size() + 5;
        char *tbuf = (char *)peat_malloc_aligned(size);
        int *rnk = (int *)tbuf;
        *rnk = left.rank;
        strcpy(&tbuf[4], line.c_str());
        PEAT_Rank mat_peer = whole_ranks[left.rank];
        PEAT_Event_Delivery delivery;
        delivery.buffer = tbuf;
        delivery.receiver = mat_peer;
        delivery.func = TMPI_FUNC_ID_NONE;
        MPI_Isend(delivery.buffer, size, MPI_CHAR, mat_peer, TRACTOR_P2P_PRINT_STRING_TAG, mat_compute_comm, &delivery.request);
        active_deliveries->push_back(delivery);
        // counted by the receiving pmat rank when it writes the record (Mat::print_remote_string), like the remote
        // request binds - counting here too would count every record twice in the .trace.info Bind_Peer totals
#else
        output_bind->puts(left.rank, line);
        PEAT_OMP_PRAGMA(omp atomic)
        messages_bound[left.rank]++;
#endif
    } else {
        PEAT_OMP_PRAGMA(omp atomic)
        messages_bound[right.rank]++;
        output_bind->puts(right.rank, line);
    }
#ifdef PRINT_STAT
    if (output_MPI && output_MPI->get_number_of_files() > 0) { // no timing data to compute stats/imbalance from when only matching
#ifdef PEAT_OMP
        std::lock_guard<std::mutex> stats_guard(stats_lock); // printed_p2p is shared by all ranks
#endif
        int pc_level = left.pc_level;
        MAT_P2P_Stat_Record r_left;
        r_left.func_id = left.ph.func_id;
        r_left.bytes = left.size;
        r_left.peer = left.peer_rank;
        r_left.rank = left.rank;
        MAT_Clock_Stat &left_clock = printed_p2p[pc_level][r_left];
        PEAT_Clock duration = left.ph.tsc_time.mpi.out - left.ph.tsc_time.mpi.in;
        assert(duration > 0);
        left_clock.total_c += duration;
        left_clock.occ++;
        if (left_clock.min_c == 0 || left_clock.min_c > duration)
            left_clock.min_c = duration;
        if (left_clock.max_c < duration)
            left_clock.max_c = duration;
        // printed_p2p[pc_level][r_left] = left_clock;
        pc_level = right.pc_level;
        MAT_P2P_Stat_Record r_right;
        r_right.func_id = right.ph.func_id;
        r_right.bytes = left.size; // of the message: right.size is the one of the buffer until the request completes
        r_right.peer = right.peer_rank;
        r_right.rank = right.rank;

        MAT_Clock_Stat &right_clock = printed_p2p[pc_level][r_right];
        duration = right.ph.tsc_time.mpi.out - right.ph.tsc_time.mpi.in;
        assert(duration > 0);
        right_clock.total_c += duration;
        right_clock.occ++;
        if (right_clock.min_c == 0 || right_clock.min_c > duration)
            right_clock.min_c = duration;
        if (right_clock.max_c < duration)
            right_clock.max_c = duration;
        // printed_p2p[pc_level][r_right] = right_clock;
        // an ordinary send may be over before the receive is posted (eager): whether it waited is not known
        if (left.is_sync) {
            left.peer_entered = right.ph.tsc_time.mpi.in;
            left.stat = &left_clock;
        }
        right.peer_entered = left.ph.tsc_time.mpi.in;
        right.stat = &right_clock;
        for (MAT_P2P_Record *record : {&left, &right}) {
            if (record->request == 0)
                record->wait = std::make_shared<PEAT_Late_Call>(record->rank, record->pc_level, peat_ids_nested(record->ph.ids), record->ph.tsc_time.mpi);
            count_wait(*record);
        }
    }

    {
        if (left.comm != right.comm) {
            fprintf(stderr, "p2p. Ranks:%d,%d ids:%lld (%lld) => (%lld),%lld\n", left.rank, right.rank,
                left.ph.ids[0],
                left.size, right.size,
                right.ph.ids[0]);
            peat_throw_error("Communicators mismatch\n");
        }
        if (left.tag != right.tag) {
            fprintf(stderr, "p2p. Ranks:%d,%d ids:%lld (%lld) => (%lld) %lld\n", left.rank, right.rank,
                    left.ph.ids[0],
                    left.size, right.size,
                    right.ph.ids[0]);
            peat_throw_error("Tags mismatch\n");
        }
        // a nonblocking/persistent receive not completed yet still has the posted count as its size, not the received one
        const PEAT_Bool right_size_final = right.request == 0 || right.completed;
        if (left.size != right.size && right_size_final) {
            fprintf(stderr, "p2p. Ranks:%d,%d ids:%lld (%lld) => (%lld) %lld\n", left.rank, right.rank,
                    left.ph.ids[0],
                    left.size, right.size,
                    right.ph.ids[0]);
            peat_warning("Sizes mismatch\n");
        }
        if (left.ph.func_id == right.ph.func_id && !global_func_id.check_property(right.ph.func_id, PEAT_PROP_DATA_TXRX) && !global_func_id.check_property(right.ph.func_id, PEAT_PROP_PERSISTENT_REQUEST_START)) {
            peat_throw_error("Same functions used for send and receive\n");
        }
    }
#endif
}

void P2PAL::print_Local(const Tractor_Event &event)
{
    if (skip_locals)
        return;
#ifdef MAT_PROCESS_MPI_OUTPUT
    if (event.func_class == PEAT_PROP_CLASS_OMPT) { // the union holds OMPT, not landbuf
        output_MPI->printf(event.rank, "%s:%d:%d:%lld:%lld:%lld\n", global_func_id.name_by_idx(event.func_id),
                           event.OMPT.kind, event.OMPT.endpoint, event.OMPT.task_data, event.OMPT.parallel_data, event.OMPT.addr_id);
    } else if (peat_is_llama_func_id(event.func_id)) {
        event.write_params_line(output_MPI);
    } else if (event.landbuf.buf_size >= 0 || event.landbuf.buf_count >= 0) {
        output_MPI->printf(event.rank, "%s:%lld:%lld\n", global_func_id.name_by_idx(event.func_id), (long long)event.landbuf.buf_count, (long long)event.landbuf.buf_size);
    } else {
        output_MPI->printf(event.rank, "%s%s\n", global_func_id.name_by_idx(event.func_id), event.function_fields.c_str());
    }
    event.write_trace_line(output_MPI);
#endif
}

PEAT_Bool P2PAL::match_peer(matching_event_type &queues, std::list<MAT_P2P_Record *>::iterator &ret_it, const MAT_P2P_Record &input_record) const
{
    const PEAT_MPI_Comm comm = input_record.comm;
    const PEAT_Rank peer_rank = input_record.peer_rank;
    const PEAT_Rank rank = input_record.rank;
    const PEAT_MPI_Tag tag = input_record.tag;
    const PEAT_MPI_Message message = input_record.message;
    const PEAT_MPI_Request req = input_record.request;
    if (req > 0 && (!input_record.is_send || awaits_completion(input_record))) {
        return false;
    }

    if (peer_rank == comm_store->get_MPI_PROC_NULL()) {
        return false;
    }
    if (peer_rank == comm_store->get_MPI_ANY_SOURCE()) {
        assert(0);
        return false;
    }
    if (tag == comm_store->get_MPI_ANY_TAG()) {
        assert(0);
        return false;
    }
    if (queues.empty()) {
        return false;
    }
    P2P_Event_Key key(tag, rank, message, comm, P2P_Event_Key::is_internal(input_record));

    std::list<MAT_P2P_Record *> &queue = queues[peer_rank][key];
    if (!queue.empty()) {
        std::list<MAT_P2P_Record *>::iterator it = queues[peer_rank][key].begin();
        if (it != queues[peer_rank][key].end()) {
            if (awaits_completion(**it))
                return false;
            // sanity check
            ret_it = it;
            if ((*ret_it)->comm == comm && (*ret_it)->rank == peer_rank && (*ret_it)->tag == tag && (*ret_it)->peer_rank == rank) {
                assert(!(*ret_it)->peer_assigned);
                return true;
            } else {
                assert(0);
                return false;
            }
        }
    }
    return false;
}


PEAT_Bool P2PAL::update_request(const PEAT_Rank rank, const Request_Store_Record_Type type, const PEAT_MPI_Tag tag, const PEAT_Rank source, const PEAT_Message_Size size, PEAT_MPI_Request request, const Phase &phase, const std::shared_ptr<PEAT_Late_Call> &wait, PEAT_Bool is_remote)
{
	MAT_P2P_Record* record = NULL;
    MAT_Request_Store_Record ret_it;
    if (request > 0) {
		if (req_store->find_request(rank, request, type, &ret_it, true)) { //find and delete the request from the store, as it's being completed
            record = static_cast<MAT_P2P_Record*>(ret_it.record);
        }   
    }

    if (record) {
        if (record->peer_rank == comm_store->get_MPI_PROC_NULL()) {
            assert(0);
            return true;
        }
        if (size == PEAT_SIZE_CANCELLED && withdraw_request(rank, record, is_remote))
            return true;
        const PEAT_Bool was_wildcard = unresolved_wildcard(*record);
        { // a record in the matching queues can be paired by its peer's thread meanwhile; a held wildcard receive can't
        Rank_Guard guard(*this, was_wildcard ? PEAT_ERROR_INVALID_PARAM : rank, was_wildcard ? PEAT_ERROR_INVALID_PARAM : record->peer_rank);
        if (!record->is_send) {
            if (record->tag == comm_store->get_MPI_ANY_TAG()) { // any tag
                record->tag = tag;
            } else {
                if (record->tag != tag) {
                    //                                        cerr << "Tags mismatch: " << it->tag << ":" << tag << " ignored." << endl;
                }
            }
            if (record->peer_rank == comm_store->get_MPI_ANY_SOURCE()) { // any source
                record->peer_rank = source;                             // comm_store->get_rank_from_comm(it->comm, rank, source, it->ph[1].tsc_u_time.func.in);
            } else {
                if (record->peer_rank != source) {
                    //                                        cerr << "Ranks mismatch " << it->peer_rank << ":" << source << " ignored." << endl;
                }
            }
            if (size >= 0)
                record->size = size;
        }
        record->completed = true;
        if (!record->is_send || record->is_sync)
            record->wait = wait;
        count_wait(*record);
        request_func_store->print_req_bind(rank, request, record->ph, phase, is_remote);
        }
        if (was_wildcard) // resolved now: it and the receives held behind it may enter the matching queues
            release_receives(rank, record->comm);
        if (comm_store->cancelling_ranks.count(rank)) { // its peers have waited for it
            Rank_Guard guard(*this, rank, record->peer_rank);
            match_waiting(*record);
            return true;
        }

        Rank_Guard guard(*this, rank, record->peer_rank);
        PEAT_Num queue_type = record->is_send ? qt_send : qt_recv;
        PEAT_Num peer_queue_type = record->is_send ? qt_recv : qt_send;
        P2P_Event_Key key(*record);
        std::list<MAT_P2P_Record *>::iterator req_it = matching_queues[queue_type][rank][key].begin();
        std::list<MAT_P2P_Record *>::iterator peer_it;
        if (req_it != matching_queues[queue_type][rank][key].end()) {
            if (match_peer(matching_queues[peer_queue_type], peer_it, **req_it)) {
                if ((*req_it)->is_send)
                    bind_pair(req_it, peer_it);
                else
                    bind_pair(peer_it, req_it);
            }
        }
        return true;
    }
    return false;
}

/* Why receives are held back. Rank 0 receives two messages of rank 1:
 *     rank 0                                      rank 1
 *     MPI_Irecv(a, MPI_ANY_SOURCE, tag 7, &q0);   MPI_Send(m1, to 0, tag 7);
 *     MPI_Irecv(b, source 1,       tag 7, &q1);   MPI_Send(m2, to 0, tag 7);
 *     MPI_Wait(&q1);
 *     MPI_Wait(&q0);
 * MPI matches in posting order: a gets m1, b gets m2. But mat learns that a came from rank 1 only at the last line. If b
 * entered the matching queue when it was posted, it would be the first receive from rank 1 there and take m1, and a would be
 * left with the wrong message or with none. So b waits behind a, although its own source and tag are known and it completes
 * earlier. MPI_Wait(&q0) resolves a, and release_receives() lets both in, in posting order: a - m1, b - m2.
 * If a turns out to come from rank 2, b still has to wait: until then nobody knows whether m1 is for it.
 * With a, b, c, d posted and a, c wildcard ones, resolving a releases a and b; c and d go on waiting for c.
 * Only receives of the same rank on the same communicator wait, blocking ones too: another communicator is another queue.
 * A wildcard receive freed before it completed never resolves: drop_wildcard_barrier() takes it out of the way.
 * Tried by wildcard_order() of tests/parallel/traffic_test.c.
 * false: nothing to wait for, the caller puts the receive into the matching queue itself. */
PEAT_Bool P2PAL::hold_receive(const PEAT_Rank rank, MAT_P2P_Record *record)
{
    std::map<PEAT_MPI_Comm, std::list<MAT_P2P_Record *>> &rank_held = held_receives[rank];
    std::map<PEAT_MPI_Comm, std::list<MAT_P2P_Record *>>::iterator held = rank_held.find(record->comm);
    if (held == rank_held.end()) {
        if (!unresolved_wildcard(*record))
            return false;
        held = rank_held.insert(std::make_pair(record->comm, std::list<MAT_P2P_Record *>())).first;
    }
    held->second.push_back(record);
    return true;
}
void P2PAL::release_receives(const PEAT_Rank rank, const PEAT_MPI_Comm comm)
{
    std::map<PEAT_MPI_Comm, std::list<MAT_P2P_Record *>>::iterator held = held_receives[rank].find(comm);
    if (held == held_receives[rank].end())
        return;
    while (!held->second.empty() && !unresolved_wildcard(*held->second.front())) {
        MAT_P2P_Record *record = held->second.front();
        held->second.pop_front();
        Rank_Guard guard(*this, rank, record->peer_rank); // this rank's queue and the sender's
        matching_queues[qt_recv][rank][P2P_Event_Key(*record)].push_back(record);
        match_waiting_sends(rank, *record);
    }
    if (held->second.empty())
        held_receives[rank].erase(held);
}
void P2PAL::release_all_receives()
{
    for (PEAT_Rank rank = 0; rank < static_cast<PEAT_Rank>(held_receives.size()); rank++) {
        for (std::map<PEAT_MPI_Comm, std::list<MAT_P2P_Record *>>::iterator held = held_receives[rank].begin(); held != held_receives[rank].end(); ++held) {
            for (std::list<MAT_P2P_Record *>::iterator it = held->second.begin(); it != held->second.end(); ++it)
                matching_queues[qt_recv][rank][P2P_Event_Key(**it)].push_back(*it);
        }
        held_receives[rank].clear();
    }
}
void P2PAL::drop_wildcard_barrier(const PEAT_Rank rank, MAT_P2P_Record *record)
{
    if (record->is_send || rank < 0 || rank >= static_cast<PEAT_Rank>(held_receives.size()))
        return;
    std::map<PEAT_MPI_Comm, std::list<MAT_P2P_Record *>>::iterator held = held_receives[rank].find(record->comm);
    if (held == held_receives[rank].end() || !unresolved_wildcard(*record))
        return;
    for (std::list<MAT_P2P_Record *>::iterator it = held->second.begin(); it != held->second.end(); ++it) {
        if (*it == record) {
            // it never resolves: it goes where it was before wildcards were held (unpaired at the end, as then)
            held->second.erase(it);
            {
                Rank_Guard guard(*this, rank);
                matching_queues[qt_recv][rank][P2P_Event_Key(*record)].push_back(record);
            }
            release_receives(rank, record->comm);
            return;
        }
    }
}
void P2PAL::cancel_request(const PEAT_Rank rank, const PEAT_MPI_Request request, const Phase &cancel)
{
    MAT_Request_Store_Record found;
    if (req_store->find_request(rank, request, REQUEST_TYPE_USER_P2P, &found, false))
        static_cast<MAT_P2P_Record *>(found.record)->cancel_ids = cancel.ids;
}
PEAT_Bool P2PAL::withdraw_request(const PEAT_Rank rank, MAT_P2P_Record *record, PEAT_Bool is_remote)
{
    if (record->cancel_ids.empty())
        return false;
    PEAT_Bool was_held = false;
    std::map<PEAT_MPI_Comm, std::list<MAT_P2P_Record *>>::iterator held = held_receives[rank].find(record->comm);
    if (!record->is_send && held != held_receives[rank].end()) {
        const size_t before = held->second.size();
        held->second.remove(record);
        was_held = held->second.size() != before;
    }
    if (!was_held) {
        Rank_Guard guard(*this, rank, record->peer_rank);
        if (record->peer_assigned)
            return false;
        matching_queues[record->is_send ? qt_send : qt_recv][rank][P2P_Event_Key(*record)].remove(record);
    }
    Phase cancel(record->ph);
    cancel.func_id = MPI_CANCEL_ID;
    cancel.ids = record->cancel_ids;
    cancel.init_ids.clear();
    request_func_store->print_req_bind(rank, record->request, record->ph, cancel, is_remote);
    const MAT_P2P_Record envelope(*record);
    delete record;
    if (was_held) { // the receives behind it may be free now
        release_receives(rank, envelope.comm);
        return true;
    }
    Rank_Guard guard(*this, rank, envelope.peer_rank);
    match_waiting(envelope);
    return true;
}
void P2PAL::withdraw_cancelled()
{
    for (std::set<PEAT_Rank>::const_iterator r = comm_store->cancelling_ranks.begin(); r != comm_store->cancelling_ranks.end(); ++r) {
        if (*r >= static_cast<PEAT_Rank>(held_receives.size()))
            continue;
        std::vector<MAT_P2P_Record *> cancelled;
        for (std::map<PEAT_MPI_Comm, std::list<MAT_P2P_Record *>>::iterator held = held_receives[*r].begin(); held != held_receives[*r].end(); ++held) {
            for (std::list<MAT_P2P_Record *>::iterator it = held->second.begin(); it != held->second.end(); ++it) {
                if (!(*it)->cancel_ids.empty() && !(*it)->completed)
                    cancelled.push_back(*it);
            }
        }
        const PEAT_Num queues[] = {qt_send, qt_recv};
        for (int i = 0; i < 2; i++) {
            std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>> &rank_queues = matching_queues[queues[i]][*r];
            for (std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>>::iterator q = rank_queues.begin(); q != rank_queues.end(); ++q) {
                for (std::list<MAT_P2P_Record *>::iterator it = q->second.begin(); it != q->second.end(); ++it) {
                    if (!(*it)->cancel_ids.empty() && !(*it)->completed)
                        cancelled.push_back(*it);
                }
            }
        }
        for (std::vector<MAT_P2P_Record *>::iterator it = cancelled.begin(); it != cancelled.end(); ++it) {
            MAT_Request_Store_Record found;
            req_store->remove_request(*r, (*it)->request, REQUEST_TYPE_USER_P2P, &found);
            withdraw_request(*r, *it, false);
        }
    }
}
void P2PAL::match_waiting(const MAT_P2P_Record &record)
{
    if (!record.is_send) {
        match_waiting_sends(record.rank, record);
        return;
    }
    MAT_P2P_Record recv(record); // the envelope as its receiver has it
    recv.peer_rank = record.rank;
    match_waiting_sends(record.peer_rank, recv);
}
/* recv has just entered the matching queues: pair the sends waiting for its envelope (any message handle) in order.
   Its envelope is copied first: pairing deletes the records without a request, recv possibly among them. */
void P2PAL::match_waiting_sends(const PEAT_Rank recv_rank, const MAT_P2P_Record &recv)
{
    const PEAT_Rank send_rank = recv.peer_rank;
    const PEAT_MPI_Tag tag = recv.tag;
    const PEAT_MPI_Comm comm = recv.comm;
    const PEAT_Bool internal = P2P_Event_Key::is_internal(recv);
    if (send_rank < 0 || send_rank >= static_cast<PEAT_Rank>(matching_queues[qt_send].size()))
        return;
    std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>> &sends = matching_queues[qt_send][send_rank];
    // the queues of an envelope lie side by side (P2P_Event_Key::operator<), one for each message handle
    const P2P_Event_Key first(tag, recv_rank, std::numeric_limits<PEAT_MPI_Message>::min(), comm, false);
    for (std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>>::iterator q = sends.lower_bound(first); q != sends.end(); ++q) {
        if (q->first.tag != tag || q->first.peer != recv_rank || q->first.comm != comm)
            break;
        if (q->first.internal != internal)
            continue;
        std::list<MAT_P2P_Record *>::iterator recv_it;
        while (!q->second.empty() && match_peer(matching_queues[qt_recv], recv_it, *q->second.front()))
            bind_pair(q->second.begin(), recv_it);
    }
}
void P2PAL::bind_pair(std::list<MAT_P2P_Record *>::iterator send_it, std::list<MAT_P2P_Record *>::iterator recv_it)
{
    MAT_P2P_Record *lP = *send_it;
    MAT_P2P_Record *rP = *recv_it;
    P2P_Event_Key send_key(*lP), recv_key(*rP);
    lP->peer_assigned = rP->peer_assigned = true;
    print_bind(*lP, *rP);
    bind_probes(*lP, *rP);
    matching_queues[qt_send][lP->rank][send_key].erase(send_it);
    matching_queues[qt_recv][rP->rank][recv_key].erase(recv_it);
    if (lP->request == 0)
        delete lP;
    if (rP->request == 0)
        delete rP;
}

void P2PAL::bind_probes(const MAT_P2P_Record &send, const MAT_P2P_Record &recv)
{
    // called under the pair's locks (bind_pair): the receiving rank's probes are guarded by its lock
    if (recv.rank < 0 || recv.rank >= static_cast<PEAT_Rank>(waiting_probes.size()) || P2P_Event_Key::is_internal(recv))
        return; // the application probes its own messages only
    std::list<MAT_Probe_Record> &probes = waiting_probes[recv.rank];
    for (std::list<MAT_Probe_Record>::iterator it = probes.begin(); it != probes.end();) {
        // envelope of the message: the sender, its tag, the receiver's communicator; posted before the receive
        if (it->peer == send.rank && it->tag == send.tag && it->comm == recv.comm && it->ids < recv.ph.ids) {
            output_bind->printf(recv.rank, "%d:%s:%s:%s:%s\n", PEAT_RT_Bind_Probe,
                                global_func_id.name_by_idx(it->func_id), peat_bind_ids_string(it->ids).c_str(),
                                global_func_id.name_by_idx(recv.ph.func_id), peat_bind_ids_string(recv.ph.ids, recv.ph.init_ids).c_str());
            it = probes.erase(it);
        } else {
            ++it;
        }
    }
}

PEAT_Bool P2PAL::empty() const
{
#if 0
    for(PEAT_Num i = qt_send; i < qt_size; ++i){
        if(!p2pal_queues[i].empty()) {
            for(queues_type::const_iterator it = p2pal_queues[i].begin(); it != p2pal_queues[i].end(); ++it) {
                if(!it->second.empty()) {
                    return false;
                }
            }
        }
    }
    return true;
#else
    return false;
#endif
}

PEAT_Bool P2PAL::add_pers_req_start(const PEAT_Rank rank, PEAT_MPI_Func_ID init_func_id, MAT_P2P_Record *record)
{
    if (record->peer_rank == comm_store->get_MPI_PROC_NULL()) {
        return false;
    }
    P2P_Event_Key key(*record);
    if (global_func_id.check_property(init_func_id, PEAT_PROP_DATA_RX)) {
        if (!hold_receive(rank, record)) {
            Rank_Guard guard(*this, rank);
            matching_queues[qt_recv][rank][key].push_back(record);
        }
    } else if (global_func_id.check_property(init_func_id, PEAT_PROP_DATA_TX)) {
        Rank_Guard guard(*this, rank);
        matching_queues[qt_send][rank][key].push_back(record);
    } else {
        peat_print(stderr, "Weird persistent request.\n");
        return false;
    }
    MAT_Request_Store_Record tmp;
	tmp.request_type = REQUEST_TYPE_USER_P2P;
	tmp.record = record;
	req_store->add_request(rank, record->request, &tmp);
    return true;
}
void P2PAL::parse_P2PTx(PEAT_Rank rank, const Tractor_Event &event, PEAT_Bool print_out)
{
    assert(ptp);
    assert(comm_store);
    const PEAT_MPI_Comm comm = !global_func_id.check_property(event.func_id, PEAT_PROP_COMM) ? PEAT_MPI_Comm(2) : event.P2P.comm;
    if (print_out)
        ptp->add_rank_MPI(rank, event.tsc_time.func.out - event.tsc_time.func.in);
    if (event.P2P.peer != comm_store->get_MPI_PROC_NULL()) {
        MAT_P2P_Record *record = new (MAT_P2P_Record);
        record->pc_level = event.PControl.ctl;
        record->comm = comm;
        record->rank = rank;
        record->peer_rank = event.P2P.peer;
        record->tag = event.P2P.tag;
        record->size = event.P2P.transfered_bytes;
        record->is_send = true;
        record->is_sync = global_func_id.check_property(event.func_id, PEAT_PROP_DATA_SYNC);
        if (event.P2P.request) {
            record->request = event.P2P.request;
        }
        record->ph = event;
        if (print_out)
            print_func(event);
        if (global_func_id.check_property(event.func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT)) { // add persistent request to queue and finish
            MAT_Request_Store_Record tmp;
            tmp.request_type = REQUEST_TYPE_PERSISTENT;
			tmp.record = record;
			req_store->add_request(rank, record->request, &tmp);
            return;
        }
        if(record->request) {
            MAT_Request_Store_Record tmp;
            tmp.request_type = global_func_id.check_property(event.func_id, PEAT_PROP_MPI_INTERNAL) ? REQUEST_TYPE_INTERNAL : REQUEST_TYPE_USER_P2P;
            tmp.record = record;
            req_store->add_request(rank, record->request, &tmp);
        }
        Rank_Guard guard(*this, rank, record->peer_rank); // this rank's queue and the receiver's
        P2P_Event_Key key(*record);
        matching_queues[qt_send][rank][key].push_back(record);
        std::list<MAT_P2P_Record *>::iterator matching_rec_it;
        std::list<MAT_P2P_Record *>::iterator record_it = matching_queues[qt_send][rank][key].begin();
        if (record_it != matching_queues[qt_send][rank][key].end()) {
            if (match_peer(matching_queues[qt_recv], matching_rec_it, **record_it)) {
                bind_pair(record_it, matching_rec_it);
            }
        }
    } else {
        if (print_out)
            print_func(event);
#ifdef PEAT_MPI
        if (event.P2P.request > 0) {
            if (global_func_id.check_property(event.func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT)) {
                if (req_store->thrown_away_pers_requests[rank].find(event.P2P.request) != req_store->thrown_away_pers_requests[rank].end()) {
                    peat_print(stderr, "Persistent request {:x} conflict.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
                };
                req_store->thrown_away_pers_requests[rank].insert(event.P2P.request);
                peat_print(stderr, "Invalid persistent request {:x} thrown away.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
            } else {
                if (req_store->thrown_away_requests[rank].find(event.P2P.request) != req_store->thrown_away_requests[rank].end()) {
                    peat_print(stderr, "Request {:x} conflict.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
                }
                req_store->thrown_away_requests[rank].insert(event.P2P.request);
                peat_print(stderr, "Invalid request {:x} thrown away.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
            }
        }
#endif
    }
}
void P2PAL::parse_P2PRx(PEAT_Rank rank, const Tractor_Event &event, PEAT_Bool increase_MPI)
{
    assert(ptp);
    assert(comm_store);
    PEAT_MPI_Comm comm = !global_func_id.check_property(event.func_id, PEAT_PROP_COMM) ? 2 : event.P2P.comm;
    if (increase_MPI)
        ptp->add_rank_MPI(rank, event.tsc_time.func.out - event.tsc_time.func.in);
    PEAT_MPI_Tag tag = event.P2P.tag;
    PEAT_Rank peer = event.P2P.peer;
	PEAT_Message_Size bytes = event.P2P.transfered_bytes;
    PEAT_Bool message_known = true;
    if (global_func_id.check_property(event.func_id, PEAT_PROP_MESSAGE)) {
        /* restore matching information from message*/
        const std::map<PEAT_MPI_Message, MAT_MPI_Translation_Message> &messages = matching_messages[rank];
        const std::map<PEAT_MPI_Message, MAT_MPI_Translation_Message>::const_iterator message = messages.find(event.P2P.message);
        if (message == messages.end()) {
            message_known = false;
            if (unknown_messages[rank]++ == 0)
                peat_print(stderr, "Warning: rank {}: {} ({}) receives a message whose MPI_Mprobe or MPI_Improbe the trace does not have (excluded from tracing?); such receives are not bound to their sends\n",
                           rank, global_func_id.name_by_idx(event.func_id), peat_ids_string(event.ids));
            peer = PEAT_ERROR_INVALID_PARAM;
        } else {
            tag = message->second.tag;
            peer = message->second.peer;
            comm = message->second.comm;
            bytes = message->second.bytes;
        }
    }
    if (peer != comm_store->get_MPI_PROC_NULL()) {
        MAT_P2P_Record *record = new (MAT_P2P_Record);
        record->pc_level = event.PControl.ctl;
        record->comm = comm;
        record->rank = rank;
        record->peer_rank = peer;
        record->tag = tag;
        record->size = bytes;
        record->is_send = false;
        if (event.P2P.request) {
            record->request = event.P2P.request;
        }
        record->ph = event;
        print_func(event);
        if(global_func_id.check_property(event.func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT)) { // add persistent request to queue and finish
            MAT_Request_Store_Record tmp;
            tmp.request_type = REQUEST_TYPE_PERSISTENT;
            tmp.record = record;
            req_store->add_request(rank, record->request, &tmp);
            return;
        }
        if(record->request) {
            MAT_Request_Store_Record tmp;
            tmp.request_type = global_func_id.check_property(event.func_id, PEAT_PROP_MPI_INTERNAL) ? REQUEST_TYPE_INTERNAL : REQUEST_TYPE_USER_P2P;
            tmp.record = record;
            req_store->add_request(rank, record->request, &tmp);
        }
        if (!message_known) { // sender, tag and communicator are not known: only its completion can be bound
            if (!record->request)
                delete record;
            return;
        }
        if (hold_receive(rank, record))
            return;

        Rank_Guard guard(*this, rank, record->peer_rank); // this rank's queue and the sender's
        P2P_Event_Key key(*record);
        matching_queues[qt_recv][rank][key].push_back(record);
        std::list<MAT_P2P_Record *>::iterator record_it = matching_queues[qt_recv][rank][key].begin();
        std::list<MAT_P2P_Record *>::iterator matching_rec_it;

        if (record_it != matching_queues[qt_recv][rank][key].end()) {
            if (match_peer(matching_queues[qt_send], matching_rec_it, **record_it)) {
                bind_pair(matching_rec_it, record_it);
            }
        }
    } else {
        print_func(event);
#if 0//def PEAT_MPI
        if (event.P2P.request > 0) {
            if (global_func_id.check_property(event.func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT)) {
                if (req_store->thrown_away_pers_requests[rank].find(event.P2P.request) != req_store->thrown_away_pers_requests[rank].end()) {
                    peat_print(stderr, "Persistent request {:x} conflict.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
                };
                req_store->thrown_away_pers_requests[rank].insert(event.P2P.request);
                peat_print(stderr, "Invalid persistent request {:x} thrown away.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
            }
            else {
                if (req_store->thrown_away_requests[rank].find(event.P2P.request) != req_store->thrown_away_requests[rank].end()) {
                    peat_print(stderr, "Request {:x} conflict.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
                }
                req_store->thrown_away_requests[rank].insert(event.P2P.request);
                peat_print(stderr, "Invalid request {:x} thrown away.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
            }
        }
#endif
    }
}

void P2PAL::parse_Local(PEAT_Rank rank, const Tractor_Event &event)
{
    assert(ptp);
    assert(comm_store);
    if (!is_omp(event.func_class))
        ptp->add_rank_MPI(rank, event.tsc_time.func.out - event.tsc_time.func.in);
#if 0
    const PEAT_MPI_Comm comm = 0;// !global_func_id.prop_by_idx(event.func_id, PEAT_PROP_COMM) ? PEAT_MPI_Comm(Communicators::rc_mpi_comm_world) : comm_store->get_uniq_comm(event.Local.comm, rank, event.tsc_time.func.in);
    MAT_P2P_Record record;
    record.pc_level = ctl;
    record.comm = comm;
    record.rank = rank;
    record.size = 0;
    record.peer_rank = PEAT_ERROR_INVALID_PARAM;
    record.tag = PEAT_ERROR_INVALID_PARAM;
    Phase lPh;
    lPh.func_id = event.func_id;
    lPh.tid= event.tid;
    lPh.tsc_time = event.tsc_time;
    lPh.tsc_u_time = event.tsc_u_time;
    lPh.addr = event.addr;
    lPh.eaddr = event.eaddr;
    lPh.uniq_id = event.uniq_id;
    record.ph[0] = record.ph[1] = record.ph[2] = lPh;
#endif
    print_Local(event); // Record event to "local" file.
}

void P2PAL::parse_P2PPb(PEAT_Rank rank, const Tractor_Event &event)
{
    assert(ptp);
    assert(comm_store);
    ptp->add_rank_MPI(rank, event.tsc_time.func.out - event.tsc_time.func.in);
    /* Add message matching scheme*/
    if (global_func_id.check_property(event.func_id, PEAT_PROP_MESSAGE)) {
        matching_messages[event.rank][event.P2P.message] = MAT_MPI_Translation_Message(event.P2P.tag, event.P2P.peer, event.P2P.comm, event.P2P.transfered_bytes);
	}   
    // the tractor writes a nonblocking probe's flag in the request field (a union): 0 - no message found, nothing to bind
    const PEAT_Bool nonblocking = event.func_id == MPI_IPROBE_ID || event.func_id == MPI_IMPROBE_ID;
    const PEAT_Bool found = !nonblocking || event.P2P.request != 0;
    // source and tag are the resolved ones (status) for a wildcard probe; one on MPI_PROC_NULL returns at once
    if (found && event.P2P.peer >= 0 && event.P2P.peer != comm_store->get_MPI_PROC_NULL() &&
        event.P2P.peer != comm_store->get_MPI_ANY_SOURCE() && event.P2P.tag != comm_store->get_MPI_ANY_TAG()) {
        MAT_Probe_Record probe;
        probe.comm = !global_func_id.check_property(event.func_id, PEAT_PROP_COMM) ? PEAT_MPI_Comm(2) : event.P2P.comm; // as parse_P2PRx
        probe.peer = event.P2P.peer;
        probe.tag = event.P2P.tag;
        probe.func_id = event.func_id;
        probe.ids = event.ids;
        Rank_Guard guard(*this, rank); // bind_pair of another thread may take this rank's probes
        waiting_probes[rank].push_back(probe);
    }
#if 0
    const PEAT_MPI_Comm comm = !global_func_id.check_property(event.func_id, PEAT_PROP_COMM) ? 2 : event.P2P.comm;
    MAT_MPI_Status flag = event.P2P.flag;
    MAT_P2P_Record record;
    record.pc_level = ctl;
    record.comm = comm;
    record.rank = rank;
    record.peer_rank = event.P2P.peer;//comm_store->get_rank_from_comm(comm, rank, event.P2P.peer, event.tsc_time.func.in);
    record.tag = event.P2P.tag;
    Phase ph_pb;
    ph_pb.func_id = event.func_id;
    ph_pb.tid = event.tid;
    ph_pb.tsc_time = event.tsc_time;
    ph_pb.tsc_u_time = event.tsc_u_time;
    ph_pb.tsc_u_time.func.in = event.tsc_time.func.in;
    ph_pb.tsc_u_time.func.out = event.tsc_time.func.out;
    ph_pb.addr = event.addr;
    ph_pb.eaddr = event.eaddr;
    ph_pb.uniq_id = event.uniq_id;
    record.ph[0] = record.ph[1] = record.ph[2] = ph_pb;
#endif
    print_func(event);
}

#ifdef PEAT_MPI
void P2PAL::send_P2PTx(PEAT_Rank rank, const Tractor_Event &event)
{
    ptp->add_rank_MPI(rank, event.tsc_time.func.out - event.tsc_time.func.in);
    if (event.P2P.peer == comm_store->get_MPI_PROC_NULL()) {
        print_func(event);
        // parse_Local(rank, event);
        if (event.P2P.request > 0) {
            if (global_func_id.check_property(event.func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT)) {
                if (req_store->thrown_away_pers_requests[rank].find(event.P2P.request) != req_store->thrown_away_pers_requests[rank].end()) {
                    peat_print(stderr, "Persistent request {:x} conflict.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
                };
                req_store->thrown_away_pers_requests[rank].insert(event.P2P.request);
                peat_print(stderr, "Invalid persistent request {:x} thrown away.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
            } else {
                if (req_store->thrown_away_requests[rank].find(event.P2P.request) != req_store->thrown_away_requests[rank].end()) {
                    peat_print(stderr, "Request conflict {:x} conflict.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
                }
                req_store->thrown_away_requests[rank].insert(event.P2P.request);
                peat_print(stderr, "Invalid request {:x} thrown away.Rank: {}. ids: {}\n", (unsigned long long)event.P2P.request, rank, peat_ids_string(event.ids));
            }
        }
        return;
    }
    assert(event.P2P.peer >= 0);
    // const PEAT_MPI_Comm comm = !global_func_id.check_property(event.func_id, PEAT_PROP_COMM) ? 2 : event.P2P.comm;
    PEAT_Rank peer = event.P2P.peer; // comm_store->get_rank_from_comm(comm, rank, event.P2P.peer, event.tsc_in);
    PEAT_Rank mat_peer = whole_ranks[peer];
    print_func(event);
#ifdef USE_LOCAL_PARSE
    if (mat_peer == my_rank) {
        parse_P2PTx(rank, event, false);
        return;
    }
#endif
    MAT_Request_Record record;
    record.peer = peer;
    record.ids = event.ids;

    if (event.P2P.request > 0) {
        record.request = event.P2P.request;
        if (global_func_id.check_property(event.func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT)) {
            req_store->flown_away_pers_requests[rank][record.request] = record;
        } else {
            if(global_func_id.check_property(event.func_id, PEAT_PROP_MPI_INTERNAL))
                req_store->flown_away_internal_requests[rank][record.request] = record;
            else
                req_store->flown_away_user_requests[rank][record.request].push_back(record);
        }
    }
    PEAT_Event_Delivery delivery;
    PEAT_Signed_Num size = (PEAT_Signed_Num)event.pack_size();
    delivery.buffer = (char *)peat_malloc_aligned(size);
    delivery.receiver = mat_peer;
    delivery.func = event.func_id;
    event.pack(delivery.buffer);
    MPI_Isend(delivery.buffer, size, MPI_CHAR, mat_peer, TRACTOR_P2P_EVENT_TAG, mat_compute_comm, &delivery.request);
    active_deliveries->push_back(delivery);
}

PEAT_Num P2PAL::check_completions()
{
    if (!active_deliveries->empty()) {
        for (std::list<PEAT_Event_Delivery>::iterator it = active_deliveries->begin(); it != active_deliveries->end();) {
            MPI_Status status;
            int flag = 0;
            MPI_Test(&it->request, &flag, &status);
            if (flag > 0) { // request completed
                assert(it->request == MPI_REQUEST_NULL);
                peat_free(it->buffer);
                it = active_deliveries->erase(it);
                continue;
            }
            ++it;
        }
        return active_deliveries->size();
    }
    return 0;
}
void P2PAL::process_remote_event(PEAT_Signed_Num size, PEAT_Rank src)
{
#if defined(_WIN32) && !defined(__MINGW32__)
    char *buffer = (char *)_malloca(size);
#else
    std::vector<char> buffer_store(static_cast<size_t>(size));
    char *buffer = buffer_store.data();
#endif
    MPI_Status status;
    MPI_Recv(buffer, size, MPI_CHAR, src, TRACTOR_P2P_EVENT_TAG, mat_compute_comm, &status);
    Tractor_Event temp_event;
    temp_event.unpack(buffer);
    parse_P2PTx(temp_event.rank, temp_event, false);
    // fprintf(stdout, "Rank %d: Received p2p (%lld,%d,%llx) from rank %d\n", my_rank, temp_event.ids[0], temp_event.P2P.peer, temp_event.P2P.request, temp_event.rank);
}
#endif

void P2PAL::process_unbound_events(PEAT_Rank /*my_rank*/)
{
    withdraw_cancelled();
    end_of_trace = true;
    release_all_receives();
    for (matching_event_type::iterator rank_it = matching_queues[qt_send].begin(); rank_it != matching_queues[qt_send].end(); ++rank_it) {
        for (std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>>::iterator send_it = rank_it->begin(); send_it != rank_it->end(); ++send_it) {
            for (std::list<MAT_P2P_Record *>::iterator event_it = send_it->second.begin(); event_it != send_it->second.end();) {
                std::list<MAT_P2P_Record *>::iterator matching_rec_it;
                if (match_peer(matching_queues[qt_recv], matching_rec_it, **event_it)) {
                    std::list<MAT_P2P_Record *>::iterator next = std::next(event_it);
                    bind_pair(event_it, matching_rec_it);
                    event_it = next;
                } else {
                    ++event_it; // reported by report_unpaired() (--check-trace)
                }
            }
        }
    }
    for (matching_event_type::iterator rank_it = matching_queues[qt_recv].begin(); rank_it != matching_queues[qt_recv].end(); ++rank_it) {
        for (std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>>::iterator recv_it = rank_it->begin(); recv_it != rank_it->end(); ++recv_it) {
            for (std::list<MAT_P2P_Record *>::iterator event_it = recv_it->second.begin(); event_it != recv_it->second.end();) {
                std::list<MAT_P2P_Record *>::iterator matching_rec_it;
                if (match_peer(matching_queues[qt_send], matching_rec_it, **event_it)) {
                    std::list<MAT_P2P_Record *>::iterator next = std::next(event_it);
                    bind_pair(matching_rec_it, event_it);
                    event_it = next;
                } else {
                    ++event_it; // reported by report_unpaired() (--check-trace)
                }
            }
        }
    }
}
void P2PAL::report_unpaired()
{
    const char *kind[] = {"send", "receive"};
    const PEAT_Num queue[] = {qt_send, qt_recv};
    for (int q = 0; q < 2; q++) {
        for (matching_event_type::iterator rank_it = matching_queues[queue[q]].begin(); rank_it != matching_queues[queue[q]].end(); ++rank_it) {
            for (std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>>::iterator key_it = rank_it->begin(); key_it != rank_it->end(); ++key_it) {
                for (std::list<MAT_P2P_Record *>::iterator event_it = key_it->second.begin(); event_it != key_it->second.end(); ++event_it) {
                    fprintf(stderr, "Warning: unpaired %s (peer %d, tag %d) ", kind[q], (*event_it)->peer_rank, static_cast<int>((*event_it)->tag));
                    print_func_err(**event_it);
                }
            }
        }
    }
}
#ifdef PEAT_MPI
PEAT_Signed_Num P2PAL::check_unbound_events()
{
    release_all_receives();
    int total_unpaired_events = 0;
    int hanged_events = 0;
    for (matching_event_type::iterator rank_it = matching_queues[qt_send].begin(); rank_it != matching_queues[qt_send].end(); ++rank_it) {
        for (std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>>::iterator send_it = rank_it->begin(); send_it != rank_it->end(); ++send_it) {
            for (std::list<MAT_P2P_Record *>::iterator event_it = send_it->second.begin(); event_it != send_it->second.end();) {
                std::list<MAT_P2P_Record *>::iterator matching_rec_it;

                if (match_peer(matching_queues[qt_recv], matching_rec_it, **event_it)) {
                    // a request still held indicates a hanged one (send/recv without wait/test)
                    hanged_events += ((*event_it)->request > 0) + ((*matching_rec_it)->request > 0);
                    std::list<MAT_P2P_Record *>::iterator next = std::next(event_it);
                    bind_pair(event_it, matching_rec_it);
                    event_it = next;
                } else {
                    // peat_warning("Unpaired Event Found\n");
                    // print_func_err(**event_it);
                    total_unpaired_events++;
                    ++event_it;
                }
            }
        }
    }
    for (matching_event_type::iterator rank_it = matching_queues[qt_recv].begin(); rank_it != matching_queues[qt_recv].end(); ++rank_it) {
        for (std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>>::iterator recv_it = rank_it->begin(); recv_it != rank_it->end(); ++recv_it) {
            for (std::list<MAT_P2P_Record *>::iterator event_it = recv_it->second.begin(); event_it != recv_it->second.end();) {
                std::list<MAT_P2P_Record *>::iterator matching_rec_it;
                if (match_peer(matching_queues[qt_send], matching_rec_it, **event_it)) {
                    hanged_events += ((*event_it)->request > 0) + ((*matching_rec_it)->request > 0);
                    std::list<MAT_P2P_Record *>::iterator next = std::next(event_it);
                    bind_pair(matching_rec_it, event_it);
                    event_it = next;
                } else {
                    // peat_warning("Unpaired Event Found\n");
                    // print_func_err(**event_it);
                    ++event_it;
                    total_unpaired_events++;
                }
            }
            // hanged_events += p2pal_queues[qt_hanged][rank_it->first].size();
        }
    }
    if (total_unpaired_events > 0)
        return total_unpaired_events;
    if (hanged_events > 0)
        return -1;
    return 0;
}
#endif

void P2PAL::print_sizes() const
{
    for (int q = 0; q < qt_size; q++) {
        printf("  %s queue:", q_name_s[q].c_str());
        PEAT_Bool is_empty = true;
        PEAT_Rank rank = 0;
        for (matching_event_type::const_iterator matching_queues_it = matching_queues[q].cbegin(); matching_queues_it != matching_queues[q].cend(); ++matching_queues_it, rank++) {
            size_t size = 0;
#ifdef PEAT_OMP
            if (rank < n_rank_locks)
                rank_locks[rank].lock();
#endif
            for (std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>>::const_iterator key_it = matching_queues_it->cbegin(); key_it != matching_queues_it->cend(); ++key_it) {
                size += key_it->second.size();
            }
#ifdef PEAT_OMP
            if (rank < n_rank_locks)
                rank_locks[rank].unlock();
#endif
            if (size > 0) {
                printf("%s rank %d: %zu", is_empty ? "" : ",", rank, size);
                is_empty = false;
            }
        }
        printf("%s\n", is_empty ? " empty" : "");
    }
}

std::string MAT_P2P_Record::to_string() const
{
    return peat_format("{{r{}({}),s{},t{},c{},oR{},{}}}", rank, peer_rank, size, tag, comm, request, ph.to_string());
}

std::string P2PAL::to_string() const
{
    std::string out = "P2PAL contains:\n";
    for (PEAT_Num i = qt_send; i < qt_size; ++i) {
        PEAT_Num records = 0;
        std::string queue;
        for (matching_event_type::const_iterator rank_it = matching_queues[i].begin(); rank_it != matching_queues[i].end(); ++rank_it) {
            for (std::map<P2P_Event_Key, std::list<MAT_P2P_Record *>>::const_iterator key_it = rank_it->begin(); key_it != rank_it->end(); ++key_it) {
                for (std::list<MAT_P2P_Record *>::const_iterator it = key_it->second.begin(); it != key_it->second.end(); ++it, ++records)
                    queue += (*it)->to_string() + "\n";
            }
        }
        out += peat_format("{} queue: {} records\n", q_name_s[i], records) + queue;
    }
    return out;
}
