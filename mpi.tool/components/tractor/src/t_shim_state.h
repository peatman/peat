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

/* What the MPI layer (libtractor.<mpi>.so) and the shim libraries (event classes, transport layers) may use of the
 * core: one plain C structure, t_shared, defined and exported by every core library. They never see struct tractor,
 * whose layout depends on the build switches of the core (HWCOUNTERS, MEMPROFILE, DIAG, ...); the core reaches its own
 * objects behind the function pointers.
 *
 * Rules:
 * - the core, the MPI layers and the shims are built from the same sources: the layout may change freely; size (the
 *   first member, the core's sizeof) only lets a shim built from other sources, left on the preload path, find out
 *   and stay inert instead of crashing
 * - no #ifdef'd members (one shim fits every core variant), plain C types only (no std:: containers, no class
 *   objects)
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

struct msl_event;
struct msl_extras_counters;
struct t_shim_class;

#if defined(__CPLUSPLUS__) || defined(__cplusplus)
extern "C" {
#endif

struct t_shim_state {
    int size; /* sizeof(t_shim_state) of the core: first, at the same place in every build */

    /* values of the core, copied by it whenever it sets them (t_shim_sync in tractor.cpp); tractor_initialized is
       set last, a shim records nothing before */
    int tractor_initialized;
    int timer;                   /* T_SHIM_TIMER of the core: the shims take their timestamps with the same clock */
    int t_max_threads;
    int t_max_nesting_levels;
    int max_ret_level;           /* stack unwinding, see stack_unwind in t_defines.h */
    int *ret_levels;
    int num_addrs;
    void *lowval, *highval, *binval, *lowfort, *highfort;
    int counters_size;   /* bytes of a counter sample (hardware counters, memory), 0 without */
    int compress_events; /* PEAT_TRACTOR_COMPRESS_EVENTS */
    int use_realtime_dump; /* PEAT_TRACTOR_USE_REALTIME_DUMP: full buffers are written during the run, see __msl_check_chain */
    int abort_sleep;     /* seconds MPI_Abort waits for the trace to be written */
    int t_permit_collect_transport; /* set once the core is ready to take transport records */

    /* event classes: a class that is being set up (struct t_shim_class, which has to stay valid: static). Returns 0
       when a class of that name is registered already (two copies of the same shim loaded at once): the caller must
       then not set itself up. Thread-safe, usable before the core's constructor has run. */
    int (*register_class)(const struct t_shim_class *cls);
    const char *(*cuda_kernel_name)(int idx); /* set by the CUDA class: name of a kernel record (msl_event.cuda.name_index) */

    /* records of the event classes */
    int (*get_tid)(void);                                                         /* tractor's index of the calling thread */
    int (*new_tid)(void);                                                         /* a new index, for records no thread makes (CUPTI streams) */
    int (*current_level)(int tid);                                                /* nesting depth of the thread */
    void (*allocate_event)(int tid, int level, int permit, msl_event **event, void ***addrs); /* a new record at that level and
                                                                                     where its return addresses go */
    int (*write_record)(int tid, int level, long long value);                     /* one extra of the last record */
    int (*write_records)(int tid, int level, const long long *values, int num);   /* extras of the last record */
    int (*enter_call)(int tid);                  /* a call opens a nesting level: its level */
    void (*leave_call)(int tid);
    long long (*child_base)(int tid, int level); /* records of the next level so far (children = growth since entry) */
    void (*t_check_chain)(int tid, int level);   /* after a record is complete */

    /* transport records */
    void (*transport_allocate_event)(int tid, msl_event **event, short func_id); /* a new transport record */
    int (*transport_reuse_event)(int tid, msl_event **event, short func_id);     /* the last one again, if the same call */

    /* MPI records, with counters (msl_extras_counters: return addresses, hardware counter and memory samples) */
    void (*allocate_record)(int tid, int level, int skip_dump, int permit, msl_event **event, struct msl_extras_counters *counters);
    int (*reuse_record)(int tid, int level, msl_event **event, struct msl_extras_counters *counters, short func_id);
    int (*discard_record)(int tid, int level, msl_event **event, long long children_base);
    void (*uncount_record)(int tid, int level, const msl_event *event); /* the second record of a pair (sendrecv) */
    msl_event *(*last_record)(int tid, int level); /* NULL if the last call got no record */
    /* counter samples: entry into a sample buffer, then into the record with the exit sample (sample NULL: the entry
       is in the record already, counters_entry) */
    void (*counters_read)(void *sample);
    void (*counters_entry)(struct msl_extras_counters *counters);
    void (*counters_store)(struct msl_extras_counters *counters, const void *sample);
    void (*counters_copy)(struct msl_extras_counters *dst, const struct msl_extras_counters *src);
    /* VIRT2PHYS builds: the physical pages (pagemap, kpageflags) of the buffers of a finished MPI record; NULL otherwise */
    void (*virt2phys)(msl_event *event);

    /* the core's part of MPI_Init, MPI_Finalize, MPI_Abort and MPI_Pcontrol */
    void (*pre_mpi_init)(void);
    void (*post_mpi_init)(void);
    void (*ptpd_init)(void);
    void (*post_ptpd_init)(void);
    void (*pre_finalize)(int abort);
    void (*ptpd_finalize)(void);
    void (*finalize)(void);
    void (*abort)(void);
    void (*pc_change_state)(int ctl);

    /* the core's globals the wrappers read and update. They reach them through these pointers, never by symbol (a
       shim loaded without a core must load and stay inert): under _T_MPI_LAYER_, _T_CLASS_SHIM_ and
       _T_TRANSPORT_SHIM_ the names below map to them (end of this file) */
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
    bool *p_tractor_finished;             /* set once tractor::end() starts */
    const char *const *p_mpi_function_names; /* [MPI_MAX_FUNCID_THROUGH], the core's table (the shims') */
};

