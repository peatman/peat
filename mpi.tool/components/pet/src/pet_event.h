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

#ifndef __PET_EVENT_H__
#define __PET_EVENT_H__

#include "pet_types.h"
#include "func_id.h"
#include "func_split.h"
#include "pet_bind.h"
#include "pet_defines.h"
#include "pet_transport_event.h"
#include "stat.h"
#include "te_timeline.h"
#include "timeline.h"
#include <assert.h>

enum event_pending_reason {
    pr_none = 0,
    pr_not_on_top = 1,
    pr_event_not_estimated = 2,
    pr_transport_not_estimated = 4,
    pr_size
};

enum PET_Event_Type {
    PET_EVENT_TYPE_NONE = 0,
    PET_EVENT_TYPE_LOCAL,
    PET_EVENT_TYPE_LOCAL_BUF,
    PET_EVENT_TYPE_FAKE,
    PET_EVENT_TYPE_COLLECTIVE,
    PET_EVENT_TYPE_COMM,
    PET_EVENT_TYPE_TOR,
    PET_EVENT_TYPE_TAR,
    PET_EVENT_TYPE_START,
    PET_EVENT_TYPE_COMPLETION,
    PET_EVENT_TYPE_GPU,
    PET_EVENT_TYPE_OMPT,
    PET_EVENT_TYPE_OSC,
    PET_EVENT_TYPE_MAX
};
#if 0
//debug function
static PEAT_Bool equal(PET_Event_Type send, PET_Event_Type recv)
{
	if (send == recv) return true;
	if (send == PET_EVENT_TYPE_TAR && recv == PET_EVENT_TYPE_START) return true;
	if (recv == PET_EVENT_TYPE_TAR && send == PET_EVENT_TYPE_START) return true;
	return false;
}
#endif
class PET_Core;
class PET_Node;
class PET_Rank;
class PET_Thread;
struct PET_Collective_Event;
struct PET_ToR_Event;
struct Coll_Storage;
struct PET_OMPT_Event;
struct PET_Event : public PET_Time_Event {
    PET_Core *pet_core;
    PET_Node *pet_node;
    PET_Rank *pet_rank;
    PET_Thread *pet_thread;
    PEAT_MPI_Func_ID func_id;
    PEAT_MPI_Func_ID parent_func_id;
    PEAT_MPI_Func_ID start_func_id; // an operation started by MPI_Start(all): the start's function (its record, as bind files name it)
    PEAT_Event_IDs ids; // id path as written in the trace, padded to the rank's id columns (2 in the legacy format); ids[0] is the top-level id
    PEAT_Event_IDs start_ids; // an operation started by MPI_Start(all) (a copy of its init): the start's ids; ids are [start, index]
    PEAT_Event_IDs init_ids;  // such an operation: the ids of the MPI_*_init it was started from; empty for any other record
    PET_Time_Parts event_parts, o_event_parts;
    PEAT_Bool parts_measured = false; // the parts come from transport or nested records
    PEAT_Bool parts_from_profile = false; // the parts come from the function split file; neither: from --no-pe-split
    PEAT_Clock cpu_prolog = PEAT_INVALID_CLOCK, cpu_epilog = PEAT_INVALID_CLOCK; // own cpu time before the first and after the last transfer, as traced; -1: not measured
    PEAT_Clock nested_in_prolog = 0, nested_in_epilog = 0; // time of nested records inside these parts: not cpu time of this call
    PEAT_Rank rank;
    PEAT_Node node;
    PEAT_Thread thread_id;
    PEAT_Bool is_user_code_applied;
    PEAT_Bool estimation_started;
    PEAT_Bool is_written;
    PEAT_Bool is_initiated;
    event_pending_reason pending_reason;
    Event_Address_Info addrs;
    PET_Event *driver_event; // the event that drives this copy of a persistent request, its Start, then its completion
    PET_Event *host_event; // the top-level MPI call a nested record belongs to (any event may host nested records)
    /* Nesting of colt (internal collective transfer) records. Every event may contain the colt records
       that ran inside it: for a top-level MPI call these are the records the tracer attached to it, for a
       colt record these are the records the MPI progress engine issued while that record was spinning it.
       host_event is the top-level MPI call for all of them (it writes the whole tree and is told when they are done,
       see get_completion_target()), container_event is the direct parent. The tree comes from the trace (nested
       format), see PET_Core::get_event(). */
    PET_Event *container_event;
    PET_Event *starter_event; // the MPI_Start(all) that created it and owns it; driver_event moves on to the completion
    std::vector<PET_Event *> nested_events;
    PEAT_Signed_Num nested_index_being_estimated;
    PET_OMPT_Event *parallel_section_begin;
    PET_Thread *active_in = NULL; // the thread whose active_events hold it, at:
    std::list<PET_Event *>::iterator active_pos;
    PET_Event *prev_event; // caching purposes
    PET_Event *next_event; // caching purposes
    //	PET_Event *prev_event, *next_event;
    PEAT_Bool sub_t_applied;
    PEAT_Clock sub_t_ae, sub_t_t;
    PEAT_Clock sub_t_ae_t, sub_t_t_t;
    PEAT_Clock uc_length, uco_length;
    PEAT_Bool finish_calculations;
    PEAT_LNum remaining_ee_events;
#ifdef PET_CHECK_REFS
    PEAT_LNum remaining_te_events;
#endif
    std::list<PET_Transport_Event> transport_events;
#ifdef PET_DEBUG_UC_TRANSPORT 
    std::list<PET_Transport_Event> uc_transport_events; // those of the user code before the event
#endif
    PEAT_Bool treat_as_local;
    PEAT_Num int_event_index; // the child iteration of a compound call (get_*_child_event)

  public:
    void set_treat_as_local() { treat_as_local = true; }
    PEAT_Bool is_cancelled() const { return treat_as_local && get_completion() && get_completion()->func_id == MPI_CANCEL_ID; } // no transfer will come

