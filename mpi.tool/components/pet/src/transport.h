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

#ifndef __TRANSPORT_H__
#define __TRANSPORT_H__

#include "common_plain_types.h"
#include "model_id.h"
#include "pet_parameters.h"
#include "transenv.h"
#include <cmath>
#include <map>
#include <string>

class PET_Transport
{
    int verbose;
    Transport_Correction_Environment te_corr_orig[PET_TRANSPORT_MAX];
    Transport_Correction_Environment te_mod[PET_TRANSPORT_MAX];

  public:
    PET_Ext_Transport_Environment te_orig[PET_TRANSPORT_MAX];
    PEAT_Bool has_self = false; // the profile has the lines of PET_TRANSPORT_SELF
    PET_Parameters globals;
    std::map<PEAT_Num, std::map<PEAT_MPI_Func_ID, Function_Environment>> func_env; // either statistical or real
    PET_Transport(const PET_Parameters &glob, const PEAT_FREQ timeline_freq, const PEAT_FREQ trace_cpu_freq, const PEAT_FREQ target_cpu_freq);
    virtual ~PET_Transport();
    PET_Transport_Environment get_env(int which, PEAT_MPI_Func_ID func_id, PEAT_MPI_Func_ID parent_func_id, PEAT_Message_Size message_size, PEAT_Num numa_ppn, PET_Transport_Selector ts);
    PET_Transport_Environment cvt_env(const PET_Ext_Transport_Environment &evt_in, PET_Transport_Selector ts);

  private:
    void read_transport_profile(const std::string &dir, const std::string &name);
    void write_func_profile(const std::string &dir, const std::string &name) const;
    void parse(const String_Split &line, PEAT_Rank rank);
    void convert_profiles();
    void check_sizes(int which, const PET_Func_ID_Pair &func, const std::vector<PET_Ext_Transport_Environment> &sizes) const;
    PEAT_Ratio get_cpu_freq_ratio(const PET_Ext_Transport_Environment &profile) const;
    PEAT_FREQ timer_freq;              // ticks of the timelines
    PEAT_FREQ src_cpu_freq, tgt_cpu_freq; // processors of the trace and of the target
};

#endif // __TRANSPORT_H__