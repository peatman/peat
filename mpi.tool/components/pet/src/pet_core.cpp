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
#include <filesystem>
#include <fstream>
#include <limits.h>
#include <numeric> //std::accumulate
#include <set>
#include <stdexcept>
#include <stdlib.h>

#include "pet_core.h"
#include "stat.h"
#include "transport.h"
#include "utils.h"

#ifdef PEAT_MPI
#include <mpi.h>
#endif

#define PCDELIM '|'

PET_Core::PET_Core(const PET_Parameters &glob, const Model_ID &model_id_storage) : e_timeline_state_changed(false), collectives_bound(0), useless_iterations(0), useful_iterations(0), event_processed(0), event_processed_delta(0), garbage_limit(0), iteration_stalled(false), records_read(0), globals(glob), model_id(model_id_storage)
{
    ptp = 0;
    user_region_file = 0;
    func_split = 0;
    input_MPI = 0;
    input_transport = 0;
    loop_counter = 0;
    freq = 1000000000; // default value, will be fixed by data file information.
    absolute_times = ::has_absolute_times(globals.input_path, globals.trace_files);

    // Open *com* files
    const std::string source_path = get_source_path(globals);
    std::map<PEAT_Rank, std::string> file_input_com_names = get_file_names(source_path, globals.trace_files, globals.com_ext, true);
    std::string file_name = source_path + DIR_DELIMITER + glob.trace_files + glob.app_ext;
    std::map<PEAT_Rank, std::string> file_input_app_names;
    file_input_app_names[0] = file_name;
    file_name = source_path + DIR_DELIMITER + glob.trace_files + glob.ptpd_ext;
    std::map<PEAT_Rank, std::string> file_input_ptp_names;
    file_input_ptp_names[0] = file_name;
    com_store = new Communicators(globals);
    com_store->initialize(file_input_com_names, file_input_app_names, &model_id_storage);

    ptp = new PTP(globals); // No need to set FREQ first
    ptp->initialize(file_input_com_names, file_input_ptp_names, file_input_app_names, &model_id_storage);
    freq = ptp->get_trace_freq(0);

    PEAT_Rank trace_comm_size = com_store->get_app_rank_count();
    coll_store.resize(com_store->get_comms_num() + 3); // 0,1,2 - are predefined MPI_COMM_NULL,SELF and WORLD
    tsc_corrector.resize(trace_comm_size, 0);
    transport_tsc_corrector.resize(trace_comm_size, 0);
#ifdef PEAT_OMP
    read_mutexes = new PEAT_Mutex[trace_comm_size];
    // match_mutexes = new PEAT_Mutex[trace_comm_size];
    //  ins_rem_mutexes = new PEAT_Mutex[trace_comm_size];
    trace_line_MPIs = new String_Split[omp_get_max_threads() + 1];
    trace_line_TRCs = new String_Split[omp_get_max_threads() + 1];
#endif
    for (std::map<PEAT_Rank, PEAT_Clock>::iterator it = com_store->frame_tsc_start.begin(); it != com_store->frame_tsc_start.end(); ++it) {
        tsc_corrector.at(it->first) = it->second;
        transport_tsc_corrector.at(it->first) = it->second;
    }

    input_MPI = new File_Storage_GZ(globals.pe_MPI_files_in_rank, PEAT_FIO_FLAG_READ | PEAT_FIO_FLAG_LAZY | PEAT_FIO_FLAG_ICLOSE, NULL, globals.verbose);
    input_transport = new File_Storage_GZ(globals.pe_transport_files_in_rank, PEAT_FIO_FLAG_READ | PEAT_FIO_FLAG_LAZY | PEAT_FIO_FLAG_ICLOSE, NULL, globals.verbose);
    output_MPI = new File_Storage_GZ(globals.pe_MPI_files_in_rank_out, PEAT_FIO_FLAG_WRITE, "w9", globals.verbose);
    output_bind = new File_Storage_GZ(globals.pe_bind_files_in_rank_out, PEAT_FIO_FLAG_WRITE, "w9", globals.verbose);

    user_region_file = new Address_File_Storage(globals, PEAT_FIO_FLAG_READ | PEAT_FIO_FLAG_LAZY | PEAT_FIO_FLAG_ICLOSE, &model_id_storage);
    {
        // mat's peer/completion/collective bindings, computed once offline over the whole trace and read on demand (see PET_Bind_Store);
        // mat writes them next to the raw trace by default when run with -m/--matching-only.
        std::vector<PEAT_Rank> all_ranks;
        for (PEAT_Rank r = 0; r < ptp->get_rank_num(); r++)
            all_ranks.push_back(r);
        bind_store.load(globals, *user_region_file, all_ranks, globals.verbose);
    }
    func_split = new PET_Function_Splitter(globals, get_trace_freq(), ptp->get_trace_cpu_freq(0), ptp->get_trace_info());
    transport = new PET_Transport(glob, get_trace_freq(), ptp->get_trace_cpu_freq(0), get_target_freq());
    if (0 == globals.comm_rank)
        check_profile_cpu_freq();
    if (!globals.nic_eager_given && transport->te_orig[PET_TRANSPORT_NIC].eager_threshold > 0)
        globals.nic_eager_threshold = transport->te_orig[PET_TRANSPORT_NIC].eager_threshold;
    for (PET_Transports t : {PET_TRANSPORT_HBM, PET_TRANSPORT_QPI, PET_TRANSPORT_DDR}) { // one threshold for the node: DDR decides if it is known
        if (!globals.smp_eager_given && transport->te_orig[t].eager_threshold > 0)
            globals.smp_eager_threshold = transport->te_orig[t].eager_threshold;
    }
    if (0 == globals.comm_rank && (globals.smp_eager_threshold != glob.smp_eager_threshold || globals.nic_eager_threshold != glob.nic_eager_threshold))
        printf("Eager Thresholds of the transport profile: intranode %lld, Internode:%lld\n", globals.smp_eager_threshold, globals.nic_eager_threshold);
    nodes.resize(ptp->get_tgt_node_num());
    messages_bound.resize(ptp->get_rank_num());
    events_processed.resize(ptp->get_rank_num());
    for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
        node_it->create_transenvs(transport);
    }
    if (!globals.fabric_file.empty()) {
        std::vector<std::string> node_names;
        for (PEAT_Node node = 0; node < ptp->get_tgt_node_num(); node++)
            node_names.push_back(ptp->get_tgt_node_name(node));
        fabric = new PET_Fabric(globals.fabric_file, node_names, (PEAT_Float)get_trace_freq() / 1e9);
        const PET_Ext_Transport_Environment &nic = transport->te_orig[PET_TRANSPORT_NIC];
        fabric_timeline = new Fabric_Timeline(*fabric, nic, nic.pair_num);
    }
    // all ranks exist before any parallel phase: the node maps are only read from then on, without a lock
    for (std::map<PEAT_Rank, std::string>::const_iterator it = globals.pe_MPI_files_in_rank.begin(); it != globals.pe_MPI_files_in_rank.end(); ++it) {
        nodes[ptp->get_tgt_node(it->first)].ranks[it->first];
        ranks_read[it->first] = false;
    }
    if (0 == globals.comm_rank) {
        if (globals.verbose)
            peat_print(stdout, "Trace timer frequency is {}\n", get_trace_freq());
        if (globals.verbose)
            peat_print(stdout, "Trace CPU frequency is {}\n", ptp->get_trace_cpu_freq(0));
        if (globals.verbose)
            peat_print(stdout, "Target CPU frequency is set to {}\n", get_target_freq());
        if (globals.verbose)
            peat_print(stdout, "Eager/Rendevous thresholds are set to {},{}\n", globals.smp_eager_threshold, globals.nic_eager_threshold);
        if (!globals.target_map_file.empty()) {
            if (globals.verbose)
                peat_print(stdout, "Target PPN is set by the map {}\n", globals.target_map_file);
        } else if (globals.target_ppn > 0) {
            if (globals.verbose)
                peat_print(stdout, "Target PPN is set to {}\n", globals.target_ppn);
        } else {
            if (globals.verbose)
                peat_print(stdout, "Target PPN is set according to input trace\n");
        }
    }
    garbage_limit = (PEAT_UID)glob.garbage_limit_per_rank * trace_comm_size;
    if (glob.onetime_pass_per_rank > 0) {
        event_processed_delta = glob.onetime_pass_per_rank * trace_comm_size;
    } else {
        event_processed_delta = user_region_file->get_num_events(glob.my_ranks);
    }

    return;
}

PET_Rank *PET_Core::find_pet_rank(PEAT_Node node, PEAT_Rank rank)
{
    std::map<PEAT_Rank, PET_Rank>::iterator it = nodes[node].ranks.find(rank);
    if (it == nodes[node].ranks.end()) {
        pet_throw_error(this, NULL, NULL, peat_format("Rank {} (node {}) is not in the trace.\n", rank, node).c_str());
    }
    return &it->second;
}

PET_Core::~PET_Core()
{
    pet_print_repeated_warnings();
    if (globals.verbose)
        bind_store.print_stats(stderr);
    delete ptp;         // ptp = 0;
    delete fabric_timeline;
    delete fabric;
    delete transport;   // prof_hw = 0;
    delete com_store;   // com_store = 0;
    delete input_MPI;   // input_MPI = 0;
    delete input_transport;   // input_HWCpor = 0;
    delete output_MPI;  // output_MPI = 0;
    delete output_bind; // output_bind = 0;
#ifdef PEAT_OMP
    delete[] read_mutexes;
    delete[] trace_line_MPIs;
    delete[] trace_line_TRCs;
    // delete[] ins_rem_mutexes;
//	delete[] match_mutexes;
#endif
#if 0
    if(user_region_file && (0 == globals.comm_rank)) {
        user_region_file->put_records();
	}
#endif
    delete user_region_file; // user_region_file_orig = 0;
    delete func_split;
}

PEAT_Bool PET_Core::find_ucr(const Event_Address_Info &c_addr, const Event_Address_Info &p_addr, PEAT_Ratio &r)
{
    return false;
}
PEAT_Ratio PET_Core::get_user_code_ratio(PET_Event *prev_event, PET_Event *this_event)
{
    const Event_Address_Info &c_addr = this_event->addrs;
    const Event_Address_Info &p_addr = prev_event->addrs;
    PEAT_Clock uc_len = this_event->get_user_code_length(prev_event);
    PEAT_Ratio r = get_cpu_freq_ratio(this_event->rank) / globals.user_regions_CPI_ratio;
#pragma omp critical(pet_stat) // the statistics are shared by the threads of all nodes
    if (find_ucr(c_addr, p_addr, r)) {
        stat.add_uc_event_stat(Event_Set_Stat::tst_orig, this_event->rank, uc_len, true);
        stat.add_uc_event_stat(Event_Set_Stat::tst_trc, this_event->rank, uc_len, true);
        stat.add_uc_event_stat(Event_Set_Stat::tst_post, this_event->rank, (PEAT_Clock)(uc_len * r), true);
    } else {
        stat.add_uc_event_stat(Event_Set_Stat::tst_orig, this_event->rank, uc_len, false);
        stat.add_uc_event_stat(Event_Set_Stat::tst_trc, this_event->rank, uc_len, false);
        stat.add_uc_event_stat(Event_Set_Stat::tst_post, this_event->rank, (PEAT_Clock)(uc_len * r), false);
    }
    return r;
}

PEAT_Bool PET_Core::new_coll(PET_Collective_Event *event, const std::vector<PET_Bind_Key> *members)
{
    Coll_Storage collective;
    if (members) { // the ranks mat bound this call on
        for (size_t i = 0; i < members->size(); i++)
            collective.expected_ranks[(*members)[i].rank] = (PEAT_Rank)i;
        collective.members = members;
        collective.bind_file_rank = event->bind_file_rank;
    } else {
        collective.expected_ranks = com_store->get_ranks_map_from_comm(event->comm, event->rank);
    }
    collective.size = collective.expected_ranks.size();
    // collective.events[event->rank] = event;
    collective.comm = event->comm;
    collective.func_id = event->func_id;
    coll_store[event->comm].push_back(collective);
    return true;
}