    PET_Event(PET_Core *p);
    virtual PEAT_Bool is_bound() const; // a compound call: when all its children are
    PET_Core *get_core() const { return pet_core; }
    PET_Node *get_node() const { return pet_node; }
    PET_Rank *get_rank() const { return pet_rank; }
    PET_Thread *get_thread() const { return pet_thread; }
    void set_driver_event(PET_Event *p)
    {
        driver_event = p;
        parent_func_id = p->func_id;
    }
    PET_Event *get_driver_event() { return (driver_event); }
    void set_host_event(PET_Event *h) { host_event = h; }
    PET_Event *get_host_event() { return host_event; }
    /* nested records of a top-level call in trace (pre-order) order, filled while reading: iteration and output list */
    std::vector<PET_Event *> flat_events;
    PEAT_Bool force_write;        // set while the top-level call writes its nested records
    PEAT_Bool subtree_bound;      // the record and all its nested records are bound (binding never comes undone): bind() is done
    PEAT_Bool is_subtree_bound() const
    {
        PEAT_Bool bound;
#pragma omp atomic read
        bound = subtree_bound;
        return bound;
    }
    PEAT_UID sub_index() const { return ids.size() > 1 ? ids[1] : PEAT_INVALID_INDEX; } // index inside the top-level call (depth one)
    void set_sub_index(PEAT_UID index)                                    // synthetic records created by PET (persistent request starts)
    {
        PEAT_UID top = ids.empty() ? PEAT_INVALID_INDEX : ids[0];
        ids.assign(ids.size() < 2 ? 2 : ids.size(), PEAT_INVALID_INDEX);
        ids[0] = top;
        ids[1] = index;
    }
    std::string ids_str() const { return peat_ids_string(ids); }
    const PEAT_Event_IDs &bind_ids() const { return init_ids.empty() ? ids : start_ids; } // what bind files name this record by, with init_ids
    PEAT_MPI_Func_ID bind_func_id() const { return init_ids.empty() ? func_id : start_func_id; } // and the function of that record
    PET_Bind_Key bind_key() const { return PET_Bind_Key(rank, bind_ids(), init_ids); }
    std::string bind_ids_str() const { return peat_bind_ids_string(bind_ids(), init_ids); }
    virtual PET_Event *find_started_event(const PEAT_Event_IDs & /*init*/) { return NULL; } // an MPI_Start(all): its operation started from init
    const std::vector<PET_Event *> &child_iteration_list() const
    {
        return flat_events.empty() ? nested_events : flat_events;
    }
    /* statistics: does the volume of this record go to its own row. The bytes of a point-to-point operation completed by
       a record of its own go to that completion (MPI_Wait*, MPI_Test*, ...), where the time waiting for them is; a Start
       sums the bytes of the operations it starts, which their completions count. A nonblocking collective keeps its
       volume: its completion has none. */
    PEAT_Bool stat_counts_volume() const
    {
        const PET_Event_Type type = get_event_type();
        if (type == PET_EVENT_TYPE_START)
            return false;
        if ((type == PET_EVENT_TYPE_TOR || type == PET_EVENT_TYPE_TAR) && get_completion() != NULL)
            return false;
        return true;
    }
    PEAT_Num nesting_level() const // 0: a top-level call, 1: a record nested in it, 2: a record nested in that one, ...
    {
        PEAT_Num level = 0;
        for (const PET_Event *c = container_event; c != NULL; c = c->container_event)
            level++;
        return level;
    }
    PET_Event *get_prev_child_event(PET_Event *event);   // the previous record on the level of a nested record of this call, NULL for the first
    std::string header_str() const;                      // header of the trace-specific output line: ids, thread, children
    /* the trace-specific line of the record (header, timestamps, addresses), written after its function-specific line;
       annotation is appended to the trailing comment */
    PET_Event *write_trace_line(File_Storage_GZ *gz_MPI, const char *annotation = "");
    void write_nested_records(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    /* nesting (see container_event) */
    PET_Event *get_container_event() const { return container_event; }
    PEAT_Bool has_nested() const { return !nested_events.empty(); }
    PEAT_Bool bind_nested();               // binds the records issued from progress inside this call: true when all are bound
    PEAT_Rank read_suggestion();           // the rank to read to bind this call or, once it is bound, its nested records
    PET_Event *get_completion_target();                 // who receives EET_CHILD_COMPLETED: container if nested, host otherwise
    PEAT_Bool is_nested_child(const PET_Event *event) const;
    PEAT_Bool nested_all_estimated() const;
    // the chain of nested records is through: every EET_CHILD_COMPLETED handled, the records moved accordingly
    PEAT_Bool nested_chain_done() const { return nested_events.empty() || nested_index_being_estimated >= (PEAT_Signed_Num)nested_events.size(); }
    PEAT_Clock get_nested_finish() const;               // latest func.out over nested records, -1 until all of them are estimated
    PEAT_Bool initiate_nested();                        // start the chain of nested records (called on own EET_FUNC_START)
    PEAT_Bool handle_nested_completed(Estimation_Event *event); // true if event->submiter is one of nested records
    virtual PEAT_Clock get_pass_before_end() const { return 0; } // between the last nested record and the end, see PET_ToR_Event
    PEAT_Clock clamp_sub_t_to_nested(PEAT_Clock sub_t, PEAT_Clock f_out) const; // a container cannot end before its nested records
    void fit_meat_to_nested(); // the same before concatenate_event(): meat grows so that the call ends no earlier than its records
    void grow_to(PEAT_Clock finish); // after concatenate_event(): the call ends at finish, its length and the events after it follow
    PEAT_Clock move_nested_from(PET_Event *from, PEAT_Clock sub_t);
    PEAT_Num nested_count_total() const;                // number of records in the nested subtree (colt count for trace output)
    void assign_parallel_section_begin(PET_OMPT_Event *r) { parallel_section_begin = r; };
    virtual PET_OMPT_Event *get_parallel_section_begin();
    virtual PET_OMPT_Event *get_parallel_section_end();
    PET_Event *get_current_event();
    void decrease_ee_events()
    {
        remaining_ee_events--;
        if (remaining_ee_events < 0) {
            pet_throw_error(get_core(), this, NULL, "Number of assotiated estimation events falls below 0.\n");
        }
    }
    void increase_ee_events()
    {
        if (remaining_ee_events < 0) {
            pet_throw_error(get_core(), this, NULL, "Number of assotiated estimation events falls below 0.\n");
        }
        remaining_ee_events++;
    }
#ifdef PET_CHECK_REFS
    void decrease_te_events()
    {
        remaining_te_events--;
        if (remaining_te_events < 0) {
            pet_throw_error(get_core(), this, NULL, "Number of associated transfers falls below 0.\n");
        }
    }
    void increase_te_events()
    {
        if (remaining_te_events < 0) {
            pet_throw_error(get_core(), this, NULL, "Number of associated transfers falls below 0.\n");
        }
        remaining_te_events++;
    }
    void refs_error(const char *what) const;
#endif
    virtual PEAT_Bool check_tx() const
    {
        return (global_func_id.check_property(func_id, PEAT_PROP_DATA_TX) || global_func_id.check_property(func_id, PEAT_PROP_DATA_TXRX));
    }
    virtual PEAT_Bool check_rx() const
    {
        return (global_func_id.check_property(func_id, PEAT_PROP_DATA_RX) || global_func_id.check_property(func_id, PEAT_PROP_DATA_TXRX));
    }
    virtual PEAT_Bool check_real_tx() const
    {
        return ((global_func_id.check_property(func_id, PEAT_PROP_DATA_TX) || global_func_id.check_property(func_id, PEAT_PROP_DATA_TXRX)) && !is_persistent_init());
    }
    virtual PEAT_Bool check_real_rx() const
    {
        return ((global_func_id.check_property(func_id, PEAT_PROP_DATA_RX) || global_func_id.check_property(func_id, PEAT_PROP_DATA_TXRX)) && !is_persistent_init());
    }
    virtual PEAT_Clock get_overlap() const;   // a compound call: the sum over its children, else 0
    virtual PEAT_Clock get_transport() const; // a compound call: the sum over its children, else 0
    // a nonblocking operation, for the call completing it: when its transfer starts and when it is through, -1 until modelled
    virtual PEAT_Clock get_transfer_start() const { return PEAT_INVALID_CLOCK; }
    virtual PEAT_Clock get_transfer_finish() const { return PEAT_INVALID_CLOCK; }
    virtual void set_block(PEAT_Bool /*b*/) {} // a completion waits for it: estimated as blocking from then on
    virtual PET_Event *get_estimated_event(); // a compound call: the record of it being estimated, else itself
    virtual void notify_before_destroy(PET_Event *event);
    PEAT_Clock apply_user_code(PEAT_Ratio r, PET_Event *prev_event)
    {
        if (is_user_code_applied)
            return 0;
        PEAT_Clock sub_t = uc_length = uco_length = get_user_code_length(prev_event);
        uc_length = (PEAT_Clock)(uc_length * r);
        sub_t -= uc_length;
        is_user_code_applied = true;
        return move_event(sub_t);
    }
    PEAT_Clock get_user_code_length(PET_Event *prev_event);
    PEAT_Bool set_estimated();
    PEAT_Bool clear_estimated();
    virtual PEAT_Bool can_be_destroyed();
    PEAT_Bool nested_ee_pending() const; // a nested record, at any depth, is still named by an estimation event

    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    virtual void post_read_event(); // a compound call: clips partially overlapped records

    virtual void scale_event();
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind) = 0; // both lines of the record, then its nested records
    virtual PEAT_Bool bind() // the record and the records issued from progress inside it, which a blocking call may run
    {
        if (is_subtree_bound())
            return true;
        const PEAT_Bool nested = bind_nested(); // first: a collective is bound only once its records are (is_bound())
        const PEAT_Bool bound = bind_own() && nested;
        if (bound) {
#pragma omp atomic write
            subtree_bound = true; // the threads of other nodes bind the members of a collective too
        }
        return bound;
    }
    virtual PEAT_Bool bind_own(); // the record itself; a compound call: its children are bound (bind() first)
    virtual PEAT_Bool bind_peers() { return true; } // binds the other members of a collective (PET_Collective_Event)
    virtual PEAT_Bool write_bind(File_Storage_GZ * /*gz_bind*/) { return true; } // bind lines of a record with peers
    /* the line of a nonblocking operation and the call completing it. That call writes it: until then it may be merged into
       another one. MPI_Request_free and MPI_Cancel are never merged and do not list the operation: it writes the line itself */
    void write_completion_bind(File_Storage_GZ *gz_bind);
    PEAT_Bool is_ended_by_local_call() const { return get_completion() && (get_completion()->func_id == MPI_REQUEST_FREE_ID || get_completion()->func_id == MPI_CANCEL_ID); }
    virtual PEAT_Bool query_release();
    virtual PEAT_Bool release();
    virtual PEAT_Bool update_pending();
    virtual PEAT_Bool safe_to_delete();
    virtual PEAT_Bool get_tx_paired() const { return true; };
    virtual PEAT_Bool get_rx_paired() const { return true; };
    virtual PEAT_Message_Size get_tx_bytes() const { return PEAT_INVALID_SIZE; };
    virtual PEAT_Message_Size get_rx_bytes() const { return PEAT_INVALID_SIZE; };
    virtual PEAT_Message_Size get_real_tx_bytes() const { return PEAT_INVALID_SIZE; };
    virtual PEAT_Message_Size get_real_rx_bytes() const { return PEAT_INVALID_SIZE; };
    virtual PET_Event *query_request(PEAT_MPI_Request req); // a compound call: the child the request is of, else NULL
    virtual PEAT_MPI_Request get_mpi_request() const { return 0; }
    virtual PEAT_MPI_Message get_mpi_message() const { return 0; }
    virtual PEAT_Bool ready_to_estimate();
    virtual PEAT_Bool initiate();
    virtual PEAT_Bool estimate(Estimation_Event *event);
    virtual PEAT_Bool duration_from_records() const { return false; } // true: its parts and end come from its first and last record; false: its records are progress inside it
    /* a compound call is made of children (a collective with its records, an MPI_Start(all), a completion): its binding,
       readiness, child iteration and statistics take them into account. A record inside any other call is progress the call has
       made on the way */
    virtual PEAT_Bool is_compound() const { return false; }
    virtual PEAT_Bool on_update(TE_Event *te_event) { return false; }
    // PEAT_Bool check_estimated() { estimate(NULL);  return is_estimated(); }
    virtual PEAT_Bool is_estimated() const
    {
        return !check_reason(pr_event_not_estimated);
    };
    PEAT_Bool is_colt() const
    {
        return (global_func_id.check_property(func_id, PEAT_PROP_MPI_INTERNAL));
    }

