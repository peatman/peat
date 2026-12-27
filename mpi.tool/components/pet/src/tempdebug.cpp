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
#include <set>
#include <stdexcept>

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>

#ifdef PEAT_MPI
#include <mpi.h>
#endif
#include "pet_core.h"
#include "pet_event.h"
#include "te_timeline.h"
#include <stdio.h>
static const char *ee_event_info[] = {
    "EET_NONE",
    "EET_FUNC_START",
    "EET_FUNC_END",
    "EET_RTS",
    "EET_RTS_RECV_NOTIFY",
    "EET_RTS_RECV",
    "EET_CTS",
    "EET_CTS_RECV_NOTIFY",
    "EET_CTS_RECV",
    "EET_MSG_TX",
    "EET_MSG_RECV_NOTIFY",
    "EET_MSG_RECV",
    "EET_ACK",
    "EET_ACK_RECV_NOTIFY",
    "EET_ACK_RECV",
    "EET_NOTIFY",
    "EET_CHILD_COMPLETED",
    "EET_PROGRESS_NOTIFY",
    "EET_MAX"};
static const char *te_event_info[] = {
    "None",
    "RTS",
    "RTS_R",
    "CTS",
    "CTS_R",
    "TX",
    "RX",
    "ACK",
    "ACK_R",
    "MAX"};

void pet_throw_error(const void *pet_core_ptr, const void *event_ptr, const void *aux_event_ptr, const char *str)
{
    const PET_Core *pet_core = static_cast<const PET_Core *>(pet_core_ptr);
    const PET_Event *event = static_cast<const PET_Event *>(event_ptr);
    const TE_Event *te_event = static_cast<const TE_Event *>(aux_event_ptr);
    const Estimation_Event *ee_event = static_cast<const Estimation_Event *>(aux_event_ptr);
    fprintf(stderr, "%s", str);
    exit(1);
}
static std::map<std::string, PEAT_LNum> warnings_given; // text -> times
void pet_warning(const void *pet_core_ptr, const void *event_ptr, const char *str)
{
    const PET_Core *pet_core = static_cast<const PET_Core *>(pet_core_ptr);
    const PET_Event *event = static_cast<const PET_Event *>(event_ptr);
    PEAT_LNum times;
#pragma omp critical(pet_warnings)
    times = ++warnings_given[str];
    if (times == 1 || (pet_core && pet_core->is_verbose())) // a text once, the rest is counted: pet_print_repeated_warnings()
        fputs(str, stderr);
}
void pet_print_repeated_warnings()
{
    for (std::map<std::string, PEAT_LNum>::const_iterator it = warnings_given.begin(); it != warnings_given.end(); ++it)
        if (it->second > 1)
            fprintf(stderr, "Given %lld times: %s", it->second, it->first.c_str());
    warnings_given.clear();
}

void Estimation_Event::print(FILE *fp, const char *str)
{
    fprintf(fp, str);
    fprintf(fp, " %s:%p:%lld:%lld", ee_event_info[(int)type], this, start, order_id);
    if (owner) {
        fprintf(fp, " -o- %s:%d(%d):%s:%lld -s- %s:%d(%d):%s:%lld", global_func_id.name_by_idx(owner->func_id), owner->rank, owner->thread_id, owner->ids_str().c_str(), owner->remaining_ee_events,
                global_func_id.name_by_idx(submiter->func_id), submiter->rank, submiter->thread_id, submiter->ids_str().c_str(), submiter->remaining_ee_events);
    }
    if (info.owner) {
        info.print(fp, " <-> ");
    } else {
        fprintf(fp, "\n");
    }
    fflush(fp);
}
void TE_Event::print(FILE *fp, const char *str)
{
    fprintf(fp, str);
    fprintf(fp, " %s:%lld:%lld:%lld:%p:%lld:%lld:%lld:%lld:%lld:%lld", te_event_info[(int)type], size, num_units, remainder, this, order_id, global_order_id, completed_id, uniq_id, start, finish);
    if (owner) {
        fprintf(fp, " -o- %s:%d(%d):%s:", global_func_id.name_by_idx(owner->func_id), owner->rank, owner->thread_id, owner->ids_str().c_str());
    }
    fprintf(fp, " \n");
    fflush(fp);
}

const PEAT_Ratio round_val = 0.9;
std::map<PEAT_Message_Size, PET_Transport_Environment> envs[PET_Transport_Selector_MAX + 1];