void PET_Core::leave_coll(std::list<Coll_Storage>::iterator collective, PEAT_Rank rank)
{
    collective->shutdown_rank(rank);
    if (collective->events.empty()) {
#pragma omp atomic write
        coll_store_emptied = true; // written members leave from the threads of all nodes
    }
}

PEAT_Bool PET_Core::get_coll(const PET_Collective_Event *event, std::list<Coll_Storage>::iterator &collective)
{
    if (!event->in_coll_store)
        return false;
    collective = event->coll_storage;
    return true;
}

PEAT_Bool PET_Core::get_coll_const(const PET_Collective_Event *event, std::list<Coll_Storage>::const_iterator &collective) const
{
    if (!event->in_coll_store)
        return false;
    collective = event->coll_storage;
    return true;
}

PEAT_Bool PET_Core::find_coll(PET_Collective_Event *event, std::list<Coll_Storage>::iterator &collective)
{
    // mat bound the members of the call (Bind_Collective; of a persistent one - of its starts): the storage of exactly them
    const std::vector<PET_Bind_Key> *members = event->is_persistent_init() ? NULL : bind_store.find_collective(event->bind_key(), event->bind_file_rank);
    if (members) {
        for (std::list<Coll_Storage>::iterator coll_it = coll_store[event->comm].begin(); coll_it != coll_store[event->comm].end(); ++coll_it) {
            if (coll_it->members == members) {
                collective = coll_it;
                return true;
            }
        }
        new_coll(event, members);
        collective = --coll_store[event->comm].end();
        return true;
    }
    if (!coll_store.empty()) {
        for (std::list<Coll_Storage>::iterator coll_it = coll_store[event->comm].begin(); coll_it != coll_store[event->comm].end(); ++coll_it) {
            if (coll_it->check_coll(event)) {
                collective = coll_it;
                goto fn_exit;
            }
        }
    }
    {
        new_coll(event, NULL);
        collective = --coll_store[event->comm].end();
    }
fn_exit:
    return true;
}

PEAT_Bool PET_Core::handle_coll(PET_Collective_Event *event)
{
    std::list<Coll_Storage>::iterator collective;
#ifdef PEAT_OMP
    coll_mutex.lock();
#endif
    if (get_coll(event, collective)) {
#ifdef PEAT_OMP
        coll_mutex.unlock();
#endif
        return true;
    }
    if (find_coll(event, collective)) {
        PET_Collective_Event *&member = collective->events[event->rank];
        if (member)
            member->in_coll_store = false; // another call of the rank takes its place
        member = event;
        event->in_coll_store = true;
        event->coll_storage = collective;
        collective->coll_uids[event->rank] = event->bind_key();
        {
            collective->expected_ranks.erase(event->rank);
        }
        if (collective->expected_ranks.empty()) {
            collective->assembled = true;
        }
        if (collective->events.size() == collective->size) {
            collective->assembled = true;
        }
        const PEAT_Bool released = collective->assembled; // read under coll_mutex
#ifdef PEAT_OMP
        coll_mutex.unlock();
#endif
        return released;
    }
#ifdef PEAT_OMP
    coll_mutex.unlock();
#endif
    pet_throw_error(this, event, NULL, "Collective not bound.\n");
    return false;
}