    virtual PEAT_Bool set_blank(PET_Event *evt) { return true; };
    virtual PET_Event_Type get_event_type() const
    {
        assert(0);
        return PET_EVENT_TYPE_NONE;
    }
    virtual PET_Event *get_event_from_req(PEAT_MPI_Request req) { return this; }
    virtual void remote_written(PEAT_Bool is_send) {};
    virtual void set_written() { is_written = true; };
    virtual PEAT_Clock remove_tractor_overhead(PEAT_Clock *prolog_overhead = NULL, const PET_Event *parent = NULL);
    virtual void set_sub_t(PEAT_Clock t_sub_t_t, PEAT_Clock t_sub_t_ae)
    {
        sub_t_t_t = t_sub_t_t;
        sub_t_ae_t = t_sub_t_ae;
        PEAT_Num size = nested_events.size();
        for (PEAT_Num i = 0; i < size; i++) {
            nested_events[i]->set_sub_t(t_sub_t_t, t_sub_t_ae);
        }
    }
    virtual PEAT_Clock move_event(PEAT_Clock sub_t)
    {
        e_time.move(sub_t);
        sub_t_ae_t += sub_t;
        PEAT_Num size = nested_events.size();
        for (PEAT_Num i = 0; i < size; i++) {
            nested_events[i]->move_event(sub_t); // nested records live inside this one
        }
        return sub_t;
    }
    virtual PEAT_Clock adjust_event(PEAT_Clock sub_t)
    {
        e_time.adjust(sub_t);
        event_parts.adjust(0, sub_t, 0);
        return sub_t;
    }
    virtual PEAT_Bool split_event();
    PEAT_Bool split_from_records(); // duration_from_records(): the parts come from the first and the last record
    void scale_code_around_records(PEAT_Ratio ratio); // a call split by split_from_records(): the code before, between and after the records
    virtual PEAT_Bool get_bounds();
    // e_time / ut_time of the call: the transport records are in ut_time, with the tracer's overhead of the nested records
    PEAT_Ratio get_ut_ratio() const { return ut_time.mpi.duration() > 0 ? (PEAT_Ratio)e_time.mpi.duration() / (PEAT_Ratio)ut_time.mpi.duration() : 1.0; }
    /* A call is split into prolog, meat and epilog by its own work: a transport call made inside a nested record is that record's. The nested
       records of a point-to-point call are progress of somebody else: the prolog ends with the first transport call of its own, and the
       records before it are not its CPU time (nested_in_prolog). For the other calls their records are their own work */
    PEAT_Bool drop_transport_of_nested();                  // leaves the transport calls of its own; true: there were others
    void fit_bounds_to_nested(PEAT_Bool transport_traced); // pe window: the own work, up to the end of the last nested record
    PEAT_Clock nested_time(PEAT_Clock till) const;         // of the nested records over by then (o_time scale)
    PEAT_Bool nested_is_own_work() const;                  // false: its nested records are progress of other calls
    const char *parts_source() const;                      // where prolog and epilog come from, for the trace written
    void measure_cpu_parts();                              // cpu_prolog, cpu_epilog
    PEAT_Bool split_by_profile();                          // false: the function split file does not have this call
    PEAT_Bool get_split_key(PET_Transports &t, PEAT_Rank &num_ranks, PEAT_Message_Size &size); // its entry there; false: none, not a call that transfers
    void split_by_polls();                                 // a completion with nested records: waiting begins with the first poll
    virtual void concatenate_event();
    virtual PEAT_Clock nested_meat(PEAT_Clock span) const { return span; } // meat of a call timed by its records (duration_from_records()); span: first in to last out of them
    virtual PEAT_Clock scale_cpu_part(PEAT_Ratio ratio);
    PEAT_Clock scale_cpu_part_with_records(PEAT_Ratio ratio); // also the records it holds and the cpu code between them
    virtual PEAT_MPI_Comm get_comm() const
    {
        return -100; //(MPI_ANY_TAG) * 100 , just invalid value which never occurs
    }
    virtual PEAT_MPI_Tag get_send_tag() const
    {
        return -100; //(MPI_ANY_TAG) * 100 , just invalid value which never occurs
    }
    virtual PEAT_MPI_Tag get_recv_tag() const
    {
        return -100; //(MPI_ANY_TAG) * 100 , just invalid value which never occurs
    }
    virtual PEAT_Rank get_dest() const
    {
        return -200; //(MPI_ANY_SOURCE) * 100 , just invalid value which never occurs
    }
    virtual PEAT_Rank get_src() const
    {
        return -200; //(MPI_ANY_SOURCE) * 100 , just invalid value which never occurs
    }
    virtual PET_Event *get_completion() const
    {
        return NULL;
    }
    virtual PET_Event *get_peer_for_send() const
    {
        return NULL;
    }
    virtual PET_Event *get_peer_for_recv() const
    {
        return NULL;
    }
    virtual void set_recv_tag(PEAT_MPI_Tag t) {}
    virtual void set_src(PEAT_Rank r) {}
    virtual void set_t_bytes(PEAT_LNum b) {}

    virtual void set_completion(PET_Event *event) {}
    virtual void set_peer_for_send(PET_ToR_Event *event) {}
    virtual void set_peer_for_recv(PET_ToR_Event *event) {}
    virtual PEAT_Bool is_paired() const { return true; }

    virtual PEAT_Bool ready_to_bind() const { return true; }

    virtual ~PET_Event();
    void clear_reason(event_pending_reason r) { pending_reason = (event_pending_reason)((int)(pending_reason) & (int)~r); }
    void set_reason(event_pending_reason r) { pending_reason = (event_pending_reason)((int)(pending_reason) | (int)r); }
    PEAT_Bool check_reason(event_pending_reason r) const { return ((((int)(pending_reason) & (int)r)) > 0); }
    PEAT_Bool is_persistent_init() const
    {
        return global_func_id.check_property(func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT);
    }
    PEAT_Bool is_mpic() const
    {
        return global_func_id.check_property(func_id, PEAT_PROP_MPI_INTERNAL);
    }
    PEAT_Bool is_send() const
    {
        return global_func_id.check_property(func_id, PEAT_PROP_DATA_TX) || global_func_id.check_property(func_id, PEAT_PROP_DATA_TXRX);
    }

    virtual PET_Event *get_real_event(PET_Event *evt)
    {
        assert(0);
        return NULL;
    }
    virtual PEAT_Bool completion_received() const { return false; }
    virtual PET_Event *get_first_child_event();
    virtual PET_Event *get_next_child_event();
    virtual PET_Event *get_prev_child_event();
    virtual PET_Event *get_last_child_event();
    virtual PET_Event *get_next_event();
    virtual PET_Event *get_prev_event(PEAT_Bool reverse);
    virtual void insert();
    void assign_cache_pointers();
    PEAT_Bool submit(PEAT_Clock clk_start, Estimation_Event_Type t, PET_Event *owner, PET_Event *submiter, TE_Event *info);
    PEAT_Bool submit(PEAT_Clock clk_start, Estimation_Event *event);
    PEAT_Bool post(PEAT_Clock clk_start, Estimation_Event_Type t, PET_Event *owner, PET_Event *submiter, TE_Event *info);
    virtual PEAT_Rank get_rank_read_suggestion(); // a compound call: the rank a child still to bind needs, else PEAT_ERROR_INVALID_PARAM
    virtual PEAT_MPI_Func_ID missing_event() { return TMPI_FUNC_ID_NONE; }
    virtual PET_Transports get_msg_transport_id() const { return PET_TRANSPORT_MAX; }
    virtual PEAT_Rank get_ranks_num() const { return 1; }
    PEAT_Bool guess_blocking() const;
    virtual PEAT_Bool check_up_status() const
    {
        return false;
    };
    virtual PEAT_Num check_for_outstanding_progress_messages(PEAT_Clock clk)
    {
        return 0;
    }
    PEAT_Num handle_progress_messages(PEAT_Clock clk, PEAT_Bool just_check);
    // A message that needs an action of its receiver (CTS, ACK) gets it only from a call that polls the network
    PEAT_Bool polls() const;        // this call does; --progress-engine 0: the blocking ones, MPI_Test* and probes, 1 and 2: all
    PEAT_Bool rank_polls();         // such a call of this rank, other than this event, has begun and is not over; --progress-engine 2: always
    PEAT_Bool rank_in_call() const; // the same, this event itself counts too
    PEAT_Bool is_running() const { return estimation_started && !is_estimated(); }
    void release_held_arrivals(PEAT_Clock clk);
    PEAT_Num ping_progress(Estimation_Event *evt);
    PEAT_Bool put_transport_event_stat();
    virtual PEAT_Clock get_centre_code(Event_Set_Stat::t_stat_type t); // a compound call: mean cpu code between its records, else 0
};

struct PET_Local_Event : public PET_Event {
  public:
    PEAT_Signed_Num p_control_id;
    std::string function_fields; // of a call only its name is interpreted of: the fields after it, for the output
    PET_Local_Event(PET_Core *p) : PET_Event(p), p_control_id(0) {}
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_LOCAL; }
    virtual PEAT_Bool read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    void keep_function_fields(const String_Split &mpi_string, size_t first); // from the first one on
    void write_function_head(File_Storage_GZ *gz_MPI); // function-specific line up to the parameters: the function name
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
};

/* MPI_Pready, MPI_Pready_range, MPI_Pready_list (partitions of a started partitioned send marked ready) and MPI_Parrived
   (a poll of one partition of a started partitioned receive): local calls on one request. A MPI_Pready* call tells the
   send started on its request, when it begins, how many partitions are ready (PET_ToR_Event::partitions_ready). */
struct PET_Partition_Event : public PET_Local_Event {
    PEAT_Num input_request_num, triggered_request_num;
    int flag;
    PEAT_Addr addr;
    PEAT_MPI_Request request;
    PEAT_Num count;           // partitions the call names
    PEAT_Signed_Num first;    // the first of them, PEAT_INVALID_INDEX if none

  public:
    PET_Partition_Event(PET_Core *p) : PET_Local_Event(p), input_request_num(0), triggered_request_num(0), flag(0), addr(0), request(0), count(0), first(PEAT_INVALID_INDEX) {}
    virtual PEAT_Bool read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    virtual PEAT_Bool estimate(Estimation_Event *event);
    PEAT_Bool is_ready_call() const { return func_id == MPI_PREADY_ID || func_id == MPI_PREADY_RANGE_ID || func_id == MPI_PREADY_LIST_ID; }
};

struct PET_GPU_Event : public PET_Local_Event {
    std::vector<PEAT_ULNum> params;
    std::vector<PEAT_ULNum> out_params;
    std::vector<PEAT_ULNum> extra_params;

  public:
    PET_GPU_Event(PET_Core *p);
    ~PET_GPU_Event();
    virtual PEAT_Bool read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_GPU; }
};

struct PET_Local_Buf_Event : public PET_Local_Event {
    PEAT_Num inbuf_size, outbuf_size;

  public:
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_LOCAL_BUF; }
    PET_Local_Buf_Event(PET_Core *p) : PET_Local_Event(p), inbuf_size(0), outbuf_size(0) {}
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
};
struct PET_OSC_Event : public PET_Local_Event {
    PEAT_MPI_Comm comm;
    PEAT_Rank peer;
    PEAT_MPI_Request request;
    PEAT_MPI_Window window;
    PEAT_LNum size, t_bytes;

