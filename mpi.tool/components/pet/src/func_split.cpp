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

#include "func_split.h"
#include "file_io.h"
#include "func_id.h"
#include "mpi_func_ids.h"
#include <cassert>
#include <cstring>

#define MEGABYTE (1000 * 1000)

// 1 sec = 2 700 000 000 TSC (if freq == 2.7GHz)
PET_Function_Splitter::PET_Function_Splitter(const PET_Parameters &glob, PEAT_FREQ timer_freq, PEAT_FREQ cpu_freq, const std::map<std::string, std::string> &trace_info) : verbose(glob.verbose), trace_timer_freq(timer_freq), trace_cpu_freq(cpu_freq)
{
    file_dir = glob.input_path;
    file_name = glob.functions_split_file;
    globals = glob;
    if (file_name.find(DIR_DELIMITER) != std::string::npos) {
        file_dir.erase();
    } else {
        file_dir += DIR_DELIMITER;
    }
    if (verbose) {
        printf("Reading Function Split Profile From  %s %s\n", file_dir.c_str(), file_name.c_str());
    }

    try {
        read_func_split_profile(file_dir, file_name);
    } catch (const std::runtime_error &e) {
        peat_print(stderr, "The function split profile is not used: {}\n", e.what());
        return;
    }
    for (std::map<std::string, std::string>::const_iterator it = trace_info.begin(); it != trace_info.end(); ++it) {
        std::map<std::string, std::string>::const_iterator measured = info.find(it->first);
        if (measured != info.end() && measured->second != "unknown" && measured->second != it->second)
            peat_print(stderr, "The function split profile was measured on another machine: {} {}, in the trace {}.\n", it->first, measured->second, it->second);
    }
}

PET_Function_Splitter::~PET_Function_Splitter()
{
    if (!missing.empty()) {
        peat_print(stderr, "The function split profile does not have these functions, --no-pe-split applies to them (calls):");
        for (std::map<PEAT_MPI_Func_ID, PEAT_LNum>::const_iterator it = missing.begin(); it != missing.end(); ++it)
            peat_print(stderr, " {}({})", global_func_id.name_by_idx(it->first), it->second);
        peat_print(stderr, "\n");
    }
}

void PET_Function_Splitter::read_func_split_profile(const std::string &dir, const std::string &name)
{
    if (name.empty())
        return;
    File_Storage_GZ tst_file(dir + name, PEAT_FIO_FLAG_READ | PEAT_FIO_FLAG_LAZY | PEAT_FIO_FLAG_ICLOSE, NULL, verbose);
    String_Split lines;
    PEAT_Bool hasMoreLines = true;
    if (tst_file.is_any_file_good()) {
        while (hasMoreLines) {
            hasMoreLines = tst_file.read_lines(lines, 0, ':');
            if (hasMoreLines)
                parse(lines);
        }
    } else {
        throw std::runtime_error(peat_format("Can't open file {}", dir + name));
    }
    PEAT_Num functions = 0;
    for (int t = 0; t < PET_TRANSPORT_MAX; t++)
        functions += func_split_env[t].size();
    if (functions == 0 && record_costs.empty())
        throw std::runtime_error("no function in " + dir + name);
    is_empty = functions == 0;
    if (cpu_frequency <= 0)
        peat_print(stderr, "The function split profile does not tell the frequency of its CPU ({}:cpu_freq:Hz).\n", (int)PEAT_RT_Profile_Info);
    if (verbose) {
        printf("Function Split Profile: %lld functions, %lld costs of records.", (long long)functions, (long long)record_costs.size());
        for (std::map<std::string, std::string>::const_iterator it = info.begin(); it != info.end(); ++it)
            printf(" %s: %s.", it->first.c_str(), it->second.c_str());
        printf("\n");
    }
}

