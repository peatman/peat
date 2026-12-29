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
#include "records.h"
#include "tevent.h"

#include <map>
#include <memory>

/* The imbalance: how long a call waited for a rank that had not entered the operation yet. The trace does not tell when a
   request of MPI_Waitall was over, but the operation could not be over before the partner entered it (for a nonblocking one:
   posted it), so neither could the call. The time from the entry of the call to the entry of the latest partner is the wait;
   what follows is the transfer, or the progress of the library, and is not counted.
   A partner that entered after the end of the call did not hold it (no data came from it, or the clocks of the nodes differ).
   A call that completes several operations waits once: the wait is charged to the operation with the latest partner. */

// A call that may wait: a blocking operation or the completion of nonblocking ones, which share it.
struct MAT_Wait {
    PEAT_Rank rank;
    int pc_level;
    PEAT_Bool is_nested;
    PEAT_Clock in, out;
    PEAT_Clock late = 0; // the longest wait found so far,
    PEAT_Rank partner = PEAT_ERROR_INVALID_PARAM; // the rank it was for
    PEAT_MPI_Func_ID func_id = TMPI_FUNC_ID_NONE; // and the operation,
    PEAT_Clock *charged = NULL; // counted there
    MAT_Wait(PEAT_Rank r, int level, const Phase &call) : rank(r), pc_level(level), is_nested(peat_ids_nested(call.ids)), in(call.tsc_time.mpi.in), out(call.tsc_time.mpi.out) {}
};

class Late_Partners
{
  public:
    struct Cost {
        PEAT_LNum calls = 0;
        PEAT_Clock clocks = 0;
    };
    // [MPI_Pcontrol region][late rank][waiting rank], the calls of the application only: a nested call is a part of its caller
    std::map<int, std::map<PEAT_Rank, std::map<PEAT_Rank, Cost>>> costs;

    // partner entered the operation func_id, completed by the call, at entered; stat: the statistics of the operation
    void add(MAT_Wait &call, PEAT_MPI_Func_ID func_id, PEAT_Rank partner, PEAT_Clock entered, PEAT_Single_Event_Clock &stat)
    {
        stat.wait_c += call.out - call.in;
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
        call.charged = &stat.imb_c;
        count(call, 1);
    }

  private:
    void count(const MAT_Wait &call, int sign)
    {
        *call.charged += sign * call.late;
        if (call.is_nested)
            return;
        Cost &cost = costs[call.pc_level][call.partner][call.rank];
        cost.calls += sign;
        cost.clocks += sign * call.late;
    }
};

#endif // __LATE_PARTNERS_H__