  public:
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_OSC; }
    // a fence, a window being created: a barrier or another collective of the library, whose messages are the nested records
    virtual PEAT_Bool duration_from_records() const { return global_func_id.check_property(func_id, PEAT_PROP_RMA_COLLECTIVE) && has_nested(); }
    PET_OSC_Event(PET_Core *p) : PET_Local_Event(p), comm(0), peer(PEAT_ERROR_INVALID_PARAM), request(0), window(0), size(0), t_bytes(0) {}
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    virtual PEAT_Message_Size get_tx_bytes() const { return check_tx() ? t_bytes : PEAT_INVALID_SIZE; }
    virtual PEAT_Message_Size get_rx_bytes() const { return check_rx() ? t_bytes : PEAT_INVALID_SIZE; }
};
struct PET_Probe_Event;
struct PET_ToR_Event : public PET_Local_Event {
    std::string second_function_line; // receive part of a send-receive that PET does not interpret (Isendrecv...): written back as read
    PEAT_MPI_Comm comm;
    PEAT_LNum t_bytes;
    PEAT_MPI_Tag tag;
    PEAT_Rank peer_rank;
    PEAT_MPI_Request request;
    PEAT_MPI_Message message;
    PEAT_Event_IDs peer_ids;      // bind ids of the peer record (bind output, as mat writes it: the send and the receive)
    PEAT_Event_IDs peer_init_ids; // and its init ids, a peer started by MPI_Start(all)
    PEAT_MPI_Func_ID peer_func_id;      // the peer's function (its protocol: is_rdv)
    PEAT_MPI_Func_ID peer_bind_func_id; // the function of the record its bind ids name (bind output: MPI_Start(all) for a started peer)
    PET_Event *peer_event, *comp_event;
    PEAT_Bool block_override;
    PEAT_Bool rs_created;
    TE_Event rts, cts, tx_message, ack;
    TE_Event p_rts, p_cts, rx_message, p_ack;
    TE_Event fake_evt;
    /* a partitioned operation (MPI_Psend_init/MPI_Precv_init and what MPI_Start(all) starts from them): its partitions,
       0 for any other. A started partitioned send transfers as --partitioned-mode says (PEAT_PARTITIONED_*). */
    PEAT_Num partitions;
    PEAT_Num part_ready, part_sent; // a started partitioned send: partitions marked ready (MPI_Pready*), partitions sent
    PEAT_LNum part_sent_bytes;
    PEAT_Bool part_cts;             // and, a rendezvous one, the receiver's CTS has come
    PEAT_Signed_Num started_tx_index; // a send started by MPI_Start(all): its place among the sends of that call, -1 otherwise
    std::list<PET_Event *> blanks;
    std::vector<PET_Probe_Event *> waiting_probes; // rendezvous probes that saw this receive's message: woken by its RTS

  public:
    PET_ToR_Event(PET_Core *p) : PET_Local_Event(p), comm(0), t_bytes(0), tag(PEAT_ERROR_INVALID_PARAM), peer_rank(PEAT_ERROR_INVALID_PARAM), request(0), message(0),
                                 peer_func_id(TMPI_FUNC_ID_NONE), peer_bind_func_id(TMPI_FUNC_ID_NONE),
                                 peer_event(NULL), comp_event(NULL), block_override(false), rs_created(false),
                                 partitions(0), part_ready(0), part_sent(0), part_sent_bytes(0), part_cts(false), started_tx_index(PEAT_INVALID_INDEX)
    {
    }
    PET_ToR_Event(const PET_ToR_Event &s) : PET_Local_Event(s.pet_core), comm(s.comm), t_bytes(s.t_bytes), tag(s.tag), peer_rank(s.peer_rank), request(s.request), message(s.message),
                                            peer_ids(s.peer_ids), peer_init_ids(s.peer_init_ids), peer_func_id(s.peer_func_id), peer_bind_func_id(s.peer_bind_func_id),
                                            peer_event(s.peer_event), comp_event(s.comp_event),
                                            block_override(s.block_override), rs_created(s.rs_created),
                                            rts(s.rts), cts(s.cts), tx_message(s.tx_message), ack(s.ack),
                                            p_rts(s.p_rts), p_cts(s.p_cts), rx_message(s.rx_message), p_ack(s.p_ack),
                                            partitions(s.partitions), part_ready(0), part_sent(0), part_sent_bytes(0), part_cts(false), started_tx_index(PEAT_INVALID_INDEX)
    {
        treat_as_local = s.treat_as_local;
        func_id = s.func_id;
        parent_func_id = s.parent_func_id;
        ids = s.ids;
        rank = s.rank;
        node = s.node;
        thread_id = s.thread_id;
        driver_event = s.driver_event;
        host_event = s.host_event;
        container_event = s.container_event;
        parallel_section_begin = s.parallel_section_begin;
        estimation_started = s.estimation_started;
        finish_calculations = s.finish_calculations;
    }
    virtual PEAT_Clock get_overlap() const
    {
        if (is_non_block() || is_persistent_init())
            return 0;
        if (check_tx() && check_rx()) {
            return rts.get_overlap() + tx_message.get_overlap() + cts.get_overlap() + ack.get_overlap();
        }

        if (check_tx()) {
            return rts.get_overlap() + tx_message.get_overlap();
        }
        if (check_rx()) {
            return cts.get_overlap() + ack.get_overlap();
        }
        return 0;
    }
    virtual PEAT_Clock get_transport() const
    {
        if (is_non_block() || is_persistent_init())
            return 0;
        if (check_tx() && check_rx()) {
            return rts.get_transport() + tx_message.get_transport() + cts.get_transport() + ack.get_transport();
        }

        if (check_tx()) {
            return rts.get_transport() + tx_message.get_transport();
        }
        if (check_rx()) {
            return cts.get_transport() + ack.get_transport();
        }
        return 0;
    }
    virtual PEAT_Clock move_event(PEAT_Clock sub_t)
    {
        PET_Local_Event::move_event(sub_t);
        // PET_ToR_Event *peer = ( PET_ToR_Event * )get_peer_for_send();
        return sub_t;
    }

