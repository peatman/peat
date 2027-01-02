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


PET_Event::PET_Event(PET_Core *p) : PET_Time_Event(), pet_core(p), pet_node(NULL), pet_rank(NULL), pet_thread(NULL),
                                    func_id(TMPI_FUNC_ID_NONE), parent_func_id(TMPI_FUNC_ID_NONE), start_func_id(TMPI_FUNC_ID_NONE),
                                    ids(1, PEAT_INVALID_INDEX), rank(PEAT_ERROR_INVALID_PARAM), node(PEAT_INVALID_INDEX), thread_id(PEAT_INVALID_INDEX),
                                    is_user_code_applied(false), estimation_started(false), is_written(false), is_initiated(false),
                                    pending_reason(pr_event_not_estimated), addrs(p->model_id.num_addrs),
                                    driver_event(NULL), host_event(NULL), container_event(NULL), starter_event(NULL), nested_index_being_estimated(PEAT_INVALID_INDEX),
                                    parallel_section_begin(NULL), prev_event(NULL), next_event(NULL),
                                    sub_t_applied(false), sub_t_ae(0), sub_t_t(0), sub_t_ae_t(0), sub_t_t_t(0),
                                    uc_length(0), uco_length(0), finish_calculations(false), remaining_ee_events(0),
#ifdef PET_CHECK_REFS
                                    remaining_te_events(0),
#endif
                                    treat_as_local(false), int_event_index(0), force_write(false), subtree_bound(false)
{
}

PET_Event *PET_Event::get_current_event()
{
    return get_thread()->event_being_estimated;
}

#ifdef PET_CHECK_REFS
void PET_Event::refs_error(const char *what) const
{
    fprintf(stderr, "PET_CHECK_REFS: %s: %s rank %d thread %d ids %s, estimation events %lld, transfers %lld\n", what,
            global_func_id.name_by_idx(func_id), rank, (int)thread_id, ids_str().c_str(), (long long)remaining_ee_events, (long long)remaining_te_events);
    abort();
}
#endif

PET_Event::~PET_Event()
{
#ifdef PET_CHECK_REFS
    if (remaining_ee_events != 0 || remaining_te_events != 0)
        refs_error("destroyed while still in use");
#endif
    if (pet_rank) // cached pointer, set in assign_cache_pointers(): safe even during PET_Core teardown, unlike re-deriving via nodes[node].ranks[rank]
        pet_rank->unregister_event_by_ids(this);
    while (!nested_events.empty()) { // nested records are owned by their container
        PET_Event *evt = nested_events.back();
        nested_events.pop_back();
        delete evt;
    }
#ifdef _DEBUG_DESTROYED_EVENT
    PET_Event_Definition qple(rank, ids, thread_id);
    if (get_core()->deleted_events.count(qple) > 0 && ids[0] >= 0) {
        pet_throw_error(get_core(), this, NULL, peat_format("Duplicated delete attempt. This func {},previous func {}\n",
                                                                global_func_id.name_by_idx(func_id), global_func_id.name_by_idx(get_core()->deleted_events.at(qple))).c_str());
    } else {
        if (ids[0] >= 0)
            get_core()->deleted_events[qple] = func_id;
    }
#endif // _DEBUG
}
void PET_Event::notify_before_destroy(PET_Event *event)
{
    for (std::vector<PET_Event *>::iterator it = nested_events.begin(); it != nested_events.end(); ++it) {
        if (*it == event) {
            nested_events.erase(it);
            break;
        }
    }
    for (std::vector<PET_Event *>::iterator it = flat_events.begin(); it != flat_events.end(); ++it) {
        if (*it == event) {
            flat_events.erase(it);
            break;
        }
    }
}

void PET_Event::write_completion_bind(File_Storage_GZ *gz_bind)
{
    PET_Event *completion = get_completion();
    gz_bind->printf(rank, "%d:%s:%s:%s:%s\n", PEAT_RT_Bind_Completion,
                    global_func_id.name_by_idx(bind_func_id()),
                    bind_ids_str().c_str(),
                    global_func_id.name_by_idx(completion->func_id),
                    completion->bind_ids_str().c_str());
    if (get_event_type() == PET_EVENT_TYPE_TOR || get_event_type() == PET_EVENT_TYPE_TAR)
        get_core()->messages_bound[rank]++;
}

std::string PET_Event::header_str() const
{
    return peat_record_header_string(ids, thread_id, static_cast<PEAT_Signed_Num>(nested_events.size()));
}

/* a top-level call writes its nested records right after its own record in trace order
   (nested format: pre-order of the tree */
void PET_Event::write_nested_records(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind)
{
    if (host_event)
        return; // a nested container: its records are written by the top-level call's list
    const std::vector<PET_Event *> &kids = child_iteration_list();
    int size = (int)kids.size();
    if (size == 0)
        return;
    force_write = true;
    for (int i = 0; i < size; i++) {
        if (kids[i])
            kids[i]->write_event(gz_MPI, gz_bind);
    }
    clear_reason(pr_event_not_estimated);
}

/* ---- progress-driven nesting ---- */
PET_Event *PET_Event::get_completion_target()
{
    if (container_event)
        return container_event;
    return static_cast<PET_Event *>(host_event);
}

/* a nested record is done when its calculations are finished; the estimated flag alone is not reliable here
   because a completion that consumes the record clears it again (see clear_estimated) */
static inline PEAT_Bool pet_nested_done(const PET_Event *event)
{
    return event->finish_calculations || event->is_estimated();
}

PEAT_Bool PET_Event::nested_all_estimated() const
{
    PEAT_Num size = nested_events.size();
    for (PEAT_Num i = 0; i < size; i++) {
        if (!pet_nested_done(nested_events[i]))
            return false;
    }
    return true;
}

PEAT_Clock PET_Event::get_nested_finish() const
{
    PEAT_Num size = nested_events.size();
    if (size == 0)
        return PEAT_INVALID_CLOCK;
    PEAT_Clock finish = PEAT_INVALID_CLOCK;
    for (PEAT_Num i = 0; i < size; i++) {
        if (!pet_nested_done(nested_events[i]))
            return PEAT_INVALID_CLOCK;
        finish = __max__(finish, nested_events[i]->e_time.func.out);
    }
    return finish;
}

/* Any blocking call may run the schedules of outstanding collectives (MPIC_* records), not only collectives and
   completions: their peers have to be bound before the call starts them (initiate_nested()). */
PEAT_Bool PET_Event::bind_nested()
{
    PEAT_Bool bound = true;
    for (size_t i = 0; i < nested_events.size(); i++) {
        // bind() of a record bound with all its records returns at once; one bound to its own peers may still hold records
        // of its own to bind (is_bound() of a ToR/TaR does not look at them)
        if (nested_events[i] && !nested_events[i]->bind())
            bound = false;
    }
    return bound;
}

PEAT_Rank PET_Event::read_suggestion()
{
    if (!is_bound())
        return get_rank_read_suggestion();
    for (size_t i = 0; i < nested_events.size(); i++) {
        if (nested_events[i] && !nested_events[i]->is_bound())
            return nested_events[i]->get_rank_read_suggestion();
    }
    return get_rank_read_suggestion();
}

PEAT_Bool PET_Event::initiate_nested()
{
    if (nested_events.empty() || nested_index_being_estimated >= 0)
        return false;
    nested_index_being_estimated = 0;
    return nested_events[0]->initiate();
}

