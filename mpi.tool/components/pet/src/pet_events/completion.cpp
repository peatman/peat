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
#include <unordered_map>

#include "pet_core.h"
#include "stat.h"
#include "utils.h"
#include <list>

#ifdef PEAT_MPI
#include <mpi.h>
#endif
#define MIN_COMPLETION_TIME 3000

PEAT_Bool PET_Completion_Event::get_bounds()
{
    for (std::list<PET_Transport_Event>::const_iterator transport_event_it = transport_events.cbegin(); transport_event_it != transport_events.cend(); ++transport_event_it) {
        PEAT_Clock d2 = ut_time.mpi.out - transport_event_it->ut_time.mpi.out;
        if (d2 < 0)
            d2 = 0;
        if (t_time.pe.in <= 0) {
            PEAT_Clock d = transport_event_it->ut_time.mpi.in - ut_time.mpi.in;
            if (d < 0)
                d = 0;
            if (transport_event_it->func_id == MPI_INTERNAL_SHM_RECV_CELL_ID) {
                // only the cells found are recorded, not the polls before them: what is longer than the shortest time to a cell is waiting
                PEAT_Clock &shortest = get_rank()->shortest_wait.emplace(std::make_pair(func_id, input_request_num), d).first->second;
                shortest = __min__(shortest, d);
                d = shortest;
            }
            t_time.pe.in = t_time.func.in + d;
            e_time.pe.in = e_time.func.in + d;
        }
        t_time.pe.out = t_time.func.out - d2;
        e_time.pe.out = e_time.func.out - d2;
    }
#ifdef _DEBUG
    PEAT_Clock dur = e_time.pe.duration();
#endif
    return true;
}

PEAT_Bool PET_Completion_Event::override_children()
{
    if (!is_children_overridden) {
        for (std::vector<PET_Request>::iterator req_it = started.begin(); req_it != started.end(); ++req_it) {
            PET_Event *event = req_it->event;
            if (!event->is_written && event->host_event == NULL)
                return false;
        }

        // PEAT_Signed_Num index = 0;
        for (std::vector<PET_Request>::iterator req_it = started.begin(); req_it != started.end(); ++req_it) {
            PET_Event *event = req_it->event;
            if (event) {
                // PET_Request& pet_req = *req_it;
                // event->event_parts = 0;
                switch (event->get_event_type()) {
                case PET_EVENT_TYPE_TOR:
                case PET_EVENT_TYPE_TAR: // MPI_Isendrecv*
                case PET_EVENT_TYPE_COMM: // MPI_Comm_idup*
                case PET_EVENT_TYPE_COLLECTIVE: {
                    adopt_started(*req_it);
                    event->set_block(true);
                    event->clear_estimated();
                    event->ut_time = ut_time;
                    if (event->get_driver_event() == NULL) {
                        if (event->get_host_event() == NULL) {
                            get_core()->remove_entry(event); // standalone mpi_i_xxx
                        }
                    } else {
                        PET_Start_Event *start = static_cast<PET_Start_Event *>(event->get_driver_event());
                        start->remove_event(event);
                    }
                    event->set_driver_event(this);
                } break;
                default:
                    pet_throw_error(pet_core, this, NULL, "Unknown Function Type.\n");
                    break;
                }
            } else {
                pet_throw_error(pet_core, this, NULL, "Event not found.\n");
            }
        }
        is_children_overridden = true;
    }
    return is_children_overridden;
}