    virtual PEAT_Bool on_update(TE_Event *te_event);
    // a started partitioned send whose transfer waits for its partitions to be ready (not PET_PARTITIONED_START)
    PEAT_Bool is_partitioned_send() const;
    void partitions_ready(PEAT_Num count, PEAT_Clock clk); // MPI_Pready* on its request marked count partitions at clk
    void place_partitions(PEAT_Clock clk_start);           // sends the ready partitions not sent yet, as the mode says
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_TOR; }
    PEAT_Bool is_null_peer(const PEAT_Rank &r) const; // MPI_PROC_NULL
    virtual PEAT_Bool moves_nothing() const { return is_null_peer(peer_rank); } // no direction has a peer: no data, no peer record, a local call
    virtual PEAT_Bool check_tx() const { return !moves_nothing() && PET_Local_Event::check_tx(); }
    virtual PEAT_Bool check_rx() const { return !moves_nothing() && PET_Local_Event::check_rx(); }
    virtual PEAT_Bool check_real_tx() const { return !moves_nothing() && PET_Local_Event::check_real_tx(); }
    virtual PEAT_Bool check_real_rx() const { return !moves_nothing() && PET_Local_Event::check_real_rx(); }
    virtual ~PET_ToR_Event();
    virtual void notify_before_destroy(PET_Event *event);

    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    PEAT_Bool write_bind(File_Storage_GZ *gz_bind);
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    virtual PEAT_Bool safe_to_delete();
    virtual PEAT_Bool ready_to_estimate();
    virtual PEAT_Bool can_be_destroyed();
    PEAT_Bool check_completion();

    virtual PEAT_Bool estimate(Estimation_Event *event);
    // virtual PEAT_Bool is_estimated();
    virtual PEAT_Message_Size get_tx_bytes() const
    {
        if (check_tx())
            return t_bytes;
        return PEAT_INVALID_SIZE;
    };
    virtual PEAT_Message_Size get_rx_bytes() const
    {
        if (check_rx())
            return t_bytes;
        return PEAT_INVALID_SIZE;
    };
    virtual PEAT_Message_Size get_real_tx_bytes() const
    {
        if (check_real_tx())
            return t_bytes;
        return PEAT_INVALID_SIZE;
    };
    virtual PEAT_Message_Size get_real_rx_bytes() const
    {
        if (check_real_rx())
            return t_bytes;
        return PEAT_INVALID_SIZE;
    };

    virtual void handle_event(Estimation_Event *event);
    PEAT_Bool estimate_blocked();
    PEAT_Bool estimate_nonblocked();
    PEAT_Bool place_rts(PEAT_Clock clk_start);
    PEAT_Bool place_cts(PEAT_Clock clk_start);
    PEAT_Bool place_message(PEAT_Clock clk_start);
    PEAT_Bool place_ack(PEAT_Clock clk_start);
    PET_Transport_Event *get_send_event(PEAT_UID index);
    // the index of this call's own send among its transport sends: a started send's place among the sends of its start
    PEAT_UID send_event_index() const { return started_tx_index >= 0 ? started_tx_index : (driver_event == NULL ? 0L : sub_index()); }
    PET_Transport_Event *get_recv_event(PEAT_UID index);
    /* How a message goes:
         eager:    data                       the send does not wait for the receiver
         rdv:      RTS -> CTS -> data (-> ACK)  the data waits for the receive
         answered: data -> ACK                the data goes at once; the receiver answers when it is in MPI, the receive may begin later
       waits_for_receiver() is true for the last two: the send ends only with the help of the receiver */
    virtual PEAT_Bool waits_for_receiver(PET_DIRECTION direction) const;
    PEAT_Bool is_rdv(PET_DIRECTION direction) const;
    PEAT_Bool is_answered(PET_DIRECTION direction) const; // by the profile: "data of a network at once"
    void answer_arrived(PEAT_Clock clk);                   // sends the ACK of an answered message, or leaves it to the next call that polls
    virtual PEAT_Bool is_smp(PET_DIRECTION direction) const;
    PEAT_Bool is_short(PET_Transports t) const;
    // PEAT_Bool is_not_verified();

    virtual PEAT_Bool set_blank(PET_Event *evt)
    {
        blanks.push_back(evt);
        return true;
    };
    PEAT_Bool is_non_block() const // a call without PEAT_PROP_NON_BLOCK blocks
    {
        return (global_func_id.check_property(func_id, PEAT_PROP_NON_BLOCK) || is_persistent_init()) && !block_override;
    }
    virtual void set_block(PEAT_Bool b) { block_override = b; }
    PEAT_Bool get_block(PEAT_Bool b) { return block_override; }
    virtual PEAT_Bool get_bounds();

    virtual PEAT_MPI_Comm get_comm() const { return comm; }
    virtual PEAT_Bool get_tx_paired() const { return peer_event != NULL; };
    virtual PEAT_Bool get_rx_paired() const { return peer_event != NULL; };
    // a nonblocking receive is traced with the size of its buffer and maybe MPI_ANY_SOURCE/MPI_ANY_TAG: its completion's
    // status gives the size received, the source (a rank of MPI_COMM_WORLD, translated by the tracer) and the tag
    virtual void set_t_bytes(PEAT_LNum b)
    {
        if (check_rx() && b >= 0)
            t_bytes = b;
    }
    void adjust_message_size(); // the size mat has found for the message of this receive, instead of its buffer's
    virtual void set_recv_tag(PEAT_MPI_Tag t)
    {
        if (!check_rx() || t < 0)
            return;
        if (tag != t && tag >= 0) {
            pet_throw_error(pet_core, this, NULL, peat_format("Tag Mismatch {} received {} rank {},ids={}\n", tag, t, rank, ids_str()).c_str());
        }
        tag = t;
    }
    virtual void set_src(PEAT_Rank r)
    {
        if (!check_rx() || r < 0)
            return;
        if (peer_rank != r && peer_rank >= 0) {
            pet_throw_error(pet_core, this, NULL, peat_format("Rank Mismatch {} received {} rank {},ids={}\n", peer_rank, r, rank, ids_str()).c_str());
        }
#pragma omp atomic write
        peer_rank = r; // is_null_peer() may read it from the thread of another node
    }

    virtual PEAT_MPI_Tag get_send_tag() const
    {
        if (treat_as_local)
            return PET_Event::get_send_tag();
        if (check_tx())
            return tag;
        return PET_ERROR_INVALID_TX_PARAM; //(MPI_ANY_TAG)
    }
    virtual PEAT_MPI_Tag get_recv_tag() const
    {
        if (treat_as_local)
            return PET_Event::get_recv_tag();
        if (check_rx())
            return tag;
        return PET_ERROR_INVALID_RX_PARAM; //(MPI_ANY_TAG)
    }
    virtual PEAT_Rank get_dest() const
    {
        if (treat_as_local)
            return PET_Event::get_dest();
        if (check_tx())
            return peer_rank;
        return PET_ERROR_INVALID_TX_PARAM; //(MPI_ANY_SOURCE)
    }
    virtual PEAT_Rank get_src() const
    {
        if (treat_as_local)
            return PET_Event::get_src();
        if (check_rx())
            return peer_rank;
        return PET_ERROR_INVALID_RX_PARAM; //(MPI_ANY_SOURCE)
    }

    virtual PET_Event *get_completion() const // read by the threads of other nodes too (the peer binding to this one)
    {
        PET_Event *completion;
#pragma omp atomic read
        completion = comp_event;
        return completion;
    }
    virtual PET_Event *get_peer_for_send() const
    {
        if (check_tx())
            return get_peer();
        return NULL;
    }
    virtual PET_Event *get_peer_for_recv() const
    {
        if (check_rx())
            return get_peer();
        return NULL;
    }
    virtual void set_peer_for_send(PET_ToR_Event *event)
    {
        if (check_tx()) {
            peer_ids = event->bind_ids();
            peer_init_ids = event->init_ids;
            peer_func_id = event->func_id;
            peer_bind_func_id = event->bind_func_id();
            publish_peer(peer_event, event);
        }
    }
    virtual void set_peer_for_recv(PET_ToR_Event *event)
    {
        if (check_rx()) {
            peer_ids = event->bind_ids();
            peer_init_ids = event->init_ids;
            peer_func_id = event->func_id;
            peer_bind_func_id = event->bind_func_id();
            publish_peer(peer_event, event);
        }
    }
    virtual void set_completion(PET_Event *event)
    {
#pragma omp atomic write
        comp_event = event;
    }

    virtual PEAT_Bool bind_own();
    virtual PET_Event *query_request(PEAT_MPI_Request req)
    {
        if ((req == request) && (get_completion() == NULL))
            return this;
        return PET_Event::query_request(req); // a record the progress engine issued inside this call
    }
    virtual PEAT_MPI_Request get_mpi_request() const { return request; }
    virtual PEAT_MPI_Message get_mpi_message() const { return message; }
    PEAT_Clock get_rts_start() const;
    PEAT_Clock get_cts_start() const;
    PEAT_Clock get_ack_start() const;
    PEAT_Clock get_rts_finish(PET_DIRECTION direction) const;
    PEAT_Clock get_cts_finish(PET_DIRECTION direction) const;
    PEAT_Clock get_message_start(PET_DIRECTION direction) const;
    virtual PEAT_Clock get_transfer_start() const { return get_message_start(PET_DIRECTION_AUTO_SELECT); } // moves_nothing(): -1, get_ack_finish: the call's own end
    virtual PEAT_Clock get_transfer_finish() const { return get_ack_finish(PET_DIRECTION_AUTO_SELECT); }
    PEAT_Clock get_message_finish(PET_DIRECTION direction) const;
    virtual PEAT_Clock get_ack_finish(PET_DIRECTION direction) const;
    PEAT_Bool get_up_status(PET_DIRECTION direction) const;
    virtual PEAT_Bool check_up_status() const;

    const TE_Event &get_highest_message_completion() const
    {
        PEAT_Clock tx_message_comp = tx_message.finish;
        PEAT_Clock rx_message_comp = rx_message.finish;
        if (tx_message_comp > rx_message_comp)
            return tx_message;
        if (tx_message_comp <= rx_message_comp)
            return rx_message;
        return rx_message;
    }
    const TE_Event &get_lowest_message_completion() const
    {
        PEAT_Clock tx_message_comp = tx_message.finish > 0 ? tx_message.finish : LLONG_MAX;
        PEAT_Clock rx_message_comp = rx_message.finish > 0 ? rx_message.finish : LLONG_MAX;
        if (tx_message_comp <= rx_message_comp)
            return tx_message;
        if (tx_message_comp > rx_message_comp)
            return rx_message;
        return tx_message;
    }
    PET_Event *get_peer() const { return read_peer(peer_event); }
    /* the peer pointers are written by the record's own thread only, but read by the threads of other nodes (a
       collective's member checks the others are bound): written last, after the peer's ids, and read atomically */
    static PET_Event *read_peer(PET_Event *const &field)
    {
        PET_Event *peer;
#pragma omp atomic read
        peer = field;
        return peer;
    }
    static void publish_peer(PET_Event *&field, PET_Event *peer)
    {
#pragma omp atomic write
        field = peer;
    }
    virtual PEAT_Bool is_bound() const
    {
        if (treat_as_local)
            return true;
        return (get_peer() != NULL) || is_persistent_init();
    }
    virtual PET_Event *get_real_event(PET_Event *evt);
    virtual PEAT_Bool completion_received() const
    {
        return get_completion() != NULL || request == 0 || is_persistent_init() || treat_as_local;
    }
    virtual PEAT_Rank get_rx_peer_rank() const { return peer_rank; } // destination of the receive side's control messages (CTS, ACK)
    virtual PEAT_Bool ready_to_bind() const
    {
        return completion_received() || treat_as_local;
    }
    virtual PEAT_Rank get_rank_read_suggestion()
    {
        if (!completion_received())
            return rank;
        if (get_peer() == NULL && !treat_as_local)
            return peer_rank;
        return PEAT_ERROR_INVALID_PARAM;
    }
    PEAT_MPI_Func_ID translate_func_id() const { return translate_func_id(func_id); }
    static PEAT_MPI_Func_ID translate_func_id(PEAT_MPI_Func_ID func_id);
    static PEAT_Clock copy_time(const TE_Event &message);
    PEAT_Clock queue_copy(PEAT_Clock clk_start, const TE_Event &message);
    PEAT_Bool is_handled = false; // the short message received: it had its turn on the processor
    void handle_arrived(PEAT_Clock clk);
    PEAT_Bool costs_handling() const;
    PEAT_Clock handling_cost(PET_Transports t, PEAT_Message_Size bytes) const;
    PEAT_Clock send_cost();
    virtual PEAT_Clock get_pass_before_end() const;
    PEAT_MPI_Func_ID translate_parent_func_id() const;

    virtual PET_Transports get_msg_transport_id() const;
    PET_Transport_Environment *get_pre_transport();
    virtual PEAT_Rank get_ranks_num() const { return 2; }
    virtual PEAT_Num check_for_outstanding_progress_messages(PEAT_Clock clk);
    PEAT_Bool is_TT_match(PET_Transfer_Type type)
    {
        if (type == PET_TT_BOTH)
            return true;
        PET_Transport_Environment *env = get_pre_transport();
        if (type == PET_TT_INTER && env->t_id == PET_TRANSPORT_NIC)
            return true;
        if (type == PET_TT_INTRA && (env->t_id == PET_TRANSPORT_DDR || env->t_id == PET_TRANSPORT_QPI || env->t_id == PET_TRANSPORT_HBM))
            return true;
        return false;
    }
};

struct PET_TaR_Event : public PET_ToR_Event {
    // for RX part
    PEAT_Bool process_second_line;
    PEAT_LNum t_bytes_2;
    PEAT_MPI_Tag tag_2;
    PEAT_Rank peer_rank_2;
    PEAT_Event_IDs peer_ids_2;
    PEAT_MPI_Func_ID peer_func_id_2;
    /* mat treats the two directions of one sendrecv as two independent P2P records, each bound to its own
       (possibly different) peer; ids is the first physical line's own id path (send side), ids_2 the second
       line's (recv side) - captured so a bind-store lookup can resolve each direction separately. */
    PEAT_Event_IDs ids_2;
    /* MPI_Isendrecv*: the tractor writes the request on the receive line only (the send line has 0): request is that
       one, request_tx the send line's, kept to write the record back as read. comp_event is the receive-side peer here,
       so the completing record (MPI_Wait & co.) has its own pointer. */
    PEAT_MPI_Request request_tx;
    PET_Event *completion_event;

