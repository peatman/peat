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

#ifndef __PET_RANK_H__
#define __PET_RANK_H__

#include <algorithm>
#include <deque>
#include <mutex>
#include <shared_mutex>
#include "pet_types.h"
#include "pet_event.h"
#include "pet_transport_event.h"
#include "pet_thread.h"
#include "stat.h"
#include "timeline.h"
#include <assert.h>
#include <set>

struct Extended_Request {
    PEAT_MPI_Request request;
    PEAT_Bool completed;
    PEAT_Bool inactive; // no live request ever held in this slot (MPI_REQUEST_NULL, or 0: already completed when posted, e.g. MPICH's MPI_Ibsend)
    PEAT_Event_IDs taken_by; // completed by this call of the chain, not merged as it ran records of its own: it models it; empty: none
    std::list<PET_Completion_Event *> events;
    Extended_Request() : request(PEAT_ERROR_INVALID_PARAM), completed(false), inactive(false) {};
};

struct Completion_Chain {
    PET_Event *locker;
    Completion_Chain() : locker(NULL) {}
    std::vector<Extended_Request> entry;
    void resize(PEAT_Num n) { entry.resize(n); }
    PEAT_Bool is_completed()
    {
        if (entry.empty())
            return false;
        for (PEAT_Num i = 0; i < entry.size(); i++) {
            if (!entry[i].completed)
                return false;
        }
        return true;
    }
    PEAT_Bool is_in_other_slot(PET_Completion_Event *event, PEAT_Num index) const
    {
        for (PEAT_Num i = 0; i < entry.size(); i++) {
            if (i != index && std::find(entry[i].events.begin(), entry[i].events.end(), event) != entry[i].events.end())
                return true;
        }
        return false;
    }
    /* the discarded calls of the chain in the order of the trace: they are in no list of events */
    std::vector<PET_Completion_Event *> get_discarded() const
    {
        std::vector<PET_Completion_Event *> calls;
        for (const Extended_Request &slot : entry) {
            for (PET_Completion_Event *call : slot.events) {
                if (call->discarded)
                    calls.push_back(call);
            }
        }
        std::sort(calls.begin(), calls.end(), [](const PET_Completion_Event *a, const PET_Completion_Event *b) { return a->ids < b->ids; });
        calls.erase(std::unique(calls.begin(), calls.end()), calls.end()); // a call is in the slot of every request it has polled: leave it once
        return calls;
    }
    PEAT_Bool is_locked()
    {
        return locker != NULL;
    }
    PET_Event *get_locker()
    {
        return locker;
    }
    void lock(PET_Event *evt) { locker = evt; }
    void unlock() { locker = NULL; }
};

struct Completion_Entry {
    PEAT_Num num_reqs;
    PEAT_Addr addr;
    //	std::list <PEAT_MPI_Request> reqs;
    Completion_Entry(PEAT_Num n, PEAT_Addr a)
    {
        num_reqs = n;
        addr = a;
    }
    PEAT_Bool operator<(const Completion_Entry &rhs) const
    {
        if (num_reqs < rhs.num_reqs) {
            return true;
        }
        if (num_reqs > rhs.num_reqs) {
            return false;
        }
        if (addr < rhs.addr) {
            return true;
        }
        if (addr > rhs.addr) {
            return false;
        }
        /*		for (std::list <PEAT_MPI_Request>::const_iterator l_it = reqs.cbegin(), r_it = rhs.reqs.cbegin(); l_it != reqs.cend(); ++l_it, ++r_it) {
                    if (*l_it < *r_it) { return true; }
                    if (*l_it > *r_it) { return false; }
                }
        */
        return false;
    }
};
struct PET_Region {
    PEAT_Time_Event o_entry, o_exit;
    PEAT_Time_Event t_entry, t_exit;
    PEAT_Time_Event e_entry, e_exit;
};
class PET_Node;
class PET_Rank
{
    PEAT_Clock tractor_overhead_time; // moving event due to removing tractor overhead
    PEAT_Clock sub_time;              // moving event due to estimation
    PEAT_Bool rank_finished;
    // PET_Event * event_being_estimated;
    Estimation_Timeline progress_engine;
    PEAT_Clock last_progress_notify;
    // maps here are only for fast access
    /* These members are moving to PET_Thread */
    std::list<PET_Event *> pairing_rank_events;
    std::vector<PET_Thread *> threads;
    std::map<PEAT_Rank, Event_Set_Stat> stats;
    std::list<PET_Event *> omp_parallel_sections;
    // std::list<PET_Event*> omp_parallel_begin_sections;
    int verbose; // if true, add algo debug output
    std::map<Completion_Entry, Completion_Chain> completion_chains;
    std::map<PEAT_MPI_Request, PET_Event *> pers_store; // persistent request -> a copy of its MPI_*_init (owned), copied again by every start
    struct Transport_Record_Cost { // of one end of a record: before its call or after it
        PEAT_Clock in;     // as traced
        PEAT_Clock cost;   // the tracer's time from there on
        PEAT_Clock before; // the sum of those before it
    };
    PEAT_Clock transport_read_till = -1; // as traced
    std::map<PEAT_Thread, std::deque<Transport_Record_Cost>> transport_costs; // in the order of their begin
    void add_transport_cost(PEAT_Thread thread, PEAT_Clock in, PEAT_Clock cost);
    PEAT_Clock without_transport_cost(PEAT_Thread thread, PEAT_Clock clk) const; // the time as traced -> without the tracer's time
    void drop_transport_costs(PEAT_Thread thread, PEAT_Clock clk);               // nothing before clk is asked for any more
    std::deque<PET_Transport_Event> transport_events; // of the trace, in the order of their begin
    static PEAT_LNum total_transport_events;
    static PEAT_LNum total_transport_events_added;
    static PEAT_LNum total_transport_events_removed;
    PET_Event *last_read_event;
    PEAT_Bool orphans_processed;
    PEAT_UID events_read; // top-level records of the trace read
    std::map<PEAT_Event_IDs, PET_Event *> events_by_ids; // every currently-live event of this rank, keyed by its full id path (any nesting depth)
    PEAT_Mutex ids_mutex; // events_by_ids: changed by the rank's reader, searched by the threads of other nodes too (binding)
    /* per thread: the sync_regions being read whose end has not been passed yet, outermost first.
       The records of the thread that begin before the end of the last one are its nested records. */
    std::map<PEAT_Thread, std::vector<PET_OMPT_Event *>> open_sync_regions;

