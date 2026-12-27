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

#include "pet_parameters.h"
#include <cstdio>

static const char *protocol[]{
    "Reliable", "Unreliable"};
static const char *engines[]{
    "MPI Blocked", "MPI All", "Full"};
static const char *partitioned_modes[]{
    "after the last ready partition", "per ready partitions", "at start"};
void PET_Parameters::check()
{
    if (no_estimation) {
        if (target_freq != 0) {
            fprintf(stderr, "--no-estimation is specified together with target frequency. Target frequency is ignored\n");
            target_freq = 0;
        }
        if (target_ppn != 0) {
            fprintf(stderr, "--no-estimation is specified together with target PPN. Target PPN is ignored\n");
            target_ppn = 0;
        }
        if (target_numa_pp != 0) {
            fprintf(stderr, "--no-estimation is specified together with target Numa PPN. Target Numa PPN is ignored\n");
            target_numa_pp = 0;
        }
        if (user_regions_CPI_ratio != 1.0) {
            fprintf(stderr, "--no-estimation is specified together with User Regions Scale. User Regions Scale is ignored\n");
            user_regions_CPI_ratio = 1.0;
        }
        if (MPI_CPI_ratio != 1.0) {
            fprintf(stderr, "--no-estimation is specified together with MPI Regions Scale. MPI Regions Scale is ignored\n");
            MPI_CPI_ratio = 1.0;
        }
    }
}

void PET_Parameters::print()
{
    printf("Global Parameters used:\n");
    printf("Trace path %s.\n", input_path.c_str());
    printf("Output path %s.\n", output_path.c_str());
    printf("User Regions File: %s.\n", user_region_file.c_str());
    printf("Transport File: %s.\n", transport_file.c_str());
    printf("Trace Files: %s<%s|%s>.<rank>[.gz] %s%s.<rank>[.gz], %s%s[.gz].\n", trace_files.c_str(), mpi_files.c_str(), transport_files.c_str(), trace_files.c_str(), com_ext.c_str(), trace_files.c_str(), app_ext.c_str());
    if (mpi_time_file.length() > 0)
        printf("MPI Time File: %s.\n", mpi_time_file.c_str());
    if (target_map_file.length() > 0)
        printf("Target Map File: %s.\n", target_map_file.c_str());
    if (output_files.length() > 0)
        printf("Output Files : %s%s.<rank>%s[.gz].\n", trace_files.c_str(), mpi_files.c_str(), output_files.c_str());
    if (bind_files.length() > 0)
        printf("Bind Files: %s%s.<rank>[.gz].\n", trace_files.c_str(), bind_files.c_str());
    if (functions_split_file.length() > 0)
        printf("Function Splitting Template File: %s.\n", functions_split_file.c_str());
    printf("Protocol: %s.\n", protocol[use_up]);
    printf("Parallel Progress Engine: %s.\n", engines[progress_engine]);
    printf("Partitioned Transfers: %s.\n", partitioned_modes[partitioned_mode]);
    if (target_freq == 0) {
        printf("Target CPU Frequency: as input.\n");
    } else {
        printf("Target CPU Frequency: %lld.\n", target_freq);
    }
    printf("Eager Thresholds: intranode %lld, Internode:%lld\n", smp_eager_threshold, nic_eager_threshold);
    if (target_map_file.length() > 0) {
        printf("Target PPN: by the target map,");
    } else if (target_ppn == 0) {
        printf("Target PPN: as input,");
    } else {
        printf("Target PPN: %d,", target_ppn);
    }
    if (target_map_file.length() > 0) {
        printf("Numa PPN: by the target map.\n");
    } else if (target_numa_pp == 0) {
        printf("Numa PPN: as input.\n");
    } else {
        printf("Numa PPN: %d.\n", target_numa_pp);
    }
    printf("Target User Regions CPI Ratio (>1: faster): %lf\n", user_regions_CPI_ratio);
    printf("Target MPI CPI Ratio (>1: faster): %lf.\n", MPI_CPI_ratio);
    if (no_estimation) {
        printf("No estimation mode.\n");
    }
    printf("\n\n");
}