/* the clock of the timestamps (t_time.h): a shim and the core have to use the same one */
#ifdef USE_NANO_TIMER
#define T_SHIM_TIMER 1 /* clock_gettime nanoseconds (Makefile default, CMake PEAT_TIMER=nano, needed by CUPTI) */
#else
#define T_SHIM_TIMER 0 /* TSC (CMake PEAT_TIMER=tsc) */
#endif

/* An event class (OMPT, OpenACC, OpenCL, Level Zero, CUDA, llama.cpp): always a shim, never built into the core.
 * Time of a class: the shim sums it into a counter of its own (time), the core reads it when it writes the trace. The
 * classes of one group (time_group) are summed into one line of the summary, "<group> Time", and the durations of
 * their functions (ids first_id..last_id, *_THROUGH) are related to that sum in the function statistics. A class
 * counts only what its group sum must hold once (no time of calls nested in each other). */
struct t_shim_class {
    const char *name;          /* the key: one copy per name is set up; also the build information, unless info */
    void (*init)(void);        /* when the core is set up (at once, if it is already), may be NULL */
    void (*finalize)(void);    /* before the trace is written, may be NULL */
    const char *(*info)(void); /* the build information of the trace instead of name, may be NULL; "": not listed */
    const long long *time;     /* the time of the class (timer ticks), NULL: the class has none */
    const char *time_group;    /* the group its time is summed into ("GPU"), NULL: name */
    int first_id, last_id;     /* its functions (*_THROUGH ids, both included), 0, 0: none */
    /* the stack of its records: the frame chain is walked (PEAT_TRACTOR_RETURN_LEVELS) only if *full_unwind is set;
       otherwise every level gets the first return address. The core sets it when the class registers, from
       PEAT_TRACTOR_FULL_<unwind_key>_UNWIND, else unwind_default. Off for the classes whose functions are called by
       code that may have no frame pointers (a runtime that cannot be rebuilt, the start of its worker threads).
       full_unwind NULL: the class records no stacks. */
    const char *unwind_key;
    int unwind_default;
    int *full_unwind;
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
#define tractor_finished (*t_shared.p_tractor_finished)
#ifndef _T_MPI_LAYER_ /* the MPI layer has a function name table of its own (t_mpi.cpp) */
#define mpi_function_names (t_shared.p_mpi_function_names)
#endif
#endif
/* shim side, once at load: state is &t_shared (NULL when no core library is loaded, the shim refers to it weakly);
 * returns false, after a message, when the shim cannot work with that core */
static inline bool t_shim_state_check(const struct t_shim_state *state, const char *shim)
{
    if (!state) {
        fprintf(stderr, "tractor: %s shim disabled - no tractor core library is loaded (preload the core library too)\n", shim);
        return false;
    }
    if (state->size != (int)sizeof(struct t_shim_state)) {
        fprintf(stderr, "tractor: %s shim disabled - built from other sources than the tractor core library (t_shared: %d bytes, the shim expects %d): rebuild both from the same sources\n",
                shim, state->size, (int)sizeof(struct t_shim_state));
        return false;
    }
    /* the timestamps of the shim and of the core have to be on one clock */
    if (state->timer != T_SHIM_TIMER) {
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
