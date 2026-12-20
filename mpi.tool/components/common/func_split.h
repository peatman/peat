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

#ifndef __FUNC_SPLIT_H__
#define __FUNC_SPLIT_H__

#include "common_types.h"
#include "model_id.h"
#include <cmath>
#include <map>
#include <string>

/* Prolog and epilog of the MPI calls, measured on a trace with transport records (pet -g) for the traces without them.
   The file:
     PEAT_RT_Profile_Info:key:value      where it was measured; cpu_freq (Hz) is used, the rest is for the reader
     PEAT_RT_Func_Split:transport:freq of the ticks:function:parent:ranks, then for each size
       size:number of calls:prolog:epilog (min):prolog:epilog (avg):prolog:epilog (median):prolog:epilog (max)
   Prolog: cpu time before the first transfer, the records the call holds included down to it; epilog: after the last one.
   size is the larger one of the sent and the received; MPI_Start*, MPI_Wait* and MPI_Test* (transport
   PEAT_TRANSPORT_COLLECTIVE, ranks 0) have the number of requests there. */
class PEAT_Function_Splitter
{
    int verbose;

  public:
    static const PEAT_Num line_header = 6; // fields before the first size
    static const PEAT_Num size_fields = 10; // fields of one size
    // timer_freq: of the ticks of the trace, cpu_freq: of the processor the trace was taken on
    // trace_info: the machine of the trace (PTP::get_trace_info()), compared with the one of the file
    PEAT_Function_Splitter(const Global_Parameters &glob, PEAT_FREQ timer_freq, PEAT_FREQ cpu_freq, const std::map<std::string, std::string> &trace_info);
    virtual ~PEAT_Function_Splitter();
    PEAT_Bool empty() const { return is_empty; }
    PEAT_FREQ get_cpu_frequency() const { return cpu_frequency; }
    const std::map<std::string, std::string> &get_info() const { return info; }
    // prolog and epilog on the processor of the trace, in its ticks; false: the profile does not have the function
    PEAT_Bool get_func_split(PEAT_Transports t, const PEAT_Func_ID_Pair &func_id_pair, PEAT_Rank num_ranks, PEAT_Message_Size size, PEAT_Time_Parts &parts) const;

  private:
    void read_func_split_profile(const std::string &dir, const std::string &name);
    void parse(const String_Split &line);
    typedef std::map<PEAT_Message_Size, PEAT_Ext_Time_Parts> Sizes;
    typedef std::map<PEAT_Rank, Sizes> Ranks;
    const Ranks *find_function(PEAT_Transports t, const PEAT_Func_ID_Pair &func_id_pair) const;
    Global_Parameters globals;
    PEAT_FREQ trace_timer_freq, trace_cpu_freq;
    PEAT_Bool is_empty = true;
    mutable std::map<PEAT_MPI_Func_ID, PEAT_LNum> missing; // asked for but not in the file: number of calls
    std::string file_name;
    std::string file_dir;
    std::map<PEAT_Func_ID_Pair, Ranks> func_split_env[PEAT_TRANSPORT_MAX]; // by function, number of ranks, size
    std::map<std::string, std::string> info; // PEAT_RT_Profile_Info
    PEAT_FREQ cpu_frequency = 0;             // of the processor it was measured on, 0: the file does not tell
};

#endif // __FUNC_SPLIT_H__