  public:
    void register_event_by_ids(PET_Event *event)
    {
        std::unique_lock<PEAT_Mutex> guard(ids_mutex);
        events_by_ids[event->ids] = event;
    }
    void unregister_event_by_ids(PET_Event *event)
    {
        std::unique_lock<PEAT_Mutex> guard(ids_mutex);
        std::map<PEAT_Event_IDs, PET_Event *>::iterator it = events_by_ids.find(event->ids);
        if (it != events_by_ids.end() && it->second == event)
            events_by_ids.erase(it);
    }
    PET_Event *find_event_by_ids(const PEAT_Event_IDs &ids)
    {
        std::shared_lock<PEAT_Mutex> guard(ids_mutex);
        std::map<PEAT_Event_IDs, PET_Event *>::iterator it = events_by_ids.find(ids);
        return it == events_by_ids.end() ? NULL : it->second;
    }
    PET_Rank() : tractor_overhead_time(0), sub_time(0), rank_finished(false), last_progress_notify(0), last_read_event(NULL), orphans_processed(false), events_read(0)
    {
        verbose = 1;
        // threads.resize(1);
        // threads[0] = new PET_Thread(this,0);
    }
    ~PET_Rank()
    {
        for (std::vector<PET_Thread *>::iterator thread_it = threads.begin(); thread_it != threads.end(); ++thread_it) {
            delete *thread_it;
        }
        for (std::map<PEAT_MPI_Request, PET_Event *>::iterator it = pers_store.begin(); it != pers_store.end(); ++it)
            delete it->second;
        for (std::map<Completion_Entry, Completion_Chain>::iterator it = completion_chains.begin(); it != completion_chains.end(); ++it) { // completed by no call of theirs
            for (PET_Completion_Event *call : it->second.get_discarded())
                delete call;
        }
    }
    void init_threads(PEAT_Thread max_thread_id)
    {
        threads.resize(max_thread_id + 1);
        for (PEAT_Thread t = 0; t <= max_thread_id; t++) {
            threads[t] = new PET_Thread(this, t);
        }
    }
    void set_finished()
    {
        rank_finished = true;
    }

    PEAT_Bool is_finished() const
    {
        return rank_finished;
    }
    PET_Event *get_start_omp_paralel_section(PET_Event *) const;
    PET_Event *get_finish_omp_paralel_section(PET_Event *) const;
    /* These members are moving to PET_Thread */
    PEAT_Bool get_head_event(std::list<PET_Event *>::iterator &evt_it)
    {
        evt_it = pairing_rank_events.begin();
        if (evt_it != pairing_rank_events.end())
            return true;
        return false;
    }
    PEAT_Bool get_next_event(std::list<PET_Event *>::iterator &evt_it)
    {
        ++evt_it;
        if (evt_it != pairing_rank_events.end())
            return true;
        return false;
    }
    PEAT_Bool get_tail_event(std::list<PET_Event *>::reverse_iterator &evt_it)
    {
        evt_it = pairing_rank_events.rbegin();
        if (evt_it != pairing_rank_events.rend())
            return true;
        return false;
    }
    PEAT_Bool get_prev_event(std::list<PET_Event *>::reverse_iterator &evt_it)
    {
        ++evt_it;
        if (evt_it != pairing_rank_events.rend())
            return true;
        return false;
    }