#define fwd_scale_cpu_time (0.9)
#define bwd_scale_cpu_time (1.0 - fwd_scale_cpu_time)
#define RDV_SCALE_FACTOR_1 1.0
#define RDV_SCALE_FACTOR_2 1.0
PEAT_Message_Size get_effective_size(PET_Transports t, PEAT_Message_Size message_size)
{
    switch (t) {
    case PET_TRANSPORT_DDR:
    case PET_TRANSPORT_HBM:
    case PET_TRANSPORT_QPI:
        if (message_size <= 64)
            return 64;
        return message_size - message_size % 64 + 64 * ((message_size % 64) > 0);
        break;
    case PET_TRANSPORT_NIC:
        if (message_size < 8)
            return 8;
        if (message_size <= 64)
            return 64;
        // message_size += 56;
        return message_size - message_size % 64 + 64 * ((message_size % 64) > 0);
        break;
    default:
        assert(0);
    }
    return message_size;
}
struct PET_Transport_Time {
    PEAT_Clock time = 0;
    PEAT_Bool is_acked = false;
};
#if 0
void PET_Core::write_transport_profile(const std::string &name, const Event_Set_Stat::t_stat_type type)
{
	std::map<PEAT_Rank, std::string> file_name;
	file_name[0] = name;
	File_Storage_GZ profile_file(file_name, PEAT_FIO_FLAG_WRITE , globals.verbose);
	if (!profile_file.is_file_good(0)) {
		pet_throw_error(NULL, NULL, NULL, peat_format("Can't open file (to write) {}\n", name).c_str());
	}
	gzFile prof_file_ptr = profile_file.get_file_ptr(0);
	PEAT_BW ideal_bw_corrected = PEAT_INVALID_CLOCK;
	start_over:
	for ( PET_Transports t = PET_TRANSPORT_DDR; t < PET_TRANSPORT_MAX; t = t_inc( t ) ) {
		if ( t == PET_TRANSPORT_COLLECTIVE ) continue;
		std::map<PET_Func_ID_Pair, std::map<PEAT_Rank, std::map<PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat> > > > >&stat_local =  stat.get_ts_fs_stat( type,t );
		if ( stat_local.empty() ) continue;
		std::map<PET_Func_ID_Pair, std::map < PEAT_Message_Size, MPI_Event_Stat> > working_set;
		PEAT_BW ideal_bw = 0;
		PEAT_Clock general_lat = 20;
		PEAT_Bool is_smp = true;
		PEAT_Num numa_ppn = ptp->get_numa_pp( 0, 0);
		PET_Transport_Environment  env_t=transport->get_env( t, stat_local.cbegin()->first.id, stat_local.cbegin()->first.parent_id, 0, numa_ppn, globals.transport_selector );
		switch ( t ) {
			case PET_TRANSPORT_DDR:
				general_lat = 20;
				is_smp = true;
				break;
			case PET_TRANSPORT_HBM:
				general_lat = 20;
				is_smp = true;
				break;
			case PET_TRANSPORT_QPI:
				general_lat = 20;
				is_smp = true;
				break;
			case PET_TRANSPORT_NIC:
				general_lat = 20;
				is_smp = false;
				break;
			default:assert( 0 );
		}
		ideal_bw = env_t.general_bw;
		if ( ideal_bw_corrected > 0 )ideal_bw = ideal_bw_corrected;
		//ideal_bw = ideal_bw * 1000000000 / ptp->get_trace_freq(0);
		std::map < PET_Func_ID_Pair, std::vector<PEAT_Message_Size>> switchover_threshold;
		std::map < PET_Func_ID_Pair, std::vector<PEAT_Clock>> cpu_times;
		std::map < PET_Func_ID_Pair, std::vector < PEAT_Message_Size >> degradation_thresholds;
		std::map < PET_Func_ID_Pair, std::vector < PEAT_BW>> degradation_bw;
		std::map < PET_Func_ID_Pair, PEAT_BW > top_bw;
		std::map < PET_Func_ID_Pair, PEAT_Message_Size > ms_threshold;
		std::map < PET_Func_ID_Pair, std::map< PEAT_Message_Size,PET_Transport_Time>> transport_times;
#define CUT_THRESHOLD (1.5)

		for ( std::map < PET_Func_ID_Pair, std::map<PEAT_Rank, std::map<PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat> > > > >::const_iterator func_stat_it = stat_local.cbegin(); func_stat_it != stat_local.cend(); ++func_stat_it ) {
			PEAT_Clock last_cpu_time = 0;
			PET_Func_ID_Pair fid_pair = func_stat_it->first;
			PEAT_MPI_Func_ID func_id = fid_pair.id;
			PEAT_MPI_Func_ID parent_func_id = fid_pair.parent_id;
			if ( !(global_func_id.check_tx(func_id) && global_func_id.check_tx(parent_func_id)) ) continue;
			//switchover_threshold.clear(); cpu_times.clear(); degradation_thresholds.clear(); transport_times.clear(); top_bw = 0;
			PEAT_Bool bw_increased = false;
			for ( std::map < PEAT_Rank, std::map<PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat> > > >::const_iterator ranks_stat_it = func_stat_it->second.cbegin(); ranks_stat_it != func_stat_it->second.cend(); ++ranks_stat_it ) {
				for ( std::map < PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat> > >::const_iterator send_stat_it = ranks_stat_it->second.cbegin(); send_stat_it != ranks_stat_it->second.cend(); ++send_stat_it ) {
					std::map <PEAT_Clock, MPI_Event_Stat> sorted_working_set;
					PEAT_Message_Size message_size = send_stat_it->first;
					PEAT_LNum size = 0;
					PEAT_Bool is_acked = true;
					PEAT_Bool is_rdv = false;
					for ( std::map < PEAT_Message_Size, std::list<MPI_Event_Stat> >::const_iterator MPI_Event_Stat_it = send_stat_it->second.cbegin(); MPI_Event_Stat_it != send_stat_it->second.cend(); ++MPI_Event_Stat_it ) {
						for ( std::list<MPI_Event_Stat>::const_iterator event_it = MPI_Event_Stat_it->second.cbegin(); event_it != MPI_Event_Stat_it->second.cend(); ++event_it ) {
							PEAT_Clock transport_len = event_it->transport;
							if ( transport_len <= 0 ) {
								pet_warning( this, NULL, "Send event with zero transport time.\n");
								continue;
							}
							if ( sorted_working_set.count(transport_len) < 1 ) {
								sorted_working_set[transport_len] = *event_it;
							} else {
								sorted_working_set.at(transport_len).num_events++;
							}
							size++;
							is_acked = event_it->is_acked;
							is_rdv = event_it->is_rndv;
						}
					}
					PEAT_LNum effective_size = size * round_val;
					PEAT_LNum start = 0;// (size - effective_size) / 2;
					PEAT_LNum end = effective_size;//  size - (size - effective_size) / 2;
					PEAT_LNum index = 0;
					// PEAT_LNum avg_val = 0;
					PEAT_LNum min_val = LLONG_MAX;
					//PEAT_LNum max_val = 0;
					//PEAT_LNum ustdev_val = 0;
					PEAT_LNum effective_events = 0;
					for ( std::map <PEAT_Clock, MPI_Event_Stat>::const_iterator event_it = sorted_working_set.cbegin(); event_it != sorted_working_set.cend(); ++event_it ) {
						const MPI_Event_Stat& evt = event_it->second;
						//if ( max_val < evt.transport ) max_val = evt.transport;
						if ( index < start || index >= end ) {
							index += evt.num_events;
							continue;
						}
						index += evt.num_events;
						if ( min_val > evt.transport ) min_val = evt.transport;
						effective_events += evt.num_events;
						assert( evt.transport == event_it->first );
						// for ( int i = 0; i < evt.num_events; i++ ) avg_val += evt.transport;
					}
					if ( effective_events == 0 ) continue;
					transport_times[fid_pair][message_size].time = min_val;
					transport_times[fid_pair][message_size].is_acked = is_acked;
					PEAT_Message_Size effective_message_size = get_effective_size(t,message_size);
					PEAT_BW real_bw;
					PEAT_Clock cur_cpu_time;

					switch ( func_id ) {
						case MPI_SSEND_ID:
						rdv_send_p:
							real_bw = ( PEAT_Ratio ) ( effective_message_size + 2 * get_effective_size(t, 0) + is_acked * get_effective_size(t, 0)) / ( PEAT_Ratio ) ( min_val );
							cur_cpu_time = min_val - ( effective_message_size + 2 * get_effective_size(t, 0) + is_acked * get_effective_size(t, 0)) / ideal_bw;
							// cur_cpu_time /= (2 + is_acked);
							break;
						case MPI_IRSEND_ID:
							//if ( message_size >= get_eager_threshold( is_smp, true ) ) continue;
							goto non_block_eager_send_p;
						non_block_eager_send_p:
						case MPI_RSEND_ID:
						eager_send_p:
							cur_cpu_time = min_val - ( effective_message_size + is_acked * get_effective_size(t, 0)) / ideal_bw;
							real_bw = ( PEAT_Ratio ) ( effective_message_size + is_acked * get_effective_size(t, 0)) / ( PEAT_Ratio ) ( min_val );
							// cur_cpu_time /= ( 1 + is_acked );
							break;
						case MPI_ISEND_ID:
							// if ( message_size >= get_eager_threshold( is_smp, true ) ) continue;// goto non_block_rdv_send_p;
						case MPI_ISSEND_ID:
						non_block_rdv_send_p:
							cur_cpu_time = min_val - 64 / ideal_bw;
							real_bw = ( PEAT_Ratio ) ( 64 ) / ( PEAT_Ratio ) ( min_val );
							// cur_cpu_time /= 2;
							break;
						default:
							if ( global_func_id.check_property( func_id, PEAT_PROP_NON_BLOCK ) ) {
								if ( message_size >= get_eager_threshold( is_smp, true ) ) goto non_block_rdv_send_p;
								goto non_block_eager_send_p;
							} else {
								if ( message_size >= get_eager_threshold( is_smp, false ) ) goto rdv_send_p;
								goto eager_send_p;
							}
					}
					// if ( !is_acked) continue;
					if ( cur_cpu_time < 0 ) {
						fprintf(stderr, "CPU Time < 0. Ideal BW %lf<%lf is too little %\n",ideal_bw, real_bw);
						ideal_bw_corrected = real_bw;
						goto start_over;
					}
					if ( real_bw < 0 ) {
						pet_warning(this, NULL, "Real BW <0\n");
					}
					re_iterate:
					if ( cur_cpu_time > CUT_THRESHOLD * last_cpu_time ) {
						switchover_threshold[ fid_pair ].push_back( message_size );
						cpu_times[ fid_pair ].push_back( cur_cpu_time );
					} else {
						if ( cur_cpu_time * CUT_THRESHOLD < last_cpu_time && bw_increased ) {
							switchover_threshold[fid_pair].pop_back();
							cpu_times[fid_pair].pop_back();
							last_cpu_time = cpu_times[fid_pair].back();
							goto re_iterate;
						}
					}
					std::vector<PEAT_Clock>::reverse_iterator cpu_time_it = cpu_times.at(fid_pair).rbegin();
					if ( cur_cpu_time < *cpu_time_it && bw_increased ) {
						*cpu_time_it = cur_cpu_time;
					}
					last_cpu_time = cur_cpu_time;
					if ( real_bw >= top_bw[ fid_pair ] ) {
						//bw is still increasing: update top_bw
						top_bw[ fid_pair ] = real_bw;
						bw_increased = true;
						degradation_thresholds[fid_pair].clear();
						degradation_bw[fid_pair].clear();
					} else {
						if ( bw_increased ) {
							// 1st point after peak. write current point down.
							degradation_thresholds[ fid_pair ].push_back( message_size );
							degradation_bw[ fid_pair ].push_back( top_bw.at( fid_pair ) );
							ms_threshold[ fid_pair ] = message_size;
							bw_increased = false;
						}

					}
				}

				/// cut fake thresholds here
				//assuming that below ms_threshold we're operating at full speed, calculating top_bw at this time:
				if ( ms_threshold.count(fid_pair) > 0 ) {
					PEAT_Num so_size = switchover_threshold.at(fid_pair).size();
					for ( PEAT_Num index = 0; index < so_size; index++ ) {
						if ( switchover_threshold.at(fid_pair)[index] > ms_threshold.at(fid_pair) ) {
							switchover_threshold.at(fid_pair).resize(index);
							cpu_times.at(fid_pair).resize(index);
							break;
						}
					}
				}
				if ( transport_times[fid_pair].empty() ) continue;
				for ( std::map<PEAT_Message_Size, PET_Transport>::const_iterator transport_len_it = transport_times.at(fid_pair).cbegin(); transport_len_it != transport_times.at(fid_pair).cend(); ++transport_len_it ) {
					std::map <PEAT_Clock, MPI_Event_Stat> sorted_working_set;
					PEAT_Message_Size message_size = transport_len_it->first;
					PEAT_Message_Size effective_message_size = get_effective_size(t, message_size);
					PEAT_BW real_bw = 0;
					PEAT_Clock transport_val = transport_len_it->second.time;
					PEAT_Bool is_acked = transport_len_it->second.is_acked;
					PEAT_Num so_size = switchover_threshold[ fid_pair ].size();
					PEAT_Num index;
					for ( index = 0; index < so_size; index++ ) {
						if ( switchover_threshold[ fid_pair ][ index ] > message_size ) {
							break;
						}
					}
					PEAT_Clock cur_cpu_time = 0;
					if ( index > 0 ) {
						index--;
						cur_cpu_time = cpu_times.at(fid_pair)[ index ];
					}
					PEAT_Clock min_cpu_time = 0;

					switch ( func_id ) {
						case MPI_SSEND_ID:
						rdv_send_p2:
							transport_val -= cur_cpu_time;
							real_bw = ( PEAT_Ratio ) ( effective_message_size + 2 * get_effective_size(t, 0) + is_acked * get_effective_size(t, 0)) / ( PEAT_Ratio ) ( transport_val );
							min_cpu_time =  ( effective_message_size + 2 * get_effective_size(t, 0) + is_acked * get_effective_size(t, 0)) / ideal_bw;
							break;
						case MPI_IRSEND_ID:
							if ( message_size >= get_eager_threshold( is_smp, true ) ) continue;
							goto non_block_eager_send_p2;
						non_block_eager_send_p2:
						case MPI_RSEND_ID:
						eager_send_p2:
							transport_val -= cur_cpu_time;
							real_bw = ( PEAT_Ratio ) ( effective_message_size ) / ( PEAT_Ratio ) ( transport_val );
							min_cpu_time = ( effective_message_size ) / ideal_bw;
							break;
						case MPI_ISEND_ID:
							// if ( message_size >= get_eager_threshold( is_smp, true ) ) continue;
							// goto non_block_rdv_send_p2;
						case MPI_ISSEND_ID:
							if ( message_size > 64 ) continue;
						non_block_rdv_send_p2:
							transport_val -= cur_cpu_time;
							real_bw = ( PEAT_Ratio ) (get_effective_size(t, 0)) / ( PEAT_Ratio ) ( transport_val );
							min_cpu_time = (get_effective_size(t, 0)) / ideal_bw;
							break;
						default:
							if ( global_func_id.check_property( func_id, PEAT_PROP_NON_BLOCK ) ) {
								if ( message_size >= get_eager_threshold( is_smp, true ) ) goto non_block_rdv_send_p2;
								goto non_block_eager_send_p2;
							} else {
								if ( message_size >= get_eager_threshold( is_smp, false ) ) goto rdv_send_p2;
								goto eager_send_p2;
							}
					}
					// if ( !is_completed && is_not_verified ) continue;
					if ( real_bw >= top_bw[ fid_pair ] ) {
						top_bw[ fid_pair ] = real_bw;
					}
					if ( top_bw[ fid_pair ] > ideal_bw ) {
						ideal_bw_corrected = top_bw[fid_pair];
						goto start_over;
						/*
						pet_throw_error(this, NULL, NULL, "Top BW  > Ideal BW");
						top_bw[ fid_pair ] = ideal_bw;
						if ( index >= 0 ) {
								cpu_times.at( fid_pair )[ index ] = min_cpu_time;
						}*/
					}
				}
			}
		}
		PEAT_Ratio global_min_pre_delay = 0, global_min_post_delay = 0;
		PEAT_Ratio global_avg_pre_delay = 0, global_avg_post_delay = 0;
		PEAT_Ratio global_median_pre_delay = 0, global_median_post_delay = 0;
		PEAT_Ratio global_max_pre_delay = 0, global_max_post_delay = 0;

		// assuming that cost of sending rst/cts/ack are equal to sending 0-length eager message 
		for ( std::map < PET_Func_ID_Pair, std::map<PEAT_Rank, std::map<PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat> > > > >::const_iterator func_stat_it = stat_local.cbegin(); func_stat_it != stat_local.cend(); ++func_stat_it ) {
			PET_Func_ID_Pair fid_pair = func_stat_it->first;
			PEAT_MPI_Func_ID func_id = fid_pair.id;
			PEAT_MPI_Func_ID parent_func_id = fid_pair.parent_id;
			if ( !(global_func_id.check_tx(func_id) && global_func_id.check_tx(parent_func_id)) ) continue;
			fprintf( stderr, "%d:%d:%lld:%s:%s", PEAT_RT_TRANSPORT_Correction_Vars, t, ptp->get_trace_freq( 0 ), global_func_id.name_by_idx( func_id ), global_func_id.name_by_idx( parent_func_id ) );
			for ( std::map < PEAT_Rank, std::map<PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat> > > >::const_iterator ranks_stat_it = func_stat_it->second.cbegin(); ranks_stat_it != func_stat_it->second.cend(); ++ranks_stat_it ) {
				for ( std::map < PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat> > >::const_iterator send_stat_it = ranks_stat_it->second.cbegin(); send_stat_it != ranks_stat_it->second.cend(); ++send_stat_it ) {
					PEAT_Ratio min_pre_delay = 0, min_post_delay = 0;
					PEAT_Ratio avg_pre_delay = 0, avg_post_delay = 0;
					PEAT_Ratio median_pre_delay = 0, median_post_delay = 0;
					PEAT_Ratio max_pre_delay = 0, max_post_delay = 0;
					PEAT_Ratio mult_bw = 1.0;
					PEAT_Ratio mult_lat = 1.0;
					std::map <PEAT_Clock, MPI_Event_Stat> sorted_working_set;
					PEAT_Message_Size message_size = send_stat_it->first;
					PEAT_LNum size = 0;
					PEAT_Bool is_acked = false, is_rdv = false;
					for ( std::map < PEAT_Message_Size, std::list<MPI_Event_Stat> >::const_iterator MPI_Event_Stat_it = send_stat_it->second.cbegin(); MPI_Event_Stat_it != send_stat_it->second.cend(); ++MPI_Event_Stat_it ) {
						for ( std::list<MPI_Event_Stat>::const_iterator event_it = MPI_Event_Stat_it->second.cbegin(); event_it != MPI_Event_Stat_it->second.cend(); ++event_it ) {
							PEAT_Clock transport_len = event_it->transport;
							if ( sorted_working_set.count( transport_len ) < 1 ) {
								sorted_working_set[ transport_len ] = *event_it;
							}
							sorted_working_set.at( transport_len ).num_events++;
							size++;
							is_acked = event_it->is_acked;
							is_rdv = event_it->is_rndv;
						}
						PEAT_LNum effective_size = size * round_val;
						PEAT_LNum start = ( size - effective_size ) / 2;
						PEAT_LNum end = size - ( size - effective_size ) / 2;
						PEAT_LNum index = 0;
						PEAT_LNum min_val = LLONG_MAX;
						PEAT_LNum avg_val = 0;
						PEAT_LNum median_val = 0;
						PEAT_LNum max_val = 0;
						PEAT_LNum ustdev_val = 0;
						PEAT_LNum effective_events = 0;
						for ( std::map <PEAT_Clock, MPI_Event_Stat>::const_iterator event_it = sorted_working_set.cbegin(); event_it != sorted_working_set.cend(); ++event_it ) {
							const MPI_Event_Stat& evt = event_it->second;
							if ( index < start || index >= end ) {
								index += evt.num_events;
								continue;
							}
							index += evt.num_events;
							if ( min_val > evt.transport ) min_val = evt.transport;
							if ( max_val < evt.transport ) max_val = evt.transport;
							effective_events += evt.num_events;
							if ( effective_events > size / 2 && median_val <= 0 ) median_val = evt.transport;
							assert( evt.transport == event_it->first );
							//for ( int i = 0; i < evt.num_events; i++ ) avg_val += evt.transport;
							avg_val += evt.transport * evt.num_events;
						}
						if ( effective_events == 0 ) continue;
						avg_val /= effective_events;
						assert( min_val <= avg_val );
						assert( max_val >= avg_val );
						PEAT_Message_Size effective_message_size = message_size + 56;
						if ( effective_message_size % 64 > 0 ) effective_message_size = effective_message_size - effective_message_size % 64 + 64;
						index = 0;
						for ( std::map <PEAT_Clock, MPI_Event_Stat>::const_iterator event_it = sorted_working_set.cbegin(); event_it != sorted_working_set.cend(); ++event_it ) {
							const MPI_Event_Stat& evt = event_it->second;
							index += evt.num_events;
							if ( index < start || index >= end ) continue;
							for ( int i = 0; i < evt.num_events; i++ ) ustdev_val += ( evt.transport - avg_val ) * ( evt.transport - avg_val );
						}
						PEAT_Ratio u_st_dev_val = sqrt( ustdev_val / effective_events );
						PEAT_Clock ideal_time;
						PEAT_BW used_bw;
						PET_LAT t_time;
						PET_LAT overall_cpu_times;
						PEAT_BW real_bw;
						PEAT_Num so_size = switchover_threshold[ fid_pair ].size();
						for ( index = 0; index < so_size; index++ ) {
							if ( switchover_threshold[ fid_pair ][ index ] > message_size ) {
								break;
							}
						}
						index--;
						PEAT_Clock cur_cpu_time = index >= 0 ? cpu_times.at(fid_pair)[ index ] : 0;

						switch ( func_id ) {
							case MPI_SSEND_ID:
								// is_not_verified = false;
							rdv_send:
								real_bw = ( PEAT_Ratio ) ( effective_message_size + 2 * get_effective_size(t, 0) + is_acked * get_effective_size(t, 0)) / ( PEAT_Ratio ) ( min_val - cur_cpu_time );
								if ( ms_threshold.count(fid_pair) ) {
									if ( message_size > ms_threshold.at(fid_pair) ) {
										mult_bw = real_bw / top_bw.at(fid_pair);
									} else {
										mult_bw = 1;
									}
								} else {
									mult_bw = 1;
								}
								used_bw = top_bw.at(fid_pair) * mult_bw;
								ideal_time = ( effective_message_size + 2 * get_effective_size(t, 0) + is_acked * get_effective_size(t, 0)) / used_bw; // (rts+cts+message)
								// if ( !is_completed && is_not_verified ) ideal_time = 0;
								overall_cpu_times = 0;// (general_lat) * 2;
								t_time = min_val - ideal_time - overall_cpu_times;
								// subtract cpu times for rts/ack 
								min_pre_delay = floor( t_time * fwd_scale_cpu_time / RDV_SCALE_FACTOR_1 ) - global_min_pre_delay * (is_acked + 1);
								min_post_delay = floor( t_time * bwd_scale_cpu_time / RDV_SCALE_FACTOR_2 ) - global_min_post_delay * ( is_acked + 1 );

								overall_cpu_times = 0;// (general_lat) * 2;
								t_time = avg_val - ideal_time - overall_cpu_times;
								avg_pre_delay = floor( t_time * fwd_scale_cpu_time / RDV_SCALE_FACTOR_1 )  - global_min_pre_delay * ( is_acked + 1 );
								avg_post_delay = floor( t_time * bwd_scale_cpu_time / RDV_SCALE_FACTOR_2 ) - global_min_post_delay * ( is_acked + 1 );

								overall_cpu_times = 0;// (general_lat) * 2;
								t_time = median_val - ideal_time - overall_cpu_times;
								median_pre_delay = floor( t_time * fwd_scale_cpu_time / RDV_SCALE_FACTOR_1 ) - global_min_pre_delay * ( is_acked + 1 );
								median_post_delay = floor( t_time * bwd_scale_cpu_time / RDV_SCALE_FACTOR_2 ) - global_min_post_delay * ( is_acked + 1 );

								overall_cpu_times = 0;// (general_lat) * 2;
								t_time = max_val - ideal_time - overall_cpu_times;
								max_pre_delay = floor( t_time * fwd_scale_cpu_time / RDV_SCALE_FACTOR_1 ) - global_min_pre_delay * ( is_acked + 1 );
								max_post_delay = floor( t_time * bwd_scale_cpu_time / RDV_SCALE_FACTOR_2 ) - global_min_post_delay * ( is_acked + 1 );
								break;
							case MPI_IRSEND_ID:
								// is_not_verified = true;
								effective_message_size = 64;
								if ( message_size >= get_eager_threshold( is_smp, true ) ) continue;
							case MPI_ISEND_ID:
								effective_message_size = 64;
								// is_not_verified = true;
								if ( message_size >= get_eager_threshold( is_smp, true ) ) goto non_block_rdv_send;
								goto non_block_eager_send;
							case MPI_RSEND_ID:
								// is_not_verified = false;
							eager_send:
							non_block_eager_send:
								real_bw = ( PEAT_Ratio ) ( effective_message_size + is_acked * get_effective_size(t, 0)) / ( PEAT_Ratio ) ( min_val - cur_cpu_time );
								if ( ms_threshold.count(fid_pair) ) {
									if ( message_size > ms_threshold.at(fid_pair) ) {
										mult_bw = real_bw / top_bw.at(fid_pair);
									} else {
										mult_bw = 1;
									}
								} else {
									mult_bw = 1;
								}
								used_bw = top_bw.at(fid_pair) * mult_bw;
								ideal_time = ( effective_message_size + is_acked * get_effective_size(t, 0)) / used_bw;
								// if ( !is_completed && is_not_verified ) ideal_time = 0;
								overall_cpu_times = 0;
								t_time = min_val - ideal_time - overall_cpu_times;
								min_pre_delay = floor( t_time * fwd_scale_cpu_time ) / (is_acked + 1);
								min_post_delay = floor( t_time * bwd_scale_cpu_time ) / ( is_acked + 1 );

								t_time = avg_val - ideal_time;
								avg_pre_delay = floor( t_time * fwd_scale_cpu_time ) / ( is_acked + 1 );
								avg_post_delay = floor( t_time * bwd_scale_cpu_time ) / ( is_acked + 1 );

								t_time = median_val - ideal_time - overall_cpu_times;
								median_pre_delay = floor( t_time * fwd_scale_cpu_time ) / ( is_acked + 1 );
								median_post_delay = floor( t_time * bwd_scale_cpu_time ) / ( is_acked + 1 );

								t_time = max_val - ideal_time;
								max_pre_delay = floor( t_time * fwd_scale_cpu_time ) / ( is_acked + 1 );
								max_post_delay = floor( t_time * bwd_scale_cpu_time ) / ( is_acked + 1 );
								break;
							case MPI_ISSEND_ID:
								// is_not_verified = true;
							non_block_rdv_send:
								real_bw = ( PEAT_Ratio ) (get_effective_size(t, 0)) / ( PEAT_Ratio ) ( min_val - cur_cpu_time );
								if ( ms_threshold.count(fid_pair) ) {
									if ( message_size > ms_threshold.at(fid_pair) ) {
										mult_bw = real_bw / top_bw.at(fid_pair);
									} else {
										mult_bw = 1;
									}
								} else {
									mult_bw = 1;
								}
								used_bw = top_bw.at(fid_pair) * mult_bw;
								ideal_time = (get_effective_size(t, 0)) / used_bw; // (rts+cts+message)
								//if ( !is_completed && is_not_verified ) ideal_time = 0;
								overall_cpu_times = 0;
								t_time = min_val - ideal_time - overall_cpu_times;
								min_pre_delay = floor( t_time * fwd_scale_cpu_time );
								min_post_delay = floor( t_time * bwd_scale_cpu_time );

								overall_cpu_times = 0;
								t_time = avg_val - ideal_time - overall_cpu_times;
								avg_pre_delay = floor( t_time * fwd_scale_cpu_time );
								avg_post_delay = floor( t_time * bwd_scale_cpu_time );

								overall_cpu_times = 0;
								t_time = median_val - ideal_time - overall_cpu_times;
								median_pre_delay = floor( t_time * fwd_scale_cpu_time );
								median_post_delay = floor( t_time * bwd_scale_cpu_time );

								overall_cpu_times = 0;
								t_time = max_val - ideal_time - overall_cpu_times;
								max_pre_delay = floor( t_time * bwd_scale_cpu_time );
								max_post_delay = floor( t_time * fwd_scale_cpu_time );
								break;
							default:
								// is_not_verified = false;
								if ( global_func_id.check_property( func_id, PEAT_PROP_NON_BLOCK ) ) {
									if ( message_size >= get_eager_threshold( is_smp, true ) ) goto non_block_rdv_send;
									goto non_block_eager_send;
								} else {
									if ( message_size >= get_eager_threshold( is_smp, false ) ) goto rdv_send;
									goto eager_send;
								}
						}
						if ( overall_cpu_times < 0 ) {
							pet_warning(this, NULL, "Overall CPU Times <0\n");
						}
						if ( real_bw < 0 ) {
							pet_warning(this, NULL, "Real BW <0\n");
						}
						if ( min_pre_delay < 0 || min_post_delay < 0 ) {
							pet_warning(this, NULL, "min_pre_delay or min_post_delay <0\n");
						}

						envs[ PET_Transport_Selector_MIN ][ message_size ].pre_delay = min_pre_delay;
						envs[ PET_Transport_Selector_MIN ][ message_size ].post_delay = min_post_delay;
						envs[ PET_Transport_Selector_AVG ][ message_size ].pre_delay = avg_pre_delay;
						envs[ PET_Transport_Selector_AVG ][ message_size ].post_delay = avg_post_delay;
						envs[ PET_Transport_Selector_median ][ message_size ].pre_delay = median_pre_delay;
						envs[ PET_Transport_Selector_median ][ message_size ].post_delay = median_post_delay;
						envs[ PET_Transport_Selector_MAX ][ message_size ].pre_delay = max_pre_delay;
						envs[ PET_Transport_Selector_MAX ][ message_size ].post_delay = max_post_delay;
						if ( global_min_pre_delay > min_pre_delay || global_min_pre_delay == 0) global_min_pre_delay = min_pre_delay;
						if ( global_min_post_delay > min_post_delay || global_min_post_delay == 0 ) global_min_post_delay = min_post_delay;
						if ( global_avg_pre_delay > avg_pre_delay || global_avg_pre_delay == 0 ) global_avg_pre_delay = avg_pre_delay;
						if ( global_avg_post_delay > avg_post_delay || global_avg_post_delay == 0 ) global_avg_post_delay = avg_post_delay;
						if ( global_median_pre_delay > median_pre_delay || global_median_pre_delay == 0 ) global_median_pre_delay = median_pre_delay;
						if ( global_median_post_delay > median_post_delay || global_median_post_delay == 0 ) global_median_post_delay = median_post_delay;
						if ( global_max_pre_delay > max_pre_delay || global_max_pre_delay == 0 ) global_max_pre_delay = max_pre_delay;
						if ( global_max_post_delay > max_post_delay || global_max_post_delay == 0 ) global_max_post_delay = max_post_delay;
						if ( ( message_size >= get_eager_threshold( is_smp, true ) || global_func_id.check_property( func_id, PEAT_PROP_DATA_SYNC ) ) && global_func_id.check_property( func_id, PEAT_PROP_NON_BLOCK ) ) continue; //skip writing
						gzprintf( prof_file_ptr, " ID=%d Func:%s, Size:%lld, transport: min=%lld median=%lld avx=%lld max=%lld ustdev=%lf, Ratio:%lf-%lf,%lf, method: %d,%d\n", t, global_func_id.name_by_idx( func_id ), message_size, min_val, avg_val, median_val, max_val, u_st_dev_val, real_bw, used_bw, mult_bw, is_rdv, is_acked );
						fprintf( stderr, ":%lld:%lf:%lf", message_size, mult_bw, mult_lat );
						fprintf( stderr, ":%lld:%lld", ( PET_LAT ) min_pre_delay, ( PET_LAT ) min_post_delay );
						fprintf( stderr, ":%lld:%lld", ( PET_LAT ) avg_pre_delay, ( PET_LAT ) avg_post_delay );
						fprintf( stderr, ":%lld:%lld", ( PET_LAT ) median_pre_delay, ( PET_LAT ) median_post_delay );
						fprintf( stderr, ":%lld:%lld", ( PET_LAT ) max_pre_delay, ( PET_LAT ) max_post_delay );
					}
				}
			}
			fprintf( stderr, ":-1:1.0:1.0" );
			fprintf( stderr, ":%lld:%lld", ( PET_LAT ) global_min_pre_delay, ( PET_LAT ) global_min_post_delay );
			fprintf( stderr, ":%lld:%lld", ( PET_LAT ) global_avg_pre_delay, ( PET_LAT ) global_avg_post_delay );
			fprintf( stderr, ":%lld:%lld", ( PET_LAT ) global_median_pre_delay, ( PET_LAT ) global_median_post_delay );
			fprintf( stderr, ":%lld:%lld", ( PET_LAT ) global_max_pre_delay, ( PET_LAT ) global_max_post_delay );
			fprintf( stderr, "\n" );
		}
	}
}
#else
/* A nonblocking send returns before its message is over: the time of the call tells what the call costs, not the bandwidth
   of the transfer. That one is taken from the blocking send of the same mode. */