void PET_Function_Splitter::parse(const String_Split &line)
{
    if (line.size() < 2) {
        return;
    }
    PEAT_Record_Type event = PEAT_RT_Remark;
    extract(event, line.at(0));
    switch (event) {
    case PEAT_RT_Remark:
        break;
    case PEAT_RT_Profile_Info:
        if (line.size() > 2) {
            info[line.at(1)] = line.at(2);
            if (0 == strcmp(line.at(1), "cpu_freq"))
                extract(cpu_frequency, line.at(2));
        }
        break;
    case PEAT_RT_Record_Cost: {
        PEAT_MPI_Func_ID ids[2] = {TMPI_FUNC_ID_NONE, TMPI_FUNC_ID_NONE}; // function, parent
        Record_Cost cost = {0, PEAT_INVALID_CLOCK, PEAT_INVALID_CLOCK};
        PEAT_Bool known = line.size() == 6;
        if (known) {
            extract(cost.frequency, line.at(1));
            extract(cost.inner, line.at(4));
            extract(cost.outer, line.at(5));
            known = cost.frequency > 0 && cost.inner >= 0 && cost.outer >= 0;
        }
        for (int i = 0; known && i < 2; i++) {
            if (0 == strcmp(line.at(2 + i), "*"))
                continue;
            ids[i] = global_func_id.idx_by_name(line.at(2 + i));
            known = ids[i] != TMPI_FUNC_ID_NONE;
        }
        if (!known) {
            peat_print(stderr, "Function split profile: a cost of records is ignored, {}:cpu_freq:function:parent:inner:outer (clocks) with known functions or * is expected: {}\n", (int)PEAT_RT_Record_Cost, line.to_string());
            break;
        }
        record_costs[PET_Func_ID_Pair(ids[0], ids[1])] = cost;
    } break;
    case PEAT_RT_Func_Split: {
        const PEAT_Num line_size = line.size();
        if (line_size <= line_header || (line_size - line_header) % size_fields != 0) {
            peat_print(stderr, "Function split profile: a line of {} fields is ignored, {} + {} per size are expected.\n", line_size, line_header, size_fields);
            return;
        }
        int t = PEAT_INVALID_INDEX;
        extract(t, line.at(1));
        const PEAT_MPI_Func_ID func_id = global_func_id.idx_by_name(line.at(3));
        const PEAT_MPI_Func_ID parent_func_id = global_func_id.idx_by_name(line.at(4));
        if (t < 0 || t >= PET_TRANSPORT_MAX || func_id == TMPI_FUNC_ID_NONE || parent_func_id == TMPI_FUNC_ID_NONE) {
            peat_print(stderr, "Function split profile: unknown transport or function, the line is ignored: {}:{}:{}\n", line.at(1), line.at(3), line.at(4));
            return;
        }
        PET_Ext_Time_Parts tmp;
        extract(tmp.frequency, line.at(2));
        PEAT_Rank num_ranks;
        extract(num_ranks, line.at(5));
        std::map<PEAT_Message_Size, PET_Ext_Time_Parts> &sizes = func_split_env[t][PET_Func_ID_Pair(func_id, parent_func_id)][num_ranks];
        for (PEAT_Num i = line_header; i < line_size; i += size_fields) {
            extract(tmp.message_size, line.at(i));
            extract(tmp.num_calls, line.at(i + 1));
            for (int part = 0; part < 4; part++) { // min, avg, median, max
                extract(tmp.time_parts[part].prolog, line.at(i + 2 + 2 * part));
                extract(tmp.time_parts[part].epilog, line.at(i + 3 + 2 * part));
            }
            sizes[tmp.message_size] = tmp;
        }
    } break;
    default:
        if (verbose >= 2)
            peat_print(stderr, "PET_Function_Splitter::parse. Tag is ignored: {} line {}\n", (int)event, line.to_string());
        break;
    }
}

PEAT_FREQ PET_Function_Splitter::get_cpu_freq(PEAT_FREQ freq) const
{
    if (cpu_frequency > 0)
        return cpu_frequency;
    return freq == 1000000000 ? trace_cpu_freq : freq; // as PET_Transport::get_cpu_freq_ratio()
}

PEAT_Ratio PET_Function_Splitter::get_ticks_ratio(PEAT_FREQ freq) const
{
    return (PEAT_Ratio)trace_timer_freq / (PEAT_Ratio)freq * ((PEAT_Ratio)get_cpu_freq(freq) / (PEAT_Ratio)trace_cpu_freq);
}

static PEAT_Bool is_transport_function(PEAT_MPI_Func_ID func_id)
{
    for (int c = PEAT_PROP_CLASS_PSM2; c <= PEAT_PROP_CLASS_OFI; c++)
        if (global_func_id.check_property(func_id, static_cast<PEAT_Property>(c)))
            return true;
    return false;
}