PEAT_Bool PET_Event::handle_nested_completed(Estimation_Event *event)
{
    PET_Event *child = event->submiter;
    PEAT_Signed_Num size = (PEAT_Signed_Num)nested_events.size();
    PEAT_Signed_Num index = PEAT_INVALID_INDEX;
    for (PEAT_Signed_Num i = 0; i < size; i++) {
        if (nested_events[i] == child) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return false;
    if (!child->is_estimated() || index != nested_index_being_estimated)
        return true; // not done yet, or already accounted for
    if (index < size - 1) {
        // the records issued later from progress follow the just estimated one
        for (PEAT_Signed_Num i = index + 1; i < size; i++) {
            nested_events[i]->move_event(child->sub_t_ae);
        }
        nested_index_being_estimated = index + 1;
        nested_events[index + 1]->initiate();
    } else {
        nested_index_being_estimated = size; // all nested records are done, the container may finish now
    }
    return true;
}

PEAT_Clock PET_Event::clamp_sub_t_to_nested(PEAT_Clock sub_t, PEAT_Clock f_out) const
{
    PEAT_Clock finish = get_nested_finish();
#ifdef _PET_MPICH_EXTRA_PASS_
    if (finish > 0)
        finish += get_pass_before_end();
#endif
    if (finish > 0 && f_out - sub_t < finish) {
        sub_t = f_out - finish; // the thread was busy with nested records till then
    }
    return sub_t;
}

void PET_Event::grow_to(PEAT_Clock finish)
{
    const PEAT_Clock grow = finish - e_time.func.out;
    event_parts.meat += grow;
    e_time.mpi.out = e_time.func.out = finish;
    if (e_time.pe.out > 0)
        e_time.pe.out = e_time.mpi.out - event_parts.epilog;
    sub_t_ae -= grow;
    sub_t_ae_t -= grow;
    if (driver_event == NULL && host_event == NULL)
        get_core()->move_following_events(-grow, this); // move_event() subtracts
}
void PET_Event::fit_meat_to_nested()
{
    PEAT_Clock finish = get_nested_finish();
#ifdef _PET_MPICH_EXTRA_PASS_
    if (finish > 0)
        finish += get_pass_before_end();
#endif
    if (finish > e_time.mpi.in + event_parts.prolog + event_parts.meat)
        event_parts.meat = finish - e_time.mpi.in - event_parts.prolog;
}
PEAT_Clock PET_Event::move_nested_from(PET_Event *from, PEAT_Clock sub_t)
{
    PEAT_Num size = nested_events.size();
    PEAT_Bool found = false;
    for (PEAT_Num i = 0; i < size; i++) {
        if (nested_events[i] == from)
            found = true;
        if (found)
            nested_events[i]->move_event(sub_t);
    }
    return found ? sub_t : 0;
}

void PET_Event::assign_cache_pointers()
{
    pet_node = get_core()->get_pet_node(this); // also impicitly sets node
    pet_rank = get_core()->get_pet_rank(this);
    pet_thread = get_core()->get_pet_thread(this);
}

void PET_Event::insert()
{
    assign_parallel_section_begin(get_thread()->get_parallel_section());
    get_core()->insert_entry(this, false);
};
PEAT_Bool PET_Event::split_from_records()
{
    // the records are the body: the call is its first record's prolog, the records, its last record's epilog
    const std::vector<PET_Event *> &kids = child_iteration_list();
    for (size_t i = 0; i < kids.size(); i++) {
        kids[i]->split_event(); // nested records included
    }
    const size_t size = nested_events.size();
    event_parts.prolog = nested_events[0]->e_time.func.in - e_time.func.in;
    event_parts.epilog = e_time.func.out - nested_events[size - 1]->e_time.func.out;
    parts_measured = get_event_type() != PET_EVENT_TYPE_COMPLETION; // a completion polls before its first record
    // TODO get better approxiamtion
    event_parts.meat = nested_events[size - 1]->e_time.func.out - nested_events[0]->e_time.func.in;
    if (get_event_type() == PET_EVENT_TYPE_COMPLETION)
        split_by_polls();
    measure_cpu_parts();
    if (!parts_measured) {
        if (split_without_transfers()) {
            parts_measured = true; // after measure_cpu_parts(): it is no sample for the profile
        } else if (split_by_profile()) {
            parts_from_profile = true;
            take_epilog_from_records();
        } else if (get_event_type() == PET_EVENT_TYPE_COMPLETION) { // no profile has it, a wait inside of another one: it polls till its first record
            event_parts.meat += event_parts.prolog;
            event_parts.prolog = 0;
        }
    }
    o_event_parts = event_parts;
    o_time.pe.in = o_time.mpi.in + o_event_parts.prolog;
    o_time.pe.out = o_time.mpi.out - o_event_parts.epilog;
    if (get_event_type() != PET_EVENT_TYPE_COMPLETION) // around the records of a completion it polls: waiting, not cpu code
        scale_code_around_records(get_core()->get_mpi_cpu_ratio(rank));
    else if (parts_measured || parts_from_profile)
        PET_Event::scale_cpu_part(get_core()->get_mpi_cpu_ratio(rank));
    return true;
}
PEAT_Bool PET_Event::nested_is_own_work() const
{
    return is_compound();
}
PEAT_Bool PET_Event::drop_transport_of_nested()
{
    const size_t all = transport_events.size();
    transport_events.remove_if([this](const PET_Transport_Event &te) {
        for (const PET_Event *record : nested_events)
            if (te.ut_time.func.in >= record->ut_time.func.in && te.ut_time.func.out <= record->ut_time.func.out)
                return true;
        return false;
    });
    return transport_events.size() != all;
}
PEAT_Clock PET_Event::nested_time(PEAT_Clock till) const
{
    PEAT_Clock total = 0;
    for (const PET_Event *record : nested_events)
        if (record->e_time.func.out <= till)
            total += record->e_time.func.duration();
    return total;
}
void PET_Event::fit_bounds_to_nested(PEAT_Bool transport_traced)
{
    if (nested_events.empty() || !(e_time.pe.in > 0 || (transport_traced && nested_is_own_work())))
        return; // no work of its own is seen
    PEAT_Clock first = e_time.pe.in > 0 ? e_time.pe.in : LLONG_MAX, last = e_time.pe.in > 0 ? e_time.pe.out : 0;
    if (nested_is_own_work())
        first = __min__(first, nested_events.front()->e_time.func.in);
    last = __max__(last, nested_events.back()->e_time.func.out);
    e_time.pe.in = __min__(__max__(first, e_time.mpi.in), e_time.mpi.out);
    e_time.pe.out = __max__(__min__(last, e_time.mpi.out), e_time.pe.in);
    nested_in_prolog = __min__(nested_time(e_time.pe.in), e_time.pe.in - e_time.mpi.in);
}
void PET_Event::measure_cpu_parts()
{
    if (!parts_measured)
        return;
    if (!duration_from_records() || !has_nested() || get_event_type() == PET_EVENT_TYPE_COMPLETION) {
        cpu_prolog = event_parts.prolog - nested_in_prolog;
        cpu_epilog = event_parts.epilog - nested_in_epilog;
        return;
    }
    // down to the first and the last transfer of its records; the records that free requests transfer nothing
    for (size_t i = 0; i < nested_events.size(); i++) {
        const PET_Event *record = nested_events[i];
        if (record->cpu_prolog >= 0)
            cpu_prolog = record->e_time.func.in - e_time.func.in + record->cpu_prolog;
        if (cpu_prolog >= 0 || record->get_event_type() != PET_EVENT_TYPE_COMPLETION)
            break;
    }
    for (size_t i = nested_events.size(); i-- > 0;) {
        const PET_Event *record = nested_events[i];
        if (record->cpu_epilog >= 0)
            cpu_epilog = e_time.func.out - record->e_time.func.out + record->cpu_epilog;
        if (cpu_epilog >= 0 || record->get_event_type() != PET_EVENT_TYPE_COMPLETION)
            break;
    }
}
PEAT_Bool PET_Event::get_split_key(PET_Transports &t, PEAT_Rank &num_ranks, PEAT_Message_Size &size)
{
    if (is_persistent_init())
        return false;
    t = PET_TRANSPORT_COLLECTIVE;
    num_ranks = get_ranks_num();
    size = __max__(__max__(get_real_tx_bytes(), get_real_rx_bytes()), (PEAT_Message_Size)0);
    switch (get_event_type()) {
    case PET_EVENT_TYPE_TOR:
    case PET_EVENT_TYPE_TAR:
        if (static_cast<PET_ToR_Event *>(this)->moves_nothing())
            return false; // MPI_PROC_NULL: nothing is transferred
        t = static_cast<PET_ToR_Event *>(this)->get_pre_transport()->t_id;
        return true;
    case PET_EVENT_TYPE_COLLECTIVE:
    case PET_EVENT_TYPE_COMM:
        return true;
    case PET_EVENT_TYPE_COMPLETION:
        if (!duration_from_records() || static_cast<PET_Completion_Event *>(this)->is_request_release())
            return false;
        // fall through
    case PET_EVENT_TYPE_START:
        num_ranks = 0;
        size = (PEAT_Message_Size)static_cast<PET_Start_Event *>(this)->input_request_num;
        return true;
    default:
        return false;
    }
}
/* The transport of the rank is traced and no record of it is in this call: it transferred nothing and waited for nothing, all of it is cpu
   time. One-sided operations and collectives may move the data through the shared memory without a record, an operation started
   by MPI_Start(all) has no window of its own: nothing is known about those */
PEAT_Bool PET_Event::split_without_transfers()
{
    if (get_core()->no_estimation() || !get_core()->is_transport_traced(*this) || !transport_events.empty() || !init_ids.empty())
        return false;
    switch (get_event_type()) {
    case PET_EVENT_TYPE_TOR:
        if (static_cast<PET_ToR_Event *>(this)->moves_nothing())
            return false;
        break;
    case PET_EVENT_TYPE_COMPLETION:
        if (!duration_from_records() || static_cast<PET_Completion_Event *>(this)->is_request_release())
            return false;
        if (has_nested()) // its parts are around its records already
            return true;
        break;
    case PET_EVENT_TYPE_START:
        break;
    default:
        return false;
    }
    event_parts.prolog = e_time.mpi.duration();
    event_parts.meat = event_parts.epilog = 0;
    nested_in_prolog = __min__(nested_time(e_time.mpi.out), event_parts.prolog);
    return true;
}
PEAT_Bool PET_Event::split_by_profile()
{
    const PET_Function_Splitter *profile = get_core()->get_func_split();
    if (profile->empty() || get_core()->no_estimation())
        return false;
    // an operation started by MPI_Start(all) has the parts of the start: it has no record of its own
    PET_Event *call = !init_ids.empty() && starter_event ? starter_event : this;
    PET_Transports t;
    PEAT_Rank num_ranks;
    PEAT_Message_Size size;
    PET_Time_Parts parts;
    if (!call->get_split_key(t, num_ranks, size) || !profile->get_func_split(t, PET_Func_ID_Pair(call->func_id, call->parent_func_id), num_ranks, size, parts))
        return false;
    const PEAT_Clock length = e_time.mpi.duration();
    if (has_nested() && nested_is_own_work()) { // its records are its work: it begins with the first of them at the latest
        parts.prolog = __min__(parts.prolog, __max__(nested_events.front()->e_time.func.in - e_time.mpi.in, (PEAT_Clock)0));
        parts.epilog = __min__(parts.epilog, __max__(e_time.mpi.out - nested_events.back()->e_time.func.out, (PEAT_Clock)0));
    }
    const PEAT_Clock own = __max__(length - (nested_is_own_work() ? 0 : nested_time(e_time.mpi.out)), (PEAT_Clock)0);
    if (parts.cpu_duration() > own) { // the traced call was faster than the profile: nothing but cpu time
        parts.prolog = (PEAT_Clock)((PEAT_Ratio)own * parts.prolog / parts.cpu_duration());
        parts.epilog = own - parts.prolog;
    }
    if (has_nested() && !nested_is_own_work()) {
        // records of other calls stay where they ran: the prolog goes around those it meets
        PEAT_Clock left = parts.prolog, pos = e_time.mpi.in;
        for (const PET_Event *record : nested_events) {
            const PEAT_Clock code = record->e_time.func.in - pos;
            if (left <= code)
                break;
            left -= __max__(code, (PEAT_Clock)0);
            nested_in_prolog += record->e_time.func.out - __max__(record->e_time.func.in, pos);
            pos = record->e_time.func.out;
        }
        parts.prolog += nested_in_prolog;
        parts.epilog = __min__(parts.epilog, __max__(e_time.mpi.out - nested_events.back()->e_time.func.out, (PEAT_Clock)0));
        if (parts.cpu_duration() > length)
            parts.prolog = length - parts.epilog;
    }
    event_parts.prolog = parts.prolog;
    event_parts.epilog = parts.epilog;
    event_parts.meat = length - parts.cpu_duration();
    return true;
}
const char *PET_Event::parts_source() const
{
    if (get_core()->no_estimation() && !parts_measured)
        return "-";
    if (parts_measured)
        return duration_from_records() && has_nested() && get_event_type() != PET_EVENT_TYPE_COMPLETION ? "records" : "transport";
    return parts_from_profile ? "profile" : "option";
}
void PET_Event::split_by_polls()
{
    get_core()->build_transport_events_list(this);
    drop_transport_of_nested();
    const PEAT_Clock ut_length = ut_time.mpi.duration();
    PEAT_Clock first = PEAT_INVALID_CLOCK, last = PEAT_INVALID_CLOCK;
    for (const PET_Transport_Event &te : transport_events) {
        if (!te.is_any_tx() && !te.is_any_rx())
            continue;
        if (first < 0)
            first = te.ut_time.mpi.in - ut_time.mpi.in;
        last = __max__(last, te.ut_time.mpi.out - ut_time.mpi.in);
    }
    if (first < 0 || last > ut_length || ut_length <= 0)
        return;
    const PEAT_Ratio r = (PEAT_Ratio)e_time.mpi.duration() / (PEAT_Ratio)ut_length;
    event_parts.prolog = __min__(event_parts.prolog, (PEAT_Clock)(first * r));
    event_parts.epilog = __min__(event_parts.epilog, (PEAT_Clock)((ut_length - last) * r));
    event_parts.meat = e_time.mpi.duration() - event_parts.prolog - event_parts.epilog;
    parts_measured = true;
}
void PET_Event::scale_code_around_records(PEAT_Ratio ratio)
{
    // the records have scaled their own parts already, here they only move
    PET_Event::scale_cpu_part(ratio);
    PEAT_Clock sub_t = o_event_parts.prolog - event_parts.prolog;
    PEAT_Clock prev_out = 0;
    for (size_t i = 0; i < nested_events.size(); i++) {
        const PEAT_Clock code = i > 0 ? nested_events[i]->e_time.func.in - prev_out : 0;
        prev_out = nested_events[i]->e_time.func.out;
        if (code > 0)
            sub_t += code - (PEAT_Clock)(code * ratio);
        if (sub_t != 0)
            nested_events[i]->move_event(sub_t);
    }
}
void PET_Event::concatenate_event()
{
    if (duration_from_records() && has_nested()) { // the call ends with its last record
        const size_t size = nested_events.size();
        e_time.func.out = e_time.mpi.out = nested_events[size - 1]->e_time.func.out + event_parts.epilog;
        // a completion split by its polls waits already before the first record
        const PEAT_Bool by_polls = get_event_type() == PET_EVENT_TYPE_COMPLETION && (parts_measured || parts_from_profile);
        const PEAT_Clock first = by_polls ? e_time.mpi.in + event_parts.prolog : nested_events[0]->e_time.func.in;
        event_parts.meat = nested_meat(nested_events[size - 1]->e_time.func.out - first);
        if (event_parts.meat < 0) { // the nested records end before the prolog does: the prolog ends with them
            event_parts.prolog += event_parts.meat;
            event_parts.meat = 0;
            if (event_parts.prolog < 0)
                pet_throw_error(pet_core, this, NULL, "A nested record ends before its call begins\n");
        }
    }
    e_time.func.in = e_time.mpi.in;
    e_time.mpi.out = e_time.func.out = e_time.mpi.in + event_parts.prolog +
                                       event_parts.meat + event_parts.epilog;
    e_time.pe.in = e_time.mpi.in + event_parts.prolog;
    e_time.pe.out = e_time.mpi.out - event_parts.epilog;
    sub_t_ae = o_event_parts.duration() - event_parts.duration();
    sub_t_ae_t += sub_t_ae;

    if (driver_event == NULL && host_event == NULL && func_id != OMPT_PARALLEL_END_ID) {
        get_core()->update_active_event_chain(sub_t_ae, this);
    }
}
PEAT_Bool PET_Event::read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr)
{
    // basic info
    rank = r_rank;
    const int b = hdr.trace_payload; // first tsc on the trace-specific line
    if (trace_string.size() < static_cast<size_t>(b + 4))
        return false;
    ids = hdr.ids;
    thread_id = hdr.thread_id;
    // TSCs block
    if (get_core()->has_absolute_times()) { // what write_trace_line() writes
        extract(e_time.mpi.in, trace_string.at(b), 10);
        extract(e_time.mpi.out, trace_string.at(b + 1), 10);
        extract(e_time.pe.in, trace_string.at(b + 2), 10);
        extract(e_time.pe.out, trace_string.at(b + 3), 10);
        e_time.func = e_time.mpi;
    } else {
        extract(e_time.func.in, trace_string.at(b), 10);
        extract(e_time.mpi.in, trace_string.at(b + 1), 10);
        extract(e_time.mpi.out, trace_string.at(b + 2), 10);
        extract(e_time.func.out, trace_string.at(b + 3), 10);
        e_time.mpi.out = e_time.func.out - e_time.mpi.out;
    }
    /* clutch for ompt */
    if (e_time.mpi.in < 0) {
        e_time.mpi.in = 0;
    }
    if (e_time.mpi.out < e_time.mpi.in) {
        e_time.mpi.out = e_time.mpi.in;
    }
    if (e_time.func.out < e_time.mpi.out) {
        e_time.func.out = e_time.mpi.out;
    }

    if (get_core()->model_id.num_tscs == 6) {
        extract(e_time.pe.in, trace_string.at(b + 4), 10);
        extract(e_time.pe.out, trace_string.at(b + 5), 10);
    }
    for (int i = 0; i < (int)get_core()->model_id.num_addrs; i++) {
        PEAT_UID addr;
        extract(addr, trace_string.at(b + get_core()->model_id.num_tscs + get_core()->model_id.num_hwcs + i));
#ifdef TRANSLATE_UIDS
        addrs.addr[i] = get_core()->get_addr_by_id(rank, addr);
#else
        addrs.addr[i] = addr;
#endif
    }
    assign_cache_pointers();
    return true;
}

