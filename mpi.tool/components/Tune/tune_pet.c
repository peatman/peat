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

#ifndef _GNU_SOURCE
#define _GNU_SOURCE // madvise()
#endif
#include "mpi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <x86intrin.h> // __rdtsc
#define MAX_HOSTNAME 255
const long sizes[] = {0, 16, 64, 512, 4096, 131072, 1048576, 67108864, 268435456, 1073741824};
const long steps[] = {1, 1, 4, 16, 128, 4096, 65536, 1048576, 268435456};
const long total_iterations[] = {100, 100, 100, 100, 50, 20, 10, 10, 10};
#define DYNAMIC_ALLOC
#define MAX_BUFFER (1073741824L + 1000)
#define BURST 8 // messages at once, see MPI_Ineighbor_alltoall
#define BURST_SIZE 16384 // the longest of them: a rendezvous message has no work after its arrival to measure

/* The pages under the buffers: a copy between processes (CMA) of a large message is up to twice faster on huge ones, so the
   profile fits only programs whose data are on the same pages. PET_TUNE_PAGES: small (default, 4 KB), huge (2 MB), system (as
   the system decides for a malloc of this size, see /sys/kernel/mm/transparent_hugepage/enabled) */
enum tune_pages { PAGES_SMALL, PAGES_HUGE, PAGES_SYSTEM };
static const char *pages_names[] = {"small", "huge", "system"};
#define HUGE_PAGE (2UL * 1024 * 1024)

static char *alloc_buffer(size_t size, enum tune_pages pages)
{
    void *buffer = NULL;
    if (pages == PAGES_SYSTEM)
        return malloc(size);
    size = (size + HUGE_PAGE - 1) / HUGE_PAGE * HUGE_PAGE;
    if (posix_memalign(&buffer, HUGE_PAGE, size) != 0)
        return NULL;
    // the pages must not be touched yet. Without huge pages in the kernel it fails, and the pages are small anyway
    if (madvise(buffer, size, pages == PAGES_HUGE ? MADV_HUGEPAGE : MADV_NOHUGEPAGE) != 0 && pages == PAGES_HUGE)
        perror("tune_pet: no huge pages");
    return buffer;
}

/* The delays of PET_SEND_DELAY, PET_RECV_DELAY and PET_WAIT_DELAY. Not usleep(): it takes more than 50 us instead of 1, and the call
   after such a sleep is longer */
static void busy_wait(int us)
{
    struct timespec t;
    long long end;
    if (us <= 0)
        return;
    clock_gettime(CLOCK_MONOTONIC, &t);
    end = t.tv_sec * 1000000000LL + t.tv_nsec + us * 1000LL;
    do
        clock_gettime(CLOCK_MONOTONIC, &t);
    while (t.tv_sec * 1000000000LL + t.tv_nsec < end);
}

/* Between the calls a program reads what it has received and writes what it will send: the caches are then as in the program, not
   as after the copies of the call before. A byte of every cache line, as IMB-P2P does. PET_TUNE_TOUCH=0: the buffers are left alone */
static int is_touched = 1;
static void touch_buffers(const char *received, char *to_send, long size)
{
    static volatile char sink;
    static char dummy = 0;
    long i;
    if (!is_touched)
        return;
    if (received)
        for (i = 0; i < size; i += 64)
            dummy += received[i];
    if (to_send)
        for (i = 0; i < size; i += 64)
            to_send[i] = dummy++;
    sink = dummy;
    (void)sink;
}

/* A program with more data than its caches hold sends from and receives into other places every time. PET_TUNE_SPREAD=<KB>: the
   messages go round two regions of this size each, for sending and for receiving; 0 (default): always the same buffers. The
   persistent requests keep theirs. All ranks step alike, so the two ends of a message stay aligned to each other */
static char *spread_base[2];
static long spread_size = 0, spread_position = 0;
static void next_buffers(char **buffer, char **buffer2, long size) // size: of the messages for all ranks
{
    const long page = 4096;
    size = (size + page - 1) / page * page;
    if (spread_size <= 0)
        return;
    if (size == 0)
        size = page;
    spread_position += size;
    if (spread_position + size > spread_size)
        spread_position = 0;
    *buffer = spread_base[0] + spread_position;
    *buffer2 = spread_base[1] + spread_position;
}

static void first_buffers(char **buffer, char **buffer2)
{
    if (spread_size <= 0)
        return;
    spread_position = 0;
    *buffer = spread_base[0];
    *buffer2 = spread_base[1];
}

