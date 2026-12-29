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

#include "requests.h"
#include "utils.h"
#include <assert.h>
#include <stdexcept>
#include "comm.h"
#include "osc.h"
#include "mat_locks.h"

Requests::Requests(int s,
#ifdef PEAT_MPI
				 std::list<PEAT_Event_Delivery> *ad, const std::vector<PEAT_Rank> &wR, const std::vector<PEAT_Rank> &mRs, const MPI_Comm mat_cc, const PEAT_Rank m_r,
#endif
				 int v) : skip_locals(s), verbose(v)
#ifdef PEAT_MPI
						  ,
						  active_deliveries(ad), mat_compute_comm(mat_cc), whole_ranks(wR), my_ranks(mRs), my_rank(m_r)
#endif

{
	comm_store = NULL;
	ptp = NULL;
	req_store = NULL;
	p2p_func_store = NULL;
	osc_func_store = NULL;
	coll_func_store = NULL;
	comm_func_store = NULL;
}

void Requests::initialize(PTP *p, Communicators *c, Request_Store *r, P2PAL *pp, Comm* cc, OSC* o, Collectives *cl, File_Storage_GZ *MPI, File_Storage_GZ *bind)
{
	comm_store = c;
	ptp = p;
	req_store = r;
	p2p_func_store = pp;
	osc_func_store = o;
	coll_func_store = cl;
    comm_func_store = cc;
	Outputs::initialize(MPI, bind);
}

PEAT_Bool Requests::discard_P2P_event(const PEAT_Rank rank, const PEAT_MPI_Request request, PEAT_Bool is_remote)
{
    // cerr << "DBG1 " << event << "\n";
    // pull requests from all available queues: message_queues[SENDQ],message_queues[RECVQ]
    if (request == comm_store->get_MPI_REQUEST_NULL()) {
        peat_print(stderr, "Null request detected. Rank: {}. Skipped.\n", rank);
        return false;
    }
    MAT_Request_Store_Record dummy;
    dummy.record = NULL;
    const PEAT_Bool removed = req_store->remove_request(rank, request, REQUEST_TYPE_USER_P2P, &dummy);
    if (removed && dummy.record && dummy.record->record_type() == 1) {
        MAT_P2P_Record *record = static_cast<MAT_P2P_Record *>(dummy.record);
        if (!p2p_func_store->withdraw_request(rank, record, is_remote)) // cancelled and freed: taken as cancelled successfully
            p2p_func_store->drop_wildcard_barrier(rank, record); // a wildcard receive that will never resolve
    }
    return removed;
}

PEAT_Bool Requests::discard_collective_event(const PEAT_Rank rank, const PEAT_MPI_Request request, PEAT_Bool /*is_remote*/)
{
    if (request == comm_store->get_MPI_REQUEST_NULL()) {
        peat_print(stderr, "Null request detected. Rank: {}. Skipped.\n", rank);
        return false;
    }
    Collectives::collective_list::iterator coll;
    MAT_Request_Store_Record dummy;
    return req_store->remove_request(rank, request, REQUEST_TYPE_USER_COLLECTIVE, &dummy);
}
Request_Store_Record_Type  Requests::select_event(PEAT_Rank rank, const PEAT_MPI_Request request, PEAT_Bool  is_internal, PEAT_Bool /*is_remote*/)
{
    MAT_Request_Store_Record ret_it;
    if(req_store->find_request(rank, request, is_internal?REQUEST_TYPE_INTERNAL:REQUEST_TYPE_ANY_NOT_PERSISTENT, &ret_it, false)) {
        return ret_it.request_type;
    }
    return REQUEST_TYPE_NULL;
}