static PEAT_MPI_Func_ID blocking_send_of(PEAT_MPI_Func_ID func_id)
{
    switch (func_id) {
    case MPI_ISEND_ID:
        return MPI_SEND_ID;
    case MPI_ISSEND_ID:
        return MPI_SSEND_ID;
    case MPIC_ISEND_ID:
        return MPIC_SEND_ID;
    default:
        return TMPI_FUNC_ID_NONE;
    }
}
struct PET_Transport_Stat {
    PEAT_Message_Size message_size = PEAT_INVALID_SIZE;
    PEAT_Clock min_val = PEAT_INVALID_CLOCK, avg_val = PEAT_INVALID_CLOCK, median_val = PEAT_INVALID_CLOCK, max_val = PEAT_INVALID_CLOCK, transport_val = PEAT_INVALID_CLOCK;
    PEAT_Ratio u_st_dev_val = 0.0;
    PEAT_Bool is_rdv = false, is_acked = false;
    PEAT_BW real_bw = 0;
    PEAT_Ratio ratio_bw = 1.0, ratio_lat = 1.0;
};
/* The size from which the sends of a transport wait for their receiver, 0: the trace does not tell. An eager send returns when
   the message is copied, a rendezvous one takes a round trip at least: its shortest time jumps by more than the latency. */