static long huge_pages_kb(void) // of this process, -1: unknown
{
    char line[256];
    long kb = -1;
    FILE *smaps = fopen("/proc/self/smaps_rollup", "r");
    if (!smaps)
        return -1;
    while (fgets(line, sizeof(line), smaps))
        if (sscanf(line, "AnonHugePages: %ld", &kb) == 1)
            break;
    fclose(smaps);
    return kb;
}

int main(int argc, char **argv)
{
    MPI_Request req;
    MPI_Request reqs[2];
    MPI_Status status;
    MPI_Status statuses[2];
    int rank, size, requested = MPI_THREAD_SINGLE /*MPI_THREAD_MULTIPLE*/, provided;

#ifdef DYNAMIC_ALLOC
    char *buf;
    char *buf2;
#else
    static char array[MAX_BUFFER], array2[MAX_BUFFER];
    char *buf = array, *buf2 = array2;
#endif
    int i, j, k, num_reqs = 2;
    int pass, passes = 5; // over all loops and sizes, the iterations are divided among them
    int send_delay = 0, recv_delay = 0, wait_delay = 0;
    long tune_mask = -1;
    long size_mask = -1;
    long long t_start, t_stop;
    double w_start, w_stop; // MPI_Wtime at the same points: the time in seconds and the TSC frequency
    MPI_Init_thread(&argc, &argv, requested, &provided);

    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &size);

    char hostname[1024];
    gethostname(hostname, sizeof(hostname));
    if (argc >= 3) {
        char *endptr;
        int radix = atoi(argv[1]);
        tune_mask = strtol(argv[2], &endptr, radix);
        if (argc >= 4)
            size_mask = strtol(argv[3], &endptr, radix);
    }
    char *num_req_env = getenv("PET_SIM_REQS");
    if (num_req_env)
        num_reqs = atoi(num_req_env);
    char *touch_env = getenv("PET_TUNE_TOUCH");
    if (touch_env)
        is_touched = atoi(touch_env) != 0;
    char *passes_env = getenv("PET_TUNE_PASSES");
    if (passes_env && atoi(passes_env) > 0)
        passes = atoi(passes_env);
    char *send_delay_env = getenv("PET_SEND_DELAY");
    if (send_delay_env)
        send_delay = atoi(send_delay_env);
    char *wait_delay_env = getenv("PET_WAIT_DELAY");
    if (wait_delay_env)
        wait_delay = atoi(wait_delay_env);
    char *recv_delay_env = getenv("PET_RECV_DELAY");
    if (recv_delay_env)
        recv_delay = atoi(recv_delay_env);
    printf("rank=%d, on host %s, tune_mask=%ld size_mask=%ld, levels=%d-%d\n", rank, hostname, tune_mask, size_mask, requested, provided);
    printf("rank=%d,send_delay=%d, recv_delay=%d, wait_delay=%d\n", rank, send_delay, recv_delay, wait_delay);

    if (num_reqs <= 0)
        num_reqs = 2;
    // as large as the messages need
    long buf_size = 65536; // of the last MPI_Alltoall
    for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++)
        if ((size_mask & (1 << k)) && buf_size < sizes[k + 1])
            buf_size = sizes[k + 1];
    buf_size = buf_size > MAX_BUFFER / size ? MAX_BUFFER : buf_size * size; // a message for every rank
#ifdef DYNAMIC_ALLOC
    enum tune_pages pages = PAGES_SMALL;
    char *pages_env = getenv("PET_TUNE_PAGES");
    if (pages_env && strcmp(pages_env, "huge") == 0)
        pages = PAGES_HUGE;
    else if (pages_env && strcmp(pages_env, "system") == 0)
        pages = PAGES_SYSTEM;
    else if (pages_env && strcmp(pages_env, "small") != 0 && rank == 0)
        printf("PET_TUNE_PAGES is small, huge or system, not %s. Small pages are taken.\n", pages_env);
    char *spread_env = getenv("PET_TUNE_SPREAD");
    if (spread_env && atol(spread_env) > 0) {
        spread_size = atol(spread_env) * 1024;
        if (spread_size < 2 * buf_size) // two places at least
            spread_size = 2 * buf_size;
        if (spread_size > MAX_BUFFER)
            spread_size = buf_size < MAX_BUFFER ? MAX_BUFFER : 0; // no room to go round
        if (spread_size > 0)
            buf_size = spread_size;
    }
    buf = spread_base[0] = alloc_buffer(buf_size, pages);
    buf2 = spread_base[1] = alloc_buffer(buf_size, pages);
    if (!buf || !buf2) {
        printf("rank=%d, no memory for the buffers.\n", rank);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }
