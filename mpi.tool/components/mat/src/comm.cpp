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

#include "comm.h"
#include "mat_locks.h"
#include <sstream>
#ifdef PEAT_MPI
#include <mpi.h>
#endif
#include "utils.h"
#include <assert.h>
#include <stdexcept>

Comm::Comm(
		   /*
		  #ifdef PEAT_MPI
			  const std::vector<PEAT_Rank>& wR, const std::vector<PEAT_Rank>& mRs, const MPI_Comm mat_cc, const PEAT_Rank m_r,
		  #endif
		  */
		   int v) : /*
					#ifdef PEAT_MPI
						whole_ranks(wR), my_ranks(mRs), mat_compute_comm(mat_cc), my_rank(m_r),
					#endif
					*/
					track_free(false), verbose(v)
{
	comm_store = NULL;
	ptp = NULL;
	req_store = NULL;
}

void Comm::initialize(PTP *p, Communicators *c, Request_Store *rs, Requests* r, File_Storage_GZ *MPI, File_Storage_GZ *bind)
{
	comm_store = c;
	ptp = p;
	req_store = rs;
	request_func_store = r;
	Outputs::initialize(MPI, bind);
}

void Comm::track_free_of(const PEAT_Rank rank, const Tractor_Event &event)
{
    if (!track_free)
        return;
    if (event.func_id == MPI_COMM_FREE_ID)
        freed_on[event.Comms.comm].insert(rank);
    else if (event.Comms.newcomm != comm_store->get_MPI_COMM_NULL())
        created_on[event.Comms.newcomm].insert(rank);
}
void Comm::parse_comm(const PEAT_Rank rank, Tractor_Event &event)
{
    if(event.Comms.request > 0) {
        MAT_Request_Store_Record req;
        MAT_Comm_Record* record = new (MAT_Comm_Record);
        record->pc_level = event.PControl.ctl;
        record->comm = event.Comms.comm;
        record->new_comm = event.Comms.newcomm;
        record->remote_comm = event.Comms.remote_comm;
        record->rank = rank;
        record->request = event.Comms.request;
        record->ph = Phase(event);
        req.request_type = REQUEST_TYPE_USER_COMM;
        req.record = record;
        req_store->add_request(rank, event.Comms.request, &req);
    }
    print_comm_out(event);
}
PEAT_Bool Comm::update_request(const PEAT_Rank rank, PEAT_MPI_Request request, const Phase& phase, PEAT_Bool is_remote)
{
    MAT_Comm_Record* record = NULL;
    MAT_Request_Store_Record ret_it;
    if(request > 0) {
        if(req_store->find_request(rank, request, REQUEST_TYPE_USER_COMM, &ret_it, true)) { //find and delete the request from the store, as it's being completed
            record = static_cast<MAT_Comm_Record*>(ret_it.record);
            request_func_store->print_req_bind(rank, request, record->ph, phase, is_remote);
            delete ret_it.record;
            return true;
        }
    }
    return false;
}

void Comm::check_comm_free(const Global_Parameters &globals)
{
#ifdef PEAT_MPI
    // every mat process handled some of the ranks: collect (kind, comm, rank) triples on process 0
    std::vector<long long> mine;
    for (std::map<PEAT_MPI_Comm, std::set<PEAT_Rank>>::const_iterator it = created_on.begin(); it != created_on.end(); ++it)
        for (std::set<PEAT_Rank>::const_iterator r = it->second.begin(); r != it->second.end(); ++r) {
            mine.push_back(0); mine.push_back((long long)it->first); mine.push_back(*r);
        }
    for (std::map<PEAT_MPI_Comm, std::set<PEAT_Rank>>::const_iterator it = freed_on.begin(); it != freed_on.end(); ++it)
        for (std::set<PEAT_Rank>::const_iterator r = it->second.begin(); r != it->second.end(); ++r) {
            mine.push_back(1); mine.push_back((long long)it->first); mine.push_back(*r);
        }
    int count = (int)mine.size();
    std::vector<int> counts(globals.comm_size), displs(globals.comm_size);
    MPI_Gather(&count, 1, MPI_INT, counts.data(), 1, MPI_INT, 0, globals.comm_compute);
    std::vector<long long> all;
    if (globals.comm_rank == 0) {
        int total = 0;
        for (int i = 0; i < globals.comm_size; i++) {
            displs[i] = total;
            total += counts[i];
        }
        all.resize(total);
    }
    MPI_Gatherv(mine.data(), count, MPI_LONG_LONG, all.data(), counts.data(), displs.data(), MPI_LONG_LONG, 0, globals.comm_compute);
    if (globals.comm_rank != 0)
        return;
    created_on.clear();
    freed_on.clear();
    for (size_t i = 0; i + 2 < all.size(); i += 3)
        (all[i] == 0 ? created_on : freed_on)[(PEAT_MPI_Comm)all[i + 1]].insert((PEAT_Rank)all[i + 2]);
#endif
    std::vector<PEAT_MPI_Comm> never_freed;
    for (std::map<PEAT_MPI_Comm, std::set<PEAT_Rank>>::const_iterator it = created_on.begin(); it != created_on.end(); ++it) {
        std::map<PEAT_MPI_Comm, std::set<PEAT_Rank>>::const_iterator f = freed_on.find(it->first);
        if (f == freed_on.end()) {
            never_freed.push_back(it->first);
            continue;
        }
        std::ostringstream missing;
        PEAT_Num n = 0;
        for (std::set<PEAT_Rank>::const_iterator r = it->second.begin(); r != it->second.end(); ++r) {
            if (f->second.count(*r) == 0) {
                missing << (n++ ? "," : "") << *r;
            }
        }
        if (n > 0)
            fprintf(stderr, "Warning: communicator %llx was created on %zu ranks, but MPI_Comm_free was called on %zu of them; not on ranks %s\n",
                    (unsigned long long)it->first, it->second.size(), f->second.size(), missing.str().c_str());
    }
    if (!never_freed.empty()) {
        std::ostringstream list;
        for (size_t i = 0; i < never_freed.size(); i++)
            list << (i ? "," : "") << std::hex << (unsigned long long)never_freed[i];
        fprintf(stderr, "Warning: %zu communicators were never freed with MPI_Comm_free: %s\n", never_freed.size(), list.str().c_str());
    }
}

void Comm::print_comm_out(const Tractor_Event &event)
{
#ifdef MAT_PROCESS_MPI_OUTPUT
    output_MPI->printf(event.rank, "%s:%llx:%llx:%llx:%llx", global_func_id.name_by_idx(event.func_id),
                       event.Comms.comm,
                       event.Comms.newcomm,
                       event.Comms.remote_comm,
                       event.Comms.request);
    output_MPI->printf(event.rank, "\n");
    event.write_trace_line(output_MPI);
#endif
}