PET_Event *PET_Completion_Event::write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind)
{
    Completion_Entry entry(input_request_num, addr);
    if (global_func_id.check_property(func_id, PEAT_PROP_NON_DETERMINISTIC) && !get_core()->no_estimation() && !has_nested()) { // one with records of its own is never merged
        PET_Event *chain_locker = get_core()->get_lock(rank, entry);
        if (chain_locker == NULL) {
            return NULL;
        }
        if (chain_locker != this) {
            is_written = true;
            return NULL; // scheduled for discard
        }
    }
    write_function_head(gz_MPI);
    gz_MPI->printf(rank, ":%zu:%zu:%d", input_requests.size(), started.size(), flag);
    gz_MPI->printf(rank, ":%llx", (long long)(intptr_t)addr);
    for (size_t i = 0; i < input_requests.size(); i++) {
        gz_MPI->printf(rank, ":%llx", input_requests[i]);
    }
    // 4 - tuples(index, tag, source, transferred_bytes)
    for (std::vector<PET_Request>::const_iterator req_it = started.cbegin(); req_it != started.cend(); ++req_it) {
        gz_MPI->printf(rank, ":%d:%d:%d:%lld", (int)req_it->index,
                       req_it->tag,
                       req_it->src,
                       req_it->t_bytes);
    }
    gz_MPI->printf(rank, "\n");
    write_trace_line(gz_MPI);
    /*
    if (func_id == MPI_REQUEST_FREE_ID) {
        assert(0);//TODO: write handle
    }*/
    std::set<PET_Event *> done; // a handle used again may bring the same event twice
    for (const PET_Request &req : started) {
        if (req.event && req.event->get_completion() == this && req.event->get_mpi_request() > 0 && done.insert(req.event).second)
            req.event->write_completion_bind(gz_bind);
    }
    get_core()->get_imbalance().complete(*this, done);
    write_nested_records(gz_MPI, gz_bind); // trace order, nested records included
    return this;
}
PEAT_Bool PET_Completion_Event::bind_own()
{
    return PET_Event::bind_own();
}
PEAT_Bool PET_Completion_Event::self_discard()
{
    PEAT_Clock sub_t = e_time.func.duration();
    PET_Event *next_evt = get_next_event();
    if (next_evt) {
        if (next_evt->uc_length <= get_core()->get_blank()) {
            sub_t += next_evt->uc_length;
            next_evt->uc_length = uc_length;
        } else {
            next_evt->uc_length += uc_length;
        }
    }
    get_core()->update_active_event_chain(sub_t, this);
    get_core()->remove_entry(this);
    discarded = true;
    get_core()->event_processed++; // merged into the call completing the chain: never written, but done
    return true;
}
// the live requests of the chain: an inactive slot never had anything to complete
static std::vector<PEAT_Num> get_live_slots(const Completion_Chain *chain, const PET_Completion_Event *locker)
{
    std::vector<PEAT_Num> live;
    for (PEAT_Num i = 0; i < chain->entry.size(); i++) {
        const Extended_Request &slot = chain->entry[i];
        if (!slot.inactive && (slot.taken_by.empty() || slot.taken_by == locker->ids)) // nor what an unmerged call of the loop completed
            live.push_back(i);
    }
    return live;
}
/* The operations the discarded calls of the chain completed: this call waits for them too, like the MPI_Waitall it becomes. */
void PET_Completion_Event::take_merged_operations(const Completion_Chain *chain)
{
    for (PEAT_Num i : get_live_slots(chain, this)) {
        const Extended_Request &slot = chain->entry[i];
        if (find_triggered_request(slot.request) != NULL)
            continue;
        PET_Request *req = NULL;
        for (std::list<PET_Completion_Event *>::const_iterator event_it = slot.events.begin(); event_it != slot.events.end() && req == NULL; ++event_it)
            req = (*event_it)->find_triggered_request(slot.request);
        if (req == NULL)
            pet_throw_error(pet_core, this, NULL, "Request not found.\n");
        req->event->set_completion(this);
        started.push_back(*req);
    }
    const std::vector<PET_Completion_Event *> calls = chain->get_discarded();
    merged_calls.insert(merged_calls.end(), calls.begin(), calls.end());
}
/* The loop over an array of requests may go on with other calls: MPI_Waitany, then MPI_Waitall or an MPI_Wait for each of the others. The
   first one that completes a request of an open chain ends it: this call waits for what the discarded calls completed as well. */
void PET_Completion_Event::end_open_chains()
{
    Completion_Entry entry(input_request_num, addr);
    const Completion_Chain *own = is_chained ? get_core()->get_chain(rank, entry) : NULL; // MPI_Wait and MPI_Waitall are in no chain
    Completion_Chain chain;
    while (get_rank()->take_open_chain(*this, own, chain)) {
        const std::vector<PET_Completion_Event *> calls = chain.get_discarded();
        for (PET_Completion_Event *call : calls) {
            for (const PET_Request &req : call->started) {
                if (std::any_of(started.begin(), started.end(), [&req](const PET_Request &own_req) { return own_req.event == req.event; }))
                    continue;
                req.event->set_completion(this);
                started.push_back(req);
                started.back().index = input_requests.size();
                input_requests.push_back(req.request);
            }
        }
        merged_calls.insert(merged_calls.end(), calls.begin(), calls.end());
    }
    if (func_id == MPI_WAIT_ID && input_requests.size() > 1)
        func_id = MPI_WAITALL_ID;
}
PEAT_Bool PET_Completion_Event::patch_nd_event(Completion_Chain *chain)
{
    const std::vector<PEAT_Num> live = get_live_slots(chain, this);
    input_requests.clear();
    for (PEAT_Num i : live)
        input_requests.push_back(chain->entry[i].request);
    for (PET_Request &req : started) { // the place among the requests left
        req.index = std::find(input_requests.begin(), input_requests.end(), req.request) - input_requests.begin();
        if (req.index == input_requests.size()) // of another chain, see end_open_chains()
            input_requests.push_back(req.request);
    }
    input_request_num = triggered_request_num = input_requests.size();
    func_id = input_request_num > 1 ? MPI_WAITALL_ID : MPI_WAIT_ID;
    return true;
}
PET_Completion_Event::~PET_Completion_Event()
{
    if (!discarded && global_func_id.check_property(func_id, PEAT_PROP_NON_DETERMINISTIC)) // the discarded ones are deleted by the owner of the chain
        get_core()->leave_chain(rank, Completion_Entry(input_request_num, addr), this);
    for (PET_Completion_Event *call : merged_calls)
        delete call;
}
void PET_Completion_Event::handle_event(Estimation_Event *event)
{
    switch (event->type) {
    case EET_FUNC_START:
        estimation_started = true;
        split_event();
        end_submitted = false;
        handle_progress_messages(__max__(e_time.mpi.in + event_parts.prolog, event->start), false);
        initiate_nested(); // records issued from progress while this call was spinning run alongside it
        PET_Event::estimate(event);
        break;
    case EET_FUNC_END:
        // assert(estimation_started);
        finish_calculations = true;
        if (!estimation_started) {
            pet_throw_error(pet_core, this, event, "Function is not estimated.\n");
        }
        set_estimated();
        put_transport_event_stat();
        if (get_completion_target()) {
            submit(event->start, EET_CHILD_COMPLETED, get_completion_target(), this, NULL);
        }
        get_core()->delete_ee_entry(event);
        break;
    case EET_RTS:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_RTS_RECV_NOTIFY:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_RTS_RECV:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_CTS:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_CTS_RECV_NOTIFY:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_CTS_RECV:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_MSG_TX:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_MSG_RECV_NOTIFY:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_MSG_RECV:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_ACK_RECV_NOTIFY:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_ACK_RECV:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    case EET_PROGRESS_NOTIFY:
        if (!finish_calculations && estimation_started) {
            handle_progress_messages(__max__(e_time.mpi.in + event_parts.prolog, event->start), false);
        }
        PET_Event::estimate(event);
        break;
    case EET_NOTIFY:
        if (!finish_calculations && estimation_started) {
            handle_progress_messages(__max__(e_time.mpi.in + event_parts.prolog, event->start), false);
        } else {
            PET_Event *current_event = get_current_event();
            if (current_event != NULL && current_event != this) {
                submit(event->start, EET_NOTIFY, current_event, this, NULL);
            }
        }
        get_core()->delete_ee_entry(event);
        break;
    case EET_CHILD_COMPLETED:
        // notification from child received
        if (!finish_calculations && estimation_started) {
            handle_progress_messages(__max__(e_time.mpi.in + event_parts.prolog, event->start), false);
        }
        PET_Event::estimate(event); // advances the chain of contained records
        break;
    default:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        break;
    }
}