static PEAT_Message_Size find_eager_threshold(std::map<PET_Func_ID_Pair, std::map<PEAT_Rank, std::map<PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat>>>>> &stat_local, const PEAT_Clock latency)
{
    const size_t num_near = 5; // sizes on each side of the jump: one size may have been disturbed
    for (PEAT_MPI_Func_ID func_id : {MPI_SEND_ID, MPIC_SEND_ID}) {
        std::map<PEAT_Message_Size, PEAT_Clock> shortest;
        for (const auto &func_stat : stat_local) {
            if (func_stat.first.id != func_id)
                continue;
            for (const auto &ranks_stat : func_stat.second)
                for (const auto &send_stat : ranks_stat.second)
                    for (const auto &recv_stat : send_stat.second)
                        for (const MPI_Event_Stat &event : recv_stat.second) {
                            if (event.transport <= 0)
                                continue;
                            PEAT_Clock &time = shortest.emplace(send_stat.first, event.transport).first->second;
                            time = __min__(time, event.transport);
                        }
        }
        const std::vector<std::pair<PEAT_Message_Size, PEAT_Clock>> sizes(shortest.begin(), shortest.end());
        auto median = [&sizes](size_t from, size_t to) {
            std::vector<PEAT_Clock> times;
            for (size_t i = from; i < to; i++)
                times.push_back(sizes[i].second);
            std::nth_element(times.begin(), times.begin() + times.size() / 2, times.end());
            return times[times.size() / 2];
        };
        PEAT_Ratio best = 2.0; // a smaller jump is no change of the protocol
        PEAT_Message_Size threshold = 0;
        for (size_t i = num_near; i + num_near <= sizes.size(); i++) { // sizes[i]: the first rendezvous one
            const PEAT_Clock before = median(i - num_near, i), after = median(i, i + num_near);
            // the medians are the same for some sizes around the jump: it is where the time itself changes
            if (after - before < latency || sizes[i].second - sizes[i - 1].second < (after - before) / 2)
                continue;
            if ((PEAT_Ratio)after / before > best) {
                best = (PEAT_Ratio)after / before;
                threshold = sizes[i - 1].first + 1;
            }
        }
        if (threshold > 0)
            return threshold;
    }
    return 0;
}
#ifdef PET_FIT_EAGER_SENDS
static PEAT_Ratio median_of(std::vector<PEAT_Ratio> &values)
{
    std::sort(values.begin(), values.end());
    const size_t num = values.size();
    return num % 2 ? values[num / 2] : (values[num / 2 - 1] + values[num / 2]) / 2;
}
/* Splits the measured time of a send call into what the profile keeps apart:
     time of the call = cpu_time * cpu_divider + message size * clocks_per_byte (+ rdv_wait, a rendezvous call)
   cpu_divider[is_rdv][is_acked]: how many times the CPU time of a plain eager send is in such a call;
   rdv_wait: the latencies that pet adds to a rendezvous call by itself, so they must not be counted into the bandwidth.
   cpu_time and clocks_per_byte are one pair for the function: a line through its eager sizes, or, when they are too few,
   an estimate by two sizes, the shortest call and the one with the best bandwidth.
   In stats the times (min_val and so on) become CPU times, transport_val the transfer, ratio_bw its bandwidth against the
   returned one. */
