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

#ifndef __T_MPIDEF_H__
#define __T_MPIDEF_H__

#include <mpi.h>

#if defined(__CPLUSPLUS__) || defined(__cplusplus)
extern "C" {
#endif

#ifdef _STATUS_LO_HI_
#define MPI_STATUS_GET_COUNT_P(x) ((long long)((((long long)(((unsigned int)x->count_hi_and_cancelled) >> 1)) << BITS_IN_INT) + (unsigned int)x->count_lo))
#define MPI_STATUS_GET_COUNT_R(x) ((long long)((((long long)(((unsigned int)x.count_hi_and_cancelled) >> 1)) << BITS_IN_INT) + (unsigned int)x.count_lo))
#define MPI_STATUS_CANCELLED_P(x) (((x)->count_hi_and_cancelled & 1) != 0)
/* an MPICH-family request is an int handle: recorded zero-extended to 64 bits, like an Open MPI request (a pointer),
   so every request is read back the same way */
static int __msl_record_request(const int tid, const int level, const MPI_Request value) { return (gt_info(write_record(tid, level, (long long)(unsigned int)value))); }
static int __msl_record_requests(const int tid, const int level, const MPI_Request *values, const int num)
{
    for (int i = 0; i < num; i++) {
        __msl_record_request(tid, level, values[i]);
    }
    return 0;
}
#else
#ifdef OPEN_MPI
#define MPI_STATUS_GET_COUNT_P(x) (((long long)(x)->_ucount))
#define MPI_STATUS_GET_COUNT_R(x) (((long long)(x)._ucount))
#define MPI_STATUS_CANCELLED_P(x) ((x)->_cancelled != 0)
static int __msl_record_request(const int tid, const int level, const MPI_Request value) { return (gt_info(write_record(tid, level, (long long)value))); }
static int __msl_record_requests(const int tid, const int level, const MPI_Request *values, const int num) { return (gt_info(write_records(tid, level, (long long *)values, num))); }
#else
#define MPI_STATUS_GET_COUNT_P(x) (((long long)(x)->count))
#define MPI_STATUS_GET_COUNT_R(x) (((long long)(x).count))
#define MPI_STATUS_CANCELLED_P(x) ((x)->cancelled != 0)
/* an MPICH-family request is an int handle: recorded zero-extended to 64 bits, like an Open MPI request (a pointer),
   so every request is read back the same way */
static int __msl_record_request(const int tid, const int level, const MPI_Request value) { return (gt_info(write_record(tid, level, (long long)(unsigned int)value))); }
static int __msl_record_requests(const int tid, const int level, const MPI_Request *values, const int num)
{
    for (int i = 0; i < num; i++) {
        __msl_record_request(tid, level, values[i]);
    }
    return 0;
}
#endif
#endif

#ifdef _TRACTOR_PASSTHROUGH_
#define ptractor_status status
#endif

#define get_rank_from_comm(x, y) (y)
#define mpi_internal_get_rank_from_comm(x, y) (y)
#define mpi_internal_get_rank_from_comm_v(x, y) (y)

// #define get_rank_from_req_mpi_internal(x,y) (y)
/* The size a completed request gets in the trace. Whether MPI_Cancel has worked is known only from the status of the completion. */
static inline long long completed_bytes(const MPI_Status *status) { return MPI_STATUS_CANCELLED_P(status) ? PEAT_SIZE_CANCELLED : MPI_STATUS_GET_COUNT_P(status); }

/* The status of a null or inactive request: both fields set by MPI. Before a single-status wait/test the tag gets
   ~MPI_ANY_TAG (never MPI_ANY_TAG), which MPI leaves for a completed send: its source and tag are undefined. */
#define is_empty(status) (status->MPI_TAG == MPI_ANY_TAG && status->MPI_SOURCE == MPI_ANY_SOURCE && !MPI_STATUS_CANCELLED_P(status))

inline int is_all_empty(int inum, MPI_Status *status)
{
    for (int i = 0; i < inum; i++) {
        if (status[i].MPI_TAG != MPI_ANY_TAG || status[i].MPI_SOURCE != MPI_ANY_SOURCE || MPI_STATUS_CANCELLED_P(&status[i]))
            return 0;
    }
    return 1;
}
#define __msl_dup_requests(out, in, num) memcpy(out, in, num * sizeof(MPI_Request))

int T_Type_size(MPI_Datatype datatype, MPI_Aint *size)
{
    debug_printf("T_Type_size called with %x %p\n", (int)(intptr_t)datatype,size);

    if (datatype == MPI_DATATYPE_NULL)
        return 0;
    return PMPI_Type_size(datatype, (int *) size);
}

/* Number of entries in the per-peer arrays (counts, displacements, types) of a
   collective. Used by the generated collective wrappers instead of a plain
   PMPI_Comm_size, because the array length is not the communicator size for
   every collective:
   - neighbourhood collectives (MPI_Neighbor_*): send arrays have one entry per
     outgoing neighbour, receive arrays one per incoming neighbour. Cartesian:
     2*ndims each (MPI_PROC_NULL neighbours at non-periodic edges keep their
     slot), graph: MPI_Graph_neighbors_count for both, distributed graph:
     MPI_Dist_graph_neighbors_count in/out degree. Same as MPICH's
     MPIR_Topo_canon_nhb_count.
   - other collectives on an inter-communicator: the arrays describe the remote
     group, so both sizes are MPI_Comm_remote_size.
   - MPI_Reduce_scatter's recvcounts describes the local group even on an
     inter-communicator (T_COMM_SIZE_LOCAL).
   - everything else: MPI_Comm_size. */
enum t_comm_size_kind {
    T_COMM_SIZE_PEERS = 0,     /* per-rank arrays: local size, remote size on an inter-communicator */
    T_COMM_SIZE_NEIGHBORS = 1, /* neighbourhood collective: out-degree (send), in-degree (recv) */
    T_COMM_SIZE_LOCAL = 2      /* per-rank arrays that always cover the local group */
};

static inline void determine_comm_size(MPI_Comm comm, int kind, int *send_size, int *recv_size)
{
    int flag = 0;

    if (kind == T_COMM_SIZE_NEIGHBORS) {
        int topo = MPI_UNDEFINED, ndims = 0, rank = 0, weighted = 0;
        PMPI_Topo_test(comm, &topo);
        switch (topo) {
        case MPI_CART:
            PMPI_Cartdim_get(comm, &ndims);
            *send_size = *recv_size = 2 * ndims;
            return;
        case MPI_GRAPH:
            PMPI_Comm_rank(comm, &rank);
            PMPI_Graph_neighbors_count(comm, rank, recv_size);
            *send_size = *recv_size;
            return;
        case MPI_DIST_GRAPH:
            PMPI_Dist_graph_neighbors_count(comm, recv_size, send_size, &weighted);
            return;
        default: /* no topology: the MPI call itself is erroneous, record nothing */
            debug_printf("determine_comm_size: neighbourhood collective on a communicator without topology (%x)\n", (int)(intptr_t)comm);
            *send_size = *recv_size = 0;
            return;
        }
    }
    if (kind == T_COMM_SIZE_PEERS) {
        PMPI_Comm_test_inter(comm, &flag);
        if (flag) {
            PMPI_Comm_remote_size(comm, send_size);
            *recv_size = *send_size;
            return;
        }
    }
    PMPI_Comm_size(comm, send_size);
    *recv_size = *send_size;
}

#ifdef _PARSE_MPI_INTERNAL_

#ifdef _OPENMPI_
/* an MPI_Comm of Open MPI is a pointer to its communicator, so the communicator-internal hooks
   (mpi_internal_comm_create/free) share their MPID_Comm * signature with the mpich branch */
typedef struct ompi_communicator_t MPID_Comm;
#else
struct MPID_Comm;
#endif
struct MPID_Request;
/* stub for openmpi */
#ifdef _OPENMPI_
int mpi_internal_get_comms(int inum, MPI_Request *requests_in, MPI_Comm *comms_out);
MPI_Comm mpi_internal_get_comm(MPI_Request request);
/* incorporated to source tree via the openmpi patch provided in PEAT (mirrors the mpich branch below):
   maps OpenMPI's shared inline-completion sentinel (ompi_request_empty) to MPI_REQUEST_NULL, since matching
   by request value can't tell apart multiple calls that all share that one address - see coll_base_p2p.h. */
MPI_Request mpi_internal_get_request(MPI_Request request);
int mpi_internal_get_requests(int inum, MPI_Request *requests_in, MPI_Request *requests_out);
MPI_Request __msl_get_drequest(MPI_Request request) {return mpi_internal_get_request(request);};
MPI_Comm mpi_internal_get_comm_handle_from_comm(MPI_Comm comm) {return comm;};

static MPI_Request __msl_record_drequest(const int tid, const int level, MPI_Request request)
{
    __msl_write_record(tid, level, (const long long)request);
    return (request);
}

static int __msl_record_drequests(const int tid, const int level, MPI_Request *requests, const int num)
{
    return (__msl_write_records(tid, level, (const long long *)requests, num));
}

#else // for mpich based mpi there is internal function incorporated to source tree via patch provided in PEAT
int mpi_internal_get_comms(int inum, MPID_Request **requests_in, MPID_Comm **comms_out);
MPID_Comm *mpi_internal_get_comm(MPID_Request *request);
int mpi_internal_get_requests(int inum, const MPID_Request **requests_in, MPI_Request *requests_out);
MPI_Request mpi_internal_get_request(const MPID_Request *request);
MPI_Comm mpi_internal_get_comm_handle_from_comm(MPID_Comm *comm);
static MPI_Request __msl_get_drequest(const MPID_Request *value)
{
    MPI_Request mpi_req = mpi_internal_get_request(value);
    return (mpi_req);
}

static MPI_Request __msl_record_drequest(const int tid, const int level, const MPID_Request *value)
{
    MPI_Request mpi_req = mpi_internal_get_request(value);
    __msl_record_request(tid, level, mpi_req);
    return (mpi_req);
}

static int __msl_record_drequests(const int tid, const int level, const MPID_Request **values, const int num)
{
    MPI_Request local_reqs[num];
    mpi_internal_get_requests(num, values, local_reqs);
    return (__msl_record_requests(tid, level, local_reqs, num));
}

static void __msl_cvt_drequests(MPI_Request *out, const MPID_Request **values, const int num)
{
    mpi_internal_get_requests(num, values, out);
}

#endif


#ifndef _OPENMPI_ // MPICH (based) specifics

void PT_MPID_Request_release(MPID_Request *request);
int PT_MPID_Request_complete(MPID_Request *request);

void T_MPID_Request_release(MPID_Request *request)
{
    __DEBUG_PROLOG_MPI_LAYER__
#ifndef _TRACTOR_PASSTHROUGH_
    int rv, i, temp_index = 0;
    int level = -1;
    long long children_base = 0;
    long long tsc_entry, tsc_exit, tsc_mpi_entry, tsc_mpi_exit, local_tool_overhead;
    int tid, flag = 0;
    msl_extras_counters counters;
    msl_mpi_event *event;
    bool l_skip_parse = mpi_skip_parse;
    MPI_Status status;
    MPI_Request mpi_req;

    if (__builtin_expect((counting_permission[MPID_REQUEST_RELEASE_ID_THROUGH] > 0 && !l_skip_parse), 1)) {
        tsc_entry = peat_get_time();
#ifndef USE_NANO_TIMER
        tsc_entry = (rdtsca() + tsc_entry * 3) / 4;
#endif
        tid = __msl_get_tid();
        level = __msl_enter_call(tid);
        children_base = __msl_child_base(tid, level);
        __msl_allocate_event(tid, level, 1, T_PERMIT(MPID_REQUEST_RELEASE_ID_THROUGH), &event, &counters);
        mpi_req = __msl_record_drequest(tid, level, (const MPID_Request *)request);
        if (mpi_req != 0) PMPI_Request_get_status(mpi_req, &flag, &status);
T_COUNTERS_ENTRY_TO(counters);
        tsc_mpi_entry = peat_get_time();
    } // if(__builtin_expect((counting_permission[MPID_REQUEST_RELEASE_ID_THROUGH]>0 && !l_skip_parse),1))
#else
    int rv;

#endif
#ifdef _TRACTOR_PCALL_
    PT_MPID_Request_release(request);
#endif
#ifndef _TRACTOR_PASSTHROUGH_
    if (level >= 0)
        __msl_leave_call(tid);
    if (__builtin_expect((counting_permission[MPID_REQUEST_RELEASE_ID_THROUGH] > 0 && !l_skip_parse), 1)) {
        tsc_mpi_exit = peat_get_time();
        mpi_internal_stack_unwind(gt_info(max_ret_level), counters.addrs, gt_info(ret_levels));
        event->func_id = MPID_REQUEST_RELEASE_ID_THROUGH;
        event->num_children += (short)(__msl_child_base(tid, level) - children_base);
        event->requests.input_request_num = 1;
        event->requests.request_addr = (PEAT_Addr)request;

        event->tscs[0] = tsc_entry;
        event->tscs[1] = tsc_mpi_entry;
T_COUNTERS_EXIT_TO(counters);

        event->requests.flag = flag;
        if (event->requests.flag) { 
            event->requests.triggered_request_num=1;
            long long TSC[4];
            TSC[0]=0;
            TSC[1]=status.MPI_TAG;
            TSC[2]=get_rank_from_comm(local_comm,status.MPI_SOURCE);
            TSC[3]=completed_bytes(&status);
           __msl_write_records(tid,level,TSC,4);
        }

        event->tscs[2] = tsc_mpi_exit;
#ifdef _TRACTOR_COLLECT_STAT_
        overall_durations[MPID_REQUEST_RELEASE_ID_THROUGH] += tsc_mpi_exit - tsc_mpi_entry;
        overall_entries[MPID_REQUEST_RELEASE_ID_THROUGH]++;
        T_PREFETCH_COUNTER(overall_tool_overhead[MPID_REQUEST_RELEASE_ID_THROUGH]);
#endif
        T_PREFETCH_COUNTER(global_tool_overhead);
        global_mpi_time += tsc_mpi_exit - tsc_mpi_entry;
        tsc_exit = peat_get_time();
        event->tscs[3] = tsc_exit;
        __msl_check_chain(tid, level);
        local_tool_overhead = tsc_mpi_entry - tsc_entry + tsc_exit - tsc_mpi_exit;
        global_tool_overhead += local_tool_overhead;
#ifdef _TRACTOR_COLLECT_STAT_
        overall_tool_overhead[MPID_REQUEST_RELEASE_ID_THROUGH] += local_tool_overhead;
#endif
    } // if(__builtin_expect((counting_permission[MPID_REQUEST_RELEASE_ID_THROUGH]>0 && !l_skip_parse),1))
#endif

    __DEBUG_EPILOG_MPI_LAYER__
    return;
}
#endif

#ifdef _IMPI_ // Intel MPI: its own MPI-internal helpers, _MPICH_ is not defined for it
int PMPIC_Send(const void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int tag, MPID_Comm *comm, int *errflag);
int PMPIC_Recv(void *buf, MPI_Aint count, MPI_Datatype datatype, int source, int tag, MPID_Comm *comm, MPI_Status *status, int *errflag);
int PMPIC_Ssend(const void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int tag, MPID_Comm *comm, int *errflag);
int PMPIC_Sendrecv(const void *sendbuf, MPI_Aint sendcount, MPI_Datatype sendtype, int dest, int sendtag, void *recvbuf, MPI_Aint recvcount, MPI_Datatype recvtype, int source, int recvtag, MPID_Comm *comm, MPI_Status *status, int *errflag);
int PMPIC_Sendrecv_replace(void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int sendtag, int source, int recvtag, MPID_Comm *comm, MPI_Status *status, int *errflag);
int PMPIC_Isend(const void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int tag, MPID_Comm *comm, MPID_Request **request, int *errflag);
int PMPIC_Irecv(void *buf, MPI_Aint count, MPI_Datatype datatype, int source, int tag, MPID_Comm *comm, MPID_Request **request);

int PMPIC_Probe(int source, int tag, MPI_Comm comm, MPI_Status *status); /* takes the MPI_Comm handle in every MPICH/MVAPICH, unlike the other MPIC_* helpers */
int PMPIC_Wait(MPID_Request *request_ptr);
int PMPIC_Waitall(int numreq, MPID_Request *requests[], MPI_Status statuses[], int *errflag);
#endif

#ifdef _MPICH_

#if (_MPICH_==3) // mpich3, mvapich2
int PMPIC_Send(const void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int tag, MPID_Comm *comm, int *errflag);
int PMPIC_Recv(void *buf, MPI_Aint count, MPI_Datatype datatype, int source, int tag, MPID_Comm *comm, MPI_Status *status, int *errflag);
int PMPIC_Ssend(const void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int tag, MPID_Comm *comm, int *errflag);
int PMPIC_Sendrecv(const void *sendbuf, MPI_Aint sendcount, MPI_Datatype sendtype, int dest, int sendtag, void *recvbuf, MPI_Aint recvcount, MPI_Datatype recvtype, int source, int recvtag, MPID_Comm *comm, MPI_Status *status, int *errflag);
int PMPIC_Sendrecv_replace(void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int sendtag, int source, int recvtag, MPID_Comm *comm, MPI_Status *status, int *errflag);
int PMPIC_Isend(const void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int tag, MPID_Comm *comm, MPID_Request **request, int *errflag);
int PMPIC_Irecv(void *buf, MPI_Aint count, MPI_Datatype datatype, int source, int tag, MPID_Comm *comm, MPID_Request **request);

int PMPIC_Probe(int source, int tag, MPI_Comm comm, MPI_Status *status); /* takes the MPI_Comm handle in every MPICH/MVAPICH, unlike the other MPIC_* helpers */
int PMPIC_Wait(MPID_Request *request_ptr, int *errflag);
int PMPIC_Waitall(int numreq, MPID_Request *requests[], MPI_Status statuses[], int *errflag);
int PMPIC_Waitany(int numreq, MPID_Request *requests[], int *index, MPI_Status *status, int *errflag);
#endif
#if (_MPICH_>=4)  //Intel mpich4, mvapich4, mpich5 
/* -- Begin Profiling Symbol Block for routine MPI_Allreduce */
int PMPIC_Send(const void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int tag, MPID_Comm *comm, int errflag);
int PMPIC_Recv(void *buf, MPI_Aint count, MPI_Datatype datatype, int source, int tag, MPID_Comm *comm, MPI_Status *status);
int PMPIC_Sendrecv(const void *sendbuf, MPI_Aint sendcount, MPI_Datatype sendtype, int dest, int sendtag, void *recvbuf, MPI_Aint recvcount, MPI_Datatype recvtype, int source, int recvtag, MPID_Comm *comm, MPI_Status *status, int errflag);
int PMPIC_Sendrecv_replace(void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int sendtag, int source, int recvtag, MPID_Comm *comm, MPI_Status *status, int errflag);
int PMPIC_Isend(const void *buf, MPI_Aint count, MPI_Datatype datatype, int dest, int tag, MPID_Comm *comm, MPID_Request **request, int errflag);
int PMPIC_Irecv(void *buf, MPI_Aint count, MPI_Datatype datatype, int source, int tag, MPID_Comm *comm, MPID_Request **request);

int PMPIC_Probe(int source, int tag, MPI_Comm comm, MPI_Status *status); /* takes the MPI_Comm handle in every MPICH/MVAPICH, unlike the other MPIC_* helpers */
int PMPIC_Wait(MPID_Request *request_ptr);
int PMPIC_Waitall(int numreq, MPID_Request *requests[], MPI_Status *statuses);
int PMPIC_Waitany(int numreq, MPID_Request *requests[], int *index, MPI_Status *status);
#endif
#endif
#endif


#ifdef _OPENMPI_
#if (_OPENMPI_==5)  
int Pompi_coll_p2p_send(const void *buf, size_t count, MPI_Datatype datatype, int dst, int tag, int mode, MPI_Comm comm);
int Pompi_coll_p2p_recv(void *buf, size_t count, MPI_Datatype datatype, int src, int tag, MPI_Comm comm, MPI_Status *status);
int Pompi_coll_p2p_isend(const void *buf, size_t count, MPI_Datatype datatype, int dst, int tag, int mode, MPI_Comm comm, MPI_Request *request);
int Pompi_coll_p2p_irecv(void *buf, size_t count, MPI_Datatype datatype, int src, int tag, MPI_Comm comm, MPI_Request *request);
int Pompi_coll_p2p_send_init(const void *buf, size_t count, MPI_Datatype datatype, int dst, int tag, int mode, MPI_Comm comm,MPI_Request *request);
int Pompi_coll_p2p_recv_init(void *buf, size_t count, MPI_Datatype datatype, int src, int tag, MPI_Comm comm, MPI_Request *request);
int Pompi_coll_p2p_start(size_t count, MPI_Request *requests);
int Pompi_coll_p2p_wait(MPI_Request *request, MPI_Status *status);
int Pompi_coll_p2p_wait_all(size_t inum, MPI_Request *requests, MPI_Status *statuses);
int Pompi_coll_p2p_wait_any(size_t inum, MPI_Request *requests, int *index, MPI_Status *status);
int Pompi_coll_p2p_wait_some(size_t inum, MPI_Request *requests, int *outcount, int *indices, MPI_Status *statuses);
int Pompi_coll_p2p_test(MPI_Request *request, int *flag, MPI_Status *status);
int Pompi_coll_p2p_test_any(size_t inum, MPI_Request *requests, int *index, int *completed, MPI_Status *status);
int Pompi_coll_p2p_test_all(size_t inum, MPI_Request *requests, int *flag, MPI_Status *statuses);
int Pompi_coll_p2p_test_some(size_t inum, MPI_Request *requests, int *outcount, int *indices, MPI_Status *statuses);
int Pompi_coll_p2p_wait_completion(MPI_Request request);
int Pompi_coll_p2p_cancel(MPI_Request request);
int Pompi_coll_p2p_free(MPI_Request *request);
#endif
#endif

#if defined(__CPLUSPLUS__) || defined(__cplusplus)
}
#endif

