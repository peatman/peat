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
#include <iomanip>
#include <iostream>
#include <limits.h>
#include <numeric> //std::accumulate
#include <set>
#include <sstream>
#include <stdexcept>
#include <stdlib.h>

#include "pet_core.h"
#include "stat.h"
#include "utils.h"

#ifdef PEAT_MPI
#include <mpi.h>
#endif

PEAT_Bool PET_OSC_Event::read_event(PEAT_Rank r_rank, const String_Split &mpi_string, const String_Split &trace_string, PET_Event *host, const PEAT_Record_Header &hdr)
{
    PET_Local_Event::read_event(r_rank, mpi_string, trace_string, host, hdr);
    extract(comm, mpi_string.at(hdr.payload + 1), 16);
    extract(peer, mpi_string.at(hdr.payload + 2)); // already rank-resolved
    extract(request, mpi_string.at(hdr.payload + 3), 16);
    extract(window, mpi_string.at(hdr.payload + 4), 16);
    extract(size, mpi_string.at(hdr.payload + 5));
    extract(t_bytes, mpi_string.at(hdr.payload + 6));
    return true;
}

PET_Event *PET_OSC_Event::write_event(File_Storage_GZ *gz_MPI, File_Storage_GZ *gz_bind)
{
    write_function_head(gz_MPI);
    gz_MPI->printf(rank, ":%llx:%d:%llx:%llx:%lld:%lld\n", comm, peer, request, window, size, t_bytes);
    PET_Event *written = write_trace_line(gz_MPI);
    if (written)
        write_nested_records(gz_MPI, gz_bind); // the messages of the library inside of a fence
    return written;
}
