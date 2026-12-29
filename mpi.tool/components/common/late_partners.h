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

#ifndef __LATE_PARTNERS_H__
#define __LATE_PARTNERS_H__

#include "common_types.h"
#include "func_id.h"

#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <utility>
#include <vector>
#ifdef PEAT_OMP
#include <mutex>
#endif

/* The imbalance: how long a call waited for a rank that had not entered the operation yet. The trace does not tell when a
   request of MPI_Waitall was over, but the operation could not be over before the partner entered it (for a nonblocking one:
   posted it), so neither could the call. The time from the entry of the call to the entry of the latest partner is the wait;
   what follows is the transfer, or the progress of the library, and is not counted.
   A partner that entered after the end of the call did not hold it (no data came from it, or the clocks of the nodes differ).
   A call that completes several operations waits once: the wait is charged to the operation with the latest partner. */

// A call that may wait: a blocking operation or the completion of nonblocking ones, which share it.
struct PEAT_Late_Call {
    PEAT_Rank rank;
    int region; // MPI_Pcontrol
    PEAT_Bool is_nested;
    PEAT_Clock in, out;
    PEAT_Clock late = 0; // the longest wait found so far,
    PEAT_Rank partner = PEAT_ERROR_INVALID_PARAM; // the rank it was for
    PEAT_MPI_Func_ID func_id = TMPI_FUNC_ID_NONE; // and the operation,
    PEAT_Clock *charged = NULL; // counted there
    PEAT_Late_Call(PEAT_Rank r, int pc, PEAT_Bool nested, const PEAT_Time_Event &time) : rank(r), region(pc), is_nested(nested), in(time.in), out(time.out) {}
};

class PEAT_Late_Partners
{
#ifdef PEAT_OMP
    std::mutex lock; // the operations of a call may be matched by several threads
#endif
  public:
    struct Cost {
        PEAT_LNum calls = 0;
        PEAT_Clock clocks = 0;
    };
    typedef std::map<PEAT_Rank, std::map<PEAT_Rank, Cost>> Rank_Costs; // [late rank][waiting rank]
    std::map<int, Rank_Costs> costs; // [MPI_Pcontrol region], the calls of the application only: a nested call is a part of its caller

    /* partner entered the operation func_id, completed by the call, at entered. The statistics of the operation: late, the waits for
       late partners; length, of the calls that could wait */
    void add(PEAT_Late_Call &call, PEAT_MPI_Func_ID func_id, PEAT_Rank partner, PEAT_Clock entered, PEAT_Clock &late_sum, PEAT_Clock &length_sum)
    {
#ifdef PEAT_OMP
        std::lock_guard<std::mutex> guard(lock);
#endif
        length_sum += call.out - call.in;
        if (entered <= call.in || entered > call.out)
            return;
        const PEAT_Clock late = entered - call.in;
        // the order the operations are matched in must not matter
        if (late < call.late || (late == call.late && std::make_pair(partner, func_id) >= std::make_pair(call.partner, call.func_id)))
            return;
        if (call.charged)
            count(call, -1);
        call.late = late;
        call.partner = partner;
        call.func_id = func_id;
        call.charged = &late_sum;
        count(call, 1);
    }

  private:
    void count(const PEAT_Late_Call &call, int sign)
    {
        *call.charged += sign * call.late;
        if (call.is_nested)
            return;
        Cost &cost = costs[call.region][call.partner][call.rank];
        cost.calls += sign;
        cost.clocks += sign * call.late;
    }
};

// Whom the ranks of a collective wait for
class PEAT_Collective_Partners
{
  public:
    typedef std::pair<PEAT_Rank, PEAT_Clock> Member; // a rank and when it entered

    /* The others (MPI_Init, the communicator functions) need not wait for all; whom a neighborhood collective waits for is not in the
       trace. A collective on an intercommunicator is not for this class either: a rank waits for the other group. */
    static PEAT_Bool is_known(PEAT_MPI_Func_ID func_id)
    {
        const char *const name = global_func_id.name_by_idx(func_id);
        return global_func_id.check_property(func_id, PEAT_PROP_CLASS_COLLECTIVE) && !strstr(name, "eighbor") &&
               (global_func_id.check_property(func_id, PEAT_PROP_DATA_COLLECTIVE) || strstr(name, "arrier"));
    }
    PEAT_Collective_Partners(PEAT_MPI_Func_ID func_id, PEAT_Rank root_rank, const std::vector<Member> &in_comm_order) : members(in_comm_order), root(root_rank)
    {
        const char *const name = global_func_id.name_by_idx(func_id);
        from_root = global_func_id.check_property(func_id, PEAT_PROP_ROOT_SEND);
        to_root = global_func_id.check_property(func_id, PEAT_PROP_ROOT_RECV);
        from_lower = strstr(name, "scan") || strstr(name, "Scan");
        for (size_t i = 0; i < members.size(); i++) {
            latest.push_back(i == 0 || members[i].second > members[latest[i - 1]].second ? i : latest[i - 1]);
            if (members[i].first == root)
                root_place = i;
        }
    }
    // the latest partner of the rank number i of the communicator, whose call was over at out; NULL: it waits for nobody
    const Member *find(size_t i, PEAT_Clock out) const
    {
        if (from_root)
            return members[i].first == root || root_place == std::numeric_limits<size_t>::max() ? NULL : &members[root_place];
        if (to_root && members[i].first != root)
            return NULL;
        const size_t num = from_lower ? i + 1 : members.size();
        const Member *partner = &members[latest[num - 1]];
        if (partner->second <= out)
            return partner;
        partner = &members[0]; // the call has not waited for that one: the latest of those before its end
        for (size_t k = 1; k < num; k++) {
            if (members[k].second <= out && (partner->second > out || members[k].second > partner->second))
                partner = &members[k];
        }
        return partner;
    }

  private:
    std::vector<Member> members;
    std::vector<size_t> latest; // [i]: of the members up to i
    PEAT_Rank root;
    size_t root_place = std::numeric_limits<size_t>::max();
    PEAT_Bool from_root, to_root, from_lower;
};

#endif // __LATE_PARTNERS_H__