PEAT_Bool PET_Completion_Event::estimate(Estimation_Event *event)
{
    if (func_id == MPI_REQUEST_FREE_ID || func_id == MPI_CANCEL_ID) {
        return PET_Local_Event::estimate(event);
    }
    PEAT_Clock event_start = e_time.mpi.out;
    // if ( event ) {
    event_start = event->start;
    handle_event(event);
    // }
    if (is_estimated() || finish_calculations || !estimation_started || discarded) // a discarded call only waits for its own EET_FUNC_END
        return true;
    if (get_core()->no_estimation()) // no chains and no messages: the call ends with its records (PET_Event::estimate)
        return true;
    PEAT_Bool is_estimation_finished = true;
    if (global_func_id.check_property(func_id, PEAT_PROP_NON_DETERMINISTIC) && !is_chained) {
        Completion_Entry entry(input_request_num, addr);
        const PEAT_MPI_Request request_null = get_core()->get_comm()->get_MPI_REQUEST_NULL();
        for (PEAT_Num i = 0; i < input_request_num; i++) {
            // 0: a request already completed when it was posted (read_event skips it among the triggered ones too)
            if (input_requests[i] == request_null || input_requests[i] == 0)
                continue;
            PEAT_Bool is_completed = false;
            if (find_triggered_request(input_requests[i]))
                is_completed = true;
            get_core()->add_request_to_chain(rank, entry, i, input_requests[i], this, is_completed, has_nested());
        }
        for (PEAT_Num i = 0; i < input_request_num; i++) {
            if (input_requests[i] == request_null || input_requests[i] == 0)
                get_core()->mark_inactive_slot(rank, entry, i, input_requests[i], this);
        }
        is_chained = true;
    }

    Completion_Entry entry(input_request_num, addr);
    if (global_func_id.check_property(func_id, PEAT_PROP_NON_DETERMINISTIC)) {
        assert(event);
        /* An idle call of a polling/waiting loop over the same requests is merged into the call completing them all
           (on a faster fabric the loop ends earlier). A call that ran records of its own (progress of nonblocking or
           persistent collectives) did work, not just waiting: it stays as it is, ends the merged part before it (the
           discarded idle calls move it earlier) and models the requests it completed itself. */
        if (get_core()->get_lock(rank, entry) != this && !has_nested()) {
            self_discard();
            submit(event_start, EET_FUNC_END, this, this, NULL);
            return true;
        }
        if (!is_children_overridden && get_core()->get_lock(rank, entry) == this)
            take_merged_operations(get_core()->get_chain(rank, entry));
    }
    if (!is_children_overridden && !is_request_release() && host_event == NULL)
        end_open_chains();
    if (override_children()) {
        PEAT_Clock max_finish = 0;
        PEAT_Clock min_start = LLONG_MAX;
        const PEAT_Clock first_poll = e_time.mpi.in + event_parts.prolog;
        const PEAT_Clock first_turn = get_core()->get_pe_type() != 2 ? first_poll : 0; // else the progress did not wait for this call
        find_started([first_turn](PET_Event *evt) { // the short messages that have come before this call
            if (evt->get_event_type() == PET_EVENT_TYPE_TOR)
                static_cast<PET_ToR_Event *>(evt)->handle_arrived(first_turn);
            return false;
        });
        release_held_arrivals(__max__(first_poll, event_start));
        PET_Event *unfinished = find_started([&min_start, &max_finish](PET_Event *evt) { // all requests' transfers through
            PEAT_Clock start = evt->get_transfer_start();
            PEAT_Clock finish = evt->get_transfer_finish();
            if (start > 0) {
                min_start = __min__(min_start, start);
            }
            if (finish <= 0)
                return true;
            max_finish = __max__(max_finish, finish);
            return false;
        });
        if (unfinished)
            is_estimation_finished = false;
        PEAT_Clock start = get_event_start();
        PEAT_Clock finish = get_event_finish();
        if (start > 0) {
            min_start = __min__(min_start, start);
        }
        if (finish > 0) {
            max_finish = __max__(max_finish, finish);
        } else {
            is_estimation_finished = false;
        }
        if (has_nested()) { // the thread was busy with records issued from progress inside this call
            PEAT_Clock nested_finish = get_nested_finish();
            if (nested_finish > 0) {
                max_finish = __max__(max_finish, nested_finish);
            } else {
                is_estimation_finished = false;
            }
        }

        // not sure how calculate overlapped time correctly
        if ((is_estimation_finished) && !end_submitted) { //|| event_parts.meat == 0 ???
            Completion_Entry entry(input_request_num, addr);
            Completion_Chain *chain = NULL;
            if (global_func_id.check_property(func_id, PEAT_PROP_NON_DETERMINISTIC)) {
                chain = get_core()->get_chain(rank, entry);
                // assuming now that we are in locker (other branch terminates early)
                /*
                // calculating total amount of user_code excluding blanks
                std::map <PEAT_UID, PET_Completion_Event *> working_set;
                for (std::vector <Extended_Request>::iterator entry_it = chain->entry.begin(); entry_it != chain->entry.end(); ++entry_it) {
                    for (std::list <PET_Completion_Event*>::iterator event_it = entry_it->events.begin(); event_it != entry_it->events.end(); ++event_it) {
                        assert(working_set.count((*event_it)->ids[0]) == 0);
                        working_set[(*event_it)->ids[0]] = (PET_Completion_Event *)(*event_it);
                    }
                }
                std::map <PEAT_UID, PET_Completion_Event *>::iterator event_it = working_set.begin();
                PEAT_Clock min_start = event_it->second->e_time.func.in, total_uc = 0;
                if (event_it->second->uc_length >= get_core()->get_blank()) total_uc += event_it->second->uc_length;
                if (event_it->second != this) delete (event_it->second);
                for (++event_it; event_it != working_set.end(); ++event_it) {
                    if (event_it->second->uc_length >= get_core()->get_blank()) total_uc += event_it->second->uc_length;
                    if (event_it->second != this) delete (event_it->second);
                }
                total_uc -= uc_length; //subtract since we already
                PET_Event* prev_event = get_core()->get_prev_event();
                PEAT_Clock prev_out = 0;
                if (prev_event) prev_out = prev_event->e_time.func.out;
                e_time.mpi.in = e_time.func.in = __max__(min_start + total_uc, prev_out + uc_length);
                */
            }
            // event_parts.prolog = o_event_parts.prolog;
            requests_finish = max_finish;
            if (is_request_release() && container_event) {
                if (copy_from > 0)
                    max_finish = __max__(max_finish, copy_from + __min__(get_copy_before_message(static_cast<PET_ToR_Event *>(started.front().event)), copy_limit));
                max_finish += work_after_arrival;
            }
            if (is_request_release() && container_event && max_finish > e_time.mpi.in) {
                // the release itself does not wait: the call around it polled till the transfer was over, then came here
                container_event->move_nested_from(this, e_time.mpi.in - max_finish); // this record and the ones following it
            }
            if (max_finish > e_time.mpi.in + event_parts.prolog) {
                event_parts.meat = max_finish - e_time.mpi.in - event_parts.prolog;
            } /*else {
                if (event_parts.meat > MIN_COMPLETION_TIME) event_parts.meat = MIN_COMPLETION_TIME;
            }*/
            // event_parts.epilog = o_event_parts.epilog;
            if (global_func_id.check_property(func_id, PEAT_PROP_NON_DETERMINISTIC) && chain && chain->get_locker() == this) {
                // patch current event to WAIT(ALL)
                patch_nd_event(chain);
                // and remove chain
                get_core()->destroy_chain(rank, entry, this);
            }
            event_parts.stat.overlap = get_overlap();
            event_parts.stat.transport = get_transport();
            concatenate_event();
            if (get_core()->is_verbose() && e_time.func.out < event_start) {
                fprintf(stderr, "Rank %d %s(%lld): ends at %lld but concluded only at %lld (event type %d, max_finish %lld, estimated=%d)\n", rank, global_func_id.name_by_idx(func_id), (long long)ids[0],
                        (long long)e_time.func.out, (long long)event_start, (int)event->type, (long long)max_finish, (int)is_estimated());
            }
            submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
            end_submitted = true;
        }
    }
    return true;
}
PEAT_Bool PET_Completion_Event::ready_to_estimate()
{
    if (is_estimated())
        return true;
    if (func_id == MPI_REQUEST_FREE_ID || func_id == MPI_CANCEL_ID)
        return PET_Local_Event::ready_to_estimate(); // request free is actually local
    PEAT_Bool ready = true;
    return ready && PET_Event::ready_to_estimate();
}