PET_Event *PET_Event::write_trace_line(File_Storage_GZ *gz_MPI, const char *annotation)
{
#ifdef REMOVE_T_OVERHEAD
    gz_MPI->printf(rank, "%s:%lld:%lld:%lld:%lld", header_str().c_str(),
                   e_time.mpi.in,
                   e_time.mpi.out,
                   e_time.pe.in,
                   e_time.pe.out);
#else
    gz_MPI->printf(rank, "%s:%lld:%lld:%lld:%lld:%lld:%lld", header_str().c_str(),
                   e_time.func.in,
                   e_time.mpi.in,
                   e_time.mpi.out,
                   e_time.func.out,
                   e_time.pe.in,
                   e_time.pe.out);
#endif
    for (int i = 0; i < (int)get_core()->model_id.num_addrs; i++) {
        gz_MPI->printf(rank, ":%lld", addrs.addr[i]);
    }
#if 1 // def _DEBUG
    /*
    PEAT_Clock total_uc_o = get_core()->stat.get_stat(Event_Set_Stat::tst_orig)[rank].uncovered_UR_length;
    PEAT_Clock total_uc_m = get_core()->stat.get_stat(Event_Set_Stat::tst_post)[rank].uncovered_UR_length;
    gzprintf(gz_MPI, ";  \t ef=%lld:of=%lld\t st=%lld:se=%lld:stt=%lld:ste=%lld:uo=%lld:ue=%lld:tuo=%lld:tue=%lld%s", event_parts.meat, o_event_parts.meat, sub_t_t, sub_t_ae, sub_t_t_t, sub_t_ae_t,uco_length, uc_length,
             total_uc_o, total_uc_m,"\n");
    */
    PEAT_Clock head = t_time.func.in - e_time.func.in;
    PEAT_Clock tail = t_time.func.out - e_time.func.out;
    PEAT_Ratio r = (PEAT_Ratio)o_event_parts.meat / (PEAT_Ratio)event_parts.meat;
    PEAT_Ratio r_t = (PEAT_Ratio)o_event_parts.duration() / (PEAT_Ratio)event_parts.duration();
    gz_MPI->printf(rank, ";  \t ef=%lld:of=%lld:r=%lf:%lf\t st=%lld:se=%lld(%lld):head=%lld:tail=%lld", event_parts.meat, o_event_parts.meat, r, r_t, sub_t_t, sub_t_ae, sub_t_ae_t, head, tail);
    gz_MPI->printf(rank, "\t pr=%lld>%lld:ep=%lld>%lld:in=%lld:wt=%lld:by=%s", o_event_parts.prolog, event_parts.prolog, o_event_parts.epilog, event_parts.epilog,
                   nested_in_prolog + nested_in_epilog, event_parts.stat.wait, parts_source());
    gz_MPI->printf(rank, " \t %s", global_func_id.name_by_idx(func_id));
    std::map<std::string, PEAT_LNum> transport_funcs;
    for (std::list<PET_Transport_Event>::const_iterator transport_event_it = transport_events.cbegin(); transport_event_it != transport_events.cend(); ++transport_event_it) {
        transport_funcs[global_func_id.name_by_idx(transport_event_it->func_id)] += transport_event_it->l_num_calls;
    }
    for (std::map<std::string, PEAT_LNum>::const_iterator transport_func_it = transport_funcs.cbegin(); transport_func_it != transport_funcs.cend(); ++transport_func_it) {
        gz_MPI->printf(rank, " %s(%lld)", transport_func_it->first.c_str(), transport_func_it->second);
    }
    gz_MPI->printf(rank, "%s\n", annotation);

    if (tail - head != sub_t_ae) {
        pet_throw_error(pet_core, this, NULL, "Moving length mismatch\n");
    }
#else
    gz_MPI->printf(rank, "%s\n", annotation);
#endif
    get_core()->events_processed[rank]++;
    is_written = true;
    return this;
}