void PET_Core::process_exhaust_events()
{
#pragma omp parallel
    {
#pragma omp for schedule(dynamic)
        for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
            node_it->collect_garbage();
        }
    }
    // and then collective queue
    if (!coll_store_emptied) // after the parallel region: only this thread
        return;
    coll_store_emptied = false;
    for (std::vector<std::list<Coll_Storage>>::iterator com_it = coll_store.begin(); com_it != coll_store.end(); ++com_it) {
        for (std::list<Coll_Storage>::iterator coll_it = com_it->begin(); coll_it != com_it->end();) {
            if (coll_it->assembled && coll_it->events.empty()) {
                if (coll_it->members)
                    bind_store.drop_collective(coll_it->members, coll_it->bind_file_rank);
                coll_it = com_it->erase(coll_it);
            } else
                ++coll_it;
        }
    }
}
PEAT_Bool PET_Core::remove_orphans(PEAT_Rank rank)
{
    // scan read rank for orphan events
    PEAT_Node node = ptp->get_tgt_node(rank);
    assert(is_rank_read(rank));
    if (nodes.at(node).ranks.at(rank).orphans_processed == true)
        return false;
    for (std::list<PET_Event *>::iterator event_it = nodes.at(node).ranks.at(rank).pairing_rank_events.begin(); event_it != nodes.at(node).ranks.at(rank).pairing_rank_events.end(); ++event_it) {
        PET_Event *evt = *event_it;
        if (evt->get_event_type() == PET_EVENT_TYPE_TOR) {
            PET_ToR_Event *evtt = static_cast<PET_ToR_Event *>(evt);
            if (!evtt->completion_received()) {
#ifdef PEAT_OMP
//				mutexes[rank].lock();
#endif
                evtt->set_treat_as_local();
#ifdef PEAT_OMP
//				mutexes[rank].unlock();
#endif
            }
        }
    }
    nodes.at(node).ranks.at(rank).orphans_processed = true;
    return true;
}
PEAT_Bool PET_Core::process_events()
{
    PEAT_Bool enough_events;
    Estimation_Event *min_event;
#ifdef _DEBUG_CURRENT_EVENTS_
    std::list<PET_Event *> broken_events;
#endif
    PEAT_UID previous_processed_events = event_processed;
    const PEAT_UID previous_records_read = records_read;
    do {
        e_timeline_state_changed = false;
        ;
#ifdef _DEBUG_CURRENT_EVENTS_
        broken_events.clear();
        dbg_event_being_estimated.clear();
        dbg_event_being_estimated_clock.clear();
#endif
        enough_events = true;
        min_event = NULL;
#pragma omp declare reduction(min : Estimation_Event * : omp_out = min_ee_event(omp_out, omp_in)) initializer(omp_priv = NULL)
#pragma omp parallel reduction(&& : enough_events) reduction(min : min_event)
        {
#ifdef PEAT_OMP
            String_Split &trace_line_MPI = trace_line_MPIs[omp_get_thread_num()];
            String_Split &trace_line_TRC = trace_line_TRCs[omp_get_thread_num()];
#endif
            trace_line_MPI.clear();
            trace_line_TRC.clear();
#pragma omp for schedule(dynamic)
            for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
                for (std::map<PEAT_Rank, PET_Rank>::iterator rank_it = node_it->ranks.begin(); rank_it != node_it->ranks.end(); ++rank_it) {
                    for (std::vector<PET_Thread *>::iterator thread_it = rank_it->second.threads.begin(); thread_it != rank_it->second.threads.end(); ++thread_it) {
#ifdef PEAT_OMP
                        // the threads of other nodes append what they read for this rank (read_suggestion) under its lock
                        PEAT_Mutex *list_mutex = omp_get_num_threads() > 1 ? &read_mutexes[rank_it->first] : NULL;
#else
                        PEAT_Mutex *list_mutex = NULL;
#endif
                    continue_thread:
                        if (list_mutex)
                            list_mutex->lock_shared();
                        if ((*thread_it)->event_being_estimated == NULL || (*thread_it)->start_event_it == (*thread_it)->active_events.end()) {
                            (*thread_it)->start_event_it = (*thread_it)->active_events.begin();
                        }
                        if (list_mutex)
                            list_mutex->unlock_shared();
                        PET_Event *evt = NULL;
                        auto step = [list_mutex](std::list<PET_Event *>::iterator &it) {
                            if (list_mutex)
                                list_mutex->lock_shared();
                            ++it;
                            if (list_mutex)
                                list_mutex->unlock_shared();
                        };
                        HANDLE_EVENT_CODE handle_err = EVENT_OK;
                        for (std::list<PET_Event *>::iterator event_it = (*thread_it)->start_event_it; handle_err == EVENT_OK; step(event_it)) {
                            if (list_mutex)
                                list_mutex->lock_shared();
                            PET_Event *const listed = event_it == (*thread_it)->active_events.end() ? NULL : *event_it;
                            if (list_mutex)
                                list_mutex->unlock_shared();
                            if (listed == NULL) {
                                if ((*thread_it)->thread_num == 0) { // emergency read events if current queue become processed
                                    if (!is_rank_read(rank_it->first)) {
                                        PEAT_Signed_Num local_reads = 0;
                                        PET_Event *read_event = NULL;
#ifdef PEAT_OMP
                                        read_mutexes[rank_it->first].lock(); // the threads of other nodes read it too (read_suggestion)
#endif
                                        do {
                                            read_event = get_event(rank_it->first, trace_line_MPI, trace_line_TRC);
                                            if (read_event == NULL) {
                                                break;
                                            }
                                            ++local_reads;
                                        } while (local_reads < globals.onetime_pass_per_rank);
#ifdef PEAT_OMP
                                        read_mutexes[rank_it->first].unlock();
#endif
                                        if (local_reads > 0)
                                            goto continue_thread;
                                        break; // a thread of another node read the rank to its end meanwhile: the next pass takes its records
                                    } else {
                                        break;
                                    }
                                } else {
                                    break;
                                }
                            }
                            handle_err = EVENT_OK;
                            if ((*thread_it)->event_being_estimated != NULL) {
                                if ((*thread_it)->event_being_estimated->is_estimated()) {
                                    (*thread_it)->event_being_estimated = NULL;
                                } else {
#ifdef _DEBUG_CURRENT_EVENTS_
                                    dbg_event_being_estimated[(*event_it)->rank][(*event_it)->thread_id] = *event_it;
#endif
                                    break;
                                }
                            }
                            evt = listed;
                            if (evt->is_written)
                                continue;
                            (*thread_it)->start_event_it = (*thread_it)->cached_event_it = event_it;
                            // (*thread_it)->event_being_estimated = evt;
                            PEAT_Rank rebind_tried_for_rank = PEAT_ERROR_INVALID_PARAM; // bind() was tried once more after another thread read this rank to its end
                        handle_again:
                            handle_err = handle_event(evt);
                            if (handle_err == EVENT_NOT_READY) {
                                // bound, but waiting for a record not read yet: e.g. a nonblocking call its peer bound before
                                // this rank read the call's completion. Read on what it suggests; a rank read to its end, or
                                // no suggestion, leaves it to the next pass as before
                                const PEAT_Rank r = evt->read_suggestion();
                                if (r >= 0 && !is_rank_read(r)) {
                                    PEAT_Signed_Num local_reads = 0;
#ifdef PEAT_OMP
                                    read_mutexes[r].lock(); // its own thread and the threads of other nodes read the rank
#endif
                                    do {
                                        if (get_event(r, trace_line_MPI, trace_line_TRC) == NULL)
                                            break;
                                        ++local_reads;
                                    } while (local_reads < globals.onetime_pass_per_rank);
#ifdef PEAT_OMP
                                    read_mutexes[r].unlock();
#endif
                                    if (local_reads > 0)
                                        goto handle_again;
                                }
                            }
                            if (handle_err == EVENT_NOT_BOUND) {
                                PEAT_Rank r = evt->read_suggestion();
                                if (r >= 0) {
#ifdef PEAT_OMP
                                    read_mutexes[r].lock(); // its own thread and the threads of other nodes read the rank
#endif
                                    PEAT_Signed_Num local_reads = 0;
                                    PEAT_MPI_Func_ID missing = evt->missing_event();
                                    PET_Event *read_event = NULL;
                                    do {
                                        read_event = get_event(r, trace_line_MPI, trace_line_TRC);
                                        // assert(event);
                                        if (read_event == NULL) {
                                            // the end of the trace has closed the sync_region this event held open
                                            if (r == evt->rank && evt->get_event_type() == PET_EVENT_TYPE_OMPT && evt->bind()) {
#ifdef PEAT_OMP
                                                read_mutexes[r].unlock();
#endif
                                                goto handle_again;
                                            }
                                            if (remove_orphans(r)) {
                                                if (r == rank_it->first) {
#ifdef PEAT_OMP
                                                    read_mutexes[r].unlock();
#endif
                                                    goto handle_again;
                                                }
                                                break;
                                            };
                                            // a thread of another node may have read r to its end meanwhile: the records this event needs
                                            // may be there now, but nothing has bound them yet - bind() once more (handle_event)
                                            {
                                                const PEAT_Rank r_now = evt->is_bound() ? PEAT_ERROR_INVALID_PARAM : evt->read_suggestion();
                                                if (r_now < 0 || (r_now != r && !is_rank_read(r_now)) || rebind_tried_for_rank != r) {
                                                    rebind_tried_for_rank = r;
#ifdef PEAT_OMP
                                                    read_mutexes[r].unlock();
#endif
                                                    goto handle_again;
                                                }
                                            }
                                            pet_throw_error(this, NULL, NULL, "No more events but they are...required. Is the trace valid?\n");
                                            abort();
                                            break;
                                        }
                                        ++local_reads;
                                    } while ((missing == TMPI_FUNC_ID_NONE && local_reads < globals.onetime_pass_per_rank) || (missing != TMPI_FUNC_ID_NONE && read_event->func_id != missing));
                                    if (!is_rank_read(r)) {
#ifdef PEAT_OMP
                                        read_mutexes[r].unlock();
#endif
                                        // if (r != evt->rank)
                                        goto handle_again; // speed up reading peer
                                    }
                                    // goto handle_again;
#ifdef PEAT_OMP
                                    read_mutexes[r].unlock();
#endif
                                }
#ifdef _DEBUG_CURRENT_EVENTS_
                                broken_events.push_back(evt);
#endif
                                break; // can't continue on current thread
                            }
                            if (handle_err == EVENT_INITIATED) {
                                (*thread_it)->event_being_estimated = evt;
#ifdef _DEBUG_CURRENT_EVENTS_
                                // #pragma omp critical
                                {
                                    dbg_event_being_estimated[evt->rank][evt->thread_id] = evt;
                                    dbg_event_being_estimated_clock[evt->e_time.func.in] = evt;
                                }
#endif
                                break;
                            }
                            // if (handle_err != EVENT_OK) break; //next event(s) cannot be estimated anyhow
                            // if (handle_err != EVENT_NOT_READY) break; //next event(s) cannot be estimated anyhow
                        }
#ifdef _DEBUG_CURRENT_EVENTS_
                        // #pragma omp critical
                        {
                            if ((*thread_it)->event_being_estimated) {
                                PET_Event *estimated_event = (*thread_it)->get_currently_estimating_event();
                                dbg_event_being_estimated[estimated_event->rank][estimated_event->thread_id] = estimated_event;
                                dbg_event_being_estimated_clock[estimated_event->e_time.func.in] = estimated_event;
                            }
                        }
#endif
                        if ((*thread_it)->event_being_estimated == NULL) { //&& (*thread_it)->thread_num==0
                            if ((!is_rank_read(rank_it->first))) {         // || handle_err == EVENT_NOT_READY && (*thread_it)->thread_num == 0
#if 0
								if (handle_err == EVENT_NOT_BOUND) {
									PET_Event* read_event = NULL;
#ifdef PEAT_OMP
									read_mutexes[rank_it->first].lock();
#endif
									PEAT_MPI_Func_ID missing = evt->missing_event();
									PEAT_Signed_Num local_reads = 0;
									do {
										read_event = get_event(rank_it->first, trace_line_MPI, trace_line_TRC);
										//assert(read_event);
										/*if (read_event == NULL && is_rank_read(rank_it->first)) { // && (*thread_it)->thread_num==0
											pet_throw_error(this, NULL, NULL, "No more events but they are...required. Is the trace valid?\n");
										}*/
										if (read_event == NULL)  break;
										++local_reads;
									} while ((missing == TMPI_FUNC_ID_NONE && local_reads < globals.onetime_pass_per_rank) || (missing != TMPI_FUNC_ID_NONE && read_event->func_id != missing));
#ifdef PEAT_OMP
									read_mutexes[rank_it->first].unlock();
#endif
								}
								// if ((*thread_it)->thread_num == 0) // is it valid assumption?
								if (is_rank_read(rank_it->first)) { //break only if rank isn't fully read  
									if (!remove_orphans(rank_it->first)) {
										pet_throw_error(this, NULL, NULL, "No more events but they are...required. Is the trace valid?\n");
									}
								}
#endif
                            }
                        }
                        if (handle_err != EVENT_OK && handle_err != EVENT_INITIATED) {           // just in case the're no events in current thread ->  evt is undefined
                            if (evt->func_id != OMPT_PARALLEL_BEGIN_ID || evt->thread_id == 0) { // avoid being stuck on parallel section from auxiliary threads
                                enough_events = false;
                            }
                        }
                        if (!enough_events)
                            break; // some events are missing...skip
                    }
                    /*
                    if (is_rank_read(rank_it->first)) { //break only if rank isn't fully read
                        if (!remove_orphans(rank_it->first) && !enough_events) {
                            pet_throw_error(this, NULL, NULL, "No more events but they are...required. Is the trace valid?\n");
                        }
                    }*/
                }
                min_event = min_ee_event(min_event, node_it->e_timeline.get_min_event());
            }
        }
#ifdef _DEBUG_CURRENT_EVENTS_
        check_progress(enough_events, broken_events); // to set debug point there
#endif
        if (enough_events) {
            /*
            Estimation_Event *min_tmp_event = get_min_ee_entry();
            if (min_event != min_tmp_event) {
                if (min_tmp_event->start != min_event->start) {
                    min_event = min_tmp_event;
                }
            }*/
            TE_Event *te_evt;
            re_fill_queue = false;
            if (min_event) {
                do {
                    te_evt = update_te_timelines(min_event->start);
                    if (te_evt) {
                        if (check_for_outstanding_progress_messages(te_evt->owner->node, te_evt->owner->rank, te_evt->t_finish) == 0) {
                            te_evt = complete_te_event(te_evt);
                        } else {
                            re_fill_queue = true;
                        }
                    }
                    if (re_fill_queue) {
                        break;
                    }
                    min_event = get_min_ee_entry();
                } while (te_evt);
                if (!re_fill_queue) {
                    // min_event = get_min_ee_entry();
                    // assert(global_min_event.start <= min_event->start);
                    if (global_min_event.start > min_event->start) {
                        pet_throw_error(this, NULL, min_event, "global_min_event.start > min_event->start.\n");
                    }

                    global_min_event = *min_event;

                    if (!min_event->handle()) {
                        pet_throw_error(this, NULL, min_event, "Estimation Event not handled.\n");
                    }
                    min_event = NULL;
                }
            } else {
                te_evt = update_te_timelines(LLONG_MAX); // one step ahead
                if (te_evt) {
                    if (te_evt->get_evt_tr_type() == TR_TYPE_TRANSMIT) {
                        if (check_for_outstanding_progress_messages(te_evt->n_src, te_evt->src, te_evt->t_finish) == 0) {
                            te_evt = complete_te_event(te_evt);
                        } else {
                            re_fill_queue = true;
                        }
                    }
                    if (te_evt == NULL) {
                        pet_throw_error(this, NULL, NULL, "Transmit TE event returned by its timeline was not completed there.\n");
                    } else if (te_evt->get_evt_tr_type() == TR_TYPE_RECEIVE) {
                        if (check_for_outstanding_progress_messages(te_evt->n_dst, te_evt->dst, te_evt->t_finish) == 0) {
                            te_evt = complete_te_event(te_evt);
                        } else {
                            re_fill_queue = true;
                        }
                    }

                } else {
                    /* for ( std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it ) {
                        for ( std::map<PEAT_Rank, PET_Rank>::iterator rank_it = node_it->ranks.begin(); rank_it != node_it->ranks.end(); ++rank_it ) {
                            if ( rank_it->second.event_being_estimated ) {
                                rank_it->second.event_being_estimated->check_estimated();
                            }
                        }
                        min_event = min_ee_event(min_event, node_it->e_timeline.get_min_event());
                    } */
                    if (min_event == NULL) {
                        no_more_events(true); // to set debug point here
                        return true;
                    }
                }
                if (re_fill_queue)
                    break;
            }
        }
    } while (e_timeline_state_changed && previous_processed_events + event_processed_delta > event_processed &&
             event_processed < previous_processed_events + garbage_limit);
    // some event is not ready (nothing was estimated then), nothing was read and no timeline changed: the next pass
    // repeats this one exactly. Some ranks may be not read to the end: their events wait for the one that is not ready
    iteration_stalled = !enough_events && !e_timeline_state_changed && previous_processed_events == event_processed && previous_records_read == records_read;
    return false;
}
void PET_Core::write_ompt_regions()
{
#pragma omp parallel
    {
#pragma omp for schedule(dynamic)
        for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
            for (std::map<PEAT_Rank, PET_Rank>::iterator rank_it = node_it->ranks.begin(); rank_it != node_it->ranks.end(); ++rank_it) {
                for (std::list<PET_Event *>::iterator event_it = rank_it->second.omp_parallel_sections.begin(); event_it != rank_it->second.omp_parallel_sections.end(); ++event_it) {
                    PET_Event *event = *event_it;
                    PEAT_Clock head = event->t_time.func.in - event->e_time.func.in;
                    PEAT_Clock tail = event->t_time.func.out - event->e_time.func.out;
                    event->sub_t_ae = tail - head; // to eliminate error thrown during write;
                    event->write_event(output_MPI, output_bind);
                }
            }
        }
    }
}
TE_Event *min_te_event(TE_Event *e, TE_Event *e_tmp)
{
    if (e == NULL) {
        return e_tmp;
    }
    if (e_tmp == NULL) {
        return e;
    }
    if (e_tmp->t_finish != e->t_finish)
        return e_tmp->t_finish < e->t_finish ? e_tmp : e;
    // the same time: those being sent first, then the first node; the nodes are searched in parallel, the order of the threads must not decide
    const PEAT_Bool sent = e->get_evt_tr_type() == TR_TYPE_TRANSMIT, sent_tmp = e_tmp->get_evt_tr_type() == TR_TYPE_TRANSMIT;
    if (sent != sent_tmp)
        return sent_tmp ? e_tmp : e;
    return (sent ? e_tmp->n_src < e->n_src : e_tmp->n_dst < e->n_dst) ? e_tmp : e;
}

TE_Event *PET_Core::update_te_timelines_parallel(PEAT_Clock clk)
{
    TE_Event *e = NULL;
#pragma omp declare reduction(min : TE_Event * : omp_out = min_te_event(omp_out, omp_in)) initializer(omp_priv = NULL)
#pragma omp parallel shared(clk) reduction(min : e)
    {
#pragma omp for schedule(dynamic)
        for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
            e = min_te_event(e, node_it->update_te_timelines_write(clk));
        }
#pragma omp for schedule(dynamic)
        for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
            e = min_te_event(e, node_it->update_te_timelines_read(clk));
        }
    }
    return e;
}

TE_Event *PET_Core::update_te_timelines(PEAT_Clock clk)
{
    TE_Event *evt = update_te_timelines_parallel(clk);
    if (fabric_timeline) {
        evt = min_te_event(evt, fabric_timeline->update_write(clk, false));
        evt = min_te_event(evt, fabric_timeline->update_read(clk, false));
    }
    return evt;
}

TE_Event *PET_Core::insert_te_event(TE_Event *evt)
{
    if (fabric_timeline && evt->tr_env.t_id == PET_TRANSPORT_NIC)
        return fabric_timeline->insert(evt);
    return (nodes.at(evt->n_src).insert_te_event(evt));
}