PEAT_Bool PET_Completion_Event::safe_to_delete()
{
    PEAT_Bool is_safe = (is_written && PET_Event::safe_to_delete()) || discarded; // straight call to coll since we have to skip tor and collective queues check
    return is_safe;
}
PEAT_Bool PET_Completion_Event::can_be_destroyed()
{
    for (const PET_Completion_Event *call : merged_calls) {
        if (call->remaining_ee_events > 0)
            return false;
    }
    PEAT_Bool is_safe = PET_Start_Event::can_be_destroyed() || discarded; // straight call to coll since we have to skip tor and collective queues check
    return is_safe;
}
PET_Event *find_event_by_request(PEAT_MPI_Request request, PET_Event *event)
{
    if (event == NULL)
        return NULL;
    const std::vector<PET_Event *> &kids = event->child_iteration_list(); // nested records included
    for (size_t i = 0; i < kids.size(); i++) {
        PET_Event *found = kids[i] ? kids[i]->query_request(request) : NULL;
        if (found) // the child or a record inside it
            return found;
    }
    return NULL;
}

// is the operation completed by this record: 1 - yes, 0 - by another one, -1 - mat has not bound it
int PET_Completion_Event::completes(PET_Event *evt)
{
    if ((evt->get_event_type() == PET_EVENT_TYPE_TOR || evt->get_event_type() == PET_EVENT_TYPE_TAR) && static_cast<PET_ToR_Event *>(evt)->moves_nothing())
        return -1; // no peer: mat has no line for it, do not look through the whole file
    const PET_Bind_Key *completion = get_core()->get_bind_store().find_completion(evt->bind_key());
    if (completion == NULL)
        return -1;
    const PET_Bind_Key own_key = bind_key();
    return !(*completion < own_key) && !(own_key < *completion);
}