static PEAT_BW separate_cpu_time(std::map<PEAT_Message_Size, PET_Transport_Stat> &stats, const PEAT_Ratio (&cpu_divider)[2][2], const PEAT_Clock rdv_wait)
{
    const size_t min_sizes = 20; // enough for a line
    std::vector<const PET_Transport_Stat *> eager;
    std::set<PEAT_Message_Size> eager_sizes;
    const PET_Transport_Stat *best = NULL, *shortest = NULL;
    PEAT_Message_Size best_size = 0; // of the message, message_size counts whole packets
    for (const auto &item : stats) {
        const PET_Transport_Stat &stat = item.second;
        if (!stat.is_rdv) {
            eager.push_back(&stat);
            eager_sizes.insert(stat.message_size);
        }
        if (!best || best->real_bw < stat.real_bw) {
            best = &stat;
            best_size = item.first;
        }
        if (!shortest || shortest->min_val > stat.min_val)
            shortest = &stat;
    }
    PEAT_Ratio clocks_per_byte = 0, cpu_time = 0;
    if (eager_sizes.size() >= min_sizes) {
        // the median slope of pairs half of the sizes apart: a few disturbed sizes do not turn the line
        std::vector<PEAT_Ratio> slopes, rests;
        const size_t half = eager.size() / 2;
        for (size_t i = 0; i + half < eager.size(); i++) {
            const PET_Transport_Stat &low = *eager[i], &high = *eager[i + half];
            if (high.message_size > low.message_size)
                slopes.push_back((PEAT_Ratio)(high.min_val - low.min_val) / (PEAT_Ratio)(high.message_size - low.message_size));
        }
        clocks_per_byte = median_of(slopes);
        for (const PET_Transport_Stat *stat : eager)
            rests.push_back((stat->min_val - stat->message_size * clocks_per_byte) / cpu_divider[0][stat->is_acked]);
        cpu_time = __max__(median_of(rests), 0.0);
    }
    const PEAT_Bool fitted = clocks_per_byte > 0;
    const PEAT_BW best_bw = best->real_bw;
    if (!fitted) { // no line: the CPU time comes from the shortest call, the bandwidth from the size with the best one
        // the part of rdv_wait that is in the measured time; a call shorter than two of them has not waited for all of it, nothing is taken off then
        auto wait_in = [rdv_wait](const PET_Transport_Stat &stat) { return stat.is_rdv && stat.min_val > 2 * rdv_wait ? rdv_wait : 0; };
        cpu_time = __max__((shortest->min_val - shortest->message_size / best_bw - wait_in(*shortest)) / cpu_divider[shortest->is_rdv][shortest->is_acked], 0.0);
        clocks_per_byte = __max__(best->min_val - cpu_time - wait_in(*best), 1.0) / best->message_size;
    }
    const PEAT_BW bw = 1.0 / clocks_per_byte;
    // every size: its own transfer, the rest of the call is CPU time
    for (auto &item : stats) {
        PET_Transport_Stat &stat = item.second;
        PEAT_Ratio transfer = stat.message_size * clocks_per_byte; // an eager size: by the common bandwidth
        if (stat.is_rdv && (fitted || rdv_wait > 0))
            transfer = __max__(stat.min_val - cpu_time * cpu_divider[1][stat.is_acked], 1.0);
        else if (!fitted && item.first > best_size)
            transfer = stat.min_val * best_bw * clocks_per_byte;
        PEAT_Ratio not_cpu = transfer; // what is taken off the times below
        if (stat.is_rdv && rdv_wait > 0) {
            transfer = __max__(transfer - rdv_wait, stat.message_size * clocks_per_byte); // not faster than the common bandwidth
            not_cpu = transfer + rdv_wait;
        }
        stat.min_val = (PEAT_Clock)__max__(stat.min_val - not_cpu, 0.0);
        stat.avg_val = (PEAT_Clock)__max__(stat.avg_val - not_cpu, 0.0);
        stat.median_val = (PEAT_Clock)__max__(stat.median_val - not_cpu, 0.0);
        stat.max_val = (PEAT_Clock)__max__(stat.max_val - not_cpu, 0.0);
        stat.transport_val = (PEAT_Clock)transfer;
        stat.real_bw = stat.message_size / transfer;
        stat.ratio_bw = stat.real_bw / bw;
    }
    return bw;
}
#endif
void PET_Core::write_transport_profile(const std::string &name, const Event_Set_Stat::t_stat_type type)
{
    PEAT_Bool is_empty = true;
    PEAT_Clock latency[PET_TRANSPORT_MAX];
    PEAT_Message_Size eager_threshold[PET_TRANSPORT_MAX]; // 0: unknown
    std::map<PET_Func_ID_Pair, std::map<PEAT_Message_Size, PET_Transport_Stat>> transport_stat[PET_TRANSPORT_MAX];
    std::map<PET_Func_ID_Pair, std::map<PEAT_Message_Size, PET_Transport_Stat>> transport_stat_corrected[PET_TRANSPORT_MAX];
    std::map<PET_Func_ID_Pair, PEAT_BW> most_bw[PET_TRANSPORT_MAX], most_bw_corrected[PET_TRANSPORT_MAX];
    std::map<PET_Func_ID_Pair, PEAT_Message_Size> most_bw_size[PET_TRANSPORT_MAX];
    std::map<PEAT_Rank, std::string> file_name;
    file_name[0] = name;
    File_Storage_GZ profile_file(file_name, PEAT_FIO_FLAG_WRITE, NULL, globals.verbose);
    if (!profile_file.is_file_good(0)) {
        pet_throw_error(NULL, NULL, NULL, peat_format("Can't open file (to write) {}\n", name).c_str());
    }
    profile_file.printf(0, "%d:times of the tables are in ticks of the timer, %lld per second\n", PEAT_RT_Remark, ptp->get_trace_freq(0));
    profile_file.printf(0, "  0: ID:      Func:    Parent:         Size:Complete size: Transport:       min:    median:   average:       max:    ustdev:RDV:ACK: Effective BW:Ratio\n");
    for (PET_Transports t = PET_TRANSPORT_DDR; t < PET_TRANSPORT_MAX; t = t_inc(t)) {
        if (t == PET_TRANSPORT_COLLECTIVE)
            continue;
        std::map<PET_Func_ID_Pair, std::map<PEAT_Rank, std::map<PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat>>>>> &stat_local = stat.get_ts_fs_stat(type, t);
        if (stat_local.empty())
            continue;
        std::map<PET_Func_ID_Pair, std::map<PEAT_Message_Size, MPI_Event_Stat>> working_set;
        PEAT_Bool is_smp = true;
        switch (t) {
        case PET_TRANSPORT_DDR:
            is_smp = true;
            break;
        case PET_TRANSPORT_HBM:
            is_smp = true;
            break;
        case PET_TRANSPORT_QPI:
            is_smp = true;
            break;
        case PET_TRANSPORT_NIC:
            is_smp = false;
            break;
        default:
            assert(0);
        }
        latency[t] = stat.get_latency(t);
        const PEAT_Bool eager_given = is_smp ? globals.smp_eager_given : globals.nic_eager_given;
        eager_threshold[t] = eager_given ? get_eager_threshold(is_smp, false) : find_eager_threshold(stat_local, latency[t] > 0 ? latency[t] : 1);
        // what the events were estimated with does not matter here: the sizes are sorted by the threshold found
        const PEAT_Message_Size rdv_from = eager_threshold[t] > 0 ? eager_threshold[t] : get_eager_threshold(is_smp, false);
        for (std::map<PET_Func_ID_Pair, std::map<PEAT_Rank, std::map<PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat>>>>>::const_iterator func_stat_it = stat_local.cbegin(); func_stat_it != stat_local.cend(); ++func_stat_it) {
            PEAT_Clock last_cpu_time = 0;
            PET_Func_ID_Pair fid_pair = func_stat_it->first;
            PEAT_MPI_Func_ID func_id = fid_pair.id;
            PEAT_MPI_Func_ID parent_func_id = fid_pair.parent_id;
            if (!(global_func_id.check_tx(func_id) && global_func_id.check_tx(parent_func_id)))
                continue;
            PEAT_Bool bw_increased = false;
            for (std::map<PEAT_Rank, std::map<PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat>>>>::const_iterator ranks_stat_it = func_stat_it->second.cbegin(); ranks_stat_it != func_stat_it->second.cend(); ++ranks_stat_it) {
                for (std::map<PEAT_Message_Size, std::map<PEAT_Message_Size, std::list<MPI_Event_Stat>>>::const_iterator send_stat_it = ranks_stat_it->second.cbegin(); send_stat_it != ranks_stat_it->second.cend(); ++send_stat_it) {
                    std::map<PEAT_Clock, MPI_Event_Stat> sorted_working_set;
                    PEAT_Message_Size message_size = send_stat_it->first;
                    PEAT_LNum size = 0;
                    PEAT_Bool is_acked = true;
                    PEAT_Bool is_rdv = false;
                    for (std::map<PEAT_Message_Size, std::list<MPI_Event_Stat>>::const_iterator MPI_Event_Stat_it = send_stat_it->second.cbegin(); MPI_Event_Stat_it != send_stat_it->second.cend(); ++MPI_Event_Stat_it) {
                        for (std::list<MPI_Event_Stat>::const_iterator event_it = MPI_Event_Stat_it->second.cbegin(); event_it != MPI_Event_Stat_it->second.cend(); ++event_it) {
                            PEAT_Clock transport_len = event_it->transport;
                            if (transport_len <= 0) {
                                pet_warning(this, NULL, "Send event with zero transport time.\n");
                                continue;
                            }
                            if (sorted_working_set.count(transport_len) < 1) {
                                sorted_working_set[transport_len] = *event_it;
                            } else {
                                sorted_working_set.at(transport_len).num_events++;
                            }
                            size++;
                            is_rdv = message_size >= rdv_from || global_func_id.check_property(func_id, PEAT_PROP_DATA_SYNC);
                            is_acked = is_smp ? is_rdv : event_it->is_acked;
                        }
                    }
                    PEAT_LNum effective_size = (PEAT_LNum)(size * round_val);
                    PEAT_LNum start = 0;            // (size - effective_size) / 2;
                    PEAT_LNum end = effective_size; //  size - (size - effective_size) / 2;
                    PEAT_LNum index = 0;
                    PEAT_LNum avg_val = 0;
                    PEAT_LNum min_val = LLONG_MAX;
                    PEAT_LNum median_val = PEAT_INVALID_CLOCK;
                    PEAT_LNum max_val = 0;
                    PEAT_LNum ustdev_val = 0;
                    PEAT_LNum effective_events = 0;
                    for (std::map<PEAT_Clock, MPI_Event_Stat>::iterator event_it = sorted_working_set.begin(); index < start; index += event_it->second.num_events, event_it = sorted_working_set.begin()) {
                        sorted_working_set.erase(event_it->first);
                    }
                    index = size - 1;
                    for (std::map<PEAT_Clock, MPI_Event_Stat>::reverse_iterator event_it = sorted_working_set.rbegin(); index > end; index -= event_it->second.num_events, event_it = sorted_working_set.rbegin()) {

                        sorted_working_set.erase(event_it->first);
                    }
                    PEAT_LNum kept_events = 0;
                    for (const auto &item : sorted_working_set)
                        kept_events += item.second.num_events;
                    for (std::map<PEAT_Clock, MPI_Event_Stat>::const_iterator event_it = sorted_working_set.cbegin(); event_it != sorted_working_set.cend(); ++event_it) {
                        const MPI_Event_Stat &evt = event_it->second;
                        if (max_val < evt.transport)
                            max_val = evt.transport;
                        if (min_val > evt.transport)
                            min_val = evt.transport;
                        effective_events += evt.num_events;
                        if (effective_events > (kept_events - 1) / 2 && median_val <= 0)
                            median_val = evt.transport;
                        assert(evt.transport == event_it->first);
                        avg_val += evt.transport * evt.num_events;
                    }
                    if (effective_events == 0)
                        continue;
                    avg_val /= effective_events;
                    PEAT_Message_Size effective_message_size = get_effective_size(t, message_size);
                    index = 0;
                    for (std::map<PEAT_Clock, MPI_Event_Stat>::const_iterator event_it = sorted_working_set.cbegin(); event_it != sorted_working_set.cend(); ++event_it) {
                        const MPI_Event_Stat &evt = event_it->second;
                        for (int i = 0; i < evt.num_events; i++)
                            ustdev_val += (evt.transport - avg_val) * (evt.transport - avg_val);
                    }
                    PEAT_Ratio u_st_dev_val = sqrt(ustdev_val / effective_events);

                    PEAT_Message_Size complete_message_size;
                    PEAT_BW real_bw;

                    switch (func_id) {
                    case MPI_SSEND_ID:
                    rdv_send_p:
                        // is_rdv = true;
                        complete_message_size = (effective_message_size + 2 * get_effective_size(t, 0) + is_acked * get_effective_size(t, 0));
                        break;
                    case MPI_IRSEND_ID:
                        goto non_block_eager_send_p;
                    non_block_eager_send_p:
                    case MPI_RSEND_ID:
                    eager_send_p:
                        complete_message_size = (effective_message_size + is_acked * get_effective_size(t, 0));
                        break;
                    case MPI_ISEND_ID:
                        // if ( message_size >= get_eager_threshold( is_smp, true ) ) continue;// goto non_block_rdv_send_p;
                    case MPI_ISSEND_ID:
                    non_block_rdv_send_p:
                        complete_message_size = get_effective_size(t, 0);
                        break;
                    default:
                        if (global_func_id.check_property(func_id, PEAT_PROP_NON_BLOCK)) {
                            if (message_size >= rdv_from)
                                goto non_block_rdv_send_p;
                            goto non_block_eager_send_p;
                        } else {
                            if (message_size >= rdv_from)
                                goto rdv_send_p;
                            goto eager_send_p;
                        }
                    }
                    real_bw = (PEAT_Ratio)complete_message_size / (PEAT_Ratio)min_val;
#define FIELD1_LEN 10
#define FIELD2_LEN 13
#define FIELD3_LEN 3
                    transport_stat[t][fid_pair][message_size].message_size = complete_message_size;
                    PET_Transport_Stat &current_stat = transport_stat[t][fid_pair][message_size];
                    current_stat.min_val = min_val;
                    current_stat.transport_val = min_val;
                    current_stat.avg_val = avg_val;
                    current_stat.median_val = median_val;
                    current_stat.u_st_dev_val = u_st_dev_val;
                    current_stat.max_val = max_val;
                    current_stat.is_rdv = is_rdv;
                    current_stat.is_acked = is_acked;
                    current_stat.real_bw = real_bw;
                    profile_file.printf(0, "%*d:%*d:%*s:%*s:%*lld:%*lld:%*lld:%*lld:%*lld:%*lld:%*lld:%*.2lf:%*d:%*d:%*.2lf:%*.3lf\n",
                                       FIELD3_LEN, PEAT_RT_Remark, FIELD3_LEN, t,
                                       FIELD1_LEN, global_func_id.name_by_idx(func_id),
                                       FIELD1_LEN, global_func_id.name_by_idx(parent_func_id),
                                       FIELD2_LEN, message_size, FIELD2_LEN, current_stat.message_size,
                                       FIELD1_LEN, current_stat.transport_val, FIELD1_LEN, current_stat.min_val, FIELD1_LEN, current_stat.median_val, FIELD1_LEN, current_stat.avg_val, FIELD1_LEN, current_stat.max_val, FIELD1_LEN, current_stat.u_st_dev_val,
                                       FIELD3_LEN, current_stat.is_rdv, FIELD3_LEN, current_stat.is_acked, FIELD2_LEN, current_stat.real_bw, FIELD3_LEN + 2, current_stat.ratio_bw);
                }
            }
        }
    }
    const PEAT_FREQ timer_freq = ptp->get_trace_freq(0);
    const PEAT_FREQ cpu_freq = ptp->get_trace_cpu_freq(0) > 0 ? ptp->get_trace_cpu_freq(0) : timer_freq;
    const PEAT_Ratio clocks_per_tick = (PEAT_Ratio)cpu_freq / (PEAT_Ratio)timer_freq;
    // is_rdv is_acked
    PEAT_Ratio cpu_clock_divider[2][2] = {
        {1, 1.5},
        {1.5, 2},
    };
    for (PET_Transports t = PET_TRANSPORT_DDR; t < PET_TRANSPORT_MAX; t = t_inc(t)) {
        transport_stat_corrected[t] = transport_stat[t];
        if (t == PET_TRANSPORT_COLLECTIVE)
            continue;
        for (std::map<PET_Func_ID_Pair, std::map<PEAT_Message_Size, PET_Transport_Stat>>::iterator funcid_it = transport_stat[t].begin(); funcid_it != transport_stat[t].end(); ++funcid_it) {
            PET_Func_ID_Pair fid_pair = funcid_it->first;
#ifdef PET_FIT_EAGER_SENDS
            // a non-blocking send does not wait for the answer
            const PEAT_Clock rdv_wait = latency[t] > 0 && !global_func_id.check_property(fid_pair.id, PEAT_PROP_NON_BLOCK) ? 2 * latency[t] : 0;
            most_bw_corrected[t][fid_pair] = separate_cpu_time(transport_stat_corrected[t][fid_pair], cpu_clock_divider, rdv_wait);
#else
            PET_LAT least_transport = LLONG_MAX;
            PEAT_Message_Size least_transport_size = PEAT_INVALID_SIZE;
            for (std::map<PEAT_Message_Size, PET_Transport_Stat>::iterator message_size_it = funcid_it->second.begin(); message_size_it != funcid_it->second.end(); ++message_size_it) {
                PEAT_Message_Size message_size = message_size_it->first;
                if (most_bw[t][fid_pair] < message_size_it->second.real_bw) {
                    most_bw[t][fid_pair] = message_size_it->second.real_bw;
                    most_bw_size[t][fid_pair] = message_size;
                }
                if (least_transport > message_size_it->second.transport_val) {
                    least_transport = message_size_it->second.transport_val;
                    least_transport_size = message_size;
                }
            }
            PET_Transport_Stat &current_stat = transport_stat_corrected[t][fid_pair][least_transport_size];
            PEAT_Clock least_cpu = (PEAT_Clock)((current_stat.transport_val - current_stat.message_size / most_bw[t][fid_pair]) / cpu_clock_divider[current_stat.is_rdv][current_stat.is_acked]);

            for (std::map<PEAT_Message_Size, PET_Transport_Stat>::iterator message_size_it = funcid_it->second.begin(); message_size_it != funcid_it->second.end(); ++message_size_it) {
                PEAT_Message_Size message_size = message_size_it->first;
                PET_Transport_Stat &current_stat = transport_stat_corrected[t][fid_pair][message_size];

                if (message_size < most_bw_size[t][fid_pair])
                    continue;
                if (message_size > most_bw_size[t][fid_pair]) {
                    current_stat.ratio_bw = current_stat.real_bw / most_bw[t][fid_pair];
                } else {
                    PEAT_Clock transport_clock = current_stat.transport_val - least_cpu; //'ideal' transport_time
                    current_stat.real_bw = most_bw_corrected[t][fid_pair] = (PEAT_BW)current_stat.message_size / (PEAT_BW)transport_clock;
                    current_stat.min_val -= transport_clock;
                    current_stat.avg_val -= transport_clock;
                    current_stat.median_val -= transport_clock;
                    current_stat.max_val -= transport_clock;
                    current_stat.transport_val = transport_clock;
                }
            }
#endif
        }
        std::map<PET_Func_ID_Pair, std::string> correction_lines, general_delays;
        PEAT_BW most_bw_all = 0.0;
        for (std::map<PET_Func_ID_Pair, PEAT_BW>::iterator bw_it = most_bw_corrected[t].begin(); bw_it != most_bw_corrected[t].end(); ++bw_it) {
            if (most_bw_all < bw_it->second) {
                most_bw_all = bw_it->second;
            }
        }
        for (std::map<PET_Func_ID_Pair, std::map<PEAT_Message_Size, PET_Transport_Stat>>::iterator funcid_it = transport_stat[t].begin(); funcid_it != transport_stat[t].end(); ++funcid_it) {
            PET_Func_ID_Pair fid_pair = funcid_it->first;
            for (std::map<PEAT_Message_Size, PET_Transport_Stat>::iterator message_size_it = funcid_it->second.begin(); message_size_it != funcid_it->second.end(); ++message_size_it) {
                PEAT_Message_Size message_size = message_size_it->first;
                PET_Transport_Stat &current_stat = transport_stat_corrected[t][fid_pair][message_size];
#ifndef PET_FIT_EAGER_SENDS
                if (message_size == most_bw_size[t][fid_pair])
                    continue;
                if (message_size < most_bw_size[t][fid_pair]) {
                    PEAT_Clock transport_clock = (PEAT_Clock)(current_stat.message_size / most_bw_corrected[t][fid_pair]); //'ideal' transport_time
                    current_stat.min_val -= transport_clock;
                    current_stat.avg_val -= transport_clock;
                    current_stat.median_val -= transport_clock;
                    current_stat.max_val -= transport_clock;
                    current_stat.transport_val = transport_clock;
                    current_stat.real_bw = (PEAT_Ratio)current_stat.message_size / (PEAT_Ratio)current_stat.transport_val;
                } else {
                    PEAT_Clock transport_clock = (PEAT_Clock)(current_stat.message_size / (most_bw_corrected[t][fid_pair] * current_stat.ratio_bw)); //'ideal' transport_time
                    current_stat.min_val -= transport_clock;
                    current_stat.avg_val -= transport_clock;
                    current_stat.median_val -= transport_clock;
                    current_stat.max_val -= transport_clock;
                    current_stat.transport_val = transport_clock;
                    current_stat.real_bw = (PEAT_Ratio)current_stat.message_size / (PEAT_Ratio)current_stat.transport_val;
                }
#endif
                profile_file.printf(0, "%*d:%*d:%*s:%*s:%*lld:%*lld:%*lld:%*lld:%*lld:%*lld:%*lld:%*.2lf:%*d:%*d:%*.2lf:%*.2lf\n",
                                   FIELD3_LEN, PEAT_RT_Remark, FIELD3_LEN, t,
                                   FIELD1_LEN, global_func_id.name_by_idx(fid_pair.id),
                                   FIELD1_LEN, global_func_id.name_by_idx(fid_pair.parent_id),
                                   FIELD2_LEN, message_size, FIELD2_LEN, current_stat.message_size,
                                   FIELD1_LEN, current_stat.transport_val, FIELD1_LEN, current_stat.min_val, FIELD1_LEN, current_stat.median_val, FIELD1_LEN, current_stat.avg_val, FIELD1_LEN, current_stat.max_val, FIELD1_LEN, current_stat.u_st_dev_val,
                                   FIELD3_LEN, current_stat.is_rdv, FIELD3_LEN, current_stat.is_acked, FIELD2_LEN, current_stat.real_bw, FIELD3_LEN + 2, current_stat.ratio_bw);
            }
            std::string &corrections = correction_lines[fid_pair]; // the line after the names of the function and its parent
            const PEAT_MPI_Func_ID blocking_id = blocking_send_of(fid_pair.id);
            const PET_Func_ID_Pair blocking_pair(blocking_id, blocking_id);
            const PEAT_Bool use_blocking = fid_pair.parent_id == fid_pair.id && transport_stat[t].count(blocking_pair) > 0;
            const PET_Func_ID_Pair bw_pair = use_blocking ? blocking_pair : fid_pair;
            // the delays are CPU work: clocks of the processor they were measured on
            PEAT_Ratio global_min_pre_delay = 0, global_min_post_delay = 0;
            PEAT_Ratio global_avg_pre_delay = 0, global_avg_post_delay = 0;
            PEAT_Ratio global_median_pre_delay = 0, global_median_post_delay = 0;
            PEAT_Ratio global_max_pre_delay = 0, global_max_post_delay = 0;

            for (std::map<PEAT_Message_Size, PET_Transport_Stat>::iterator message_size_it = funcid_it->second.begin(); message_size_it != funcid_it->second.end(); ++message_size_it) {
                PEAT_Message_Size message_size = message_size_it->first;
                PET_Transport_Stat &current_stat = transport_stat_corrected[t][fid_pair][message_size];
                PEAT_Ratio min_pre_delay = 0, min_post_delay = 0;
                PEAT_Ratio avg_pre_delay = 0, avg_post_delay = 0;
                PEAT_Ratio median_pre_delay = 0, median_post_delay = 0;
                PEAT_Ratio max_pre_delay = 0, max_post_delay = 0;
                PEAT_Bool is_acked = current_stat.is_acked;

                PEAT_Ratio size_bw = current_stat.ratio_bw * most_bw_corrected[t].at(bw_pair);
                PET_LAT t_time;
                if (use_blocking) {
                    const std::map<PEAT_Message_Size, PET_Transport_Stat> &blocking_stat = transport_stat_corrected[t].at(blocking_pair);
                    std::map<PEAT_Message_Size, PET_Transport_Stat>::const_iterator stat_it = blocking_stat.upper_bound(message_size);
                    if (stat_it != blocking_stat.begin())
                        --stat_it; // the same size or the nearest one below
                    size_bw = stat_it->second.ratio_bw * most_bw_corrected[t].at(blocking_pair);
                    // an eager message is copied inside the call, of a rendezvous one only the RTS is sent there; the rest of
                    // the call is the cost of this one message
                    const PET_Transport_Stat &call = transport_stat[t].at(fid_pair).at(message_size);
                    const PEAT_Ratio sent = get_effective_size(t, call.is_rdv ? 0 : message_size) / size_bw;
                    const PEAT_Ratio min_cost = __max__(call.min_val - sent, 0.0), avg_cost = __max__(call.avg_val - sent, 0.0);
                    const PEAT_Ratio median_cost = __max__(call.median_val - sent, 0.0), max_cost = __max__(call.max_val - sent, 0.0);
                    min_pre_delay = floor(min_cost * fwd_scale_cpu_time * clocks_per_tick);
                    min_post_delay = floor(min_cost * bwd_scale_cpu_time * clocks_per_tick);
                    avg_pre_delay = floor(avg_cost * fwd_scale_cpu_time * clocks_per_tick);
                    avg_post_delay = floor(avg_cost * bwd_scale_cpu_time * clocks_per_tick);
                    median_pre_delay = floor(median_cost * fwd_scale_cpu_time * clocks_per_tick);
                    median_post_delay = floor(median_cost * bwd_scale_cpu_time * clocks_per_tick);
                    max_pre_delay = floor(max_cost * fwd_scale_cpu_time * clocks_per_tick);
                    max_post_delay = floor(max_cost * bwd_scale_cpu_time * clocks_per_tick);
                } else if (current_stat.is_rdv) {
                    t_time = current_stat.min_val;
                    min_pre_delay = floor(t_time * fwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[1][is_acked]);
                    min_post_delay = floor(t_time * bwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[1][is_acked]);

                    t_time = current_stat.avg_val;

                    avg_pre_delay = floor(t_time * fwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[1][is_acked]);
                    avg_post_delay = floor(t_time * bwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[1][is_acked]);

                    t_time = current_stat.median_val;
                    median_pre_delay = floor(t_time * fwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[1][is_acked]);
                    median_post_delay = floor(t_time * bwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[1][is_acked]);

                    t_time = current_stat.max_val;
                    max_pre_delay = floor(t_time * fwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[1][is_acked]);
                    max_post_delay = floor(t_time * bwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[1][is_acked]);
                } else {
                    t_time = current_stat.min_val;
                    min_pre_delay = floor(t_time * fwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[0][is_acked]);
                    min_post_delay = floor(t_time * bwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[0][is_acked]);

                    t_time = current_stat.avg_val;
                    avg_pre_delay = floor(t_time * fwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[0][is_acked]);
                    avg_post_delay = floor(t_time * bwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[0][is_acked]);

                    t_time = current_stat.median_val;
                    median_pre_delay = floor(t_time * fwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[0][is_acked]);
                    median_post_delay = floor(t_time * bwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[0][is_acked]);

                    t_time = current_stat.max_val;
                    max_pre_delay = floor(t_time * fwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[0][is_acked]);
                    max_post_delay = floor(t_time * bwd_scale_cpu_time * clocks_per_tick / cpu_clock_divider[0][is_acked]);
                }
                // significant digits: the ratio of a short message that waited may be below 1e-6, and 0 is no bandwidth
                corrections += peat_format(":{}:{:.6g}:{:.6g}", message_size, size_bw / most_bw_all, current_stat.ratio_lat);
                corrections += peat_format(":{}:{}", (PET_LAT)min_pre_delay, (PET_LAT)min_post_delay);
                corrections += peat_format(":{}:{}", (PET_LAT)avg_pre_delay, (PET_LAT)avg_post_delay);
                corrections += peat_format(":{}:{}", (PET_LAT)median_pre_delay, (PET_LAT)median_post_delay);
                corrections += peat_format(":{}:{}", (PET_LAT)max_pre_delay, (PET_LAT)max_post_delay);
                if (global_min_pre_delay > min_pre_delay || global_min_pre_delay == 0)
                    global_min_pre_delay = min_pre_delay;
                if (global_min_post_delay > min_post_delay || global_min_post_delay == 0)
                    global_min_post_delay = min_post_delay;
                if (global_avg_pre_delay > avg_pre_delay || global_avg_pre_delay == 0)
                    global_avg_pre_delay = avg_pre_delay;
                if (global_avg_post_delay > avg_post_delay || global_avg_post_delay == 0)
                    global_avg_post_delay = avg_post_delay;
                if (global_median_pre_delay > median_pre_delay || global_median_pre_delay == 0)
                    global_median_pre_delay = median_pre_delay;
                if (global_median_post_delay > median_post_delay || global_median_post_delay == 0)
                    global_median_post_delay = median_post_delay;
                if (global_max_pre_delay > max_pre_delay || global_max_pre_delay == 0)
                    global_max_pre_delay = max_pre_delay;
                if (global_max_post_delay > max_post_delay || global_max_post_delay == 0)
                    global_max_post_delay = max_post_delay;
            }
            PEAT_Ratio ratio_bw = most_bw_corrected[t].at(bw_pair) / most_bw_all, ratio_lat = 1.0;
            PEAT_Clock rts_size = PET_CONTROL_SIZE;
            corrections += peat_format(":{}:{:.6g}:{:.6g}", rts_size, ratio_bw, ratio_lat);
            corrections += peat_format(":{}:{}", (PET_LAT)global_min_pre_delay, (PET_LAT)global_min_post_delay);
            corrections += peat_format(":{}:{}", (PET_LAT)global_avg_pre_delay, (PET_LAT)global_avg_post_delay);
            corrections += peat_format(":{}:{}", (PET_LAT)global_median_pre_delay, (PET_LAT)global_median_post_delay);
            corrections += peat_format(":{}:{}", (PET_LAT)global_max_pre_delay, (PET_LAT)global_max_post_delay);
            std::string &delays = general_delays[fid_pair];
            delays += peat_format(":{}:{}", (PET_LAT)global_min_pre_delay, (PET_LAT)global_min_post_delay);
            delays += peat_format(":{}:{}", (PET_LAT)global_avg_pre_delay, (PET_LAT)global_avg_post_delay);
            delays += peat_format(":{}:{}", (PET_LAT)global_median_pre_delay, (PET_LAT)global_median_post_delay);
            delays += peat_format(":{}:{}", (PET_LAT)global_max_pre_delay, (PET_LAT)global_max_post_delay);
        }
        if (correction_lines.empty())
            continue;
        is_empty = false;
        // the profile itself, as PET_Transport::parse() reads it. The trace does not tell the parallelism, packet, unit,
        // chains, ratios and cross-packet delay: default values, to be tuned by hand. A message takes whole packets
        // or units (see SEQ_Timeline::get_unit_length): the packet is the one the bandwidth was measured in. In memory
        // messages do not hinder each other, elsewhere they share the channel unit by unit
        const PEAT_Message_Size packet = get_effective_size(t, 64);
        const PEAT_Bool in_memory = t == PET_TRANSPORT_DDR || t == PET_TRANSPORT_HBM;
        const PEAT_Message_Size unit = in_memory ? packet : 4096;
        // a network may be shared memory in fact (libfabric shm): to be set by hand
        const PET_Copied_By copied_by = t == PET_TRANSPORT_NIC ? PET_COPIED_BY_ADAPTER : PET_COPIED_BY_RECEIVER;
        PET_Func_ID_Pair general(MPI_SEND_ID, MPI_SEND_ID); // stands for the functions the profile does not have
        if (correction_lines.count(general) < 1)
            general = correction_lines.begin()->first;
        const PET_LAT latency_ns = latency[t] < 0 ? 100 : __max__((PET_LAT)(latency[t] * (1000000000.0 / timer_freq)), (PET_LAT)1);
        if (latency[t] < 0)
            peat_print(stderr, "The transport profile {}, transport {}: latency {} ns is a guess, the trace has no short messages sent both ways between two waiting ranks (a ping-pong, see tune_pet.c).\n", name, (int)t, latency_ns);
        if (eager_threshold[t] == 0)
            peat_print(stderr, "The transport profile {}, transport {}: the eager threshold is unknown, no jump in the time of MPI_Send over its sizes; --eager-thresholds or the default is used with the profile.\n", name, (int)t);
        profile_file.printf(0, "%d:tune by hand: parallel, packet, unit, chains, left/right ratios, cross-packet delay, whose CPU copies (not 0 for a network that is shared memory in fact), data of a network at once, messages of a pair at once%s\n", PEAT_RT_Remark, latency[t] < 0 ? ", latency(ns): the trace does not tell it" : "");
        profile_file.printf(0, "%d:id:parallel:packet:unit:chains:freq of the delays (cpu clocks):bw freq:bw:latency:left num:left ratio:right num:right ratio:cross-packet delay:pre/post delays min,avg,median,max:cpu freq:eager threshold (rendezvous from this size on, 0: unknown):whose CPU copies rendezvous data (0: nobody's, 1: the receiver's, 2: the sender's):data of a network at once (1: without RTS/CTS, the send ends with the answer of the receiver):messages of a rank to another that share the channel at once (0: any number, 1: one after another, as in one connection)\n", PEAT_RT_Remark);
        profile_file.printf(0, "%d:%d:%d:%lld:%lld:0:%lld:1000000000:%.6lf:%lld:0:1.00:1:1.00:0.0%s:%lld:%lld:%d:0:0\n", PEAT_RT_TRANSPORT_Vars, t, (int)in_memory, packet, unit, cpu_freq,
                            most_bw_all * timer_freq / 1000000000.0, latency_ns, general_delays.at(general).c_str(), ptp->get_trace_cpu_freq(0), eager_threshold[t], (int)copied_by);
        profile_file.printf(0, "%d:id:freq (cpu clocks):function:parent, then for each size (-1: RTS/CTS/ACK) size:bw ratio:latency ratio:pre/post delays min,avg,median,max\n", PEAT_RT_Remark);
        // puts: a line of all sizes may be longer than the buffer of printf
        std::string line;
        line += peat_format("{}:{}:{}:0:0", (int)PEAT_RT_TRANSPORT_Correction_Vars, (int)t, cpu_freq);
        profile_file.puts(0, line + correction_lines.at(general) + "\n");
        for (std::map<PET_Func_ID_Pair, std::string>::const_iterator line_it = correction_lines.begin(); line_it != correction_lines.end(); ++line_it) {
            line.clear();
            line += peat_format("{}:{}:{}:{}:{}", (int)PEAT_RT_TRANSPORT_Correction_Vars, (int)t, cpu_freq,
                                global_func_id.name_by_idx(line_it->first.id), global_func_id.name_by_idx(line_it->first.parent_id));
            profile_file.puts(0, line + line_it->second + "\n");
        }
    }
    if (is_empty)
        peat_print(stderr, "The transport profile {} is empty: no send has transport records of the kind its ranks use on the target (memory on one node, network between nodes), see --target-ppn and --no-pe-split=meat.\n", name);
}
#endif

