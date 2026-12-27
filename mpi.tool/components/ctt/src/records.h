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
#include <string>
#include <vector>
struct Phase {
    Phase() : func_id(TMPI_FUNC_ID_NONE), ids(1, PEAT_INVALID_INDEX), thread_id(PEAT_INVALID_INDEX) {} // ids: unset top-level id
    ~Phase()
    {
        addrs.clear();
    }
    std::string to_string() const;
    PEAT_MPI_Func_ID func_id;
    PEAT_Event_IDs ids; // id path as written in the trace: ids[0] is the top-level id (2 entries in the legacy format)
    PEAT_UID thread_id;
    // std::vector<PEAT_Addr> addrs;
    std::vector<PEAT_UID> addrs;
    PEAT_Time tsc_u_time, tsc_time;
    PEAT_Num pack_size() const
    { // Not object size. Just size for data serialization.
        return tsc_u_time.pack_size() +
               tsc_time.pack_size() +
               sizeof(func_id) +
               pack_pod_size(ids) +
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
        ssize = sizeof(thread_id);
        memcpy(&thread_id, ptr + ptr_it, ssize);
        ptr_it += ssize;
        ptr_it += unpack_pod(ptr + ptr_it, addrs);
        return ptr_it;
    }
};

struct Record {
    Record() : rank(0), size(0), tag(0), comm(0) {}
    PEAT_Rank rank;
    PEAT_Message_Size size;
    PEAT_MPI_Tag tag;
    PEAT_MPI_Comm comm;
    Phase ph[3];
};

#endif //__RECORDS_H__