PEAT_Clock PET_Event::get_user_code_length(PET_Event *prev_event)
{
    if (prev_event) {
        PEAT_Clock uc_len = e_time.func.in - prev_event->e_time.func.out;
        // assert(uc_len >= 0);
        if (uc_len < 0)
            uc_len = 0;
        return uc_len;
    }
    return 0;
}

PEAT_Bool PET_Event::query_release()
{
    update_pending();
    return pending_reason == pr_none;
}
PEAT_Bool PET_Event::release()
{
    return query_release();
}

PEAT_Bool PET_Event::update_pending()
{
    if (driver_event == NULL && host_event == NULL) {
        // if (prev_event == NULL) prev_event = get_core()->get_prev_event(this, false);
        PET_Event *p = get_thread()->get_first_event();
        if (p == this) {
            clear_reason(pr_not_on_top);
            return true;
        }
        set_reason(pr_not_on_top);
    }
    return false;
}

PEAT_Bool PET_Event::ready_to_estimate()
{
    if (is_compound() && !is_bound())
        return false;
    if (driver_event)
        return true;
    PET_Event *prev_event;
    if (host_event) {
        assert(container_event == NULL || container_event->is_initiated); // a nested record is asked only once its container runs
        prev_event = host_event->get_prev_child_event(this);
    } else {
        prev_event = get_prev_event(false);
    }
    PEAT_Bool response = true;
    if (prev_event) {
        if (prev_event->thread_id == thread_id) {
            response = prev_event->is_estimated(); // prev_event check
        } else {
            assert(prev_event->thread_id == 0);
            response = prev_event->ready_to_estimate() || prev_event->is_estimated(); // prev_event check if from thread 0
        }
    }

    response = response && is_bound();
    if (parallel_section_begin) {
        response = response && (get_parallel_section_end() != NULL);
    }
    if (is_compound() && response) { // the other members, and every record of it read and matched
        if (!bind_peers())
            return false;
        const std::vector<PET_Event *> &kids = child_iteration_list(); // nested records of every level
        for (size_t i = 0; i < kids.size(); i++) {
            if (kids[i] == NULL || !kids[i]->ready_to_bind() || !kids[i]->is_bound())
                return false;
        }
    }
    return response;
}
PEAT_Bool PET_Event::initiate()
{
    if (is_initiated || is_estimated()) {
        return true;
    }
#ifdef _PET_MPICH_EXTRA_PASS_
    if (func_id == MPIC_IRECV_ID)
        get_rank()->schedule_transfers[{get_comm(), get_recv_tag()}]++;
    if (func_id == MPIC_ISEND_ID && static_cast<PET_ToR_Event *>(this)->request != 0) // one without a request is over at once
        get_rank()->schedule_transfers[{get_comm(), get_send_tag()}]++;
#endif
    // place func start into estmation queue
    submit(e_time.mpi.in, EET_FUNC_START, this, this, NULL);
    is_initiated = true;
    return true;
}