#endif
#if 1
#pragma omp target data map(from : buf, buf2)
#pragma omp parallel for
    for (i = 0; i < buf_size; i++) {
        buf[i] = i;
        buf2[i] = buf_size - i;
    }
#endif
#ifdef DYNAMIC_ALLOC
    printf("rank=%d, pages of the buffers (2 x %ld KB): %s, the process has %ld KB on huge pages\n", rank, buf_size / 1024, pages_names[pages], huge_pages_kb());
#endif
    if (rank == 0)
        printf("passes=%d, buffers are %s between the calls, %s\n", passes, is_touched ? "touched" : "not touched", spread_size > 0 ? "other ones for every message" : "the same for every message");
    w_start = MPI_Wtime();
    t_start = __rdtsc();
    for (pass = 0; pass < passes; pass++) { // a disturbance of the machine spoils a part of the calls of a size, not all of them
        long iterations[sizeof(total_iterations) / sizeof(total_iterations[0])];
        for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++)
            iterations[k] = total_iterations[k] * (pass + 1) / passes - total_iterations[k] * pass / passes;
        if (rank == 0)
            printf("Rank %d. Pass %d of %d.\n", rank, pass + 1, passes);
        if (rank == 0)
            printf("Rank %d. Testing MPI_Send...\n", rank);
        // ordinal send
        if (tune_mask & 1) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(rank & 1 ? buf : NULL, NULL, j);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, rank & 1 ? NULL : buf, j);
                            if (rank & 1) {
                                MPI_Recv(buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &status);
                                buf[0] = 0;
                            } else {
                                MPI_Send(buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD);
                            }
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }
        // sync send
        if (rank == 0)
            printf("Rank %d. Testing MPI_Ssend...\n", rank);
        if (tune_mask & 2) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(rank & 1 ? buf : NULL, NULL, j);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, rank & 1 ? NULL : buf, j);
                            if (rank & 1) {
                                MPI_Recv(buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &status);
                            } else {
                                MPI_Ssend(buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD);
                            }
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }
        // ready send
        /*
            if (rank==0) printf("Rank %d. Testing MPI_Rsend...\n",rank);
            if ( tune_mask & 4 ) {
                for ( k = 0; k < sizeof( steps ) / sizeof( steps[0] ); k++ ) {
                    if (size_mask&(1<<k) ) {
                                if (rank==0) printf( "Rank %d. Testing sizes %ld-%ld.\n",rank,sizes[k],sizes[k+1] );
                    for ( j = sizes[k]; j < sizes[k + 1]; j += steps[k] ) {
                        for ( i = 0; i < iterations[k]; i++ ) {
                            if ( rank & 1 ) {
                                if (recv_delay>0) usleep( recv_delay );
                                                        // printf( "Rank=%d, Entering Recv.\n",rank );
                                MPI_Recv( buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &status );
                                //MPI_Recv( buf, j, MPI_CHAR, rank - 1, rank - 1, MPI_COMM_WORLD, &status );
                                                        // printf( "Rank=%d, Leaving Recv.\n",rank );
                            } else {
                                if (send_delay>0) usleep( send_delay );
                                MPI_Rsend( buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD );
                            }
                        }
                    }
                    } else if (rank==0) printf( "Rank=%d, Skipped sizes %ld-%ld.\n",rank,sizes[k],sizes[k+1] );
                }
                if (rank==0) printf( "Rank=%d, Done.\n",rank );
            } else {
                if (rank==0) printf( "Rank=%d, Skipped.\n",rank );
            }
        */
        // nonblocking send
        if (rank == 0)
            printf("Rank %d. Testing MPI_Isend...\n", rank);
        if (tune_mask & 8) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(rank & 1 ? buf : NULL, NULL, j);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, rank & 1 ? NULL : buf, j);
                            if (rank & 1) {
                                MPI_Recv(buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &status);
                            } else {
                                MPI_Isend(buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &req);
                                busy_wait(wait_delay);
                                MPI_Wait(&req, &status);
                            }
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }
        // nonblocking sync send
        if (rank == 0)
            printf("Rank %d. Testing MPI_Issend...\n", rank);
        if (tune_mask & 16) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(rank & 1 ? buf : NULL, NULL, j);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, rank & 1 ? NULL : buf, j);
                            if (rank & 1) {
                                MPI_Recv(buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &status);
                            } else {
                                MPI_Issend(buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &req);
                                busy_wait(wait_delay);
                                MPI_Wait(&req, &status);
                            }
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }
        /*
        // nonblocking ready send
            if (rank==0) printf("Rank %d. Testing MPI_Irsend...\n",rank);
            if ( tune_mask & 32 ) {
                for ( k = 0; k < sizeof( steps ) / sizeof( steps[0] ); k++ ) {
                    if (size_mask&(1<<k) ) {
                                if (rank==0) printf( "Rank %d. Testing sizes %ld-%ld.\n",rank,sizes[k],sizes[k+1] );
                    for ( j = sizes[k]; j < sizes[k + 1]; j += steps[k] ) {
                        for ( i = 0; i < iterations[k]; i++ ) {
                            if ( rank & 1 ) {
                                if (recv_delay>0) usleep( recv_delay );
                                MPI_Recv( buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &status );
                                //MPI_Recv( buf, j, MPI_CHAR, rank - 1, rank - 1, MPI_COMM_WORLD, &status );
                            } else {
                                if (send_delay>0) usleep( send_delay );
                                MPI_Irsend( buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &req );
                                if (wait_delay>0) usleep( wait_delay );
                                MPI_Wait( &req, &status );
                            }
                        }
                    }
                    } else if (rank==0) printf( "Rank=%d, Skipped sizes %ld-%ld.\n",rank,sizes[k],sizes[k+1] );
                }
                if (rank==0) printf( "Rank=%d, Done.\n",rank );
            } else {
                if (rank==0) printf( "Rank=%d, Skipped.\n",rank );
            }
        */
        // persistent send
        if (rank == 0)
            printf("Rank %d. Testing MPI_Start/send...\n", rank);
        if (tune_mask & 64) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        if ((rank & 1) == 0) {
                            MPI_Send_init(buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &req);
                        }
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(rank & 1 ? buf : NULL, rank & 1 ? NULL : buf, j);
                            if (rank & 1) {
                                MPI_Recv(buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &status);
                            } else {
                                MPI_Start(&req);
                                busy_wait(wait_delay);
                                MPI_Wait(&req, &status);
                            }
                        }
                        if ((rank & 1) == 0) {
                            MPI_Request_free(&req);
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }
        if (rank == 0)
            printf("Rank %d. Testing MPI_Start/ssend...\n", rank);
        if (tune_mask & 128) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        if ((rank & 1) == 0) {
                            MPI_Ssend_init(buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &req);
                        }
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(rank & 1 ? buf : NULL, rank & 1 ? NULL : buf, j);
                            if (rank & 1) {
                                MPI_Recv(buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &status);
                            } else {
                                MPI_Start(&req);
                                busy_wait(wait_delay);
                                MPI_Wait(&req, &status);
                            }
                        }
                        if ((rank & 1) == 0) {
                            MPI_Request_free(&req);
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }
        /*
            if (rank==0) printf("Rank %d. Testing MPI_Start/rsend...\n",rank);
            if ( tune_mask & 256 ) {
                for ( k = 0; k < sizeof( steps ) / sizeof( steps[0] ); k++ ) {
                    if (size_mask&(1<<k) ) {
                                if (rank==0) printf( "Rank %d. Testing sizes %ld-%ld.\n",rank,sizes[k],sizes[k+1] );
                    for ( j = sizes[k]; j < sizes[k + 1]; j += steps[k] ) {
                        if ( (rank & 1) == 0 ) {
                            MPI_Rsend_init( buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &req );
                        }
                        for ( i = 0; i < iterations[k]; i++ ) {
                            if ( rank & 1 ) {
                                if (recv_delay>0) usleep( recv_delay );
                                //MPI_Recv( buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &status );
                                MPI_Recv( buf, j, MPI_CHAR, rank - 1, rank - 1, MPI_COMM_WORLD, &status );
                            } else {
                                if (send_delay>0) usleep( send_delay );
                                MPI_Start( &req );
                                if (wait_delay>0) usleep( wait_delay );
                                MPI_Wait( &req, &status );
                            }
                        }
                        if ( (rank & 1) == 0 ) {
                            MPI_Request_free( &req );
                        }
                    }
                    } else if (rank==0) printf( "Rank=%d, Skipped sizes %ld-%ld.\n",rank,sizes[k],sizes[k+1] );
                }
                if (rank==0) printf( "Rank=%d, Done.\n",rank );
            } else {
                if (rank==0) printf( "Rank=%d, Skipped.\n",rank );
            }
        */
        /*
            if (rank==0) printf("Rank %d. Testing MPI_Start/bsend...\n",rank);
            if ( tune_mask & 512 ) {
                for ( k = 0; k < sizeof( steps ) / sizeof( steps[0] ); k++ ) {
                    if (size_mask&(1<<k) ) {
                                if (rank==0) printf( "Rank %d. Testing sizes %ld-%ld.\n",rank,sizes[k],sizes[k+1] );
                    for ( j = sizes[k]; j < sizes[k + 1]; j += steps[k] ) {
                        if ( (rank & 1) == 0 ) {
                            MPI_Bsend_init( buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &req );
                        }
                        for ( i = 0; i < iterations[k]; i++ ) {
                            if ( rank & 1 ) {
                                MPI_Recv( buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &status );
                            } else {
                                usleep( 10 );
                                MPI_Start( &req );
                                MPI_Wait( &req, &status );
                            }
                        }
                        if ( (rank & 1) == 0 ) {
                            MPI_Request_free( &req );
                        }
                    }
                    } else if (rank==0) printf( "Rank=%d, Skipped sizes %ld-%ld.\n",rank,sizes[k],sizes[k+1] );
                }
                if (rank==0) printf( "Rank=%d, Done.\n",rank );
            } else {
                if (rank==0) printf( "Rank=%d, Skipped.\n",rank );
            }
        */
        if (rank == 0)
            printf("Rank %d. Testing MPI_Startall/send...\n", rank);
        if (tune_mask & 512) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        if ((rank & 1) == 0) {
                            MPI_Send_init(buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &reqs[0]);
                            // MPI_Send_init( buf2, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &reqs[1] );
                        } else {
                            MPI_Recv_init(buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &reqs[0]);
                            // MPI_Recv_init( buf2, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &reqs[1] );
                        }
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(rank & 1 ? buf : NULL, rank & 1 ? NULL : buf, j);
                            MPI_Startall(1, reqs);
                            busy_wait(wait_delay);
                            MPI_Waitall(1, reqs, statuses);
                        }
                        MPI_Request_free(&reqs[0]);
                        // MPI_Request_free( &reqs[1] );
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
#if 0
    		for ( k = 0; k < sizeof( steps ) / sizeof( steps[0] ); k++ ) {
    		    if (size_mask&(1<<k) ) {
                            if (rank==0) printf( "Rank %d. Testing sizes %ld-%ld.\n",rank,sizes[k],sizes[k+1] );	
    			for ( j = sizes[k]; j < sizes[k + 1]; j += steps[k] ) {
    				if ( (rank & 1) == 0 ) {
    					MPI_Send_init( buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &reqs[0] );
    					MPI_Recv_init( buf2, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &reqs[1] );
    				} else {
    					MPI_Send_init( buf, j, MPI_CHAR, rank - 1, rank, MPI_COMM_WORLD, &reqs[0] );
    					MPI_Recv_init( buf2, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &reqs[1] );
    				}
    				for ( i = 0; i < iterations[k]; i++ ) {
    					if ( !(rank & 1) ) {
    						usleep( 10 );
    					}
    					MPI_Startall( 2, reqs );
    					MPI_Waitall( 2, reqs, statuses );
    				}
    				MPI_Request_free( &reqs[0] );
    				MPI_Request_free( &reqs[1] );
    			}
    		    } else if (rank==0) printf( "Rank=%d, Skipped sizes %ld-%ld.\n",rank,sizes[k],sizes[k+1] );	
    		}