  public:
    PET_TaR_Event(PET_Core *p) : PET_ToR_Event(p), process_second_line(false), t_bytes_2(PEAT_INVALID_SIZE), tag_2(PEAT_ERROR_INVALID_PARAM), peer_rank_2(PEAT_ERROR_INVALID_PARAM),
                                 peer_func_id_2(TMPI_FUNC_ID_NONE),
                                 request_tx(0), completion_event(NULL)
    {
    }
    PET_TaR_Event(const PET_TaR_Event &s) : PET_ToR_Event(s.pet_core), process_second_line(s.process_second_line),
                                            t_bytes_2(s.t_bytes_2), tag_2(s.tag_2), peer_rank_2(s.peer_rank_2),
                                            peer_ids_2(s.peer_ids_2), peer_func_id_2(s.peer_func_id_2),
                                            request_tx(s.request_tx), completion_event(s.completion_event)
    {
    }
    PET_TaR_Event(const PET_ToR_Event &s) : PET_ToR_Event(s.pet_core), process_second_line(false),
                                            t_bytes_2(PEAT_INVALID_SIZE), tag_2(PEAT_ERROR_INVALID_PARAM), peer_rank_2(PEAT_ERROR_INVALID_PARAM),
                                            peer_func_id_2(TMPI_FUNC_ID_NONE),
                                            request_tx(0), completion_event(NULL)
    {
        if (s.check_tx()) {
            peer_func_id_2 = s.peer_func_id;
            peer_ids_2 = s.peer_ids;
            peer_func_id = peer_bind_func_id = TMPI_FUNC_ID_NONE;
            peer_ids.clear();
            peer_init_ids.clear();
        }
    }
#ifdef PET_CHECK_REFS
    virtual ~PET_TaR_Event();
#endif
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_TAR; }
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    virtual PEAT_Bool estimate(Estimation_Event *event);
    // virtual PEAT_Bool is_estimated();
    virtual PEAT_Bool get_tx_paired() const { return peer_event != NULL; };
    virtual PEAT_Bool get_rx_paired() const { return comp_event != NULL; };
    virtual PEAT_Message_Size get_tx_bytes() const { return t_bytes; };
    virtual PEAT_Message_Size get_rx_bytes() const { return t_bytes_2; };
    virtual PEAT_Message_Size get_real_rx_bytes() const { return check_real_rx() ? t_bytes_2 : PEAT_INVALID_SIZE; };
    /* a direction whose peer is MPI_PROC_NULL moves no data: it is never bound, transported or waited for */
    virtual PEAT_Bool moves_nothing() const { return is_null_peer(peer_rank) && is_null_peer(peer_rank_2); }
    virtual PEAT_Bool check_tx() const { return PET_ToR_Event::check_tx() && !is_null_peer(peer_rank); }
    virtual PEAT_Bool check_rx() const { return PET_ToR_Event::check_rx() && !is_null_peer(peer_rank_2); }
    virtual PEAT_Bool check_real_tx() const { return PET_ToR_Event::check_real_tx() && !is_null_peer(peer_rank); }
    virtual PEAT_Bool check_real_rx() const { return PET_ToR_Event::check_real_rx() && !is_null_peer(peer_rank_2); }
    virtual PEAT_Rank get_rx_peer_rank() const { return peer_rank_2; }
    virtual PEAT_Clock get_ack_finish(PET_DIRECTION direction) const;
    virtual PEAT_MPI_Tag get_send_tag() const
    {
        return tag;
    }
    virtual PEAT_MPI_Tag get_recv_tag() const
    {
        return tag_2;
    }
    virtual PEAT_Rank get_dest() const
    {
        return peer_rank;
    }
    virtual PEAT_Rank get_src() const
    {
        return peer_rank_2;
    }
    // the status of a completed MPI_Isendrecv* describes its receive part; a receive from MPI_PROC_NULL has nothing to update
    virtual void set_recv_tag(PEAT_MPI_Tag t)
    {
        if (!check_rx())
            return;
        if(tag_2 != t && tag_2 >= 0) {
            pet_throw_error(pet_core, this, NULL, peat_format("Tag Mismatch {} received {} rank {},ids={}\n", tag_2, t, rank, ids_str()).c_str());
        }
        tag_2 = t;
    }
    virtual void set_src(PEAT_Rank r)
    {
        if (!check_rx())
            return;
        if(peer_rank_2 != r && peer_rank_2 >= 0) {
            pet_throw_error(pet_core, this, NULL, peat_format("Rank Mismatch {} received {} rank {},ids={}\n", peer_rank_2, r, rank, ids_str()).c_str());
        }
#pragma omp atomic write
        peer_rank_2 = r;
    }
    virtual void set_t_bytes(PEAT_LNum b)
    {
        if (check_rx() && b >= 0)
            t_bytes_2 = b;
    }

    virtual PEAT_Bool waits_for_receiver(PET_DIRECTION direction) const;
    virtual PEAT_Bool is_smp(PET_DIRECTION direction) const;
    virtual PEAT_Bool bind_own();
    virtual PEAT_MPI_Request get_mpi_request() const { return request; }
    virtual PET_Event *get_completion() const // read by the threads of other nodes too (the peer binding to this one)
    {
        PET_Event *completion;
#pragma omp atomic read
        completion = completion_event;
        return completion;
    }
    virtual PEAT_Bool completion_received() const
    {
        return get_completion() != NULL || request == 0 || treat_as_local;
    }
    virtual PET_Event *get_peer_for_send() const
    {
        return read_peer(peer_event);
    }
    virtual PET_Event *get_peer_for_recv() const
    {
        return read_peer(comp_event);
    }
    virtual void set_completion(PET_Event *event)
    {
#pragma omp atomic write
        completion_event = event;
    }
    virtual void set_peer_for_send(PET_ToR_Event *event)
    {
        peer_func_id = event->func_id;
        peer_bind_func_id = event->bind_func_id();
        peer_ids = event->bind_ids();
        peer_init_ids = event->init_ids;
        publish_peer(peer_event, event);
    }
    virtual void set_peer_for_recv(PET_ToR_Event *event)
    {
        peer_func_id_2 = event->func_id;
        peer_ids_2 = event->bind_ids();
        publish_peer(comp_event, event);
    }
    virtual PEAT_Bool is_bound() const
    {
        return (!check_tx() || get_peer_for_send() != NULL) && (!check_rx() || get_peer_for_recv() != NULL);
    }
    PEAT_Bool write_bind(File_Storage_GZ *gz_bind);
    virtual PEAT_Rank get_rank_read_suggestion()
    {
        if (!completion_received()) // MPI_Isendrecv*: its receive source may be known from the completion only
            return rank;
        if (check_tx() && get_peer_for_send() == NULL)
            return get_dest();
        if (check_rx() && get_peer_for_recv() == NULL)
            return get_src();
        return PEAT_ERROR_INVALID_PARAM;
    }
    virtual PEAT_Rank get_ranks_num() const { return 3; }
};


/* MPI_Probe, MPI_Mprobe, MPI_Iprobe/MPI_Improbe (flag set). mat binds a probe to the receive that got the message it saw
   (PEAT_RT_Bind_Probe). Eager message: the probe is local. Rendezvous message: it ends no earlier than the sender's RTS
   arrives (the receive gets the RTS and wakes its waiting probes). No binding (no message found or never received, a probe
   inside a collective, no bind store): local. A flag-0 MPI_Iprobe keeps 0 in the request field it shares with the flag. */
struct PET_Probe_Event : public PET_ToR_Event {
    PET_ToR_Event *probe_recv;    // the receive that got the message (same rank), rendezvous only
    PEAT_Event_IDs recv_ids;      // its id path (bind output)
    PEAT_Event_IDs recv_init_ids; // and its init ids (a started receive)
    PEAT_MPI_Func_ID recv_func_id;
    PEAT_Rank send_rank = PEAT_ERROR_INVALID_PARAM; // the sender of the message, its function and the size
    PEAT_MPI_Func_ID send_func_id = TMPI_FUNC_ID_NONE;
    PEAT_LNum send_size = PEAT_INVALID_SIZE;
    PEAT_Rank wait_rank;          // rank to read until the receive and its send are there

  public:
    PET_Probe_Event(PET_Core *p) : PET_ToR_Event(p), probe_recv(NULL), recv_func_id(TMPI_FUNC_ID_NONE), wait_rank(PEAT_ERROR_INVALID_PARAM) {}
    virtual ~PET_Probe_Event() { detach(); }
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    void detach(); // leave the receive's waiting list
    void recv_destroyed() { probe_recv = NULL; }
    virtual PEAT_Bool bind_own();
    virtual PEAT_Bool is_bound() const { return treat_as_local || probe_recv != NULL || finish_calculations; } // the end lets the receive go
    virtual PEAT_Bool completion_received() const { return true; } // never completed by a request
    virtual PET_Transports get_msg_transport_id() const { return PET_TRANSPORT_MAX; } // it looks, the receive transfers
    virtual PET_Event *query_request(PEAT_MPI_Request req) { return NULL; }
    virtual PEAT_Rank get_rank_read_suggestion() { return is_bound() ? PEAT_ERROR_INVALID_PARAM : wait_rank; }
    virtual PEAT_Bool estimate(Estimation_Event *event);
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
};


struct PET_Collective_Event : public PET_Local_Event { // a collective operation: its members on all ranks of comm meet in a Coll_Storage
    PEAT_MPI_Comm comm;
    PEAT_Bool in_coll_store; // a member of a Coll_Storage (handle_coll .. shutdown_rank), it is:
    std::list<Coll_Storage>::iterator coll_storage; // an element of PET_Core::coll_store, erased only after all its members left
    PEAT_Num root;
    PEAT_MPI_Request request;
    PEAT_MPI_Message message;
    PEAT_Collective_Bytes tx_bytes, rx_bytes;
    PET_Event *completion_event;
    std::map<PEAT_Rank, PEAT_Rank> ranks;
    PEAT_Rank bind_file_rank; // whose bind file has the members of this call (PET_Bind_Store::collective_file_rank); a started operation: its init's
    PEAT_Bool block_override;

