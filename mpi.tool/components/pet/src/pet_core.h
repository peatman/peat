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

#ifndef __PET_CORE_H__
#define __PET_CORE_H__

#include <climits>
#include <fstream>
#include <mutex>
#include <set>

#include "pet_bind.h"
#include "pet_event.h"
#include "fabric.h"
#include "pet_node.h"
#include "pet_parameters.h"
#include "ptp.h"

// #include "collectives.h"
#include "collstorage.h"
#include "communicators.h"
#include "func_split.h"
#include "imbalance.h"
#include "model_id.h"
#include "pet_transport_event.h"
#include "requests.h"
#include "te_timeline.h"
#include "transport.h"

enum HANDLE_EVENT_CODE {
    EVENT_NOT_BOUND = -3,
    EVENT_NOT_READY,
    EVENT_NOT_ESTIMATED,
    EVENT_OK,
    EVENT_INITIATED
};

struct Timeline_Entry {
    PEAT_Rank rank;
    PEAT_UID idx;
};

#ifdef _DEBUG
#define _DEBUG_CURRENT_EVENTS_
struct PET_Event_Definition { // identity of a trace record: rank, thread and id path
    PEAT_Rank rank;
    PEAT_Thread thread_id;
    PEAT_Event_IDs ids;
    PET_Event_Definition(PEAT_Rank r, const PEAT_Event_IDs &i, PEAT_Thread t) : rank(r), thread_id(t), ids(i) {};
    PEAT_Bool operator<(const PET_Event_Definition &rhs) const
    {
        if (rank != rhs.rank)
            return rank < rhs.rank;
        if (thread_id != rhs.thread_id)
            return thread_id < rhs.thread_id;
        return ids < rhs.ids; // lexicographic over the path
    }
};
#endif
void pet_dump_event_tree(FILE *fp, int depth, PET_Event *evt); // verbose diagnostic: one event and its nested records
class PET_Core
{
    std::map<PEAT_Rank, PEAT_Clock> last_read_idx;
    PEAT_Bool e_timeline_state_changed;
    Estimation_Event global_min_event;
    std::map<PEAT_Rank, PEAT_Bool> ranks_read; // every rank from the constructor on: the threads only flip the flags
    PEAT_UID records_read;                    // records get_event() has read, of all ranks
#ifdef _DEBUG_CURRENT_EVENTS_
    std::map<PEAT_Rank, std::map<PEAT_Thread, PET_Event *>> dbg_event_being_estimated;
    std::map<PEAT_Clock, PET_Event *> dbg_event_being_estimated_clock;
#endif
#ifdef _DEBUG_DESTROYED_EVENT
    std::map<PET_Event_Definition, PEAT_MPI_Func_ID> deleted_events;
#endif
  public:
    PET_Core(const PET_Parameters &file_names, const Model_ID &model_id_storage);
    PEAT_Bool process_events();
    PEAT_Bool remove_orphans(PEAT_Rank rank);

    void process_exhaust_events();
    TE_Event *update_te_timelines(PEAT_Clock clk);
    TE_Event *update_te_timelines_parallel(PEAT_Clock clk);
    TE_Event *update_te_timelines_serial(PEAT_Clock clk);
    TE_Event *complete_te_event(TE_Event *evt);
    TE_Event *insert_te_event(TE_Event *evt);
    PEAT_Num check_for_outstanding_progress_messages(PEAT_Node node, PEAT_Rank rank, PEAT_Clock time);

    PEAT_Bool re_fill_queue;
    PEAT_LNum collectives_bound;
    std::vector<PEAT_LNum> messages_bound;
    std::vector<PEAT_LNum> events_processed;
    HANDLE_EVENT_CODE handle_event(PET_Event *event);
    PEAT_Bool write_event_and_update_stat(PET_Event *event);