PEAT_Bool Requests::parse_P2P_completion_phase(const PEAT_Rank rank, const Request_Store_Record_Type type, 
                                         PEAT_MPI_Request request,
                                         const PEAT_MPI_Tag tag,
                                         const PEAT_Rank source,
                                         const PEAT_Message_Size size,
                                         const Phase& phase,
                                         const std::shared_ptr<PEAT_Late_Call> &wait,
                                         PEAT_Bool is_remote)
{
    // cerr << "DBG1 " << event << "\n";
    // pull requests from all available queues: message_queues[SENDQ],message_queues[RECVQ]
    if (request == comm_store->get_MPI_REQUEST_NULL()) {
        peat_print(stderr, "Null request detected. Rank: {}. Skipped.\n", rank);
        return false;
    }
    if (request > 0) {
        p2p_func_store->update_request(rank, type, tag, source, size, request, phase, wait, is_remote);
        return true;
    }

    return false;
}
PEAT_Bool Requests::parse_comm_completion_phase(const PEAT_Rank rank, const PEAT_MPI_Request request, const Phase& phase,PEAT_Bool is_remote)
{
    // cerr << "DBG1 " << event << "\n";
    // pull requests from all available queues: message_queues[SENDQ],message_queues[RECVQ]
    if(request == comm_store->get_MPI_REQUEST_NULL()) {
        peat_print(stderr, "Null request detected. Rank: {}. Skipped.\n", rank);
        return false;
    }
    if(request > 0) {
        MAT_STORE_GUARD(); // the collective/comm/osc stores are shared by all threads
        comm_func_store->update_request(rank, request, phase, is_remote);
        return true;
    }
    return false;
}

PEAT_Bool Requests::parse_osc_completion_phase(const PEAT_Rank rank, const PEAT_MPI_Request request, const Phase& phase, PEAT_Bool is_remote)
{
    // cerr << "DBG1 " << event << "\n";
    // pull requests from all available queues: message_queues[SENDQ],message_queues[RECVQ]
    if(request == comm_store->get_MPI_REQUEST_NULL()) {
        peat_print(stderr, "Null request detected. Rank: {}. Skipped.\n", rank);
        return false;
    }
    if(request > 0) {
        MAT_STORE_GUARD(); // the collective/comm/osc stores are shared by all threads
        osc_func_store->update_request(rank, request, phase, is_remote);
        return true;
    }
    return false;
}

PEAT_Bool Requests::parse_collective_completion_phase(const PEAT_Rank rank, const PEAT_MPI_Request request, const Phase &phase, const std::shared_ptr<PEAT_Late_Call> &wait, PEAT_Bool is_fio, PEAT_Bool is_remote)
{
    if (request == comm_store->get_MPI_REQUEST_NULL()) {
        peat_print(stderr, "Null request detected. Rank: {}. Skipped.\n", rank);
        return false;
    }
    MAT_Request_Store_Record ret_it;
    if(req_store->find_request(rank, request, is_fio? REQUEST_TYPE_USER_FIO : REQUEST_TYPE_USER_COLLECTIVE, &ret_it, true)) {
        if(is_fio){
            print_req_bind(rank, request, ret_it.record->get_ph(), phase, is_remote);
        } else {
            MAT_Collectives_Record* coll = static_cast<MAT_Collectives_Record*>(ret_it.record);
            MAT_STORE_GUARD(); // the collective/comm/osc stores are shared by all threads
            coll_func_store->update_request(rank, request, phase, coll->coll_event, wait, is_remote);
        }
        return true;
    }
    return false;
}
#if defined(_WIN32) && defined(_DEBUG) && defined(PEAT_MPI)
void WaitForDebugger() 
{
    if(!IsDebuggerPresent())
        MessageBoxA(nullptr, "Connect Debugger and press OK", "Debug", MB_OK);
    if(IsDebuggerPresent())
        __debugbreak();
}
#endif

PEAT_Bool Requests::remove_pers_req(const PEAT_Rank rank, const PEAT_MPI_Request request, MAT_Request_Store_Record* ret_it)
{

#ifdef PEAT_MPI
    PEAT_Bool req_found = req_store->find_thrown_away_request(qt_pers_thrown, rank, request, true);
    if(req_found) {
        return false;
    }
#endif
    return req_store->remove_request(rank, request, REQUEST_TYPE_PERSISTENT, ret_it);
}
/* Whether request currently belongs to a persistent request of rank: stored here, sent to the pmat rank matching it
   (local side only) or thrown away (persistent request on MPI_PROC_NULL). */
PEAT_Bool Requests::is_persistent_request(const PEAT_Rank rank, const PEAT_MPI_Request request, PEAT_Bool is_remote)
{
    MAT_Request_Store_Record rec;
    if (req_store->find_request(rank, request, REQUEST_TYPE_PERSISTENT, &rec, false)) {
        return true;
    }
#ifdef PEAT_MPI
    if (!is_remote && req_store->flown_away_pers_requests.count(rank) && req_store->flown_away_pers_requests.at(rank).count(request)) {
        return true;
    }
    if (req_store->find_thrown_away_request(qt_pers_thrown, rank, request, false)) {
        return true;
    }
#else
    (void)is_remote;
#endif
    return false;
}

