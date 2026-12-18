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
#include <cctype>
#include <errno.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits.h>
#include <numeric> //std::accumulate
#include <set>
#include <sstream>
#include <stdexcept>
#include <stdlib.h>

#include "pet_core.h"
#include "stat.h"
#include "utils.h"

#ifdef PEAT_MPI
#include <mpi.h>
#endif

/* A started persistent collective runs as its nonblocking counterpart: MPI_Allreduce_init -> MPI_Iallreduce,
   MPI_Allreduce_init_c -> MPI_Iallreduce_c, MPI_Neighbor_allgather_init -> MPI_Ineighbor_allgather. */
static PEAT_MPI_Func_ID started_collective_func(PEAT_MPI_Func_ID init_func)
{
    std::string name = global_func_id.name_by_idx(init_func);
    const PEAT_Bool large_count = name.size() > 7 && name.compare(name.size() - 7, 7, "_init_c") == 0;
    const size_t suffix = large_count ? 7 : 5;
    if (name.compare(0, 4, "MPI_") != 0 || name.size() <= 4 + suffix || (!large_count && name.compare(name.size() - 5, 5, "_init") != 0))
        return TMPI_FUNC_ID_NONE;
    std::string base = name.substr(4, name.size() - 4 - suffix);
    base[0] = static_cast<char>(tolower(base[0]));
    return global_func_id.idx_by_name(("MPI_I" + base + (large_count ? "_c" : "")).c_str());
}

/* A standalone MPI_Ixxx adopted by its completion left the active list then (remove_entry) but stays in its rank's
   pairing list, where peers and request lookups still find it; it goes from there when the completion deletes it,
   or remove_orphans/find_event_by_request walk a freed event. */
static void delete_adopted_event(PET_Event *evt)
{
    PET_Rank *pet_rank = evt->get_rank();
    if (pet_rank)
        pet_rank->remove_pre_entry(evt);
    delete evt;
}

static PEAT_Bool is_p2p(const PET_Event *evt) // a ToR one (TaR: MPI_Isendrecv*), not a collective
{
    return evt->get_event_type() == PET_EVENT_TYPE_TOR || evt->get_event_type() == PET_EVENT_TYPE_TAR;
}

void PET_Start_Event::add_started(PEAT_MPI_Request req, PET_Event *evt, PEAT_Num index)
{
    PET_Request entry;
    entry.request = req;
    entry.event = evt;
    entry.index = index;
    entry.adopted = true;
    entry.driven = true;
    started.push_back(entry);
}

void PET_Start_Event::adopt_started(PET_Request &entry)
{
    entry.adopted = true;
    entry.driven = true;
}

PEAT_Num PET_Start_Event::adopted_from(PEAT_Num i, int step) const
{
    for (PEAT_Signed_Num k = (PEAT_Signed_Num)i; k >= 0 && k < (PEAT_Signed_Num)started.size(); k += step) {
        if (started[k].adopted)
            return (PEAT_Num)k;
    }
    return (PEAT_Num)-1;
}

PEAT_Bool PET_Start_Event::any_driven() const
{
    for (size_t i = 0; i < started.size(); i++)
        if (started[i].driven)
            return true;
    return false;
}

PET_Event *PET_Start_Event::driven_by_request(PEAT_MPI_Request req, PEAT_Bool p2p, PEAT_Bool open_only) const
{
    for (size_t i = 0; i < started.size(); i++) {
        if (started[i].driven && started[i].request == req && is_p2p(started[i].event) == p2p &&
            (!open_only || started[i].event->get_completion() == NULL))
            return started[i].event;
    }
    return NULL;
}

