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

#include "transport.h"
#include "file_io.h"
#include "func_id.h"
#include "mpi_func_ids.h"
#include <cassert>

#define MEGABYTE (1000 * 1000)

// 1 sec = 2 700 000 000 TSC (if freq == 2.7GHz)
PET_Transport::PET_Transport(const PET_Parameters &glob, const PEAT_FREQ timeline_freq, const PEAT_FREQ trace_cpu_freq, const PEAT_FREQ target_cpu_freq) : verbose(glob.verbose)
{
    std::string file_name;
    std::string file_dir;
    globals = glob;
    file_dir = globals.input_path;
    file_name = globals.transport_file;
    timer_freq = timeline_freq;
    src_cpu_freq = trace_cpu_freq;
    tgt_cpu_freq = target_cpu_freq;
    if (file_name.find(DIR_DELIMITER) != std::string::npos) {
        file_dir.erase();
    } else {
        file_dir += DIR_DELIMITER;
    }
    if (verbose) {
        printf("Reading Transport Profile from %s %s\n", file_dir.c_str(), file_name.c_str());
    }
    read_transport_profile(file_dir, file_name);
}

void PET_Transport::read_transport_profile(const std::string &dir, const std::string &name)
{
    if (!name.empty()) {
        File_Storage_GZ tst_file(dir + name, PEAT_FIO_FLAG_READ | PEAT_FIO_FLAG_LAZY | PEAT_FIO_FLAG_ICLOSE, NULL, verbose);
        if (tst_file.is_file_good(0)) {
            String_Split lines;
            PEAT_Bool hasMoreLines = true;
            while (hasMoreLines) {
                hasMoreLines = tst_file.read_lines(lines, 0, ':');
                parse(lines, 0);
            }
        }
    } 
    has_self = te_orig[PET_TRANSPORT_SELF].initialized;
    if (!has_self) { // not measured: the memory of the node
        const PET_Transports memory = globals.HBM_enabled ? PET_TRANSPORT_HBM : PET_TRANSPORT_DDR;
        te_orig[PET_TRANSPORT_SELF] = te_orig[memory];
        te_orig[PET_TRANSPORT_SELF].t_id = PET_TRANSPORT_SELF;
        te_corr_orig[PET_TRANSPORT_SELF] = te_corr_orig[memory];
    }
    for (int i = 0; i < PET_TRANSPORT_MAX; i++) {
        if (!te_orig[i].initialized) {
            // create dummy transenv
            PET_Ext_Transport_Environment tmp;
            tmp.general_bw = DBL_MAX;
            tmp.cross_packet_delay = 0;
            tmp.packet_size = tmp.unit_size = INT_MAX; // avoid packet interleaving -> increase speed of 'estimation'
            tmp.is_parallel = true;
            tmp.initialized = true;
            tmp.frequency = timer_freq;
            tmp.t_id = (PET_Transports)i;
            te_orig[i] = tmp;
        }
    }
    convert_profiles();
}
/* the processor part of a transfer takes the same number of processor clocks everywhere, not the same time */
PEAT_Ratio PET_Transport::get_cpu_freq_ratio(const PET_Ext_Transport_Environment &profile) const
{
    PEAT_FREQ profile_cpu_freq = profile.cpu_frequency;
    if (profile_cpu_freq <= 0) // ticks of a nanosecond timer do not tell the processor: taken for the one of the trace
        profile_cpu_freq = profile.frequency == 1000000000 ? src_cpu_freq : profile.frequency;
    return (PEAT_Ratio)profile_cpu_freq / (PEAT_Ratio)tgt_cpu_freq;
}
/* get_env() searches a line 81 by the size: they have to grow, the last element is that of rts/cts/ack, its size is -1 */
void PET_Transport::check_sizes(int which, const PET_Func_ID_Pair &func, const std::vector<PET_Ext_Transport_Environment> &sizes) const
{
    std::string reason;
    if (sizes.back().message_size != PET_CONTROL_SIZE)
        reason = peat_format("the last size is {}, not -1", sizes.back().message_size);
    for (size_t i = 0; i + 1 < sizes.size() && reason.empty(); i++) {
        if (sizes[i].message_size < 0 || (i > 0 && sizes[i].message_size <= sizes[i - 1].message_size))
            reason = peat_format("element {} has the size {}{}", i + 1, sizes[i].message_size, i > 0 ? " after " + std::to_string(sizes[i - 1].message_size) : "");
    }
    if (reason.empty())
        return;
    peat_throw_error(peat_format("The transport profile {}, transport {}, line 81 of {} called by {}: {}. The sizes have to grow and to end with -1, one line per pair of functions.\n", globals.transport_file, which, global_func_id.name_by_idx(func.id), global_func_id.name_by_idx(func.parent_id), reason).c_str());
}
void PET_Transport::convert_profiles()
{
    PEAT_Ratio cpi_ratio = 1.0 / globals.MPI_CPI_ratio;
    for (int i = 0; i < PET_TRANSPORT_MAX; i++) {
        PET_Ext_Transport_Environment &cte_orig = te_orig[i];
        Transport_Correction_Environment &cte_mod = te_mod[i];
        if (cte_orig.initialized) {
            PEAT_Ratio freq_ratio = (PEAT_Float)timer_freq / (PEAT_Float)cte_orig.frequency;
            const PEAT_Ratio cpu_ratio = get_cpu_freq_ratio(cte_orig) * cpi_ratio;
            PET_Func_ID_Pair fid_pair;
            if (te_corr_orig[i].corrections.empty()) {
                cte_mod.corrections[fid_pair].resize(1);
                cte_mod.corrections[fid_pair][0].message_size = 0;
                cte_mod.corrections[fid_pair][0].general_bw = (PEAT_BW)cte_orig.general_bw / freq_ratio;
                cte_mod.corrections[fid_pair][0].general_lat = (PET_LAT)(cte_orig.general_lat * freq_ratio);
                assert(cte_mod.corrections[fid_pair][0].general_bw > 0);
                assert(cte_mod.corrections[fid_pair][0].general_lat >= 0);
                cte_mod.corrections[fid_pair][0].right_ratio = cte_orig.right_ratio;
                cte_mod.corrections[fid_pair][0].left_ratio = cte_orig.left_ratio;
                cte_mod.corrections[fid_pair][0].right_ratio_num = cte_orig.right_ratio_num;
                cte_mod.corrections[fid_pair][0].right_ratio = cte_orig.right_ratio;

                cte_mod.corrections[fid_pair][0].cross_packet_delay = (PEAT_Float)(cte_orig.cross_packet_delay * freq_ratio);
                cte_mod.corrections[fid_pair][0].frequency = timer_freq;
                cte_mod.corrections[fid_pair][0].min_pre_delay = (PET_LAT)(cte_orig.min_pre_delay * freq_ratio * cpu_ratio);
                cte_mod.corrections[fid_pair][0].min_post_delay = (PET_LAT)(cte_orig.min_post_delay * freq_ratio * cpu_ratio);
                cte_mod.corrections[fid_pair][0].avg_pre_delay = (PET_LAT)(cte_orig.avg_pre_delay * freq_ratio * cpu_ratio);
                cte_mod.corrections[fid_pair][0].avg_post_delay = (PET_LAT)(cte_orig.avg_post_delay * freq_ratio * cpu_ratio);
                cte_mod.corrections[fid_pair][0].median_pre_delay = (PET_LAT)(cte_orig.median_pre_delay * freq_ratio * cpu_ratio);
                cte_mod.corrections[fid_pair][0].median_post_delay = (PET_LAT)(cte_orig.median_post_delay * freq_ratio * cpu_ratio);
                cte_mod.corrections[fid_pair][0].max_pre_delay = (PET_LAT)(cte_orig.max_pre_delay * freq_ratio * cpu_ratio);
                cte_mod.corrections[fid_pair][0].max_post_delay = (PET_LAT)(cte_orig.max_post_delay * freq_ratio * cpu_ratio);
                cte_mod.corrections[fid_pair][0].t_id = cte_orig.t_id;
                cte_mod.corrections[fid_pair][0].initialized = true;
            } else {
                for (std::map<PET_Func_ID_Pair, std::vector<PET_Ext_Transport_Environment>>::const_iterator corr_func_it = te_corr_orig[i].corrections.cbegin(); corr_func_it != te_corr_orig[i].corrections.cend(); ++corr_func_it) {
                    check_sizes(i, corr_func_it->first, corr_func_it->second);
                    cte_mod.corrections[corr_func_it->first].reserve(corr_func_it->second.size());
                    for (std::vector<PET_Ext_Transport_Environment>::const_iterator size_it = corr_func_it->second.cbegin(); size_it != corr_func_it->second.cend(); ++size_it) {
                        PET_Ext_Transport_Environment tmp;
                        // ratio between the ticks of the timelines and those of the correction
                        PEAT_Ratio freq_s_ratio = (PEAT_Float)timer_freq / (PEAT_Float)size_it->frequency;
                        tmp.message_size = size_it->message_size;
                        tmp.general_bw = (PEAT_BW)cte_orig.general_bw * (size_it->general_bw) / freq_s_ratio;
                        tmp.general_lat = __max__((PET_LAT)(cte_orig.general_lat * (size_it->mult_lat) * freq_s_ratio), (PET_LAT)1); // 1 ns may be less than a tick after the conversions
                        tmp.cross_packet_delay = (PEAT_Float)(cte_orig.cross_packet_delay * freq_ratio * cpu_ratio);
                        tmp.min_pre_delay = (PET_LAT)(size_it->min_pre_delay * freq_s_ratio * cpu_ratio);
                        tmp.min_post_delay = (PET_LAT)(size_it->min_post_delay * freq_s_ratio * cpu_ratio);
                        tmp.avg_pre_delay = (PET_LAT)(size_it->avg_pre_delay * freq_s_ratio * cpu_ratio);
                        tmp.avg_post_delay = (PET_LAT)(size_it->avg_post_delay * freq_s_ratio * cpu_ratio);
                        tmp.median_pre_delay = (PET_LAT)(size_it->median_pre_delay * freq_s_ratio * cpu_ratio);
                        tmp.median_post_delay = (PET_LAT)(size_it->median_post_delay * freq_s_ratio * cpu_ratio);
                        tmp.max_pre_delay = (PET_LAT)(size_it->max_pre_delay * freq_s_ratio * cpu_ratio);
                        tmp.max_post_delay = (PET_LAT)(size_it->max_post_delay * freq_s_ratio * cpu_ratio);
                        tmp.left_ratio_num = cte_orig.left_ratio_num;
                        tmp.right_ratio_num = cte_orig.right_ratio_num;
                        tmp.left_ratio = cte_orig.left_ratio;
                        tmp.right_ratio = cte_orig.right_ratio;
                        tmp.frequency = timer_freq;
                        tmp.t_id = cte_orig.t_id;
                        tmp.initialized = true;
                        assert(tmp.general_bw > 0);
                        assert(tmp.general_lat > 0);
                        cte_mod.corrections[corr_func_it->first].push_back(tmp);
                    }
                }
            }
        }
    }
}
PET_Transport_Environment PET_Transport::cvt_env(const PET_Ext_Transport_Environment &evt_in, PET_Transport_Selector ts)
{
    PET_Transport_Environment evt_out = evt_in;
    switch (ts) {
    case PET_Transport_Selector_MIN:
        evt_out.pre_delay = evt_in.min_pre_delay;
        evt_out.post_delay = evt_in.min_post_delay;
        break;
    case PET_Transport_Selector_AVG:
        evt_out.pre_delay = evt_in.avg_pre_delay;
        evt_out.post_delay = evt_in.avg_post_delay;
        break;
    case PET_Transport_Selector_MEDIAN:
        evt_out.pre_delay = evt_in.median_pre_delay;
        evt_out.post_delay = evt_in.median_post_delay;
        break;
    case PET_Transport_Selector_MAX:
        evt_out.pre_delay = evt_in.max_pre_delay;
        evt_out.post_delay = evt_in.max_post_delay;
        break;
    }
    return evt_out;
}