/* The active operation of the request that mat completes with this record. Another thread may hold the same handle, its
   operation is completed by another record. unbound: the newest one mat has not bound to any completion.
   mat's lines are looked up from the operation to its completion and never the other way round: a completion does not
   tell how many of its requests have a line. */
PET_Event *PET_Completion_Event::find_completed_operation(PEAT_MPI_Request req, PET_Event *host, PET_Event *&unbound)
{
    unbound = NULL;
    if (req == 0 || req == get_core()->get_comm()->get_MPI_REQUEST_NULL())
        return NULL; // no request: any operation that was complete at once has the same 0
    PET_Event *found = get_core()->get_pet_rank(rank)->find_event_by_request(req, [this, &unbound](PET_Event *evt) {
        const int bound = completes(evt);
        if (bound < 0 && unbound == NULL)
            unbound = evt;
        return bound == 1;
    });
    if (found == NULL && unbound == NULL) { // issued inside the call that is being read
        PET_Event *evt = find_event_by_request(req, host);
        if (evt && !evt->is_persistent_init() && completes(evt) == 1)
            found = evt;
    }
    return found;
}

PEAT_Bool PET_Completion_Event::read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr)
{
    PET_Local_Event::read_event(r_rank, mpi_string, trace_string, host, hdr);
    extract(input_request_num, mpi_string.at(hdr.payload + 1));
    extract(triggered_request_num, mpi_string.at(hdr.payload + 2));
    extract(flag, mpi_string.at(hdr.payload + 3));
    extract(addr, mpi_string.at(hdr.payload + 4), 16);
    input_requests.resize(input_request_num);
    for (int i = 0; i < input_request_num; i++) {
        PEAT_MPI_Request req;
        extract(req, mpi_string.at(hdr.payload + 5 + i), 16);
        input_requests[i] = req;
    }
    PET_Event *completed = NULL; // the last operation below that mat completes with this record
    // 4 - tuples(index, tag, source, transferred_bytes)
    for (int i = 0; i < triggered_request_num; i++) {
        PET_Request req;
        int index;
        extract(index, mpi_string.at(hdr.payload + 5 +  input_request_num + i * 4 + 0));
        extract(req.tag, mpi_string.at(hdr.payload + 5 + input_request_num + i * 4 + 1));
        PEAT_Rank src;
        extract(src, mpi_string.at(hdr.payload + 5 + input_request_num + i * 4 + 2));
        req.src = src;
        extract(req.t_bytes, mpi_string.at(hdr.payload + 5 + input_request_num + i * 4 + 3));
        req.index = index;
        if (input_requests.at(index) == get_core()->get_comm()->get_MPI_REQUEST_NULL() || input_requests.at(index)==0) // NULL or inactive request
            continue;
        PET_Event *unbound = NULL;
        PET_Event *event = find_completed_operation(input_requests.at(index), host, unbound);
        if (event == NULL)
            event = unbound;
        else
            completed = event;
        if (event == NULL) {
            event = find_event_by_request(input_requests.at(index), host);
        }
#ifdef _DEBUG
        if (event == NULL) {
            event = get_core()->find_event_by_request(rank, input_requests.at(index));
        }
        if (event == NULL)
            event = find_event_by_request(input_requests.at(index), host);
#endif
        if (event == NULL) {
            pet_warning(pet_core, this, peat_format("Rank {} {}({}): event for triggered request {:x} (index {}) not found, request skipped.\n", rank, global_func_id.name_by_idx(func_id), ids_str(), (unsigned long long)input_requests.at(index), index).c_str());
            continue;
        }
        if (event->get_event_type() == PET_EVENT_TYPE_START) {
            event = event->get_event_from_req(input_requests.at(index));
            if (event == NULL) {
                pet_throw_error(pet_core, this, NULL, "Event not found.\n");
            }
            // assert(event);
        }
        req.event = event;
        event->set_recv_tag(req.tag);    // won't be updated if it's send function
        event->set_src(req.src);         // won't be updated if it's send function
        event->set_t_bytes(req.t_bytes); // won't be updated if it's send function
        event->set_completion(this);
        req.request = input_requests.at(index);
        started.push_back(req);
    }
    if (func_id == MPI_REQUEST_FREE_ID || func_id == MPI_CANCEL_ID) {
        PET_Event *unbound = NULL;
        PET_Event *event = find_completed_operation(input_requests.at(0), host, unbound); // without mat's binding it is left alone
        if (event == NULL && func_id == MPI_REQUEST_FREE_ID) { // the end of a persistent request: mat names its init
            PET_Event *init = get_core()->find_event_by_pers_request(rank, input_requests.at(0));
            if (init && completes(init) == 1)
                event = get_core()->find_bound_event(init->bind_key());
        }
        if (event) {
            event->set_completion(this);
            event->set_treat_as_local();
            // func_id = MPI_WAIT_ID;// crutch !!!
            // assert( 0 );
        }
        if (func_id == MPI_REQUEST_FREE_ID) // a cancelled persistent request can still be started: only the free ends it
            get_core()->remove_persistent_request(rank, input_requests.at(0));
    }

    if (is_request_release()) { // OpenMPI's request-release equivalent
        PET_Event *unbound = NULL;
        PET_Event *event = completed ? completed : find_completed_operation(input_requests.at(0), host, unbound); // found above it has its completion and is not looked for again
        if (event) {
            event->set_completion(this);
            // mat's binding names the operation: an entry the status above found by the handle is replaced, not doubled
            for (size_t i = 0; i < started.size(); i++) {
                if (started[i].request == input_requests.at(0)) {
                    started.erase(started.begin() + i);
                    break;
                }
            }
            PET_Request req;
            req.event = event;
            req.index = 0;
            req.request = input_requests.at(0);
            if (event->check_tx()) {
                req.tag = event->get_send_tag();
                req.src = event->get_dest();
                req.t_bytes = event->get_tx_bytes();
            }
            if (event->check_rx()) {
                req.tag = event->get_recv_tag();
                req.src = event->get_src();
                req.t_bytes = event->get_rx_bytes();
            }
            started.push_back(req);
            // func_id = MPIC_WAIT_ID;// crutch !!!
#ifdef _DEBUG
        } else {
            event = get_core()->find_event_by_request(rank, input_requests.at(0));
            if (event == NULL)
                event = find_event_by_request(input_requests.at(0), host);
#endif
        }
    }
    return true;
}
PEAT_Bool PET_Completion_Event::check_tx() const
{
    for (std::vector<PET_Request>::const_iterator req_it = started.cbegin(); req_it != started.cend(); ++req_it) {
        PET_Event *evt = req_it->event;
        if (evt->check_tx())
            return true;
    }
    return false;
}
PEAT_Bool PET_Completion_Event::check_rx() const
{
    for (std::vector<PET_Request>::const_iterator req_it = started.cbegin(); req_it != started.cend(); ++req_it) {
        PET_Event *evt = req_it->event;
        if (evt->check_rx())
            return true;
    }
    return false;
}
PEAT_Clock PET_Completion_Event::get_overlap() const
{
    PEAT_Clock total_overlap = 0;
    for_each_started([&total_overlap](PET_Event *evt) { total_overlap += evt->get_overlap(); });
    return total_overlap;
}
PEAT_Clock PET_Completion_Event::get_transport() const
{
    PEAT_Clock total_transport = 0;
    for_each_started([&total_transport](PET_Event *evt) { total_transport += evt->get_transport(); });
    return total_transport;
}
PEAT_Clock PET_Completion_Event::get_event_start() const
{
    const size_t size = nested_events.size();
    if (size)
        return nested_events[0]->is_estimated() ? nested_events[0]->e_time.func.in : PEAT_INVALID_CLOCK;
    return e_time.func.in;
}
PEAT_Clock PET_Completion_Event::get_event_finish() const
{
    const size_t size = nested_events.size();
    if (size)
        return nested_events[size - 1]->is_estimated() ? nested_events[size - 1]->e_time.func.out : PEAT_INVALID_CLOCK;
    return e_time.func.in;
}
PEAT_Bool PET_Completion_Event::split_event()
{
    if (event_parts.duration() > 0)
        return true;
    return PET_Event::split_event();
}
/* nested records (the progress of nonblocking collectives driven by this wait) do not end the call: it ends no earlier
   than its last request completes */