PET_Start_Event::~PET_Start_Event()
{
    //	if (!is_colt()) { // for collective transfers those functions are deleted by "head" collective destructor
    shutdown_initiated = true;
    std::set<PET_Event *> done; // a handle used again may bring the same event twice
    for (size_t i = 0; i < started.size(); i++) {
        PET_Event *evt = started[i].event;
        if (!started[i].adopted || evt == NULL || done.count(evt))
            continue;
        done.insert(evt);
        if (evt->host_event == NULL) {
            delete_adopted_event(evt); // standalone MPI_Ixxx: owned by this completion
        } else {
            evt->notify_before_destroy(this); // collective transfer: owned by its container
        }
    }
}

/* the operations it starts run inside this call: they take its times (the copies of their inits have none) */
void PET_Start_Event::set_times()
{
    for_each_started([this](PET_Event *evt) {
        evt->e_time = e_time;
        evt->t_time = t_time;
        evt->o_time = o_time;
        evt->ut_time = ut_time;
    });
}
PET_Event *PET_Start_Event::write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind)
{
    write_function_head(gz_MPI);
    gz_MPI->printf(rank, ":%d:%d:%d", input_request_num, triggered_request_num, flag);
    gz_MPI->printf(rank, ":%llx", addr);
    for (int i = 0; i < input_request_num; i++) {
        gz_MPI->printf(rank, ":%llx", input_requests[i]);
    }
    for_each_started([gz_bind](PET_Event *evt) { evt->write_bind(gz_bind); });
    gz_MPI->printf(rank, "\n");
    write_trace_line(gz_MPI);
    write_nested_records(gz_MPI, gz_bind); // progress engine records issued inside this call
    return this;
}

PEAT_Bool PET_Start_Event::bind_own()
{
    if (!is_all_bound) {
        PEAT_Bool peers_required = false;
        for_each_started([&peers_required](PET_Event *evt) {
            if (!evt->is_bound()) { // a started collective: until every member's start is read
                evt->bind();
                peers_required = peers_required || !evt->is_bound();
            }
        });
        is_all_bound = !peers_required;
    }
    return is_all_bound;
}

void PET_Start_Event::handle_event(Estimation_Event *event)
{
    switch (event->type) {
    case EET_FUNC_START:
        if (!estimation_started) {
            set_times();
            estimation_started = true;
            if (get_core()->no_estimation()) {
                // concatenate_event();
                finish_calculations = true;
                submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
            } else {
                split_event();
                for_each_started([this, event](PET_Event *evt) { submit(event->start, EET_FUNC_START, evt, this, NULL); });
                initiate_nested(); // the transfers the started collectives issue right away run inside this call
            }
        }
        break;
    case EET_CHILD_COMPLETED: // one of those transfers is done: the next one follows it
        if (!handle_nested_completed(event)) {
            pet_throw_error(pet_core, this, event, "Unknown child completed.\n");
        }
        break;
    case EET_FUNC_END:
        // assert(estimation_started);
        if (!estimation_started) {
            pet_throw_error(pet_core, this, event, "Function is not estimated.\n");
        }
        set_estimated();
        put_transport_event_stat();
        break;

    case EET_RTS:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    case EET_RTS_RECV_NOTIFY:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    case EET_RTS_RECV:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    case EET_CTS:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    case EET_CTS_RECV:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    case EET_CTS_RECV_NOTIFY:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    case EET_MSG_TX:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    case EET_MSG_RECV:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    case EET_MSG_RECV_NOTIFY:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    case EET_ACK_RECV_NOTIFY:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    case EET_ACK_RECV:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;

    case EET_PROGRESS_NOTIFY:
        break;
        break;
    case EET_NOTIFY:
        break;
    default:
        pet_throw_error(pet_core, this, event, "Inappropriate  Code.\n");
        // assert(0);
        break;
    }
    get_core()->delete_ee_entry(event);
}

