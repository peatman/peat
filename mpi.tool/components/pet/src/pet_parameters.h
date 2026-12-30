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

#ifndef __PET_PARAMETERS_H__
#define __PET_PARAMETERS_H__
#include "pet_types.h"
#include "transenv.h"

#define GLOBAL_nic_EAGER_THRESHOLD 64000
#define GLOBAL_SMP_EAGER_THRESHOLD 16000
#define GLOBAL_SHORT_THRESHOLD 5120
#define GLOBAL_SHORT_THRESHOLD_INTRA 8
#define GLOBAL_SHORT_THRESHOLD_INTER 8
// --no-pe-split: the part that gets the whole time of a call without transport records and without a function split profile
enum PET_Part_Receiver {
    PET_Part_Receiver_PROLOG,
    PET_Part_Receiver_MEAT,
    PET_Part_Receiver_EPILOG,
    PET_Part_Receiver_MAX
};
/* pet --partitioned-mode: when the data of a partitioned send (MPI_Psend_init + MPI_Start) is transferred */
enum PET_Partitioned_Mode {
    PET_PARTITIONED_LAST = 0,  // one message, once every partition is marked ready (MPI_Pready*)
    PET_PARTITIONED_READY = 1, // a message per MPI_Pready* call, with the partitions it marks
    PET_PARTITIONED_START = 2, // one message at MPI_Start, as a persistent send (MPI_Send_init)
    PET_PARTITIONED_MAX
};
struct PET_Parameters : public Global_Parameters {
    std::string transport_file;
    std::string functions_split_file;
    std::string mpi_time_file;
    int model_output = 0;
    int pcontrol_mode = 0;
    PEAT_Rank pcontrol_mode_rank = PEAT_ERROR_INVALID_PARAM;
    PEAT_FREQ target_freq = 0;
    int progress_engine = 0;
    std::string fabric_file; // the switches and links between the target nodes, see fabric.h
    int partitioned_mode = 0; // when a partitioned send (MPI_Psend_init) transfers: PEAT_PARTITIONED_*
    int use_up = 0;
    int no_estimation = 0; // the whole pipeline without the time model (pipeline debugging)
    PEAT_Message_Size nic_eager_threshold = GLOBAL_nic_EAGER_THRESHOLD;
    PEAT_Message_Size smp_eager_threshold = GLOBAL_SMP_EAGER_THRESHOLD;
    PEAT_Bool nic_eager_given = false, smp_eager_given = false; // by the user: the transport profile does not change them
    PEAT_Message_Size short_threshold[PET_TRANSPORT_MAX] = {};
    PEAT_Bool HBM_enabled = false;
    PEAT_Ratio MPI_CPI_ratio = 1.0; // both: CPI of the traced CPU / CPI of the target one, > 1: the target is faster
    PEAT_Ratio user_regions_CPI_ratio = 1.0;
    PEAT_Ratio read_ahead_ratio = 0.0;
    PET_Transport_Selector transport_selector = PET_Transport_Selector_MIN;
    PET_Part_Receiver part_receiver = PET_Part_Receiver_EPILOG;
    int gather_transport_stat = 0;
    PEAT_Signed_Num onetime_pass_per_rank = PEAT_INVALID_SIZE;
    /* process_events() repeats its passes while they change something; written events are destroyed only after it
       returns, and every pass walks the written ones still in the lists: it returns once this many events per rank have
       been written since (--garbage-limit) */
    PEAT_Num garbage_limit_per_rank = 1000;
    int mat_ranks = 0; // --mat-ranks: number of MPI ranks of mat, 0: not given, trace.info tells it
    PEAT_Bool mat_print_on_send = false; // --mat-ranks: mat has been run with --print_on_send
    std::map<PEAT_Rank, std::string> pe_transport_files_in_rank;

    PET_Parameters()
    {
        short_threshold[PET_TRANSPORT_QPI] = GLOBAL_SHORT_THRESHOLD_INTRA;
        short_threshold[PET_TRANSPORT_DDR] = GLOBAL_SHORT_THRESHOLD_INTRA;
        short_threshold[PET_TRANSPORT_HBM] = GLOBAL_SHORT_THRESHOLD_INTRA;
        short_threshold[PET_TRANSPORT_NIC] = GLOBAL_SHORT_THRESHOLD_INTER;
    }
    void print();
    void check();
};
#endif // __PET_PARAMETERS_H__
