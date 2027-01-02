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

#include "hwloc.h"
#include <assert.h>
#include <dirent.h>
#include <dlfcn.h>
#include <libgen.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <set>
#include <string>
#include <vector>
#include "tractor.h"

#include "t_signals.h"

#if !defined(_INTELCOMPILER_)
#include <cpuid.h>
#endif

#if defined(__CPLUSPLUS__) || defined(__cplusplus)
extern "C" {
#endif
#if (defined(_TRACTOR_PASSTHROUGH_) && defined(_TRACTOR_VIRT2PHYS_))
#error "PTHREAD and VIRT2PHYS  are not available without trace collection"
#endif

#ifdef _TRACTOR_DIAG_
FILE *debug_fp;
#endif
static int t_class_records = 0; /* an event class (OMPT, OpenACC, OpenCL, ...) took records, see t_shim_allocate_event */

int gettimeofday_counter = 0;
int clock_gettime_counter = 0;
long long cpu_proc_freq[2]={0,0};


#include "mpi_func_ids_trans.h"

#ifdef _TRACTOR_COLLECT_STAT_
PEAT_Clock overall_tool_overhead[MPI_MAX_FUNCID_THROUGH];
PEAT_Clock overall_durations[MPI_MAX_FUNCID_THROUGH];
PEAT_Clock overall_entries[MPI_MAX_FUNCID_THROUGH];
static int print_all = 0;
#include "mpi_func_names.h"
#endif
char counting_permission[MPI_MAX_FUNCID_THROUGH];
char fullstack_permission[MPI_MAX_FUNCID_THROUGH];
char counting_permission_pcontrol[MPI_MAX_FUNCID_THROUGH];
bool tractor_finished = false;
/* the permission for transport records: in t_shared, which the shims see */
#define T_CORE_TRANSPORT_PERMIT t_shared.t_permit_collect_transport
static void t_shim_sync(const tractor *t); /* copies what the shims read of the core into t_shared */
static void t_shim_finalize_classes(void); /* the finalize hooks of the registered classes */
static void t_shim_init_classes(void);     /* the core is set up: the init hooks of the registered classes */
static void t_shim_class_names(std::ostringstream &m);
static const char *t_shim_function_group(int f);                  /* the time group of the class of a function */
static long long t_shim_group_time(const char *group);            /* the time of the classes of a group */
static void t_shim_write_group_times(gzFile out, double parallel); /* the "<group> Time" lines of the summary */
long onetimealloc;
int t_mpi_rank = -1;
long long bytes_allocated;
int counting_permit = 0; /* 1: either inside an MPI_Pcontrol region, or the regions are not used */

#define SEPARATOR(width)                      \
    gzprintf(fps_com, "%d:", PEAT_RT_Remark); \
    for (int i = 0; i < width; ++i) {         \
        gzprintf(fps_com, "%c", '-');         \
    }                                         \
    gzprintf(fps_com, "\n")

#define t_gzprintf          \
    if (t_write_main_files) \
    gzprintf

char *__msl_getenv(char *envvar)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    char *tmp = getenv(envvar);
    if (tmp) {
        debug_printf("Getting %s...%s.\n", envvar, tmp);
    } else {
        debug_printf("Unable to get %s.\n", envvar);
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
    return tmp;
}

/* the rank in MPI_COMM_WORLD the launcher gives an MPI process (the MPI layer's variables, t_mpi_layer.rank_env); NULL
   without an MPI layer or a (known) launcher, see pre_mpi_init() */
static char *t_rank_from_env(void)
{
    if (&t_mpi_layer == NULL || t_mpi_layer.rank_env == NULL)
        return NULL;
    for (int i = 0; t_mpi_layer.rank_env[i]; i++) {
        char *value = __msl_getenv((char *)t_mpi_layer.rank_env[i]);
        if (value) {
            debug_printf("Rank (%s) is %s...\n", t_mpi_layer.rank_env[i], value);
            return value;
        }
    }
    debug_printf("Unable to determine Rank...\n");
    return NULL;
}

void so_ident(void)
{
    debug_printf("This Routine should never be called\n");
    return;
}

/* the fields of a comma separated list, without the empty ones */
static std::vector<std::string> split_list(const std::string &list)
{
    std::vector<std::string> fields;
    size_t start = 0, comma;
    do {
        comma = list.find(',', start);
        const std::string field = list.substr(start, comma - start); // npos: up to the end
        if (!field.empty())
            fields.push_back(field);
        start = comma + 1;
    } while (comma != std::string::npos);
    return fields;
}

/* the numbers of a comma separated list, ascending; what is not a number is skipped */
static std::set<long long> parse_numbers(const std::string &list)
{
    std::set<long long> numbers;
    const std::vector<std::string> fields = split_list(list);
    for (std::vector<std::string>::const_iterator it = fields.begin(); it != fields.end(); ++it) {
        char *endptr;
        const long long number = strtoll(it->c_str(), &endptr, 10);
        if (endptr != it->c_str())
            numbers.insert(number);
    }
    return numbers;
}

int parse_event_mask(const char *events, char c_p[MPI_MAX_FUNCID_THROUGH])
{
    int i = 0;
    __DEBUG_PROLOG_TRACTOR_LAYER__
    const std::vector<std::string> names = split_list(events);
    for (std::vector<std::string>::const_iterator it = names.begin(); it != names.end(); ++it) {
        for (int f = MPI_MIN_FUNCID_THROUGH + 1; f < MPI_MAX_FUNCID_THROUGH; f++) {
            if (strcasecmp(mpi_function_names[f], it->c_str()) == 0) {
                c_p[f] = !(c_p[f] > 0);
                i++;
            }
        }
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
    return i;
}

int level0 = 0;

tractor::tractor(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    debug_printf("Tractor is started\n");
    tractor_initialized = 0;
    t_shared.tractor_initialized = 0; /* the shims record nothing from here on */
    stat_template = "tractor_t";
    stat_dir = ".";
    tmp_dir = ".";
    print_names = 0;
    t_mpi_rank = -1;
    first_par_tsc = 0;
    last_par_tsc = 0;
    last_tsc = 0;
    max_ret_level = 0;
    abort_sleep = 300;
    resolve_comms_and_ranks = 1;
    highval = (void *)0x7FFFFFFFFFFFFFFF;
    binval = (void *)0x7FFFFFFFFFFFFFFF;
    lowval = (void *)0;
    highfort = (void *)0;
    lowfort = (void *)0x7FFFFFFFFFFFFFFF;
    num_fort_ranges = 0;
    hightrac = (void *)0;
    lowtrac = (void *)0x7FFFFFFFFFFFFFFF;
    highheap = (void *)0;
    lowheap = (void *)0x7FFFFFFFFFFFFFFF;
    highstack = (void *)0;
    lowstack = (void *)0x7FFFFFFFFFFFFFFF;
    t_write_main_files = 1;
    t_use_signals = 0;
    uniq_index = NULL;
#ifdef _T_GPU_STAT_
    gpu_records_written = 0;
#endif
    user_region_quality_range = 0.75;
    fps_mpi = fps_com = NULL;
    gz_ext = ".gz";
    compression = 1;
    compression_level = Z_DEFAULT_COMPRESSION;
    fps_events = fps_extras = NULL;

#ifdef _TRACTOR_VIRT2PHYS_
    pmfile = 0;
    pffile = 0;
#endif

    rank_smp = -1, size_smp = -1;
    rank_master = -1, size_master = -1;
    rank_cw = -1, size_cw = -1;
    node_groups = false;
    start_sync = stop_sync = NULL;
#ifdef USE_NANO_TIMER
    char *temp = __msl_getenv("PEAT_TRACTOR_SYSTIMER");
    if (temp)
        default_timer = (clockid_t)atoi(temp);
    peat_init_nano_sec();
    rdtsc_init();
    first_tsc = peat_get_nano_sec(); // no freq ratio yet
#else
    rdtsc_init();
    first_tsc = rdtsca();
#endif
#ifdef _TRACTOR_USE_PTPD_
    ptpd_ui = 0;
    use_ptpd = 0;
#endif

    store_map = 0;

#ifdef _TRANSPORT_PROFILE_
    T_CORE_TRANSPORT_PERMIT = 0;
#endif

    onetimealloc = defonetimealloc;
    pcontrol = 0;
    overall_permit = 0;
    num_addrs = 1;
    ret_levels = &level0;
    write_on_finalize = 0;
    /* the function names of the MPI layer's build: it knows the MPI-specific ones (MPI-internal functions, ...) */
    if (&t_mpi_layer != NULL && t_mpi_layer.function_names != NULL && t_mpi_layer.num_functions == MPI_MAX_FUNCID_THROUGH) {
        for (int f = 0; f < MPI_MAX_FUNCID_THROUGH; f++)
            mpi_function_names[f] = t_mpi_layer.function_names[f];
    }
    parse_env_vars();
    /* before PMPI_Init runs: MPICH can create internal sub-comms of MPI_COMM_WORLD via our mpi_internal_comm_create hook
       while still inside PMPI_Init (t_mpi_rank >= 0 only with an MPI layer, t_rank_from_env; without a rank pre_mpi_init() does it) */
    if (t_mpi_rank >= 0)
        t_mpi_layer.setup();
#ifdef _HWCOUNTERS_ENABLED_
    num_hwcs = hwc.get_num_counters();
#endif
    map_file_parse();
    debug_printf("HIGHLOWBIN parsed values: %llx %llx %llx\n", peat_addr_ull(binval), peat_addr_ull(lowval), peat_addr_ull(highval));
    debug_printf("HIGHLOWBIN fortran parsed values: %llx %llx\n", peat_addr_ull(lowfort), peat_addr_ull(highfort));
    debug_printf("HIGHLOWBIN Tractor parsed values: %llx %llx\n", peat_addr_ull(lowtrac), peat_addr_ull(hightrac));
    debug_printf("HIGHLOWBIN HEAP parsed values: %llx %llx\n", peat_addr_ull(lowheap), peat_addr_ull(highheap));
    debug_printf("HIGHLOWBIN STACK parsed values: %llx %llx\n", peat_addr_ull(lowstack), peat_addr_ull(highstack));
#ifdef _MEM_HOOKS_
    mprof.set_add_vars(lowheap, highheap, lowstack, highstack);
#endif
    //    if (t_mpi_rank<0) {
    init();
    //    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
    // begin();
};

tractor::~tractor(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    if (!write_on_finalize)
        tractor::end();
    //  end of protection
    if (t_use_signals)
        restore_signals(t_mpi_rank);
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

// the compiler that built the library, for the "Build Date" remark of the com file; nvc++ and icpx also define
// __GNUC__ / __clang__, so they come first
static const char *t_compiler_id()
{
    static char id[80];
#if defined(__NVCOMPILER)
    snprintf(id, sizeof(id), "nvc++ %d.%d.%d", __NVCOMPILER_MAJOR__, __NVCOMPILER_MINOR__, __NVCOMPILER_PATCHLEVEL__);
#elif defined(__INTEL_LLVM_COMPILER)
    snprintf(id, sizeof(id), "icpx %d.%d.%d", __INTEL_LLVM_COMPILER / 10000, (__INTEL_LLVM_COMPILER / 100) % 100, __INTEL_LLVM_COMPILER % 100);
#elif defined(__INTEL_COMPILER)
    snprintf(id, sizeof(id), "icpc %d", __INTEL_COMPILER);
#elif defined(__clang__)
    snprintf(id, sizeof(id), "clang++ %d.%d.%d", __clang_major__, __clang_minor__, __clang_patchlevel__);
#elif defined(__GNUC__)
    snprintf(id, sizeof(id), "g++ %d.%d.%d", __GNUC__, __GNUC_MINOR__, __GNUC_PATCHLEVEL__);
#else
    snprintf(id, sizeof(id), "unknown compiler");
#endif
    return id;
}

// the modules built into the library, for the remark after "Build Date" in the com file; for the ones with a run-time
// switch, whether they recorded in this run
static std::string t_build_modules()
{
    std::ostringstream m;
    if (&t_mpi_layer != NULL)
        m << t_mpi_layer.modules; /* "MPI 4.1(.mpich5.eng) MPI-internal" */
    else
        m << "no MPI";
    t_shim_class_names(m); /* the classes that were set up by the shims (OMPT, OpenCL, LevelZero, OpenACC, CUDA, llama.cpp) */
#ifdef _TRANSPORT_PROFILE_
    m << " transport";
#endif
#ifdef _HWCOUNTERS_ENABLED_
    m << " HWC";
#endif
#ifdef _MEMPROFILE_
    m << " memprofile";
#endif
#ifdef _TRACTOR_VIRT2PHYS_
    m << " virt2phys";
#endif
#ifdef _TRACTOR_EXTRA_FIELDS_
    m << " extra-fields";
#endif
#ifdef _TRACTOR_USE_PTPD_
    m << " PTPD";
#endif
#ifdef _TRACTOR_DIAG_
    m << " DIAG";
#endif
#ifdef USE_NANO_TIMER
    m << " timer=nano";
#else
    m << " timer=tsc";
#endif
    return m.str();
}

static int is_true(char *str, int previous_value)
{
    if (str == NULL)
        return previous_value;
    if (strcmp(str, "1") == 0)
        return 1;
    if (strcmp(str, "yes") == 0)
        return 1;
    if (strcmp(str, "on") == 0)
        return 1;
    return 0;
}
static int is_false(char *str, int previous_value)
{
    if (str == NULL)
        return previous_value;
    if (strcmp(str, "0") == 0)
        return 1;
    if (strcmp(str, "no") == 0)
        return 1;
    if (strcmp(str, "off") == 0)
        return 1;
    return 0;
}

/* The frequency of the processor the kernel knows by its model, in Hz: the same in every run. 0: the kernel does not tell.
   Not "cpu MHz" of /proc/cpuinfo, which is the one of this moment: from 1.1 to 4.3 GHz on one machine */
static long long get_model_freq(void)
{
    static const struct {
        const char *file;
        long long unit;
    } sources[] = {
        {"/sys/devices/system/cpu/cpu0/cpufreq/base_frequency", 1000},
        {"/sys/devices/system/cpu/cpu0/acpi_cppc/nominal_freq", 1000000},
        {"/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", 1000},
    };
    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
        long long value = 0;
        FILE *fp = fopen(sources[i].file, "rt");
        if (!fp)
            continue;
        if (fscanf(fp, "%lld", &value) != 1)
            value = 0;
        fclose(fp);
        if (value > 0)
            return value * sources[i].unit;
    }
    return 0;
}

#define FDELAY 1
static void calc_freq(void)
{

    char *freq_template = getenv("PEAT_TRACTOR_FREQUENCY");
    if (freq_template) {
        cpu_proc_freq[0] = atoll(freq_template); /* in Hz */
    } else {
        PEAT_Clock fc, sc;
        sc = rdtsc();
        sleep(FDELAY);
        fc = rdtsc();
        cpu_proc_freq[0] = (long long)((double)(fc - sc) / ((double)FDELAY)); /* in Hz */
    }
}

static double calc_ratio(void)
{
#ifdef USE_NANO_TIMER
    PEAT_Clock fc, sc;
    PEAT_Clock ft, st;
    double ratio;
    sc = rdtsc();
    st = peat_get_nano_sec();
    sc = (rdtsc() + sc) / 2;
    sleep(FDELAY);
    fc = rdtsc();
    ft = peat_get_nano_sec();
    fc = (rdtsc() + fc) / 2;
    ratio = (double)(fc - sc) / (double)(ft - st);
    return ratio;
#else
    return 1.0;
#endif
}


#if 1
long long g_bounds[] = {0, 16, 64, 256, 16384, 262144, LLONG_MAX};

struct func_stat {
    long long *bounds;
    int bound_num, dynamic_alloc;
    long long *raw_buffer;
    struct mpi_statistic_event {
        long long *durations;
        long long *sizes;
        long long *occurences;
        mpi_statistic_event() : durations(NULL), sizes(NULL), occurences(NULL) {};
    };
    func_stat(void)
    {
        dynamic_alloc = 0;
        bound_num = sizeof(g_bounds) / sizeof(g_bounds[0]);
        bounds = g_bounds;
        allocate();
    };
    void allocate(void)
    {
        raw_buffer = (long long *)t_malloc((MPI_MAX_FUNCID_THROUGH + 1) * 3 * bound_num * sizeof(long long), 128);
        memset(raw_buffer, 0, (MPI_MAX_FUNCID_THROUGH + 1) * 3 * bound_num * sizeof(long long));
        for (int i = 0; i < MPI_MAX_FUNCID_THROUGH; i++) {
            stat_for_func[i].durations = &raw_buffer[i * 3 * bound_num];
            stat_for_func[i].sizes = &raw_buffer[i * 3 * bound_num + bound_num];
            stat_for_func[i].occurences = &raw_buffer[i * 3 * bound_num + bound_num * 2];
        }
    };
    void reset(int new_bound_num, long long *new_bounds)
    {
        t_free(raw_buffer, (MPI_MAX_FUNCID_THROUGH + 1) * 3 * bound_num * sizeof(long long));
        if (dynamic_alloc) {
            t_free(bounds, (bound_num) * sizeof(long long));
        }
        bound_num = new_bound_num;
        bounds = (long long *)t_malloc((bound_num) * sizeof(long long), 128);
        memcpy(bounds, new_bounds, (bound_num) * sizeof(long long));
        for (int i = 0; i < bound_num; i++)
            debug_printf("Bound %d=%lld\n", i, bounds[i]);
        dynamic_alloc = 1;
        allocate();
    };
    ~func_stat(void)
    {
        t_free(raw_buffer, (MPI_MAX_FUNCID_THROUGH + 1) * 3 * bound_num * sizeof(long long));
        if (dynamic_alloc) {
            t_free(bounds, (bound_num) * sizeof(long long));
        }
    };
    mpi_statistic_event stat_for_func[MPI_MAX_FUNCID_THROUGH];

    int get_group(long long num)
    {
        for (int i = 1; i < bound_num; i++)
            if (bounds[i - 1] <= num && num < bounds[i])
                return i - 1;
        return bound_num - 1;
    };
} gt_func_stat;

#endif

int tractor::parse_boundaries(const char *boundaries)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    std::set<long long> numbers = parse_numbers(boundaries);
    numbers.erase(numbers.begin(), numbers.lower_bound(0));
    numbers.insert(0);
    numbers.insert(LLONG_MAX); // the table shows the groups between two bounds: the last one has an upper bound too
    std::vector<long long> bounds(numbers.begin(), numbers.end());
    gt_func_stat.reset((int)bounds.size(), bounds.data());
    __DEBUG_EPILOG_TRACTOR_LAYER__
    return (int)bounds.size();
}

void tractor::parse_pc_levels(const char *levels)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    const std::set<long long> numbers = parse_numbers(levels);
    const bool report = t_mpi_rank <= 0; // -1: the rank is not known
    for (std::set<long long>::const_iterator it = numbers.begin(); it != numbers.end(); ++it) {
        if (*it > 0 && *it <= PEAT_MAX_PC_LEVEL)
            pc_levels[(int)*it] = 1;
        else if (report)
            fprintf(stderr, "PEAT_TRACTOR_PC_LEVELS: level %lld is ignored, levels are 1..%d (MPI_Pcontrol(-x) closes level x).\n", *it, PEAT_MAX_PC_LEVEL);
    }
    if (pc_levels.empty() && report)
        fprintf(stderr, "PEAT_TRACTOR_PC_LEVELS: no valid level in \"%s\", all levels are handled.\n", levels);
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

int tractor::parse_levels(const char *levels)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    std::set<long long> numbers = parse_numbers(levels); // stack_unwind walks them from the lowest one up
    numbers.erase(numbers.begin(), numbers.lower_bound(0));
    if (numbers.empty())
        numbers.insert(0);
    t_o_levels = (int)numbers.size();
    max_ret_level = (int)*numbers.rbegin();
    ret_levels = (int *)t_malloc(t_o_levels * sizeof(int), 128);
    std::copy(numbers.begin(), numbers.end(), ret_levels);
    __DEBUG_EPILOG_TRACTOR_LAYER__
    return t_o_levels;
}

#ifdef _TRACTOR_VIRT2PHYS_
/* The buffers of an MPI record are listed by the MPI layer (t_mpi_view::bufs, the group of the function decides which
   ones), each is looked up in /proc/<pid>/pagemap and /proc/kpageflags: the physical page and its flags are stored in
   the entry, the writer prints them after the address and the size. The MPI layer calls this when the record is
   complete (T_VIRT2PHYS), while the buffers are still mapped. */
void tractor::translate_virt2phys(msl_event *event)
{
    if (&t_mpi_layer == NULL || pmfile <= 0) /* kpageflags needs privileges: without it only the pagemap entry is stored */
        return;
    struct t_mpi_view view;
    memset(&view, 0, sizeof(view));
    t_mpi_layer.get_view(event, mpi_func_ids_trans[event->func_id], &view);
    for (int b = 0; b < view.num_bufs; b++) {
        addr_entry *entry = const_cast<addr_entry *>(view.bufs[b]); /* a member of this very record */
        if (entry->virt_addr)
            __msl_virt2phys(pmfile, pffile, entry);
    }
}
#endif