PEAT_Bool PET_Event::estimate(Estimation_Event *event)
{
    /* Nested records come in two kinds. A call with a body of its own (a ToR, a local call) may hold records issued
       from progress inside it: it is estimated first and ends no earlier than the last of them. A call whose duration
       comes from its records (duration_from_records(): a collective, a completion) is split at once but concatenated from them
       when the last one is done; a completion with no records concludes by itself (PET_Completion_Event::estimate). */
    const PEAT_Bool from_records = duration_from_records() && (has_nested() || get_event_type() == PET_EVENT_TYPE_COMPLETION);
    switch (event->type) {
    case EET_FUNC_START:
        // assert(is_estimated() == false);
        if (is_estimated()) {
            pet_throw_error(pet_core, this, event, "Repeated Estimation Attempt.\n");
        }
        estimation_started = true;
        if (from_records) {
            split_event();
        } else if (!get_core()->no_estimation()) {
            split_event();
            concatenate_event();
            if (global_func_id.check_property(func_id, PEAT_PROP_CLASS_PROBE)) // a loop of MPI_Iprobe drives the progress as well
                release_held_arrivals(__max__(e_time.mpi.in + event_parts.prolog, event->start));
        }
        if (has_nested()) {
            initiate_nested(); // the records run one after another, see handle_nested_completed(); FUNC_END follows the last
        } else if (!from_records) {
            submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
        } else if (get_core()->no_estimation()) {
            finish_calculations = true;
            submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
        }
        break;
    case EET_FUNC_END:
        if (!estimation_started) {
            pet_throw_error(pet_core, this, event, "Function is not estimated.\n");
        }
        // assert(estimation_started);
        set_estimated();
        put_transport_event_stat();
        if (!from_records && get_completion_target()) {
            submit(event->start, EET_CHILD_COMPLETED, get_completion_target(), this, NULL);
        } else if (!init_ids.empty() && driver_event) { // started by MPI_Start(all), which waits for all it started
            submit(event->start, EET_NOTIFY, driver_event, this, NULL);
        }
        break;
    case EET_CHILD_COMPLETED:
        if (from_records) {
            if (!estimation_started) {
                pet_throw_error(pet_core, this, event, "Estimation not started.\n");
            }
            // moves the following records and starts the next one; when the last one is done the call ends
            if (handle_nested_completed(event) && nested_index_being_estimated >= (PEAT_Signed_Num)nested_events.size()) {
                if (get_event_type() != PET_EVENT_TYPE_COMPLETION) { // a completion concludes by itself
                    concatenate_event();
                    submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
                } else if (get_core()->no_estimation()) { // no messages are modelled to wait for: ends like one without records
                    finish_calculations = true;
                    submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
                }
            }
        } else if (handle_nested_completed(event) && nested_chain_done() && !finish_calculations) {
            const PEAT_Clock finish = get_nested_finish();
            if (finish > e_time.func.out) // the call ends with its last record: longer, and the events after it later
                grow_to(finish);
            finish_calculations = true;
            submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
        }
        break;
    case EET_PROGRESS_NOTIFY:
        if (from_records && !finish_calculations && estimation_started) {
            handle_progress_messages(__max__(e_time.mpi.in + event_parts.prolog, event->start), false);
        }
        break;
    case EET_NOTIFY:
        break;
    default:
        if (treat_as_local) { // a request with no completion in the trace (remove_orphans), yet its peer's transfer came
            pet_throw_error(pet_core, this, event, peat_format("Error: estimation cannot continue: {}({}) on rank {} has no completion in the trace, but a "
                                                                 "transfer of its peer reached it (completion calls excluded from tracing?).\n",
                                                                 global_func_id.name_by_idx(func_id), ids_str(), rank).c_str());
        } else {
            pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        }
        break;
    }
    if (from_records) { // what is running around it may proceed now
        PET_Event *current_event = get_current_event();
        if (current_event != NULL && current_event != this && current_event->host_event != this) {
            submit(event->start, EET_NOTIFY, current_event, this, NULL);
        }
        if (host_event && event->type != EET_FUNC_END) {
            submit(event->start, EET_NOTIFY, host_event, this, NULL);
        }
        if (driver_event && driver_event != host_event && driver_event != current_event) {
            submit(event->start, EET_NOTIFY, driver_event, this, NULL);
        }
    }
    get_core()->delete_ee_entry(event);
    return true;
}

void PET_Event::scale_event()
{
    scale_cpu_part(get_core()->get_mpi_cpu_ratio(rank));
    /*if (driver_event == NULL && host_event == NULL) {
        get_core()->update_active_event_chain(sub_t_ae, this);
        sub_t_applied = false;//clear this flag
    }*/
};

PET_Event *PET_Event::get_next_event()
{
    if (next_event)
        return next_event;
    PET_Event *evt = get_core()->get_next_event(this);
    return evt;
};

PET_Event *PET_Event::get_prev_event(PEAT_Bool reverse)
{
    if (prev_event)
        return prev_event;
    PET_Event *evt = get_core()->get_prev_event(this, thread_id, reverse, true);
#if 1 // def ASSUME_DIFFERENT_THREAD
    if (thread_id > 0) {
        PET_Event *evt_t0 = get_core()->get_prev_event(this, 0, reverse, true);
        if (evt == NULL) {
            prev_event = NULL;
            return evt_t0;
        }
        if (evt_t0) {
            if (func_id != OMPT_PARALLEL_END_ID && // not closiing parallel section
                get_parallel_section_begin() == NULL &&
                //(get_parallel_section_begin() == NULL || evt->func_id == OMPT_PARALLEL_END_ID) &&
                evt_t0->ids[0] > evt->ids[0]) {
                prev_event = NULL;
                return evt_t0;
            }
        }
    }
    if (evt)
        if (evt->thread_id == thread_id) {
            prev_event = evt;
            prev_event->next_event = this;
        }
#else
    prev_event = evt;
    if (evt) {
        prev_event->next_event = this;
    }
#endif
    return evt;
};