void Requests::parse_cn(const PEAT_Rank rank, Tractor_Event &event, PEAT_Bool is_remote)
{
    // cerr << "DBG1 " << event << "\n";
    assert(ptp);
    assert(comm_store);
    ptp->add_rank_MPI(rank, event.tsc_time.func.out - event.tsc_time.func.in);
    PEAT_Bool is_internal = global_func_id.check_property(event.func_id,PEAT_PROP_MPI_INTERNAL)? true : false;
    /*    vector<PEAT_MPI_Request> extra_info=event.requests;
    vector<PEAT_MPI_Request> built_requests;
    vector<PEAT_MPI_Tag> tags;
    vector<PEAT_Rank> sources;*/

    Phase ph_cn(event);
    if (!is_remote) {
        print_req_out(event);
    }
    if (event.func_id == MPI_PREADY_ID || event.func_id == MPI_PREADY_LIST_ID || event.func_id == MPI_PREADY_RANGE_ID || event.func_id == MPI_PARRIVED_ID) {
		//skip these starting events. They are not needed for request tracking. We will track only completion events.
        return;
	}
    // Open MPI frees its persistent internal requests (a persistent collective's or a collective's schedule) with
    // ompi_coll_p2p_free: for those it ends the request like MPI_Request_free - otherwise the handle, soon reused by
    // the next collective's requests, would keep pointing at the freed one. Of any other request it is a completion.
    const PEAT_Bool frees_persistent = event.func_id == MPI_REQUEST_FREE_ID ||
        (event.func_id == OMPI_COLL_P2P_FREE_ID && !event.requests.empty() && is_persistent_request(rank, event.requests.at(0), is_remote));
        // build list of completed requests
    if (frees_persistent || event.func_id == MPI_CANCEL_ID) { // mpi_request_free
#ifdef PEAT_MPI
        if (!is_remote) {
            if(frees_persistent) {
                if(!req_store->flown_away_pers_requests.empty()) {
                    if(req_store->flown_away_pers_requests.count(rank)) {
                        std::map<PEAT_MPI_Request, MAT_Request_Record>::iterator req_it = req_store->flown_away_pers_requests.at(rank).find(event.requests.at(0));
                        if(req_it != req_store->flown_away_pers_requests.at(rank).end()) {
                            send_cn(event, req_it->second.peer);
                            req_store->flown_away_pers_requests.at(rank).erase(req_it);
                            return;
                        }
                    }
                }
            }
            if(!req_store->flown_away_user_requests.empty()) {
                if(req_store->flown_away_user_requests.count(rank)) {
                    std::map<PEAT_MPI_Request, std::list<MAT_Request_Record>>::iterator it = req_store->flown_away_user_requests.at(rank).find(event.requests.at(0));
                    if(it != req_store->flown_away_user_requests.at(rank).end()) {
                        if(!it->second.empty()) {
                            MAT_Request_Record req = it->second.front();
                            send_cn(event, req.peer);
                            if (event.func_id != MPI_CANCEL_ID) // the completion of a cancelled request has to follow it
                                it->second.pop_front();
                            return;
                        }
                    }
                }
            }
        }
#endif
        if(frees_persistent) {
            MAT_Request_Store_Record resp;
            PEAT_Bool found = remove_pers_req(rank, event.requests.at(0), &resp);
            if(found) {
                print_req_bind(rank, event.requests.at(0), resp.record->get_ph(), event, is_remote);
                delete resp.record;
            }
            // freeing an active request (a nonblocking one, or a started persistent one) releases its handle at once:
            // the MPI may hand it out again right away (Intel MPI does), and no completion of it will follow - drop it
            // from the store, or that stale entry would take the next completion of the reused handle. Only the
            // request goes; the operation itself is still matched with its peer.
            if (event.func_id == MPI_REQUEST_FREE_ID) {
                discard_P2P_event(rank, event.requests.at(0), is_remote);
                discard_collective_event(rank, event.requests.at(0), is_remote);
            }
        } else { // the request is still to be completed or freed
            p2p_func_store->cancel_request(rank, event.requests.at(0), ph_cn);
        }
        return;
    }
    if (global_func_id.check_property(event.func_id, PEAT_PROP_PERSISTENT_REQUEST_START)) { // start,startall
#ifdef PEAT_MPI
        if (!is_remote) {
            for (std::vector<PEAT_MPI_Request>::iterator it = event.requests.begin(); it != event.requests.end(); ++it) {
                if (!req_store->flown_away_pers_requests.empty()) {
                    if (req_store->flown_away_pers_requests.count(rank)) {
                        std::map<PEAT_MPI_Request, MAT_Request_Record>::iterator req_it = req_store->flown_away_pers_requests.at(rank).find(*it);
                        if (req_it != req_store->flown_away_pers_requests.at(rank).end()) {
                            Tractor_Event tmp_evt = event;
                            tmp_evt.statuses.clear();
                            tmp_evt.requests.clear();
                            tmp_evt.addrs.clear();
                            tmp_evt.buffers.clear();
                            tmp_evt.Requests.triggered_request_num = tmp_evt.Requests.input_request_num = 1;
                            tmp_evt.requests.push_back(*it);
                            // the started request's completion is forwarded from the list its completion looks in:
                            // an internal one's (Open MPI's persistent internal p2p) from the internal requests - left
                            // in the user list it would never be taken out, and a later request reusing the handle
                            // (whose free/completion falls back to that list) would be sent to this peer
                            if (is_internal) {
                                req_store->flown_away_internal_requests[rank][*it] = req_it->second;
                            } else {
                                req_store->flown_away_user_requests[rank][*it].push_back(req_it->second);
                            }
                            send_cn(tmp_evt, req_it->second.peer);
                            *it = comm_store->get_MPI_REQUEST_NULL(); // make it invalid
                        }
                    }
                }
            }
        }
        for (std::vector<PEAT_MPI_Request>::const_iterator it = event.requests.begin(); it != event.requests.end(); ++it) {
            if (*it != comm_store->get_MPI_REQUEST_NULL() && req_store->thrown_away_pers_requests[rank].find(*it) == req_store->thrown_away_pers_requests[rank].end()) { // only handle active requests
                MAT_Request_Store_Record ret_it;
                if(req_store->find_request(rank, *it, REQUEST_TYPE_PERSISTENT, &ret_it, false)) {
                    if(ret_it.record->record_type() == 1) {
                        parse_P2P_start_phase(rank, ph_cn, *it, &ret_it, event.PControl.ctl, is_remote);
                    }
                    if(ret_it.record->record_type() == 2) {
                        parse_collective_start_phase(rank, ph_cn, *it, &ret_it, event.PControl.ctl, is_remote);
                    }

                }
            } else {
                if (*it != comm_store->get_MPI_REQUEST_NULL()) { // only handle active requests
                    peat_print(stderr, "Invalid persistent request {:x} detected.Rank: {}. ids: {} Remote: {}.Skipped.\n", (unsigned long long)*it, rank, peat_ids_string(event.ids), (int)is_remote);
                    req_store->thrown_away_requests[rank].insert(*it); // for later mpi_test/wait
                }
            }
        }

#else
        for(std::vector<PEAT_MPI_Request>::const_iterator it = event.requests.begin(); it != event.requests.end(); ++it) {
            MAT_Request_Store_Record ret_it;
            if(req_store->find_request(rank, *it, REQUEST_TYPE_PERSISTENT, &ret_it, false)) {
                if(ret_it.record->record_type() == 1) {
                    parse_P2P_start_phase(rank, ph_cn, *it, &ret_it, event.PControl.ctl, is_remote);
                }
                if(ret_it.record->record_type() == 2) {
                    parse_collective_start_phase(rank, ph_cn, *it, &ret_it, event.PControl.ctl, is_remote);
                }

            }
        }
#endif
        return;
    }
    // special cases handled above. Now ordinal ones (wait/test)
    // the operations the call completes share it. A part of a call pmat has split does not tell which of them was the last
    std::shared_ptr<PEAT_Late_Call> wait;
    if (!event.Requests.is_part)
        wait = std::make_shared<PEAT_Late_Call>(rank, event.PControl.ctl, peat_ids_nested(ph_cn.ids), ph_cn.tsc_time.mpi);
    for (PEAT_Signed_Num i = 0; i < event.Requests.triggered_request_num; ++i) {
        // pull requests from all available queues: message_queues[SENDQ],message_queues[RECVQ]
        PEAT_MPI_Request request = event.requests.at(event.statuses.at(i).index);
        const PEAT_MPI_Tag tag = event.statuses.at(i).tag;
        const PEAT_Rank source = event.statuses.at(i).src;
        const PEAT_Message_Size size = event.statuses.at(i).bytes;
        if (request == comm_store->get_MPI_REQUEST_NULL()) {
            peat_print(stderr, "Null request detected. Rank: {}. Skipped.\n", rank);
            continue;
        }
#ifdef PEAT_MPI
        std::set<PEAT_MPI_Request>::iterator thrown_it = req_store->thrown_away_requests[rank].find(request);
        if (thrown_it != req_store->thrown_away_requests[rank].end()) {
            peat_print(stderr, "Invalid request {:x} detected. Rank: {}. ids: {} Remote: {}\n", (unsigned long long)request, rank, peat_ids_string(event.ids), (int)is_remote);
            req_store->thrown_away_requests[rank].erase(thrown_it);
            continue;
        }
        if (!is_remote) {
            if(is_internal) {
                if((!req_store->flown_away_internal_requests.empty()) && request != comm_store->get_MPI_REQUEST_NULL()) {
                    if(req_store->flown_away_internal_requests.count(rank)) {
                        std::map<PEAT_MPI_Request, MAT_Request_Record>::iterator it = req_store->flown_away_internal_requests.at(rank).find(request);
                        if(it != req_store->flown_away_internal_requests.at(rank).end()) {
                            Tractor_Event tmp_evt = event;
                            tmp_evt.statuses.clear();
                            tmp_evt.requests.clear();
                            tmp_evt.addrs.clear();
                            tmp_evt.buffers.clear();
                            tmp_evt.Requests.triggered_request_num = tmp_evt.Requests.input_request_num = 1;
                            tmp_evt.Requests.is_part = event.Requests.triggered_request_num > 1;
                            tmp_evt.requests.push_back(request);
                            PEAT_MPI_R4Status s = event.statuses.at(i);
                            s.index = 0;
                            tmp_evt.statuses.push_back(s);
                            send_cn(tmp_evt, it->second.peer);
                            req_store->flown_away_internal_requests.at(rank).erase(it);
                            request = comm_store->get_MPI_REQUEST_NULL();
                        }
                    }
                }
            } else {
                if((!req_store->flown_away_user_requests.empty()) && request != comm_store->get_MPI_REQUEST_NULL()) {
                    if(req_store->flown_away_user_requests.count(rank)) {
                        std::map<PEAT_MPI_Request, std::list<MAT_Request_Record>>::iterator it = req_store->flown_away_user_requests.at(rank).find(request);
                        if(it != req_store->flown_away_user_requests.at(rank).end()) {
                            if(!it->second.empty()) {
                                Tractor_Event tmp_evt = event;
                                tmp_evt.statuses.clear();
                                tmp_evt.requests.clear();
                                tmp_evt.addrs.clear();
                                tmp_evt.buffers.clear();
                                tmp_evt.Requests.triggered_request_num = tmp_evt.Requests.input_request_num = 1;
                                tmp_evt.Requests.is_part = event.Requests.triggered_request_num > 1;
                                tmp_evt.requests.push_back(request);
                                PEAT_MPI_R4Status s = event.statuses.at(i);
                                s.index = 0;
                                tmp_evt.statuses.push_back(s);
                                MAT_Request_Record rec = it->second.front();
                                send_cn(tmp_evt, rec.peer);
                                it->second.pop_front();
                                if (it->second.empty()) {
                                    req_store->flown_away_user_requests.at(rank).erase(it);
								}
                                request = comm_store->get_MPI_REQUEST_NULL();
                            }
                        }
                    }
                }
            }

        }
#endif
        if (request != comm_store->get_MPI_REQUEST_NULL() && request != 0) { //ignore MPI_REQUEST_NULL and lightweight requests 
            switch (select_event(rank, request, is_internal, is_remote)) {
            case REQUEST_TYPE_USER_P2P:
                parse_P2P_completion_phase(rank, REQUEST_TYPE_USER_P2P, request, tag, source, size, ph_cn, wait, is_remote);
                break;
            case REQUEST_TYPE_USER_COMM:
                parse_comm_completion_phase(rank, request, ph_cn, is_remote);
                break;
            case REQUEST_TYPE_USER_OSC:
                parse_osc_completion_phase(rank, request, ph_cn, is_remote);
                break;
            case REQUEST_TYPE_INTERNAL:
                parse_P2P_completion_phase(rank, REQUEST_TYPE_INTERNAL,  request, tag, source, size, ph_cn, wait, is_remote);
                break;
            case REQUEST_TYPE_USER_COLLECTIVE:
                parse_collective_completion_phase(rank, request, ph_cn, wait, false, is_remote);
                break;
            case REQUEST_TYPE_USER_FIO:
                parse_collective_completion_phase(rank, request, ph_cn, wait, true, is_remote);
                break;
            default:
                // MPID_Request_Release of a request mat doesn't hold: the user's own request released after the user
                // already completed it, a message handle of MPI_Mprobe/Improbe (a request object in MPICH), or an
                // internal request whose creation isn't traced - nothing to bind, and not lost
                if (event.func_id == MPID_REQUEST_RELEASE_ID)
                    break;
                if (!(tag == comm_store->get_MPI_ANY_TAG() && source == comm_store->get_MPI_ANY_SOURCE()) && request != 0 ) {
#ifndef PEAT_MPI
                    PEAT_Rank my_rank = 0;
#endif
                    peat_print(stderr, "Rank {}. Request {:x} is 'lost'. Rank: {}. ids: {} Remote: {} Internal: {} Skipped.\n", my_rank, (unsigned long long)request, rank, peat_ids_string(event.ids), (int)is_remote, (int)is_internal);
                    //assert(0);
                    // PEAT_Bool found_one_p2_p = parse_P2P_completion_phase(rank, ph_cn, request, tag, source, size, record.pc_level, qn_start, qn_stop, is_remote);
                }
                break;
            }
        }
    }
    /*if(!found_one) {
        p2p_func_store->print_local(record); //print "local" record
    }*/
    return;
}
/* Bind record type of a request binding: phase is the call that created the request, bind the one that completed,
   started or destroyed it. Shared by the local and the remote (pmat) path, which must write the same records. */