PET_Transport_Environment PET_Transport::get_env(int which, PEAT_MPI_Func_ID func_id, PEAT_MPI_Func_ID parent_func_id, PEAT_Message_Size message_size, PEAT_Num numa_ppn, PET_Transport_Selector ts)
{
    // the pair, else the function called by itself, else by any other one, else the line of all functions
    const std::map<PET_Func_ID_Pair, std::vector<PET_Ext_Transport_Environment>> &corrections = te_mod[which].corrections;
    std::map<PET_Func_ID_Pair, std::vector<PET_Ext_Transport_Environment>>::const_iterator it = corrections.find(PET_Func_ID_Pair(func_id, parent_func_id));
    if (it == corrections.end())
        it = corrections.find(PET_Func_ID_Pair(func_id, func_id));
    if (it == corrections.end())
        it = corrections.find(PET_Func_ID_Pair(func_id, TMPI_FUNC_ID_NONE));
    if (it == corrections.end())
        it = corrections.find(PET_Func_ID_Pair(TMPI_FUNC_ID_NONE, TMPI_FUNC_ID_NONE));
    if (it == corrections.end() || it->second.empty()) {
        peat_throw_error(peat_format("The transport profile {}, transport {}: no line for {} called by {} and no line of all functions (0:0).\n", globals.transport_file, which, global_func_id.name_by_idx(func_id), global_func_id.name_by_idx(parent_func_id)).c_str());
    }
    const std::vector<PET_Ext_Transport_Environment> &working_list = it->second; // sorted by the size, see check_sizes()
    if (message_size < 0) // rts, cts and ack are handled separatelly
        return cvt_env(working_list.back(), ts);
    if (working_list.size() <= 2)
        return cvt_env(working_list.front(), ts);
    PEAT_Signed_Num start = 0, stop = (PEAT_Signed_Num)working_list.size() - 2; // size-1 is special for rts/cts/ack
    if (working_list.at(stop).message_size < message_size) {
        start = stop;
    } else if (working_list.at(start).message_size > message_size) {
        stop = start;
    }
    while (stop - start > 1) {
        PEAT_Signed_Num index = (start + stop) / 2;
        if (working_list.at(index).message_size > message_size) {
            stop = index;
            if (stop <= start) {
                stop = start;
            }
            continue;
        }
        if (working_list.at(index).message_size < message_size) {
            start = index;
            if (start >= stop) {
                start = stop;
            }
            continue;
        }
        start = stop = index;
    };
    // here we have stop=start+k(k=0 or 1)
    // let's interpolate
    PET_Ext_Transport_Environment rt = working_list.at(start);
    PET_Ext_Transport_Environment rp = working_list.at(stop);
    PEAT_Message_Size distance = rp.message_size - rt.message_size;
    if (distance > 0) {
        PEAT_Ratio r = 1.0 - ((PEAT_Ratio)message_size - (PEAT_Ratio)rt.message_size) / (PEAT_Ratio)distance;
        rt *= r;
        rp *= (1.0 - r);
        rt += rp;
    }
    switch (ts) {
    case PET_Transport_Selector_MIN:
        rt.pre_delay = rt.min_pre_delay;
        rt.post_delay = rt.min_post_delay;
        break;
    case PET_Transport_Selector_AVG:
        rt.pre_delay = rt.avg_pre_delay;
        rt.post_delay = rt.avg_post_delay;
        break;
    case PET_Transport_Selector_MEDIAN:
        rt.pre_delay = rt.median_pre_delay;
        rt.post_delay = rt.median_post_delay;
        break;
    case PET_Transport_Selector_MAX:
        rt.pre_delay = rt.max_pre_delay;
        rt.post_delay = rt.max_post_delay;
        break;
    }
    // The ranks of one numa node share its bandwidth, although their transfers should not disturb each other: it was seen to
    // change with their number. The factor is left_ratio at left_ratio_num ranks, right_ratio at right_ratio_num, linear in
    // between; outside of the measured numbers it stays that of the nearest one.
    const PEAT_Ratio left_num = (PEAT_Ratio)rt.left_ratio_num, right_num = (PEAT_Ratio)rt.right_ratio_num;
    PEAT_Ratio rank_ratio = rt.right_ratio;
    if ((PEAT_Ratio)numa_ppn < right_num) {
        rank_ratio = rt.left_ratio;
        if ((PEAT_Ratio)numa_ppn > left_num)
            rank_ratio += (rt.right_ratio - rt.left_ratio) * ((PEAT_Ratio)numa_ppn - left_num) / (right_num - left_num);
    }
    rt.general_bw *= rank_ratio;
    return rt;
}