PEAT_Bool PET_Event::can_be_destroyed()
{
    const PET_Event *last_event = get_core()->get_last_event(this);
    if (last_event == this && !get_core()->is_rank_finished(rank))
        return false;
    if (remaining_ee_events > 0)
        return false;
    if (nested_ee_pending())
        return false; // a record inside it (of any kind of call) is still named by an estimation or progress event
    // its records go with it: the transfer of a nonblocking one may run on after the call around it, and so may its completion
    const std::vector<PET_Event *> &kids = child_iteration_list();
    for (size_t i = 0; i < kids.size(); i++) {
        if (kids[i] && kids[i]->can_be_destroyed() == false)
            return false;
    }
    return true;
}
PEAT_Bool PET_Event::nested_ee_pending() const
{
    for (size_t i = 0; i < nested_events.size(); i++) {
        if (nested_events[i]->remaining_ee_events > 0 || nested_events[i]->nested_ee_pending())
            return true;
    }
    return false;
}
PEAT_Bool PET_Event::is_bound() const
{
    if (!is_compound() || is_subtree_bound())
        return true;
    const std::vector<PET_Event *> &kids = child_iteration_list(); // includes nested records
    for (size_t i = 0; i < kids.size(); i++) {
        if (kids[i] == NULL || !kids[i]->is_bound())
            return false;
    }
    return true;
}
PEAT_Bool PET_Event::bind_own()
{
    return is_compound() ? is_bound() : true; // its records are bound by bind() first; a collective's is_bound() also needs all members read
}
PET_Event *PET_Event::get_estimated_event()
{
    if (is_compound() && nested_index_being_estimated >= 0 && nested_index_being_estimated < (PEAT_Signed_Num)nested_events.size())
        return nested_events[nested_index_being_estimated];
    return this;
}
PET_Event *PET_Event::query_request(PEAT_MPI_Request req)
{
    // not only of a compound call: MPI_Send, MPI_Recv, ... hold the records the progress engine issued inside them
    const std::vector<PET_Event *> &kids = child_iteration_list(); // includes nested records
    for (size_t i = 0; i < kids.size(); i++) {
        if (kids[i] == NULL)
            break; // this part is not yet filled
        PET_Event *found = kids[i]->query_request(req);
        if (found) // the child or a record inside it
            return found;
    }
    return NULL;
}
PEAT_Clock PET_Event::get_overlap() const
{
    PEAT_Clock total_overlap = 0;
    if (is_compound()) {
        const std::vector<PET_Event *> &kids = child_iteration_list();
        for (size_t i = 0; i < kids.size(); i++) {
            if (kids[i])
                total_overlap += kids[i]->get_overlap();
        }
    }
    return total_overlap;
}
PEAT_Clock PET_Event::get_transport() const
{
    PEAT_Clock total_transport = 0;
    if (is_compound()) {
        const std::vector<PET_Event *> &kids = child_iteration_list();
        for (size_t i = 0; i < kids.size(); i++) {
            if (kids[i])
                total_transport += kids[i]->get_transport();
        }
    }
    return total_transport;
}
PEAT_Rank PET_Event::get_rank_read_suggestion()
{
    if (!is_compound())
        return PEAT_ERROR_INVALID_PARAM;
    const std::vector<PET_Event *> &kids = child_iteration_list();
    for (size_t i = 0; i < kids.size(); i++) {
        if (kids[i] && !kids[i]->is_bound())
            return kids[i]->get_rank_read_suggestion();
    }
    pet_warning(get_core(), this, "Unable to select rank to read.\n");
    return PEAT_ERROR_INVALID_PARAM;
}
PEAT_Clock PET_Event::get_centre_code(Event_Set_Stat::t_stat_type t)
{
    if (!is_compound())
        return 0;
    int size = (int)nested_events.size();
    PEAT_Clock centre_code = 0;
    switch (t) {
    case Event_Set_Stat::tst_orig:
        for (int i = 0; i < size - 1; i++) {
            centre_code += nested_events[i + 1]->o_time.func.in - nested_events[i]->o_time.func.out;
        }
        break;
    case Event_Set_Stat::tst_trc:
        for (int i = 0; i < size - 1; i++) {
            centre_code += nested_events[i + 1]->t_time.func.in - nested_events[i]->t_time.func.out;
        }
        break;
    case Event_Set_Stat::tst_post:
        for (int i = 0; i < size - 1; i++) {
            centre_code += nested_events[i + 1]->e_time.func.in - nested_events[i]->e_time.func.out;
        }
        break;
    }
    if (size > 1)
        centre_code /= size;
    return centre_code;
}
void PET_Event::post_read_event()
{
    if (!is_compound())
        return;
    // the depth 0 records of one call: an overlap here is a partial one (neither record contains the other),
    // which a single thread cannot produce: clip and warn
    int size = (int)nested_events.size();
    if (size > 1) {
        for (int i = size - 1; i > 0; i--) {
            if (nested_events[i - 1]->t_time.func.out > nested_events[i]->t_time.func.in) { // correct overlapped events
                pet_warning(get_core(), this, "Partially overlapped collective transfer records detected\n");
                nested_events[i - 1]->t_time.func.out = nested_events[i]->t_time.func.in;
                nested_events[i - 1]->e_time.func.out = nested_events[i]->e_time.func.in;
                nested_events[i - 1]->t_time.mpi.out = nested_events[i]->t_time.mpi.in;
                nested_events[i - 1]->e_time.mpi.out = nested_events[i]->e_time.mpi.in;
                nested_events[i - 1]->ut_time.func.out = nested_events[i]->ut_time.func.in;
                // ut_time.mpi.out ?
            }
        }
    }
}

/* Takes the tracer's time out of this call and its nested records: what the stamps show and the cost of a record that they miss
   (get_record_cost()): the inner one from both ends of the window of the call, the outer one from the code after a nested record, at most
   what is there */
PEAT_Clock PET_Event::remove_tractor_overhead(PEAT_Clock *prolog_overhead, const PET_Event *parent)
{
    // a record without a prolog and an epilog has the times of somebody else (a GPU activity) or no length
    if (e_time.mpi.in > e_time.func.in || e_time.func.out > e_time.mpi.out) {
        PEAT_Clock inner = 0, outer = 0;
        get_core()->get_record_cost(func_id, parent ? parent->func_id : func_id, inner, outer);
        if (inner > 0) {
            PEAT_Clock head = inner / 2, tail = inner - head;
            const PEAT_Clock window = __max__(e_time.mpi.out - e_time.mpi.in, (PEAT_Clock)0);
            if (nested_events.empty()) {
                head = __min__(head, window / 2);
                tail = __min__(tail, window - head);
            } else { // the nested records stay in the window
                head = __min__(head, __max__(nested_events.front()->e_time.func.in - e_time.mpi.in, (PEAT_Clock)0));
                tail = __min__(tail, __max__(e_time.mpi.out - nested_events.back()->e_time.func.out, (PEAT_Clock)0));
            }
            e_time.mpi.in += head; // now a part of the prolog and of the epilog
            e_time.mpi.out -= tail;
            if (e_time.pe > 0) {
                e_time.pe.in = __max__(e_time.pe.in, e_time.mpi.in);
                e_time.pe.out = __min__(e_time.pe.out, e_time.mpi.out);
            }
        }
    }
    PEAT_Clock prolog = e_time.mpi.in - e_time.func.in, epilog = e_time.func.out - e_time.mpi.out;
    e_time.mpi.move(prolog);
    if (e_time.pe > 0)
        e_time.pe.move(prolog);
    if (prolog_overhead)
        *prolog_overhead = prolog;
    e_time.func.adjust(prolog + epilog);
    sub_t_t = prolog + epilog;
    sub_t_t_t = get_core()->get_tractor_overhead(rank);
    // the colt records that ran inside this call: their tool overhead was spent inside it as well
    PEAT_Clock total = prolog + epilog, ct_overhead = 0;
    PEAT_Num size = nested_events.size();
    for (PEAT_Num i = 0; i < size; i++) {
        PET_Event *child = nested_events[i];
        child->move_event(prolog); // the mpi window of this call moved by its prolog
        PEAT_Clock cp_overhead = 0;
        PEAT_Clock overhead = child->remove_tractor_overhead(&cp_overhead, this);
        child->sub_t_t = overhead;
        for (PEAT_Num j = i + 1; j < size; j++) {
            nested_events[j]->move_event(overhead);
        }
        ct_overhead += overhead;
        child->sub_t_t_t = get_core()->get_tractor_overhead(rank) + ct_overhead + prolog;
        // the unstamped cost of the record, in the code up to the next record (not moved by the prolog yet) or to the end of
        // the call (not shortened by the overhead of the record yet)
        const PEAT_Clock code_after = (i + 1 < size ? nested_events[i + 1]->e_time.func.in - prolog : e_time.mpi.out - overhead) - child->e_time.func.out;
        PEAT_Clock inner = 0, unstamped = 0;
        get_core()->get_record_cost(child->func_id, func_id, inner, unstamped);
        unstamped = __min__(unstamped, __max__(code_after, (PEAT_Clock)0));
        for (PEAT_Num j = i + 1; j < size; j++) {
            nested_events[j]->move_event(unstamped);
        }
        ct_overhead += unstamped;
        overhead += unstamped;
        e_time.mpi.adjust(overhead);
        e_time.func.adjust(overhead);
        if (e_time.pe > 0)
            e_time.pe.adjust(overhead);
        total += overhead;
    }
    t_time = e_time;
    return total;
}
PEAT_Bool PET_Event::safe_to_delete()
{
    PET_Event *next_event = get_next_event();
    if (next_event) {
        return is_written && next_event->is_written;
    } else {
        return is_written && get_core()->is_rank_finished(rank);
    }
};

PEAT_Bool PET_Event::set_estimated()
{
    clear_reason(pr_event_not_estimated);
#if 0	
	if (driver_event == NULL && host_event == NULL && get_event_type() != PET_EVENT_TYPE_OMPT) {
		get_core()->fill_next_event(this);
	}
#endif
    finish_calculations = true;
    return true;
}
PEAT_Bool PET_Event::clear_estimated()
{
    set_reason(pr_event_not_estimated);
    //	finish_calculations = false;
    return true;
}