/* min, avg, median, max of one part of the calls of a size, in clocks of the CPU */
struct PET_Part_Stat {
    PEAT_Clock val[4] = {0, 0, 0, 0};
    PEAT_Ratio st_dev = 0;
    PET_Part_Stat(std::vector<PEAT_Clock> &samples, const PEAT_Ratio clocks_per_tick)
    {
        const size_t num = samples.size();
        std::sort(samples.begin(), samples.end());
        PEAT_Ratio sum = 0, sum_sq = 0;
        for (PEAT_Clock sample : samples)
            sum += (PEAT_Ratio)sample;
        const PEAT_Ratio avg = sum / num;
        for (PEAT_Clock sample : samples)
            sum_sq += ((PEAT_Ratio)sample - avg) * ((PEAT_Ratio)sample - avg);
        val[0] = (PEAT_Clock)(samples.front() * clocks_per_tick + 0.5);
        val[1] = (PEAT_Clock)(avg * clocks_per_tick + 0.5);
        val[2] = (PEAT_Clock)(samples[(num - 1) / 2] * clocks_per_tick + 0.5);
        val[3] = (PEAT_Clock)(samples.back() * clocks_per_tick + 0.5);
        st_dev = sqrt(sum_sq / num) * clocks_per_tick;
    }
};
/* the file PET_Function_Splitter reads (see there), with a table for the reader as remarks. Only calls whose parts were
   measured: --no-pe-split puts the whole call into one part, that is no statistics */