PEAT_Clock PET_Completion_Event::nested_meat(PEAT_Clock span) const
{
    if (requests_finish > 0)
        return __max__(span, requests_finish - e_time.mpi.in - event_parts.prolog);
    return span;
}
/* A call that waits only for nonblocking collectives has nothing to wait for after the last release of a request in it: the rest is the end
   of the schedule and of the pass, all cpu time. The profile has one line for all waits */
void PET_Completion_Event::take_epilog_from_records()
{
    if (started.empty() || nested_events.empty())
        return;
    for (const PET_Request &req : started)
        if (req.event == NULL || req.event->get_event_type() != PET_EVENT_TYPE_COLLECTIVE)
            return;
    const PET_Event *last = nested_events.back();
    if (last->get_event_type() != PET_EVENT_TYPE_COMPLETION || !static_cast<const PET_Completion_Event *>(last)->is_request_release())
        return;
    const PEAT_Clock rest = e_time.mpi.out - last->e_time.func.out;
    if (rest <= 0)
        return;
    event_parts.epilog = rest;
    event_parts.meat = __max__(e_time.mpi.duration() - event_parts.prolog - event_parts.epilog, (PEAT_Clock)0);
}
/* The ranks the message of this release may come from, itself included: messages of several senders take longer than those of one. A
   transfer of a collective: the ranks of that collective, either the one around this record or the one the call waits for */