PEAT_Bool PET_Start_Event::ready_to_estimate()
{
    return find_started([](PET_Event *evt) { return !evt->ready_to_estimate(); }) == NULL;
}
PEAT_Bool PET_Start_Event::remove_event(PET_Event *evt)
{
    PEAT_Num found = 0;
    for (size_t i = 0; i < started.size(); i++) {
        if (started[i].driven && started[i].event == evt) {
            started[i].driven = false; // a completion took it over
            found++;
        }
    }
    if (found != 1) {
        pet_throw_error(pet_core, this, NULL, "The operation a completion takes over is not driven by its start.\n");
    }
    return true;
}

PEAT_Bool PET_Start_Event::safe_to_delete()
{
    PEAT_Bool is_safe = is_written && !any_driven() && PET_Event::safe_to_delete();
    return is_safe;
}

PEAT_Bool PET_Start_Event::can_be_destroyed()
{
    if (find_started([](PET_Event *evt) { return !evt->can_be_destroyed(); }))
        return false;
    // an operation its completion took over is not driven by this call any more, but the destructor still deletes it
    for (size_t i = 0; i < started.size(); i++) {
        PET_Event *evt = started[i].event;
        if (started[i].adopted && !started[i].driven && evt && evt->host_event == NULL && !evt->can_be_destroyed())
            return false;
    }
    return PET_Event::can_be_destroyed();
}

PET_Event *PET_Start_Event::get_real_event(PET_Event *evt)
{
    return driven_by_request(evt->get_mpi_request(), true);
}
PEAT_Rank PET_Start_Event::get_rank_read_suggestion()
{
    PET_Event *unbound = find_started([](PET_Event *evt) { return !evt->is_bound(); });
    return unbound ? unbound->get_rank_read_suggestion() : rank;
}
void PET_Start_Event::concatenate_event()
{
#if 1
    PET_Local_Event::concatenate_event();
#else
    if (func_id == MPI_REQUEST_FREE_ID) {
        PET_Local_Event::concatenate_event();
    } else {
        e_time.func.in = e_time.mpi.in;
        e_time.mpi.out = e_time.func.out = e_time.mpi.in + event_parts.prolog +
                                           event_parts.meat + event_parts.epilog;
        e_time.pe.in = e_time.mpi.in + event_parts.prolog;
        e_time.pe.out = e_time.mpi.out - event_parts.epilog;

        PEAT_Clock sub_t = o_event_parts.prolog - event_parts.prolog +
                           o_event_parts.meat - event_parts.meat +
                           o_event_parts.epilog - event_parts.epilog;
        sub_t_ae = sub_t;
        sub_t_ae_t += sub_t_ae;
        if (driver_event == NULL && host_event == NULL) {
            get_core()->update_active_event_chain(sub_t_ae, this);
        }
    }
#endif
    return;
}
PET_Event *PET_Start_Event::find_started_event(const PEAT_Event_IDs &init)
{
    for (size_t i = 0; i < started.size(); i++) {
        if (started[i].adopted && started[i].event && started[i].event->init_ids == init)
            return started[i].event;
    }
    return NULL;
}
/* the children are the adopted operations, in the order they came */
PET_Event *PET_Start_Event::get_first_child_event()
{
    int_event_index = adopted_from(0, 1);
    if (int_event_index >= started.size() || started.at(int_event_index).event == NULL)
        return this;
    return started.at(int_event_index).event;
};
PET_Event *PET_Start_Event::get_last_child_event()
{
    int_event_index = started.empty() ? (PEAT_Num)-1 : adopted_from(started.size() - 1, -1);
    if (int_event_index >= started.size() || started.at(int_event_index).event == NULL)
        return this;
    return started.at(int_event_index).event;
};
PET_Event *PET_Start_Event::get_next_child_event()
{
    if (int_event_index >= started.size())
        return this;
    int_event_index = adopted_from(int_event_index + 1, 1);
    if (int_event_index >= started.size() || started.at(int_event_index).event == NULL)
        return this;
    return started.at(int_event_index).event;
};
PET_Event *PET_Start_Event::get_prev_child_event()
{
    int_event_index = int_event_index == 0 || int_event_index >= started.size() ? (PEAT_Num)-1 : adopted_from(int_event_index - 1, -1);
    if (int_event_index >= started.size() || started.at(int_event_index).event == NULL)
        return this;
    return started.at(int_event_index).event;
};