    void register_parallel_region(PET_Event *event) { nodes.at(event->node).ranks.at(event->rank).register_parallel_region(event); }
    PEAT_Thread get_max_thread_id(const PEAT_Rank rank) const { return user_region_file->last_thread_idx.at(rank); }
    PET_Bind_Store &get_bind_store() { return bind_store; }
    PEAT_Bool has_absolute_times() const { return absolute_times; }
    PEAT_UID get_missing_event_num(); // events the files of the collector count, but the trace read to its end does not have
    int get_id_columns(const PEAT_Rank rank) const { return user_region_file->get_id_columns(rank); }
    PEAT_Addr get_addr_by_id(const PEAT_Rank rank, const PEAT_UID addr) const { return user_region_file->get_addr_by_id(rank, addr)->addr; }

    PET_Thread *get_pet_thread(PET_Event *evt)
    {
        PEAT_Node node = evt->node;
        PEAT_Rank rank = evt->rank;
        PEAT_Thread thread = evt->thread_id;
        return nodes[node].ranks[rank].threads[thread];
    }

    PET_Rank *get_pet_rank(PEAT_Rank rank) { return find_pet_rank(ptp->get_tgt_node(rank), rank); }
    PET_Rank *get_pet_rank(PET_Event *evt) { return find_pet_rank(evt->node, evt->rank); }
    PET_Event *find_bound_event(const PET_Bind_Key &key) // what a bind line names: a started operation is found inside its start
    {
        PET_Event *event = get_pet_rank(key.rank)->find_event_by_ids(key.ids);
        if (event && !key.init_ids.empty())
            event = event->find_started_event(key.init_ids);
        return event;
    }

    PET_Node *get_pet_node(PET_Event *evt)
    {
        PEAT_Node node = evt->node;
        if (node == PEAT_INVALID_INDEX)
            node = ptp->get_tgt_node(evt->rank);
        return &nodes[node];
    }
    PET_Node *get_pet_node(PEAT_Node node)
    {
        return &nodes[node];
    }
    PEAT_Bool add_request_to_chain(PEAT_Rank rank, Completion_Entry &entry, PEAT_Num index, PEAT_MPI_Request req, PET_Completion_Event *event, PEAT_Bool completed, PEAT_Bool kept)
    {
        if (req == com_store->get_MPI_REQUEST_NULL()) {
            return false;
        }
        return get_pet_rank(rank)->add_request_to_chain(entry, index, req, event, completed, kept);
    }
    PEAT_Bool mark_inactive_slot(PEAT_Rank rank, Completion_Entry &entry, PEAT_Num index, PEAT_MPI_Request req, PET_Completion_Event *event)
    {
        return get_pet_rank(rank)->mark_inactive_slot(entry, index, req, event);
    }
    Completion_Chain *get_chain(PEAT_Rank rank, Completion_Entry &entry)
    {
        return get_pet_rank(rank)->get_chain(entry);
    }
    void leave_chain(PEAT_Rank rank, const Completion_Entry &entry, PET_Completion_Event *event)
    {
        get_pet_rank(rank)->leave_chain(entry, event);
    }
    PET_Event *get_lock(PEAT_Rank rank, Completion_Entry &entry)
    {
        return get_pet_rank(rank)->get_lock(entry);
    }
    PEAT_Bool destroy_chain(PEAT_Rank rank, Completion_Entry &entry, PET_Completion_Event *event)
    {
        return get_pet_rank(rank)->destroy_chain(entry, event);
    }