TE_Event *PET_Core::complete_te_event(TE_Event *evt)
{
    // assert(evt);
    // assert(evt->tr_env);
    if (evt == NULL) {
        pet_throw_error(this, NULL, NULL, "Event is NULL.\n");
    }
    if (fabric_timeline && evt->tr_env.t_id == PET_TRANSPORT_NIC)
        return fabric_timeline->complete(evt);
    if (evt->get_evt_tr_type() == TR_TYPE_TRANSMIT)
        return (nodes.at(evt->n_src).complete_te_event(evt));
    if (evt->get_evt_tr_type() == TR_TYPE_RECEIVE)
        return (nodes.at(evt->n_dst).complete_te_event(evt));
    return NULL;
}
PEAT_Num PET_Core::check_for_outstanding_progress_messages(PEAT_Node node, PEAT_Rank rank, PEAT_Clock time)
{
    return nodes.at(node).ranks.at(rank).check_for_outstanding_progress_messages(time);
}

void PET_Core::cache()
{
    PEAT_Rank ranks = globals.pe_MPI_files_in_rank.size();
    PEAT_Rank start_rank = globals.pe_MPI_files_in_rank.begin()->first;
    PEAT_Rank finish_rank = globals.pe_MPI_files_in_rank.rbegin()->first;
    PEAT_Rank ranks_processed = 0;
#pragma omp parallel for schedule(dynamic) // private(trace_line_MPI, trace_line_TRC)
    for (PEAT_Rank rank = start_rank; rank <= finish_rank; ++rank) {
        // PET_Node &node = nodes[ptp->get_tgt_node(rank->first)];
        PEAT_Ratio start_caching = Wtime();
        PET_Rank *pet_rank = get_pet_rank(rank);
        pet_rank->check_and_allocate_threads(user_region_file->last_thread_idx.at(rank));
#pragma omp critical
        {
            printf("Caching rank %d.\n", rank);
            fflush(stdout);
        }
        PEAT_UID last_event_idx = user_region_file->last_event_idx[rank];
        PEAT_UID events_to_read = last_event_idx * globals.read_ahead_ratio;
        PET_Event *event;
        do {
#ifdef PEAT_OMP
            String_Split &trace_line_MPI = trace_line_MPIs[omp_get_thread_num()];
            String_Split &trace_line_TRC = trace_line_TRCs[omp_get_thread_num()];
#endif
            trace_line_MPI.clear();
            trace_line_TRC.clear();
            event = get_event(rank, trace_line_MPI, trace_line_TRC);
        } while (event->ids[0] < events_to_read);
        PEAT_Ratio time = Wtime() - start_caching;
        PEAT_Ratio cache_bw = (events_to_read + 1) / time;
#pragma omp critical
        {
            ranks_processed++;
            printf("Done caching rank %d. %lld of %lld events read. Speed is %.2lf events per second. Ranks processed %d of %d.\n", rank, events_to_read + 1, last_event_idx + 1, cache_bw, ranks_processed, ranks);
            fflush(stdout);
        }
    }
}

static void dump_event_line(FILE *fp, const char *indent, PET_Event *evt)
{
    fprintf(fp, "%s%s(%s) t=%d in=%lld out=%lld written=%d initiated=%d started=%d finished=%d estimated=%d bound=%d reason=%d ee=%lld nested=%lld\n",
            indent, global_func_id.name_by_idx(evt->func_id), evt->ids_str().c_str(), (int)evt->thread_id,
            (long long)evt->e_time.func.in, (long long)evt->e_time.func.out,
            (int)evt->is_written, (int)evt->is_initiated, (int)evt->estimation_started, (int)evt->finish_calculations,
            (int)evt->is_estimated(), (int)evt->is_bound(), (int)evt->pending_reason, (long long)evt->remaining_ee_events, (long long)evt->nested_events.size());
}

void pet_dump_event_tree(FILE *fp, int depth, PET_Event *evt)
{
    dump_event_line(fp, std::string(depth * 4, ' ').c_str(), evt);
    if (depth < 4) {
        PEAT_Num size = evt->nested_events.size();
        for (PEAT_Num i = 0; i < size; i++) {
            pet_dump_event_tree(fp, depth + 1, evt->nested_events[i]);
        }
    }
}

void PET_Core::dump_stall_state(FILE *fp)
{
    fprintf(fp, "==== estimation stalled: %lld events processed, %ld useless / %ld useful iterations ====\n", (long long)event_processed, useless_iterations, useful_iterations);
    for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
        Estimation_Event *ee = node_it->e_timeline.get_min_event();
        if (ee) {
            fprintf(fp, "node pending estimation event: type=%d start=%lld owner=%s(%lld) submiter=%s(%lld)\n", (int)ee->type, (long long)ee->start,
                    ee->owner ? global_func_id.name_by_idx(ee->owner->func_id) : "-", ee->owner ? (long long)ee->owner->ids[0] : -1LL,
                    ee->submiter ? global_func_id.name_by_idx(ee->submiter->func_id) : "-", ee->submiter ? (long long)ee->submiter->ids[0] : -1LL);
        }
        for (std::map<PEAT_Rank, PET_Rank>::iterator rank_it = node_it->ranks.begin(); rank_it != node_it->ranks.end(); ++rank_it) {
            fprintf(fp, "rank %d read=%d\n", rank_it->first, (int)is_rank_read(rank_it->first));
            for (std::vector<PET_Thread *>::iterator thread_it = rank_it->second.threads.begin(); thread_it != rank_it->second.threads.end(); ++thread_it) {
                int shown = 0;
                for (std::list<PET_Event *>::iterator event_it = (*thread_it)->active_events.begin(); event_it != (*thread_it)->active_events.end() && shown < 6; ++event_it) {
                    PET_Event *evt = *event_it;
                    if (evt->is_written)
                        continue;
                    pet_dump_event_tree(fp, 1, evt);
                    if (shown == 0 && !evt->estimation_started) { // what handle_event() would decide for the head event
                        PEAT_Bool b = evt->bind();
                        PEAT_Bool r = b ? evt->ready_to_estimate() : false;
                        fprintf(fp, "      head: bind()=%d ready_to_estimate()=%d\n", (int)b, (int)r);
                        std::list<Coll_Storage>::const_iterator collective;
                        PET_Collective_Event *cevt = dynamic_cast<PET_Collective_Event *>(evt);
                        if (cevt && get_coll_const(cevt, collective)) {
                            fprintf(fp, "      collective: assembled=%d members=%lld/%lld expected=%lld\n", (int)collective->assembled, (long long)collective->events.size(), (long long)collective->size, (long long)collective->expected_ranks.size());
                            for (std::map<PEAT_Rank, PET_Collective_Event *>::const_iterator m = collective->events.cbegin(); m != collective->events.cend(); ++m) {
                                fprintf(fp, "      member rank %d: %s(%lld) bound=%d ready_to_bind=%d estimated=%d written=%d\n", m->first, global_func_id.name_by_idx(m->second->func_id), (long long)m->second->ids[0], (int)m->second->is_bound(), (int)m->second->ready_to_bind(), (int)m->second->is_estimated(), (int)m->second->is_written);
                                for (PET_Event *kid = m->second->get_first_child_event(); kid != m->second; kid = m->second->get_next_child_event()) {
                                    fprintf(fp, "         kid %s(%s) bound=%d completion=%d\n", global_func_id.name_by_idx(kid->func_id), kid->ids_str().c_str(), (int)kid->is_bound(), (int)kid->completion_received());
                                }
                            }
                        }
                        const std::vector<PET_Event *> &kids = evt->child_iteration_list();
                        for (PEAT_Num k = 0; k < kids.size(); k++) {
                            if (kids[k])
                                fprintf(fp, "      kid %s(%s) bound=%d completion=%d\n", global_func_id.name_by_idx(kids[k]->func_id), kids[k]->ids_str().c_str(), (int)kids[k]->is_bound(), (int)kids[k]->completion_received());
                        }
                    }
                    shown++;
                }
            }
        }
    }
    fflush(fp);
}

/* The output of pet does not have the completion calls merged into others, the files of the collector still count them */
PEAT_UID PET_Core::get_missing_event_num()
{
    PEAT_UID missing = 0;
    if (!absolute_times)
        return missing;
    for (std::map<PEAT_Rank, PEAT_Bool>::const_iterator it = ranks_read.begin(); it != ranks_read.end(); ++it) {
        if (it->second)
            missing += user_region_file->last_event_idx.at(it->first) - get_pet_rank(it->first)->events_read;
    }
    return missing;
}

void PET_Core::estimate()
{
    PEAT_UID total_event_num = user_region_file->get_num_events(globals.my_ranks);
    int cur_percent = 1;
    // sort();
    // timeline.clear();
    cache();
#ifdef PEAT_OMP
    int thread_count = omp_get_max_threads(); // the per-thread buffers (trace_line_MPIs) hold this many
    if (thread_count > ptp->get_tgt_node_num()) {
        omp_set_num_threads(ptp->get_tgt_node_num());
    }
#endif
    PEAT_Ratio start_estimation = Wtime();
    PEAT_Ratio prev_step = start_estimation;
    PEAT_Bool finished = false;

    PEAT_UID prev_event_num = 0;
    PEAT_Num stalled_passes = 0;
    do {
        finished = process_events();
        process_exhaust_events();
        stalled_passes = iteration_stalled && !finished ? stalled_passes + 1 : 0;
        if (stalled_passes > 100) {
            fprintf(stderr, "Error: estimation cannot continue after %lld of %lld events: nothing is left to read for the waiting events and no "
                            "event can be estimated any more. Some event waits for a record the trace does not have, e.g. "
                            "nonblocking requests without completions (completion calls excluded from tracing?).%s\n",
                    (long long)event_processed, (long long)total_event_num, globals.verbose ? "" : " Rerun with --verbose for the state of the ranks.");
            if (globals.verbose)
                dump_stall_state(stderr);
            exit(1);
        }
        // Progress bar
        if (0 == globals.comm_rank) {
            if (event_processed > total_event_num * cur_percent / 100) {
                PEAT_Ratio cur_step = Wtime();
                PEAT_Ratio estimation_bw = ((PEAT_Ratio)(event_processed)) / (cur_step - start_estimation);
                PEAT_Ratio instant_bw = ((PEAT_Ratio)(event_processed - prev_event_num)) / (cur_step - prev_step);
                prev_event_num = event_processed;
                prev_step = cur_step;
                if (globals.verbose) {
                    // print_elems_in_queue();
                }
                printf("%3d%% Speed is %.2lf (%.2lf) events per second.\n", cur_percent, instant_bw, estimation_bw);
                fflush(stdout);
                cur_percent++;
            }
        }
    } while (event_processed < total_event_num && !finished);
    total_event_num -= get_missing_event_num();
    if (event_processed < total_event_num) {
        fprintf(stderr, "Warning: estimation ended with %lld of %lld events processed; the remaining ones could not be estimated (output is incomplete). "
                        "An eager threshold below that of the traced run may do it: sends that did not wait there wait for their receivers.\n",
                (long long)event_processed, (long long)total_event_num);
        if (globals.verbose)
            dump_stall_state(stderr);
    }
    write_ompt_regions();
 // todo insert metric here
    peat_print(stderr, "{}", peat_format("(rank {}: Loop counter {} Perf metric: )\n", globals.comm_rank, loop_counter));
    for (std::vector<PET_Node>::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        for (std::map<PEAT_Rank, PET_Rank>::const_iterator r_it = it->ranks.begin(); r_it != it->ranks.end(); ++r_it) {
            const PEAT_Rank rank = r_it->first;
            peat_print(stdout, "Speedup on Rank {} is {} Clocks. Tractor Overhead is {}\n", rank, r_it->second.sub_time, r_it->second.tractor_overhead_time);
        }
    }

    return;
}
/*
void PET_Core::update_current_event(PEAT_Clock start, PET_Event *event)
{
    PET_Event *evt = get_entry(event->rank, event->thread_id, start);
    if (evt == event) {
        remove_entry(event, start);
    }
    insert_entry(event);
}
*/
TE_Event *PET_Core::update_te_timelines_serial(PEAT_Clock clk)
{
    TE_Event *e = NULL;
    for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
        e = min_te_event(e, node_it->update_te_timelines_write(clk));
    }
    for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
        e = min_te_event(e, node_it->update_te_timelines_read(clk));
    }
    return e;
}

/* The CPU parts of the profiles are scaled by the ratio of the frequencies. A trace may have the frequency of the moment it
   was started in (tractor, where the kernel does not tell the one of the model): then the ratio is arbitrary */