PEAT_Bool PET_Start_Event::read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr)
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
    for (int i = 0; i < input_request_num; i++) {
        PEAT_MPI_Request req = input_requests[i];
        PET_Event *event = get_core()->find_event_by_pers_request(rank, req);
#ifdef _DEBUG
        if (event == NULL) {
            event = get_core()->find_event_by_pers_request(rank, req);
        }
#endif
        if (event) {
            switch (event->get_event_type()) {
            case PET_EVENT_TYPE_TOR: {
                PET_ToR_Event *evt_t = static_cast<PET_ToR_Event *>(event);
                PET_ToR_Event *evt = new PET_ToR_Event(*evt_t);
                //*evt = *evt_t;
                // evt->parent_func_id = parent_func_id;
                switch (evt->func_id) {
                case MPI_SEND_INIT_ID:
                    evt->func_id = MPI_ISEND_ID;
                    break;
                case MPI_RSEND_INIT_ID:
                    evt->func_id = MPI_IRSEND_ID;
                    break;
                case MPI_BSEND_INIT_ID:
                    evt->func_id = MPI_IBSEND_ID;
                    break;
                case MPI_SSEND_INIT_ID:
                    evt->func_id = MPI_ISSEND_ID;
                    break;
                case MPI_RECV_INIT_ID:
                case MPI_PRECV_INIT_ID: // the receive completes with the whole buffer (MPI_Parrived only polls)
                    evt->func_id = MPI_IRECV_ID;
                    break;
                case MPI_PSEND_INIT_ID: // sends as --partitioned-mode says (PET_ToR_Event::is_partitioned_send)
                    evt->func_id = MPI_ISEND_ID;
                    break;
                default:
                    pet_throw_error(pet_core, this, NULL, "Wrong Function.\n");
                    // assert(0);
                    break;
                }
                evt->set_driver_event(this);
                evt->starter_event = this;
                // evt->event_parts=event_parts;
                // evt->o_event_parts = o_event_parts;
                evt->init_ids = evt_t->ids; // the persistent request's init: bind files name it (this start, its init)
                evt->start_ids = ids;
                evt->start_func_id = func_id;
                evt->ids = ids;
                evt->set_sub_index(i);
                if (evt->check_tx()) { // its transfer is the next send of this call (collectives' sends are their records')
                    evt->started_tx_index = 0;
                    for_each_started([evt](PET_Event *other) {
                        if (other->get_event_type() == PET_EVENT_TYPE_TOR && other->check_tx())
                            evt->started_tx_index++;
                    });
                }
                evt->thread_id = thread_id; // started on this call's thread, wherever its init ran
                evt->assign_cache_pointers();
                evt->is_written = true;
                add_started(req, evt, i);
            } break;
            case PET_EVENT_TYPE_COLLECTIVE: {
                PET_Collective_Event *evt_t = static_cast<PET_Collective_Event *>(event);
                PET_Collective_Event *evt = new PET_Collective_Event(*evt_t);
                // evt->parent_func_id = parent_func_id;
                evt->event_parts = event_parts;
                evt->o_event_parts = o_event_parts;
                evt->func_id = started_collective_func(evt_t->func_id);
                if (evt->func_id == TMPI_FUNC_ID_NONE)
                    pet_throw_error(pet_core, this, NULL, "No nonblocking counterpart of a persistent collective.\n");
                evt->set_driver_event(this);
                evt->starter_event = this;
                evt->init_ids = evt_t->ids; // the persistent request's init: bind files name it (this start, its init)
                evt->start_ids = ids;
                evt->start_func_id = func_id;
                evt->ids = ids;
                evt->set_sub_index(i);
                evt->thread_id = thread_id; // started on this call's thread, wherever its init ran
                evt->assign_cache_pointers();
                evt->is_written = true; // written with this call
                add_started(req, evt, i);
                get_core()->handle_coll(evt); // matched with the same start of the other members
            } break;
            default:
                assert(0);
                break;
            }
        }
    }
    return true;
}