    PET_Imbalance &get_imbalance() { return imbalance; }
    PEAT_Clock get_blank() { return 10000; }
    PET_Event *get_prev_event(PET_Event *event, PEAT_Bool reverse);
    PET_Event *get_prev_event(PET_Event *event, PEAT_Thread thread_id, PEAT_Bool reverse, PEAT_Bool use_cache);
    PET_Event *get_next_event(PET_Event *event);
    PET_Event *get_last_event(PET_Event *event);
    PET_Event *get_last_event_long(PET_Event *event);
    void fill_next_event(PET_Event *event);
    void dump_stall_state(FILE *fp); // verbose diagnostic: what every thread is waiting for
    friend void pet_dump_event_tree(FILE *fp, int depth, PET_Event *evt);
#if 0
	PEAT_Bool remove_entry(PET_Event *event)
	{
		PET_Rank *pet_rank = get_pet_rank(event);
#ifdef PEAT_OMP
		mutexes[event->rank].lock();
#endif

		std::list<PET_Event*>::iterator event_it = pet_rank->threads[event->thread_id]->find_event(event);
		pet_rank->threads[event->thread_id]->active_events.erase(event_it);
#ifdef PEAT_OMP
		mutexes[event->rank].unlock();
#endif
		return false;
	}
	PEAT_Bool insert_entry(PET_Event* event, PEAT_Bool check_place)
	{
		PET_Rank* pet_rank = get_pet_rank(event);
#ifdef PEAT_OMP
		mutexes[event->rank].lock();
#endif
		pet_rank->threads[event->thread_id]->insert_ael_entry(event, check_place);
		pet_rank->insert_ael_entry(event);
#ifdef PEAT_OMP
		mutexes[event->rank].unlock();
#endif

		return true;
	}
#else
    PEAT_Bool remove_entry(PET_Event *event);
    PEAT_Bool insert_entry(PET_Event *event, PEAT_Bool check_place);
#endif
    PEAT_Bool insert_ee_entry(Estimation_Event *event)
    {
        if (event == NULL)
            return true;
#pragma omp atomic write
        e_timeline_state_changed = true; // set by the threads of all nodes
        event->owner->get_node()->e_timeline.insert_event(event, false);
        return true;
    }
    PEAT_Bool repeat_last_ee_entry(PET_Event *event)
    {
#pragma omp atomic write
        e_timeline_state_changed = true; // set by the threads of all nodes
        event->get_node()->e_timeline.repeat_last_ee_entry(event, true);
        return true;
    }
    PEAT_Bool insert_progress_ee_entry(Estimation_Event *event)
    {
        PEAT_Node node = event->owner->node;
        PEAT_Node rank = event->owner->rank;
#pragma omp atomic write
        e_timeline_state_changed = true; // set by the threads of all nodes
        nodes[node].ranks[rank].progress_engine.insert_event(event, true);
        return true;
    }
    Estimation_Event *get_min_ee_entry()
    {
        Estimation_Event *min_event = NULL;
        for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
            min_event = min_ee_event(min_event, node_it->e_timeline.get_min_event());
        }
        return min_event;
    }
    PEAT_Bool delete_ee_entry(Estimation_Event *event)
    {
#pragma omp atomic write
        e_timeline_state_changed = true; // set by the threads of all nodes
        event->owner->get_node()->e_timeline.delete_event(event, false);
        return true;
    }
    PEAT_Bool delete_progress_ee_entry(Estimation_Event *event)
    {
#pragma omp atomic write
        e_timeline_state_changed = true; // set by the threads of all nodes
        event->owner->get_rank()->progress_engine.delete_event(event, true);
        return true;
    }
    Estimation_Event *get_progress_ee_event(PET_Event *event)
    {
        Estimation_Event *min_event = event->get_rank()->progress_engine.get_min_event();
        return min_event;
    }

    virtual ~PET_Core();
    PEAT_Message_Size get_eager_threshold(PEAT_Bool is_smp, PEAT_Bool is_non_block)
    {
        // if ( is_non_block ) return globals.nonblock_short_threshold;
        if (is_smp)
            return globals.smp_eager_threshold;
        else
            return globals.nic_eager_threshold;
    }
    PEAT_Message_Size get_short_threshold(PET_Transports t)
    {
        return globals.short_threshold[t];
    }

    void estimate();
    void cache();
    PEAT_Clock get_tractor_overhead(PEAT_Rank rank)
    {
        return get_pet_rank(rank)->tractor_overhead_time;
    }

    PEAT_Clock get_sub_time(PEAT_Rank rank)
    {
        return get_pet_rank(rank)->sub_time;
    }
    PTP *get_ptp()
    {
        assert(ptp);
        return ptp;
    }
    Communicators *get_comm()
    {
        assert(com_store);
        return com_store;
    }

    PEAT_Ratio get_user_code_ratio(PET_Event *prev_event, PET_Event *this_event);

    PEAT_Bool find_ucr(const Event_Address_Info &c_addr, const Event_Address_Info &p_addr, PEAT_Ratio &r);
    PEAT_Ratio analyze(const std::string &output_msg_file);
    PEAT_Ratio print_report(const Event_Set_Stat::t_stat_type type);
    void write_ompt_regions();
    void print_channel_use(PEAT_Ratio run_time); // serial transports of the nodes; run_time in seconds
    void print_late_partners(); // who waited for whom, and in which functions
    void print_parallel_region_report(const Event_Set_Stat::t_stat_type type);
    PEAT_FREQ get_trace_freq() const // of the ticks of the trace and of all timelines, estimated ones included
    {
        return freq;
    }
    PEAT_FREQ get_target_freq() const // of the target processor
    {
        if (globals.target_freq > 0) {
            return globals.target_freq;
        } else {
            return ptp->get_trace_cpu_freq(0);
        }
    }
    // time on the target processor / time on the traced one for the same number of processor clocks
    PEAT_Ratio get_cpu_freq_ratio(PEAT_Rank rank) const
    {
        if (globals.target_freq <= 0)
            return 1.0;
        return (PEAT_Ratio)ptp->get_trace_cpu_freq(rank) / (PEAT_Ratio)globals.target_freq;
    }
    PEAT_Ratio get_mpi_cpu_ratio(PEAT_Rank rank) const { return get_cpu_freq_ratio(rank) / globals.MPI_CPI_ratio; }
    PEAT_Bool handle_coll(PET_Collective_Event *);
    PEAT_Bool find_coll(PET_Collective_Event *, std::list<Coll_Storage>::iterator &);
    PEAT_Bool get_coll(const PET_Collective_Event *, std::list<Coll_Storage>::iterator &);
    PEAT_Bool get_coll_const(const PET_Collective_Event *, std::list<Coll_Storage>::const_iterator &) const;
    PEAT_Bool new_coll(PET_Collective_Event *, const std::vector<PET_Bind_Key> *members);
    void leave_coll(std::list<Coll_Storage>::iterator collective, PEAT_Rank rank); // a written member leaves its collective's storage

    void update_active_event_chain(PEAT_Clock sub_t, PET_Event *event); // once per event: the change of its length moves the events after it
    void move_following_events(PEAT_Clock sub_t, PET_Event *event);     // the same move, also again (a call that grows later)
    void update_active_event_chain_t0(PEAT_Clock sub_t, PET_Event *event);
    void update_active_event_chain_tn0_out(PEAT_Clock sub_t, PET_Event *event);
    void update_active_event_chain_tn0_in(PEAT_Clock sub_t, PET_Event *event);

    // void move_openmp_regions(PEAT_Clock sub_t, PET_Event* event);
    // void update_current_event(PEAT_Clock start, PET_Event *);
    PET_Event *find_event_by_id(PEAT_Rank rank, PEAT_UID uidx)
    {
        return get_pet_rank(rank)->find_event_by_id(uidx);
    };
    PET_Event *find_event_by_request(PEAT_Rank rank, PEAT_MPI_Request request)
    {
        return get_pet_rank(rank)->find_event_by_request(request);
    };
    PET_Event *find_event_by_pers_request(PEAT_Rank rank, PEAT_MPI_Request request)
    {
        return get_pet_rank(rank)->find_event_by_pers_request(request);
    };
    PEAT_Bool is_rank_read(PEAT_Rank rank)
    {
        PEAT_Bool &flag = ranks_read.at(rank);
        PEAT_Bool read;
#pragma omp atomic read
        read = flag;
        return read;
    }
    void set_rank_read(PEAT_Rank rank) // the trace of the rank is read to its end
    {
        PEAT_Bool &flag = ranks_read.at(rank);
#pragma omp atomic write
        flag = true;
    }
    PEAT_Bool is_rank_finished(PEAT_Rank rank)
    {
        PEAT_Node node = ptp->get_tgt_node(rank);
        PEAT_Bool finished = nodes.at(node).is_rank_finished(rank);
        return finished;
    }
    PEAT_Bool is_all_finished()
    {
        for (std::vector<PET_Node>::iterator n_it = nodes.begin(); n_it != nodes.end(); ++n_it) {
            PEAT_Bool finished = n_it->is_all_finished();
            if (!finished)
                return false;
        }
        return true;
    }
    void set_rank_finished(PEAT_Rank rank)
    {
        PEAT_Node node = ptp->get_tgt_node(rank);
        nodes.at(node).set_finished(rank);
    }
    void set_all_ranks_finished()
    {
        for (std::vector<PET_Node>::iterator n_it = nodes.begin(); n_it != nodes.end(); ++n_it) {
            n_it->set_all_node_ranks_finished();
        }
    }
    void re_fill() { re_fill_queue = true; }
    PEAT_Bool collect_garbage();
    PEAT_Bool add_persistent_request(PEAT_Rank rank, PEAT_MPI_Request request, PET_Event *init) // takes ownership
    {
        return get_pet_rank(rank)->add_persistent_request(request, init);
    };
    PEAT_Bool remove_persistent_request(PEAT_Rank rank, PEAT_MPI_Request request)
    {
        PET_Event *init = find_event_by_pers_request(rank, request);
        if (init)
            bind_store.drop_operation(init->bind_key()); // its end, looked up by the MPI_Request_free
        return get_pet_rank(rank)->remove_persistent_request(request);
    };
    PEAT_Bool assign_transport(TE_Event &evt, PEAT_MPI_Func_ID func_id, PEAT_MPI_Func_ID parent_id);
    const PET_Function_Splitter *get_func_split() const { return func_split; }
    // the tracer's cost of a record its stamps miss (PEAT_RT_Record_Cost of the function split profile), 0: not there or taken out already
    void get_record_cost(PEAT_MPI_Func_ID func_id, PEAT_MPI_Func_ID parent_id, PEAT_Clock &inner, PEAT_Clock &outer) const
    {
        inner = outer = 0;
        if (!absolute_times)
            func_split->get_record_cost(PET_Func_ID_Pair(func_id, parent_id), inner, outer);
    }
    void build_transport_events_list(PET_Event *event);
    PEAT_Bool read_transport_events(PET_Event *event);
    void take_out_transport_cost(PET_Event *event); // reads the transport records down to its end, then moves its times
    PEAT_Time_Event get_traced_time(const PET_Event &event) const;
    // the rank has a transport file: the transport layer was traced
    PEAT_Bool has_transport_records(PEAT_Rank rank) const { return globals.pe_transport_files_in_rank.count(rank) != 0; }
    PEAT_Bool update_time_predictor(PEAT_Clock &, PET_Time_Event *, PET_Event *);
    PEAT_Signed_Num get_pe_type() { return globals.progress_engine; }
    int get_partitioned_mode() const { return globals.partitioned_mode; }
    PEAT_Bool get_up_status() { return globals.use_up != 0; }
    PET_Copied_By copied_by(const PET_Transports t) const { return t < PET_TRANSPORT_MAX ? transport->te_orig[t].copied_by : PET_COPIED_BY_ADAPTER; }
    PEAT_Bool network_data_at_once() const { return transport->te_orig[PET_TRANSPORT_NIC].data_at_once; }
    PEAT_Bool is_verbose() const { return globals.verbose != 0; }
    void no_more_events(PEAT_Bool);
    void check_progress(PEAT_Bool, std::list<PET_Event *> &);
    long useless_iterations, useful_iterations;
    PEAT_UID event_processed, event_processed_delta;
    PEAT_UID garbage_limit; // --garbage-limit for all ranks of the trace
    PEAT_Bool iteration_stalled; // the last process_events() read and changed nothing: the next one will not either
    /* the collective storages are changed under coll_mutex (handle_coll, the writes of their members); the threads of
       the other nodes read them under a shared lock of it */
    struct Coll_Read_Guard {
        PET_Core *core;
        Coll_Read_Guard(PET_Core *c) : core(c)
        {
#ifdef PEAT_OMP
            core->coll_mutex.lock_shared();
#endif
        }
        ~Coll_Read_Guard()
        {
#ifdef PEAT_OMP
            core->coll_mutex.unlock_shared();
#endif
        }
    };
    struct Coll_Write_Guard {
        PET_Core *core;
        Coll_Write_Guard(PET_Core *c) : core(c)
        {
#ifdef PEAT_OMP
            core->coll_mutex.lock();
#endif
        }
        ~Coll_Write_Guard()
        {
#ifdef PEAT_OMP
            core->coll_mutex.unlock();
#endif
        }
    };

    /* a point-to-point record binds itself and its peer, which may belong to another node's thread: the peer pointers
       and ids are written under bind_mutex, each once (the binder checks first), the pointer last, read atomically */
    struct Bind_Guard {
        PET_Core *core;
        Bind_Guard(PET_Core *c) : core(c)
        {
#ifdef PEAT_OMP
            core->bind_mutex.lock();
#endif
        }
        ~Bind_Guard()
        {
#ifdef PEAT_OMP
            core->bind_mutex.unlock();
#endif
        }
    };

  protected:
    PET_Bind_Store bind_store; // mat's precomputed peer/completion/collective bindings; before nodes: their events drop what they had in it
    std::vector<PET_Node> nodes; // events in ranks
    PET_Rank *find_pet_rank(PEAT_Node node, PEAT_Rank rank); // every rank is created in the constructor; an unknown one is fatal