void tractor::parse_env_vars(void)
{
    int individual_event_selection = 0, retval = 0;
    __DEBUG_PROLOG_TRACTOR_LAYER__
    char *temp;
    char *endptr;
    temp = __msl_getenv("PEAT_TRACTOR_RETURN_LEVELS");
    if (temp) {
        num_addrs = parse_levels(temp);
    } else {
        num_addrs = 1;
    }

    char *include_events = __msl_getenv("PEAT_TRACTOR_INCLUDE_EVENTS");
    char *exclude_events = __msl_getenv("PEAT_TRACTOR_EXCLUDE_EVENTS");
    char *include_fsu_events = __msl_getenv("PEAT_TRACTOR_INCLUDE_FULL_STACK_EVENTS");
    char *exclude_fsu_events = __msl_getenv("PEAT_TRACTOR_EXCLUDE_FULL_STACK_EVENTS");
    char *boundaries = __msl_getenv("PEAT_TRACTOR_BOUNDARIES");
    temp = __msl_getenv("PEAT_TRACTOR_FILE");
    if (temp)
        stat_template = temp;
    temp = __msl_getenv("PEAT_TRACTOR_DIR");
    if (temp)
        stat_dir = temp;
    temp = __msl_getenv("PEAT_TRACTOR_TMP_DIR");
    if (temp)
        tmp_dir = temp;

    char *t_mpi_rank_temp = t_rank_from_env();
    if (t_mpi_rank_temp)
        t_mpi_rank = atoi(t_mpi_rank_temp);

#ifdef _TRACTOR_COLLECT_STAT_
    print_all = is_true(__msl_getenv("PEAT_TRACTOR_PRINT_ALL_STAT"), print_all);
#endif
    t_mpi_rank_temp = __msl_getenv("PEAT_TRACTOR_RESOLVE");
    if (t_mpi_rank_temp) {
        resolve_comms_and_ranks = is_true(t_mpi_rank_temp, resolve_comms_and_ranks);
    }
    t_mpi_rank_temp = __msl_getenv("PEAT_TRACTOR_USE_REALTIME_DUMP");
    if (t_mpi_rank_temp) {
        use_realtime_dump = is_true(t_mpi_rank_temp, use_realtime_dump);
    }
    store_map = is_true(__msl_getenv("PEAT_TRACTOR_STORE_MAP"), store_map);

    if (include_events != NULL) {
        memset(counting_permission, 0, sizeof(counting_permission));
        parse_event_mask(include_events, counting_permission);
        //        counting_permission[MPI_INIT_ID_THROUGH] = counting_permission[MPI_INIT_THREAD_ID_THROUGH] =
        //        counting_permission[MPI_FINALIZE_ID_THROUGH] = 1;
    } else {
        memset(counting_permission, 1, sizeof(counting_permission));
        if (exclude_events != NULL) {
            parse_event_mask(exclude_events, counting_permission);
        }
        //        counting_permission[MPI_INIT_ID_THROUGH] = counting_permission[MPI_INIT_THREAD_ID_THROUGH] =
        //        counting_permission[MPI_FINALIZE_ID_THROUGH] = 1;
    }
    if (include_fsu_events != NULL) {
        memset(fullstack_permission, 0, sizeof(fullstack_permission));
        parse_event_mask(include_fsu_events, fullstack_permission);
    } else {
        memset(fullstack_permission, 1, sizeof(fullstack_permission));
        if (exclude_fsu_events != NULL) {
            parse_event_mask(exclude_fsu_events, fullstack_permission);
        }
    }

    if (boundaries != NULL) {
        parse_boundaries(boundaries);
    }
    onetimealloc = defonetimealloc;
    temp = __msl_getenv("PEAT_TRACTOR_ONE_TIME_ALLOC");
    if (temp)
        onetimealloc = atoll(temp);

    if (onetimealloc < minonetimealloc)
        onetimealloc = minonetimealloc;
    temp = __msl_getenv("PEAT_TRACTOR_CALLS_LIMIT");
    if (temp)
        calls_limit = atoll(temp);

    print_names = is_true(__msl_getenv("PEAT_TRACTOR_PRINT_FUNC_NAMES"), print_names);

    temp = __msl_getenv("PEAT_TRACTOR_PCONTROL");
    if (temp)
        pcontrol = atoi(temp);
    pc_levels.clear();
    temp = __msl_getenv("PEAT_TRACTOR_PC_LEVELS");
    if (temp)
        parse_pc_levels(temp);
    if (pcontrol > 0) {
        temp = __msl_getenv("PEAT_TRACTOR_PCONTROL_FUNCS");
        if (temp) {
            memset(counting_permission_pcontrol, 0, sizeof(counting_permission_pcontrol));
            parse_event_mask(temp, counting_permission_pcontrol);
        }
        // these functions handled anyhow
        counting_permission_pcontrol[MPI_INIT_ID_THROUGH] = 1;
        counting_permission_pcontrol[MPI_INIT_THREAD_ID_THROUGH] = 1;
        counting_permission_pcontrol[MPI_FINALIZE_ID_THROUGH] = 1;
    } else {
        memset(counting_permission_pcontrol, 1, sizeof(counting_permission_pcontrol));
        counting_permission_pcontrol[0] = 0; // User Code
    }
    temp = __msl_getenv("PEAT_TRACTOR_MIN_ADDRESS");
    if (temp)
        lowval = (void *)strtoull(temp, &endptr, 16);
    temp = __msl_getenv("PEAT_TRACTOR_MAX_ADDRESS");
    if (temp)
        highval = (void *)strtoull(temp, &endptr, 16);

#ifdef _TRACTOR_USE_PTPD_
    ptpd_execfile = __msl_getenv("PEAT_TRACTOR_PTPD_EXECUTABLE");
    ptpd_outputfile = __msl_getenv("PEAT_TRACTOR_PTPD_OUTPUT");
    ptpd_nodefile = __msl_getenv("PEAT_TRACTOR_PTPD_NODEFILE");
    ptpd_timenode = __msl_getenv("PEAT_TRACTOR_PTPD_TIMENODE");
    ptpd_ui = __msl_getenv("PEAT_TRACTOR_PTPD_UI");
    if (ptpd_ui == NULL)
        ptpd_ui = "100000"; // each 0.1 sec
    temp = __msl_getenv("PEAT_TRACTOR_USE_PTPD");
    if (temp)
        use_ptpd = is_true(temp, use_ptpd);
#endif
    t_write_main_files = is_true(__msl_getenv("PEAT_TRACTOR_WRITE_TRACE"), t_write_main_files);
    t_use_signals = is_true(__msl_getenv("PEAT_TRACTOR_USE_SIGNALS"), t_use_signals);
    debug_printf("Writing Main Files => %d\n", t_write_main_files);
    temp = __msl_getenv("PEAT_TRACTOR_MAX_THREADS");
    if (temp)
        t_max_threads = atoi(temp);

    temp = __msl_getenv("PEAT_TRACTOR_MAX_NESTING_LEVELS");
    if (temp)
        t_max_nesting_levels = atoi(temp);

    temp = __msl_getenv("PEAT_TRACTOR_ABORT_SLEEP");
    if (temp)
        abort_sleep = atoi(temp);

#ifdef _TRANSPORT_PROFILE_
        t_collect_transport = is_true(__msl_getenv("PEAT_TRACTOR_COLLECT_TRANSPORT"), t_collect_transport);
#endif

    if (!t_write_main_files) {
        calls_limit = 0;
    }

    write_on_finalize = is_true(__msl_getenv("PEAT_TRACTOR_WRITE_ON_FINALIZE"), write_on_finalize);

    temp = __msl_getenv("PEAT_TRACTOR_COMPRESS_EVENTS");
    if (temp)
        compress_events = atoi(temp);
/*
#if defined(_TRANSPORT_PROFILE_)
    temp = __msl_getenv("PEAT_TRACTOR_TRANSPORT_LAYER");
    transport_layer = T_TRANSPORT_LAYER_NONE;
    if (temp) {
        if (strcasecmp(temp,"VERBS")==0) transport_layer=T_TRANSPORT_LAYER_VERBS;
        else if (strcasecmp(temp,"OFI")==0) transport_layer=T_TRANSPORT_LAYER_OFI;
        else if (strcasecmp(temp,"PSM2")==0) transport_layer=T_TRANSPORT_LAYER_PSM2;
        else if (strcasecmp(temp,"PSM3")==0) transport_layer=T_TRANSPORT_LAYER_PSM3;
        else if (strcasecmp(temp,"UCX")==0) transport_layer=T_TRANSPORT_LAYER_UCX;
        if (transport_layer == T_TRANSPORT_LAYER_NONE) {
            printf(" Unknown Transport Layer specified:%s. No Transport events will be traced\n",temp);
        }
    }
#endif
*/
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

/* the MPI Fortran wrapper libraries, named by the MPI layer (MPICH: libmpifort; Open MPI splits them: libmpi_mpifh,
   libmpi_usempif08, libmpi_usempi_ignore_tkr / libmpi_usempi) */
static bool t_is_fortran_wrapper_lib(const char *path_or_maps_line)
{
    if (&t_mpi_layer == NULL || t_mpi_layer.fortran_libs == NULL)
        return false;
    for (int i = 0; t_mpi_layer.fortran_libs[i]; ++i) {
        if (strstr(path_or_maps_line, t_mpi_layer.fortran_libs[i]))
            return true;
    }
    return false;
}

#if !defined(_TRACTOR_LEGACY_PROC_MAPS_)
namespace {
struct t_maps_phdr_ctx {
    void *binval;
    int num_fort;
    void *lowfort[tractor::T_MAX_FORT_RANGES], *highfort[tractor::T_MAX_FORT_RANGES];
    void *lowtrac, *hightrac;
};

int t_maps_phdr_callback(struct dl_phdr_info *info, size_t size, void *data)
{
    t_maps_phdr_ctx *ctx = (t_maps_phdr_ctx *)data;
    bool is_main = (info->dlpi_name == NULL || info->dlpi_name[0] == 0);
    bool is_fort = !is_main && t_is_fortran_wrapper_lib(info->dlpi_name);
    bool is_trac = !is_main && strstr(info->dlpi_name, "libtractor");
    if (!is_main && !is_fort && !is_trac)
        return 0;
    ElfW(Addr) low = (ElfW(Addr))-1, high = 0;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) &phdr = info->dlpi_phdr[i];
        if (phdr.p_type != PT_LOAD || !(phdr.p_flags & PF_X))
            continue;
        ElfW(Addr) seg_low = info->dlpi_addr + phdr.p_vaddr;
        ElfW(Addr) seg_high = seg_low + phdr.p_memsz;
        if (seg_low < low)
            low = seg_low;
        if (seg_high > high)
            high = seg_high;
        if (is_main) // mirror legacy behavior: only the first PT_LOAD segment matters
            break;
    }
    if (high == 0)
        return 0;
    if (is_main)
        ctx->binval = (void *)high;
    else if (is_fort) {
        if (ctx->num_fort < tractor::T_MAX_FORT_RANGES) {
            ctx->lowfort[ctx->num_fort] = (void *)low;
            ctx->highfort[ctx->num_fort] = (void *)high;
            ctx->num_fort++;
        }
    } else if (is_trac) {
        ctx->lowtrac = (void *)low;
        ctx->hightrac = (void *)high;
    }
    return 0;
}
} // namespace

void tractor::map_file_parse(void)
{
    t_maps_phdr_ctx ctx = {0};
    dl_iterate_phdr(t_maps_phdr_callback, &ctx);
    if (ctx.binval)
        binval = ctx.binval;
    if (ctx.num_fort > 0) {
        num_fort_ranges = ctx.num_fort;
        for (int i = 0; i < num_fort_ranges; ++i) {
            lowfort_r[i] = ctx.lowfort[i];
            highfort_r[i] = ctx.highfort[i];
        }
        lowfort = lowfort_r[0];
        highfort = highfort_r[0];
    }
    if (ctx.hightrac) {
        lowtrac = ctx.lowtrac;
        hightrac = ctx.hightrac;
    }

    // main arena heap bounds: cache the break at first call, track current top thereafter
    static void *heap_base = NULL;
    if (!heap_base)
        heap_base = sbrk(0);
    void *heap_top = sbrk(0);
    if (heap_top != heap_base) {
        lowheap = heap_base;
        highheap = heap_top;
    }

    pthread_attr_t attr;
    if (0 == pthread_getattr_np(pthread_self(), &attr)) {
        void *stack_addr;
        size_t stack_size;
        if (0 == pthread_attr_getstack(&attr, &stack_addr, &stack_size)) {
            lowstack = stack_addr;
            highstack = (void *)((char *)stack_addr + stack_size);
        }
        pthread_attr_destroy(&attr);
    }
}
#else
void tractor::map_file_parse(void)
{
    char pid[16];
    char tbuf[65536];
    FILE *tfp;
    sprintf(tbuf, "/proc/%u/maps", t_pid);
    tfp = fopen(tbuf, "rt");
    if (tfp) {
        unsigned long long stub;
        tbuf[0] = 0;
        num_fort_ranges = 0; /* rebuilt on every parse; this function runs more than once */
        /* handle main binary */
        fgets(tbuf, MAX_PATH, tfp);
        sscanf(tbuf, "%llx-%llx", &stub, &binval);
        while (!feof(tfp)) {
            tbuf[0] = 0;
            fgets(tbuf, 65536, tfp);
            if (t_is_fortran_wrapper_lib(tbuf)) {
                void *low_t, *high_t;
                char attr[65536];
                sscanf(tbuf, "%llx-%llx %s", &low_t, &high_t, attr);
                if (strstr(attr, "x") && num_fort_ranges < T_MAX_FORT_RANGES) {
                    lowfort_r[num_fort_ranges] = low_t;
                    highfort_r[num_fort_ranges] = high_t;
                    num_fort_ranges++;
                    lowfort = lowfort_r[0];
                    highfort = highfort_r[0];
                }
            }
            if (strstr(tbuf, "libtractor")) {
                void *low_t, *high_t;
                char attr[65536];
                sscanf(tbuf, "%llx-%llx %s", &low_t, &high_t, attr);
                if (strstr(attr, "x")) {
                    lowtrac = low_t;
                    hightrac = high_t;
                }
            }
            if (strstr(tbuf, "[heap]")) {
                void *low_t, *high_t;
                sscanf(tbuf, "%llx-%llx", &low_t, &high_t);
                // debug_printf ("heap:%s <-------> %llx %llx\n",tbuf,low_t,high_t);
                lowheap = low_t;
                highheap = high_t;
            }
            if (strstr(tbuf, "[stack]")) {
                void *low_t, *high_t;
                sscanf(tbuf, "%llx-%llx", &low_t, &high_t);
                // debug_printf ("stack:%s <-------> %llx %llx\n",tbuf,low_t,high_t);
                lowstack = low_t;
                highstack = high_t;
            }
            if (tbuf[0] == 0)
                break;
        }
        fclose(tfp);
    }
}
#endif

/* The names of the trace files, and the copy of the memory map. A process without a rank (no MPI, or a single MPI process
   started without a launcher) is laid out as rank 0 of a one-rank run, so the analysis tools read it as is, under a
   per-process template <template>_<pid> (several such processes can share a directory). Not '.': the tools take the rank
   from the first dot-separated part of the file name that starts with a digit (get_file_names() in common/utils.cpp) */
