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
/* This file will contain universal request storage for all type of events involved (p2p,collective,fio,comm)*/
#include "p2pal.h"
#include "utils.h"
#include "request_store.h"

#include <assert.h>
#include <iterator>

Request_Store::Request_Store(PTP *p,int /*v*/) 
{
    assert(p);
    ptp = p;
    resize_queues(ptp->get_rank_num());
}

static PEAT_Bool type_matches(Request_Store_Record_Type stored, Request_Store_Record_Type type)
{
    return stored == type || (stored == REQUEST_TYPE_PERSISTENT && type == REQUEST_TYPE_ANY_PERSISTENT) ||
           ((stored == REQUEST_TYPE_USER_P2P || stored == REQUEST_TYPE_USER_COLLECTIVE || stored == REQUEST_TYPE_USER_COMM ||
             stored == REQUEST_TYPE_USER_FIO || stored == REQUEST_TYPE_USER_OSC) &&
            type == REQUEST_TYPE_ANY_NOT_PERSISTENT);
}
PEAT_Bool Request_Store::find_request(const PEAT_Rank rank, const PEAT_MPI_Request request, const Request_Store_Record_Type type, MAT_Request_Store_Record* ret_it, const PEAT_Bool erase)
{
    if (queues[rank].empty())
        return false;
    std::map<PEAT_MPI_Request, std::list<MAT_Request_Store_Record>>::iterator req_it = queues[rank].find(request);
    if (req_it == queues[rank].end())
        return false;
    for (std::list<MAT_Request_Store_Record>::iterator event_it = req_it->second.begin(); event_it != req_it->second.end(); ++event_it) {
        if (type_matches(event_it->request_type, type)) {
            *ret_it = *event_it;
            if (erase)
                req_it->second.erase(event_it);
            return true;
        }
    }
    return false;
}
static PEAT_Clock created_at(const MAT_Request_Store_Record &rec)
{
    return rec.record ? rec.record->get_ph().tsc_u_time.func.out : PEAT_INVALID_CLOCK;
}
PEAT_Bool Request_Store::add_request(const PEAT_Rank rank, const PEAT_MPI_Request request, const MAT_Request_Store_Record* rec)
{
    std::list<MAT_Request_Store_Record> &list = queues[rank][request];
    const PEAT_Clock created = created_at(*rec);
    std::list<MAT_Request_Store_Record>::iterator pos = list.end();
    if (created >= 0) { // after the last one created no later; mostly the end
        while (pos != list.begin()) {
            std::list<MAT_Request_Store_Record>::iterator prev = std::prev(pos);
            const PEAT_Clock prev_created = created_at(*prev);
            if (prev_created < 0 || prev_created <= created)
                break;
            pos = prev;
        }
    }
    list.insert(pos, *rec);
    return true;
}
PEAT_Bool Request_Store::is_reused(const PEAT_Rank rank, const PEAT_MPI_Request request) const
{
    std::map<PEAT_MPI_Request, std::list<MAT_Request_Store_Record>>::const_iterator req_it = queues[rank].find(request);
    if (req_it == queues[rank].end())
        return false;
    int operations = 0;
    for (std::list<MAT_Request_Store_Record>::const_iterator it = req_it->second.begin(); it != req_it->second.end(); ++it)
        operations += it->request_type != REQUEST_TYPE_PERSISTENT;
    return operations > 1;
}
PEAT_Bool Request_Store::remove_request(const PEAT_Rank rank, const PEAT_MPI_Request request, Request_Store_Record_Type type, MAT_Request_Store_Record* req_it)
{
	return find_request(rank, request, type, req_it, true);
}
static const char *request_type_name(Request_Store_Record_Type type)
{
    switch (type) {
    case REQUEST_TYPE_USER_P2P:
        return "point-to-point";
    case REQUEST_TYPE_USER_COLLECTIVE:
        return "collective";
    case REQUEST_TYPE_USER_FIO:
        return "file I/O";
    case REQUEST_TYPE_USER_COMM:
        return "communicator";
    case REQUEST_TYPE_USER_OSC:
        return "one-sided";
    default:
        return "other";
    }
}
void Request_Store::check_never_completed() const
{
    struct Never_Completed {
        PEAT_Num count;
        PEAT_Event_IDs first_ids;
        PEAT_Clock first_created;
    };
    for (size_t rank = 0; rank < queues.size(); rank++) {
        std::map<std::pair<Request_Store_Record_Type, PEAT_MPI_Func_ID>, Never_Completed> by_func; // started persistent ones under their MPI_Start(all)
        for (std::map<PEAT_MPI_Request, std::list<MAT_Request_Store_Record>>::const_iterator req_it = queues[rank].begin(); req_it != queues[rank].end(); ++req_it) {
            for (std::list<MAT_Request_Store_Record>::const_iterator rec_it = req_it->second.begin(); rec_it != req_it->second.end(); ++rec_it) {
                if (!type_matches(rec_it->request_type, REQUEST_TYPE_ANY_NOT_PERSISTENT) || !rec_it->record)
                    continue;
                const Phase &ph = rec_it->record->get_ph();
                const PEAT_Clock created = created_at(*rec_it);
                const std::pair<Request_Store_Record_Type, PEAT_MPI_Func_ID> key(rec_it->request_type, ph.func_id);
                std::map<std::pair<Request_Store_Record_Type, PEAT_MPI_Func_ID>, Never_Completed>::iterator f = by_func.find(key);
                if (f == by_func.end()) {
                    Never_Completed first = {1, ph.ids, created};
                    by_func[key] = first;
                } else {
                    f->second.count++;
                    if (created < f->second.first_created) {
                        f->second.first_ids = ph.ids;
                        f->second.first_created = created;
                    }
                }
            }
        }
        for (std::map<std::pair<Request_Store_Record_Type, PEAT_MPI_Func_ID>, Never_Completed>::const_iterator f = by_func.begin(); f != by_func.end(); ++f)
            fprintf(stderr, "Warning: rank %zu: %lld %s requests of %s were never completed (no MPI_Test/Wait*, MPI_Request_free or MPI_Cancel of them in the trace), the first ids %s; pet cannot estimate such a trace\n",
                    rank, (long long)f->second.count, request_type_name(f->first.first), global_func_id.name_by_idx(f->first.second), peat_ids_string(f->second.first_ids).c_str());
    }
}

#ifdef PEAT_MPI
PEAT_Bool Request_Store::find_thrown_away_request(PEAT_Num queue_type, PEAT_Rank rank, PEAT_MPI_Request request, PEAT_Bool erase)
{
    std::map<PEAT_Rank, std::set<PEAT_MPI_Request>>* queue;
    switch(queue_type) {
    case qt_pers_thrown:
        queue = &thrown_away_pers_requests;
        break;
    case qt_thrown:
        queue = &thrown_away_requests;
        break;
    }
    if(!(*queue)[rank].empty()) {
        std::set<PEAT_MPI_Request>::iterator event_it = (*queue)[rank].find(request);
        if(event_it != (*queue)[rank].end()) {
            if(erase)
                (*queue)[rank].erase(event_it);
            return true;
        } /*else {
            fprintf(stderr,"No active persistent request %x found int %d",request, rank);
        }*/
    }
    return false;
}
#endif