#ifdef PEAT_OMP
    // PEAT_Mutex* ins_rem_mutexes;
    PEAT_Mutex *read_mutexes;
    // PEAT_Mutex* match_mutexes;
    PEAT_Mutex coll_mutex;
    PEAT_Mutex bind_mutex; // peer pointers of point-to-point records are written under it (Bind_Guard)
    String_Split *trace_line_MPIs;
    String_Split *trace_line_TRCs;
#else
    String_Split trace_line_MPI;
    String_Split trace_line_TRC;

#endif
    std::vector<std::list<Coll_Storage>> coll_store;
    PEAT_Bool coll_store_emptied = false; // a storage lost its last member: process_exhaust_events erases it

    PET_Event *get_event(const PEAT_Rank rank, String_Split &trace_line_MPI, String_Split &trace_line_TRC, PET_Event *container = NULL); // container: the record a nested one is read inside
    Event_Set_Stat stat;
    PET_Imbalance imbalance;
    PTP *ptp;
    PET_Transport *transport;
    PET_Fabric *fabric = NULL; // --fabric-file: the network between the nodes, with a channel for all of them
    Fabric_Timeline *fabric_timeline = NULL;

    File_Storage_GZ *input_MPI;
    File_Storage_GZ *input_transport;
    File_Storage_GZ *output_MPI;
    File_Storage_GZ *output_bind;
    std::vector<PEAT_Clock> output_model_tsc;

    Address_File_Storage *user_region_file;
    PET_Function_Splitter *func_split;
    PET_Parameters globals;

    std::map<PEAT_Rank, User_Region_Store> addr_idx;
    PEAT_FREQ freq;

  public:
    Communicators *com_store;
    const Model_ID &model_id;
    PEAT_Bool absolute_times; // the input is an output of mat -f or pet: start and end of the MPI call and of its transfer part
    std::vector<PEAT_Clock> tsc_corrector;
    std::vector<PEAT_Clock> transport_tsc_corrector;
    PEAT_UID loop_counter;
    void write_event_profile(const std::string &name, const Event_Set_Stat::t_stat_type type);
    void write_trace_info(const std::string &name);
    void check_profile_cpu_freq() const;
    void write_transport_profile(const std::string &name, const Event_Set_Stat::t_stat_type type);
    PEAT_Bool gathers_transport_stat() const { return globals.gather_transport_stat; }
    void add_latency_sample(const PET_Transports t, const PEAT_Rank src, const PEAT_Rank dst, const PEAT_Clock sent, const PEAT_Clock recv_in, const PEAT_Clock received)
    {
#pragma omp critical(pet_stat) // the statistics are shared by the threads of all nodes
        stat.add_latency_sample(t, src, dst, sent, recv_in, received);
    }
    void write_function_split_profile(const std::string &name);
    PEAT_Bool no_estimation() const { return (PEAT_Bool)globals.no_estimation; }
    friend PET_Event;
    friend PET_Collective_Event;
    friend PET_OMPT_Event;
};
TE_Event *min_te_event(TE_Event *e, TE_Event *e_tmp);

#endif
