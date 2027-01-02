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

#include "pet_types.h"
#include "model_id.h"
#include "pet_parameters.h"
#include <cmath>
#include <map>
#include <string>

/* Prolog and epilog of the MPI calls, measured on a trace with transport records (pet -g) for the traces without them.
   The file:
     PEAT_RT_Profile_Info:key:value      where it was measured; cpu_freq (Hz) is used, the rest is for the reader
     PEAT_RT_Func_Split:transport:freq of the ticks:function:parent:ranks, then for each size
       size:number of calls:prolog:epilog (min):prolog:epilog (avg):prolog:epilog (median):prolog:epilog (max)
     PEAT_RT_Record_Cost:freq of the clocks:function:parent:inner:outer
       the tracer's cost of a record of the function inside a call of the parent (itself: a call of the application) that the stamps
       of the record miss, in clocks of the CPU it was measured on (freq is its cpu_freq); * is any function but the transport ones,
       which are named, with * for the parent: both parts of their cost are in the time of the call around them.
       inner: within the window of the call, by halves after its beginning and before its end (the clock is read there).
       outer: before the first and after the last stamp, it is in the time of the enclosing call.
       Measured apart, by comparing traced and untraced runs; pet -g copies these lines from the file it reads. A file may have
       nothing else.
   Prolog: cpu time before the first transfer, the records the call holds included down to it; epilog: after the last one.
   size is the larger one of the sent and the received; MPI_Start*, MPI_Wait* and MPI_Test* (transport
   PET_TRANSPORT_COLLECTIVE, ranks 0) have the number of requests there.
   The record that frees a request (MPID_Request_Release): epilog is the work of the progress on a short message that was there already,
   ranks are those of the collective the message belongs to. */
class PET_Function_Splitter
{
    int verbose;

  public:
    static constexpr PEAT_Num line_header = 6; // fields before the first size
    static constexpr PEAT_Num size_fields = 10; // fields of one size
    // timer_freq: of the ticks of the trace, cpu_freq: of the processor the trace was taken on
    // trace_info: the machine of the trace (PTP::get_trace_info()), compared with the one of the file
    PET_Function_Splitter(const PET_Parameters &glob, PEAT_FREQ timer_freq, PEAT_FREQ cpu_freq, const std::map<std::string, std::string> &trace_info);
    virtual ~PET_Function_Splitter();
    PEAT_Bool empty() const { return is_empty; }
    PEAT_FREQ get_cpu_frequency() const { return cpu_frequency; }
    const std::map<std::string, std::string> &get_info() const { return info; }
    // prolog and epilog on the processor of the trace, in its ticks; false: the profile does not have the function
    PEAT_Bool get_func_split(PET_Transports t, const PET_Func_ID_Pair &func_id_pair, PEAT_Rank num_ranks, PEAT_Message_Size size, PET_Time_Parts &parts) const;
    PEAT_Bool has_function(PET_Transports t, const PET_Func_ID_Pair &func_id_pair) const { return !is_empty && find_function(t, func_id_pair) != NULL; }
    struct Record_Cost {
        PEAT_FREQ frequency; // of the clocks
        PEAT_Clock inner, outer;
    };
    // in ticks of the trace, on its processor: of the pair, else of the function in any parent, else of any one in the parent, else of any; false: not in the file
    PEAT_Bool get_record_cost(const PET_Func_ID_Pair &func_id_pair, PEAT_Clock &inner, PEAT_Clock &outer) const;
    // clocks of the CPU it was measured on, whatever the frequency freq of the line
    PEAT_Clock get_cpu_clocks(PEAT_Clock clocks, PEAT_FREQ freq) const { return (PEAT_Clock)((PEAT_Ratio)clocks * (PEAT_Ratio)get_cpu_freq(freq) / (PEAT_Ratio)freq + 0.5); }
    const std::map<PET_Func_ID_Pair, Record_Cost> &get_record_costs() const { return record_costs; }

  private:
    void read_func_split_profile(const std::string &dir, const std::string &name);
    void parse(const String_Split &line);
    typedef std::map<PEAT_Message_Size, PET_Ext_Time_Parts> Sizes;
    typedef std::map<PEAT_Rank, Sizes> Ranks;
    const Ranks *find_function(PET_Transports t, const PET_Func_ID_Pair &func_id_pair) const;
    PET_Parameters globals;
    PEAT_FREQ trace_timer_freq, trace_cpu_freq;
    PEAT_Bool is_empty = true;
    mutable std::map<PEAT_MPI_Func_ID, PEAT_LNum> missing; // asked for but not in the file: number of calls
    std::string file_name;
    std::string file_dir;
    std::map<PET_Func_ID_Pair, Ranks> func_split_env[PET_TRANSPORT_MAX]; // by function, number of ranks, size
    // ticks of the profile (freq) -> ticks of the trace, the same number of clocks on its processor
    PEAT_Ratio get_ticks_ratio(PEAT_FREQ freq) const;
    PEAT_FREQ get_cpu_freq(PEAT_FREQ freq) const; // of the processor of the profile, freq: of the ticks of a line
    std::map<PET_Func_ID_Pair, Record_Cost> record_costs; // TMPI_FUNC_ID_NONE: any function
    std::map<std::string, std::string> info; // PEAT_RT_Profile_Info
    PEAT_FREQ cpu_frequency = 0;             // of the processor it was measured on, 0: the file does not tell
};

#endif // __FUNC_SPLIT_H__