PEAT_Bool PET_Start_Event::estimate(Estimation_Event *event)
{

    // if ( event ) {
    handle_event(event);
    // }
    if (is_estimated() || finish_calculations)
        return true;
    PEAT_Clock max_finish = 1;
    PEAT_Time max_time;
    PEAT_Time_Parts max_parts;
    if (find_started([](PET_Event *evt) { return !evt->is_estimated(); }))
        return true;
    for_each_started([&](PET_Event *evt) { // the last one to end gives the parts of this call
        if (evt->e_time.func.out > max_finish) {
            max_time = evt->e_time;
            max_parts = evt->event_parts;
            max_finish = evt->e_time.func.out;
        }
    });
    if (!nested_chain_done())
        return true;
    if (!finish_calculations) {
        // sub_t_ae = e_time.func.out - max_time.func.out;
        // sub_t_ae_t += sub_t_ae;
        // e_time = max_time;
        event_parts = max_parts;
        const PEAT_Clock nested_finish = get_nested_finish(); // the call ends no earlier than the transfers it ran
        if (nested_finish > e_time.mpi.in + event_parts.prolog + event_parts.meat)
            event_parts.meat = nested_finish - e_time.mpi.in - event_parts.prolog;
        concatenate_event();
        submit(e_time.func.out, EET_FUNC_END, this, this, NULL);
        finish_calculations = true;
    }
    return true;
}

PEAT_Message_Size PET_Start_Event::get_tx_bytes() const
{
    PEAT_Message_Size tx_bytes = -1;
    for_each_started([this, &tx_bytes](PET_Event *evt) {
        if (evt->check_real_tx()) {
            if (tx_bytes == -1)
                tx_bytes = 0;
            PEAT_Message_Size size = evt->get_tx_bytes();
            if (size < 0)
                pet_throw_error(pet_core, this, NULL, "Negative number of TX bytes found");
            tx_bytes += size;
        }
    });
    return tx_bytes;
}
PEAT_Message_Size PET_Start_Event::get_rx_bytes() const
{
    PEAT_Message_Size rx_bytes = -1;
    for_each_started([this, &rx_bytes](PET_Event *evt) {
        if (evt->check_real_rx()) {
            if (rx_bytes == -1)
                rx_bytes = 0;
            PEAT_Message_Size size = evt->get_rx_bytes();
            if (size < 0)
                pet_throw_error(pet_core, this, NULL, "Negative number of RX bytes found");
            rx_bytes += size;
        }
    });
    return rx_bytes;
}

PEAT_Message_Size PET_Start_Event::get_real_tx_bytes() const
{
    return get_tx_bytes();
}
PEAT_Message_Size PET_Start_Event::get_real_rx_bytes() const
{
    return get_rx_bytes();
}