#if defined(_MPICH_) || defined(_IMPI_)
#if defined(_MPICH_) && (_MPICH_>=5)

#define MPIO_Request MPI_Request // mpich5 doesn't have separate MPIO_Request

int mpi_internal_type_size(MPI_Datatype datatype, MPI_Aint * size); // mpich5 does have separate internal datatypes

int mpi_internal_T_Type_size(MPI_Datatype datatype, MPI_Aint *size)
{
    debug_printf("T_Type_size_mpi_internal (5) called with %x %p\n", (int) datatype, size);

    return mpi_internal_type_size(datatype, size);
}
#else //mpich based (Intel MPI included) but not mpich 5
int mpi_internal_T_Type_size(MPI_Datatype datatype, MPI_Aint *size)
{
    debug_printf("T_Type_size_mpi_internal (4) called with %x %p\n", (int) datatype, size);

    return PMPI_Type_size(datatype, (int *) size);
}

#endif
#else // openmpi
int mpi_internal_T_Type_size(MPI_Datatype datatype, MPI_Aint *size)
{
    debug_printf("T_Type_size_mpi_internal (4) called with %x %p\n", (int)(intptr_t)datatype, size);

    return PMPI_Type_size(datatype, (int *) size);
}
#endif
#endif //__T_MPIDEF_H__