PEAT_Bool PET_Function_Splitter::get_record_cost(const PET_Func_ID_Pair &func_id_pair, PEAT_Clock &inner, PEAT_Clock &outer) const
{
    if (record_costs.empty())
        return false;
    std::map<PET_Func_ID_Pair, Record_Cost>::const_iterator it = record_costs.find(func_id_pair);
    if (it == record_costs.end())
        it = record_costs.find(PET_Func_ID_Pair(func_id_pair.id, TMPI_FUNC_ID_NONE));
    const PEAT_Bool named_only = is_transport_function(func_id_pair.id); // * is any MPI function: the records of the transport are cheaper
    if (it == record_costs.end() && !named_only)
        it = record_costs.find(PET_Func_ID_Pair(TMPI_FUNC_ID_NONE, func_id_pair.parent_id));
    if (it == record_costs.end() && !named_only)
        it = record_costs.find(PET_Func_ID_Pair(TMPI_FUNC_ID_NONE, TMPI_FUNC_ID_NONE));
    if (it == record_costs.end())
        return false;
    const PEAT_Ratio ratio = get_ticks_ratio(it->second.frequency);
    inner = (PEAT_Clock)((PEAT_Ratio)it->second.inner * ratio + 0.5);
    outer = (PEAT_Clock)((PEAT_Ratio)it->second.outer * ratio + 0.5);
    return true;
}

/* the pair, else the function called by itself, else by any other one; else MPI_Waitall for MPIC_Waitall; else the same on the memory of the node */
const PET_Function_Splitter::Ranks *PET_Function_Splitter::find_function(PET_Transports t, const PET_Func_ID_Pair &func_id_pair) const
{
    const std::map<PET_Func_ID_Pair, Ranks> &functions = func_split_env[t];
    std::map<PET_Func_ID_Pair, Ranks>::const_iterator it = functions.find(func_id_pair);
    if (it == functions.end())
        it = functions.find(PET_Func_ID_Pair(func_id_pair.id, func_id_pair.id));
    if (it == functions.end()) {
        it = functions.lower_bound(PET_Func_ID_Pair(func_id_pair.id, TMPI_FUNC_ID_NONE)); // pairs are sorted by the function first
        if (it != functions.end() && it->first.id != func_id_pair.id)
            it = functions.end();
    }
    if (it != functions.end())
        return &it->second;
    if (func_id_pair.id == MPIC_WAITALL_ID) // MPIR_Waitall does the work of both
        return find_function(t, PET_Func_ID_Pair(MPI_WAITALL_ID, MPI_WAITALL_ID));
    if (t == PET_TRANSPORT_HBM || t == PET_TRANSPORT_QPI || t == PET_TRANSPORT_SELF)
        return find_function(PET_TRANSPORT_DDR, func_id_pair);
    return NULL;
}

PEAT_Bool PET_Function_Splitter::get_func_split(PET_Transports t, const PET_Func_ID_Pair &func_id_pair, PEAT_Rank num_ranks, PEAT_Message_Size size, PET_Time_Parts &parts) const
{
    if (is_empty || t < 0 || t >= PET_TRANSPORT_MAX)
        return false;
    const Ranks *ranks = find_function(t, func_id_pair);
    if (ranks == NULL) {
#pragma omp critical(peat_func_split) // the events of different nodes are split in parallel
        missing[func_id_pair.id]++;
        return false;
    }
    // the nearest number of ranks measured, by ratio: the steps of a collective grow as its logarithm
    Ranks::const_iterator ranks_it = ranks->lower_bound(num_ranks);
    if (ranks_it == ranks->end())
        --ranks_it;
    else if (ranks_it != ranks->begin() && ranks_it->first != num_ranks) {
        Ranks::const_iterator below = ranks_it;
        --below;
        if ((PEAT_Float)num_ranks * num_ranks < (PEAT_Float)below->first * ranks_it->first)
            ranks_it = below;
    }
    // between two sizes: linear, outside of the measured ones: the last one
    const Sizes &sizes = ranks_it->second;
    Sizes::const_iterator above = sizes.lower_bound(size), below;
    if (above == sizes.end())
        --above;
    below = above;
    if (above != sizes.begin() && above->first > size)
        --below;
    int selected = 0; // PET_Ext_Time_Parts::time_parts
    switch (globals.transport_selector) {
    case PET_Transport_Selector_MIN:
        selected = 0;
        break;
    case PET_Transport_Selector_AVG:
        selected = 1;
        break;
    case PET_Transport_Selector_MEDIAN:
        selected = 2;
        break;
    case PET_Transport_Selector_MAX:
        selected = 3;
        break;
    }
    const PET_Time_Parts &low = below->second.time_parts[selected], &high = above->second.time_parts[selected];
    const PEAT_Ratio share = above->first > below->first ? (PEAT_Ratio)(size - below->first) / (PEAT_Ratio)(above->first - below->first) : 0.0;
    const PEAT_Ratio ratio = get_ticks_ratio(below->second.frequency);
    parts.prolog = (PEAT_Clock)((low.prolog + (high.prolog - low.prolog) * share) * ratio);
    parts.epilog = (PEAT_Clock)((low.epilog + (high.epilog - low.epilog) * share) * ratio);
    parts.meat = 0;
    return true;
}