  public:
    PET_Collective_Event(PET_Core *p) : PET_Local_Event(p), comm(0), in_coll_store(false), root(PEAT_INVALID_INDEX), request(0), message(0), completion_event(NULL), bind_file_rank(PEAT_ERROR_INVALID_PARAM), block_override(false) { p_control_id = 0; /* for MPI_INIT/FINALIZE */ }
    PET_Collective_Event(const PET_Collective_Event &s) : PET_Local_Event(s.pet_core), comm(s.comm), in_coll_store(false), root(s.root), request(s.request), message(s.message),
                                                          tx_bytes(s.tx_bytes), rx_bytes(s.rx_bytes), completion_event(s.completion_event),
                                                          ranks(s.ranks), bind_file_rank(s.bind_file_rank), block_override(s.block_override)
    {
        treat_as_local = s.treat_as_local;
        func_id = s.func_id;
        parent_func_id = s.parent_func_id;
        ids = s.ids;
        rank = s.rank;
        node = s.node;
        thread_id = s.thread_id;
        p_control_id = s.p_control_id;
    }
    virtual PET_Event *get_completion() const { return completion_event; }
    virtual PEAT_Num check_for_outstanding_progress_messages(PEAT_Clock clk);
    virtual ~PET_Collective_Event();
    PEAT_Clock get_message_finish() const;
    virtual PEAT_Clock get_transfer_start() const { return get_message_start(); }
    virtual PEAT_Clock get_transfer_finish() const { return get_message_finish(); }
    PEAT_Clock get_message_start() const;
    PEAT_Clock get_ack_finish() const;
    PEAT_Bool is_non_block() const
    {
        return (global_func_id.check_property(func_id, PEAT_PROP_NON_BLOCK) || is_persistent_init()) && !block_override;
    }
    virtual void set_block(PEAT_Bool b) { block_override = b; }

    virtual PET_Event *query_request(PEAT_MPI_Request req)
    {
        if (req == request && get_completion() == NULL)
            return this;
        return PET_Event::query_request(req);
    }
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_COLLECTIVE; }
    virtual PEAT_MPI_Request get_mpi_request() const { return request; }
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    virtual void post_read_event();
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    PEAT_Bool write_bind(File_Storage_GZ *gz_bind);
    virtual PET_Transports get_msg_transport_id() const { return PET_TRANSPORT_COLLECTIVE; }
    virtual PEAT_Rank get_ranks_num() const { return (PEAT_Rank)ranks.size(); }

    virtual PEAT_Message_Size get_real_tx_bytes() const;
    virtual PEAT_Message_Size get_real_rx_bytes() const;
    virtual PEAT_Bool completion_received() const
    {
        return !(completion_event == NULL) || request == 0 || is_persistent_init();
    }
    virtual PEAT_Bool ready_to_bind() const
    {
        return completion_received();
    }
    virtual PEAT_Bool is_bound() const;
    virtual PEAT_Bool is_assembled() const; // all members are read
    virtual PEAT_Bool bind_peers();
    virtual void scale_event();
    virtual PEAT_Clock scale_cpu_part(PEAT_Ratio ratio) { return scale_cpu_part_with_records(ratio); }
    virtual PEAT_Bool is_compound() const { return true; }
    virtual PEAT_Bool duration_from_records() const { return true; }
    virtual PEAT_Rank get_rank_read_suggestion();
    virtual void set_completion(PET_Event *event) { completion_event = event; }
    PEAT_Bool safe_to_delete();
    PEAT_Bool can_be_destroyed();
};

struct PET_Comm_Event : public PET_Collective_Event { // a communicator constructor: collective over comm
    PEAT_MPI_Comm newcomm, remotecomm;

  public:
    PET_Comm_Event(PET_Core *p) : PET_Collective_Event(p), newcomm(0), remotecomm(0) {}
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_COMM; }
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    virtual void post_read_event();
};
struct PET_Request {
    PEAT_Rank src;
    PEAT_MPI_Tag tag;
    PEAT_LNum t_bytes;
    PEAT_Num index;
    PEAT_MPI_Request request;
    PET_Event *event;
    PEAT_Bool adopted; // PET_Start_Event::started: the call took the operation over (a start: from its read, a completion: override_children)
    PEAT_Bool driven;  // and still runs it (not handed to a later completion, not replaced by a reused handle)
    PET_Request() : src(PEAT_ERROR_INVALID_PARAM), tag(PEAT_ERROR_INVALID_PARAM), t_bytes(0), index(PEAT_INVALID_INDEX), request(0), event(NULL), adopted(false), driven(false) {}
};

struct PET_Start_Event : public PET_Local_Event {
    PEAT_Num input_request_num, triggered_request_num;
    int flag;
    PEAT_Bool is_all_bound, shutdown_initiated;
    PEAT_Addr addr;
    std::vector<PEAT_MPI_Request> input_requests;
    /* the operations of this call, in the order they came: the ones it starts (an MPI_Start(all), adopted when read),
       or the requests it completes (a completion: from its record, adopted in override_children). driven: still run
       by this call, until a later completion takes it over (remove_event). A request handle may come more than once
       (MPICH reuses the handle of immediately completed requests): every operation of it is driven. */
    std::vector<PET_Request> started;
    void add_started(PEAT_MPI_Request req, PET_Event *evt, PEAT_Num index); // a started operation, adopted and driven
    void adopt_started(PET_Request &entry);                                 // an entry of this call: adopted and driven
    PEAT_Num adopted_from(PEAT_Num i, int step) const;                      // the first adopted entry from i on, -1 if none
    // the first driven ToR (p2p) or collective operation of the request, with no completion yet if open_only
    PET_Event *driven_by_request(PEAT_MPI_Request req, PEAT_Bool p2p, PEAT_Bool open_only = false) const;

  public:
    PET_Start_Event(PET_Core *p) : PET_Local_Event(p), input_request_num(0), triggered_request_num(0), flag(PEAT_ERROR_INVALID_PARAM), is_all_bound(false), shutdown_initiated(false), addr(NULL) {}
    virtual ~PET_Start_Event();
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_START; }
    virtual PET_Event *find_started_event(const PEAT_Event_IDs &init);
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    void set_times();
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    virtual PEAT_Bool safe_to_delete();
    virtual PEAT_Bool can_be_destroyed();
    PEAT_Bool remove_event(PET_Event *evt); // a completion took the operation over
    virtual PEAT_Bool bind_own();
    virtual PEAT_Rank get_rank_read_suggestion();
    virtual PEAT_Bool is_bound() const { return is_all_bound; }
    virtual void notify_before_destroy(PET_Event *event);
    void handle_event(Estimation_Event *event);
    virtual void concatenate_event();
    virtual PEAT_Clock move_event(PEAT_Clock sub_t)
    {
        PET_Event::move_event(sub_t);
        for (size_t i = 0; i < started.size(); i++) {
            if (started[i].adopted && started[i].event->e_time.func > 0)
                started[i].event->move_event(sub_t);
        }
        return sub_t;
    }
    virtual PET_Event *get_estimated_event()
    {
        int size = (int)nested_events.size();
        if (size > 0) {
            return PET_Event::get_estimated_event();
        } else {
            return PET_Local_Event::get_estimated_event();
        }
    }
    virtual PEAT_Bool split_event();
    virtual PEAT_Bool duration_from_records() const { return false; } // its records run inside it (progress of what it starts)
    virtual PEAT_Bool is_compound() const { return true; }
    virtual PEAT_Clock scale_cpu_part(PEAT_Ratio ratio) { return scale_cpu_part_with_records(ratio); }
    virtual PEAT_Bool estimate(Estimation_Event *event);
    virtual PEAT_Bool ready_to_estimate();

    /* the driven operations, in the order they came (the slots of the call) */
    template <typename F> void for_each_started(F f) const
    {
        for (size_t i = 0; i < started.size(); i++)
            if (started[i].driven)
                f(started[i].event);
    }
    template <typename P> PET_Event *find_started(P pred) const // the first of them pred holds for
    {
        for (size_t i = 0; i < started.size(); i++)
            if (started[i].driven && pred(started[i].event))
                return started[i].event;
        return NULL;
    }
    virtual PET_Event *get_event_from_req(PEAT_MPI_Request req)
    {
        PET_Event *evt = driven_by_request(req, true);
        if (evt == NULL)
            evt = driven_by_request(req, false);
        if (evt)
            return evt;
        pet_throw_error(pet_core, this, NULL, peat_format("Rank {}, record {}: request {:x} has no operation in the trace.\n", rank, ids_str(), req).c_str());
        return this;
    }

    virtual PET_Event *query_request(PEAT_MPI_Request req)
    {
        PET_Event *evt = driven_by_request(req, true, true);
        if (evt == NULL)
            evt = driven_by_request(req, false, true);
        if (evt == NULL) // a record of a started collective's schedule or of the progress engine, issued inside this call
            evt = PET_Event::query_request(req);
        return evt;
    }
    virtual PET_Event *get_real_event(PET_Event *evt);
    virtual PET_Event *get_first_child_event();
    virtual PET_Event *get_next_child_event();
    virtual PET_Event *get_prev_child_event();
    virtual PET_Event *get_last_child_event();
    virtual PEAT_Message_Size get_tx_bytes() const;
    virtual PEAT_Message_Size get_rx_bytes() const;
    virtual PEAT_Message_Size get_real_tx_bytes() const;
    virtual PEAT_Message_Size get_real_rx_bytes() const;
    virtual PEAT_Bool check_tx() const;
    virtual PEAT_Bool check_rx() const;
    virtual PEAT_Bool check_real_tx() const;
    virtual PEAT_Bool check_real_rx() const;
    virtual PEAT_Bool get_bounds();
    virtual PEAT_Rank get_ranks_num() const
    {
        PEAT_Rank total_ranks = 0;
        for (size_t i = 0; i < started.size(); i++) {
            if (started[i].adopted)
                total_ranks += started[i].event->get_ranks_num();
        }
        return total_ranks;
    }
};
struct Completion_Chain;
struct PET_Completion_Event : public PET_Start_Event {
    PEAT_Bool is_children_overridden, is_chained, end_submitted;
    PEAT_Clock requests_finish; // when the last request of the call completes (estimate()), 0 until known