void PET_Core::check_profile_cpu_freq() const
{
    const PEAT_FREQ trace = ptp->get_trace_cpu_freq(0);
    const std::map<std::string, std::string> &trace_info = ptp->get_trace_info(), &profile_info = func_split->get_info();
    const std::map<std::string, std::string>::const_iterator trace_cpu = trace_info.find("cpu"), profile_cpu = profile_info.find("cpu");
    const PEAT_Bool same_cpu = trace_cpu != trace_info.end() && profile_cpu != profile_info.end() && trace_cpu->second == profile_cpu->second;
    auto differ = [trace](PEAT_FREQ profile) { return profile > 0 && trace > 0 && (profile > trace * 1.02 || profile < trace * 0.98); };
    const char *advice = "set it to 0 in the profile if it was measured on this machine.";
    if (same_cpu && differ(func_split->get_cpu_frequency()))
        peat_print(stderr, "The function split profile and the trace are of the same CPU ({}) but of {} and {} MHz: the CPU parts of the calls are scaled by that ratio; {}\n", trace_cpu->second, func_split->get_cpu_frequency() / 1000000, trace / 1000000, advice);
    for (const PET_Ext_Transport_Environment &profile : transport->te_orig) {
        // of another CPU for sure: nothing to say. The transport profile itself does not name its CPU
        if (!profile.initialized || !differ(profile.cpu_frequency) || (!same_cpu && profile_cpu != profile_info.end() && trace_cpu != trace_info.end()))
            continue;
        peat_print(stderr, "The transport profile (transport {}) is of a CPU of {} MHz, the trace of {} MHz: its CPU delays are scaled by that ratio; {}\n", (int)profile.t_id, profile.cpu_frequency / 1000000, trace / 1000000, advice);
    }
}
PEAT_Bool PET_Core::assign_transport(TE_Event &evt, PEAT_MPI_Func_ID func_id, PEAT_MPI_Func_ID parent_id)
{
    PEAT_Rank src = evt.src;
    PEAT_Rank dst = evt.dst;
    PEAT_Node n_src = ptp->get_tgt_node(src);
    PEAT_Node n_dst = ptp->get_tgt_node(dst);
    PEAT_Proc p_src = ptp->get_tgt_package(src);
    PEAT_Proc p_dst = ptp->get_tgt_package(dst);
    evt.n_src = n_src;
    evt.n_dst = n_dst;
    evt.p_src = p_src;
    evt.p_dst = p_dst;
    PET_Transports t_num = PET_TRANSPORT_MAX;
    if (n_src != n_dst) {
        // internode
        t_num = PET_TRANSPORT_NIC;
    } else {
        if (p_src != p_dst) {
            t_num = PET_TRANSPORT_QPI;
        } else {
            if (globals.HBM_enabled) {
                t_num = PET_TRANSPORT_HBM;
            } else {
                t_num = PET_TRANSPORT_DDR;
            }
        }
    }
    // assert(t_num != PET_TRANSPORT_MAX);
    if (t_num == PET_TRANSPORT_MAX) {
        pet_throw_error(this, evt.owner, &evt, "No aproppriate transport found.\n");
    }
    if (parent_id == TMPI_FUNC_ID_NONE)
        parent_id = func_id;
    PEAT_Num numa_ppn = ptp->get_numa_pp(n_src, p_src);
    evt.tr_env = transport->get_env(t_num, func_id, parent_id, evt.size, numa_ppn, globals.transport_selector);
    evt.tr_env.func_id = func_id;
    if (fabric && t_num == PET_TRANSPORT_NIC)
        evt.tr_env.general_lat = __max__(evt.tr_env.general_lat + fabric->get_latency_change(n_src, n_dst), (PET_LAT)1);
    return true;
}

PEAT_Bool PET_Core::write_event_and_update_stat(PET_Event *event)
{
    if (!event->sub_t_applied && !no_estimation()) {
        if (event->is_written)
            return false;
    }
    if (globals.verbose)
        peat_print(stderr, "{} Rank:{}({}).ID:{}. Done.\n", global_func_id.name_by_idx(event->func_id), event->rank, event->thread_id, event->ids_str());
    event = event->write_event(output_MPI, output_bind);
    if (!event)
        return false;
#pragma omp atomic
    event_processed++;

#pragma omp critical(pet_stat) // the statistics are shared by the threads of all nodes
    if (event) {
        // update stat here
        if (event->check_real_tx()) {
            stat.add_mpi_length_stat(Event_Set_Stat::tst_orig, event->rank, event->func_id, event->get_tx_bytes(), event->o_event_parts.meat);
            stat.add_mpi_length_stat(Event_Set_Stat::tst_trc, event->rank, event->func_id, event->get_tx_bytes(), event->o_event_parts.meat);
            stat.add_mpi_length_stat(Event_Set_Stat::tst_post, event->rank, event->func_id, event->get_tx_bytes(), event->event_parts.meat);
        }

        PEAT_Bool is_rndv = false, is_not_verified = false;
        if (event->get_event_type() == PET_EVENT_TYPE_TOR) {
            PET_ToR_Event *evt = (PET_ToR_Event *)event;
            if (evt->check_tx()) {
                is_rndv = evt->is_rdv(PET_DIRECTION_TX);
                is_not_verified = !evt->guess_blocking();
            }
        }
        stat.add_event_stat(Event_Set_Stat::tst_orig, event->get_msg_transport_id(), event->rank, event->func_id, event->parent_func_id, 0, event->stat_counts_volume(), event->get_ranks_num(), event->get_real_tx_bytes(), event->get_real_rx_bytes(),
                            event->o_event_parts.prolog, event->o_event_parts.meat, event->get_centre_code(Event_Set_Stat::tst_orig), event->o_event_parts.epilog,
                            event->o_event_parts.stat.wait, event->o_event_parts.stat.overlap, is_rndv, is_not_verified);
        stat.add_event_stat(Event_Set_Stat::tst_trc, event->get_msg_transport_id(), event->rank, event->func_id, event->parent_func_id, 0, event->stat_counts_volume(), event->get_ranks_num(), event->get_real_tx_bytes(), event->get_real_rx_bytes(),
                            event->o_event_parts.prolog, event->o_event_parts.meat, event->get_centre_code(Event_Set_Stat::tst_trc), event->o_event_parts.epilog,
                            event->o_event_parts.stat.wait, event->o_event_parts.stat.overlap, is_rndv, is_not_verified);
        if (!no_estimation()) {
            stat.add_event_stat(Event_Set_Stat::tst_post, event->get_msg_transport_id(), event->rank, event->func_id, event->parent_func_id, 0, event->stat_counts_volume(), event->get_ranks_num(), event->get_real_tx_bytes(), event->get_real_rx_bytes(),
                                event->event_parts.prolog, event->event_parts.stat.transport, event->get_centre_code(Event_Set_Stat::tst_post), event->event_parts.epilog,
                                event->event_parts.stat.wait, event->event_parts.stat.overlap, is_rndv, is_not_verified);
        }
        if (globals.gather_transport_stat) {
            stat.add_ts_fs_event_stat(Event_Set_Stat::tst_trc, event);
            stat.add_split_stat(event);
            //		stat.add_ts_fs_event_stat(Event_Set_Stat::tst_post, event);
        }

        stat.add_mpi_event_stat(Event_Set_Stat::tst_orig, event->rank, event->func_id, event->thread_id,
                                event->o_time.func.in,
                                event->o_time.func.out,
                                event->o_time.func.duration(),
                                event->o_event_parts.prolog + event->o_event_parts.epilog +
                                    event->o_time.mpi.in - event->o_time.func.in + event->o_time.func.out - event->o_time.mpi.out);
        stat.add_mpi_event_stat(Event_Set_Stat::tst_trc, event->rank, event->func_id, event->thread_id,
                                event->t_time.func.in,
                                event->t_time.func.out,
                                event->t_time.func.duration(),
                                event->o_event_parts.prolog + event->o_event_parts.epilog);
        if (!no_estimation()) {
            stat.add_mpi_event_stat(Event_Set_Stat::tst_post, event->rank, event->func_id, event->thread_id,
                                    event->e_time.func.in,
                                    event->e_time.func.out,
                                    event->e_time.func.duration(),
                                    event->event_parts.prolog + event->event_parts.epilog);
        }
        if (event->get_first_child_event() != event) {
            for (PET_Event *evt = event->get_first_child_event(); evt != event; evt = event->get_next_child_event()) {
                // a nested record of the trace, or a part pet split the compound call into (no container): one level down
                const PEAT_Num stat_level = __max__(evt->nesting_level(), (PEAT_Num)1);
                if (evt->check_real_tx()) {
                    stat.add_mpi_length_stat(Event_Set_Stat::tst_orig, evt->rank, evt->func_id, evt->get_real_tx_bytes(), evt->o_event_parts.meat);
                    stat.add_mpi_length_stat(Event_Set_Stat::tst_trc, evt->rank, evt->func_id, evt->get_real_tx_bytes(), evt->o_event_parts.meat);
                    if (!no_estimation()) {
                        stat.add_mpi_length_stat(Event_Set_Stat::tst_post, evt->rank, evt->func_id, evt->get_real_tx_bytes(), evt->event_parts.meat);
                    }
                }
                PEAT_Bool is_rndv = false, is_not_verified = false;
                if (event->get_event_type() == PET_EVENT_TYPE_TOR) {
                    PET_ToR_Event *evt_x = (PET_ToR_Event *)evt;
                    if (evt_x->check_tx()) {
                        is_rndv = evt_x->is_rdv(PET_DIRECTION_TX);
                        is_not_verified = evt_x->guess_blocking();
                    }
                }
                stat.add_event_stat(Event_Set_Stat::tst_orig, evt->get_msg_transport_id(), evt->rank, evt->func_id, event->parent_func_id, stat_level, evt->stat_counts_volume(), evt->get_ranks_num(), evt->get_real_tx_bytes(), evt->get_real_rx_bytes(),
                                    evt->o_event_parts.prolog, evt->o_event_parts.meat, evt->get_centre_code(Event_Set_Stat::tst_orig), evt->o_event_parts.epilog,
                                    evt->o_event_parts.stat.wait, evt->o_event_parts.stat.overlap, is_rndv, is_not_verified);
                stat.add_event_stat(Event_Set_Stat::tst_trc, evt->get_msg_transport_id(), evt->rank, evt->func_id, event->parent_func_id, stat_level, evt->stat_counts_volume(), evt->get_ranks_num(), evt->get_real_tx_bytes(), evt->get_real_rx_bytes(),
                                    evt->o_event_parts.prolog, evt->o_event_parts.meat, evt->get_centre_code(Event_Set_Stat::tst_trc), evt->o_event_parts.epilog,
                                    evt->o_event_parts.stat.wait, evt->o_event_parts.stat.overlap, is_rndv, is_not_verified);
                if (!no_estimation()) {
                    stat.add_event_stat(Event_Set_Stat::tst_post, evt->get_msg_transport_id(), evt->rank, evt->func_id, event->parent_func_id, stat_level, evt->stat_counts_volume(), evt->get_ranks_num(), evt->get_real_tx_bytes(), evt->get_real_rx_bytes(),
                                        evt->event_parts.prolog, evt->event_parts.stat.transport, evt->get_centre_code(Event_Set_Stat::tst_post), evt->event_parts.epilog,
                                        evt->event_parts.stat.wait, evt->event_parts.stat.overlap, is_rndv, is_not_verified);
                }
                if (globals.gather_transport_stat) {
                    stat.add_ts_fs_event_stat(Event_Set_Stat::tst_trc, evt);
                    stat.add_split_stat(evt);
                    //				stat.add_ts_fs_event_stat(Event_Set_Stat::tst_post, evt);
                }
            }
        }
#if 0
		//overall stat
		stat.add_event_stat( Event_Set_Stat::tst_orig, PEAT_ERROR_INVALID_PARAM, event->func_id, event->get_tx_bytes(), event->get_rx_bytes(),
			event->o_event_parts.prolog + event->o_event_parts.epilog,
			event->o_event_parts.stat.transport, event->o_event_parts.stat.wait, event->o_event_parts.stat.overlap );
		stat.add_event_stat( Event_Set_Stat::tst_post, PEAT_ERROR_INVALID_PARAM, event->func_id, event->get_tx_bytes(), event->get_rx_bytes(),
			event->event_parts.prolog + event->event_parts.epilog,
			event->event_parts.stat.transport, event->event_parts.stat.wait, event->o_event_parts.stat.overlap );
#endif
        register_parallel_region(event);
    }
    return true;
}
static const char *model_name(const Event_Set_Stat::t_stat_type type)
{
    switch (type) {
    case Event_Set_Stat::tst_orig:
        return "Original run, as traced";
    case Event_Set_Stat::tst_trc:
        return "Original run without the tracer's time";
    case Event_Set_Stat::tst_post:
        return "Estimated run";
    default:
        return "Unknown run";
    }
}
static void print_rule(size_t width)
{
    printf("%s\n", std::string(width, '-').c_str());
}
static PEAT_Ratio percent(const PEAT_Ratio part, const PEAT_Ratio whole)
{
    return whole > 0 ? 100 * part / whole : 0;
}