PEAT_Bool PET_Event::submit(PEAT_Clock clk_start, Estimation_Event *event)
{
    if (event) {
        event->start = clk_start;
        event->submiter = this;
    }
    get_core()->insert_ee_entry(event);
    return true;
}

PEAT_Bool PET_Event::submit(PEAT_Clock clk_start, Estimation_Event_Type t, PET_Event *owner, PET_Event *submiter, TE_Event *info)
{
    Estimation_Event evt;
    evt.start = clk_start;
    evt.owner = owner;
    evt.type = t;
    evt.submiter = submiter;
    if (info) {
        evt.info = *info;
        evt.info.owner = this; // ugly hack
    }
    get_core()->insert_ee_entry(&evt);
    return true;
}

PEAT_Bool PET_Event::post(PEAT_Clock clk_start, Estimation_Event_Type t, PET_Event *owner, PET_Event *submiter, TE_Event *info)
{
    Estimation_Event evt;
    evt.start = clk_start;
    evt.owner = owner;
    evt.type = t;
    evt.submiter = submiter;
    if (info) {
        evt.info = *info;
        evt.info.owner = this; // ugly hack
    }
    get_core()->insert_progress_ee_entry(&evt);
    return true;
}
PEAT_Bool PET_Event::split_event()
{
    if (event_parts.duration() > 0)
        return true;
    if (duration_from_records() && has_nested())
        return split_from_records();
    get_core()->build_transport_events_list(this);
    const PEAT_Bool nested_transport = drop_transport_of_nested();
    get_bounds();
    fit_bounds_to_nested(nested_transport);
    if (e_time.pe.in > 0) {
        if (e_time.pe.in < e_time.mpi.in) {
            pet_throw_error(pet_core, this, NULL, peat_format("PE Time (in) is outside function time bounds. ({})\n", e_time.mpi.out - e_time.pe.out).c_str());
            e_time.pe.in = e_time.mpi.in;
        }
        if (e_time.pe.out > e_time.mpi.out) {
            pet_throw_error(pet_core, this, NULL, peat_format("PE Time (out) is outside function time bounds. ({})\n", e_time.pe.out - e_time.mpi.out).c_str());
            e_time.pe.out = e_time.mpi.out;
        }
        event_parts.prolog = e_time.pe.in - e_time.mpi.in;
        event_parts.epilog = e_time.mpi.out - e_time.pe.out;
        event_parts.meat = e_time.mpi.duration() - event_parts.prolog - event_parts.epilog;
        parts_measured = true;
        measure_cpu_parts();
    } else if (split_without_transfers()) {
        parts_measured = true; // no sample for the profile: without measure_cpu_parts()
    } else if (split_by_profile()) {
        parts_from_profile = true;
    } else {
        switch (get_core()->globals.part_receiver) {
        case PET_Part_Receiver_PROLOG:
            event_parts.prolog = e_time.mpi.duration();
            event_parts.meat = event_parts.epilog = 0;
            nested_in_prolog = __min__(nested_time(e_time.mpi.out), event_parts.prolog);
            break;
        case PET_Part_Receiver_MEAT:
            event_parts.meat = e_time.mpi.duration();
            event_parts.prolog = event_parts.epilog = 0;
            break;
        case PET_Part_Receiver_EPILOG:
            event_parts.epilog = e_time.mpi.duration();
            event_parts.meat = event_parts.prolog = 0;
            nested_in_epilog = __min__(nested_time(e_time.mpi.out), event_parts.epilog);
            break;
        default:
            pet_throw_error(get_core(), this, NULL, "Wrong Receiver Part.\n");
            break;
        }
    }

    o_event_parts = event_parts;
    o_time.pe.in = o_time.mpi.in + o_event_parts.prolog;
    o_time.pe.out = o_time.mpi.out - o_event_parts.epilog;
    scale_event();
    return true;
}
PEAT_Bool PET_Event::get_bounds()
{
    const PEAT_Ratio r = get_ut_ratio();
    for (std::list<PET_Transport_Event>::const_iterator transport_event_it = transport_events.cbegin(); transport_event_it != transport_events.cend(); ++transport_event_it) {
        if (transport_event_it->is_any_tx() || transport_event_it->is_any_rx()) {
            PEAT_Clock d = transport_event_it->ut_time.mpi.in - ut_time.mpi.in;
            PEAT_Clock d2 = ut_time.mpi.out - transport_event_it->ut_time.mpi.out;
            if (d >= 0 && d2 >= 0) {
                // assert( d >= 0 );
                // assert( d2 >= 0 );
                if (t_time.pe.in <= 0) {
                    t_time.pe.in = t_time.func.in + (PEAT_Clock)(d * r);
                    e_time.pe.in = e_time.func.in + (PEAT_Clock)(d * r);
                }
                t_time.pe.out = t_time.func.out - (PEAT_Clock)(d2 * r);
                e_time.pe.out = e_time.func.out - (PEAT_Clock)(d2 * r);
            }
        } else {
            pet_warning(pet_core, this, "Unclassified transport event.\n");
        }
    }
    return true;
}
PEAT_Clock PET_Event::scale_cpu_part_with_records(PEAT_Ratio ratio)
{
    // the own cpu parts, then every record and the cpu code between them; the following records move accordingly
    PEAT_Clock total_adj = PET_Event::scale_cpu_part(ratio);
    PEAT_Clock first_adj = o_event_parts.prolog - event_parts.prolog;
    const size_t size = nested_events.size();
    for (size_t j = 0; j < size; j++) {
        nested_events[j]->move_event(first_adj);
    }
    for (size_t i = 0; i < size; i++) {
        PEAT_Clock cpu_code_bitween_calls = i > 0 ? nested_events[i]->e_time.mpi.in - nested_events[i - 1]->e_time.mpi.out : 0;
        PEAT_Clock cpu_code_adj = cpu_code_bitween_calls - (PEAT_Clock)(cpu_code_bitween_calls * ratio);
        PEAT_Clock adj_t = nested_events[i]->scale_cpu_part(ratio);
        adj_t += cpu_code_adj;
        for (size_t j = i; j < size; j++) {
            nested_events[j]->move_event(cpu_code_adj);
        }
        event_parts.meat -= adj_t;
        total_adj += adj_t;
    }
    return total_adj;
}
PEAT_Clock PET_Event::scale_cpu_part(PEAT_Ratio ratio)
{
    PEAT_Clock old_prolog_length = event_parts.prolog;
    PEAT_Clock old_epilog_length = event_parts.epilog;
    PEAT_Clock old_transport_length = event_parts.meat;

    // nested records scale themselves
    PEAT_Clock new_prolog_length = (PEAT_Clock)(ratio * (old_prolog_length - nested_in_prolog)) + nested_in_prolog;
    PEAT_Clock new_epilog_length = (PEAT_Clock)(ratio * (old_epilog_length - nested_in_epilog)) + nested_in_epilog;
    PEAT_Clock new_transport_length = old_transport_length;
    PEAT_Clock prolog_adjustment = old_prolog_length - new_prolog_length;
    PEAT_Clock transport_adjustment = old_transport_length - new_transport_length;
    PEAT_Clock epilog_adjustment = old_epilog_length - new_epilog_length;
    return event_parts.adjust(prolog_adjustment, transport_adjustment, epilog_adjustment);
};

PEAT_Bool PET_Event::guess_blocking() const
{
    for (std::list<PET_Transport_Event>::const_iterator transport_event_it = transport_events.cbegin(); transport_event_it != transport_events.cend(); ++transport_event_it) {
        if (transport_event_it->is_send() || transport_event_it->is_wait() || transport_event_it->is_test() || transport_event_it->is_poll() || transport_event_it->is_notify()) {
            return true;
        }
    }
    return false;
}

PET_Event *PET_Event::get_prev_child_event(PET_Event *event)
{
    /* the record before event on its level: the previous record of its container (records come in the order of their
       starts); NULL for the first record of a container */
    const std::vector<PET_Event *> &siblings = event->container_event ? event->container_event->nested_events : nested_events;
    for (size_t event_index = 1; event_index < siblings.size(); event_index++) {
        if (siblings[event_index] == event)
            return siblings[event_index - 1];
    }
    return NULL;
}

