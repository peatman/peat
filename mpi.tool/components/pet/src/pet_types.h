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

#ifndef __PET_TYPES_H__
#define __PET_TYPES_H__
// Types that only pet needs, besides those of common/
#include "common_types.h"

typedef PEAT_Clock PET_LAT;
enum PET_DIRECTION {
    PET_DIRECTION_AUTO_SELECT,
    PET_DIRECTION_TX,
    PET_DIRECTION_RX
};
// besides PEAT_ERROR_INVALID_PARAM (-16)
#define PET_ERROR_INVALID_TX_PARAM (-17)
#define PET_ERROR_INVALID_RX_PARAM (-18)
#define PET_CONTROL_SIZE (-1) // the message size that stands for RTS, CTS and ACK in the profiles

struct PET_Func_ID_Pair {
    PEAT_MPI_Func_ID id, parent_id;
    PET_Func_ID_Pair(PEAT_MPI_Func_ID _id, PEAT_MPI_Func_ID _parent_id) : id(_id), parent_id(_parent_id) {};
    PET_Func_ID_Pair() : id(TMPI_FUNC_ID_NONE), parent_id(TMPI_FUNC_ID_NONE) {};
    PEAT_Bool operator<(const PET_Func_ID_Pair &r) const
    {
        if (id < r.id)
            return true;
        if (id > r.id)
            return false;
        if (parent_id < r.parent_id)
            return true;
        if (parent_id > r.parent_id)
            return false;
        return false;
    }
};
struct PET_Time_Event {
    PEAT_Time e_time, o_time, t_time, ut_time;
    PEAT_Time raw_time;        // the fields of the record: relative to its start (that to time_predictor), absolute if the trace has absolute times
    PEAT_Clock time_predictor;
    PET_Time_Event() : time_predictor(PEAT_INVALID_CLOCK) {};
};
struct PET_Time_Parts {
    PEAT_Clock prolog = 0;
    PEAT_Clock meat = 0;
    PEAT_Clock epilog = 0;
    /* statistic part */
    struct PET_Time_Parts_Stat {
        PEAT_Clock transport = 0;
        PEAT_Clock wait = 0;
        PEAT_Clock overlap = 0;
    } stat;
    PEAT_Clock adjust(PEAT_Clock p_adj, PEAT_Clock f_adj, PEAT_Clock e_adj)
    {
        prolog -= p_adj;
        meat -= f_adj;
        epilog -= e_adj;
        return p_adj + f_adj + e_adj;
    }
    PEAT_Clock duration()
    {
        return prolog + meat + epilog;
    }
    PEAT_Clock cpu_duration()
    {
        return prolog + epilog;
    }
    PET_Time_Parts &operator=(PEAT_Clock t)
    {
        prolog = meat = epilog = t;
        return *this;
    }
};
struct PET_Ext_Time_Parts {
    PEAT_FREQ frequency = 0;
    PEAT_Message_Size message_size = 0;
    PEAT_LNum num_calls = 0;       // measured
    PET_Time_Parts time_parts[4]; // min, avg, median, max: prolog and epilog apart, not those of one call
};
#endif // __PET_TYPES_H__