void PET_Transport::parse(const String_Split &line, PEAT_Rank rank)
{
    if (line.size() < 2) {
        return;
    }
    PEAT_Record_Type event = PEAT_RT_Remark;
    extract(event, line.at(0));
    switch (event) {
    case PEAT_RT_TRANSPORT_Vars:
        // PEAT_RT_TRANSPORT_Vars:id:freq:bw(bytes/clock):latency:pre-delay:cross-packet-delay:post-delay
        {
            int id = PEAT_INVALID_INDEX;
            extract(id, line.at(1));
            PET_Ext_Transport_Environment tmp;
            PEAT_FREQ bwlat_frequency;
            extract(tmp.is_parallel, line.at(2));
            extract(tmp.packet_size, line.at(3));
            extract(tmp.unit_size, line.at(4));
            extract(tmp.chain_num, line.at(5));
            extract(tmp.frequency, line.at(6));
            extract(bwlat_frequency, line.at(7));
            PEAT_Ratio r = (PEAT_Ratio)bwlat_frequency / (PEAT_Ratio)tmp.frequency;
            extract(tmp.general_bw, line.at(8));
            extract(tmp.general_lat, line.at(9));
            // both are given in the clocks of bwlat_frequency: there are fewer bytes in a shorter tick, but more ticks in a latency
            tmp.general_bw = (PEAT_BW)(tmp.general_bw * r);
            tmp.general_lat = (PET_LAT)(tmp.general_lat / r);
            extract(tmp.left_ratio_num, line.at(10));
            extract(tmp.left_ratio, line.at(11));
            extract(tmp.right_ratio_num, line.at(12));
            extract(tmp.right_ratio, line.at(13));

            extract(tmp.cross_packet_delay, line.at(14));
            extract(tmp.min_pre_delay, line.at(15));
            extract(tmp.min_post_delay, line.at(16));
            extract(tmp.avg_pre_delay, line.at(17));
            extract(tmp.avg_post_delay, line.at(18));
            extract(tmp.median_pre_delay, line.at(19));
            extract(tmp.median_post_delay, line.at(20));
            extract(tmp.max_pre_delay, line.at(21));
            extract(tmp.max_post_delay, line.at(22));
            if (line.size() > 23)
                extract(tmp.cpu_frequency, line.at(23));
            if (line.size() > 24)
                extract(tmp.eager_threshold, line.at(24));
            if (line.size() > 25) {
                int copied_by = PET_COPIED_BY_ADAPTER;
                extract(copied_by, line.at(25));
                if (copied_by < PET_COPIED_BY_ADAPTER || copied_by >= PET_COPIED_BY_MAX) {
                    peat_print(stderr, "Transport profile, transport {}: who copies the data is 0 (nobody's CPU), 1 (the receiver's) or 2 (the sender's), not {}. 0 is taken.\n", id, copied_by);
                    copied_by = PET_COPIED_BY_ADAPTER;
                }
                tmp.copied_by = (PET_Copied_By)copied_by;
            }
            if (line.size() > 26) {
                int at_once = 0;
                extract(at_once, line.at(26));
                tmp.data_at_once = at_once != 0;
                if (tmp.data_at_once && id != PET_TRANSPORT_NIC) {
                    peat_print(stderr, "Transport profile, transport {}: only a network sends the data of large messages at once, RTS and CTS are taken.\n", id);
                    tmp.data_at_once = false;
                }
            }
            if (line.size() > 27)
                extract(tmp.pair_num, line.at(27));
            tmp.initialized = true;
            tmp.t_id = (PET_Transports)id;
            te_orig[id] = tmp;
        }
        break;
    case PEAT_RT_TRANSPORT_Correction_Vars:
        // PEAT_RT_TRANSPORT_Vars:id:freq:bw(bytes/clock):latency:pre-delay:cross-packet-delay:post-delay
        {
            int id = PEAT_INVALID_INDEX;
            extract(id, line.at(1));
            PEAT_Signed_Num line_size = line.size();
            PET_Ext_Transport_Environment tmp;
            extract(tmp.frequency, line.at(2));
            PEAT_MPI_Func_ID func_id, parent_func_id;
            extract(func_id, line.at(3), 10, false);
            extract(parent_func_id, line.at(4), 10, false);
            if (func_id == 0) {
                func_id = global_func_id.idx_by_name(line.at(3));
            }
            if (parent_func_id == 0) {
                parent_func_id = global_func_id.idx_by_name(line.at(4));
            }
            PET_Func_ID_Pair fid_pair(func_id, parent_func_id);
            for (PEAT_Signed_Num i = 5; i < line_size; i += 11) {
                extract(tmp.message_size, line.at(i));
                extract(tmp.general_bw, line.at(i + 1));
                extract(tmp.mult_lat, line.at(i + 2));
                extract(tmp.min_pre_delay, line.at(i + 3));
                extract(tmp.min_post_delay, line.at(i + 4));
                extract(tmp.avg_pre_delay, line.at(i + 5));
                extract(tmp.avg_post_delay, line.at(i + 6));
                extract(tmp.median_pre_delay, line.at(i + 7));
                extract(tmp.median_post_delay, line.at(i + 8));
                extract(tmp.max_pre_delay, line.at(i + 9));
                extract(tmp.max_post_delay, line.at(i + 10));
                te_corr_orig[id].corrections[fid_pair].push_back(tmp);
            }
        }
        break;
    case PEAT_RT_Func_Dev: {
    } break;
    default:
        if (verbose >= 2)
            peat_print(stderr, "PET_Transport::parse. Tag is ignored: {} line {}\n", (int)event, line.to_string());
        break;
    }
    return;
}