void tractor::name_files(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    char tfilename[1024];
    char rank[16];
    sprintf(tfilename, "%s/%s", stat_dir, stat_template);
    if (t_mpi_rank >= 0) {
        sprintf(rank, ".%u", t_mpi_rank);
    } else {
        sprintf(tfilename + strlen(tfilename), "_%u", t_pid);
        strcpy(rank, ".0");
    }
    sprintf(mpi_filename, "%s.mpi%s%s", tfilename, rank, gz_ext);
    sprintf(com_filename, "%s.com%s%s", tfilename, rank, gz_ext);
#if defined(_TRANSPORT_PROFILE_)
    sprintf(transport_filename, "%s.transport%s%s", tfilename, rank, gz_ext);
#endif
    if (t_mpi_rank <= 0)
        sprintf(app_filename, "%s.app%s", tfilename, gz_ext);
    if (store_map) {
        char tbuf[MAX_PATH];
        sprintf(tbuf, "/proc/%u/maps", t_pid);
        FILE *tfp = fopen(tbuf, "rt");
        sprintf(tbuf, "%s.map%s", tfilename, rank);
        FILE *tfp1 = fopen(tbuf, "wb");
        if (tfp && tfp1) {
            do {
                tbuf[0] = 0;
                fgets(tbuf, MAX_PATH, tfp);
                if (tbuf[0] == 0)
                    break;
                fputs(tbuf, tfp1);
            } while (!feof(tfp));
            fclose(tfp1);
            fclose(tfp);
        }
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

#if defined(_TRANSPORT_PROFILE_)
void tractor::start_transport(void)
{
    if (!t_collect_transport)
        return;
    t_transport_prof.calls_limit = calls_limit;
    t_transport_prof.init(t_max_threads, tmp_template, use_realtime_dump);
    T_CORE_TRANSPORT_PERMIT = 1;
}
#endif

void tractor::init(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    int i, j, retval;
    PEAT_Clock tsc = rdtsca();
    msl_event *event;
    debug_printf("Rank %d: Tractor pre_initialization started...\n", t_mpi_rank);

#ifdef _MEM_HOOKS_
    mprof.enable_memory_profiling();
#endif
    //__msl_getenv("LD_PRELOAD");
    debug_printf("Rank %d: Tractor Constructor started...\n", t_mpi_rank);
    // unsetenv("LD_PRELOAD");
    // num_addrs=max_ret_level+1;
    strcpy(gz_mode, "w9"); // simple text output for all files
    if (compression || Z_DEFAULT_COMPRESSION != compression_level) {
        if (Z_DEFAULT_COMPRESSION != compression_level) {
            sprintf(gz_mode, "w%d", compression_level);
            compression = true;
            gz_ext = ".gz";
        }
    } else {
        gz_ext = "";
        strcpy(gz_mode, "wT");
    }

    extras = 1;
    t_base_event::init(t_max_threads,t_max_nesting_levels);

    if (t_mpi_rank >= 0)
        sprintf(tmp_template, "%s/%s.%d", tmp_dir, stat_template, t_mpi_rank);
    else
        sprintf(tmp_template, "%s/%s_%u", tmp_dir, stat_template, t_pid);
    if (use_realtime_dump) {
        const int slots = t_max_threads * t_max_nesting_levels;
        fps_events = (FILE **)t_malloc(slots * sizeof(FILE *), 128);
        memset(fps_events, 0, slots * sizeof(FILE *));
        fps_extras = (FILE **)t_malloc(slots * sizeof(FILE *), 128);
        memset(fps_extras, 0, slots * sizeof(FILE *));
    }

#if defined(_TRANSPORT_PROFILE_)
    if (t_mpi_rank >= 0)
        start_transport();
#endif
    char tbuf[MAX_PATH];
    FILE *tfp;
    name_files();
#ifdef _TRACTOR_VIRT2PHYS_
    {
        char tbuf[MAX_PATH];
        sprintf(tbuf, "/proc/%u/pagemap", t_pid);
        pmfile = __msl_open_pfile(tbuf);
        sprintf(tbuf, "/proc/kpageflags");
        pffile = __msl_open_pfile(tbuf);
        if (pmfile <= 0)
            abort(); // abort if error
    }
#endif
#if defined(_INTELCOMPILER_)
    int cpu_info[4] = {0, 0, 0, 0};
    __cpuid(cpu_info, 0);
#else
    unsigned int cpu_info[4] = {0, 0, 0, 0};
    __get_cpuid(0, &cpu_info[0], &cpu_info[1], &cpu_info[2], &cpu_info[3]);
#endif
    // CPUID leaf 0x16 (Processor Frequency Information) is Intel-specific;
    // AMD CPUs commonly report a max leaf above 0x16 but return garbage for it.
    char vendor_id[13];
    memcpy(&vendor_id[0], &cpu_info[1], 4);
    memcpy(&vendor_id[4], &cpu_info[3], 4);
    memcpy(&vendor_id[8], &cpu_info[2], 4);
    vendor_id[12] = 0;
    bool is_intel = (strcmp(vendor_id, "GenuineIntel") == 0);
    if (is_intel && cpu_info[0] >= 0x16) {
#if defined(_INTELCOMPILER_)
        __cpuid(cpu_info, 0x16);
#else
        __get_cpuid(0x16, &cpu_info[0], &cpu_info[1], &cpu_info[2], &cpu_info[3]);
#endif
        cpu_proc_freq[0] = cpu_info[0];
        cpu_proc_freq[1] = cpu_info[1];
        cpu_proc_freq[0] *= 1000000;
        cpu_proc_freq[1] *= 1000000;
    } else {
        sprintf(tbuf, "/proc/cpuinfo");
        tfp = fopen(tbuf, "rt");
        if (tfp) {
            while (!feof(tfp)) {
                tbuf[0] = 0;
                fgets(tbuf, MAX_PATH, tfp);
                if (strstr(tbuf, "model name") && cpu_proc_freq[0] == 0) {
                    char *freq_start = strstr(tbuf, "@");
                    if (freq_start) {
                        int i = 0;
                        freq_start++;
                        while (freq_start[i] >= '0' && freq_start[i] <= '9' || freq_start[i] == ' ' || freq_start[i] == '.')
                            ++i;
                        int power = 0;
                        if (strstr(freq_start, "GHz"))
                            power = 1000000000;
                        if (strstr(freq_start, "MHz"))
                            power = 1000000;
                        if (strstr(freq_start, "kHz"))
                            power = 1000;
                        freq_start[i] = 0;
                        strcpy(tbuf, freq_start);
                        cpu_proc_freq[0] = (long long)(strtod(tbuf, &freq_start) * power);
                        if (cpu_proc_freq[0] > 0 && cpu_proc_freq[1] > 0)
                            break;
                    }
                }

                if (strstr(tbuf, "cpu MHz") && cpu_proc_freq[1] == 0) {
                    char *freq_start = strstr(tbuf, ":");
                    if (freq_start) {
                        int i = 0;
                        freq_start++;
                        while (freq_start[i] >= '0' && freq_start[i] <= '9' || freq_start[i] == ' ' || freq_start[i] == '.')
                            ++i;
                        int power = 1000000;
                        freq_start[i] = 0;
                        strcpy(tbuf, freq_start);
                        cpu_proc_freq[1] = (long long)(strtod(tbuf, &freq_start) * power);
                        if (cpu_proc_freq[0] > 0 && cpu_proc_freq[1] > 0)
                            break;
                    }
                }
                if (tbuf[0] == 0)
                    break;
            }
            fclose(tfp);
        }
    }
    if (cpu_proc_freq[0] == 0)
        cpu_proc_freq[0] = get_model_freq();
    if (cpu_proc_freq[0] == 0 && cpu_proc_freq[1] == 0) {
        calc_freq();
    } else {
        if (cpu_proc_freq[0] == 0 && cpu_proc_freq[1] != 0) cpu_proc_freq[0] = cpu_proc_freq[1];
        if (cpu_proc_freq[0] != 0 && cpu_proc_freq[1] == 0) cpu_proc_freq[1] = cpu_proc_freq[0];
    }
#ifdef USE_NANO_TIMER
    proc_freq[0] = proc_freq[1] = PEAT_BILLION;
#else
    proc_freq[0] = cpu_proc_freq[0];
    proc_freq[1] = cpu_proc_freq[1];
#endif
    debug_printf("Rank %d: Prolog finished...\n", t_mpi_rank);
    tractor_initialized = 1;
    t_shim_sync(this);
    counting_permit = !pcontrol;

    debug_printf("Rank %d: Tractor Constructor finished...\n", t_mpi_rank);
    debug_printf("Event Masks:\n");
    char *conoff[2] = {"OFF", "ON"};
    for (i = 0; i < MPI_MAX_FUNCID_THROUGH; i++) {
        debug_printf("%s = %s\n", mpi_function_names[i], conoff[counting_permission[i] != 0]);
    }
    t_shim_init_classes(); /* CUDA: CUPTI, before the application initializes CUDA */
    if (t_mpi_rank < 0) {
        single_process_init();
        if (t_use_signals)
            install_signals(t_mpi_rank);
    }

    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::post_ptpd_init(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
#ifdef USE_NANO_TIMER
    first_par_tsc = peat_get_nano_sec();
#else
    first_par_tsc = rdtsca();
#endif
    debug_printf("rank %d: msl_post_ptpd_init called...\n", t_mpi_rank);
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

/* MPI_Init, before PMPI_Init. Without a rank in the environment the constructor cannot tell a program that does not use
   MPI from an MPI program started without a launcher (or by an unknown one): the call of MPI_Init tells. Here because an
   MPI with the engineering patch creates communicators inside PMPI_Init; the rank is known only after it */
void tractor::pre_mpi_init(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    if (tractor_initialized < 1 || t_mpi_rank >= 0)
        return;
    t_mpi_layer.setup();
#if defined(_TRANSPORT_PROFILE_)
    start_transport();
#endif
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

/* MPI_Init, after PMPI_Init */
void tractor::post_mpi_init(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    debug_printf("rank %d: msl_post_mpi_init called...\n", t_mpi_rank);
    if (tractor_initialized < 1)
        return;
    /* the MPI layer does not record its own MPI calls, those of the t_mpi_layer functions */
    if (!t_mpi_layer.post_init()) { /* started by MPI_Comm_spawn: no records, no files */
        memset(counting_permission, 0, sizeof(counting_permission));
        tractor_initialized = 0;
        t_shared.tractor_initialized = 0;
        return;
    }
    /* the private world exists now; so does the communicator tracking (an internal comm created during PMPI_Init may have
       started it) */
    if (t_mpi_rank < 0) { /* the rank was not in the environment, see pre_mpi_init() */
        t_mpi_rank = t_mpi_layer.group_rank(T_MPI_WORLD);
        if (t_mpi_layer.group_size(T_MPI_WORLD) > 1)
            name_files(); /* a launcher whose variables are not known: the ranks share the template */
        /* what single_process_init() made */
        t_free(start_sync, size_cw * sizeof(PEAT_Clock));
        t_free(stop_sync, size_cw * sizeof(PEAT_Clock));
        start_sync = stop_sync = NULL;
        delete gt_ninfo;
    } else if (t_use_signals) { /* protect writing trace (PEAT_TRACTOR_USE_SIGNALS=1); without a rank init() has done it */
        install_signals(t_mpi_rank);
    }
    gt_ninfo = new t_nodes_info;
    nodes_info(NULL);
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::pre_finalize(int abort)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
#ifdef USE_NANO_TIMER
    last_par_tsc = peat_get_nano_sec();
#else
    last_par_tsc = rdtsca();
#endif
    debug_printf("rank %d: msl_pre_finalize called...\n", t_mpi_rank);
    if (tractor_initialized < 1)
        return;
#ifdef _TRANSPORT_PROFILE_
    T_CORE_TRANSPORT_PERMIT = 0;
#endif
    if (t_mpi_rank < 0)
        single_process_nodes_info();
    if (t_mpi_rank >= 0 && abort == 0) {
        nodes_info(gt_ninfo);
        t_mpi_layer.bind_comms();
        /* one id column count for the whole trace: bind records refer to records of other ranks by their id path */
        int local_levels = t_achieved_nesting_levels, global_levels = local_levels;
        t_mpi_layer.allreduce(T_MPI_WORLD, &local_levels, &global_levels, 1, T_MPI_INT, T_MPI_MAX);
        t_achieved_nesting_levels = global_levels;
    }
    if (t_mpi_rank >= 0 && abort == 0) { /* else the process is about to end, maybe in a signal handler: no MPI calls */
        t_mpi_layer.release(); /* the private world, the node groups, the world group of the communicator tracking */
        node_groups = false;
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

#ifdef _TRACTOR_USE_PTPD_
static int ptpd_started = 0;
void tractor::ptpd_init(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    char ptpd_fn[1024], ptpd_nfn[1024];
    char tfn[1024];
    int rank, size;
    if (tractor_initialized < 1)
        return;
    if (use_ptpd < 1 || t_mpi_rank < 0) {
        debug_printf("PTPD is disabled...\n");
        __DEBUG_EPILOG_TRACTOR_LAYER__
        return;
    }
    rank = t_mpi_layer.group_rank(T_MPI_WORLD);
    debug_printf("Rank %d: ptpd_init called ...\n", rank);

    if (rank == 0) {
        if (size_master <= 1) {
            debug_printf("Rank 0: PTPD_Init: Single Node run. PTPD is not required. Disabling...\n");
            __DEBUG_EPILOG_TRACTOR_LAYER__
            return;
        }
        debug_printf("Rank 0: PTPD spawn started...\n");
        char **ptpd_argv;
        // sprintf(tfn,"%s/%s",stat_dir,stat_template);
        strcpy(tfn, stat_template);
        if (ptpd_outputfile) {
            sprintf(ptpd_fn, "%s%s", ptpd_outputfile, gz_ext);
        } else {
            sprintf(ptpd_fn, "%s/%s.ptp%s", stat_dir, tfn, gz_ext);
        }
        if (ptpd_execfile == NULL) {
#if 1
            Dl_info info;
            const char *sopath;
            const char *ptpd_name = t_mpi_layer.ptpd_name; /* "ptpd.<mpi>" of the MPI layer */
            char *sodir, *bindir;
            void *addr = (void *)&so_ident;
            dladdr(addr, &info);
            sopath = info.dli_fname;
            //            try to find either in the same directory or in ../bin
            strcpy(ptpd_in_libpath, sopath);
            sodir = dirname(ptpd_in_libpath);
            strcpy(ptpd_in_binpath, sodir);
            bindir = dirname(ptpd_in_binpath);
            if (sodir)
                sprintf(ptpd_in_libpath, "%s/%s", sodir, ptpd_name);
            if (bindir)
                sprintf(ptpd_in_binpath, "%s/bin/%s", bindir, ptpd_name);
            debug_printf("Rank 0: PTPD search locations %s and %s ...\n", ptpd_in_libpath, ptpd_in_binpath);
            //          now try verify if file exist and it's executable
            if (access(ptpd_in_binpath, 0) == 0) {
                ptpd_execfile = ptpd_in_binpath;
            } else {
                if (access(ptpd_in_libpath, 0) == 0) {
                    ptpd_execfile = ptpd_in_libpath;
                } else {
                    fprintf(stderr, "Rank 0: PTPD executable is not found: neither %s nor %s (PEAT_TRACTOR_PTPD_EXECUTABLE). Abort.\n", ptpd_in_binpath, ptpd_in_libpath);
                    t_core_abort(-1);
                }
            }
            debug_printf("Rank 0: PTPD_Init: PTPD executable is found in %s .\n", ptpd_execfile);
#else
            debug_printf("Rank 0: PTPD_Init: PTPD executable is not specified... PTPD disabled.\n");
            return;
#endif

            //            PMPI_Abort(TRACTOR_COMM_WORLD,-1);
        }
        if (ptpd_nodefile == NULL) {
            sprintf(ptpd_nfn, "%s/ptpd-nodes-%s", stat_dir, stat_template);
            ptpd_nodefile = ptpd_nfn;
            debug_printf("Rank 0: PTPD_Init: PTPD nodefile is not specified... Using default (%s) name.\n", ptpd_nfn);
            //            return;
            //            PMPI_Abort(TRACTOR_COMM_WORLD,-1);
        }
        ptpd_argv = (char **)t_malloc(6 * sizeof(char *), 128);
        ptpd_argv[0] = ptpd_ui;
        ptpd_argv[1] = ptpd_fn;
        ptpd_argv[2] = gz_mode;
        if (ptpd_timenode)
            ptpd_argv[3] = "1";
        else
            ptpd_argv[3] = "0";
        ptpd_argv[4] = NULL;
        int r_size_master = size_master + ((int)(ptpd_timenode != NULL));
        debug_printf("Rank 0: MPI_Comm_spawn (%d %s %s %s %s) is being executed.\n", r_size_master, ptpd_execfile, ptpd_ui, ptpd_fn, gz_mode);
        ptpd_started = t_mpi_layer.ptpd_start(ptpd_execfile, ptpd_argv, r_size_master, ptpd_nodefile); /* spawned, told to start */
        if (ptpd_argv)
            t_free(ptpd_argv, 6 * sizeof(char *));

        if (ptpd_started) {
            debug_printf("Rank 0: MPI_Comm_spawn (%d %s %s %s) was successful.\n", r_size_master, ptpd_execfile, ptpd_ui, ptpd_fn);
        } else {
            debug_printf("Rank 0: MPI_Comm_spawn (%d %s %s %s) was unsuccessful.\n", r_size_master, ptpd_execfile, ptpd_ui, ptpd_fn);
            // return;
            //            PMPI_Abort(MPI_COMM_NULL,-1);
        }
        debug_printf("Rank 0: PTPD spawn finished...\n");
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::ptpd_finalize(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    if (tractor_initialized < 1 || t_mpi_rank < 0) {
        __DEBUG_EPILOG_TRACTOR_LAYER__
        return;
    }
    if (!ptpd_started) {
        __DEBUG_EPILOG_TRACTOR_LAYER__
        return;
    }
    t_mpi_layer.ptpd_stop(); /* rank 0: stop, wait for the acknowledgement; the intercommunicator is freed */
    ptpd_started = 0;

    __DEBUG_EPILOG_TRACTOR_LAYER__
}

#endif
extern PEAT_Clock global_tool_overhead;

void tractor::finalize(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    int i, j, retval;
    debug_printf("Rank %d: Epilog started...\n", t_mpi_rank);
    if (tractor_initialized < 1)
        return;
    so_walker(g_shared_objects);
#ifdef _MEM_HOOKS_
    map_file_parse(); // parse it once again since heap and stack might be changed
    t_shim_sync(this);
    mprof.set_add_vars(lowheap, highheap, lowstack, highstack);
    mprof.initialize_object_addresses(g_shared_objects);
#endif
    /*
        write_trace(fps_mpi, fps_com,fps_app);
        for (i=0;i<t_tid_counter;i++) {
            destroy_whole_chain(events_start[i]);
            destroy_whole_chain(extras_start[i]);
        }

        if (gt_ninfo)  delete gt_ninfo;
        if (local_comms) delete local_comms;
    */
    debug_printf("Rank %d: Epilog finished...\n", t_mpi_rank);
    // end();
#ifdef _MEM_HOOKS_
    mprof.disable_memory_profiling();
#endif
#ifdef USE_NANO_TIMER
    last_tsc = peat_get_nano_sec();
#else
    last_tsc = rdtsca();
#endif
    if (write_on_finalize) {
        end();
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::abort(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
#ifdef USE_NANO_TIMER
    last_par_tsc = peat_get_nano_sec();
#else
    last_par_tsc = rdtsca();
#endif
    int i, j, retval;
    if (tractor_initialized < 1)
        return;
    so_walker(g_shared_objects);
#ifdef _MEM_HOOKS_
    map_file_parse(); // parse it once again since heap and stack might be changed
    t_shim_sync(this);
    mprof.set_add_vars(lowheap, highheap, lowstack, highstack);
    mprof.initialize_object_addresses(g_shared_objects);
#endif
#ifdef _MEM_HOOKS_
    mprof.disable_memory_profiling();
#endif
#ifdef USE_NANO_TIMER
    last_tsc = peat_get_nano_sec();
#else
    last_tsc = rdtsca();
#endif
    write_on_finalize = 1;
    resolve_comms_and_ranks = 0;
    end();
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::end(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    int i;
    debug_printf("Rank %d: Tractor Destructor started...\n", t_mpi_rank);
    if (tractor_initialized < 1)
        return;
    if (t_mpi_rank < 0) { //|| last_par_tsc==0) {
        pre_finalize(0);
        finalize();
    }
    t_shim_finalize_classes(); /* OMPT: ompt_finalize_tool, OpenACC: unregister, CUDA: the records CUPTI still holds */

#ifdef _MEMPROFILE_
    PEAT_LNum max_memory_application_rss = mprof.get_max_memory_RSS_in_KB(); // in kibibytes
    PEAT_LNum tractor_allocated = bytes_allocated;
    PEAT_LNum max_memory_application_rs_scorrected = max_memory_application_rss - ((tractor_allocated /* + (mprof.get_total_events() * sizeof(memory_profiler_event))*/) / 1024); // in kibibytes
#endif
    tractor_initialized = 0;
    t_shared.tractor_initialized = 0; /* the shims record nothing from here on */
    /* in case LD_PRELOAD was used with 'wrong' app (like mpiexec.hydra etc); a non-MPI process (llama.cpp, CUDA, ...)
       has no MPI time but the records of its event classes */
    const PEAT_Clock mpi_time = t_shim_group_time(T_MPI_TIME_GROUP); /* 0 without an MPI layer */
    if (mpi_time > 0 || t_class_records)
        write_trace();
    if (gt_ninfo)
        delete gt_ninfo;
    if (t_mpi_rank >= 0)
        t_mpi_layer.end(); /* the communicator tracking */
#ifdef _TRACTOR_VIRT2PHYS_
    {
        if (pmfile > 0)
            __msl_close_pfile(pmfile);
        if (pffile > 0)
            __msl_close_pfile(pffile);
    }
#endif

    double p2dratio, m2pratio, t2pratio;
    PEAT_Clock init_tool_overhead = overall_tool_overhead[MPI_INIT_ID_THROUGH] + overall_tool_overhead[MPI_INIT_THREAD_ID_THROUGH] + overall_tool_overhead[MPI_FINALIZE_ID_THROUGH];
    PEAT_Clock mpi_init_time = overall_durations[MPI_INIT_ID_THROUGH] + overall_durations[MPI_INIT_THREAD_ID_THROUGH] + overall_durations[MPI_FINALIZE_ID_THROUGH];
    PEAT_Clock total_app_time_correted = (last_tsc - first_tsc) - overall_tool_overhead[MPI_INIT_ID_THROUGH] - overall_tool_overhead[MPI_INIT_THREAD_ID_THROUGH] - overall_tool_overhead[MPI_FINALIZE_ID_THROUGH];
    p2dratio = ((double)(((last_par_tsc - first_par_tsc) + mpi_init_time) * 100.0)) / ((double)(total_app_time_correted));
    m2pratio = ((double)(mpi_time * 100.0)) / ((double)(last_par_tsc - first_par_tsc) + mpi_init_time);
    t2pratio = ((double)(global_tool_overhead * 100.0)) / ((double)(last_par_tsc - first_par_tsc));
    if (fps_com) {
#if 0
        gzprintf(fps_com, "%d:Application Ends.\n%d:Duration:%lld.\n",
                 PEAT_RT_Remark,
                 PEAT_RT_Remark,
                 (PEAT_Clock)((last_tsc - first_tsc))); 

        gzprintf(fps_com, "%d:Parallel Time: %lld(%.2lf%).\n",
                 PEAT_RT_Remark,
                 ((PEAT_Clock)((last_par_tsc - first_par_tsc))) + mpi_init_time, p2dratio);

        gzprintf(fps_com, "%d:MPI Time: %lld(%.2lf%).\n",
                 PEAT_RT_Remark,
                 mpi_time, m2pratio);

        gzprintf(fps_com, "%d:Internal Tool overhead: %lld(%.2lf%).\n",
                 PEAT_RT_Remark,
                 global_tool_overhead, t2pratio);

        gzprintf(fps_com, "%d:Init/Finalize Tool overhead: %lld.\n",
                 PEAT_RT_Remark,
                 init_tool_overhead);
#else
        gzprintf(fps_com, "%d:Application Ends.\n%d:Duration:%lld.\n%d:Parallel Time: %lld(%.2lf%).\n%d:MPI Time: %lld(%.2lf%).\n",
                 PEAT_RT_Remark,
                 PEAT_RT_Remark,
                 (PEAT_Clock)((last_tsc - first_tsc)),
                 PEAT_RT_Remark,
                 ((PEAT_Clock)((last_par_tsc - first_par_tsc))) + mpi_init_time, p2dratio,
                 PEAT_RT_Remark,
                 mpi_time, m2pratio);
        t_shim_write_group_times(fps_com, (double)(last_par_tsc - first_par_tsc)); /* GPU Time, ... */
        gzprintf(fps_com, "%d:Internal Tool overhead: %lld(%.2lf%).\n%d:Init/Finalize Tool overhead: %lld.\n",
                 PEAT_RT_Remark,
                 global_tool_overhead, t2pratio,
                 PEAT_RT_Remark,
                 init_tool_overhead);
        gzprintf(fps_com, "%d:%lld:%.2lf%%\n", PEAT_RT_MPI_Time, mpi_time, m2pratio);
#endif
    }

#ifdef _MEMPROFILE_
    if (fps_com)
        gzprintf(fps_com, "%d:Memory allocated  by application maximum RSS(KB). Raw(whole): %ld, Tractor: %ld, corrected (-Tractor): %ld\n", PEAT_RT_Remark,
                 max_memory_application_rss,
                 tractor_allocated / 1024,
                 max_memory_application_rs_scorrected);
#endif

    if (start_sync)
        t_free(start_sync, size_cw * sizeof(PEAT_Clock));
    if (stop_sync)
        t_free(stop_sync, size_cw * sizeof(PEAT_Clock));

    if (ret_levels != &level0)
        t_free(ret_levels, t_o_levels * sizeof(int));
    if (fps_com)
        gzclose(fps_com);

    if (fps_events || fps_extras) {
        const int slots = t_max_threads * t_max_nesting_levels;
        for (int idx = 0; idx < slots; idx++) {
            char temp_filename[MAX_PATH];
            const int tid = idx / t_max_nesting_levels, level = idx % t_max_nesting_levels;
            if (fps_events && fps_events[idx]) {
                fclose(fps_events[idx]);
                sprintf(temp_filename, "%s.%d.%d.mevts.tmp", tmp_template, tid, level);
                unlink(temp_filename);
            }
            if (fps_extras && fps_extras[idx]) {
                fclose(fps_extras[idx]);
                sprintf(temp_filename, "%s.%d.%d.mexts.tmp", tmp_template, tid, level);
                unlink(temp_filename);
            }
        }
        if (fps_events)
            t_free(fps_events, slots * sizeof(FILE *));
        if (fps_extras)
            t_free(fps_extras, slots * sizeof(FILE *));
        fps_events = fps_extras = NULL;
    }
    /* from here on, any instrumentation hook fired by a library's own ELF-level destructors
       (e.g. libfabric's vrb_fini running after this object's dtor) must become a no-op */
    tractor_finished = true;
    debug_printf("Rank %d: Tractor Destructor finished...\n", t_mpi_rank);
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::get_rank_time(PEAT_Clock *start, PEAT_Clock *start_parallel, PEAT_Clock *end_parallel, PEAT_Clock *end, PEAT_Clock *overall_tool_overhead, PEAT_Clock *overall_MPI)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    *start = first_tsc ;
    *start_parallel = first_par_tsc;
    *end = last_tsc;
    *end_parallel = last_par_tsc;
    *overall_tool_overhead = global_tool_overhead;
    *overall_MPI = t_shim_group_time(T_MPI_TIME_GROUP);
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

/* A process without MPI rank (no MPI launcher, e.g. a llama.cpp application) is described as a one-rank, one-node
   world, with the same records nodes_info() gathers over MPI: start/stop sync points, the node (host, frequencies,
   times) and its only rank 0. The analysis tools need them (frequencies for the time correction) to read the trace. */
void tractor::single_process_init(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    if (gt_ninfo == NULL) {
        rank_cw = 0;
        size_cw = 1;
        start_sync = (PEAT_Clock *)t_malloc(sizeof(PEAT_Clock), 128);
        stop_sync = (PEAT_Clock *)t_malloc(sizeof(PEAT_Clock), 128);
        gt_ninfo = new t_nodes_info;
#ifdef USE_NANO_TIMER
        first_par_tsc = start_sync[0] = stop_sync[0] = peat_get_nano_sec();
#else
        first_par_tsc = start_sync[0] = stop_sync[0] = rdtsca();
#endif
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::single_process_nodes_info(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    if (gt_ninfo != NULL && gt_ninfo->nodes_num == 0) { /* pre_finalize() may run twice: MPI_Finalize of a rankless MPI run, then end() */
        char localhost[MAX_HOSTNAME];
        gethostname(localhost, MAX_HOSTNAME);
        localhost[MAX_HOSTNAME - 1] = 0;
        stop_sync[0] = last_par_tsc;
        get_topo();
        gt_ninfo->allocate(1);
        t_node_info &node = gt_ninfo->nodes[0];
        node.set_hostname(localhost);
        node.proc_freq[0] = proc_freq[0];
        node.proc_freq[1] = proc_freq[1];
        node.cpu_proc_freq[0] = cpu_proc_freq[0];
        node.cpu_proc_freq[1] = cpu_proc_freq[1];
        node.t_time[0] = first_tsc;
        node.t_time[1] = first_par_tsc;
        node.t_time[2] = last_par_tsc;
        node.allocate(1);
        node.mpi_ranks[0] = 0;
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::nodes_info(t_nodes_info *ninfo)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    debug_printf("Rank %d: msl_nodes_info started...\n", t_mpi_rank);
    if (tractor_initialized < 1)
        return;
    assert(sizeof(long long) == sizeof(double));
    char localhost[MAX_HOSTNAME];
    int local_ranks_num = 0;
    int i, j;
    if (tractor_initialized < 1)
        return;
    const struct t_mpi &mpi = t_mpi_layer; /* collectives of the MPI layer: a rank has one */

    rank_cw = mpi.group_rank(T_MPI_WORLD);
    size_cw = mpi.group_size(T_MPI_WORLD);
    if (start_sync == NULL) {
        start_sync = (PEAT_Clock *)t_malloc(size_cw * sizeof(PEAT_Clock), 128);
    }
    if (stop_sync == NULL) {
        stop_sync = (PEAT_Clock *)t_malloc(size_cw * sizeof(PEAT_Clock), 128);
    }
    mpi.barrier(T_MPI_WORLD);
#ifdef USE_NANO_TIMER
    PEAT_Clock local_clck = peat_get_nano_sec();
#else
    PEAT_Clock local_clck = rdtsca();
#endif
    if (ninfo == NULL) {
        mpi.gather(T_MPI_WORLD, &local_clck, 1, T_MPI_LONG_LONG, start_sync, 0);
    } else {
        mpi.gather(T_MPI_WORLD, &local_clck, 1, T_MPI_LONG_LONG, stop_sync, 0);
    }
    char all_hosts[size_cw * MAX_HOSTNAME], *temp_host;
    gethostname(localhost, MAX_HOSTNAME);
    int local_ranks[size_cw];
    int all_ranks[size_cw];

    if (!node_groups) {
        mpi.allgather(T_MPI_WORLD, localhost, MAX_HOSTNAME, T_MPI_BYTE, all_hosts);

        for (i = 0, temp_host = all_hosts; i < size_cw; temp_host += MAX_HOSTNAME, i++) {
            if (strcmp(localhost, temp_host) == 0)
                local_ranks[local_ranks_num++] = i;
        }
        mpi.create_group(T_MPI_SMP, local_ranks_num, local_ranks);

        rank_smp = mpi.group_rank(T_MPI_SMP);
        size_smp = mpi.group_size(T_MPI_SMP);
        i = (rank_smp == 0);
        mpi.allgather(T_MPI_WORLD, &i, 1, T_MPI_INT, all_ranks);

        for (i = 0, local_ranks_num = 0; i < size_cw; i++) {
            if (all_ranks[i] > 0)
                local_ranks[local_ranks_num++] = i;
        }

        mpi.create_group(T_MPI_MASTER, local_ranks_num, local_ranks);
        if (mpi.group_size(T_MPI_MASTER) >= 0) { /* this rank is a node master */
            rank_master = mpi.group_rank(T_MPI_MASTER);
            size_master = mpi.group_size(T_MPI_MASTER);
        }
        node_groups = true;
    }

    PEAT_Clock local_tscs_in[3];
    PEAT_Clock local_tscs[3];
    local_tscs_in[0] = first_tsc;
    local_tscs_in[1] = first_par_tsc;
    local_tscs_in[2] = last_par_tsc;
    mpi.reduce(T_MPI_SMP, local_tscs_in, local_tscs, 2, T_MPI_LONG_LONG, T_MPI_MIN, 0);
    mpi.reduce(T_MPI_SMP, &local_tscs_in[2], &local_tscs[2], 1, T_MPI_LONG_LONG, T_MPI_MAX, 0);

    debug_printf("Rank %d: size_master is %d rank_master is %d ...\n", t_mpi_rank, size_master, rank_master);

    // now Adjust "remote master" timers
    // Gather all hosts to write to PTPD host file
    if (size_master > 0) {
#ifdef _TRACTOR_USE_PTPD_
        char ptpd_fn[1024];
        FILE *ptpd_nodes;
        if (use_ptpd && !ninfo) {
            mpi.gather(T_MPI_MASTER, localhost, MAX_HOSTNAME, T_MPI_BYTE, all_hosts, 0);
        }
#endif
        // if (ninfo) get_topo();
        // std::cerr << "abrashvabracadabra " << node_topology <<std::endl;
        if (!rank_smp) {
            int k;
            int displ[size_cw];
            int smp_sizes[size_cw];
            long long all_proc_freqs[2 * size_cw];
            long long all_cpu_proc_freqs[2 * size_cw];
            PEAT_Clock all_tscs[size_cw * 3];
            /* the 64-bit values travel as MPI_DOUBLE, as they always have (sizeof(long long) == sizeof(double)) */
            mpi.gather(T_MPI_MASTER, proc_freq, 2, T_MPI_DOUBLE, all_proc_freqs, 0);
            mpi.gather(T_MPI_MASTER, cpu_proc_freq, 2, T_MPI_DOUBLE, all_cpu_proc_freqs, 0);
            mpi.gather(T_MPI_MASTER, localhost, MAX_HOSTNAME, T_MPI_BYTE, all_hosts, 0);
            mpi.gather(T_MPI_MASTER, local_tscs, 3, T_MPI_DOUBLE, all_tscs, 0);
            if (ninfo)
                get_topo();
            if (!rank_cw && ninfo) { // master
                mpi.translate_ranks(T_MPI_MASTER, size_master, all_ranks);

                ninfo->allocate(size_master);
                for (i = 0; i < size_master; i++) {
                    ninfo->nodes[i].set_hostname(&all_hosts[i * MAX_HOSTNAME]);
                    ninfo->nodes[i].proc_freq[0] = all_proc_freqs[i * 2 + 0];
                    ninfo->nodes[i].proc_freq[1] = all_proc_freqs[i * 2 + 1];
                    ninfo->nodes[i].cpu_proc_freq[0] = all_cpu_proc_freqs[i * 2 + 0];
                    ninfo->nodes[i].cpu_proc_freq[1] = all_cpu_proc_freqs[i * 2 + 1];
                    ninfo->nodes[i].t_time[0] = all_tscs[i * 3 + 0];
                    ninfo->nodes[i].t_time[1] = all_tscs[i * 3 + 1];
                    ninfo->nodes[i].t_time[2] = all_tscs[i * 3 + 2];
                }
            }
            mpi.translate_ranks(T_MPI_SMP, size_smp, all_ranks);
            memcpy(local_ranks, all_ranks, size_smp * sizeof(int));
            //          gather smp sizes from all master nodes
            mpi.allgather(T_MPI_MASTER, &size_smp, 1, T_MPI_INT, smp_sizes);

            //          mark displacements
            displ[0] = 0;
            for (i = 1; i < size_master; i++)
                displ[i] = displ[i - 1] + smp_sizes[i - 1];

            mpi.gatherv(T_MPI_MASTER, local_ranks, size_smp, T_MPI_INT, all_ranks, smp_sizes, displ, 0);

            if (!rank_cw && ninfo) { // master
                for (i = 0, k = 0; i < size_master; i++) {
                    //                    debug_printf("SMP Size %d,%d\n", i, smp_sizes[i]);
                    ninfo->nodes[i].allocate(smp_sizes[i]);
                    for (j = 0; j < smp_sizes[i]; j++, k++) {
                        ninfo->nodes[i].mpi_ranks[j] = all_ranks[k];
                        //                        debug_printf("SMP Rank %d,%d,%d\n", i, j,all_ranks[k]);
                    }
                }
            }
        }
        if (!rank_cw && !ninfo) { // master
#ifdef _TRACTOR_USE_PTPD_
            if (use_ptpd) {
                if (ptpd_nodefile == NULL) {
                    sprintf(ptpd_fn, "%s/ptpd-nodes-%s", stat_dir, stat_template);
                    debug_printf("Rank 0 PTPD_Node_Init: PTPD nodefile is not specified... Using default (%s) name.\n", ptpd_fn);
                } else {
                    strcpy(ptpd_fn, ptpd_nodefile);
                    debug_printf("Rank 0 PTPD_Init: PTPD nodefile is specified... Using supplied (%s) name.\n", ptpd_fn);
                }
                ptpd_nodes = fopen(ptpd_fn, "w+b");
                if (ptpd_nodes) {
                    if (ptpd_timenode)
                        fprintf(ptpd_nodes, "%s\n", ptpd_timenode);
                    for (i = 0; i < size_master; i++)
                        fprintf(ptpd_nodes, "%s\n", &all_hosts[i * MAX_HOSTNAME]);
                    fclose(ptpd_nodes);
                }
            }
#endif
        }
    }
    mpi.barrier(T_MPI_WORLD);
    debug_printf("Rank %d: msl_nodes_info finished...\n", t_mpi_rank);
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

PEAT_Clock tractor::find_ELF_symbols(void)
{
    const PEAT_Clock time_start = rdtsca();
    int index = 0;
    elf_symbols symbol_table;
    for (std::map<std::string, t_bin>::iterator it = binaries_map.begin(); it != binaries_map.end(); ++it, index++) {
        PEAT_Addr low = it->second.load_addr, high = it->second.end_addr, base = it->second.base_addr;
        for (std::list<PEAT_Addr>::iterator addr_it = it->second.addrs.begin(); addr_it != it->second.addrs.end(); ++addr_it) {
            const PEAT_Addr &addr = *addr_it;
            t_address &t_addr = addr_map.at(addr);
            symbol_table.find_symbol(addr, index, base, it->first, t_addr.func_name, t_addr.source_name, t_addr.line_number);
        }
    }
    // symbol_table.dump_symbols(base_trace_path, base_trace_mask, global_stat.node_info.world_rank);
    return rdtsca() - time_start;
}

void tractor::write_trace(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    // user_region_store l_user_region_store;
    //    if (t_write_main_files) {
    if (use_realtime_dump) {
        for (int i = 0; i < t_tid_counter; i++) {
            for (int level = 0; level < t_max_nesting_levels; level++) {
                if (events_chain[i][level]) {
                    events_chain[i][level]->num_events = event_index[i][level];
                    dump_events(i, level, &events_start_chain[i][level]);
                }
                if (extras_chain[i][level]) {
                    extras_chain[i][level]->num_events = extras_index[i][level];
                    dump_extras(i, level, &extras_start_chain[i][level]);
                }
            }
        }
    }
    //    }

    num_processed_events events_num = write_main_files(/*l_user_region_store*/);
    PEAT_Clock time_symbols_search = 0;
    // apply_shared_object_info_to_regions(l_user_region_store);
    time_symbols_search = find_ELF_symbols();
#ifdef _MEM_HOOKS_
    char filename[MAX_PATH];
    sprintf(filename, "%d.memprf%s", t_mpi_rank, gz_ext);
    PEAT_Clock memory_profiler_trace_write_len = mprof.fill_common_statistic(filename, gz_mode);
#endif
    write_com_file(events_num, /* l_user_region_store,*/ time_symbols_search);
    write_app_file(gt_ninfo);
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

/* the processor and the InfiniBand adapters of this node, as far as Linux tells them */
static void write_machine_info(gzFile file)
{
    char line[512], value[128];
    FILE *cpuinfo = fopen("/proc/cpuinfo", "rt");
    if (cpuinfo) {
        while (fgets(line, sizeof(line), cpuinfo)) {
            const char *name = strncmp(line, "model name", 10) == 0 ? strchr(line, ':') : NULL;
            if (name) {
                peat_info_value(name + 1, value, sizeof(value));
                gzprintf(file, "%d:cpu:%s\n", PEAT_RT_Profile_Info, value);
                break;
            }
        }
        fclose(cpuinfo);
    }
    std::string adapters;
    DIR *dir = opendir("/sys/class/infiniband");
    if (dir) {
        while (const struct dirent *entry = readdir(dir)) {
            if (entry->d_name[0] != '.')
                adapters += (adapters.empty() ? "" : " ") + std::string(entry->d_name);
        }
        closedir(dir);
    }
    if (!adapters.empty())
        gzprintf(file, "%d:nic:%s\n", PEAT_RT_Profile_Info, adapters.c_str());
}

/* the world rank of rank_in of the communicator comm at time tsc, and the trace's id of comm (the MPI layer's communicator
   tracking, t_comm.cpp); as recorded with PEAT_TRACTOR_RESOLVE=0 or after MPI_Abort (resolve_comms_and_ranks) */
PEAT_Rank tractor::get_real_rank(long long comm, PEAT_Rank rank_in, PEAT_Clock tsc, int is_internal)
{
    return t_mpi_layer.real_rank(comm, rank_in, tsc, is_internal, resolve_comms_and_ranks);
}
PEAT_MPI_Comm tractor::get_global_comm_id(long long comm, PEAT_Clock tsc, int is_internal)
{
    return t_mpi_layer.global_comm_id(comm, tsc, is_internal, resolve_comms_and_ranks);
}

const std::string tractor::get_binary_by_addr(PEAT_Addr addr, PEAT_Addr &base, PEAT_Addr &low, PEAT_Addr &high)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    std::string str = "<unknown>";
    for (std::map<PEAT_Num, shared_object_info>::const_iterator it = g_shared_objects.begin(); it != g_shared_objects.end(); ++it) {
        for (std::list<shared_object_header>::const_iterator header_it = it->second.dlpi_phdr.begin(); header_it != it->second.dlpi_phdr.end(); ++header_it) {
            const shared_object_header &elf_sec = *header_it;
            if (shared_object_header::is_exec_and_load(elf_sec.p_flags, elf_sec.p_type)) { // take executable, loadable section
                if (addr >= elf_sec.load_address && addr <= elf_sec.end_address) {
                    str = it->second.dlpi_name;
                    debug_printf("Rank: %d, addr %llu hits to %s\n", t_mpi_rank, peat_addr_ull(addr), str.c_str());
                    base = elf_sec.base_address;
                    low = elf_sec.load_address;
                    high = elf_sec.end_address;
                    return str;
                }
            }
        }
    }
    debug_printf("Rank: %d, addr %llu doesn't hit anywhere\n", t_mpi_rank, peat_addr_ull(addr));
    return str;
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

bool is_coll_transfer(short x)
{
    if ((x >= MPI_P2P_COLL_TRANSFER_START && x < MPI_P2P_COLL_TRANSFER_END) ||
        (x >= MPI_P2P_COLL_PROBE_START && x < MPI_P2P_COLL_PROBE_END) ||
        (x >= MPI_P2P_COLL_REQUEST_START && x < MPI_P2P_COLL_REQUEST_END))
        return true;
    return false;
}
void tractor::update_extras_pointers(int tid, int level, long long *max_ext_count, msl_extra_info **cur_exts_array)
{
    FILE *fps_ext = fps_extras[fp_index(tid, level)];
    if (fps_ext) {
        *max_ext_count = fread(*cur_exts_array, sizeof(msl_extra_info), onetimealloc, fps_ext);
        debug_printf("TID %d level %d, %lld extras read back.\n", tid, level, *max_ext_count);
    } else {
        *max_ext_count = 0;
    }
}

#ifdef _T_GPU_STAT_

//    std::map<void *, T_LOC> addr_location;
//    std::map<short,std::map<T_LOC,std::map<T_LOC,std::map<PEAT_Message_Size, T_Stat_Record>>>> gpu_transfers; // func,from,to,size,time
//    std::map<short,PEAT_Clock> gpu_executions; // func,time
//    std::map<short,PEAT_Clock> gpu_syncs; // func,time
const char *directions[] = {
    "Host->Host",
    "Host->Device",
    "Host->Shared",
    "Device->Host",
    "Device->Device",
    "Device->Shared",
    "Shared->Host",
    "Shared->Device",
    "Shared->Shared"};
const char *locations[] = {"Host", "Device", "Shared"};
void tractor::print_gpu_stat(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    gzprintf(fps_com, "%d:GPU Statistics:\n", PEAT_RT_Remark);
    long long total = 0;
    SEPARATOR(2 + 34 + 16 + 16 + 16 + 16 + 3);
    gzprintf(fps_com, "%d:%34s|%16s|%16s|%16s|%16s|\n", PEAT_RT_Remark, "Function", "Direction", "Size", "Occurences", "Duration");
    for (std::map<short, std::map<T_LOC, std::map<T_LOC, std::map<PEAT_Message_Size, T_Stat_Record>>>>::const_iterator func_it = gpu_transfers.cbegin(); func_it != gpu_transfers.cend(); ++func_it) {
        for (std::map<T_LOC, std::map<T_LOC, std::map<PEAT_Message_Size, T_Stat_Record>>>::const_iterator from_it = func_it->second.cbegin(); from_it != func_it->second.cend(); ++from_it) {
            for (std::map<T_LOC, std::map<PEAT_Message_Size, T_Stat_Record>>::const_iterator to_it = from_it->second.cbegin(); to_it != from_it->second.cend(); ++to_it) {
                for (std::map<PEAT_Message_Size, T_Stat_Record>::const_iterator message_it = to_it->second.cbegin(); message_it != to_it->second.cend(); ++message_it) {
                    const T_Stat_Record &record = message_it->second;
                    int index = ((int)from_it->first) * 3 + (int)(to_it->first);
                    gzprintf(fps_com, "%d:%34s|%16s|%16lld|%16lld|%16lld|\n", PEAT_RT_Remark, mpi_function_names[func_it->first], directions[index], message_it->first, message_it->second.occurences, message_it->second.duration);
                }
            }
        }
    }
    for (std::map<short, std::map<T_LOC, std::map<PEAT_Message_Size, T_Stat_Record>>>::const_iterator func_it = gpu_fills.cbegin(); func_it != gpu_fills.cend(); ++func_it) {
        for (std::map<T_LOC, std::map<PEAT_Message_Size, T_Stat_Record>>::const_iterator to_it = func_it->second.cbegin(); to_it != func_it->second.cend(); ++to_it) {
            for (std::map<PEAT_Message_Size, T_Stat_Record>::const_iterator message_it = to_it->second.cbegin(); message_it != to_it->second.cend(); ++message_it) {
                char fill_to[32];
                snprintf(fill_to, sizeof(fill_to), "Fill %s", locations[(int)to_it->first]);
                gzprintf(fps_com, "%d:%34s|%16s|%16lld|%16lld|%16lld|\n", PEAT_RT_Remark, mpi_function_names[func_it->first], fill_to, message_it->first, message_it->second.occurences, message_it->second.duration);
            }
        }
    }
    SEPARATOR(2 + 34 + 16 + 16 + 16 + 16 + 3);
    for (std::map<short, PEAT_Clock>::const_iterator func_it = gpu_executions.cbegin(); func_it != gpu_executions.cend(); ++func_it) {
        gzprintf(fps_com, "%d:%34s|%16lld|\n", PEAT_RT_Remark, mpi_function_names[func_it->first], func_it->second);
    }
    for (std::map<short, PEAT_Clock>::const_iterator func_it = gpu_syncs.cbegin(); func_it != gpu_syncs.cend(); ++func_it) {
        gzprintf(fps_com, "%d:%34s|%16lld|\n", PEAT_RT_Remark, mpi_function_names[func_it->first], func_it->second);
    }
    SEPARATOR(2 + 32 + 16 + 2);

    __DEBUG_EPILOG_TRACTOR_LAYER__
}
#endif

/* the communicator of a request (handles as the MPI layer gives them, t_mpi_iface.h) */
struct T_MPI_Comm {
    long long comm;
    long long time;
    int is_internal;
    T_MPI_Comm(long long c, long long t, int i) : comm(c), time(t), is_internal(i) {};
    T_MPI_Comm() : comm(&t_mpi_layer != NULL ? t_mpi_layer.comm_null() : 0), time(-1), is_internal(0) {};
    T_MPI_Comm(const T_MPI_Comm &s) : comm(s.comm), time(s.time), is_internal(s.is_internal) {};
};

static void t_print_address(gzFile fp, const addr_entry *entry, int t_write_main_files)
{
#ifdef _TRACTOR_VIRT2PHYS_
    t_gzprintf(fp, ":%llx:%lld:%llx:%llx",
               entry->virt_addr,
               entry->size,
               entry->phys_entry,
               entry->flags);
#else
    t_gzprintf(fp, ":%llx:%lld",
               entry->virt_addr,
               entry->size);
#endif
}


num_processed_events tractor::write_main_files(/*user_region_store &user_region_store*/)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    num_processed_events ret;
    if (calls_limit == 0)
        return ret;
    std::map<long long, T_MPI_Comm> req_comm; /* request -> its communicator, for the sources of WAIT/TEST */
    std::map<long long, long long> win_comm;  /* window -> its communicator */
    // int tsc_mpi_entry_ind = 1;
    // int tsc_mpi_exit_ind = 2;
    long processed_events = 0;
    static PEAT_Clock tsc_counter = 0; /* start of the previously written record: starts are written relative to it */
    static long global_id = 0;
    const int levels = t_max_nesting_levels;
    /* id columns: the running index of the top-level record, then the index of the record among the children
       of its parent, one column per nesting level (a flat trace, e.g. without internal MPI function tracing, has just one) */
    const int id_columns = t_max(1, t_achieved_nesting_levels);
    const int slots = t_max_threads * levels; /* cursor per (thread, level): index tid * levels + level */

    std::vector<msl_adv_chain *> current_chain(slots, (msl_adv_chain *)NULL);
    std::vector<msl_base_chain *> current_extras_chain(slots, (msl_base_chain *)NULL);
    std::vector<msl_event *> current_array(slots, (msl_event *)NULL);
    std::vector<void **> current_addrs_array(slots, (void **)NULL);
    std::vector<msl_extra_info *> current_extras_array(slots, (msl_extra_info *)NULL);
    std::vector<long long> record_counter(slots, 0), max_events(slots, 0), max_extras(slots, 0), extras_counter(slots, 0);
#ifdef _HWCOUNTERS_ENABLED_
    std::vector<long long *> current_hwc_array(slots, (long long *)NULL);
    std::vector<long long> hwc_counter(t_max_threads * num_hwcs, 0); // [tid][counter]: the last sample printed
#endif
#ifdef _MEMPROFILE_STORE_
    std::vector<t_memory_event *> current_mems_array(slots, (t_memory_event *)NULL);
#endif

    long long uniq_index = 0;
    long max_thread_id = 0;
    std::vector<long long> ids(id_columns, -1);
    std::map<t_timeline, int> timeline;
    t_address t_addr;
    t_addr.id = global_id++;
    t_addr.binary = "libmpi.so";
    t_addr.func_name = "??";
    t_addr.source_name = "??";
    t_addr.line_number = 0;
    addr_map[0] = t_addr;

    if (t_write_main_files)
        fps_mpi = gzopen(mpi_filename, gz_mode);

    /* (re)load the current block of a (thread, level) stream; realtime mode reads it back from the temporary file */
    auto load_block = [&](int tid, int level, bool first) -> void {
        const int idx = tid * levels + level;
        record_counter[idx] = 0;
        if (use_realtime_dump) {
            FILE *fp = fps_events[fp_index(tid, level)];
            max_events[idx] = 0;
            if (fp == NULL)
                return;
            if (first) {
                rewind(fp);
                current_array[idx] = (msl_event *)t_malloc((onetimealloc + 1) * t_record_size, 128);
                current_addrs_array[idx] = (void **)t_malloc((onetimealloc + 1) * sizeof(void *) * num_addrs, 128);
#ifdef _HWCOUNTERS_ENABLED_
                current_hwc_array[idx] = (long long *)t_malloc((onetimealloc + 1) * sizeof(long long) * num_hwcs * 2, 128);
#endif
#ifdef _MEMPROFILE_STORE_
                current_mems_array[idx] = (t_memory_event *)t_malloc((onetimealloc + 1) * t_memory_event_size * 2, 128);
#endif
            }
            if (fread(&max_events[idx], 4, 1, fp) != 1) {
                max_events[idx] = 0;
                return;
            }
            long tmp_mi = fread(current_array[idx], t_record_size, max_events[idx], fp);
            if (tmp_mi != max_events[idx])
                debug_printf("TID %d level %d, %lld!=%ld events read count mismatch.\n", tid, level, max_events[idx], tmp_mi);
            tmp_mi = fread(current_addrs_array[idx], sizeof(void *) * num_addrs, max_events[idx], fp);
            if (tmp_mi != max_events[idx])
                debug_printf("TID %d level %d, %lld!=%ld events read count mismatch.\n", tid, level, max_events[idx], tmp_mi);
#ifdef _HWCOUNTERS_ENABLED_
            tmp_mi = fread(current_hwc_array[idx], sizeof(long long) * num_hwcs * 2, max_events[idx], fp);
            if (tmp_mi != max_events[idx])
                debug_printf("TID %d level %d, %lld!=%ld events read count mismatch.\n", tid, level, max_events[idx], tmp_mi);
#endif
#ifdef _MEMPROFILE_STORE_
            tmp_mi = fread(current_mems_array[idx], t_memory_event_size * 2, max_events[idx], fp);
            if (tmp_mi != max_events[idx])
                debug_printf("TID %d level %d, %lld!=%ld events read count mismatch.\n", tid, level, max_events[idx], tmp_mi);
#endif
            debug_printf("TID %d level %d, %lld events read back.\n", tid, level, max_events[idx]);
        } else {
            if (first) {
                current_chain[idx] = events_start_chain[tid][level];
            } else if (current_chain[idx]) {
                current_chain[idx] = (msl_adv_chain *)current_chain[idx]->next;
            }
            if (current_chain[idx] == NULL) {
                max_events[idx] = 0;
                return;
            }
            max_events[idx] = (current_chain[idx]->next == NULL) ? event_index[tid][level] : onetimealloc;
            current_array[idx] = (msl_event *)current_chain[idx]->events_array;
            current_addrs_array[idx] = (void **)current_chain[idx]->addr_array;
#ifdef _HWCOUNTERS_ENABLED_
            current_hwc_array[idx] = (long long *)current_chain[idx]->hwc_array;
#endif
#ifdef _MEMPROFILE_STORE_
            current_mems_array[idx] = (t_memory_event *)current_chain[idx]->mem_array;
#endif
        }
    };

    for (int i = 0; i < t_tid_counter; i++) {
        for (int level = 0; level < levels; level++) {
            const int idx = i * levels + level;
            load_block(i, level, true);
            extras_counter[idx] = 0;
            if (use_realtime_dump) {
                FILE *fpx = fps_extras[fp_index(i, level)];
                current_extras_array[idx] = (msl_extra_info *)t_malloc((onetimealloc + 1) * sizeof(msl_extra_info), 128);
                max_extras[idx] = 0;
                if (fpx) {
                    rewind(fpx);
                    max_extras[idx] = fread(current_extras_array[idx], sizeof(msl_extra_info), onetimealloc, fpx);
                }
            } else {
                current_extras_chain[idx] = extras_start_chain[i][level];
                if (current_extras_chain[idx]) {
                    current_extras_array[idx] = (msl_extra_info *)current_extras_chain[idx]->events_array;
                    max_extras[idx] = (current_extras_chain[idx]->next == NULL) ? extras_index[i][level] : onetimealloc;
                } else {
                    max_extras[idx] = 0;
                }
            }
        }
        const int idx0 = i * levels;
        if (max_events[idx0] > 0) {
            if (!use_realtime_dump && (T_RECORD(current_array[idx0], 0)->tscs[0] == 0 || T_RECORD(current_array[idx0], 0)->func_id == 0)) {
                std::ostringstream err_txt;
                err_txt << "Internal event storage error (extra empty thread) " << i << "." << std::endl;
                throw std::runtime_error(err_txt.str());
            }
            timeline[t_timeline(T_RECORD(current_array[idx0], 0)->tscs[0], i)] = i;
        }
    }

    /* write one record of (tid, level) with the given ids; returns its number of children */
    auto emit_record = [&](int tid, int level, bool second_line) -> long long {
        const int idx = tid * levels + level;
        const long long rc = record_counter[idx];
        msl_event &rec = *T_RECORD(current_array[idx], rc);
        void **cur_addrs = current_addrs_array[idx];
#ifdef _HWCOUNTERS_ENABLED_
        long long *cur_hwc = current_hwc_array[idx];
#endif
#ifdef _MEMPROFILE_STORE_
        t_memory_event *cur_mems = current_mems_array[idx];
#endif
        const short func_base = mpi_func_ids_trans[rec.func_id];
        const long long children = rec.num_children;
        processed_events++;
        /* A record is two lines: the function-specific one (the function name, or its id, then its parameters) and,
           after it, the trace-specific one (the id path, thread, number of children, timestamps, addresses, counters).
           A sendrecv has a second function-specific line (its receive part) after the trace-specific one. */
        if (rec.func_id == CUDA_KERNEL_ID_THROUGH) { /* a GPU kernel is written with its own name, never as cuda_kernel's id */
            const char *(*kernel_name)(int) = t_shared.cuda_kernel_name; /* set by the CUDA class */
            t_gzprintf(fps_mpi, "%s", kernel_name ? kernel_name(rec.cuda.name_index) : "cuda_kernel");
        } else
        if (print_names) {
            t_gzprintf(fps_mpi, "%s", mpi_function_names[rec.func_id]);
        } else {
            t_gzprintf(fps_mpi, "%d", (int)func_base);
        }

            PEAT_Clock tsc_mpi_entry = rec.tscs[1];
            PEAT_Clock tsc_mpi_exit = rec.tscs[2];
            long long *ext_count = &extras_counter[idx];
            long long *max_ext_count = &max_extras[idx];
            int *ext_index = &extras_index[tid][level];
            msl_base_chain **cur_exts = &current_extras_chain[idx];
            msl_extra_info **cur_exts_array = &current_extras_array[idx];
            /* the parameters of an MPI record: the MPI layer reads them (t_mpi_iface.h), once */
            struct t_mpi_view mpi_view;
            bool mpi_view_read = false;
            auto mv = [&]() -> const struct t_mpi_view & {
                if (!mpi_view_read) {
                    memset(&mpi_view, 0, sizeof(mpi_view));
                    if (&t_mpi_layer != NULL)
                        t_mpi_layer.get_view(&rec, func_base, &mpi_view);
                    mpi_view_read = true;
                }
                return mpi_view;
            };
            /* communicator ids are ints; a few columns print them with %llx (as an int argument always arrived) */
            /***********************************************************************************************************************************************************************************************/

            if (func_base == MPI_PCONTROL_ID) {
                t_gzprintf(fps_mpi, ":%d", mv().ctl); // 4
            } // special case for pcontrol

            /***********************************************************************************************************************************************************************************************/

            if (func_base >= MPI_START_FILE_GROUP && func_base < MPI_END_FILE_GROUP) {
    #if 1
                t_gzprintf(fps_mpi, ":%llx:%llx:%llx:%lld:%lld",
                           mv().fh, // 4
                           get_global_comm_id(mv().comm,
                                              tsc_mpi_entry, 0), // 5
                           mv().request,         // 6
                           mv().offset,          // 7
                           mv().transfer_bytes   // 8
                );
    #endif
            }
            int stat_processed = 0;
            if (func_base >= MPI_START_BUFFERED_LOCAL_GROUP && func_base < MPI_END_BUFFERED_LOCAL_GROUP) {
                t_gzprintf(fps_mpi, ":%lld:%lld",
                           mv().count, // 4
                           mv().size   // 5
                );
    #ifdef _T_PER_INTERVAL_STAT_WRITE_
                int group = gt_func_stat.get_group(mv().size);
                int func_id_t = rec.func_id;
                gt_func_stat.stat_for_func[func_id_t].durations[group] += tsc_mpi_exit - tsc_mpi_entry;
                gt_func_stat.stat_for_func[func_id_t].occurences[group]++;
                gt_func_stat.stat_for_func[func_id_t].sizes[group] += mv().size;
                stat_processed = 1;
    #endif // _T_PER_INTERVAL_STAT_WRITE_
            }

    /***********************************************************************************************************************************************************************************************/
            if (func_base >= OMPT_START_GROUP && func_base < OMPT_END_GROUP) {
                t_gzprintf(fps_mpi, ":%d:%d:%lld:%lld",
                           rec.ompt.kind,         // 4
                           rec.ompt.endpoint,     // 5
                           rec.ompt.task_data,    // 6
                           rec.ompt.parallel_data // 7
                );
                PEAT_Addr addr = rec.ompt.pcode;
                if (addr_map.count(addr) > 0) {
                    t_gzprintf(fps_mpi, ":%d", addr_map.at(addr).id);
                } else {
                    t_address t_addr;
                    t_addr.id = global_id++;
                    // todo add line number
                    PEAT_Addr low, high, base;
                    t_addr.binary = get_binary_by_addr(addr, base, low, high);
                    //                       debug_printf("Rank: %d, addr %lld hits to %s(maps)\n",t_mpi_rank,addr,t_addr.binary.c_str());
                    t_gzprintf(fps_mpi, ":%d", t_addr.id);
                    binaries_map[t_addr.binary].addrs.push_back(addr);
                    binaries_map[t_addr.binary].base_addr = base;
                    binaries_map[t_addr.binary].load_addr = low;
                    binaries_map[t_addr.binary].end_addr = high;
                    addr_map[addr] = t_addr;
                }
            }
    /***********************************************************************************************************************************************************************************************/
    #ifdef _T_GPU_STAT_
            if (func_base >= CL_START_GROUP && func_base < CL_END_GROUP ||
                func_base >= ZE_START_GROUP && func_base < ZE_END_GROUP ||
                func_base >= ACC_START_GROUP && func_base < ACC_END_GROUP ||
                peat_is_cuda_func_id(func_base) ||
                func_base > LLAMA_START_GROUP && func_base < LLAMA_END_GROUP) { /* llama.cpp: argument values, GPU layout */
                if (!(func_base > LLAMA_START_GROUP && func_base < LLAMA_END_GROUP))
                    gpu_records_written = 1; /* the GPU statistics: not for the llama.cpp records */
                t_gzprintf(fps_mpi, ":%d:%d:%d",
                           rec.gpu.num_arguments,      //
                           rec.gpu.num_out_arguments,  //
                           rec.gpu.num_extra_arguments //
                );

                int in_args_num = rec.gpu.num_arguments > 0 ? rec.gpu.num_arguments : 1;
                int out_args_num = rec.gpu.num_out_arguments > 0 ? rec.gpu.num_out_arguments : 1;
                int extra_args_num = rec.gpu.num_extra_arguments > 0 ? rec.gpu.num_extra_arguments : 1;

                long long in_args[in_args_num], out_args[out_args_num], extra_args[extra_args_num];
                for (int j = 0; j < rec.gpu.num_arguments; j++, (*ext_count)++) { /* write input here */
                    if (*ext_count >= *max_ext_count && *max_ext_count > 0) {
                        if (use_realtime_dump) {
                            update_extras_pointers(tid, level, max_ext_count, cur_exts_array);
                        } else {
                            *cur_exts = (*cur_exts)->next;
                            *max_ext_count = ((*cur_exts)->next == NULL) ? *ext_index : onetimealloc;
                            *cur_exts_array = (msl_extra_info *)(*cur_exts)->events_array;
                        }
                        *ext_count = 0;
                    }
                    in_args[j] = (*cur_exts_array)[*ext_count].value;
                    t_gzprintf(fps_mpi, ":%llx", in_args[j]);
                }

                for (int j = 0; j < rec.gpu.num_out_arguments; j++, (*ext_count)++) { /* write output here */
                    if (*ext_count >= *max_ext_count && *max_ext_count > 0) {
                        if (use_realtime_dump) {
                            update_extras_pointers(tid, level, max_ext_count, cur_exts_array);
                        } else {
                            *cur_exts = (*cur_exts)->next;
                            *max_ext_count = ((*cur_exts)->next == NULL) ? *ext_index : onetimealloc;
                            *cur_exts_array = (msl_extra_info *)(*cur_exts)->events_array;
                        }
                        *ext_count = 0;
                    }
                    out_args[j] = (*cur_exts_array)[*ext_count].value;
                    t_gzprintf(fps_mpi, ":%llx", out_args[j]);
                }
                for (int j = 0; j < rec.gpu.num_extra_arguments; j++, (*ext_count)++) { /* write output here */
                    if (*ext_count >= *max_ext_count && *max_ext_count > 0) {
                        if (use_realtime_dump) {
                            update_extras_pointers(tid, level, max_ext_count, cur_exts_array);
                        } else {
                            *cur_exts = (*cur_exts)->next;
                            *max_ext_count = ((*cur_exts)->next == NULL) ? *ext_index : onetimealloc;
                            *cur_exts_array = (msl_extra_info *)(*cur_exts)->events_array;
                        }
                        *ext_count = 0;
                    }
                    extra_args[j] = (*cur_exts_array)[*ext_count].value;
                    t_gzprintf(fps_mpi, ":%llx", extra_args[j]);
                }

                short func_id = rec.func_id;
                PEAT_Message_Size size = 0;
                T_LOC from, to;
                void *ptr = NULL;
                void *src_ptr = NULL;
                void *dst_ptr = NULL;
                switch (func_id) {
                case ZECOMMANDQUEUESYNCHRONIZE_ID_THROUGH:
                    // TODO: parse handles to sort times out
                    gpu_syncs[func_id] += tsc_mpi_exit - tsc_mpi_entry;
                    break;
                case ZEEVENTHOSTSYNCHRONIZE_ID_THROUGH:
                    gpu_syncs[func_id] += tsc_mpi_exit - tsc_mpi_entry;
                    break;
                case ZEMEMALLOCDEVICE_ID_THROUGH:
                    ptr = (void *)out_args[0];
                    addr_location[ptr] = T_LOC_DEVICE;
                    break;
                case ZEMEMALLOCSHARED_ID_THROUGH:
                    ptr = (void *)out_args[0];
                    addr_location[ptr] = T_LOC_SHARED;
                    break;
                case ZEMEMALLOCHOST_ID_THROUGH:
                    ptr = (void *)out_args[0];
                    addr_location[ptr] = T_LOC_HOST;
                    break;
                case ZECOMMANDLISTAPPENDMEMORYCOPY_ID_THROUGH:
                    dst_ptr = (void *)in_args[1];
                    src_ptr = (void *)in_args[2];
                    if (addr_location.count(dst_ptr) == 1 && addr_location.count(src_ptr) == 1) {
                        size = in_args[3];
                        to = addr_location.at(dst_ptr);
                        from = addr_location.at(src_ptr);
                        T_Stat_Record sr(tsc_mpi_exit - tsc_mpi_entry, 1);
                        gpu_transfers[func_id][from][to][size] += sr;
                    } else {
                        debug_printf("Unknown Address %p or %p\n", dst_ptr, src_ptr);
                    }
                    break;
                case ZECOMMANDLISTAPPENDMEMORYFILL_ID_THROUGH:
                    ptr = (void *)in_args[1];
                    if (addr_location.count(ptr) == 1) {
                        size = in_args[4];
                        to = addr_location.at(ptr);
                        T_Stat_Record sr(tsc_mpi_exit - tsc_mpi_entry, 1);
                        gpu_fills[func_id][to][size] += sr;
                    } else {
                        debug_printf("Unknown Address %p\n", ptr);
                    }
                    break;
                    // TODO: Add handlers later
                case ZECOMMANDLISTAPPENDMEMORYCOPYREGION_ID_THROUGH:
                    break;
                case ZECOMMANDLISTAPPENDMEMORYCOPYFROMCONTEXT_ID_THROUGH:
                    break;
                case ZECOMMANDLISTAPPENDIMAGECOPY_ID_THROUGH:
                    break;
                case ZECOMMANDLISTAPPENDIMAGECOPYREGION_ID_THROUGH:
                    break;
                case ZECOMMANDLISTAPPENDIMAGECOPYTOMEMORY_ID_THROUGH:
                    break;
                case ZECOMMANDLISTAPPENDIMAGECOPYFROMMEMORY_ID_THROUGH:
                    break;
                case ZECOMMANDLISTAPPENDMEMORYPREFETCH_ID_THROUGH:
                    break;
                    // END OF TODO: Add handlers later
                case ZEMODULECREATE_ID_THROUGH:
                    gpu_executions[func_id] += tsc_mpi_exit - tsc_mpi_entry;
                    break;
                    // OpenCL: the parameters are the call arguments in order (queue first). Transfers and fills are told apart
                    // by the function, the size is an argument. Enqueue calls are asynchronous, so the duration is the
                    // submission (plus the transfer itself for blocking ones). SVM memory is shared with the host.
                case CLENQUEUEWRITEBUFFER_ID_THROUGH: // (queue, buffer, blocking, offset, size, ptr, ...)
                    if (in_args_num > 4) {
                        size = in_args[4];
                        T_Stat_Record sr(tsc_mpi_exit - tsc_mpi_entry, 1);
                        gpu_transfers[func_id][T_LOC_HOST][T_LOC_DEVICE][size] += sr;
                    }
                    break;
                case CLENQUEUEREADBUFFER_ID_THROUGH: // (queue, buffer, blocking, offset, size, ptr, ...)
                    if (in_args_num > 4) {
                        size = in_args[4];
                        T_Stat_Record sr(tsc_mpi_exit - tsc_mpi_entry, 1);
                        gpu_transfers[func_id][T_LOC_DEVICE][T_LOC_HOST][size] += sr;
                    }
                    break;
                case CLENQUEUECOPYBUFFER_ID_THROUGH: // (queue, src, dst, src_offset, dst_offset, size, ...)
                    if (in_args_num > 5) {
                        size = in_args[5];
                        T_Stat_Record sr(tsc_mpi_exit - tsc_mpi_entry, 1);
                        gpu_transfers[func_id][T_LOC_DEVICE][T_LOC_DEVICE][size] += sr;
                    }
                    break;
                case CLENQUEUESVMMEMCPY_ID_THROUGH: // (queue, blocking, dst, src, size, ...)
                    if (in_args_num > 4) {
                        size = in_args[4];
                        T_Stat_Record sr(tsc_mpi_exit - tsc_mpi_entry, 1);
                        gpu_transfers[func_id][T_LOC_SHARED][T_LOC_SHARED][size] += sr;
                    }
                    break;
                case CLENQUEUEFILLBUFFER_ID_THROUGH: // (queue, buffer, pattern, pattern_size, offset, size, ...)
                    if (in_args_num > 5) {
                        size = in_args[5];
                        T_Stat_Record sr(tsc_mpi_exit - tsc_mpi_entry, 1);
                        gpu_fills[func_id][T_LOC_DEVICE][size] += sr;
                    }
                    break;
                case CLENQUEUESVMMEMFILL_ID_THROUGH: // (queue, svm_ptr, pattern, pattern_size, size, ...)
                    if (in_args_num > 4) {
                        size = in_args[4];
                        T_Stat_Record sr(tsc_mpi_exit - tsc_mpi_entry, 1);
                        gpu_fills[func_id][T_LOC_SHARED][size] += sr;
                    }
                    break;
                case CLENQUEUENDRANGEKERNEL_ID_THROUGH:
                case CLENQUEUETASK_ID_THROUGH:
                case CLENQUEUENATIVEKERNEL_ID_THROUGH:
                case CLBUILDPROGRAM_ID_THROUGH: // like zeModuleCreate
                case CLCOMPILEPROGRAM_ID_THROUGH:
                case CLLINKPROGRAM_ID_THROUGH:
                    gpu_executions[func_id] += tsc_mpi_exit - tsc_mpi_entry;
                    break;
                case CLFINISH_ID_THROUGH:
                case CLWAITFOREVENTS_ID_THROUGH:
                    gpu_syncs[func_id] += tsc_mpi_exit - tsc_mpi_entry;
                    break;
                    // OpenACC: parameters are device type, parent construct, async queue, bytes, host ptr, device ptr, launch size
                case ACC_ENQUEUE_UPLOAD_ID_THROUGH: {
                    size = in_args[3];
                    T_Stat_Record sr(tsc_mpi_exit - tsc_mpi_entry, 1);
                    gpu_transfers[func_id][T_LOC_HOST][T_LOC_DEVICE][size] += sr;
                } break;
                case ACC_ENQUEUE_DOWNLOAD_ID_THROUGH: {
                    size = in_args[3];
                    T_Stat_Record sr(tsc_mpi_exit - tsc_mpi_entry, 1);
                    gpu_transfers[func_id][T_LOC_DEVICE][T_LOC_HOST][size] += sr;
                } break;
                case ACC_ENQUEUE_LAUNCH_ID_THROUGH:
                    gpu_executions[func_id] += tsc_mpi_exit - tsc_mpi_entry;
                    break;
                case ACC_WAIT_ID_THROUGH:
                    gpu_syncs[func_id] += tsc_mpi_exit - tsc_mpi_entry;
                    break;
                case ZECOMMANDQUEUEEXECUTECOMMANDLISTS_ID_THROUGH:
                    gpu_executions[func_id] += tsc_mpi_exit - tsc_mpi_entry;
                    break;
                default:
                    break;
                }

    #ifdef _T_PER_INTERVAL_STAT_WRITE_
                if (size > 0) {
                    int group = gt_func_stat.get_group(size);
                    int func_id_t = rec.func_id;
                    gt_func_stat.stat_for_func[func_id_t].durations[group] += tsc_mpi_exit - tsc_mpi_entry;
                    gt_func_stat.stat_for_func[func_id_t].occurences[group]++;
                    gt_func_stat.stat_for_func[func_id_t].sizes[group] += size;
                    stat_processed = 1;
                }
    #endif // _T_PER_INTERVAL_STAT_WRITE_
            }
    #endif
            /***********************************************************************************************************************************************************************************************/

            if (func_base >= MPI_START_COMM_COLLECTIVE_GROUP &&
                    func_base < MPI_END_COMM_COLLECTIVE_GROUP ||
                func_base == MPI_COMM_FREE_ID || func_base == MPID_COMM_FREE_ID || func_base == MPID_COMM_CREATE_ID) {
                int is_internal = (func_base == MPID_COMM_FREE_ID || func_base == MPID_COMM_CREATE_ID);
                t_gzprintf(fps_mpi, ":%llx:%llx:%llx:%llx",
                           get_global_comm_id(mv().comm, tsc_mpi_entry, is_internal),       // 4
                           get_global_comm_id(mv().newcomm, tsc_mpi_entry, is_internal),    // 5
                           get_global_comm_id(mv().remotecomm, tsc_mpi_entry, is_internal), // 6
                           mv().request                                                     // 7
                );
                req_comm[mv().request] = T_MPI_Comm(mv().newcomm, tsc_mpi_entry, 0); // save comm for later WAIT or TEST
            }

            /***********************************************************************************************************************************************************************************************/

            if (func_base >= MPI_P2P_TRANSFER_START && func_base < MPI_P2P_TRANSFER_END ||
                func_base >= MPI_P2P_PERSISTENT_INIT_START && func_base < MPI_P2P_PERSISTENT_INIT_END ||
                func_base >= MPI_PROBE_START && func_base < MPI_PROBE_END) {
                // peer and other   5   6   7  8  9 10
                t_gzprintf(fps_mpi, ":%llx:%d:%llx:%llx:%d:%lld",
                           get_global_comm_id(mv().comm,
                                              tsc_mpi_entry, 0),   // 4
                           get_real_rank(mv().comm,
                                         mv().peer,
                                         tsc_mpi_entry, 0),        // 5
                           mv().request,                           // 6
                           mv().message,                           // 7
                           mv().tag,                               // 8
                           mv().transfer_bytes                     // 9
                );
                if (func_base == MPI_PSEND_INIT_ID || func_base == MPI_PRECV_INIT_ID)
                    t_gzprintf(fps_mpi, ":%d", mv().partitions); // 10: partitions

    #ifdef _T_PER_INTERVAL_STAT_WRITE_
                int group = gt_func_stat.get_group(mv().transfer_bytes);
                int func_id_t = rec.func_id;
                gt_func_stat.stat_for_func[func_id_t].durations[group] += tsc_mpi_exit - tsc_mpi_entry;
                gt_func_stat.stat_for_func[func_id_t].occurences[group]++;
                gt_func_stat.stat_for_func[func_id_t].sizes[group] += mv().transfer_bytes;
                stat_processed = 1;
    #endif                                                                                                                                                                                                // _T_PER_INTERVAL_STAT_WRITE_
                req_comm[mv().request] = T_MPI_Comm(mv().comm, tsc_mpi_entry, 0); // save comm for later WAIT or TEST
            }

            /***********************************************************************************************************************************************************************************************/

            if (func_base >= MPI_P2P_COLL_TRANSFER_START && func_base < MPI_P2P_COLL_TRANSFER_END ||
                func_base >= MPI_P2P_COLL_PROBE_START && func_base < MPI_P2P_COLL_PROBE_END) {
                // peer and other   5   6   7  8  9 10
                // try to resolve ranks for collective transfers
                t_gzprintf(fps_mpi, ":%llx:%d:%llx:%llx:%d:%lld",
                           get_global_comm_id(mv().comm,
                                              tsc_mpi_entry, 1),   // 4
                           get_real_rank(mv().comm,
                                         mv().peer,
                                         tsc_mpi_entry, 1),        // 5
                           mv().request,                           // 6
                           mv().message,                           // 7
                           mv().tag,                               // 8
                           mv().transfer_bytes                     // 9
                );

    #ifdef _T_PER_INTERVAL_STAT_WRITE_
                int group = gt_func_stat.get_group(mv().transfer_bytes);
                int func_id_t = rec.func_id;
                gt_func_stat.stat_for_func[func_id_t].durations[group] += tsc_mpi_exit - tsc_mpi_entry;
                gt_func_stat.stat_for_func[func_id_t].occurences[group]++;
                gt_func_stat.stat_for_func[func_id_t].sizes[group] += mv().transfer_bytes;
                stat_processed = 1;
    #endif                                                                                                                                                                                                // _T_PER_INTERVAL_STAT_WRITE_
                req_comm[mv().request] = T_MPI_Comm(mv().comm, tsc_mpi_entry, 1); // save comm for later WAIT or TEST
            }

            if (func_base >= MPI_START_OSC_GROUP && func_base < MPI_END_OSC_GROUP) {
                // peer and other   5   6   7  8  9 10
                long long comm = mv().comm;
                if (comm == 0) {
                    comm = win_comm[mv().window];
                } else {
                    win_comm[mv().window] = comm;
                }
                t_gzprintf(fps_mpi, ":%llx:%d:%llx:%llx:%d:%lld",
                           get_global_comm_id(comm, tsc_mpi_entry, 0),  // 4
                           get_real_rank(comm,
                                         mv().peer,
                                         tsc_mpi_entry, 0),             // 5
                           mv().request,                                // 6
                           mv().window,                                 // 7
                           (int)mv().size,                              // 8 (the low half, as %d always printed it)
                           mv().transfer_bytes                          // 9
                );
    #ifdef _T_PER_INTERVAL_STAT_WRITE_
                int group = gt_func_stat.get_group(mv().transfer_bytes);
                int func_id_t = rec.func_id;
                gt_func_stat.stat_for_func[func_id_t].durations[group] += tsc_mpi_exit - tsc_mpi_entry;
                gt_func_stat.stat_for_func[func_id_t].occurences[group]++;
                gt_func_stat.stat_for_func[func_id_t].sizes[group] += mv().transfer_bytes;
                stat_processed = 1;
    #endif                                                                                                                                                                                                          // _T_PER_INTERVAL_STAT_WRITE_
                req_comm[mv().request] = T_MPI_Comm(mv().comm, tsc_mpi_entry, 0); // save comm for later WAIT or TEST
            }

            /***********************************************************************************************************************************************************************************************/

            if (func_base >= MPI_REQUEST_START && func_base < MPI_REQUEST_END ||
                func_base >= MPI_MISC_REQUEST_START && func_base < MPI_MISC_REQUEST_END ||
                func_base >= MPI_P2P_COLL_REQUEST_START && func_base < MPI_P2P_COLL_REQUEST_END) {
                // peer and other   5  6  7   8
                const int input_request_num = mv().input_request_num, triggered_request_num = mv().triggered_request_num;
                t_gzprintf(fps_mpi, ":%d:%d:%d:%llx",
                           input_request_num,     // 4
                           triggered_request_num, // 5
                           mv().flag,             // 6
                           mv().request_addr      // 7
                );
                long long input_requests[input_request_num > 0 ? input_request_num : 1];
                for (int j = 0; j < input_request_num; j++, (*ext_count)++) { /* write input requests here */
                    if (*ext_count >= *max_ext_count && *max_ext_count > 0) {
                        if (use_realtime_dump) {
                            update_extras_pointers(tid, level, max_ext_count, cur_exts_array);
                        } else {
                            *cur_exts = (*cur_exts)->next;
                            *max_ext_count = ((*cur_exts)->next == NULL) ? *ext_index : onetimealloc;
                            *cur_exts_array = (msl_extra_info *)(*cur_exts)->events_array;
                        }
                        *ext_count = 0;
                    }
                    // requests are recorded as 64 bits (an MPICH-family handle zero-extended, an Open MPI pointer)
                    input_requests[j] = t_mpi_layer.check_request((*cur_exts_array)[*ext_count].value);
                    if (input_requests[j] == 0) { // dummy request: 0, as its posting call records it
                        t_gzprintf(fps_mpi, ":0");
                    } else {
                        t_gzprintf(fps_mpi, ":%llx", (*cur_exts_array)[*ext_count].value);
                    }
                }

                if (mv().flag) {
                    int index;
                    for (int j = 0; j < triggered_request_num * 4; j++, (*ext_count)++) { /* write 4-tuples(index,tag,source,transferred_bytes) here */
                        if (*ext_count >= *max_ext_count && *max_ext_count > 0) {
                            if (use_realtime_dump) {
                                update_extras_pointers(tid, level, max_ext_count, cur_exts_array);
                            } else {
                                *cur_exts = (*cur_exts)->next;
                                *max_ext_count = ((*cur_exts)->next == NULL) ? *ext_index : onetimealloc;
                                *cur_exts_array = (msl_extra_info *)(*cur_exts)->events_array;
                            }
                            *ext_count = 0;
                        }
                        if (j % 4 == 0) { // index
                            index = (int)(*cur_exts_array)[*ext_count].value;
                        }
                        if (j % 4 == 2 && (index < 0 || index >= input_request_num)) { // source
                            debug_printf("Rank:%d  Index=%d is out of range (0...%d) \n", t_mpi_rank, index, input_request_num);
                        }

                        if (j % 4 == 2 && index >= 0 && index < input_request_num) { // source
                            t_gzprintf(fps_mpi, ":%d", get_real_rank(req_comm[input_requests[index]].comm, (*cur_exts_array)[*ext_count].value, req_comm[input_requests[index]].time, req_comm[input_requests[index]].is_internal));
                        } else {
                            t_gzprintf(fps_mpi, ":%lld", (*cur_exts_array)[*ext_count].value);
                        }
                    }
                }
                if (func_base == MPI_PREADY_ID || func_base == MPI_PREADY_RANGE_ID || func_base == MPI_PREADY_LIST_ID || func_base == MPI_PARRIVED_ID) {
                    for (int j = 0; j < 2; j++, (*ext_count)++) { /* the partitions named: count, first */
                        if (*ext_count >= *max_ext_count && *max_ext_count > 0) {
                            if (use_realtime_dump) {
                                update_extras_pointers(tid, level, max_ext_count, cur_exts_array);
                            } else {
                                *cur_exts = (*cur_exts)->next;
                                *max_ext_count = ((*cur_exts)->next == NULL) ? *ext_index : onetimealloc;
                                *cur_exts_array = (msl_extra_info *)(*cur_exts)->events_array;
                            }
                            *ext_count = 0;
                        }
                        t_gzprintf(fps_mpi, ":%lld", (*cur_exts_array)[*ext_count].value);
                    }
                }
            }

            /***********************************************************************************************************************************************************************************************/

            if (func_base >= MPI_START_GENERAL_COLLECTIVE_GROUP && func_base < MPI_END_GENERAL_COLLECTIVE_GROUP) {
                // collectives      5  6  7  8  9  10 11
                const int sr_bytes0 = mv().sr_bytes[0], sr_bytes1 = mv().sr_bytes[1];
                t_gzprintf(fps_mpi, ":%llx:%d:%llx:%d:%d",
                           get_global_comm_id(mv().comm,
                                              tsc_mpi_entry, 0),    // 4
                           get_real_rank(mv().comm,
                                         mv().root,
                                         tsc_mpi_entry, 0),         // 5
                           mv().request,                            // 6
                           sr_bytes0,                               // 7
                           sr_bytes1                                // 8
                );
                long long cumulative_size = 0;
                for (int j = 0; j < sr_bytes0; j++, (*ext_count)++) {
                    if (*ext_count >= *max_ext_count) {
                        if (use_realtime_dump && *max_ext_count > 0) {
                            update_extras_pointers(tid, level, max_ext_count, cur_exts_array);
                        } else {
                            *cur_exts = (*cur_exts)->next;
                            *max_ext_count = ((*cur_exts)->next == NULL) ? *ext_index : onetimealloc;
                            *cur_exts_array = (msl_extra_info *)(*cur_exts)->events_array;
                        }
                        *ext_count = 0;
                    }
                    t_gzprintf(fps_mpi, ":%lld", (*cur_exts_array)[*ext_count].value);
                    cumulative_size += (*cur_exts_array)[*ext_count].value;
                }
                for (int j = 0; j < sr_bytes1; j++, (*ext_count)++) {
                    if (*ext_count >= *max_ext_count) {
                        if (use_realtime_dump && *max_ext_count > 0) {
                            update_extras_pointers(tid, level, max_ext_count, cur_exts_array);
                        } else {
                            *cur_exts = (*cur_exts)->next;
                            *max_ext_count = ((*cur_exts)->next == NULL) ? *ext_index : onetimealloc;
                            *cur_exts_array = (msl_extra_info *)(*cur_exts)->events_array;
                        }
                        *ext_count = 0;
                    }
                    t_gzprintf(fps_mpi, ":%lld", (*cur_exts_array)[*ext_count].value);
                    cumulative_size += (*cur_exts_array)[*ext_count].value;
                }
    #ifdef _T_PER_INTERVAL_STAT_WRITE_
                int group = gt_func_stat.get_group(cumulative_size);
                int func_id_t = rec.func_id;
                gt_func_stat.stat_for_func[func_id_t].durations[group] += tsc_mpi_exit - tsc_mpi_entry;
                gt_func_stat.stat_for_func[func_id_t].occurences[group]++;
                gt_func_stat.stat_for_func[func_id_t].sizes[group] += cumulative_size;
                stat_processed = 1;
    #endif                                                                                                                                                                                                  // _T_PER_INTERVAL_STAT_WRITE_
                req_comm[mv().request] = T_MPI_Comm(mv().comm, tsc_mpi_entry, 0); // save comm for later WAIT or TEST
            }

    /***********************************************************************************************************************************************************************************************/
    #if 0
    #ifdef _T_PER_INTERVAL_STAT_WRITE_
                if(stat_processed != 1) {
                    int group=gt_func_stat.get_group(0);
                    int func_id_t=rec.func_id;
                    gt_func_stat.stat_for_func[func_id_t].durations[group]+=tsc_mpi_exit - tsc_mpi_entry;
                    gt_func_stat.stat_for_func[func_id_t].occurences[group]++;
                    gt_func_stat.stat_for_func[func_id_t].sizes[group]+=0;
                    stat_processed = 1;
                }
    #endif // _T_PER_INTERVAL_STAT_WRITE_
    #endif

        t_gzprintf(fps_mpi, "\n"); /* ends the function-specific line */
        /* the second record of a sendrecv repeats the trace-specific data of the first one: it is only the function-specific line */
        if (!second_line) {
            for (int k = 0; k < id_columns; k++) {
                t_gzprintf(fps_mpi, k == 0 ? "%lld" : ":%lld", ids[k]);
            }
            t_gzprintf(fps_mpi, ":%d:%lld", tid, children);
            if (max_thread_id < tid)
                max_thread_id = tid;
            PEAT_Clock l_tscs[4];
            //perform local conversion instead of doing it in 1000 other places
            l_tscs[0] = rec.tscs[0] - tsc_counter;
            l_tscs[1] = rec.tscs[1] - rec.tscs[0];
            l_tscs[2] = rec.tscs[3] - rec.tscs[2];
            l_tscs[3] = rec.tscs[3] - rec.tscs[0];
            tsc_counter = rec.tscs[0];
            t_gzprintf(fps_mpi, ":%lld:%lld:%lld:%lld", l_tscs[0], l_tscs[1], l_tscs[2], l_tscs[3]);

                for (int addr_ind = 0; addr_ind < num_addrs; addr_ind++) {
                    PEAT_Addr addr = cur_addrs[rc * num_addrs + addr_ind];
                    // debug_printf("Rank:%d  Addr(ind) = %lx(%d)\n",t_mpi_rank,addr,addr_ind);
                    if (addr_map.count(addr) > 0) {
                        t_gzprintf(fps_mpi, ":%d", addr_map.at(addr).id);
                    } else {
                        t_address t_addr;
                        t_addr.id = global_id++;
                        // todo add line number
                        PEAT_Addr low, high, base;
                        t_addr.binary = get_binary_by_addr(addr, base, low, high);
                        //                   debug_printf("Rank: %d, addr %lld hits to %s(maps)\n",t_mpi_rank,addr,t_addr.binary.c_str());
                        t_gzprintf(fps_mpi, ":%d", t_addr.id);
                        binaries_map[t_addr.binary].addrs.push_back(addr);
                        binaries_map[t_addr.binary].base_addr = base;
                        binaries_map[t_addr.binary].load_addr = low;
                        binaries_map[t_addr.binary].end_addr = high;
                        addr_map[addr] = t_addr;
                    }
                }

    #ifdef _HWCOUNTERS_ENABLED_
                for (int hwcs_ind = 0; hwcs_ind < num_hwcs * 2; hwcs_ind++) {
                    long long chwc = cur_hwc[rc * num_hwcs * 2 + hwcs_ind];
                    t_gzprintf(fps_mpi, ":%lld", chwc
    #if 1
                                                     - hwc_counter[tid * num_hwcs + hwcs_ind % num_hwcs]
    #endif
                    );
                    if (hwcs_ind < num_hwcs)
                        hwc_counter[tid * num_hwcs + hwcs_ind] = cur_hwc[rc * num_hwcs * 2 + hwcs_ind];
                }
    #endif
    #ifdef _MEMPROFILE_STORE_
                t_gzprintf(fps_mpi, ":%ld:%ld:%ld:%ld:%ld:%ld:%ld:%ld",
                         cur_mems[rc * 2].vm_size,
                         cur_mems[rc * 2].vm_RSS,
                         cur_mems[rc * 2].ru_maxrss,
                         cur_mems[rc * 2].mem_used_by_tractor,
                         cur_mems[rc * 2 + 1].vm_size,
                         cur_mems[rc * 2 + 1].vm_RSS,
                         cur_mems[rc * 2 + 1].ru_maxrss,
                         cur_mems[rc * 2 + 1].mem_used_by_tractor);
    #endif
                /* buffers of an MPI record (MPIBUFFERS, VIRT2PHYS builds of the MPI layer) */
                if (&t_mpi_layer != NULL) { /* empty for a record of another class */
                    for (int b = 0; b < mv().num_bufs; b++)
                        t_print_address(fps_mpi, mv().bufs[b], t_write_main_files);
                }
            t_gzprintf(fps_mpi, "\n"); /* ends the trace-specific line */
        }
        return children;
    };

    /* step the cursor of (tid, level) to the next record, loading the next block when needed */
    auto advance = [&](int tid, int level) -> void {
        const int idx = tid * levels + level;
        record_counter[idx]++;
        if (record_counter[idx] >= max_events[idx])
            load_block(tid, level, false);
    };
    auto has_record = [&](int tid, int level) -> bool {
        const int idx = tid * levels + level;
        return level < levels && max_events[idx] > 0 && record_counter[idx] < max_events[idx];
    };
    /* the second record of a sendrecv pair (zero mpi entry offset) follows the first one with the same ids */
    auto is_second_line = [&](int tid, int level, PEAT_Clock tsc_counter, short func_id) -> bool {
        const int idx = tid * levels + level;
        if (!has_record(tid, level))
            return false;
        const msl_event &next = *T_RECORD(current_array[idx], record_counter[idx]);
        return next.tscs[0] == tsc_counter && next.func_id == func_id ;
    };

    struct t_walk_frame {
        long long remaining; /* children of the record at this frame's level still to write */
        long long index;     /* index of the child being written */
    };
    while (!timeline.empty()) {
        std::map<t_timeline, int>::iterator timeline_it = timeline.begin();
        const int tid = timeline_it->second;
        timeline.erase(timeline_it);
        /* pre-order walk of the tree rooted at the head record of level 0 */
        std::vector<t_walk_frame> stack;
        int level = 0;
        for (int k = 0; k < id_columns; k++)
            ids[k] = -1;
        ids[0] = ++uniq_index; /* top-level records are numbered from 1 */
        bool walking = true;
        while (walking) {
            if (!has_record(tid, level)) {
                debug_printf("TID %d level %d: record missing while walking nested records.\n", tid, level);
                break;
            }
            const short func_id = T_RECORD(current_array[tid * levels + level], record_counter[tid * levels + level])->func_id;
            long long children = emit_record(tid, level, false);
            advance(tid, level);
            if (is_second_line(tid, level, tsc_counter, func_id)) {
                emit_record(tid, level, true);
                advance(tid, level);
            }
            if (children > 0 && level + 1 < levels) {
                t_walk_frame frame;
                frame.remaining = children;
                frame.index = 0;
                stack.push_back(frame);
                level++;
                ids[level] = 0;
                continue;
            }
            /* this record is done: account it in its parent's frame, climb while parents are complete */
            while (!stack.empty()) {
                t_walk_frame &frame = stack.back();
                frame.remaining--;
                if (frame.remaining > 0) {
                    frame.index++;
                    ids[level] = frame.index;
                    break;
                }
                stack.pop_back();
                ids[level] = -1;
                level--;
            }
            if (stack.empty())
                walking = false;
        }
        if (has_record(tid, 0)) {
            const int idx0 = tid * levels;
            timeline[t_timeline(T_RECORD(current_array[idx0], record_counter[idx0])->tscs[0], tid)] = tid;
        }
    }
    if (use_realtime_dump) {
        for (int i = 0; i < t_tid_counter; i++) {
            for (int level = 0; level < levels; level++) {
                const int idx = i * levels + level;
                if (current_array[idx])
                    t_free(current_array[idx], (onetimealloc + 1) * t_record_size);
                if (current_addrs_array[idx])
                    t_free(current_addrs_array[idx], (onetimealloc + 1) * sizeof(void *) * num_addrs);
#ifdef _HWCOUNTERS_ENABLED_
                if (current_hwc_array[idx])
                    t_free(current_hwc_array[idx], (onetimealloc + 1) * sizeof(long long) * num_hwcs * 2);
#endif
#ifdef _MEMPROFILE_STORE_
                if (current_mems_array[idx])
                    t_free(current_mems_array[idx], (onetimealloc + 1) * t_memory_event_size * 2);
#endif
                if (current_extras_array[idx])
                    t_free(current_extras_array[idx], (onetimealloc + 1) * sizeof(msl_extra_info));
            }
        }
    }

    ret.max_thread_id = max_thread_id;
    ret.processed_events = processed_events;
    ret.max_uniq_idx = uniq_index;
    ret.nesting_levels = id_columns;
    if (fps_mpi)
        gzclose(fps_mpi);

#if defined(_TRANSPORT_PROFILE_)
    if (t_write_main_files && t_collect_transport && t_mpi_rank >= 0)
        ret.max_transport_uniq_idx = t_transport_prof.write_transport_file(transport_filename, print_names);
#endif
    __DEBUG_EPILOG_TRACTOR_LAYER__
    return (ret);
}

#ifdef __BACK_TO_IT_LATER__
void tractor::calculate_us_sd_dev(user_region_store &user_region_store)
{
    // calculate mean for all regions
    for (std::map<user_address_key, user_region_statistic>::iterator it = user_region_store.regions.begin(); it != user_region_store.regions.end(); ++it) {
        user_region_statistic &stat = it->second;
        if (stat.should_not_be_used_in_statistic) {
            continue;
        }
        if (stat.num > 0) {
            stat.mean_clock = PEAT_Ratio(stat.sum_clock) / PEAT_Ratio(stat.num);
            stat.mean_instr = PEAT_Ratio(stat.sum_instr) / PEAT_Ratio(stat.num);
            stat.mean_cpi = stat.sum_cpi / PEAT_Ratio(stat.num);
            stat.elements.reserve(stat.num);
        }
    }
    // second iteration over all CPU events
    PEAT_Addr prev_addr = 0, prev_eaddr = 0;
    for (std::list<collector_cpu_event *>::const_iterator it = storage_events_cpu.begin(); it != storage_events_cpu.end(); ++it) {
        PEAT_Num max_position_in_chunk = 0;
        std::list<collector_cpu_event *>::const_iterator next_it = it;
        ++next_it;
        if (next_it == storage_events_cpu.end()) { // last chunk
            max_position_in_chunk = storage_events_mpi_pos + 1;
        } else { // no last chunk
            max_position_in_chunk = peat_memory_mpi_chunk_size;
        }
        collector_cpu_event *chunk = *it;
        for (PEAT_Num i = 0; i < max_position_in_chunk; ++i) {
            const collector_cpu_event &event_cpu = chunk[i];
            user_address_key addr(prev_addr, prev_eaddr, event_cpu.addr, event_cpu.eaddr);
            user_region_statistic &region_stat = user_region_store.regions[addr]; // don't want an exception here
            if (0 == region_stat.num) {                                         // unexpected new event
                COLLERR << "Collector::calculate_unbiased_sample_standard_deviation. Can't find address key " << addr << "\n";
                break; // something going wrong. Skip the chunk and write the trace as is
            }
            if (!region_stat.should_not_be_used_in_statistic) {
                region_stat.u_st_dev_clock += pow(PEAT_Ratio(event_cpu.cpu_clocks) - region_stat.mean_clock, 2);
                region_stat.u_st_dev_instr += pow(PEAT_Ratio(event_cpu.cpu_instructions) - region_stat.mean_instr, 2);
                PEAT_Ratio cpi = (0 == event_cpu.cpu_instructions) ? 0.0 : (PEAT_Ratio(event_cpu.cpu_clocks) / PEAT_Ratio(event_cpu.cpu_instructions));
                region_stat.u_st_dev_cpi += pow(cpi - region_stat.mean_cpi, 2);

                user_region_statistic::Elems region_elements;
                region_elements.clocks = event_cpu.cpu_clocks;
                region_elements.instr = event_cpu.cpu_instructions;
                region_elements.cpi = (0 == event_cpu.cpu_instructions) ? 0.0 : PEAT_Ratio(event_cpu.cpu_clocks) / PEAT_Ratio(event_cpu.cpu_instructions);
                region_stat.elements.push_back(region_elements);
            }
            prev_addr = event_cpu.addr;
            prev_eaddr = event_cpu.eaddr;
        }
    }
    // finalize u_st_dev
    for (std::map<user_address_key, user_region_statistic>::iterator it = user_region_store.regions.begin(); it != user_region_store.regions.end(); ++it) {
        user_region_statistic &stat = it->second;
        if (stat.num > 0 && !stat.should_not_be_used_in_statistic) {
            if (stat.u_st_dev_clock) {
                stat.u_st_dev_clock = sqrt(stat.u_st_dev_clock / (PEAT_Ratio(stat.num) - 1.5));
            }
            if (stat.u_st_dev_instr) {
                stat.u_st_dev_instr = sqrt(stat.u_st_dev_instr / (PEAT_Ratio(stat.num) - 1.5));
            }
            if (stat.u_st_dev_cpi) {
                stat.u_st_dev_cpi = sqrt(stat.u_st_dev_cpi / (PEAT_Ratio(stat.num) - 1.5));
            }
            // Approximation quality
            sort(stat.elements.begin(), stat.elements.end());

            PEAT_Num region_size = PEAT_Num(PEAT_Ratio(stat.elements.size()) * user_region_quality_range + 0.5);
            if (region_size > 0) {
                PEAT_Num first_idx = (stat.elements.size() - region_size) / 2;
                PEAT_Num last_idx = first_idx + region_size - 1;
                // size_t assert(first_idx >= 0);
                assert(last_idx < stat.elements.size());
                for (PEAT_Num i = first_idx; i <= last_idx; ++i) {
                    stat.sum_clock2 += stat.elements[i].clocks;
                    stat.sum_instr2 += stat.elements[i].instr;
                }
                stat.cpi2 = (0 == stat.sum_instr2) ? 0.0 : PEAT_Ratio(stat.sum_clock2) / PEAT_Ratio(stat.sum_instr2);
                if (region_size > 1) {
                    PEAT_Ratio square_sum = 0;
                    for (PEAT_Num i = first_idx; i <= last_idx; ++i) {
                        square_sum += pow(stat.elements[i].cpi - stat.cpi2, 2);
                    }
                    stat.u_st_dev_cpi2 = sqrt(square_sum / (PEAT_Ratio(region_size) - 1.5));
                }
            }
        }
    }
}
#endif

void tractor::write_stat_com_file(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
#ifdef _TRACTOR_COLLECT_STAT_
    gzprintf(fps_com, "%d:Function Statistics:\n", PEAT_RT_Remark);
    long long total = 0;
    SEPARATOR(2 + 34 + 19 + 36 + 38 + 4);
    gzprintf(fps_com, "%d:%34s|\t%19s|\t%37s|\t%23s  (%)|\n", PEAT_RT_Remark, "Function", "Occurences", "Duration(%par)(%mpi|omp|gpu)", "Tool Overhead");
    for (int f = MPI_MIN_FUNCID_THROUGH + 1; f < MPI_MAX_FUNCID_THROUGH; f++) {
        if (print_all + overall_entries[f] > 0) {
            double ratio = ((double)(overall_tool_overhead[f] * 100.0)) / ((double)(overall_durations[f]));
            total += overall_tool_overhead[f];
            double fratio = ((double)(overall_durations[f] * 100.0)) / ((double)(last_par_tsc - first_par_tsc));

            /* the second ratio: of the time of the function's class group (MPI, GPU), else of the OpenMP parallel regions */
            const char *group = t_shim_function_group(f);
            double fratio_base;
            if (group) {
                const long long group_time = t_shim_group_time(group);
                fratio_base = group_time > 0 ? ((double)(overall_durations[f] * 100.0)) / ((double)group_time) : 0.0;
            } else if (f == OMPT_PARALLEL_ID_THROUGH || (f >= LLAMA_START_GROUP_THROUGH && f <= LLAMA_END_GROUP_THROUGH)) {
                fratio_base = 0.0; /* llama.cpp stages are nested in each other: no common base to relate them to */
            } else {
                fratio_base = overall_durations[OMPT_PARALLEL_ID_THROUGH] > 0 ? ((double)(overall_durations[f] * 100.0)) / ((double)(overall_durations[OMPT_PARALLEL_ID_THROUGH]) * t_tid_counter) : 0.0;
            }
            gzprintf(fps_com, "%d:%34s|\t%19lld|\t%19lld(%06.2f%)(%06.2f%)|\t%18lld(%07.2f%)|\n", PEAT_RT_Remark, mpi_function_names[f], overall_entries[f], overall_durations[f], fratio, fratio_base, overall_tool_overhead[f], ratio);
        }
    }
    gzprintf(fps_com, "%d:%34s|\t%19s|\t%37s|\t%28lld|\n", PEAT_RT_Remark, "Total", " ", " ", total);
    SEPARATOR(2 + 34 + 19 + 36 + 38 + 4);
#endif

#if 1 // def _T_PER_INTERVAL_STAT_WRITE_
    SEPARATOR(38 * (gt_func_stat.bound_num - 1) + 33);
    gzprintf(fps_com, "%d:%34s|", PEAT_RT_Remark, "Function");
    for (int g = 0; g < gt_func_stat.bound_num - 1; g++) {
        char tmp[1024];
        sprintf(tmp, "%lld <= size < %lld", gt_func_stat.bounds[g], gt_func_stat.bounds[g + 1]);
        gzprintf(fps_com, "%37s|", tmp);
    }
    gzprintf(fps_com, "\n");

    SEPARATOR(38 * (gt_func_stat.bound_num - 1) + 35);

    for (int f = MPI_MIN_FUNCID_THROUGH + 1; f < MPI_MAX_FUNCID_THROUGH; f++) {
        if (print_all + overall_entries[f] > 0) {
            long long total_transfers = 0;
            for (int g = 0; g < gt_func_stat.bound_num - 1; g++) {
                total_transfers += gt_func_stat.stat_for_func[f].occurences[g];
            }
            if (print_all + total_transfers > 0) {
                gzprintf(fps_com, "%d:%34s|", PEAT_RT_Remark, mpi_function_names[f]);
                for (int g = 0; g < gt_func_stat.bound_num - 1; g++) {
                    double ratio = 100.0 * gt_func_stat.stat_for_func[f].durations[g] / ((double)(last_par_tsc - first_par_tsc));
                    char tmp[1024];
                    if (gt_func_stat.stat_for_func[f].occurences[g] > 0) {
                        sprintf(tmp, "%lld:%lld:%lld:%.2f",
                                (long long)gt_func_stat.stat_for_func[f].sizes[g] / gt_func_stat.stat_for_func[f].occurences[g],
                                gt_func_stat.stat_for_func[f].occurences[g],
                                (long long)gt_func_stat.stat_for_func[f].durations[g] / gt_func_stat.stat_for_func[f].occurences[g], ratio);
                        gzprintf(fps_com, "%37s|", tmp);
                    } else {
                        // print zeros
                        sprintf(tmp, "%lld:%lld:%lld:%.2f",
                                (long long)gt_func_stat.stat_for_func[f].sizes[g],
                                gt_func_stat.stat_for_func[f].occurences[g],
                                (long long)gt_func_stat.stat_for_func[f].durations[g], ratio);
                        gzprintf(fps_com, "%37s|", tmp);
                    }
                }
                gzprintf(fps_com, "\n");
            }
        }
    }
    SEPARATOR(38 * (gt_func_stat.bound_num - 1) + 35);
#ifdef _T_GPU_STAT_
    if (gpu_records_written) /* GPU records come from the shims (OpenCL, Level Zero, OpenACC, CUDA) only */
        print_gpu_stat();
#endif
    __DEBUG_EPILOG_TRACTOR_LAYER__

#endif // _T_PER_INTERVAL_STAT_WRITE_
}

void tractor::write_com_file(const num_processed_events &num_of_events, /*user_region_store &user_region_store,*/ const PEAT_Clock time_symbols_search)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    int print_all = 0; // todo change accordingly
    fps_com = gzopen(com_filename, gz_mode);
    if (fps_com == NULL) {
        return;
    }
    PEAT_Clock com_write_len = rdtsca();
    long core_id = get_core_id(); // get proc id for further writing to com file

    gzprintf(fps_com, "%d:---=== PEAT TRACTOR V%d.%d. Build Date %s(%s) by %s. ===---\n", PEAT_RT_Remark, _TRACTOR_MAJOR_VERSION_, _TRACTOR_MINOR_VERSION_, _TRACTOR_BUILD_DATE_, __DATE__, t_compiler_id());
    gzprintf(fps_com, "%d:Modules: %s\n", PEAT_RT_Remark, t_build_modules().c_str());
    gzprintf(fps_com, "%d:Application begins. Max Threads %d. Return Level %u.\n", PEAT_RT_Remark, t_max_threads, max_ret_level);
    if (&t_mpi_layer != NULL)
        t_mpi_layer.write_layout(fps_com, PEAT_RT_Remark, t_record_size, (int)sizeof(msl_event::transport));
    else
        gzprintf(fps_com, "%d:msl_event=%d : transport=%d\n", PEAT_RT_Remark, t_record_size, (int)sizeof(msl_event::transport));

    gzprintf(fps_com, "%d:These functions handled even outside pcontrols:\n", PEAT_RT_Remark);
    for (int i = 0; i < MPI_MAX_FUNCID_THROUGH; i++) {
        if (counting_permission_pcontrol[i] > 0) {
            gzprintf(fps_com, "%d:%s\n", PEAT_RT_Remark, mpi_function_names[i]);
        }
    }
    gzprintf(fps_com, "%d:end.\n", PEAT_RT_Remark);

    // Frame table currently has 1 record
    PEAT_Clock app_start = 0, app_end = 0, app_start_parallel = 0, app_end_parallel = 0, overall_tool_overhead = 0, overall_MPI = 0;
    get_rank_time(&app_start, &app_start_parallel, &app_end_parallel, &app_end, &overall_tool_overhead, &overall_MPI);

#ifdef USE_NANO_TIMER
    PEAT_Clock timer_base = t_nano_init;
#else
    PEAT_Clock timer_base = t_tsc_init;
#endif
    /* 5: the reading of the node's clock at zero of the rank's time stamps; the PTP daemon records readings of the clock */
    gzprintf(fps_com, "%d:%lld:%lld:%lld:%lld:%lld\n", PEAT_RT_App_Start_Stop_Info, app_start, app_end, app_end - app_start, t_tsc_init, timer_base);
    gzprintf(fps_com, "%d:%lld:%lld:%lld:%lld\n", PEAT_RT_MPM_Rank_Time_Stamp, app_start, app_start_parallel, app_end_parallel, app_end);
    gzprintf(fps_com, "%d:%d:%lld:%lld\n", PEAT_RT_CPU_Freq, 0, proc_freq[0], proc_freq[1]);
    write_machine_info(fps_com);
    gzprintf(fps_com, "%d:%lld:%lld:%lld:%d:%lld\n", PEAT_RT_Number_Of_Events, num_of_events.processed_events, num_of_events.max_uniq_idx, num_of_events.max_thread_id, num_of_events.nesting_levels, num_of_events.max_transport_uniq_idx); /* 4: id columns (nesting levels), 5: transport-API events */
    gzprintf(fps_com, "%d:%d\n", PEAT_RT_HWLOC_Proc_Record, core_id);
    if (node_topology.length() > 0)
        gzprintf(fps_com, "%d%s\n", PEAT_RT_HWLOC_Node_Record, node_topology.c_str());

    // gzprintf(fps_com, "%d:%lld:%lld:%lld:%lld:%lld:%d:%d\n", peat_rt_collector_frame_info, 0,0,num_of_events,app_start_parallel,app_end_parallel,0,0);
    // frame0.offset, frame0.idx_start, frame0.idx_stop, frame0.tsc_start, frame0.tsc_stop, frame0.size_tsc_block, frame0.size_hw_block);

    print_function_report(PEAT_RT_MPI_Functions, app_start, app_end, overall_tool_overhead, overall_MPI);
    print_modules(PEAT_RT_Modules_Files_Definition);
    print_address_map(PEAT_RT_User_Addresses);
    gzprintf(fps_com, "%d:Overall intrusion into application rank(%%):%f\n", PEAT_RT_Remark, 100 * PEAT_Ratio(overall_tool_overhead) / PEAT_Ratio(app_end - app_start));
#ifdef __BACK_TO_IT_LATER__
    print_addr_report(PEAT_RT_User_Addresses, user_region_store);
    print_user_regions_report(PEAT_RT_User_Regions, user_region_store);
#endif
#ifdef PEAT_KEEPVA
    print_virtual_addresses_report(PEAT_RT_VAPA_Translation);
#endif
    if (t_mpi_rank >= 0)
        t_mpi_layer.write_comms_report(fps_com, PEAT_RT_Local_Communicators_Report);
#ifdef _MEM_HOOKS_
    mprof.print_memory_profile_report(fps_com, PEAT_RT_Memory_Profile_Report, PEAT_RT_Memory_Profile_Report_Total);
#endif

    if (&t_mpi_layer != NULL)
        t_mpi_layer.write_predefined(fps_com, PEAT_RT_MPI_Predefined);
    write_stat_com_file();
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

#define PRINT_PARAMETERS(width, string) int(width + strlen(string)) / 2, string, int(width - strlen(string)) / 2, ""
#define SEPARATOR2(outfile, width)              \
    gzprintf(outfile, "%02d:", PEAT_RT_Remark); \
    for (int i = 0; i < width; ++i) {           \
        gzprintf(outfile, "%c", '-');           \
    }                                           \
    gzprintf(outfile, "\n")

void tractor::print_address_map(const PEAT_Record_Type line_prefix)
{
    for (std::map<PEAT_Addr, t_address>::const_iterator addr_it = addr_map.begin(); addr_it != addr_map.end(); ++addr_it) {
        const t_address &t_addr = addr_it->second;
        const PEAT_Addr addr = addr_it->first;
        gzprintf(fps_com, "%d:%ld:%llx:%s:%s:%s:%ld\n", line_prefix, t_addr.id, addr, t_addr.binary.c_str(), t_addr.func_name.c_str(), t_addr.source_name.c_str(), t_addr.line_number);
    }
}

void tractor::print_function_report(const PEAT_Record_Type line_prefix, const PEAT_Clock app_start, const PEAT_Clock app_end, const PEAT_Clock overall_tool_overhead, const PEAT_Clock overall_MPI)
{
}
void tractor::print_modules(const PEAT_Record_Type line_prefix)
{
    int index = 0;
    for (std::map<std::string, t_bin>::iterator it = binaries_map.begin(); it != binaries_map.end(); ++it, index++) {
        PEAT_Addr low = it->second.load_addr, high = it->second.end_addr, base = it->second.base_addr;
        gzprintf(fps_com, "%d:%d:%s:%llx:%llx:%llx\n", line_prefix, index, it->first.c_str(), base, low, high);
    }
}

void tractor::write_app_file(t_nodes_info *ninfo)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    if (0 >= t_mpi_rank) {
        fps_app = gzopen(app_filename, gz_mode);
        if (fps_app == NULL) {
            std::ostringstream err_txt;
            err_txt << "Can't open MPM file\n";
            throw std::runtime_error(err_txt.str());
        }
        // print main IDs table start
        for (PEAT_Signed_Num it = 0; it <= PEAT_RT_End_Of_Definitions; ++it) {
            const char *name = print_record_type((PEAT_Record_Type)it);
            if (name) {
                gzprintf(fps_app, "%d:%d:%s\n", PEAT_RT_Definitions, it, name);
            }
        }
        gzprintf(fps_app, "%d:%d\n", PEAT_RT_Frame_Marker, TMPIfunc_id_Size); // Need ID that is not overlapped by func_id in *.rnk to get "frame handling" in trace file
        // print main IDs table stop
#ifdef _HWCOUNTERS_ENABLED_
        int __num_hwcs = hwc.get_num_counters();
#else
        int __num_hwcs = 0;
#endif

        gzprintf(fps_app, "%d:%d:%d", PEAT_RT_Var_Block_Info, num_addrs, __num_hwcs);
        for (int i = 0; i < num_addrs; i++) {
            gzprintf(fps_app, ":%d", ret_levels[i]);
        }
        gzprintf(fps_app, "\n");

        for (int i = 0; i < MPI_MAX_FUNCID_THROUGH; ++i) {
            gzprintf(fps_app, "%d:%d:%s\n", PEAT_RT_MPI_Function_Name_ID, mpi_func_ids_trans[i], mpi_function_names[i]);
        }
        if (t_mpi_rank >= 0)
            t_mpi_layer.write_global_comms_report(fps_app, PEAT_RT_Global_Communicators_Report);

        if (ninfo) {

            gzprintf(fps_app, "%d:%d", PEAT_RT_MPM_Master_Ranks, ninfo->nodes_num); // node_count field is not used in Estimator
            for (int i = 0; i < ninfo->nodes_num; ++i) {
                debug_printf("%d:%d", ninfo->nodes_num, ninfo->nodes[i].mpi_ranks[0]);
                // fflush(stdout);
                gzprintf(fps_app, ":%d", ninfo->nodes[i].mpi_ranks[0]);
            }
            gzprintf(fps_app, "\n");
            for (int i = 0; i < ninfo->nodes_num; ++i) {
                gzprintf(fps_app, "%d:%d:%d:%lld:%lld:%lld:%s\n", PEAT_RT_MPM_Nodes_Freq, i, ninfo->nodes[i].mpi_ranks[0], ninfo->nodes[i].proc_freq[0], ninfo->nodes[i].proc_freq[1], ninfo->nodes[i].init_delay, ninfo->nodes[i].hostname);
            }
            gzprintf(fps_app, "%d:%d", PEAT_RT_Sync_Point, size_cw);
            for (int i = 0; i < size_cw; ++i) {
                gzprintf(fps_app, ":%lld", start_sync[i]);
            }
            gzprintf(fps_app, "\n");
            gzprintf(fps_app, "%d:%d", PEAT_RT_Sync_Point, size_cw);
            for (int i = 0; i < size_cw; ++i) {
                gzprintf(fps_app, ":%lld", stop_sync[i]);
            }
            gzprintf(fps_app, "\n");

            const int field_len = 6;
            const int name_len = 16;
            const int separator_length = 2 * name_len + 2 + 3 * field_len + 3;
            SEPARATOR2(fps_app, separator_length);
            gzprintf(fps_app, "%02d", PEAT_RT_Remark);
            gzprintf(fps_app, ":%*s%*s", PRINT_PARAMETERS(name_len, "Host"));
            gzprintf(fps_app, ":%*s%*s", PRINT_PARAMETERS(name_len, "Frequency "));
            gzprintf(fps_app, ":%*s%*s", PRINT_PARAMETERS(field_len, "PPN "));
            gzprintf(fps_app, ":%*s%*s", PRINT_PARAMETERS(field_len, "id"));
            gzprintf(fps_app, ":%*s%*s", PRINT_PARAMETERS(field_len, "Ranks "));
            gzprintf(fps_app, "\n");
            SEPARATOR2(fps_app, separator_length);
            for (int i = 0, masters = 0; i < ninfo->nodes_num; ++i) { // print node information only from master rank
                gzprintf(fps_app, "%d", PEAT_RT_MPM_Ranks_And_PPN);
                gzprintf(fps_app, ":%*s", name_len, ninfo->nodes[i].hostname);
                gzprintf(fps_app, ":%*lld", name_len, ninfo->nodes[i].cpu_proc_freq[0]);
                gzprintf(fps_app, ":%*d", field_len, ninfo->nodes[i].mpi_rank_num);
                gzprintf(fps_app, ":%*d", field_len, masters);
                char delim = ':';
                for (int j = 0; j < ninfo->nodes[i].mpi_rank_num; ++j) {
                    gzprintf(fps_app, "%c%d", delim, ninfo->nodes[i].mpi_ranks[j]);
                    if (':' == delim) {
                        delim = ',';
                    }
                }
                gzprintf(fps_app, "\n");
                ++masters;
            }
            SEPARATOR2(fps_app, separator_length);

            gzprintf(fps_app, "%d:%d", PEAT_RT_MPM_All_Ranks_Exec_Time, ninfo->nodes_num);
            for (int i = 0; i < ninfo->nodes_num; ++i) { // all ranks information
                gzprintf(fps_app, ":%lld:%lld:%lld", ninfo->nodes[i].t_time[0], ninfo->nodes[i].t_time[1], ninfo->nodes[i].t_time[2]);
            }
            gzprintf(fps_app, "\n");
        } else {
            gzprintf(fps_app, "\nNo nodes information available\n");
        }
        if (fps_app)
            gzclose(fps_app);
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::pc_change_state(int ctl)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    if (pcontrol) {
        if (ctl == 0 || ctl > PEAT_MAX_PC_LEVEL || ctl < -PEAT_MAX_PC_LEVEL) {
            static bool reported = false;
            if (!reported && t_mpi_rank <= 0)
                fprintf(stderr, "MPI_Pcontrol(%d) is ignored, and so are all the levels out of 1..%d (MPI_Pcontrol(-x) closes level x).\n", ctl, PEAT_MAX_PC_LEVEL);
            reported = true;
        } else if (pc_levels.empty() || pc_levels.count(abs(ctl)) == 1) {
            overall_permit += ctl;
            counting_permit = overall_permit > 0;
            debug_printf("Rank %d: Counting Permit...%d\n", t_mpi_rank, counting_permit);
        }
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::dump_extras(pid_t tid, int level, msl_base_chain **chain)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    FILE **fps_ext = &fps_extras[fp_index(tid, level)];
    if (*fps_ext == NULL) {
        char temp_filename[MAX_PATH];
        sprintf(temp_filename, "%s.%d.%d.mexts.tmp", tmp_template, tid, level);
        *fps_ext = fopen(temp_filename, "w+b");
        if (*fps_ext)
            debug_printf("File %s opened..\n", temp_filename);
    }
    if (*fps_ext) {
        fwrite((*chain)->events_array, (*chain)->events_size, (*chain)->num_events, *fps_ext);
        debug_printf("Dumping %d extras.\n", (*chain)->num_events);
        destroy_shift_start(chain);
    }
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

void tractor::dump_events(pid_t tid, int level, msl_adv_chain **chain)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    FILE **fp = &fps_events[fp_index(tid, level)];
    if (*fp == NULL) {
        char temp_filename[MAX_PATH];
        sprintf(temp_filename, "%s.%d.%d.mevts.tmp", tmp_template, tid, level);
        *fp = fopen(temp_filename, "w+b");
        if (*fp)
            debug_printf("File %s opened..\n", temp_filename);
    }
    if (*fp) {
        fwrite(&(*chain)->num_events, 4, 1, *fp);
        fwrite((*chain)->events_array, (*chain)->events_size, (*chain)->num_events, *fp);
        fwrite((*chain)->addr_array, (*chain)->addr_size, (*chain)->num_events, *fp);
#ifdef _HWCOUNTERS_ENABLED_
        fwrite((*chain)->hwc_array, (*chain)->hwc_size, (*chain)->num_events, *fp);
#endif
#ifdef _MEMPROFILE_STORE_
        fwrite((*chain)->mem_array, (*chain)->mem_size, (*chain)->num_events, *fp);
#endif
        debug_printf("Dumping %d events.\n", (*chain)->num_events);
        destroy_shift_start((msl_base_chain **)chain);
    }

    __DEBUG_EPILOG_TRACTOR_LAYER__
}

int tractor::t_check_chain(pid_t tid, int level)
{
    check_chain(tid, level);
#if defined(_TRANSPORT_PROFILE_)
    if (t_collect_transport) {
        t_transport_prof.check_chain(tid, 0);
    }
#endif
    return 0;
}

#ifdef _TRACTOR_DIAG_
tractor_debug::tractor_debug(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    char dbg_filename[MAX_PATH];
    char *t_mpi_rank_temp = t_rank_from_env();
    if (t_mpi_rank_temp != NULL) {
        char *stat_dir = __msl_getenv("PEAT_TRACTOR_DIR");
        if (stat_dir == NULL)
            stat_dir = ".";
        char *stat_template = __msl_getenv("PEAT_TRACTOR_FILE");
        if (stat_template == NULL)
            stat_template = "tractor_t";
        sprintf(dbg_filename, "%s/%s.dbg.%s", stat_dir, stat_template, t_mpi_rank_temp);
        debug_fp = fopen(dbg_filename, "w+t");
    }
    t_info = new tractor;
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

#include <execinfo.h>

#define BT_BUF_SIZE 100

tractor_debug::~tractor_debug(void)
{
    __DEBUG_PROLOG_TRACTOR_LAYER__
    /*
        int nptrs;
        void *buffer[BT_BUF_SIZE];
        char **strings;

        nptrs = backtrace(buffer, BT_BUF_SIZE);
        debug_printf("backtrace() returned %d addresses\n", nptrs);

        strings = backtrace_symbols(buffer, nptrs);
        if (strings == NULL) {
            debug_printf("backtrace_symbols failed\n");
            exit(0);
        }
        for (int j = 0; j < nptrs; j++) {
            debug_printf("%s\n", strings[j]);
        }
        free(strings);
    */
    delete t_info;
    t_info = NULL;
    {
        if (debug_fp)
            fclose(debug_fp);
        debug_fp = NULL;
    }
    debug_printf("debug_fp=%p\n", debug_fp);
    __DEBUG_EPILOG_TRACTOR_LAYER__
}

tractor_debug t_info_debug;
#else
tractor t_info;
#endif
/* What the shims use of the core (t_shim_state.h). A constant initialization: valid as soon as this library is loaded,
   before the constructor of t_info has run. */
static int t_shim_get_tid(void)
{
    return gt_info(get_tid());
}
static int t_shim_new_tid(void)
{
    return gt_info(new_tid());
}
#ifdef _TRANSPORT_PROFILE_
static void t_shim_transport_allocate_event(int tid, msl_event **event, short func_id)
{
    gt_info(t_transport_prof).allocate_event(tid, event, func_id);
}
static int t_shim_transport_reuse_event(int tid, msl_event **event, short func_id)
{
    return gt_info(t_transport_prof).reuse_event(tid, event, func_id);
}
#endif
static int t_shim_current_level(int tid)
{
    return gt_info(current_level(tid));
}
static int t_shim_write_record(int tid, int level, long long value)
{
    return gt_info(write_record(tid, level, value));
}
static int t_shim_write_records(int tid, int level, const long long *values, int num)
{
    return gt_info(write_records(tid, level, values, num));
}
static void t_shim_allocate_event(int tid, int level, int permit, msl_event **event, void ***addrs)
{
    msl_extras_counters counters;
    /* an event class (OMPT, OpenACC, OpenCL, Level Zero, ...) took a record: tractor::end() writes the trace of a
       non-MPI process. Test first, so the hot path does not write to a shared cache line */
    if (!__atomic_load_n(&t_class_records, __ATOMIC_RELAXED))
        __atomic_store_n(&t_class_records, 1, __ATOMIC_RELAXED);
    gt_info(allocate_event(tid, level, 0, permit, event, &counters));
    *addrs = counters.addrs;
}

/* the MPI layer's records: with the counter samples */
static void t_shim_allocate_record(int tid, int level, int skip_dump, int permit, msl_event **event, msl_extras_counters *counters)
{
    gt_info(allocate_event(tid, level, skip_dump, permit, event, counters));
}
static int t_shim_reuse_record(int tid, int level, msl_event **event, msl_extras_counters *counters, short func_id)
{
    return gt_info(reuse_event(tid, level, event, counters, func_id));
}
static int t_shim_discard_record(int tid, int level, msl_event **event, long long children_base)
{
    return gt_info(discard_event(tid, level, event, children_base));
}
static void t_shim_uncount_record(int tid, int level, const msl_event *event)
{
    gt_info(uncount_event(tid, level, event));
}
static msl_event *t_shim_last_record(int tid, int level)
{
    return gt_info(last_returned_event)[tid][level];
}

/* counter samples: num_hwcs hardware counters, then a t_memory_event (t_shared.counters_size bytes) */
static int t_shim_counters_size(void)
{
    int size = 0;
#ifdef _HWCOUNTERS_ENABLED_
    size += gt_info(num_hwcs) * (int)sizeof(long long);
#endif
#ifdef _MEMPROFILE_STORE_
    size += (int)sizeof(t_memory_event);
#endif
    return size;
}
static void t_shim_counters_read(void *sample)
{
    char *p = (char *)sample;
#ifdef _HWCOUNTERS_ENABLED_
    gt_info(hwc).get_all_counters((long long *)p);
    p += gt_info(num_hwcs) * sizeof(long long);
#endif
#ifdef _MEMPROFILE_STORE_
    gt_info(mprof).get_mem_status((t_memory_event *)p);
#endif
}
static void t_shim_counters_entry(msl_extras_counters *counters)
{
#ifdef _HWCOUNTERS_ENABLED_
    gt_info(hwc).get_all_counters(&counters->hwcs[0]);
#endif
#ifdef _MEMPROFILE_STORE_
    gt_info(mprof).get_mem_status(&counters->mems[0]);
#endif
}
static void t_shim_counters_store(msl_extras_counters *counters, const void *sample)
{
    const char *p = (const char *)sample;
#ifdef _HWCOUNTERS_ENABLED_
    const int num_hwcs = gt_info(num_hwcs);
    if (p) {
        memcpy(counters->hwcs, p, num_hwcs * sizeof(long long));
        p += num_hwcs * sizeof(long long);
    }
    gt_info(hwc).get_all_counters(&counters->hwcs[num_hwcs]);
#endif
#ifdef _MEMPROFILE_STORE_
    if (p)
        counters->mems[0] = *(const t_memory_event *)p;
    gt_info(mprof).get_mem_status(&counters->mems[1]);
#endif
}
static void t_shim_counters_copy(msl_extras_counters *dst, const msl_extras_counters *src)
{
#ifdef _HWCOUNTERS_ENABLED_
    memcpy(dst->hwcs, src->hwcs, gt_info(num_hwcs) * sizeof(long long) * 2);
#endif
#ifdef _MEMPROFILE_STORE_
    memcpy(dst->mems, src->mems, sizeof(t_memory_event) * 2);
#endif
}

/* the core's part of MPI_Init, MPI_Finalize, MPI_Abort, MPI_Pcontrol */
static void t_shim_pre_mpi_init(void) { gt_info(pre_mpi_init()); }
static void t_shim_post_mpi_init(void) { gt_info(post_mpi_init()); }
static void t_shim_post_ptpd_init(void) { gt_info(post_ptpd_init()); }
static void t_shim_pre_finalize(int abort) { gt_info(pre_finalize(abort)); }
static void t_shim_finalize(void) { gt_info(finalize()); }
static void t_shim_abort(void) { gt_info(abort()); }
static void t_shim_pc_change_state(int ctl) { gt_info(pc_change_state(ctl)); }
#ifdef _TRACTOR_VIRT2PHYS_
static void t_shim_virt2phys(msl_event *event) { gt_info(translate_virt2phys(event)); }
#endif
#ifdef _TRACTOR_USE_PTPD_
static void t_shim_ptpd_init(void) { gt_info(ptpd_init()); }
static void t_shim_ptpd_finalize(void) { gt_info(ptpd_finalize()); }
#else
static void t_shim_ptpd_init(void) {}
static void t_shim_ptpd_finalize(void) {}
#endif

/* the event classes set up so far (t_shim_state::register_class) */
#define T_SHIM_MAX_CLASSES 16
static const struct t_shim_class *t_shim_classes[T_SHIM_MAX_CLASSES];
static int t_shim_num_classes = 0;
static int t_shim_classes_ready = 0; /* t_shim_init_classes() ran: a class registered later is initialized at once */
/* static initialization: usable before any constructor has run (a shim registers from its own constructor) */
static pthread_mutex_t t_shim_classes_lock = PTHREAD_MUTEX_INITIALIZER;
static void t_shim_lock(void)
{
    pthread_mutex_lock(&t_shim_classes_lock);
}
static void t_shim_unlock(void)
{
    pthread_mutex_unlock(&t_shim_classes_lock);
}
/* the stack unwinding of a class: PEAT_TRACTOR_FULL_<unwind_key>_UNWIND, else its default (t_shim_class::full_unwind) */
static void t_shim_class_unwind(const struct t_shim_class *cls)
{
    if (!cls->full_unwind)
        return;
    *cls->full_unwind = cls->unwind_default;
    if (!cls->unwind_key)
        return;
    char name[128];
    snprintf(name, sizeof(name), "PEAT_TRACTOR_FULL_%s_UNWIND", cls->unwind_key);
    const char *value = getenv(name);
    if (value)
        *cls->full_unwind = atoi(value);
}
static int t_shim_register_class(const struct t_shim_class *cls)
{
    t_shim_class_unwind(cls); /* before its first record: the class may record as soon as it is registered */
    t_shim_lock();
    int ok = 1;
    const int n = t_shim_num_classes;
    for (int i = 0; i < n && ok; i++)
        if (strcmp(t_shim_classes[i]->name, cls->name) == 0)
            ok = 0; /* the same class from another library (two copies of the same shim) */
    if (ok && n >= T_SHIM_MAX_CLASSES) {
        fprintf(stderr, "tractor: too many event classes, %s is not registered\n", cls->name);
        ok = 0;
    }
    if (ok) {
        t_shim_classes[n] = cls;
        __atomic_store_n(&t_shim_num_classes, n + 1, __ATOMIC_RELEASE); /* readers see complete entries only */
    }
    const int init_now = ok && t_shim_classes_ready;
    t_shim_unlock();
    if (!ok)
        fprintf(stderr, "tractor: %s is set up by another library already (the shim preloaded twice?), this copy stays inert\n", cls->name);
    if (init_now && cls->init) /* the core was set up before this library was loaded or registered */
        cls->init();
    return ok;
}
static void t_shim_init_classes(void)
{
    t_shim_lock();
    t_shim_classes_ready = 1;
    const int n = t_shim_num_classes;
    t_shim_unlock();
    for (int i = 0; i < n; i++) /* the entries do not change once registered */
        if (t_shim_classes[i]->init)
            t_shim_classes[i]->init();
}
static void t_shim_finalize_classes(void)
{
    const int n = __atomic_load_n(&t_shim_num_classes, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (t_shim_classes[i]->finalize)
            t_shim_classes[i]->finalize();
}
static void t_shim_class_names(std::ostringstream &m)
{
    const int n = __atomic_load_n(&t_shim_num_classes, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) {
        const char *name = t_shim_classes[i]->info ? t_shim_classes[i]->info() : t_shim_classes[i]->name;
        if (name[0])
            m << " " << name;
    }
}
static const char *t_shim_time_group_of(const struct t_shim_class *cls)
{
    return cls->time_group ? cls->time_group : cls->name;
}
static long long t_shim_group_time(const char *group)
{
    long long sum = 0;
    const int n = __atomic_load_n(&t_shim_num_classes, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (t_shim_classes[i]->time && strcmp(t_shim_time_group_of(t_shim_classes[i]), group) == 0)
            sum += *t_shim_classes[i]->time;
    return sum;
}
/* NULL: f is no function of a class with a time */
static const char *t_shim_function_group(int f)
{
    const int n = __atomic_load_n(&t_shim_num_classes, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) {
        const struct t_shim_class *cls = t_shim_classes[i];
        if (cls->time && cls->first_id <= f && f <= cls->last_id)
            return t_shim_time_group_of(cls);
    }
    return NULL;
}
/* one line per group, in the order the first class of each group was registered (MPI has a line of its own, with
   another base of the percentage); parallel: the time the percentage is of */
static void t_shim_write_group_times(gzFile out, double parallel)
{
    const int n = __atomic_load_n(&t_shim_num_classes, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) {
        if (!t_shim_classes[i]->time)
            continue;
        const char *group = t_shim_time_group_of(t_shim_classes[i]);
        if (strcmp(group, T_MPI_TIME_GROUP) == 0)
            continue;
        int seen = 0;
        for (int j = 0; j < i && !seen; j++)
            seen = t_shim_classes[j]->time && strcmp(t_shim_time_group_of(t_shim_classes[j]), group) == 0;
        if (seen)
            continue;
        const long long time = t_shim_group_time(group);
        gzprintf(out, "%d:%s Time: %lld(%.2lf%).\n", PEAT_RT_Remark, group, time, ((double)(time * 100.0)) / parallel);
    }
}

static int t_shim_enter_call(int tid)
{
    return gt_info(enter_call(tid));
}
static void t_shim_leave_call(int tid)
{
    gt_info(leave_call(tid));
}
static long long t_shim_child_base(int tid, int level)
{
    return gt_info(child_base(tid, level));
}
static void t_shim_check_chain(int tid, int level)
{
    gt_info(t_check_chain(tid, level));
}

/* copies what the shims read of the core; called with the object itself, t_info may not be reachable yet (DIAG) */
static void t_shim_sync(const tractor *t)
{
    t_shared.t_max_threads = t->t_max_threads;
    t_shared.t_max_nesting_levels = t->t_max_nesting_levels;
    t_shared.max_ret_level = t->max_ret_level;
    t_shared.ret_levels = t->ret_levels;
    t_shared.num_addrs = t->num_addrs;
    t_shared.lowval = t->lowval;
    t_shared.highval = t->highval;
    t_shared.binval = t->binval;
    t_shared.lowfort = t->lowfort;
    t_shared.highfort = t->highfort;
    t_shared.compress_events = t->compress_events;
    t_shared.use_realtime_dump = t->use_realtime_dump;
    t_shared.abort_sleep = t->abort_sleep;
    t_shared.counters_size = t_shim_counters_size();
    __atomic_store_n(&t_shared.tractor_initialized, t->tractor_initialized, __ATOMIC_RELEASE); /* last */
}

struct t_shim_state t_shared = {
    (int)sizeof(t_shim_state),
    /* values of the core: set by t_shim_sync, except the timer */
    0, /* tractor_initialized */
    T_SHIM_TIMER,
    0, /* t_max_threads, t_max_nesting_levels */
    0,
    0, /* max_ret_level, ret_levels, num_addrs */
    NULL,
    0,
    NULL, /* lowval, highval, binval, lowfort, highfort */
    NULL,
    NULL,
    NULL,
    NULL,
    0,   /* counters_size */
    0,   /* compress_events */
    0,   /* use_realtime_dump */
    300, /* abort_sleep */
    0,   /* t_permit_collect_transport: set once transport collection is set up (PEAT_TRACTOR_COLLECT_TRANSPORT) */
    /* event classes */
    t_shim_register_class,
    NULL, /* cuda_kernel_name: set by the CUDA class */
    /* records of the event classes */
    t_shim_get_tid,
    t_shim_new_tid,
    t_shim_current_level,
    t_shim_allocate_event,
    t_shim_write_record,
    t_shim_write_records,
    t_shim_enter_call,
    t_shim_leave_call,
    t_shim_child_base,
    t_shim_check_chain,
    /* transport records */
#ifdef _TRANSPORT_PROFILE_
    t_shim_transport_allocate_event,
    t_shim_transport_reuse_event,
#else
    NULL, /* a core without transport support: the shims stay inert */
    NULL,
#endif
    /* MPI records */
    t_shim_allocate_record,
    t_shim_reuse_record,
    t_shim_discard_record,
    t_shim_uncount_record,
    t_shim_last_record,
    t_shim_counters_read,
    t_shim_counters_entry,
    t_shim_counters_store,
    t_shim_counters_copy,
#ifdef _TRACTOR_VIRT2PHYS_
    t_shim_virt2phys,
#else
    NULL,
#endif
    /* MPI life cycle */
    t_shim_pre_mpi_init,
    t_shim_post_mpi_init,
    t_shim_ptpd_init,
    t_shim_post_ptpd_init,
    t_shim_pre_finalize,
    t_shim_ptpd_finalize,
    t_shim_finalize,
    t_shim_abort,
    t_shim_pc_change_state,
    /* the core's globals */
    &counting_permit,
    counting_permission,
    counting_permission_pcontrol,
    fullstack_permission,
#ifdef _TRACTOR_COLLECT_STAT_
    overall_durations,
    overall_entries,
    overall_tool_overhead,
#else
    NULL,
    NULL,
    NULL,
#endif
    &global_tool_overhead,
    &bytes_allocated,
    &t_mpi_rank,
    &t_nano_init,
    &default_timer,
    &tractor_finished,
    mpi_function_names,
};
extern "C" int t_addr_in_fortran_lib(const void *addr)
{
    for (int i = 0; i < gt_info(num_fort_ranges); ++i) {
        if (addr > gt_info(lowfort_r)[i] && addr < gt_info(highfort_r)[i])
            return 1;
    }
    return 0;
}

#if defined(__CPLUSPLUS__) || defined(__cplusplus)
}
#endif