PEAT_Ratio PET_Core::print_report(const Event_Set_Stat::t_stat_type type)
{
    PEAT_Clock total_start = LLONG_MAX, total_init_start = LLONG_MAX, total_fin_start = LLONG_MAX;
    PEAT_Clock total_stop = LLONG_MIN, total_init_stop = LLONG_MIN, total_fin_stop = LLONG_MIN;
    PEAT_Clock all_ranks_mpi_len = 0, all_ranks_user_len = 0, all_ranks_user_len_covered = 0, all_ranks_init_len = 0, all_ranks_fin_len = 0;
    PEAT_Rank worst_covered_rank = PEAT_ERROR_INVALID_PARAM, min_transport_len_rank = PEAT_ERROR_INVALID_PARAM;
    PEAT_Clock worst_covered_rank_covered = 0, worst_covered_rank_non_covered = 0, non_covered_max = 0,
               min_transport_len = LLONG_MAX, min_transport_rank_len = 0;
    PEAT_FREQ local_freq = 0; // get_trace_freq();//TODO add option to set it in 1 to show TSC instead second
    if (Event_Set_Stat::tst_post == type || Event_Set_Stat::tst_orig == type || Event_Set_Stat::tst_trc == type) {
        local_freq = get_trace_freq();
    } else {
        assert(!"unknown Event_Set_Stat in PET_Core::print_report");
    }
    assert(local_freq);
    const size_t width = 144;
    printf("\n%s. Clock %lld Hz, MPI_Pcontrol %s\n", model_name(type), (long long)local_freq, globals.pcontrol_mode ? "on" : "off");
    print_rule(width);
    printf("%6s  %21s  %21s  %19s  %36s  %29s\n", "", "Events        ", "Run time, s     ", "Message, s     ", "MPI                 ", "User code, clocks      ");
    printf("%6s  %10s %10s  %10s %10s  %9s %9s  %11s %7s %9s %6s  %14s %14s\n", "Rank", "MPI", "user", "start", "end", "shortest", "longest",
           "transport %", "cpu %", "total, s", "%", "covered", "not covered");
    print_rule(width);
    const std::map<PEAT_Rank, Stat> &stat_local = stat.get_stat(type);
    for (std::map<PEAT_Rank, Stat>::const_iterator it = stat_local.begin(); it != stat_local.end(); ++it) {
        const Stat &st = it->second;
        PEAT_Ratio rank_len = PEAT_Ratio((st.rank_end - st.rank_start));
        if ((Event_Set_Stat::tst_orig == type || Event_Set_Stat::tst_trc == type) && globals.pcontrol_mode) {
            rank_len -= st.pcontrol_removed_user_code_length;
        }
        total_start = __min__(total_start, st.rank_start);
        total_stop = __max__(total_stop, st.rank_end);
        total_init_start = __min__(total_init_start, st.rank_mpi_init_start);
        total_init_stop = __max__(total_init_stop, st.rank_mpi_init_end);
        total_fin_start = __min__(total_fin_start, st.rank_mpi_finalize_start);
        total_fin_stop = __max__(total_fin_stop, st.rank_mpi_finalize_end);

        all_ranks_mpi_len += (st.cpu_len + st.transport_len);
        all_ranks_user_len += st.covered_UR_length + st.uncovered_UR_length;
        all_ranks_user_len_covered += st.covered_UR_length;
        all_ranks_init_len += st.rank_mpi_init_end - st.rank_mpi_init_start;
        all_ranks_fin_len += st.rank_mpi_finalize_end - st.rank_mpi_finalize_start;
        if (non_covered_max < st.uncovered_UR_length) {
            non_covered_max = st.uncovered_UR_length;
            worst_covered_rank = it->first;
            worst_covered_rank_covered = st.covered_UR_length;
            worst_covered_rank_non_covered = st.uncovered_UR_length;
        }
        if (min_transport_len > st.transport_len) {
            min_transport_len = st.transport_len;
            min_transport_len_rank = it->first;
            min_transport_rank_len = (PEAT_Clock)rank_len;
        }
        const PEAT_Clock mpi_len = st.cpu_len + st.transport_len;
        printf("%6d  %10lld %10lld  %10.3f %10.3f  %9.2e %9.2e  %11.2f %7.2f %9.2e %6.2f  %14lld %14lld\n", it->first, (long long)st.num_events, (long long)st.changed_UR_num,
               (PEAT_Ratio)st.rank_start / local_freq, (PEAT_Ratio)st.rank_end / local_freq,
               (PEAT_Ratio)st.get_min_msg_length() / local_freq, (PEAT_Ratio)st.get_max_msg_length() / local_freq,
               percent((PEAT_Ratio)st.transport_len, rank_len), percent((PEAT_Ratio)st.cpu_len, rank_len), (PEAT_Ratio)mpi_len / local_freq, percent((PEAT_Ratio)mpi_len, rank_len),
               (long long)st.covered_UR_length, (long long)st.uncovered_UR_length);
    }
    print_rule(width);
    PEAT_Ratio model_total_length = (PEAT_Ratio)(total_stop - total_start);
    const PEAT_Ratio all_len = (PEAT_Ratio)(all_ranks_mpi_len + all_ranks_user_len);
    printf("Run time      %12.6f s, MPI %.2f%% of the time of all ranks, user code covered %.1f%%\n", model_total_length / local_freq,
           percent((PEAT_Ratio)all_ranks_mpi_len, all_len), percent((PEAT_Ratio)all_ranks_user_len_covered, (PEAT_Ratio)all_ranks_user_len));
    printf("Parallel part %12.6f s, from the end of MPI_Init to MPI_Finalize\n", (PEAT_Ratio)(total_fin_start - total_init_stop) / local_freq);
    printf("MPI_Init      %12.6f s in all ranks (%.2f%%), from %.3f to %.3f\n", (PEAT_Ratio)all_ranks_init_len / local_freq, percent((PEAT_Ratio)all_ranks_init_len, all_len),
           (PEAT_Ratio)total_init_start / local_freq, (PEAT_Ratio)total_init_stop / local_freq);
    printf("MPI_Finalize  %12.6f s in all ranks (%.2f%%), from %.3f to %.3f\n", (PEAT_Ratio)all_ranks_fin_len / local_freq, percent((PEAT_Ratio)all_ranks_fin_len, all_len),
           (PEAT_Ratio)total_fin_start / local_freq, (PEAT_Ratio)total_fin_stop / local_freq);
    if (type == Event_Set_Stat::tst_post) {
        PEAT_Ratio rank_non_covered_percent = worst_covered_rank_non_covered ? 100.0 * PEAT_Ratio(worst_covered_rank_non_covered) / PEAT_Ratio(worst_covered_rank_non_covered + worst_covered_rank_covered) : 0;
        printf("Worst covered rank: %d (%.2f%%)\n", worst_covered_rank, rank_non_covered_percent);
        printf("Minimum transport time: %lld (%.2f%%) in rank %d\n", min_transport_len, 100 * PEAT_Ratio(min_transport_len) / PEAT_Ratio(min_transport_rank_len), min_transport_len_rank);
    }
    return model_total_length / local_freq;
}

void PET_Core::print_channel_use(PEAT_Ratio run_time)
{
    const char *const names[PET_TRANSPORT_MAX] = {"DDR", "HBM", "QPI", "NIC", "COLL"};
    const PEAT_Ratio freq = (PEAT_Ratio)get_trace_freq();
    const size_t width = 110;
    PEAT_Bool is_empty = true;
    for (size_t node = 0; node < nodes.size(); node++) {
        for (int t = 0; t < PET_TRANSPORT_MAX; t++) {
            const SEQ_Timeline *const channel = dynamic_cast<SEQ_Timeline *>(nodes[node].get_transenv((PET_Transports)t));
            if (channel == NULL)
                continue;
            for (const PET_Channel_Use *use : {&channel->sent, &channel->received}) {
                if (use->max_transfers == 0)
                    continue;
                if (is_empty) {
                    printf("\nEstimated use of the serial transports of a node: with a transfer (Busy), with more than one (>1)\n");
                    print_rule(width);
                    printf("%6s  %-9s  %-7s  %10s  %15s  %11s %6s  %11s %6s  %5s  %8s\n", "Node", "Transport", "Side", "Messages", "Bytes", "Busy, s", "%", ">1, s", "%", "Max", "Bytes/ns");
                    print_rule(width);
                    is_empty = false;
                }
                const PEAT_Ratio busy = use->busy / freq, shared = use->shared / freq;
                printf("%6zu  %-9s  %-7s  %10lld  %15lld  %11.6f %6.2f  %11.6f %6.2f  %5lld  %8.2f\n", node, names[t], use == &channel->sent ? "send" : "receive",
                       (long long)use->messages, (long long)use->bytes, busy, percent(busy, run_time), shared, percent(shared, run_time), (long long)use->max_transfers,
                       busy > 0 ? (PEAT_Ratio)use->bytes / busy / 1e9 : 0);
            }
        }
    }
    if (!is_empty)
        print_rule(width);
    if (fabric_timeline)
        fabric_timeline->print_use(run_time, freq);
}