void PET_Transport::write_func_profile(const std::string &dir, const std::string &name) const
{
    std::string full_name = dir + name;
    std::map<PEAT_Rank, std::string> out;
    out[0] = full_name;
    File_Storage_GZ out_file(out, PEAT_FIO_FLAG_WRITE);
    for (std::map<PEAT_Num, std::map<PEAT_MPI_Func_ID, Function_Environment>>::const_iterator mode_it = func_env.cbegin(); mode_it != func_env.cend(); ++mode_it) {
        for (std::map<PEAT_MPI_Func_ID, Function_Environment>::const_iterator func_env_it = mode_it->second.cbegin(); func_env_it != mode_it->second.cend(); ++func_env_it) {
            out_file.puts(0, peat_format("{}:{}:{}:{}:{}:{}:{}:{}:{}:{}\n", (int)PEAT_RT_Func_Dev, mode_it->first, (int)func_env_it->first,
                                         global_func_id.name_by_idx(func_env_it->first),
                                         func_env_it->second.entry.min, func_env_it->second.entry.max, func_env_it->second.entry.avg,
                                         func_env_it->second.exit.min, func_env_it->second.exit.max, func_env_it->second.exit.avg));
        }
    }
}

PET_Transport::~PET_Transport()
{
    std::string file_name;
    std::string file_dir;
    file_dir = globals.input_path;
    file_name = globals.transport_file;

    std::string::size_type pos = file_name.rfind(DIR_DELIMITER);
    if (pos != std::string::npos) {
        file_name.erase(0, pos);
    } else {
        file_dir += DIR_DELIMITER;
    }
    write_func_profile(file_dir, file_name + ".stat");
}