PEAT_Rank PET_Completion_Event::get_message_ranks(const PET_ToR_Event *request) const
{
    if (request->container_event != NULL) { // not started by the application itself
        for (const PET_Event *call = container_event; call != NULL; call = call->container_event) {
            if (call->get_event_type() == PET_EVENT_TYPE_COLLECTIVE)
                return call->get_ranks_num();
            if (call->get_event_type() != PET_EVENT_TYPE_COMPLETION)
                continue;
            for (const PET_Request &req : static_cast<const PET_Completion_Event *>(call)->started)
                if (req.event != NULL && req.event->get_event_type() == PET_EVENT_TYPE_COLLECTIVE)
                    return req.event->get_ranks_num();
        }
    }
    return request->get_ranks_num();
}
/* The progress tells that a request is over some time after its message has come: it handles it, runs the schedule of the
   collective, polls on. The function split file has it for this record (measure_work_on_message()). A file without it: a call that waits
   for the message itself has this time in its epilog, so it is taken from a receive. No more than the trace has between this record and
   the one before it (gap). No file: 0 */
PEAT_Clock PET_Completion_Event::get_work_after_arrival(PET_ToR_Event *request, PEAT_Message_Size size, PEAT_Clock gap) const
{
    if (gap <= 0 || request == NULL)
        return 0;
    const PET_Transports t = request->get_pre_transport()->t_id;
    const PET_Function_Splitter *profile = get_core()->get_func_split();
    for (PEAT_MPI_Func_ID func : {func_id, (PEAT_MPI_Func_ID)MPIC_RECV_ID, (PEAT_MPI_Func_ID)MPI_RECV_ID}) {
        PET_Time_Parts parts;
        const PET_Func_ID_Pair pair(func, func);
        if (func == func_id && !profile->has_function(t, pair))
            continue;
        if (profile->get_func_split(t, pair, get_message_ranks(request), size, parts))
            return (PEAT_Clock)(__min__(parts.epilog, gap) * get_core()->get_mpi_cpu_ratio(rank));
    }
    return 0;
}
/* pet -g: the same work as the trace has it. The messages of a call that waits for nonblocking collectives only, handled one right after
   another: from a release to the next one the progress did nothing but the second message. It is supposed to have been there already,
   see MPI_Ineighbor_alltoall in tune_pet.c */
void PET_Completion_Event::measure_work_on_message(const PET_Event *previous, PET_ToR_Event *request, PEAT_Message_Size size)
{
    if (previous == NULL || container_event->get_event_type() != PET_EVENT_TYPE_COMPLETION || previous->get_event_type() != PET_EVENT_TYPE_COMPLETION)
        return;
    const PET_Completion_Event *before = static_cast<const PET_Completion_Event *>(previous);
    if (!before->is_request_release() || before->message_ranks == 0) // not a short message
        return;
    for (const PET_Request &req : static_cast<const PET_Completion_Event *>(container_event)->started)
        if (req.event == NULL || req.event->get_event_type() != PET_EVENT_TYPE_COLLECTIVE)
            return;
    measured_work = __max__(t_time.func.in - before->t_time.func.out, (PEAT_Clock)0);
    measured_size = size;
    measured_transport = request->get_pre_transport()->t_id;
}
/* The progress engine does one thing after another. What it does between the record before this release and the handling of its message,
   no more than the trace has there (gap, without the handling itself): */
#ifdef _PET_MPICH_EXTRA_PASS_
/* - one more pass if the message before it has ended a nonblocking collective: MPICH leaves that pass without a look at the queue of
     messages. A pass costs as much as an empty message: most of both is the yield of the processor */
PEAT_Clock PET_Completion_Event::get_pass_before_message(PET_ToR_Event *request, PEAT_Clock gap) const
{
    return get_rank()->schedule_over_in == ids[0] ? get_work_after_arrival(request, 0, gap) : 0;
}
#endif
/* - the copy of a rendezvous message with the answer to its sender. Known only when the message is over */
PEAT_Clock PET_Completion_Event::get_copy_before_message(const PET_ToR_Event *request) const
{
    if (!request->check_real_rx() || !request->is_rdv(PET_DIRECTION_RX) || request->rx_message.finish <= 0 ||
        get_core()->copied_by(request->rx_message.tr_env.t_id) != PET_COPIED_BY_RECEIVER)
        return 0;
    return PET_ToR_Event::copy_time(request->rx_message) + (request->cts.finish > 0 ? request->cts.tr_env.get_cpu_times() : 0);
}
#ifdef _PET_MPICH_EXTRA_PASS_
/* The transfer released here was the last one of its nonblocking collective: no other one with its tag is under way, and the collective
   starts no new ones (it would do so at once, before the next message is handled) */