static int req_bind_tag(const Phase &phase, const Phase &bind)
{
    if (bind.func_id == MPI_REQUEST_FREE_ID) { // a cancelled request is still completed (or started again): not an end
        return PEAT_RT_Bind_Destroying;
    }
    // Open MPI's internal free ends a persistent request (see parse_cn); of other requests it is a completion
    if (bind.func_id == OMPI_COLL_P2P_FREE_ID && global_func_id.check_property(phase.func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT)) {
        return PEAT_RT_Bind_Destroying;
    }
    if (global_func_id.check_property(phase.func_id, PEAT_PROP_PERSISTENT_REQUEST_INIT)) {
        return PEAT_RT_Bind_Initiation;
    }
    return PEAT_RT_Bind_Completion;
}

void Requests::print_req_bind(PEAT_Rank rank, PEAT_MPI_Request /*req*/, const Phase &phase, const Phase &bind, PEAT_Bool is_remote)
{
    if (is_remote) {
#ifdef PEAT_MPI // in case of serial is_remote is always false
        const std::string line = peat_format("{}:{}:{}:{}:{}\n", req_bind_tag(phase, bind),
                                             global_func_id.name_by_idx(phase.func_id),
                                             peat_bind_ids_string(phase.ids, phase.init_ids),
                                             global_func_id.name_by_idx(bind.func_id),
                                             peat_bind_ids_string(bind.ids, bind.init_ids));
        const PEAT_Signed_Num size = (PEAT_Signed_Num)line.size() + 5;
        char *tbuf = (char *)peat_malloc_aligned(size);
        int *rnk = (int *)tbuf;
        *rnk = rank; // TODO need real rank
        strcpy(&tbuf[4], line.c_str());
        PEAT_Rank mat_peer = whole_ranks[rank];
        PEAT_Event_Delivery delivery;
        delivery.buffer = tbuf;
        delivery.receiver = mat_peer;
        delivery.func = phase.func_id;
        MPI_Isend(delivery.buffer, size, MPI_CHAR, mat_peer, TRACTOR_REQ_PRINT_STRING_TAG, mat_compute_comm, &delivery.request);
        active_deliveries->push_back(delivery);
#endif
    } else {
        // gzFile Bind = output_bind->get_file_ptr(rank);

        const int tag = req_bind_tag(phase, bind);
        output_bind->printf(rank, "%d:%s:%s:%s:%s\n", tag,
                            global_func_id.name_by_idx(phase.func_id),
                            peat_bind_ids_string(phase.ids, phase.init_ids).c_str(),
                            global_func_id.name_by_idx(bind.func_id),
                            peat_bind_ids_string(bind.ids, bind.init_ids).c_str());
        PEAT_OMP_PRAGMA(omp atomic)
        p2p_func_store->messages_bound[rank]++;
    }
}

