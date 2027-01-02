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

#ifndef __RECORDS_H__
#define __RECORDS_H__
#include "common_types.h"
#include "func_id.h"
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>
struct Tractor_Event;
struct Phase {
    Phase() : func_id(TMPI_FUNC_ID_NONE), ids(1, PEAT_INVALID_INDEX), thread_id(PEAT_INVALID_INDEX) {} // ids: unset top-level id
    ~Phase()
    {
        addrs.clear();
    }
    Phase(Tractor_Event& t);
    std::string to_string() const;
    PEAT_MPI_Func_ID func_id;
    PEAT_Event_IDs ids; // id path as written in the trace: ids[0] is the top-level id (2 entries in the legacy format)
    PEAT_Event_IDs init_ids; // operation started by MPI_Start(all) (ids are the start's): its MPI_*_init's ids, else empty
    PEAT_Thread thread_id;
    // std::vector<PEAT_Addr> addrs;
    std::vector<PEAT_UID> addrs;
    PEAT_Time tsc_u_time, tsc_time;
    PEAT_Num pack_size() const
    { // Not object size. Just size for data serialization.
        return tsc_u_time.pack_size() +
               tsc_time.pack_size() +
               sizeof(func_id) +
               pack_pod_size(ids) +
               pack_pod_size(init_ids) +
               sizeof(thread_id) +
               pack_pod_size(addrs);
    }
    PEAT_Num pack(char *ptr) const
    {
        PEAT_Num ssize = 0, ptr_it = 0;
        ptr_it = tsc_u_time.pack(ptr);
        ptr_it += tsc_time.pack(ptr + ptr_it);
        ssize = sizeof(func_id);
        memcpy(ptr + ptr_it, &func_id, ssize);
        ptr_it += ssize;
        ptr_it += pack_pod(ptr + ptr_it, ids);
        ptr_it += pack_pod(ptr + ptr_it, init_ids);
        ssize = sizeof(thread_id);
        memcpy(ptr + ptr_it, &thread_id, ssize);
        ptr_it += ssize;
        ptr_it += pack_pod(ptr + ptr_it, addrs);
        return ptr_it;
    }
    PEAT_Num unpack(const char *ptr)
    {
        PEAT_Num ssize = 0, ptr_it = 0;
        ptr_it = tsc_u_time.unpack(ptr);
        ptr_it += tsc_time.unpack(ptr + ptr_it);
        ssize = sizeof(func_id);
        memcpy(&func_id, ptr + ptr_it, ssize);
        ptr_it += ssize;
        ptr_it += unpack_pod(ptr + ptr_it, ids);
        ptr_it += unpack_pod(ptr + ptr_it, init_ids);
        ssize = sizeof(thread_id);
        memcpy(&thread_id, ptr + ptr_it, ssize);
        ptr_it += ssize;
        ptr_it += unpack_pod(ptr + ptr_it, addrs);
        return ptr_it;
    }
};

struct MAT_Record {
    MAT_Record() : rank(0), pc_level(0) {}
    MAT_Record(const MAT_Record& s) : rank(s.rank), pc_level(s.pc_level) {}
    virtual ~MAT_Record() {}
    PEAT_Rank rank;
    int pc_level; // the MPI_Pcontrol regions open at the call, Mat::open_regions
    virtual int record_type() = 0;
    virtual Phase& get_ph() = 0;
};

struct MAT_Comm_Record : public MAT_Record {

    PEAT_MPI_Comm comm, new_comm, remote_comm;
	PEAT_MPI_Request request;
    MAT_Comm_Record() : MAT_Record(),comm(0),new_comm(0),remote_comm(0),request(0) {}
    int record_type() { return 3; }
	Phase ph; 
    virtual Phase& get_ph() { return ph; }
};

struct MAT_FIO_Record : public MAT_Record {

    PEAT_MPI_Comm comm;
    PEAT_MPI_Request request;
    PEAT_MPI_File  fh;
    MAT_FIO_Record() : MAT_Record(), comm(0), request(0), fh(0) {}
    MAT_FIO_Record(const Tractor_Event& s);
    int record_type() { return 4; }
    Phase ph; 
    virtual Phase& get_ph() { return ph; }
};

struct MAT_OSC_Record : public MAT_Record {

    PEAT_MPI_Comm comm;
    PEAT_MPI_Request request;
    PEAT_MPI_File  fh;
    MAT_OSC_Record() : MAT_Record(), comm(0), request(0), fh(0) {}
    MAT_OSC_Record(const Tractor_Event& s);
    int record_type() { return 4; }
    Phase ph;
    virtual Phase& get_ph() { return ph; }
};