    PEAT_Bool delete_event(std::list<PET_Event *>::iterator &evt_it)
    {
        evt_it = pairing_rank_events.erase(evt_it);
        if (evt_it != pairing_rank_events.end())
            return true;
        return false;
    }
    void collect_garbage();
    /* A processor that copies the data of rendezvous messages (PET_Copied_By) is busy with arrived messages until then, one after another:
       with the copies, the short messages (PET_ToR_Event::handle_arrived()), the RTS that finds it busy (an idle one handles it within the
       latency) and the news to the sender that its copy is over */
    PEAT_Clock copy_free = 0;
    std::map<std::pair<PEAT_MPI_Comm, PEAT_MPI_Tag>, PEAT_Signed_Num> schedule_transfers; // MPIC_Isend, MPIC_Irecv of a collective: started and not released yet
    PEAT_UID schedule_over_in = PEAT_INVALID_INDEX;                                      // the call whose last handled message has ended a nonblocking collective
    std::vector<PET_ToR_Event *> held_arrivals; // messages that have come and wait for a call that polls: rendezvous copies, short messages of nonblocking collectives, data to be answered (is_answered())
    std::map<std::pair<PEAT_MPI_Func_ID, PEAT_Num>, PEAT_Clock> shortest_wait; // by the function and its requests: the shortest time to the first cell
    friend PET_Core;
    PEAT_Bool add_request_to_chain(Completion_Entry &entry, PEAT_Num index, PEAT_MPI_Request req, PET_Completion_Event *event, PEAT_Bool completed, PEAT_Bool kept)
    {
        PEAT_Bool exist = completion_chains.count(entry);
        Completion_Chain &chain = completion_chains[entry];
        if (exist && index < (PEAT_Num)chain.entry.size() && chain.entry[index].completed && chain.entry[index].request == req)
            return true; // a persistent request completed earlier in this chain, passed again inactive
        if (chain.is_completed())
            pet_throw_error(event->get_core(), event, NULL, peat_format("Rank {}, record {}: all requests of this chain of MPI_Test*/MPI_Wait* calls are completed already.\n", event->rank, event->ids_str()).c_str());
        if (chain.is_locked())
            pet_throw_error(event->get_core(), event, NULL, peat_format("Rank {}, record {}: the chain of MPI_Test*/MPI_Wait* calls is being estimated already.\n", event->rank, event->ids_str()).c_str());
        if (!exist) {
            chain.resize(entry.num_reqs);
        }
        Extended_Request &e_req = chain.entry[index];
        if (exist) {
            // check it first
            if (e_req.completed == true)
                pet_throw_error(event->get_core(), event, NULL, peat_format("Rank {}, record {}: the request is completed already by an earlier call of its chain.\n", event->rank, event->ids_str()).c_str());
            if (e_req.request != req) { // handle zombie request (buffer address has been changed unexpectively)
                for (std::list<PET_Completion_Event *>::iterator evt_it = e_req.events.begin(); evt_it != e_req.events.end(); ++evt_it) {
                    if ((*evt_it)->can_be_destroyed()) {
                        if ((*evt_it)->discarded && !chain.is_in_other_slot(*evt_it, index))
                            delete *evt_it;
                    } else {
                        pet_throw_error(event->get_core(), event, NULL, peat_format("Rank {}, record {}: the array of requests has changed while earlier calls with it are not estimated.\n", event->rank, event->ids_str()).c_str());
                    }
                }
                e_req.events.clear();
            }
        }
        e_req.request = req;
        e_req.events.push_back(event);
        e_req.completed = completed;
        if (completed && kept)
            e_req.taken_by = event->ids;
        chain.entry[index] = e_req;
        if (chain.is_completed()) {
            chain.lock(event);
        }
        return true;
    }
    /* A slot of an existing chain whose request is MPI_REQUEST_NULL or 0 and that never held a live request has
       nothing to wait for: it is complete from the start. Without this the chain never completes (no triggered
       request ever names it), stays after the loop and the next loop over the same array hits a completed slot. */
    PEAT_Bool mark_inactive_slot(Completion_Entry &entry, PEAT_Num index, PEAT_MPI_Request req, PET_Completion_Event *event)
    {
        if (completion_chains.count(entry) == 0)
            return false; // no live request in this call: nothing chained
        Completion_Chain &chain = completion_chains.at(entry);
        if (chain.is_locked() || index >= chain.entry.size())
            return false;
        Extended_Request &e_req = chain.entry[index];
        if (e_req.request != PEAT_ERROR_INVALID_PARAM && !e_req.inactive)
            return false; // held a live request earlier in the loop: its own completion counts
        e_req.request = req;
        e_req.inactive = true;
        e_req.completed = true;
        if (chain.is_completed()) {
            chain.lock(event);
        }
        return true;
    }
    /* lookups only (find, not operator[]): an empty chain left behind for a call that has nothing chained (e.g. an
       MPI_Waitany whose only remaining request was already completed when posted) would make the next loop over the
       same array index its empty slot vector */
    Completion_Chain *get_chain(Completion_Entry &entry)
    {
        std::map<Completion_Entry, Completion_Chain>::iterator it = completion_chains.find(entry);
        return it == completion_chains.end() ? NULL : &it->second;
    }
    /* the call is destroyed before the chain (one that is not merged goes as soon as it is written) */
    void leave_chain(const Completion_Entry &entry, PET_Completion_Event *event)
    {
        std::map<Completion_Entry, Completion_Chain>::iterator it = completion_chains.find(entry);
        if (it == completion_chains.end())
            return;
        for (Extended_Request &slot : it->second.entry)
            slot.events.remove(event);
    }
    PET_Event *get_lock(Completion_Entry &entry)
    {
        Completion_Chain *chain = get_chain(entry);
        return chain ? chain->get_locker() : NULL;
    }