void Requests::print_req_bind(PEAT_Rank rank, const Collective_Entry &coll, const Phase &phase, PEAT_Bool is_remote)
{
    if (is_remote) {
#ifdef PEAT_MPI // in case of serial is_remote is always false
        const std::string line = peat_format("{}:{}:{}:{}:{}\n", (int)PEAT_RT_Bind_Completion,
                                             global_func_id.name_by_idx(coll.func_id),
                                             peat_bind_ids_string(coll.coll_events_list.at(rank)->ph.ids, coll.coll_events_list.at(rank)->ph.init_ids),
                                             global_func_id.name_by_idx(phase.func_id),
                                             peat_bind_ids_string(phase.ids, phase.init_ids));
        const PEAT_Signed_Num size = (PEAT_Signed_Num)line.size() + 5;
        char *tbuf = (char *)peat_malloc_aligned(size);
        int *rnk = (int *)tbuf;
        *rnk = rank; // TODO need real rank
        strcpy(&tbuf[4], line.c_str());
        PEAT_Rank mat_peer = whole_ranks[rank];
        PEAT_Event_Delivery delivery;
        delivery.buffer = tbuf;
        delivery.receiver = mat_peer;
        delivery.func = coll.func_id;
        MPI_Isend(delivery.buffer, size, MPI_CHAR, mat_peer, TRACTOR_REQ_PRINT_STRING_TAG, mat_compute_comm, &delivery.request);
        active_deliveries->push_back(delivery);
#endif
    } else {
        output_bind->printf(rank, "%d:%s:%s:%s:%s\n", PEAT_RT_Bind_Completion,
                            global_func_id.name_by_idx(coll.func_id),
                            peat_bind_ids_string(coll.coll_events_list.at(rank)->ph.ids, coll.coll_events_list.at(rank)->ph.init_ids).c_str(),
                            global_func_id.name_by_idx(phase.func_id),
                            peat_bind_ids_string(phase.ids, phase.init_ids).c_str());
        PEAT_OMP_PRAGMA(omp atomic)
        p2p_func_store->messages_bound[rank]++;
    }
}