  public:
    PET_Completion_Event(PET_Core *p) : PET_Start_Event(p), is_children_overridden(false), is_chained(false), end_submitted(false), requests_finish(0), discarded(false) {}
    virtual ~PET_Completion_Event();
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_COMPLETION; }
    int completes(PET_Event *evt);
    PET_Event *find_completed_operation(PEAT_MPI_Request req, PET_Event *host, PET_Event *&unbound);
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    virtual PEAT_Bool bind_own();
    virtual PEAT_Bool ready_to_estimate();
    virtual PEAT_Bool safe_to_delete();
    virtual PEAT_Bool can_be_destroyed();
    virtual PEAT_Bool split_event();
    virtual PEAT_Bool estimate(Estimation_Event *event);
    virtual PEAT_Bool duration_from_records() const { return func_id != MPI_REQUEST_FREE_ID && func_id != MPI_CANCEL_ID; } // those two are local calls
    PEAT_Clock work_after_arrival = 0; // of a release inside of another call: what the progress does between the message and it
    PEAT_Clock get_work_after_arrival(PET_ToR_Event *request, PEAT_Clock gap) const;
    PEAT_Clock get_pass_before_message(PET_ToR_Event *request, PEAT_Clock gap) const;
    PEAT_Clock get_copy_before_message(const PET_ToR_Event *request) const;
    PEAT_Bool ends_schedule(PET_ToR_Event *request) const;
    PEAT_Clock copy_from = PEAT_INVALID_CLOCK; // of a release: the copy of its rendezvous message starts no earlier
    PEAT_Clock copy_limit = 0;                 // and takes no more
    PEAT_Bool is_request_release() const { return func_id == MPID_REQUEST_RELEASE_ID || func_id == OMPI_COLL_P2P_FREE_ID; } // internal: frees a request already over
    PEAT_Bool override_children();
    PEAT_Clock get_event_start() const;  // when its first record starts (estimated), its own start without records; -1 not yet
    PEAT_Clock get_event_finish() const; // when its last record ends (estimated), its own start without records; -1 not yet
    virtual PEAT_Bool is_bound() const { return PET_Event::is_bound(); }
    PEAT_Bool self_discard();
    PEAT_Bool discarded;
    PEAT_Bool patch_nd_event(Completion_Chain *);
    void take_merged_operations(const Completion_Chain *chain);
    void end_open_chains();
    std::vector<PET_Completion_Event *> merged_calls; // the discarded calls of the chain this one completes (owned)
    void handle_event(Estimation_Event *event);
    virtual PEAT_Bool get_bounds();
    virtual PEAT_Bool check_tx() const;
    virtual PEAT_Bool check_rx() const;
    virtual PEAT_Clock get_overlap() const;
    virtual PEAT_Clock get_transport() const;
    virtual PEAT_Clock nested_meat(PEAT_Clock span) const;
    virtual PEAT_Rank get_rank_read_suggestion();

    virtual PEAT_Num check_for_outstanding_progress_messages(PEAT_Clock clk)
    {
        return handle_progress_messages(clk, true);
    }
    PET_Request *find_triggered_request(PEAT_MPI_Request req) // one of the requests this call completes
    {
        for (size_t i = 0; i < started.size(); i++) {
            if (started[i].request == req)
                return &started[i];
        }
        return NULL;
    }

    virtual PET_Event *get_first_child_event()
    {
        return PET_Event::get_first_child_event();
    };
    virtual PET_Event *get_last_child_event()
    {
        return PET_Event::get_first_child_event();
    };
    virtual PET_Event *get_next_child_event()
    {
        return PET_Event::get_next_child_event();
    };
    virtual PET_Event *get_prev_child_event()
    {
        return PET_Event::get_prev_child_event();
    };
    virtual PEAT_Clock move_event(PEAT_Clock sub_t)
    {
        return PET_Event::move_event(sub_t);
    }
    virtual PET_Event *query_request(PEAT_MPI_Request req)
    {
        return PET_Event::query_request(req);
    }

    virtual PEAT_Bool initiate();
};

/* OMPT records that run inside a sync_region of their thread (tasks run in a taskwait or a barrier, a taskwait inside such a
   task, ...) become nested records of that sync_region (PET_Core::get_event, PET_OMPT_Event::can_nest_in_sync_region).
   Runtimes without the worker barrier fix (libiomp5, stock libomp) report the end of the join barrier of a worker only when
   the worker is released for the next region: the barrier record then covers all idle time up to the next fork. The join
   is over when the primary thread ends the region (its parallel_end): a worker join barrier still open then ends there
   (PET_Core::get_event). */

struct PET_OMPT_Event : public PET_Local_Event {
    std::vector<PET_OMPT_Event *> sections;
    PET_OMPT_Event *pair_event;
    PET_OMPT_Event *t0;
    PEAT_Bool is_all_estimated;
    PEAT_Signed_Num kind, endpoint;
    PEAT_UID parallel_data, task_data;
    PEAT_UID addr_id;
    /* An implicit barrier is reported as two records on one thread, sync_region (the barrier) and sync_region_wait (the wait
       inside it): the wait begins after the barrier begins and ends before it ends, but both records are on the same level of
       the thread, so the barrier overlaps its own wait. The wait is attached to the barrier as a nested record
       (PET_Core::get_event()); hold_for_child keeps the barrier from being estimated or written until its wait could be read. */
    PEAT_Bool hold_for_child;

  public:
    PET_OMPT_Event(PET_Core *p);
    ~PET_OMPT_Event();
    virtual PET_Event_Type get_event_type() const { return PET_EVENT_TYPE_OMPT; }
    virtual PEAT_Bool estimate(Estimation_Event *event);
    /* hold_for_child and pair_event are written by the thread reading the rank, which may be a thread of another node
       (read_suggestion), and read by the rank's own thread: written and read atomically */
    void set_hold_for_child(PEAT_Bool hold)
    {
#pragma omp atomic write
        hold_for_child = hold;
    }
    PEAT_Bool is_held_for_child() const
    {
        PEAT_Bool hold;
#pragma omp atomic read
        hold = hold_for_child;
        return hold;
    }
    /* a record that may become a nested record of an open sync_region of its thread: not the records of the region
       structure, which pet places on every thread itself (parallel begin/end copies, implicit tasks, thread begin/end) */
    PEAT_Bool can_nest_in_sync_region() const
    {
        return func_id != OMPT_PARALLEL_BEGIN_ID && func_id != OMPT_PARALLEL_END_ID && func_id != OMPT_NESTED_PARALLEL_BEGIN_ID &&
               func_id != OMPT_NESTED_PARALLEL_END_ID && func_id != OMPT_IMPLICIT_TASK_ID && func_id != OMPT_THREAD_BEGIN_ID &&
               func_id != OMPT_THREAD_END_ID;
    }
    virtual PEAT_Bool read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr);
    virtual PET_Event *write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind);
    virtual void insert();
    void insert(PEAT_Bool skip_nested); // special version for children

    void assign_pair_event(PET_OMPT_Event *r)
    {
#pragma omp atomic write
        pair_event = r;
    }
    PET_OMPT_Event *get_pair_event() const
    {
        PET_OMPT_Event *pair;
#pragma omp atomic read
        pair = pair_event;
        return pair;
    }
    void set_t0(PET_OMPT_Event *event) { t0 = event; }
    virtual PEAT_Bool is_estimated() const
    {
        if (is_all_estimated)
            return true;
        if (func_id != OMPT_PARALLEL_END_ID && func_id != OMPT_PARALLEL_BEGIN_ID)
            return PET_Local_Event::is_estimated();
        if (t0)
            return t0->is_estimated();
        if (sections.size() == 1) {
            sections[0]->is_all_estimated = PET_Local_Event::is_estimated();
            return is_all_estimated;
        }
        if (sections.empty()) {
            return PET_Local_Event::is_estimated();
        }
        PEAT_Bool final = true;
        for (std::vector<PET_OMPT_Event *>::const_iterator thread_it = sections.cbegin(); thread_it != sections.cend(); ++thread_it) {
            final = final && (*thread_it)->PET_Local_Event::is_estimated();
        }
        if (final) {
            for (std::vector<PET_OMPT_Event *>::const_iterator thread_it = sections.cbegin(); thread_it != sections.cend(); ++thread_it) {
                (*thread_it)->is_all_estimated = true;
            }
        }
        return final;
    }
    void update_finish();
    virtual PET_OMPT_Event *get_parallel_section_end()
    {
        if (func_id == OMPT_PARALLEL_END_ID)
            return this;
        if (func_id == OMPT_PARALLEL_BEGIN_ID)
            return get_pair_event();
        return PET_Event::get_parallel_section_end();
    }
    virtual PET_Event *get_prev_event(PEAT_Bool hint);
    PET_Event *get_last_event();
    virtual PEAT_Bool bind() // the records inside a parallel region or sync_region are bound on their own
    {
        if (is_held_for_child())
            return false; // an open sync_region: records of its thread inside it may still be unread (get_rank_read_suggestion)
        if (func_id == OMPT_PARALLEL_BEGIN_ID && get_parallel_section_end() == NULL)
            return false;
        return true;
    };
    virtual PEAT_Bool ready_to_estimate()
    {
        if (is_held_for_child())
            return false; // its wait may still be unread (hold_for_child)
        if (func_id == OMPT_PARALLEL_BEGIN_ID && thread_id > 0 && t0)
            return t0->ready_to_estimate();
        // not needed since already checking in bind()
        // if (func_id == OMPT_PARALLEL_BEGIN_ID) if (parallel_section_end == NULL) return false;
#if 0 // disable it for a while
		if (func_id != OMPT_THREAD_END_ID && func_id != OMPT_THREAD_BEGIN_ID &&
			func_id != OMPT_NESTED_PARALLEL_BEGIN_ID && func_id != OMPT_NESTED_PARALLEL_END_ID &&
			func_id != OMPT_PARALLEL_BEGIN_ID && parallel_section_begin == NULL &&
			thread_id > 0) {
			return true;//no omp clauses outside parallel regions, please 
		}
#endif
        return PET_Local_Event::ready_to_estimate();
    }
    PEAT_Bool can_be_destroyed();
    virtual PEAT_Bool initiate();
    virtual PEAT_Rank get_rank_read_suggestion()
    {
        if (func_id == OMPT_PARALLEL_BEGIN_ID && get_pair_event() == NULL)
            return rank;
        if (is_held_for_child())
            return rank; // read on until the next record of this thread after the end of the region (or the end of the trace)
        return PEAT_ERROR_INVALID_PARAM;
    }
    virtual PEAT_MPI_Func_ID missing_event()
    {
        if (func_id == OMPT_PARALLEL_BEGIN_ID && get_pair_event() == NULL)
            return OMPT_PARALLEL_END_ID;
        return TMPI_FUNC_ID_NONE;
    }
    friend class PET_Core;
};


#endif // __PET_EVENT_H__