/* Sorted by the time of the last run there is, then by the one before it */
struct PET_Late_Cost {
    PEAT_Late_Partners::Cost run[PET_Imbalance::RUNS];
    void add(const PET_Late_Cost &right)
    {
        for (int i = 0; i < PET_Imbalance::RUNS; i++) {
            run[i].calls += right.run[i].calls;
            run[i].clocks += right.run[i].clocks;
        }
    }
};
typedef std::pair<PEAT_Rank, PET_Late_Cost> PET_Late_Rank;
static std::vector<PET_Late_Rank> sort_by_cost(const std::map<PEAT_Rank, PET_Late_Cost> &costs)
{
    std::vector<PET_Late_Rank> sorted(costs.begin(), costs.end());
    std::sort(sorted.begin(), sorted.end(), [](const PET_Late_Rank &l, const PET_Late_Rank &r) {
        for (int i = PET_Imbalance::RUNS - 1; i >= 0; i--) {
            if (l.second.run[i].clocks != r.second.run[i].clocks)
                return l.second.run[i].clocks > r.second.run[i].clocks;
        }
        return l.first < r.first;
    });
    return sorted;
}
static void print_late_cost(const std::string &late_rank, const std::string &rank, const PET_Late_Cost &cost, int runs)
{
    printf("%9s %12s", late_rank.c_str(), rank.c_str());
    for (int i = 0; i < runs; i++)
        printf("  %10lld %14lld", (long long)cost.run[i].calls, (long long)cost.run[i].clocks);
    printf("\n");
}
void PET_Core::print_late_partners()
{
    const int runs = no_estimation() ? 1 : PET_Imbalance::RUNS;
    std::map<PEAT_Rank, std::map<PEAT_Rank, PET_Late_Cost>> costs; // [late rank][waiting rank]
    std::map<PEAT_Rank, PET_Late_Cost> late, waiting;
    for (int run = 0; run < runs; run++) {
        for (const auto &[late_rank, by_rank] : imbalance.partners[run].costs[0]) {
            for (const auto &[rank, cost] : by_rank) {
                if (cost.calls > 0) // else charged to another partner later
                    costs[late_rank][rank].run[run] = cost;
            }
        }
    }
    if (costs.empty())
        return;
    for (const auto &[late_rank, by_rank] : costs) {
        for (const auto &[rank, cost] : by_rank) {
            late[late_rank].add(cost);
            waiting[rank].add(cost);
        }
    }
    size_t width = 22 + 27 * runs;
    printf("\nWaits for late partners, clocks\n");
    print_rule(width);
    printf("%9s %12s  %25s", "", "", "Original run       ");
    if (runs > 1)
        printf("  %25s", "Estimated run      ");
    printf("\n%9s %12s", "Late rank", "Waiting rank");
    for (int i = 0; i < runs; i++)
        printf("  %10s %14s", "Calls", "Time");
    printf("\n");
    print_rule(width);
    for (const PET_Late_Rank &late_rank : sort_by_cost(late)) {
        print_late_cost(std::to_string(late_rank.first), "all", late_rank.second, runs);
        for (const PET_Late_Rank &rank : sort_by_cost(costs.at(late_rank.first)))
            print_late_cost("", std::to_string(rank.first), rank.second, runs);
    }
    print_rule(width);
    for (const PET_Late_Rank &rank : sort_by_cost(waiting))
        print_late_cost("all", std::to_string(rank.first), rank.second, runs);
    print_rule(width);

    std::map<std::string, PEAT_MPI_Func_ID> functions; // that waited in one of the runs
    for (int run = 0; run < runs; run++) {
        for (const auto &[func_id, cost] : imbalance.functions[run]) {
            if (cost.late > 0)
                functions[global_func_id.name_by_idx(func_id)] = func_id;
        }
    }
    width = 30 + 26 * runs;
    printf("\nWaits for late partners by function, clocks and %% of the time of the calls that could wait\n");
    print_rule(width);
    printf("%-30s  %24s", "", "Original run      ");
    if (runs > 1)
        printf("  %24s", "Estimated run     ");
    printf("\n%-30s", "Function");
    for (int i = 0; i < runs; i++)
        printf("  %14s %9s", "Time", "%");
    printf("\n");
    print_rule(width);
    for (const auto &[name, func_id] : functions) {
        printf("%-30s", name.c_str());
        for (int run = 0; run < runs; run++) {
            const auto cost = imbalance.functions[run].find(func_id);
            if (cost == imbalance.functions[run].end())
                printf("  %14s %9s", "-", "-"); // it is not known if it waited
            else
                printf("  %14lld %9.2f", (long long)cost->second.late, percent((PEAT_Ratio)cost->second.late, (PEAT_Ratio)cost->second.length));
        }
        printf("\n");
    }
    print_rule(width);
    if (runs > 1)
        printf("The estimated run includes the rendezvous sends: whether such a send waited in the original run is not known\n");
}

void PET_Core::print_parallel_region_report(const Event_Set_Stat::t_stat_type type)
{
    assert(ptp);

    PEAT_Clock local_freq = 0; // get_trace_freq();//TODO add option to set it in 1 to show TSC instead second
    if (Event_Set_Stat::tst_post == type || Event_Set_Stat::tst_orig == type || Event_Set_Stat::tst_trc == type) {
        local_freq = get_trace_freq();
    } else {
        assert(!"unknow Event_Set_Stat in PET_Core::print_report");
    }
    std::string head_line = std::string(model_name(type)) + ". MPI_Pcontrol sections,";
    if (globals.pcontrol_mode_rank >= 0) {
        head_line += " rank " + std::to_string(globals.pcontrol_mode_rank);
    } else {
        head_line += " all ranks";
    }
    head_line += peat_format(". Clock {} Hz, PPN ", local_freq);
    if (Event_Set_Stat::tst_post == type && globals.target_ppn > 0) {
        head_line += std::to_string(globals.target_ppn);
        const PEAT_Rank total_rank_count = (PEAT_Rank)ptp->get_rank_num();
        if (globals.target_ppn < total_rank_count) {
            const PEAT_Rank fully_loaded_nodes = total_rank_count / globals.target_ppn;
            const PEAT_Rank remainder = total_rank_count - (fully_loaded_nodes * globals.target_ppn);
            if (remainder > 0) {
                head_line += "," + std::to_string(remainder);
            }
        }
    } else if (Event_Set_Stat::tst_post == type && !globals.target_map_file.empty()) {
        PEAT_Num previous = PEAT_INVALID_SIZE;
        std::string delimeter_str;
        for (const PEAT_Num ppn : ptp->get_tgt_nodes_PPN()) {
            if (ppn != previous) {
                head_line += delimeter_str + std::to_string(ppn);
                delimeter_str = ",";
            }
            previous = ppn;
        }
    } else {
        PEAT_Rank previous = PEAT_INVALID_SIZE;
        std::string delimeter_str;
        for (std::map<PEAT_Rank, PEAT_Num>::const_iterator it = ptp->nodes_PPN.begin(); it != ptp->nodes_PPN.end(); ++it) {
            if (it->second != previous) {
                head_line += delimeter_str + std::to_string(it->second);
                delimeter_str = ",";
            }
            previous = (PEAT_Rank)it->second;
        }
    }
    const size_t width = 106;
    printf("\n%s\n", head_line.c_str());
    print_rule(width);
    printf("%6s %6s  %14s %14s  %14s %14s  %14s %14s\n", "Rank", "Id", "Start, clocks", "s", "Stop, clocks", "s", "Length, clocks", "s");
    print_rule(width);
    for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
        // PEAT_Clock clk;
        // PET_Event *evt;
        // HANDLE_EVENT_CODE handle_err = EVENT_OK;
        for (std::map<PEAT_Rank, PET_Rank>::iterator rank_it = node_it->ranks.begin(); rank_it != node_it->ranks.end(); ++rank_it) {
            for (std::map<PEAT_Signed_Num, std::list<PET_Region>>::iterator region_list_it = rank_it->second.parallel_regions.begin(); region_list_it != rank_it->second.parallel_regions.end(); ++region_list_it) {
                PEAT_Clock duration_total = 0;
                for (std::list<PET_Region>::iterator region_it = region_list_it->second.begin(); region_it != region_list_it->second.end(); ++region_it) {
                    const PET_Region &elem = *region_it;
                    PEAT_Clock start = 0, stop = 0;
                    switch (type) {
                    case Event_Set_Stat::tst_orig:
                        stop = elem.o_exit.in;
                        start = elem.o_entry.out;
                        break;
                    case Event_Set_Stat::tst_trc:
                        stop = elem.t_exit.in;
                        start = elem.t_entry.out;
                        break;
                    case Event_Set_Stat::tst_post:
                        stop = elem.e_exit.in;
                        start = elem.e_entry.out;
                        break;
                    }
                    PEAT_Clock duration = stop - start;
                    PEAT_Float start_sec = (PEAT_Float)(start) / (PEAT_Float)local_freq;
                    PEAT_Float stop_sec = (PEAT_Float)(stop) / (PEAT_Float)local_freq;
                    PEAT_Float duration_sec = (PEAT_Float)(duration) / (PEAT_Float)local_freq;
                    duration_total += duration;
                    printf("%6d %6lld  %14lld %14.6f  %14lld %14.6f  %14lld %14.6f\n", rank_it->first, (long long)region_list_it->first, (long long)start, start_sec,
                           (long long)stop, stop_sec, (long long)duration, duration_sec);
                }
                if (region_list_it->second.size() > 1)
                    printf("%6d %6lld  %-60s  %14lld %14.6f\n", rank_it->first, (long long)region_list_it->first, "all sections", (long long)duration_total,
                           (PEAT_Float)duration_total / (PEAT_Float)local_freq);
            }
        }
    }
    print_rule(width);
}