void Requests::print_req_out(const Tractor_Event &event)
{
    if (event.Requests.flag == 0 && skip_locals)
        return; // skip missed Tests
#ifdef MAT_PROCESS_MPI_OUTPUT
    output_MPI->printf(event.rank, "%s:%d:%d:%d", global_func_id.name_by_idx(event.func_id),
                       event.Requests.input_request_num,
                       event.Requests.triggered_request_num,
                       event.Requests.flag);
    output_MPI->printf(event.rank, ":%llx", (long long)(intptr_t)event.Requests.buf);
    for (int i = 0; i < event.Requests.input_request_num; i++) {
        output_MPI->printf(event.rank, ":%llx", event.requests[i]);
    }
    // 4 - tuples(index, tag, source, bytes)
    for (int i = 0; i < static_cast<int>(event.Requests.triggered_request_num); i++) {
        output_MPI->printf(event.rank, ":%d:%d:%d:%lld", event.statuses[i].index, event.statuses[i].tag, event.statuses[i].src, event.statuses[i].bytes);
    }
    output_MPI->printf(event.rank, "\n");
    event.write_trace_line(output_MPI);
#endif
}

void Requests::parse_P2P_start_phase(const PEAT_Rank rank, const Phase& phase, const PEAT_MPI_Request request, MAT_Request_Store_Record* rec, const int pc_level,  PEAT_Bool is_remote)
{
    MAT_P2P_Record* req=static_cast<MAT_P2P_Record*> (rec->record);

    MAT_P2P_Record* record = new MAT_P2P_Record(*req);
    print_req_bind(rank, request, record->get_ph(), phase, is_remote);
    PEAT_MPI_Func_ID init_func_id = record->get_ph().func_id;   
    record->ph = phase;
    record->ph.init_ids = req->ph.ids;
    record->pc_level = pc_level;
    p2p_func_store->add_pers_req_start(rank, init_func_id, record);
}