void PET_Core::write_function_split_profile(const std::string &name)
{
    std::map<PEAT_Rank, std::string> file_name;
    file_name[0] = name;
    File_Storage_GZ profile_file(file_name, PEAT_FIO_FLAG_WRITE, NULL, globals.verbose);
    if (!profile_file.is_file_good(0)) {
        pet_throw_error(NULL, NULL, NULL, peat_format("Can't open file (to write) {}\n", name).c_str());
    }
    profile_file.printf(0, "%d:where it was measured; the trace does not tell what is unknown, to be filled by hand\n", PEAT_RT_Remark);
    profile_file.printf(0, "%d:cpu_freq:%lld\n", PEAT_RT_Profile_Info, ptp->get_trace_cpu_freq(0));
    const std::map<std::string, std::string> &trace_info = ptp->get_trace_info();
    const char *keys[] = {"cpu", "memory", "nic", "transport", "mpi"};
    for (const char *key : keys) {
        std::map<std::string, std::string>::const_iterator known = trace_info.find(key);
        profile_file.printf(0, "%d:%s:%s\n", PEAT_RT_Profile_Info, key, known != trace_info.end() ? known->second.c_str() : "unknown");
    }
    profile_file.printf(0, "%d:id:freq (cpu clocks):function:parent:ranks, then for each size size:calls:prolog:epilog of min,avg,median,max\n", PEAT_RT_Remark);
    const PEAT_FREQ timer_freq = ptp->get_trace_freq(0);
    const PEAT_FREQ cpu_freq = ptp->get_trace_cpu_freq(0) > 0 ? ptp->get_trace_cpu_freq(0) : timer_freq;
    const PEAT_Ratio clocks_per_tick = (PEAT_Ratio)cpu_freq / (PEAT_Ratio)timer_freq;
    // not measured here: from the profile read, the number of cpu clocks stays
    if (!func_split->get_record_costs().empty())
        profile_file.printf(0, "%d:id:cpu freq:function:parent:inner:outer cpu clocks, the tracer's cost of a record its stamps miss, * is any function\n", PEAT_RT_Remark);
    for (const auto &item : func_split->get_record_costs()) {
        const char *func_name = item.first.id == TMPI_FUNC_ID_NONE ? "*" : global_func_id.name_by_idx(item.first.id);
        const char *parent_name = item.first.parent_id == TMPI_FUNC_ID_NONE ? "*" : global_func_id.name_by_idx(item.first.parent_id);
        profile_file.printf(0, "%d:%lld:%s:%s:%lld:%lld\n", PEAT_RT_Record_Cost, ptp->get_trace_cpu_freq(0), func_name, parent_name,
                            func_split->get_cpu_clocks(item.second.inner, item.second.frequency), func_split->get_cpu_clocks(item.second.outer, item.second.frequency));
    }
    PEAT_LNum measured = 0;
    for (PET_Transports t = PET_TRANSPORT_DDR; t < PET_TRANSPORT_MAX; t = t_inc(t)) {
        for (auto &func_stat : stat.get_split_stat(t)) {
            const char *func_name = global_func_id.name_by_idx(func_stat.first.id);
            const char *parent_name = global_func_id.name_by_idx(func_stat.first.parent_id);
            for (auto &ranks_stat : func_stat.second) {
                std::string line, table;
                line += peat_format("{}:{}:{}:{}:{}:{}", (int)PEAT_RT_Func_Split, (int)t, cpu_freq, func_name, parent_name, (int)ranks_stat.first);
                for (auto &size_stat : ranks_stat.second) {
                    const PEAT_LNum calls = size_stat.second.prologs.size();
                    measured += calls;
                    const PET_Part_Stat prolog(size_stat.second.prologs, clocks_per_tick), epilog(size_stat.second.epilogs, clocks_per_tick);
                    line += peat_format(":{}:{}", size_stat.first, calls);
                    for (int i = 0; i < 4; i++)
                        line += peat_format(":{}:{}", prolog.val[i], epilog.val[i]);
                    table += peat_format("  {}: size {:10} calls {:8}", (int)PEAT_RT_Remark, size_stat.first, calls);
                    table += peat_format(" prolog min {:8} avg {:8} median {:8} max {:8} stdev {:10.2f}", prolog.val[0], prolog.val[1], prolog.val[2], prolog.val[3], prolog.st_dev);
                    table += peat_format(" epilog min {:8} avg {:8} median {:8} max {:8} stdev {:10.2f}\n", epilog.val[0], epilog.val[1], epilog.val[2], epilog.val[3], epilog.st_dev);
                }
                // puts: longer than the buffer of printf
                profile_file.puts(0, table);
                profile_file.puts(0, line + "\n");
            }
        }
    }
    if (measured == 0)
        peat_print(stderr, "The function split profile {} is empty: the trace has no transport records ({} calls).\n", name, stat.split_not_measured);
}

