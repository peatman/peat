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

/* What a shim library (libtractor.transport.<api>.so, built once and preloaded next to any core library) may use of the
 * core: one plain C structure, t_shared, defined and exported by every core library. The shims never see struct tractor,
 * whose layout depends on the build switches of the core (TRANSPORT, HWCOUNTERS, MEMPROFILE, DIAG, GPU, ...); the core
 * reaches its own objects behind the function pointers.
 *
 * Rules, so that a shim and a core built apart keep fitting:
 * - members are only appended, never removed, reordered or changed; a change of the meaning of a member raises
 *   T_SHIM_STATE_VERSION; size is the core's sizeof, a shim needs it to cover the members it uses
 * - no #ifdef'd members, plain C types only (no std:: containers, no class objects)
 * - t_shared is a constant (static) initialization in the core: it is valid as soon as the core is loaded, before any
 *   constructor of the core has run; only the run-time flags change later
 *
 * Shims can be loaded at the same time, also two copies of one (the core has no event class built in): register_class()
 * lets only one copy of a class set itself up. */
#ifndef __T_SHIM_STATE_H__
#define __T_SHIM_STATE_H__

#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

#define T_SHIM_STATE_VERSION 1

struct msl_event;
struct msl_extras_counters;
struct t_shim_class;

#if defined(__CPLUSPLUS__) || defined(__cplusplus)
extern "C" {
#endif

struct t_shim_state {
    int version; /* T_SHIM_STATE_VERSION of the core */
    int size;    /* sizeof(t_shim_state) of the core */

    /* transport records (TRANSPORT=on cores; the function pointers are NULL in the others) */
    int t_permit_collect_transport;                                       /* set once the core is ready to take them */
    int (*get_tid)(pid_t tid_in);                                         /* tractor's index of the calling thread */
    void (*transport_allocate_event)(int tid, msl_event **event, short func_id); /* a new transport record */
    int (*transport_reuse_event)(int tid, msl_event **event, short func_id);     /* the last one again, if the same call */

    /* --- appended for the event-class shims (OMPT first) --- */
    /* values of the core, copied by it whenever it sets them (t_shim_sync in tractor.cpp); tractor_initialized is
       set last, a shim records nothing before */
    int tractor_initialized;
    int t_max_threads;
    int t_max_nesting_levels;
    int max_ret_level;           /* stack unwinding, see stack_unwind in t_defines.h */
    int *ret_levels;
    int num_addrs;
    int full_ompt_unwind;
    void *lowval, *highval, *binval, *lowfort, *highfort;
    int parse_openmp;            /* no effect (always 1): kept for the layout, the OMPT shim records when it is loaded */
    /* records */
    int (*current_level)(int tid);                                                /* nesting depth of the thread */
    void (*allocate_event)(int tid, int level, msl_event **event, void ***addrs); /* a new record at that level and
                                                                                     where its return addresses go */
    /* a class of events that is being set up (struct t_shim_class, which has to stay valid: static). Returns 0 when a
       class of that name is registered already (two copies of the same shim
       loaded at once): the caller must then not set itself up. Thread-safe, usable before the core's
       constructor has run. */
    int (*register_class)(const struct t_shim_class *cls);

    /* --- appended for the OpenACC shim --- */
    int (*write_records)(int tid, int level, const long long *values, int num); /* extras of the last record */
    int parse_openacc; /* no effect (always 1): kept for the layout, the OpenACC shim records when it is loaded */

    /* --- appended for the CUDA shim (CUPTI, cuBLAS) --- */
    int (*enter_call)(int tid);              /* a call opens a nesting level: its level */
    void (*leave_call)(int tid);
    long long (*child_base)(int tid, int level); /* records of the next level so far (children = growth since entry) */
    void (*t_check_chain)(int tid, int level);   /* after a record is complete */
    int t_pid, t_max_tid_num;                /* thread lanes (CUPTI streams): tractor threads no system thread has */
    const char *(*cuda_kernel_name)(int idx); /* set by the CUDA class: name of a kernel record (msl_event.cuda.name_index) */

    /* --- appended for the OpenCL / Level Zero shims --- */
    int (*write_record)(int tid, int level, long long value); /* one extra of the last record */

    /* --- appended for builds of the core and the shims apart (Makefile, CMake) --- */
    int timer; /* T_SHIM_TIMER of the core: the shims take their timestamps with the same clock (t_time.h) */
    /* --- appended for the MPI layer (libtractor.<mpi>.so): it reaches the core through t_shared only --- */
    /* records with counters (msl_extras_counters: return addresses, hardware counter and memory samples) */
    void (*allocate_record)(int tid, int level, int skip_dump, msl_event **event, struct msl_extras_counters *counters);
    int (*reuse_record)(int tid, int level, msl_event **event, struct msl_extras_counters *counters, short func_id);
    int (*discard_record)(int tid, int level, msl_event **event, long long children_base);
    void (*uncount_record)(int tid, int level); /* the second record of a pair (sendrecv) */
    msl_event *(*last_record)(int tid, int level);
    /* counter samples (hardware counters, memory; 0 bytes without): entry into a sample buffer, then into the record
       with the exit sample (sample NULL: the entry is in the record already, counters_entry) */
    int counters_size;
    void (*counters_read)(void *sample);
    void (*counters_entry)(struct msl_extras_counters *counters);
    void (*counters_store)(struct msl_extras_counters *counters, const void *sample);
    void (*counters_copy)(struct msl_extras_counters *dst, const struct msl_extras_counters *src);
    int compress_events; /* PEAT_TRACTOR_COMPRESS_EVENTS */
    int abort_sleep;     /* seconds MPI_Abort waits for the trace to be written */
    /* the core's part of MPI_Init, MPI_Finalize, MPI_Abort and MPI_Pcontrol */
    void (*post_mpi_init)(void);
    void (*ptpd_init)(void);
    void (*post_ptpd_init)(void);
    void (*pre_finalize)(int abort);
    void (*ptpd_finalize)(void);
    void (*finalize)(void);
    void (*abort)(void);
    void (*pc_change_state)(int ctl);
    /* VIRT2PHYS builds: the physical pages (pagemap, kpageflags) of the buffers of a finished MPI record; NULL otherwise */
    void (*virt2phys)(msl_event *event);

    /* --- appended for the MPI layer and the shims: the core's globals their wrappers read and update. They reach
       them through these pointers, never by symbol (a shim loaded without a core must load and stay inert): under
       _T_MPI_LAYER_, _T_CLASS_SHIM_ and _T_TRANSPORT_SHIM_ the names below map to them (end of this file) --- */
    int *p_counting_permit;
    char *p_counting_permission;          /* [MPI_MAX_FUNCID_THROUGH] */
    char *p_counting_permission_pcontrol; /* [MPI_MAX_FUNCID_THROUGH] */
    char *p_fullstack_permission;         /* [MPI_MAX_FUNCID_THROUGH] */
    long long *p_overall_durations;       /* [MPI_MAX_FUNCID_THROUGH], NULL without _TRACTOR_COLLECT_STAT_ */
    long long *p_overall_entries;
    long long *p_overall_tool_overhead;
    long long *p_global_tool_overhead;
    long long *p_bytes_allocated;         /* t_malloc / t_free (t_alloc.h) */
    int *p_t_mpi_rank;
    long long *p_t_nano_init;             /* the clock (t_time.h) */
    clockid_t *p_default_timer;
    long long *p_global_gpu_time;         /* time in the calls of each class */
    long long *p_global_llama_time;
    long long *p_global_cuda_time;
    bool *p_tractor_finished;             /* set once tractor::end() starts */
    const char *const *p_mpi_function_names; /* [MPI_MAX_FUNCID_THROUGH], the core's table (the shims') */
};

/* the clock of the timestamps (t_time.h): a shim and the core have to use the same one */
#ifdef USE_NANO_TIMER
#define T_SHIM_TIMER 1 /* clock_gettime nanoseconds (Makefile default, CMake PEAT_TIMER=nano, needed by CUPTI) */
#else
#define T_SHIM_TIMER 0 /* TSC (CMake PEAT_TIMER=tsc) */
#endif

/* An event class (OMPT, OpenACC, OpenCL, Level Zero, CUDA, llama.cpp): always a shim, never built into the core. */
struct t_shim_class {
    const char *name;          /* the key: one copy per name is set up; also the build information, unless info */
    void (*init)(void);        /* when the core is set up (at once, if it is already), may be NULL */
    void (*finalize)(void);    /* before the trace is written, may be NULL */
    const char *(*info)(void); /* the build information of the trace instead of name, may be NULL */
};

extern struct t_shim_state t_shared; /* defined by the core library (tractor.cpp) */

/* The MPI layer and the shims use the core's globals by these names, as the core does; they are the core's through
   t_shared (the headers that declare them, t_extradef.h, t_base_event.h, t_alloc.h, t_time.h, leave them out there). A
   shim touches them only once it knows the core is there (T_NO_CORE, t_class_shim.h; T_TRANSPORT_SHIM_OK). */
#if defined(_T_MPI_LAYER_) || defined(_T_CLASS_SHIM_) || defined(_T_TRANSPORT_SHIM_)
#define counting_permit (*t_shared.p_counting_permit)
#define counting_permission (t_shared.p_counting_permission)
#define counting_permission_pcontrol (t_shared.p_counting_permission_pcontrol)
#define fullstack_permission (t_shared.p_fullstack_permission)
#define overall_durations (t_shared.p_overall_durations)
#define overall_entries (t_shared.p_overall_entries)
#define overall_tool_overhead (t_shared.p_overall_tool_overhead)
#define global_tool_overhead (*t_shared.p_global_tool_overhead)
#define bytes_allocated (*t_shared.p_bytes_allocated)
#define t_mpi_rank (*t_shared.p_t_mpi_rank)
#define t_nano_init (*t_shared.p_t_nano_init)
#define default_timer (*t_shared.p_default_timer)
#define global_gpu_time (*t_shared.p_global_gpu_time)
#define global_llama_time (*t_shared.p_global_llama_time)
#define global_cuda_time (*t_shared.p_global_cuda_time)
#define tractor_finished (*t_shared.p_tractor_finished)
#ifndef _T_MPI_LAYER_ /* the MPI layer has a function name table of its own (t_mpi.cpp) */
#define mpi_function_names (t_shared.p_mpi_function_names)
#endif
#endif
/* bytes of t_shim_state the MPI layer and the shims need: all of it, up to the last of the core's globals */
#define T_SHIM_STATE_NEED_ALL T_SHIM_STATE_NEED(p_mpi_function_names)

/* bytes of t_shim_state a shim needs: up to and including the member */
#define T_SHIM_STATE_NEED(member) ((int)(offsetof(struct t_shim_state, member) + sizeof(((struct t_shim_state *)0)->member)))

/* shim side, once at load: state is &t_shared (NULL when no core library is loaded, the shim refers to it weakly);
 * returns false, after a message, when the shim cannot work with that core */
static inline bool t_shim_state_check(const struct t_shim_state *state, int need, const char *shim)
{
    if (!state) {
        fprintf(stderr, "tractor: %s shim disabled - no tractor core library is loaded, or it is older than the shim (preload the core library too)\n", shim);
        return false;
    }
    if (state->version != T_SHIM_STATE_VERSION || state->size < need) {
        fprintf(stderr, "tractor: %s shim disabled - built for another version of the tractor core library (interface %d, %d bytes; the shim needs %d, %d bytes): rebuild both from the same sources\n",
                shim, state->version, state->size, T_SHIM_STATE_VERSION, need);
        return false;
    }
    /* a core of the same sources has the timer: the timestamps of the shim and of the core have to be on one clock */
    if (state->size >= (int)(offsetof(struct t_shim_state, timer) + sizeof(int)) && state->timer != T_SHIM_TIMER) {
        fprintf(stderr, "tractor: %s shim disabled - the core library takes its timestamps with the %s timer, the shim with the %s one: build both alike (CMake PEAT_TIMER, the Makefile uses nano)\n",
                shim, state->timer ? "nano" : "tsc", T_SHIM_TIMER ? "nano" : "tsc");
        return false;
    }
    return true;
}

#if defined(__CPLUSPLUS__) || defined(__cplusplus)
}
#endif
#endif /* __T_SHIM_STATE_H__ */