    void check_and_allocate_threads(PEAT_Thread max_thread_id)
    {
        if (threads.empty())
            init_threads(max_thread_id);
    }

    void remove_pre_entry(PET_Event *event)
    {
        if (is_pairing_event(event)) {
            for (std::list<PET_Event *>::iterator event_it = pairing_rank_events.begin(); event_it != pairing_rank_events.end(); ++event_it) {
                if (event == *event_it) {
                    pairing_rank_events.erase(event_it);
                    break;
                }
            }
        }
    };

    static PEAT_Bool is_pairing_event(PET_Event *event)
    {
        PET_Event_Type t = event->get_event_type();
        if (t == PET_EVENT_TYPE_TOR || t == PET_EVENT_TYPE_TAR)
            return true;
        // nonblocking collectives / communicator creation are completed by MPI_Wait & co, so requests must find them
        if ((t == PET_EVENT_TYPE_COLLECTIVE || t == PET_EVENT_TYPE_COMM) && event->get_mpi_request() != 0)
            return true;
        return false;
    }
    void insert_pre_entry(PET_Event *event)
    {
        if (is_pairing_event(event)) {
            pairing_rank_events.push_back(event);
        }
    }
    /*
    PEAT_Bool delete_request_from_chain(PEAT_Rank rank, Completion_Entry& entry, PEAT_Num index, PEAT_MPI_Request req, PET_Completion_Event *event)
    {
        PEAT_Bool exist = completion_chains[rank].count(entry);
        if (!exist) return true;
        Completion_Chain& chain = completion_chains[rank].at(entry);
        Extended_Request& e_req = chain.entry[index];
        assert(e_req.completed);
        for (std::list <PET_Completion_Event*>::iterator event_it=e_req.events.begin(); event_it != e_req.events.end(); ++event_it) {
            if (*event_it == event) {
                e_req.events.erase(event_it);
            }
        }
        if (e_req.events.empty()) e_req.deleted = true;
        PEAT_Num num_remained=entry.num_reqs;
        for (PEAT_Num i = 0; i < entry.num_reqs; i++) {
            num_remained -= (PEAT_Num) chain.entry[i].deleted;
        }
        if (num_remained == 0) completion_chains[rank].erase(entry);
        return true;
    }*/
    /* An open chain, not the own one of the call, that waits for a request the call completes: it leaves the store for chain. false: none */
    PEAT_Bool take_open_chain(PET_Completion_Event &event, const Completion_Chain *own, Completion_Chain &chain)
    {
        for (std::map<Completion_Entry, Completion_Chain>::iterator it = completion_chains.begin(); it != completion_chains.end(); ++it) {
            if (it->second.is_locked() || &it->second == own)
                continue;
            for (const Extended_Request &slot : it->second.entry) {
                if (!slot.completed && event.find_triggered_request(slot.request) != NULL) {
                    chain = it->second;
                    completion_chains.erase(it);
                    return true;
                }
            }
        }
        return false;
    }
    PEAT_Bool destroy_chain(Completion_Entry &entry, PET_Completion_Event *event)
    {
        PEAT_Bool exist = completion_chains.count(entry);
        if (!exist)
            return true;
        completion_chains.erase(entry);
        return true;
    }
    PEAT_Bool add_persistent_request(PEAT_MPI_Request request, PET_Event *init) // takes ownership
    {
        if (pers_store.count(request) > 0)
            pet_throw_error(init->get_core(), init, NULL, peat_format("Rank {}, record {}: persistent request {:x} exists already.\n", init->rank, init->ids_str(), request).c_str());
        pers_store.emplace(request, init);
        return true;
    };
    PEAT_Bool remove_persistent_request(PEAT_MPI_Request request)
    {
        std::map<PEAT_MPI_Request, PET_Event *>::iterator it = pers_store.find(request);
        if (it == pers_store.end())
            return false;
        delete it->second;
        pers_store.erase(it);
        return true;
    };
    PET_Event *find_event_by_pers_request(PEAT_MPI_Request request)
    {
        std::map<PEAT_MPI_Request, PET_Event *>::iterator it = pers_store.find(request);
        return it == pers_store.end() ? NULL : it->second;
    }
    PET_Event *find_event_by_id(PEAT_UID uidx)
    {
        std::list<PET_Event *>::iterator event_it;
        PEAT_Bool r = get_head_event(event_it);
        // try to search in active events first
        while (r) {
            PET_Event *event = *event_it;
            if (event->ids[0] == uidx) {
                return event;
            }
            r = get_next_event(event_it);
        };
        return NULL;
    }
    // the partitioned send started on req last before the record before (driven by its start or taken over by its completion)
    PET_ToR_Event *find_started_partitioned_send(PEAT_MPI_Request req, PEAT_UID before);
    PET_Event *find_event_by_request(PEAT_MPI_Request request)
    {
        return find_event_by_request(request, [](PET_Event *) { return true; });
    }
    // the newest operation on the request that accept() takes: a handle may be live in several threads at once (MPICH
    // gives each thread its own request pool), the caller tells them apart
    template <typename P> PET_Event *find_event_by_request(PEAT_MPI_Request request, P accept)
    {
        std::list<PET_Event *>::reverse_iterator event_it;
        PEAT_Bool r = get_tail_event(event_it);
        // skip persistent event
        while (r) {
            PET_Event *event = *event_it;
            PET_Event *evt = event->query_request(request);
            if (evt && !evt->is_persistent_init() && accept(evt))
                return evt;
            r = get_prev_event(event_it);
        };
        // colt records issued from progress inside a blocking call (e.g. MPI_Barrier) are not reachable through the
        // pairing list: scan every active call of the rank, query_request() descends into nested records
        for (std::vector<PET_Thread *>::reverse_iterator thread_it = threads.rbegin(); thread_it != threads.rend(); ++thread_it) {
            for (std::list<PET_Event *>::reverse_iterator evt_it = (*thread_it)->active_events.rbegin(); evt_it != (*thread_it)->active_events.rend(); ++evt_it) {
                PET_Event *evt = (*evt_it)->query_request(request);
                if (evt && !evt->is_persistent_init() && accept(evt))
                    return evt;
            }
        }
        return NULL;
    }
    void register_parallel_region(PET_Event *event);
    std::map<PEAT_Signed_Num, std::list<PET_Region>> parallel_regions;
    PEAT_Bool insert_transport_event(PET_Transport_Event &event);
    PEAT_Bool remove_transport_events(PEAT_Clock clk);
    std::deque<PET_Transport_Event>::iterator first_transport_event(PEAT_Clock clk); // no record before it reaches clk
    PEAT_Num check_for_outstanding_progress_messages(PEAT_Clock clk)
    {
        PEAT_Num event_processed = 0;
        for (std::vector<PET_Thread *>::iterator thread_it = threads.begin(); thread_it != threads.end(); ++thread_it) {
            if ((*thread_it)->event_being_estimated) {
                event_processed += (*thread_it)->event_being_estimated->check_for_outstanding_progress_messages(clk);
            }
        }
        return event_processed;
    }

#if 0
	PET_Event* get_currently_estimating_event()
	{
		if ( event_being_estimated ) {
			return event_being_estimated->get_estimated_event();
		} else {
			return NULL;
		}
	}
#endif
    friend PET_Node;
    friend PET_Thread;
    friend PET_Event;
};

#endif //__PET_RANK_H__