void PET_Core::no_more_events(PEAT_Bool enough_events)
{
    // gather events being estimated into one map
    std::map<PEAT_Rank, PET_Event *> events_being_estimated;
    PEAT_Clock min_start = LLONG_MAX;
    PET_Event *min_s_event = NULL;
    PET_Event *min_t_event = NULL;
    PET_ToR_Event *susp_event = NULL;
    std::map<PEAT_Clock, Estimation_Event *> progresses;
    for (std::vector<PET_Node>::iterator node_it = nodes.begin(); node_it != nodes.end(); ++node_it) {
        for (std::map<PEAT_Rank, PET_Rank>::iterator rank_it = node_it->ranks.begin(); rank_it != node_it->ranks.end(); ++rank_it) {
            for (std::vector<PET_Thread *>::iterator thread_it = rank_it->second.threads.begin(); thread_it != rank_it->second.threads.end(); ++thread_it) {
                if ((*thread_it)->event_being_estimated) {
                    PET_Event *event = (*thread_it)->event_being_estimated->get_estimated_event();
                    events_being_estimated[event->rank] = event;
                    if (event->get_event_type() == PET_EVENT_TYPE_TOR || event->get_event_type() == PET_EVENT_TYPE_TAR) {
                        PET_ToR_Event *t_event = static_cast<PET_ToR_Event *>(event);
                        if (t_event->tx_message.finish > 0 && t_event->rx_message.finish > 0) {
                            susp_event = t_event;
                        }
                    }
                    Estimation_Event *e_evt = rank_it->second.progress_engine.get_min_event();
                    if (e_evt)
                        progresses[e_evt->start] = e_evt;
                    if (min_s_event == NULL || event->ids < min_s_event->ids) {
                        min_s_event = event;
                    }
                    if (min_start > event->e_time.func.in) {
                        min_t_event = event;
                    }
                }
            }
        }
    }
    return;
}
void PET_Core::check_progress(PEAT_Bool enough_events, std::list<PET_Event *> &broken_events)
{
    if (!enough_events)
        useless_iterations++;
    else
        useful_iterations++;
    return;
}

PET_Event *PET_Core::get_prev_event(PET_Event *event, PEAT_Thread thread_id, PEAT_Bool reverse, PEAT_Bool use_cache)
{
    PET_Thread *pet_thread = event->get_thread();
    if (reverse) {
        std::list<PET_Event *>::reverse_iterator event_it;
        event_it = pet_thread->find_rpevent(event->e_time.func.in, event);
        if (event_it == pet_thread->active_events.rend() || pet_thread->active_events.empty()) {
            return NULL; // special case with collectives when they are not in the quque
        }
        //++event_it; // no need in this case
        return *event_it;
    } else {
        std::list<PET_Event *>::iterator event_it;
        event_it = pet_thread->find_event(event->e_time.func.in, use_cache);
        if (event_it == pet_thread->active_events.end() || pet_thread->active_events.empty() || event_it == pet_thread->active_events.begin()) {
            return NULL; // special case with collectives when they are not in the quque
        }
        --event_it;
        return *event_it;
    }
}