void PET_Core::write_event_profile(const std::string &name, const Event_Set_Stat::t_stat_type type)
{
    std::map<PEAT_Rank, std::string> file_name;
    file_name[0] = name;
    File_Storage_GZ profile_file(file_name, PEAT_FIO_FLAG_WRITE, NULL, globals.verbose), *profile_file_ptr = &profile_file;
    if (!profile_file.is_file_good(0)) {
        pet_throw_error(NULL, NULL, NULL, peat_format("Can't open file (to write) {}\n", name).c_str());
    }
    PEAT_Clock max_ranks_mpi_len = 0, max_ranks_user_len = 0;
    const std::map<PEAT_Rank, Stat> &stat_local = stat.get_stat(type);
    for (std::map<PEAT_Rank, Stat>::const_iterator stat_it = stat_local.begin(); stat_it != stat_local.end(); ++stat_it) {
        const Stat &st = stat_it->second;
        PEAT_Clock cur_ranks_mpi_len = st.transport_len + st.cpu_len, cur_ranks_user_len = st.covered_UR_length + st.uncovered_UR_length;
        if (max_ranks_mpi_len + max_ranks_user_len < cur_ranks_mpi_len + cur_ranks_user_len) {
            max_ranks_mpi_len = cur_ranks_mpi_len;
            max_ranks_user_len = cur_ranks_user_len;
        }
    }
    const PEAT_Clock max_ranks_app_len = __max__(max_ranks_mpi_len + max_ranks_user_len, 1);
    const int name_len = 30;
    const int len = 16;
    const int len1 = 6;

    // const int separator_length = name_len + 1 + 8 * len + 8 + 3 * len1 + 3;
    const int separator_length = name_len + 1 + 9 * len + 8 + 4 * len1 + 4;
    SEPARATORGZ(profile_file_ptr, 0, separator_length);
    profile_file.printf(0, "%d", PEAT_RT_Remark);
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(name_len, "Function ID"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(len, "Size"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(len, "Count"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(2 * len + 1, "Volume (Send/Recv)"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(len, "CPU"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(len1, "%"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(len, "Transport"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(len1, "%"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(len, "Wait"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(len1, "%"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(len, "Overlap"));
    profile_file.printf(0, ":%*s%*s", PRINT_PARAMETERS(len1, "%"));
    profile_file.printf(0, "\n");

    SEPARATORGZ(profile_file_ptr, 0, separator_length);
    typedef std::map<PET_Func_ID_Pair, std::map<PEAT_Message_Size, MPI_Event_Stat>> level_stat_type;
    typedef std::map<PEAT_Num, level_stat_type> rank_stat_type;
    for (std::map<PEAT_Rank, rank_stat_type>::iterator rank_it = stat.get_func_stat(type).begin(); rank_it != stat.get_func_stat(type).end(); ++rank_it) {
        for (rank_stat_type::iterator level_it = rank_it->second.begin(); level_it != rank_it->second.end(); ++level_it) {
            // every level is summed on its own: the records of a level run inside the calls of the level above
            PEAT_Message_Size total_send_length_sum = 0, total_recv_length_sum = 0;
            PEAT_Num num_events_sum = 0;
            PEAT_Clock cpu_sum = 0,
                       transport_sum = 0,
                       wait_sum = 0,
                       overlap_sum = 0;
            level_stat_type &mpi_event_stat = level_it->second;
            profile_file.printf(0, "%d:Rank %d, nesting level %lld\n", PEAT_RT_Remark, rank_it->first, (long long)level_it->first);
            SEPARATORGZ(profile_file_ptr, 0, separator_length);
            for (level_stat_type::const_iterator func_id_it = mpi_event_stat.begin(); func_id_it != mpi_event_stat.end(); ++func_id_it) {
                for (std::map<PEAT_Message_Size, MPI_Event_Stat>::const_iterator msg_it = func_id_it->second.begin(); msg_it != func_id_it->second.end(); ++msg_it) {
                    const MPI_Event_Stat &event_stat = msg_it->second;
                    profile_file.printf(0, "%d", PEAT_RT_Event_Stat);
                    profile_file.printf(0, ":%-*s", name_len, peat_format("{}({}){}({})", global_func_id.name_by_idx(func_id_it->first.id), (int)func_id_it->first.id, global_func_id.name_by_idx(func_id_it->first.parent_id), (int)func_id_it->first.parent_id).c_str());
                    profile_file.printf(0, ":%*lld", len, msg_it->first);
                    profile_file.printf(0, ":%*lld", len, event_stat.num_events);
                    num_events_sum += event_stat.num_events;
                    profile_file.printf(0, ":%*lld/%*lld", len, event_stat.total_send_length, len, event_stat.total_recv_length);
                    total_send_length_sum += event_stat.total_send_length;
                    total_recv_length_sum += event_stat.total_recv_length;
                    profile_file.printf(0, ":%*lld", len, event_stat.cpu());
                    cpu_sum += event_stat.prolog + event_stat.epilog;
                    profile_file.printf(0, ":%*.3f", len1, 100 * PEAT_Ratio(event_stat.cpu()) / max_ranks_app_len);
                    profile_file.printf(0, ":%*lld", len, event_stat.transport);
                    transport_sum += event_stat.transport;
                    profile_file.printf(0, ":%*.3f", len1, 100 * PEAT_Ratio(event_stat.transport) / max_ranks_app_len);
                    profile_file.printf(0, ":%*lld", len, event_stat.wait);
                    wait_sum += event_stat.wait;
                    profile_file.printf(0, ":%*.3f", len1, 100 * PEAT_Ratio(event_stat.wait) / max_ranks_app_len);
                    profile_file.printf(0, ":%*lld", len, event_stat.overlap);
                    overlap_sum += event_stat.overlap;
                    profile_file.printf(0, ":%*.3f", len1, 100 * PEAT_Ratio(event_stat.overlap) / max_ranks_app_len);
                    profile_file.printf(0, "\n");
                }
            }
            SEPARATORGZ(profile_file_ptr, 0, separator_length);
            profile_file.printf(0, "%d", PEAT_RT_Event_Stat_Total);
            profile_file.printf(0, ":%*lld", (int)(name_len + 2 * len + 2), (long long)num_events_sum);
            profile_file.printf(0, ":%*lld/%*lld", len, total_send_length_sum, len, total_recv_length_sum);
            profile_file.printf(0, ":%*lld", len, cpu_sum);
            profile_file.printf(0, ":%*.2f", len1, 100 * PEAT_Ratio(cpu_sum) / max_ranks_app_len);
            profile_file.printf(0, ":%*lld", len, transport_sum);
            profile_file.printf(0, ":%*.2f", len1, 100 * PEAT_Ratio(transport_sum) / max_ranks_app_len);
            profile_file.printf(0, ":%*lld", len, wait_sum);
            profile_file.printf(0, ":%*.2f", len1, 100 * PEAT_Ratio(wait_sum) / max_ranks_app_len);
            profile_file.printf(0, ":%*lld", len, overlap_sum);
            profile_file.printf(0, ":%*.2f", len1, 100 * PEAT_Ratio(overlap_sum) / max_ranks_app_len);
            profile_file.printf(0, "\n");
            SEPARATORGZ(profile_file_ptr, 0, separator_length);
        }
    }
}
#if 0
void PET_Core::write_trace_info(const std::string& name)
{
	std::map<PEAT_Rank, std::string> file_name;
	file_name[0] = name;
	File_Storage_GZ traceinfo_file(file_name, PEAT_FIO_FLAG_WRITE , globals.verbose);
	if (!traceinfo_file.is_file_good(0)) {
		pet_throw_error(NULL, NULL, NULL, peat_format("Can't open file (to write) {}\n", name).c_str());
	}
	gzFile trace_info_file_ptr = traceinfo_file.get_file_ptr(0);
	gzprintf( trace_info_file_ptr, "PEATTRACEINFO\n" );
	gzprintf( trace_info_file_ptr, "%d|%s|%s|%s|%s|%s|%s|%s\n", PEAT_RT_Paths, globals.input_path.c_str(),
		globals.trace_files.c_str(),
		globals.mpi_files.c_str(), globals.bind_files.c_str(), globals.transport_files.c_str(), globals.com_ext.c_str(), globals.app_ext.c_str() );
	gzprintf( trace_info_file_ptr, "%d|%lld\n", PEAT_RT_CPU_Freq, get_target_freq());
	gzprintf( trace_info_file_ptr, "%d|%d|%d|%d\n", PEAT_RT_Var_Block_Info, model_id.num_tscs, model_id.num_hwcs, model_id.num_addrs );
	if ( collectives_bound >0) traceinfo_file.printf(0, "%d|%lld\n", PEAT_RT_Bind_Collective, collectives_bound);
	if ( !messages_bound.empty() ){
		gzprintf( trace_info_file_ptr, "%d", PEAT_RT_Bind_Peer );
		for ( std::vector<PEAT_LNum>::const_iterator messages_it = messages_bound.begin(); messages_it != messages_bound.end(); ++messages_it ){
			gzprintf( trace_info_file_ptr, "|%lld", *messages_it );
		}
		gzprintf( trace_info_file_ptr, "\n" );
	}
	if ( !user_region_file->last_event_idx.empty() ){
		gzprintf( trace_info_file_ptr, "%d", PEAT_RT_Number_Of_Events );
		for ( std::vector<PEAT_UID>::const_iterator events_it = events_processed.begin(); events_it != events_processed.end(); ++events_it ){
			gzprintf( trace_info_file_ptr, "|%lld", *events_it );
		}
		gzprintf( trace_info_file_ptr, "\n" );
	}
}
#else
void PET_Core::write_trace_info(const std::string &name)
{
#ifdef PEAT_MPI
    PEAT_LNum collectives_bound = coll_func_store->collectives_bound;
    std::vector<PEAT_LNum> messages_bound = p2p_func_store->messages_bound;
    std::vector<PEAT_UID> ranks_events = rank_events_processed;

    MPI_Reduce(&collectives_bound, &coll_func_store->collectives_bound, 1, MPI_LONG_LONG, MPI_SUM, 0, globals.comm_compute);
    MPI_Reduce(messages_bound.data(), p2p_func_store->messages_bound.data(), (int)p2p_func_store->messages_bound.size(), MPI_LONG_LONG, MPI_SUM, 0, globals.comm_compute);
    MPI_Reduce(ranks_events.data(), rank_events_processed.data(), (int)rank_events_processed.size(), MPI_LONG_LONG, MPI_SUM, 0, globals.comm_compute);
    if (globals.comm_rank == 0) {
#endif
        std::map<PEAT_Rank, std::string> file_name;
        file_name[0] = name;
        File_Storage_GZ traceinfo_file(file_name, PEAT_FIO_FLAG_WRITE, NULL, globals.verbose);
        if (!traceinfo_file.is_file_good(0)) {
            pet_throw_error(NULL, NULL, NULL, peat_format("Can't open file (to write) {}\n", name).c_str());
        }
        traceinfo_file.printf(0, "PEATTRACEINFO\n");
        // a reader takes the trace itself in this directory before the .out made of it
        const PEAT_Bool beside_input = std::filesystem::equivalent(globals.output_path, globals.input_path);
        // the transport records have the traced times: none for the estimated trace
        traceinfo_file.printf(0, "%d|%s|%s|%s|%s|%s|%s|%s\n", PEAT_RT_Paths, peat_get_relative_path(globals.output_path, get_source_path(globals)).c_str(),
                             globals.trace_files.c_str(),
                             globals.mpi_files.c_str(), globals.bind_files.c_str(), beside_input ? globals.transport_files.c_str() : "", globals.com_ext.c_str(), globals.app_ext.c_str());
        traceinfo_file.printf(0, "%d|%lld\n", PEAT_RT_CPU_Freq, ptp->get_trace_freq(0));
        traceinfo_file.printf(0, "%d|%zu|%zu|%zu\n", PEAT_RT_Var_Block_Info, model_id.num_tscs, model_id.num_hwcs, model_id.num_addrs);
        traceinfo_file.printf(0, "%d|%d|%d\n", PEAT_RT_Mat_Ranks, beside_input ? bind_store.get_mat_ranks() : 1, !beside_input || bind_store.is_one_file() ? 1 : 0);
        traceinfo_file.printf(0, "%d|%d|.\n", PEAT_RT_Trace_Times, !beside_input || absolute_times ? 1 : 0);
        if (collectives_bound > 0)
            traceinfo_file.printf(0, "%d|%lld\n", PEAT_RT_Bind_Collective, collectives_bound);
        if (!messages_bound.empty()) {
            traceinfo_file.printf(0, "%d", PEAT_RT_Bind_Peer);
            for (std::vector<PEAT_LNum>::const_iterator messages_it = messages_bound.begin(); messages_it != messages_bound.end(); ++messages_it) {
                traceinfo_file.printf(0, "|%lld", *messages_it);
            }
            traceinfo_file.printf(0, "\n");
        }
        if (!user_region_file->last_event_idx.empty()) {
            traceinfo_file.printf(0, "%d", PEAT_RT_Number_Of_Events);
            for (std::vector<PEAT_UID>::const_iterator events_it = events_processed.begin(); events_it != events_processed.end(); ++events_it) {
                traceinfo_file.printf(0, "|%lld", *events_it);
            }
            traceinfo_file.printf(0, "\n");
        }
        if (!com_store->mpi_time.empty()) {
            traceinfo_file.printf(0, "%d", PEAT_RT_MPI_Time);
            for (std::map<PEAT_Rank, PEAT_MPI_Time>::const_iterator time_it = com_store->mpi_time.begin(); time_it != com_store->mpi_time.end(); ++time_it) {
                traceinfo_file.printf(0, "|%d|%lld|%s", time_it->first, time_it->second.clocks, time_it->second.percentage.c_str());
            }
            traceinfo_file.printf(0, "\n");
        }
        traceinfo_file.printf(0, "%d", PEAT_RT_MPM_Rank_Time_Stamp);
        for (std::map<PEAT_Rank, Times_Sync>::iterator sync_times_it = ptp->sync_times.begin(); sync_times_it != ptp->sync_times.end(); ++sync_times_it) {
            PEAT_Rank r = sync_times_it->first;
            traceinfo_file.printf(0, "|%d|%lld|%lld|%lld|%lld", r,
                                 sync_times_it->second.t1,
                                 sync_times_it->second.t2,
                                 sync_times_it->second.t3,
                                 sync_times_it->second.t4);
        }
        traceinfo_file.printf(0, "\n");
#ifdef PEAT_MPI
    }
#endif
}

#endif
PEAT_Ratio PET_Core::analyze(const std::string &output_file)
{
    assert(0 == globals.comm_rank);
    print_report(Event_Set_Stat::tst_orig);
    PEAT_Ratio tractor = print_report(Event_Set_Stat::tst_trc);
    PEAT_Ratio estimated;
    if (!no_estimation()) {
        estimated = print_report(Event_Set_Stat::tst_post);
        print_channel_use(estimated);
    } else {
        estimated = tractor;
    }
    print_late_partners();
    print_parallel_region_report(Event_Set_Stat::tst_orig);
    print_parallel_region_report(Event_Set_Stat::tst_trc);
    if (!no_estimation()) {
        print_parallel_region_report(Event_Set_Stat::tst_post);
    }
    // printf( "Approximation quality, average weighted u_st_dev: %f\n", user_region_file->get_overall_weighted() );
    write_event_profile(globals.input_path + DIR_DELIMITER + "0.event_stat.orig.txt", Event_Set_Stat::tst_orig);
    write_event_profile(globals.input_path + DIR_DELIMITER + "0.event_stat.trc.txt", Event_Set_Stat::tst_trc);
    if (!no_estimation()) {
        write_event_profile(globals.input_path + DIR_DELIMITER + "0.event_stat.post.txt", Event_Set_Stat::tst_post);
        if (globals.gather_transport_stat) { // else there is nothing to write, and the files may be those of an earlier run
            write_transport_profile("0.transport_stat.trc.txt", Event_Set_Stat::tst_trc);
            write_function_split_profile("0.function_split_stat.trc.txt");
        }
    }
    return tractor / estimated;
}