struct PEAT_Late_Call;
struct MAT_Clock_Stat;
struct MAT_P2P_Record : public MAT_Record {
    std::string to_string() const;
    MAT_P2P_Record() : MAT_Record(), comm(0), size(0), tag(0), message(0), peer_rank(PEAT_ERROR_INVALID_PARAM), request(0), peer_assigned(false), is_send(false), completed(false) {}
    MAT_P2P_Record(const Tractor_Event& s);
    PEAT_MPI_Comm comm;
    PEAT_Message_Size size;
    PEAT_MPI_Tag tag;
    PEAT_MPI_Message message;
    PEAT_Rank peer_rank;
    PEAT_MPI_Request request;
    PEAT_Bool peer_assigned;
    PEAT_Bool is_send;
    PEAT_Bool completed; // its request's completion (Wait/Test...) has been parsed: a receive's size is the received one
    PEAT_Bool is_sync = false; // a synchronous send: not over before the receive is posted
    std::shared_ptr<PEAT_Late_Call> wait; // the call that completed it
    PEAT_Clock peer_entered = 0;    // when the peer posted its part,
    MAT_Clock_Stat *stat = NULL;    // the statistics to count the wait in: both since it is paired
    PEAT_Event_IDs cancel_ids; // its MPI_Cancel, empty without one
    Phase ph;
    virtual int record_type() {return 1;}
    virtual Phase& get_ph() { return ph; }
};
struct Collective_Event;
struct MAT_Collectives_Record : public MAT_Record {
    MAT_Collectives_Record() : MAT_Record(), coll_event(NULL) {}
    MAT_Collectives_Record(const MAT_Collectives_Record& s);
    MAT_Collectives_Record(const Tractor_Event& s);
    ~MAT_Collectives_Record();
    Collective_Event *coll_event;
    virtual int record_type() { return 2; };
    virtual Phase& get_ph();
};

struct MAT_Request_Record {
    MAT_Request_Record() : request(0), peer(PEAT_ERROR_INVALID_PARAM), ids(1, PEAT_INVALID_INDEX), pc_level(0) {} // ids: unset top-level id
    PEAT_MPI_Request request;
    PEAT_Rank peer;
    PEAT_Event_IDs ids;
    int pc_level;
};
struct MAT_P2P_Stat_Record {
    PEAT_MPI_Func_ID func_id;
    PEAT_LNum bytes;
    PEAT_Rank rank, peer;
    MAT_P2P_Stat_Record() : bytes(0), rank(PEAT_ERROR_INVALID_PARAM), peer(PEAT_ERROR_INVALID_PARAM)
    {
        func_id = TMPI_FUNC_ID_NONE;
    };
    PEAT_Bool operator<(const MAT_P2P_Stat_Record &right) const
    {
        if (rank < right.rank)
            return true;
        if (rank > right.rank)
            return false;
        if (peer < right.peer)
            return true;
        if (peer > right.peer)
            return false;
        if (bytes < right.bytes)
            return true;
        if (bytes > right.bytes)
            return false;
        if (func_id < right.func_id)
            return true;
        if (func_id > right.func_id)
            return false;
        return false;
    }
};
struct MAT_GPUT_Record {
    PEAT_MPI_Func_ID func_id[2];
    PEAT_LNum bytes;
    PEAT_Rank rank;
    MAT_GPUT_Record() : bytes(0), rank(PEAT_ERROR_INVALID_PARAM)
    {
        func_id[0] = TMPI_FUNC_ID_NONE;
        func_id[1] = TMPI_FUNC_ID_NONE;
    };
    PEAT_Bool operator<(const MAT_GPUT_Record &right) const
    {
        if (rank < right.rank)
            return true;
        if (rank > right.rank)
            return false;
        if (bytes < right.bytes)
            return true;
        if (bytes > right.bytes)
            return false;
        if (func_id[0] < right.func_id[0])
            return true;
        if (func_id[0] > right.func_id[0])
            return false;
        if (func_id[1] < right.func_id[1])
            return true;
        if (func_id[1] > right.func_id[1])
            return false;
        return false;
    }
};

struct MAT_GPUE_Record {
    PEAT_MPI_Func_ID func_id[2];
    PEAT_Rank rank;
    PEAT_Handle handle;
    MAT_GPUE_Record() : rank(PEAT_ERROR_INVALID_PARAM), handle(0)
    {
        func_id[0] = TMPI_FUNC_ID_NONE;
        func_id[1] = TMPI_FUNC_ID_NONE;
    };
    PEAT_Bool operator<(const MAT_GPUE_Record &right) const
    {
        if (rank < right.rank)
            return true;
        if (rank > right.rank)
            return false;
        if (handle < right.handle)
            return true;
        if (handle > right.handle)
            return false;
        if (func_id[0] < right.func_id[0])
            return true;
        if (func_id[0] > right.func_id[0])
            return false;
        if (func_id[1] < right.func_id[1])
            return true;
        if (func_id[1] > right.func_id[1])
            return false;
        return false;
    }
};

#endif //__RECORDS_H__