void Requests::parse_collective_start_phase(const PEAT_Rank rank, const Phase& phase, const PEAT_MPI_Request request, MAT_Request_Store_Record* rec, const int pc_level, PEAT_Bool is_remote)
{
    MAT_Collectives_Record* req = static_cast<MAT_Collectives_Record*> (rec->record);

    MAT_Collectives_Record* record = new MAT_Collectives_Record(*req);
    print_req_bind(rank, request, record->get_ph(), phase, is_remote);
    record->coll_event->ph = phase;
    record->coll_event->ph.init_ids = req->coll_event->ph.ids;
    record->pc_level = pc_level;
    /*
    MAT_Request_Store_Record srec;
    srec.record = record;
    srec.request_type = REQUEST_TYPE_USER_COLLECTIVE;
    req_store->add_request(rank, request, &srec);*/
    MAT_STORE_GUARD(); // the collective/comm/osc stores are shared by all threads
    coll_func_store->add_pers_req_start(rank, record);
}

#ifdef PEAT_MPI
void Requests::process_remote_request(PEAT_Signed_Num size, PEAT_Rank src)
{
#if defined(_WIN32) && !defined(__MINGW32__)
    char *buffer = (char *)_malloca(size);
#else
    std::vector<char> buffer_store(static_cast<size_t>(size));
    char *buffer = buffer_store.data();
#endif
    MPI_Status status;
    Tractor_Event temp_req_event;
    MPI_Recv(buffer, size, MPI_CHAR, src, TRACTOR_REQUEST_TAG, mat_compute_comm, &status);
    temp_req_event.unpack(buffer);
    parse_cn(temp_req_event.rank, temp_req_event, true);
    return;
}
PEAT_Num Requests::check_completions()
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
void Requests::send_cn(const Tractor_Event &req_event, PEAT_Rank peer)
{
    PEAT_Event_Delivery delivery;
    PEAT_Signed_Num size = (PEAT_Signed_Num)req_event.pack_size();
    delivery.buffer = (char *)peat_malloc_aligned(size);
    delivery.func = req_event.func_id;
    req_event.pack(delivery.buffer);
    PEAT_Rank mat_peer = whole_ranks[peer];
    delivery.receiver = mat_peer;
    MPI_Isend(delivery.buffer, size, MPI_CHAR, mat_peer, TRACTOR_REQUEST_TAG, mat_compute_comm, &delivery.request);
    active_deliveries->push_back(delivery);
}

/*
void Requests::send_P2P_cn(const Tractor_Request_Event& req_event) {
    PEAT_Event_Delivery delivery;
    PEAT_Signed_Num size = (PEAT_Signed_Num)req_event.pack_size();
    delivery.buffer = (char *)peat_malloc_aligned(size);
    req_event.pack(delivery.buffer);
    PEAT_Rank mat_peer = whole_ranks[req_event.peer];
    MPI_Isend(delivery.buffer, size, MPI_CHAR, mat_peer, TRACTOR_REQUEST_TAG, mat_compute_comm, &delivery.request);
    active_deliveries.push_back(delivery);
}

void Requests::send_coll_cn(const Tractor_Request_Event& req_event) {
    PEAT_Event_Delivery delivery;
    PEAT_Signed_Num size = (PEAT_Signed_Num)req_event.pack_size();
    delivery.buffer = (char *)peat_malloc_aligned(size);
    req_event.pack(delivery.buffer);
    PEAT_Rank mat_peer = whole_ranks[req_event.peer];
    MPI_Isend(delivery.buffer, size, MPI_CHAR, mat_peer, TRACTOR_REQUEST_TAG, mat_compute_comm, &delivery.request);
    active_deliveries.push_back(delivery);
}
*/
#endif