PEAT_Bool PET_Completion_Event::ends_schedule(PET_ToR_Event *request) const
{
    if (request->func_id != MPIC_IRECV_ID && request->func_id != MPIC_ISEND_ID)
        return false;
    const std::pair<PEAT_MPI_Comm, PEAT_MPI_Tag> key(request->get_comm(), request->func_id == MPIC_ISEND_ID ? request->get_send_tag() : request->get_recv_tag());
    auto transfers = get_rank()->schedule_transfers.find(key);
    if (transfers == get_rank()->schedule_transfers.end() || --transfers->second > 0)
        return false;
    get_rank()->schedule_transfers.erase(transfers);
    const std::vector<PET_Event *> &records = container_event->nested_events;
    for (size_t i = std::find(records.begin(), records.end(), this) - records.begin() + 1; i < records.size(); i++) {
        const PET_Event *next = records[i];
        if (next->get_event_type() == PET_EVENT_TYPE_COMPLETION && !static_cast<const PET_Completion_Event *>(next)->started.empty())
            break;
        if (next->func_id == MPIC_ISEND_ID && static_cast<const PET_ToR_Event *>(next)->request == 0) // over at once, see PET_Event::initiate()
            continue;
        if (next->get_event_type() == PET_EVENT_TYPE_TOR && next->get_comm() == key.first &&
            (next->check_tx() ? next->get_send_tag() : next->get_recv_tag()) == key.second)
            return false;
    }
    return true;
}
#endif
PEAT_Bool PET_Completion_Event::initiate()
{
    if (is_initiated || is_estimated()) {
        return true;
    }
    if (is_request_release()) { // OpenMPI's request-release equivalent
        PEAT_Clock max_finish = PEAT_INVALID_CLOCK;
        for (std::vector<PET_Request>::iterator req_it = started.begin(); req_it != started.end(); ++req_it) {
            PET_ToR_Event *event = static_cast<PET_ToR_Event *>(req_it->event);
            PEAT_Clock finish = event->get_ack_finish(PET_DIRECTION_AUTO_SELECT);
            if (finish > 0) {
                max_finish = __max__(max_finish, finish);
            } else {
                max_finish = PEAT_INVALID_CLOCK;
                break;
            }
        }
        if (container_event) {
            // pull the release (and the records following it) towards the completion of the released request and the work
            // after it, but not before the end of the previous record of the same container, or the container's start
            PEAT_Clock floor = container_event->e_time.mpi.in;
            PET_Event *prev_sibling = NULL;
            PEAT_Num size = container_event->nested_events.size();
            for (PEAT_Num i = 0; i < size; i++) {
                if (container_event->nested_events[i] == this)
                    break;
                prev_sibling = container_event->nested_events[i];
            }
            if (prev_sibling)
                floor = __max__(floor, prev_sibling->e_time.func.out);
            else if (get_core()->get_pe_type() == 0 &&
                     (container_event->get_event_type() == PET_EVENT_TYPE_TOR || container_event->get_event_type() == PET_EVENT_TYPE_TAR))
                floor = __max__(floor, __min__(e_time.func.in, floor + static_cast<PET_ToR_Event *>(container_event)->send_cost())); // sends first, polls then
            if (!started.empty()) {
                PET_ToR_Event *request = static_cast<PET_ToR_Event *>(started.front().event);
                const PEAT_Clock gap = e_time.func.in - floor;
                // a sent message and a rendezvous one have no copy out of a cell here
                const PEAT_Bool is_copied = request->check_real_rx() && !request->is_rdv(PET_DIRECTION_RX) &&
                                             request->get_pre_transport()->t_id != PET_TRANSPORT_SELF; // both copies are in its transfer
                const PEAT_Message_Size copied = is_copied ? __max__(request->t_bytes, (PEAT_LNum)0) : 0;
                if (is_copied) {
                    message_ranks = get_message_ranks(request);
                    if (get_core()->gathers_transport_stat())
                        measure_work_on_message(prev_sibling, request, copied);
                }
                work_after_arrival = get_work_after_arrival(request, copied, gap);
                if (work_after_arrival > 0 && get_core()->get_pe_type() == 0) {
#ifdef _PET_MPICH_EXTRA_PASS_
                    floor += get_pass_before_message(request, gap - work_after_arrival);
#endif
                    copy_from = floor;
                    copy_limit = __max__(e_time.func.in - work_after_arrival - floor, (PEAT_Clock)0);
                }
#ifdef _PET_MPICH_EXTRA_PASS_
                get_rank()->schedule_over_in = ends_schedule(request) ? ids[0] : PEAT_INVALID_INDEX;
#endif
            }
            // work_after_arrival is not here yet: estimate() adds it when the request is over
            PEAT_Clock sub_t = e_time.func.in - __max__(max_finish, floor);
            if ((max_finish > 0 || work_after_arrival > 0) && sub_t > 0) {
                container_event->move_nested_from(this, sub_t); // this record and the ones following it
            }
        }
    }

    return PET_Event::initiate();
}
PEAT_Rank PET_Completion_Event::get_rank_read_suggestion()
{
    return PET_Event::get_rank_read_suggestion();
}
