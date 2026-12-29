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

#ifdef PEAT_MPI
#include <mpi.h>
#endif

PEAT_Bool PET_Local_Event::read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr)
{
    rank = r_rank;
    node = get_core()->get_ptp()->get_tgt_node(rank);
    ids = hdr.ids;
    thread_id = hdr.thread_id;
    func_id = get_core()->model_id.get_function_id(mpi_string.at(hdr.payload)); // names and the collector's numeric ids
    parent_func_id = func_id;
    PET_Event::read_event(r_rank, mpi_string, trace_string, host, hdr);
    if (func_id == MPI_PCONTROL_ID) {
        extract(p_control_id, mpi_string.at(hdr.payload + 1), 10, false);
    }
    // update_pending();
    return true;
}

void PET_Local_Event::write_function_head(File_Storage_GZ *gz_MPI)
{
    gz_MPI->printf(rank, "%s", global_func_id.name_by_idx(func_id));
}

void PET_Local_Event::keep_function_fields(const String_Split &mpi_string, size_t first)
{
    for (size_t i = first; i < static_cast<size_t>(mpi_string.size()); i++) {
        function_fields += ":";
        function_fields += mpi_string.at(i);
    }
}

PET_Event *PET_Local_Event::write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind)
{
    write_function_head(gz_MPI);
    gz_MPI->printf(rank, "%s\n", function_fields.c_str());
    write_trace_line(gz_MPI);
    write_nested_records(gz_MPI, gz_bind);
    return this;
}

PEAT_Bool PET_Partition_Event::read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr)
{
    PET_Local_Event::read_event(r_rank, mpi_string, trace_string, host, hdr);
    // input requests (1), triggered requests, flag, request address, the request, then the partitions: count, first
    extract(input_request_num, mpi_string.at(hdr.payload + 1));
    extract(triggered_request_num, mpi_string.at(hdr.payload + 2));
    extract(flag, mpi_string.at(hdr.payload + 3));
    extract(addr, mpi_string.at(hdr.payload + 4), 16);
    extract(request, mpi_string.at(hdr.payload + 5), 16);
    if (mpi_string.size() > static_cast<size_t>(hdr.payload + 7)) {
        extract(count, mpi_string.at(hdr.payload + 6));
        extract(first, mpi_string.at(hdr.payload + 7));
    }
    return true;
}

PET_Event *PET_Partition_Event::write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind)
{
    write_function_head(gz_MPI);
    gz_MPI->printf(rank, ":%lld:%lld:%d:%llx:%llx:%lld:%lld\n", (long long)input_request_num, (long long)triggered_request_num, flag,
                   (unsigned long long)addr, (unsigned long long)request, (long long)count, (long long)first);
    write_trace_line(gz_MPI);
    write_nested_records(gz_MPI, gz_bind);
    return this;
}

PEAT_Bool PET_Partition_Event::estimate(Estimation_Event *event)
{
    const PEAT_Bool begins = event->type == EET_FUNC_START;
    PET_Event::estimate(event); // deletes the estimation event
    if (begins && is_ready_call() && count > 0) { // the send started on the request: its partitions are ready from now on
        PET_ToR_Event *send = get_core()->get_pet_rank(rank)->find_started_partitioned_send(request, ids[0]);
        if (send == NULL) {
            pet_warning(pet_core, this, "No started partitioned send for MPI_Pready*: partitions ignored.\n");
        } else if (send->is_partitioned_send()) {
            send->partitions_ready(count, e_time.mpi.in + event_parts.prolog);
        }
    }
    return true;
}