#endif
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }

        // collective bcast send
        if (rank == 0)
            printf("Rank %d. Testing MPI_Bcast/MPIC_Send...\n", rank);
        if (tune_mask & 1024) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(rank & 1 ? buf : NULL, NULL, j);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, rank & 1 ? NULL : buf, j);
                            MPI_Bcast(buf, j, MPI_CHAR, 0, MPI_COMM_WORLD);
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }

        // collective scatter send
        if (rank == 0)
            printf("Rank %d. Testing MPI_Scatter/MPIC_Isend...\n", rank);
        if (tune_mask & 2048) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        if ((long)j * size > MAX_BUFFER) { // the root's send buffer holds j bytes for every rank
                            if (rank == 0)
                                printf("Rank %d. Skipped sizes from %d: %d ranks need more than the send buffer.\n", rank, j, size);
                            break;
                        }
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(rank ? buf2 : NULL, NULL, j);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, rank ? NULL : buf, (long)j * size); // a part for every rank
                            MPI_Scatter(buf, j, MPI_CHAR, buf2, j, MPI_CHAR, 0, MPI_COMM_WORLD);
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }

        // nonblocking send
        if (rank == 0)
            printf("Rank %d. Testing Multiple MPI_Isend...\n", rank);
        if (tune_mask & 4096) {
            first_buffers(&buf, &buf2);
            MPI_Status statuses[num_reqs];
            MPI_Request requests[num_reqs];
            if (rank == 0)
                printf("Number of requests=%d...\n", num_reqs);

            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : 10); // the receives are posted first
                            touch_buffers(rank & 1 ? buf : NULL, NULL, j);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, rank & 1 ? NULL : buf, j);
                            int cur_req;
                            if (rank & 1) {
                                for (cur_req = 0; cur_req < num_reqs; cur_req++) {
                                    MPI_Irecv(buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &requests[cur_req]);
                                }
                            } else {
                                for (cur_req = 0; cur_req < num_reqs; cur_req++) {
                                    MPI_Isend(buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &requests[cur_req]);
                                }
                            }
                            busy_wait(wait_delay);
                            MPI_Waitall(num_reqs, requests, statuses);
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }

        if (rank == 0)
            printf("Rank %d. Testing Cross Multiple MPI_Isend...\n", rank);
        if (tune_mask & 8192) {
            first_buffers(&buf, &buf2);
            MPI_Status statuses[num_reqs * 2];
            MPI_Request requests[num_reqs * 2];
            if (rank == 0)
                printf("Number of requests=%d...\n", num_reqs);

            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        for (i = 0; i < iterations[k]; i++) {
                            touch_buffers(buf, NULL, j);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, buf, j);
                            int cur_req;
                            if (rank & 1) {
                                for (cur_req = 0; cur_req < num_reqs; cur_req++) {
                                    MPI_Irecv(buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &requests[2 * cur_req]);
                                    MPI_Isend(buf, j, MPI_CHAR, rank - 1, rank, MPI_COMM_WORLD, &requests[2 * cur_req + 1]);
                                }
                            } else {
                                for (cur_req = 0; cur_req < num_reqs; cur_req++) {
                                    MPI_Irecv(buf, j, MPI_CHAR, MPI_ANY_SOURCE, MPI_ANY_TAG, MPI_COMM_WORLD, &requests[2 * cur_req]);
                                    MPI_Isend(buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD, &requests[2 * cur_req + 1]);
                                }
                            }
                            busy_wait(wait_delay);
                            MPI_Waitall(num_reqs * 2, requests, statuses);
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }

        // collective bcast send
        if (rank == 0)
            printf("Rank %d. Testing MPI_Ibcast/MPIC_Isend...\n", rank);
        if (tune_mask & 16384) {
            first_buffers(&buf, &buf2);
            MPI_Status statuses[num_reqs * 3];
            MPI_Request requests[num_reqs * 3];
            MPI_Comm masters[num_reqs];
            MPI_Comm smps[num_reqs];
            MPI_Comm worlds[num_reqs];
            MPI_Comm comm_smp;
            MPI_Group grp_world, grp_smp, grp_master;
            char localhost[MAX_HOSTNAME];
            char all_hosts[size * MAX_HOSTNAME], *temp_host;
            gethostname(localhost, MAX_HOSTNAME);
            int local_ranks[size];
            int all_ranks[size];
            int rank_smp, local_ranks_num;

            MPI_Allgather(localhost, MAX_HOSTNAME, MPI_BYTE, all_hosts, MAX_HOSTNAME, MPI_BYTE, MPI_COMM_WORLD);

            for (i = 0, temp_host = all_hosts, local_ranks_num = 0; i < size; temp_host += MAX_HOSTNAME, i++) {
                if (strcmp(localhost, temp_host) == 0)
                    local_ranks[local_ranks_num++] = i;
            }

            MPI_Comm_group(MPI_COMM_WORLD, &grp_world);
            MPI_Group_incl(grp_world, local_ranks_num, local_ranks, &grp_smp);
            MPI_Comm_create(MPI_COMM_WORLD, grp_smp, &comm_smp);
            printf("Rank %d check 1 ...\n", rank);

            MPI_Comm_rank(comm_smp, &rank_smp);
            i = (rank_smp == 0);
            MPI_Allgather(&i, 1, MPI_INT, all_ranks, 1, MPI_INT, MPI_COMM_WORLD);

            for (i = 0, local_ranks_num = 0; i < size; i++) {
                if (all_ranks[i] > 0)
                    local_ranks[local_ranks_num++] = i;
            }
            printf("Rank %d check 2 ...\n", rank);

            MPI_Group_incl(grp_world, local_ranks_num, local_ranks, &grp_master);

            if (0) {
                for (i = 0; i < num_reqs; i++) {
                    MPI_Comm_create(MPI_COMM_WORLD, grp_master, &masters[i]);
                    MPI_Comm_create(MPI_COMM_WORLD, grp_smp, &smps[i]);
                    MPI_Comm_create(MPI_COMM_WORLD, grp_world, &worlds[i]);
                }
            }
            MPI_Comm_free(&comm_smp);
            printf("Rank %d check 3 ...\n", rank);
            if (0) {
                if (rank == 0)
                    printf("Number of requests=%d...\n", num_reqs);
                for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                    if (size_mask & (1 << k)) {
                        if (rank == 0)
                            printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                        for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                            for (i = 0; i < iterations[k]; i++) {
                                busy_wait(rank & 1 ? recv_delay : send_delay);
                                touch_buffers(rank & 1 ? buf : NULL, NULL, j);
                                next_buffers(&buf, &buf2, (long)j * size);
                                touch_buffers(NULL, rank & 1 ? NULL : buf, j);
                                int cur_req;
                                for (cur_req = 0; cur_req < num_reqs; cur_req++) {
                                    MPI_Ibcast(buf, j, MPI_CHAR, 0, smps[cur_req], &requests[cur_req * 3 + 0]);
                                    MPI_Ibcast(buf, j, MPI_CHAR, 0, masters[cur_req], &requests[cur_req * 3 + 1]);
                                    MPI_Ibcast(buf, j, MPI_CHAR, 0, worlds[cur_req], &requests[cur_req * 3 + 2]);
                                }
                                busy_wait(wait_delay);
                                MPI_Waitall(num_reqs * 3, requests, statuses);
                            }
                        }
                    } else if (rank == 0)
                        printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                }
            }
            if (0) {
                for (i = 0; i < num_reqs; i++) {
                    MPI_Comm_free(&masters[i]);
                    MPI_Comm_free(&smps[i]);
                    MPI_Comm_free(&worlds[i]);
                }
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }

        // both directions at once inside a collective: on two ranks one MPIC_Sendrecv of j bytes
        if (rank == 0)
            printf("Rank %d. Testing MPI_Allgather/MPIC_Sendrecv...\n", rank);
        if (tune_mask & 32768) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        if ((long)j * size > MAX_BUFFER) { // the receive buffer holds j bytes of every rank
                            if (rank == 0)
                                printf("Rank %d. Skipped sizes from %d: %d ranks need more than the receive buffer.\n", rank, j, size);
                            break;
                        }
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(buf2, NULL, (long)j * size);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, buf, j);
                            MPI_Allgather(buf, j, MPI_CHAR, buf2, j, MPI_CHAR, MPI_COMM_WORLD);
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }

        // the same by the schedule of a nonblocking collective: one MPIC_Isend and one MPIC_Irecv of j bytes
        if (rank == 0)
            printf("Rank %d. Testing MPI_Iallgather/MPIC_Isend/MPIC_Irecv...\n", rank);
        if (tune_mask & 65536) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        if ((long)j * size > MAX_BUFFER) { // the receive buffer holds j bytes of every rank
                            if (rank == 0)
                                printf("Rank %d. Skipped sizes from %d: %d ranks need more than the receive buffer.\n", rank, j, size);
                            break;
                        }
                        for (i = 0; i < iterations[k]; i++) {
                            busy_wait(rank & 1 ? recv_delay : send_delay);
                            touch_buffers(buf2, NULL, (long)j * size);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, buf, j);
                            MPI_Iallgather(buf, j, MPI_CHAR, buf2, j, MPI_CHAR, MPI_COMM_WORLD, &req);
                            busy_wait(wait_delay);
                            MPI_Wait(&req, &status);
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }

        // ping-pong of short messages: the latency, pet -g needs messages both ways and receives that wait
        if (rank == 0)
            printf("Rank %d. Testing ping-pong...\n", rank);
        if (tune_mask & 131072) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < 4; k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        for (i = 0; i < iterations[k]; i++) {
                            touch_buffers(buf, NULL, j);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, buf, j);
                            if (rank & 1) {
                                MPI_Recv(buf, j, MPI_CHAR, rank - 1, rank - 1, MPI_COMM_WORLD, &status);
                                MPI_Send(buf, j, MPI_CHAR, rank - 1, rank, MPI_COMM_WORLD);
                            } else {
                                MPI_Send(buf, j, MPI_CHAR, rank + 1, rank, MPI_COMM_WORLD);
                                MPI_Recv(buf, j, MPI_CHAR, rank + 1, rank + 1, MPI_COMM_WORLD, &status);
                            }
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }

        // messages of a rank to itself: its processor copies them twice, pet -g writes a transport of their own (5). MPI_Send would not do:
        // it returns when the data is in the queue, the copy out of it is in the call that completes the receive
        if (rank == 0)
            printf("Rank %d. Testing MPI_Sendrecv to itself...\n", rank);
        if (tune_mask & 262144) {
            first_buffers(&buf, &buf2);
            for (k = 0; k < sizeof(steps) / sizeof(steps[0]); k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1]; j += steps[k]) {
                        for (i = 0; i < iterations[k]; i++) {
                            touch_buffers(buf2, NULL, j);
                            next_buffers(&buf, &buf2, (long)j * size);
                            touch_buffers(NULL, buf, j);
                            MPI_Sendrecv(buf, j, MPI_CHAR, rank, rank, buf2, j, MPI_CHAR, rank, rank, MPI_COMM_WORLD, &status);
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }

        // several short messages that are there already when the call begins to wait, all of one nonblocking collective: the progress takes
        // them one by one, from a release of a request to the next one is the whole work on a message, the pass of the progress included
        if (rank == 0)
            printf("Rank %d. Testing MPI_Ineighbor_alltoall, %d messages at once...\n", rank, BURST);
        if (tune_mask & 524288) {
            int sources[BURST], targets[BURST];
            MPI_Comm burst;
            for (i = 0; i < BURST; i++) { // all other ranks in turn: messages of different senders take longer than those of one
                sources[i] = (rank + 1 + i % (size - 1)) % size;
                targets[i] = (rank + size - 1 - i % (size - 1)) % size;
            }
            MPI_Dist_graph_create_adjacent(MPI_COMM_WORLD, BURST, sources, MPI_UNWEIGHTED, BURST, targets, MPI_UNWEIGHTED, MPI_INFO_NULL, 0, &burst);
            first_buffers(&buf, &buf2);
            for (k = 0; k < 5; k++) {
                if (size_mask & (1 << k)) {
                    if (rank == 0)
                        printf("Rank %d. Testing sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
                    for (j = sizes[k]; j < sizes[k + 1] && j <= BURST_SIZE; j += steps[k]) {
                        for (i = 0; i < (iterations[k] + 9) / 10; i++) { // a call has many messages and many records
                            touch_buffers(buf2, NULL, (long)j * BURST);
                            next_buffers(&buf, &buf2, (long)j * BURST);
                            touch_buffers(NULL, buf, (long)j * BURST);
                            MPI_Ineighbor_alltoall(buf, j, MPI_CHAR, buf2, j, MPI_CHAR, burst, &req);
                            busy_wait(10); // the messages come meanwhile
                            MPI_Wait(&req, &status);
                        }
                    }
                } else if (rank == 0)
                    printf("Rank=%d, Skipped sizes %ld-%ld.\n", rank, sizes[k], sizes[k + 1]);
            }
            MPI_Comm_free(&burst);
            if (rank == 0)
                printf("Rank=%d, Done.\n", rank);
        } else {
            if (rank == 0)
                printf("Rank=%d, Skipped.\n", rank);
        }
    }

    first_buffers(&buf, &buf2);
    MPI_Alltoall(buf, 65536, MPI_CHAR, buf2, 65536, MPI_CHAR, MPI_COMM_WORLD);
    t_stop = __rdtsc();
    w_stop = MPI_Wtime();
    double t_time = w_stop - w_start;
    double tsc_freq = t_time > 0 ? ((double)t_stop - (double)t_start) / t_time : 0;

    printf("rank=%d, time=%lld %lld %lld (%lf s, TSC %.3f GHz)\n", rank, t_start, t_stop, t_stop - t_start, t_time, tsc_freq / 1e9);
#ifdef DYNAMIC_ALLOC
    free(spread_base[0]);
    free(spread_base[1]);
#endif
    MPI_Finalize();
    return 0;
}