/* child iteration of a compound call: every record (nested ones included) in trace order; a call of another kind has none */
PET_Event *PET_Event::get_first_child_event()
{
    const std::vector<PET_Event *> &kids = child_iteration_list();
    if (!is_compound() || kids.empty())
        return this;
    int_event_index = 0;
    if (int_event_index >= kids.size() || kids.at(int_event_index) == NULL)
        return this;
    return kids.at(int_event_index);
}

PET_Event *PET_Event::get_last_child_event()
{
    const std::vector<PET_Event *> &kids = child_iteration_list();
    if (!is_compound() || kids.empty())
        return this;
    int_event_index = kids.size() - 1;
    if (int_event_index >= kids.size() || kids.at(int_event_index) == NULL)
        return this;
    return kids.at(int_event_index);
}

PET_Event *PET_Event::get_next_child_event()
{
    const std::vector<PET_Event *> &kids = child_iteration_list();
    if (!is_compound() || kids.empty())
        return this;
    int_event_index++;
    if (int_event_index >= kids.size() || kids.at(int_event_index) == NULL)
        return this;
    return kids.at(int_event_index);
}

PET_Event *PET_Event::get_prev_child_event()
{
    const std::vector<PET_Event *> &kids = child_iteration_list();
    if (!is_compound())
        return this;
    int_event_index--;
    if (int_event_index >= kids.size() || kids.at(int_event_index) == NULL)
        return this;
    return kids.at(int_event_index);
}

PEAT_Bool PET_Event::polls() const
{
    if (get_core()->get_pe_type() > 0) // every call does
        return func_id != MPI_REQUEST_FREE_ID && func_id != MPI_CANCEL_ID;
    if (get_event_type() == PET_EVENT_TYPE_COMPLETION && !driver_event)
        return func_id != MPI_REQUEST_FREE_ID && func_id != MPI_CANCEL_ID; // MPI_Test* too, though it does not block
    if (global_func_id.check_property(func_id, PEAT_PROP_CLASS_PROBE)) // so does MPI_Iprobe
        return true;
    return get_event_type() != PET_EVENT_TYPE_START && !(driver_event && driver_event->get_event_type() == PET_EVENT_TYPE_START) &&
           !global_func_id.check_property(func_id, PEAT_PROP_NON_BLOCK) && init_ids.empty();
}
PEAT_Bool PET_Event::rank_polls()
{
    if (get_core()->get_pe_type() == 2) // the progress needs no call
        return true;
    for (const PET_Thread *thread : get_rank()->threads) {
        const PET_Event *call = thread ? thread->event_being_estimated : NULL;
        if (call && call != this && call->polls() && call->is_running()) // picked as the next call of its thread, it may not have begun yet
            return true;
    }
    return false;
}
PEAT_Bool PET_Event::rank_in_call() const
{
    if (get_core()->get_pe_type() == 2)
        return true;
    for (const PET_Thread *thread : get_rank()->threads) {
        const PET_Event *call = thread ? thread->event_being_estimated : NULL;
        if (call && call->polls() && call->is_running())
            return true;
    }
    return false;
}
void PET_Event::release_held_arrivals(PEAT_Clock clk)
{
    std::vector<PET_ToR_Event *> held;
    held.swap(get_rank()->held_arrivals);
    for (PET_ToR_Event *evt : held) {
        if (evt->is_rdv(PET_DIRECTION_RX))
            submit(clk, EET_CTS, evt, this, NULL);
        else if (evt->is_answered(PET_DIRECTION_RX))
            submit(clk, EET_ACK, evt, this, NULL);
        else
            evt->handle_arrived(clk);
    }
}
PEAT_Num PET_Event::handle_progress_messages(PEAT_Clock clk, PEAT_Bool just_check)
{
    if (!get_rank()->held_arrivals.empty() && polls() && (rank_polls() || get_thread()->event_being_estimated == this))
        release_held_arrivals(clk);
    Estimation_Event *evt;
    PEAT_Num num_event_submitted = 0;
    PEAT_Bool can_handle_progress = !(driver_event ? driver_event->is_estimated() : is_estimated());
    if (can_handle_progress) {
        PEAT_Clock &last_progress_notify = get_rank()->last_progress_notify;
        do {
            evt = get_core()->get_progress_ee_event(this);
            if (evt) {
                Estimation_Event tmp_evt = *evt;
                if (evt->start <= clk) {
                    get_core()->delete_progress_ee_entry(evt);
                    evt = &tmp_evt;
                    submit(clk, evt);
                    num_event_submitted++;
                } else {
                    if (num_event_submitted > 0 || last_progress_notify >= evt->start || just_check)
                        break;
                    tmp_evt.type = EET_PROGRESS_NOTIFY;
                    submit(tmp_evt.start, &tmp_evt);
                    last_progress_notify = tmp_evt.start;
                    break;
                };
            }
        } while (evt);
    }
    return num_event_submitted;
}

PEAT_Num PET_Event::ping_progress(Estimation_Event *evt)
{
    /* the progress engine is the rank's: any call of the rank running now may drive it, the one of this thread first.
       With no call running on the rank (its threads idle) the next call entering MPI handles it on its start. */
    PET_Event *current_event = get_current_event();
    if (current_event == NULL) {
        const std::vector<PET_Thread *> &threads = get_rank()->threads;
        for (size_t i = 0; i < threads.size() && current_event == NULL; i++) {
            if (threads[i])
                current_event = threads[i]->event_being_estimated;
        }
    }
    if (current_event != NULL && current_event != this) {
        Estimation_Event tmp_evt = *evt;
        tmp_evt.owner = current_event;
        tmp_evt.submiter = this;
        submit(evt->start, &tmp_evt);
    }
    return 0;
}

PEAT_Bool PET_Event::put_transport_event_stat()
{
    PET_Event_Type event_type = get_event_type();
    PEAT_Clock pe_entry = o_time.pe.in;
    PEAT_Clock pe_exit = o_time.pe.out;
    PEAT_Num inter;
    if ((event_type == PET_EVENT_TYPE_TOR || event_type == PET_EVENT_TYPE_TAR) && static_cast<PET_ToR_Event *>(this)->moves_nothing())
        return false; // MPI_PROC_NULL: no transport was used
    switch (event_type) {
    case PET_EVENT_TYPE_TOR: {
        PET_ToR_Event *tor_event = static_cast<PET_ToR_Event *>(this);
        PEAT_Node peer_node = tor_event->get_core()->get_ptp()->get_tgt_node(tor_event->peer_rank);
        if (node != peer_node) {
            // internode statistic
            inter = 1;
        } else {
            // intranode statistic
            inter = 0;
        }
    } break;
    case PET_EVENT_TYPE_TAR: {
        PET_TaR_Event *tar_event = static_cast<PET_TaR_Event *>(this);
        PEAT_Node peer_node = tar_event->get_core()->get_ptp()->get_tgt_node(tar_event->check_rx() ? tar_event->get_src() : tar_event->get_dest());
        if (node != peer_node) {
            // internode statistic
            inter = 1;
        } else {
            // intranode statistic
            inter = 0;
        }
    } break;
    case PET_EVENT_TYPE_COLLECTIVE:
    case PET_EVENT_TYPE_COMPLETION:
    case PET_EVENT_TYPE_START:
        inter = 2; // mixed
        break;
    default:
        return false;
    }
    if (pe_entry > 0 && pe_exit > 0) {
        pe_entry -= o_time.mpi.in;
        pe_exit = o_time.mpi.out - pe_exit;
#pragma omp critical(pet_stat) // the statistics are shared by the threads of all nodes
        {
            Function_Environment &func_env_r = get_core()->transport->func_env[inter][func_id];
            func_env_r.entry.fill(pe_entry);
            func_env_r.exit.fill(pe_exit);
        }
    }
    return true;
}

PET_OMPT_Event *PET_Event::get_parallel_section_begin()
{
    return parallel_section_begin;
}

PET_OMPT_Event *PET_Event::get_parallel_section_end()
{
    if (parallel_section_begin == NULL)
        return NULL;
    return parallel_section_begin->get_parallel_section_end();
}
