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

#include <algorithm>
#include <assert.h>
#include <errno.h>
#include <fstream>
#include <limits.h>
#include <numeric> //std::accumulate
#include <set>
#include <stdexcept>
#include <stdlib.h>

#include "pet_core.h"
#include "stat.h"
#include "utils.h"

PEAT_Bool Coll_Storage::check_coll(PET_Collective_Event *event)
{
    if (members)
        return false; // its members are mat's: find_coll looks for them
    if (func_id != event->func_id)
        return false;
    if (comm != event->comm)
        return false;
    if (events.count(event->rank) > 0)
        return false;
    if (expected_ranks.count(event->rank) < 1)
        return false;
    return true;
}

std::string Coll_Storage::to_string() const
{
    std::string expected, assembled_ranks;
    for (std::map<PEAT_Rank, PEAT_Rank>::const_iterator it = expected_ranks.begin(); it != expected_ranks.end(); ++it)
        expected += peat_format(" {}", it->first);
    for (std::map<PEAT_Rank, PET_Collective_Event *>::const_iterator it = events.begin(); it != events.end(); ++it)
        assembled_ranks += peat_format(" {}", it->first);
    return peat_format("{} comm {} size {}\nRanks expected:{}\nevents of ranks:{}\n", global_func_id.name_by_idx(func_id), comm, size, expected, assembled_ranks);
}