PEAT_Bool PET_Start_Event::check_real_tx() const
{
    return find_started([](PET_Event *evt) { return evt->check_real_tx(); }) != NULL;
}
PEAT_Bool PET_Start_Event::check_real_rx() const
{
    return find_started([](PET_Event *evt) { return evt->check_real_rx(); }) != NULL;
}
PEAT_Bool PET_Start_Event::check_tx() const
{
    return find_started([](PET_Event *evt) { return evt->check_tx(); }) != NULL;
}
PEAT_Bool PET_Start_Event::check_rx() const
{
    return find_started([](PET_Event *evt) { return evt->check_rx(); }) != NULL;
}
PEAT_Bool PET_Start_Event::get_bounds()
{
    PEAT_Signed_Num pe_type = get_core()->get_pe_type();
    for (std::list<PET_Transport_Event>::const_iterator transport_event_it = transport_events.cbegin(); transport_event_it != transport_events.cend(); ++transport_event_it) {
        if ((transport_event_it->is_any_tx() && (check_tx() || pe_type == 2)) || (transport_event_it->is_any_rx() && (check_rx() || pe_type == 2))) {
            PEAT_Clock d2 = ut_time.mpi.out - transport_event_it->ut_time.mpi.out;
            assert(d2 >= 0);
            if (t_time.pe.in <= 0) {
                PEAT_Clock d = transport_event_it->ut_time.mpi.in - ut_time.mpi.in;
                assert(d >= 0);
                t_time.pe.in = t_time.func.in + d;
                e_time.pe.in = e_time.func.in + d;
            }
            t_time.pe.out = t_time.func.out - d2;
            e_time.pe.out = e_time.func.out - d2;
        }
    }
#ifdef _DEBUG
    PEAT_Clock dur = e_time.pe.duration();
#endif
    return true;
}

PEAT_Bool PET_Start_Event::split_event()
{
    /*
    PEAT_Time_Parts *core_suggestion = get_core()->get_func_split(this);
    if (core_suggestion) {
        event_parts = *core_suggestion;
    } else {
        if (e_time.pe.in > 0) {
            event_parts.prolog = e_time.pe.in - e_time.mpi.in;
            event_parts.epilog = e_time.mpi.out - e_time.pe.out;
        } else {
            PET_Event::split_event();
        }
    }
    event_parts.meat = e_time.mpi.duration() - event_parts.prolog - event_parts.epilog;
    o_event_parts = event_parts;
    o_event_parts.stat.transport = o_event_parts.meat;
    //assert(e_time.mpi.duration() == event_parts.duration());
    //assert(event_parts.meat >= 0);
    if (event_parts.meat < 0) {
        pet_throw_error(pet_core,"Transport Time is negative.\n");
    }
    if (e_time.mpi.duration() != event_parts.duration()) {
        pet_throw_error(pet_core,"Durations don't match.\n");
    }
    */
    if (event_parts.duration() > 0)
        return true;
    PET_Local_Event::split_event();
    // the transport calls of the started operations themselves: those inside a record of this call (a started
    // collective's MPIC_* transfers) belong to that record
    std::list<PET_Transport_Event> own_transport;
    for (const PET_Transport_Event &te : transport_events) {
        PEAT_Bool in_record = false;
        for (PET_Event *record : flat_events)
            if (te.ut_time.mpi.in >= record->ut_time.func.in && te.ut_time.mpi.in <= record->ut_time.func.out) {
                in_record = true;
                break;
            }
        if (!in_record)
            own_transport.push_back(te);
    }
    for (size_t i = 0; i < started.size(); i++) {
        if (!started[i].adopted)
            continue;
        PET_Event *evt = started[i].event;
        evt->transport_events = own_transport;
        evt->uc_transport_events = uc_transport_events;
        evt->e_time = e_time;
        evt->t_time = t_time;
        evt->o_time = o_time;
        evt->ut_time = ut_time;
        evt->split_event();
    }
    return true;
}
void PET_Start_Event::notify_before_destroy(PET_Event *event)
{
    PET_Event::notify_before_destroy(event); // drops it from nested_events and flat_events
    if (shutdown_initiated)
        return; // skip all below since this is the curent object who is being destroyed
    for (size_t i = 0; i < started.size(); i++) {
        if (started[i].adopted && started[i].event == event)
            started[i].adopted = started[i].driven = false; // the destructor walks the adopted ones: no dangling entries
    }
    if (event->get_event_type() != PET_EVENT_TYPE_TOR && event->get_event_type() != PET_EVENT_TYPE_COLLECTIVE)
        pet_throw_error(get_core(), this, NULL, "Unknown event type.\n");
}
