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

#ifndef __TRANSENV_H__
#define __TRANSENV_H__
#include "pet_types.h"
#include "limits.h"

enum PET_Transports {
    PET_TRANSPORT_DDR = 0,
    PET_TRANSPORT_HBM,
    PET_TRANSPORT_QPI,
    PET_TRANSPORT_NIC,
    PET_TRANSPORT_COLLECTIVE,
    PET_TRANSPORT_SELF, // messages of a rank to itself: its processor copies them into the cells of the queue and out of them
    PET_TRANSPORT_MAX
};
inline PET_Transports t_inc(PET_Transports s)
{
    int s_inc = static_cast<int>(s);
    s_inc++;
    return static_cast<PET_Transports>(s_inc);
}
// which of the measured times of a profile is used
enum PET_Transport_Selector {
    PET_Transport_Selector_MIN,
    PET_Transport_Selector_AVG,
    PET_Transport_Selector_MEDIAN,
    PET_Transport_Selector_MAX
};

// whose processor copies the data of a rendezvous message, one message after another (the last field of line 80 of a profile)
enum PET_Copied_By {
    PET_COPIED_BY_ADAPTER = 0, // nobody's
    PET_COPIED_BY_RECEIVER = 1,
    PET_COPIED_BY_SENDER = 2,
    PET_COPIED_BY_MAX
};
struct PET_Transport_Environment {
    PEAT_FREQ frequency = PEAT_INVALID_CLOCK; //(in Hz) of the ticks
                              // all times below are in ticks
    PEAT_BW general_bw = 0.0;
    PET_LAT general_lat = 0;
    PEAT_Float cross_packet_delay = PEAT_INVALID_CLOCK;
    PET_LAT pre_delay = 0;
    PET_LAT post_delay = 0;
    PET_Transports t_id = PET_TRANSPORT_MAX;
    PEAT_MPI_Func_ID func_id = TMPI_FUNC_ID_NONE;
    PEAT_Bool initialized = false;
    PEAT_Signed_Num is_parallel = 0;
    PEAT_Signed_Num unit_size = 0;
    PEAT_Signed_Num packet_size = 0;
    PEAT_Signed_Num chain_num = 0;
    PEAT_Clock get_cpu_times() const
    {
        return (PEAT_Clock)(pre_delay + post_delay);
    };
};
struct PET_Ext_Transport_Environment : public PET_Transport_Environment {
    PEAT_FREQ cpu_frequency = 0; // of the processor the profile was measured on, 0: the profile does not tell
    PEAT_Message_Size eager_threshold = 0; // messages of this size and longer go by rendezvous, 0: the profile does not tell
    PET_Copied_By copied_by = PET_COPIED_BY_ADAPTER; // the data of a rendezvous message
    PEAT_Bool data_at_once = false; // the data of such a message goes without RTS and CTS, its send ends with the answer of the receiver
    PEAT_Num pair_num = 0; // messages of one rank to another that share the channel at once, 0: any number, 1: they go one after another, as in one connection
    PEAT_MPI_Message message_size;
    PEAT_Ratio mult_lat = 0.0;
    PET_LAT min_pre_delay = 0;
    PET_LAT min_post_delay = 0;
    PET_LAT max_pre_delay = 0;
    PET_LAT max_post_delay = 0;
    PET_LAT avg_pre_delay = 0;
    PET_LAT avg_post_delay = 0;
    PET_LAT median_pre_delay = 0;
    PET_LAT median_post_delay = 0;
    PEAT_Ratio left_ratio = 1.00;
    PEAT_Ratio right_ratio = 1.00;
    PEAT_Num left_ratio_num = 0;
    PEAT_Num right_ratio_num = 1;
    PET_Ext_Transport_Environment &operator+=(PET_Ext_Transport_Environment &r)
    {
        general_bw += r.general_bw;
        general_lat += r.general_lat;
        cross_packet_delay += r.cross_packet_delay;
        min_pre_delay += r.min_pre_delay;
        min_post_delay += r.min_post_delay;
        avg_pre_delay += r.avg_pre_delay;
        avg_post_delay += r.avg_post_delay;
        max_pre_delay += r.max_pre_delay;
        max_post_delay += r.max_post_delay;
        median_pre_delay += r.median_pre_delay;
        median_post_delay += r.median_post_delay;
        return *this;
    }
    PET_Ext_Transport_Environment &operator*=(PEAT_Ratio r)
    {
        general_bw = (PEAT_BW)(general_bw * r);
        general_lat = (PET_LAT)(general_lat * r);
        cross_packet_delay = (PEAT_Float)(cross_packet_delay * r);
        min_pre_delay = (PET_LAT)(min_pre_delay * r);
        min_post_delay = (PET_LAT)(min_post_delay * r);
        avg_pre_delay = (PET_LAT)(avg_pre_delay * r);
        avg_post_delay = (PET_LAT)(avg_post_delay * r);
        max_pre_delay = (PET_LAT)(max_pre_delay * r);
        max_post_delay = (PET_LAT)(max_post_delay * r);
        median_pre_delay = (PET_LAT)(median_pre_delay * r);
        median_post_delay = (PET_LAT)(median_post_delay * r);
        return *this;
    }
};
struct Transport_Correction_Environment {
    std::map<PET_Func_ID_Pair, std::vector<PET_Ext_Transport_Environment>> corrections;
};

struct peat_func_env_stat {
    PEAT_Clock min = LLONG_MAX, max = 0, sum = 0, avg = 0, num = 0;
    void fill(PEAT_Clock duration)
    {
        num++;
        sum += duration;
        avg = sum / num;
        if (max < duration)
            max = duration;
        if (min > duration)
            min = duration;
    }
};
struct Function_Environment {
    peat_func_env_stat entry, exit;
};
#endif // __TRANSENV_H__