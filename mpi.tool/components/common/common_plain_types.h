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

#ifndef __COMMON_PLAIN_TYPES_H__
#define __COMMON_PLAIN_TYPES_H__
/*********************************   Common scalar types *********************************/
#include <assert.h>
#ifdef __cplusplus
#include <cstring> // size_t
#include <shared_mutex>
#else
#include <string.h> // size_t
#endif

#include "mpi_func_ids.h"

// typedef int MPI_Comm;
typedef unsigned long long PEAT_MPI_Comm;   // the trace's id of a communicator, or its handle (a pointer in Open MPI) where the trace has no ids
typedef unsigned long long PEAT_MPI_Window; // the handle: a pointer in Open MPI
typedef long long PEAT_MPI_Const;           // signed: MPI_UNDEFINED and MPI_PROC_NULL are negative and compared with ranks
typedef int PEAT_Signed_Num;
typedef int PEAT_PCV;
typedef unsigned char PEAT_Byte;
#ifdef __cplusplus
typedef bool PEAT_Bool;
#else
typedef int PEAT_Bool;
#define true 1
#define false 0
#endif
typedef long long PEAT_MPI_Extra;
typedef int PEAT_Rank;
typedef int PEAT_Proc;
typedef int PEAT_Node;
typedef int PEAT_Thread;
typedef int PEAT_MPI_Tag;
typedef size_t PEAT_Num;
typedef unsigned long long PEAT_ULNum;
typedef long long PEAT_MPI_File;
typedef long long PEAT_MPI_Offset;
typedef long long PEAT_LNum;
typedef long long PEAT_Handle;
typedef long long PEAT_Clock;
typedef long long PEAT_UID; // uniq index
typedef long long PEAT_FREQ;
typedef double PEAT_BW;
typedef void *PEAT_Addr; // to debug it on Win32
typedef long long PEAT_Message_Size;
typedef double PEAT_Ratio;
typedef double PEAT_Float;
typedef PEAT_MPI_Extra PEAT_MPI_Request;
typedef PEAT_MPI_Extra PEAT_MPIO_Request;
typedef PEAT_MPI_Extra PEAT_MPI_Message;

/******************************   End of scalar Common types ******************************/
/* "Not known" of the scalar types. A rank, a peer, a tag, a request: PEAT_ERROR_INVALID_PARAM, since -1 is MPI_PROC_NULL and MPI_ANY_TAG of MPICH. */
#define PEAT_ERROR_INVALID_PARAM (-16)
#define PEAT_INVALID_INDEX (-1) // an id, an index, a line, a node, a thread; the root of a collective without one, as in the trace
#define PEAT_INVALID_CLOCK (-1) // a time, a duration, a frequency
#define PEAT_INVALID_SIZE (-1)  // a size or a number of something
#define PEAT_SIZE_CANCELLED (-2) // in the trace: the size of a completed request that MPI_Cancel has cancelled
#define PEAT_ANY_RANK (-1)      // of a file storage: a file that belongs to no rank, or any of the files
#define PEAT_MAX_PC_LEVEL 31    // MPI_Pcontrol levels are 1..31: a set of open regions is the bits of an int
/****************************   Common MPI related scalar types ****************************/
enum PEAT_TAGS {
    INVALID_TAG,
    TRACTOR_P2P_EVENT_TAG,
    TRACTOR_COLLECTIVE_EVENT_TAG,
    RTS_TAG,
    CTS_TAG,
    TRACTOR_REQUEST_TAG,
    TRACTOR_ADDRESS_TAG,
    TRACTOR_POINTER_TAG,
    TRACTOR_P2P_PRINT_STRING_TAG,
    TRACTOR_COLL_PRINT_STRING_TAG,
    TRACTOR_REQ_PRINT_STRING_TAG,
    LOCAL_RANKS_FINISHED,
    TERMINATE_POLLING_THREAD,
    PROFILE_WRITE_PERMISSION,
    ALL_RANKS_FINISHED,
    PEAT_TAGS_SIZE
};
/**************************   End Common MPI related scalar types **************************/

typedef enum PEAT_Record_Type {
    PEAT_RT_Non_Existent = -1,
    PEAT_RT_Remark,
    PEAT_RT_Definitions,
    PEAT_RT_MPI_Functions,            // table with MPI functions statistics
    PEAT_RT_MPI_Functions_Total,      // Total line in table with MPI functions statistics
    PEAT_RT_Modules_Files_Definition, // shared objects libs and executable addresses
    PEAT_RT_User_Addresses,           // adresses from user application
    PEAT_RT_User_Regions,             // regions from user application
    PEAT_RT_User_Regions_Total,       // total for regions  from user application
    PEAT_RT_Event_Stat,               // Event statistic with message size in PET
    PEAT_RT_Event_Stat_Total,         // Event statistic with message size in PET bottom summary
    PEAT_RT_Number_Of_Events,         // number of events writen into trace file
    PEAT_RT_MPI_Time,
    PEAT_RT_Collector_Frame_Info,        // Collector Frame table records
    PEAT_RT_Local_Communicators_Report,  // table with communicator properties
    PEAT_RT_Global_Communicators_Report, // table with communicator properties
    PEAT_RT_Memory_Profile_Report,       // Memory profiler report
    PEAT_RT_Memory_Profile_Report_Total, // Total in Memory profiler report
    PEAT_RT_User_Regions_Profile = 42,   // User regions profile file as input to estimator model. Should be fixed due generated by third party tools
    PEAT_RT_MPI_Function_Name_ID,        // func_id information ID:MPI_Name
    PEAT_RT_App_Start_Stop_Info,
    PEAT_RT_Var_Block_Info,
    PEAT_RT_Host_Name,
    PEAT_RT_CPU_Freq,
    PEAT_RT_MPI_Predefined,
    PEAT_RT_Communicator_Start,
    PEAT_RT_Communicator_Stop,
    // MPM related file
    PEAT_RT_MPM_Master_Ranks,
    PEAT_RT_MPM_Nodes_Freq,
    PEAT_RT_MPM_Ranks_And_PPN,
    PEAT_RT_MPM_Rank_Time_Stamp,
    PEAT_RT_MPM_All_Ranks_Exec_Time,
    // PTP related
    PEAT_RT_PTP_Nodes_Freq,
    PEAT_RT_PTP_Mode,
    PEAT_RT_PTP_Ranks,
    PEAT_RT_PTP_Main_Record,
    PEAT_RT_Sync_Point,
    // HWLOC related
    PEAT_RT_HWLOC_Node_Record,
    PEAT_RT_HWLOC_Proc_Record,
    // MAT/PET Related
    PEAT_RT_Frame_Marker,
    PEAT_RT_Paths,
    PEAT_RT_Bind_Collective,
    PEAT_RT_Bind_Peer,
    PEAT_RT_Bind_Probe, 
    PEAT_RT_Bind_Initiation,
    PEAT_RT_Bind_Completion,
    PEAT_RT_Bind_Destroying,
    PEAT_RT_PET_Final_Stat_Orig,
    PEAT_RT_PET_Final_Stat_Orig_Total,
    PEAT_RT_PET_Final_Stat_Estim,
    PEAT_RT_PET_Final_Stat_Estim_Total,
    PEAT_RT_PET_Final_Stat_Tractor,
    PEAT_RT_PET_Final_Stat_Tractor_Total,
    PEAT_RT_PET_MPI_PControl_Stat_Orig,
    PEAT_RT_PET_MPI_PControl_Stat_Tractor,
    PEAT_RT_PET_MPI_PControl_Stat_Estim,
    // Transmission Engine related,
    PEAT_RT_TRANSPORT_Vars,
    PEAT_RT_TRANSPORT_Correction_Vars,
    PEAT_RT_Func_Dev,
    PEAT_RT_Func_Split,
    PEAT_RT_Profile_Info, // key:value, the machine a trace or a profile was taken on: cpu, cpu_freq, memory, nic, transport, mpi
    PEAT_RT_Record_Cost,  // cpu freq:function:parent:inner:outer cpu clocks, see PET_Function_Splitter
    PEAT_RT_Mat_Ranks, // trace.info: number of MPI ranks of mat|the p2p lines are in the files of the senders (--print_on_send)
    PEAT_RT_Trace_Times, // trace.info: the times of the .mpi files: 0 relative, as tractor writes them, 1 absolute, as mat -f and pet do|their directory
    PEAT_RT_VAPA_Translation = 88, // user under conditional compilation to provide special table with VirtualAddresses translated to Physical Addresses (kernel space addresses)
    PEAT_RT_MET_P2P_Record = 100,
    PEAT_RT_MET_COLLECTIVE_Record,
    PEAT_RT_End_Of_Definitions // must be the last item in the table - it is size() of the enum
} PEAT_Record_Type;

static inline const char *print_record_type(PEAT_Record_Type id)
{
    switch (id) {
    /*case PEAT_RT_Non_Existent:
        return "PEAT_RT_Non_Existent";
        break;*/
    case PEAT_RT_Remark:
        return "PEAT_RT_Remark";
    case PEAT_RT_Definitions:
        return "PEAT_RT_Definitions";
    case PEAT_RT_MPI_Functions:
        return "PEAT_RT_MPI_Functions";
    case PEAT_RT_MPI_Functions_Total:
        return "PEAT_RT_MPI_Functions_Total";
    case PEAT_RT_Modules_Files_Definition:
        return "PEAT_RT_Modules_Files_Definition";
    case PEAT_RT_User_Addresses:
        return "PEAT_RT_User_Addresses";
    case PEAT_RT_User_Regions:
        return "PEAT_RT_User_Regions";
    case PEAT_RT_User_Regions_Total:
        return "PEAT_RT_User_Regions_Total";
    case PEAT_RT_Number_Of_Events:
        return "PEAT_RT_Number_Of_Events";
    case PEAT_RT_Collector_Frame_Info:
        return "PEAT_RT_Collector_Frame_Info";
    case PEAT_RT_Local_Communicators_Report:
        return "PEAT_RT_Local_Communicators_Report";
    case PEAT_RT_Global_Communicators_Report:
        return "PEAT_RT_Global_Communicators_Report";
    case PEAT_RT_Memory_Profile_Report:
        return "PEAT_RT_Memory_Profile_Report";
    case PEAT_RT_User_Regions_Profile:
        return "PEAT_RT_User_Regions_Profile";
    case PEAT_RT_Event_Stat:
        return "PEAT_RT_Event_Stat";
    case PEAT_RT_Var_Block_Info:
        return "PEAT_RT_Var_Block_Info";
    case PEAT_RT_Event_Stat_Total:
        return "PEAT_RT_Event_Stat_Total";
    case PEAT_RT_MPI_Time:
        return "PEAT_RT_MPI_Time";
    case PEAT_RT_MPI_Function_Name_ID:
        return "PEAT_RT_MPI_Function_Name_ID";
    case PEAT_RT_App_Start_Stop_Info:
        return "PEAT_RT_App_Start_Stop_Info";
    case PEAT_RT_Host_Name:
        return "PEAT_RT_Host_Name";
    case PEAT_RT_CPU_Freq:
        return "PEAT_RT_CPU_Freq";
    case PEAT_RT_MPI_Predefined:
        return "PEAT_RT_MPI_Predefined";
    case PEAT_RT_MPM_Master_Ranks:
        return "PEAT_RT_MPM_Master_Ranks";
    case PEAT_RT_MPM_Nodes_Freq:
        return "PEAT_RT_MPM_Nodes_Freq";
    case PEAT_RT_MPM_Ranks_And_PPN:
        return "PEAT_RT_MPM_Ranks_And_PPN";
    case PEAT_RT_MPM_All_Ranks_Exec_Time:
        return "PEAT_RT_MPM_All_Ranks_Exec_Time";
    case PEAT_RT_MPM_Rank_Time_Stamp:
        return "PEAT_RT_MPM_Rank_Time_Stamp";
    case PEAT_RT_PTP_Nodes_Freq:
        return "PEAT_RT_PTP_Nodes_Freq";
    case PEAT_RT_PTP_Mode:
        return "PEAT_RT_PTP_Mode";
    case PEAT_RT_PTP_Ranks:
        return "PEAT_RT_PTP_Ranks";
    case PEAT_RT_PTP_Main_Record:
        return "PEAT_RT_PTP_Main_Record";
    case PEAT_RT_Frame_Marker:
        return "PEAT_RT_Frame_Marker";
    case PEAT_RT_Paths:
        return "PEAT_RT_Paths";
    case PEAT_RT_PET_Final_Stat_Orig:
        return "PEAT_RT_PET_Final_Stat_Orig";
    case PEAT_RT_PET_Final_Stat_Orig_Total:
        return "PEAT_RT_PET_Final_Stat_Orig_Total";
    case PEAT_RT_PET_Final_Stat_Tractor:
        return "PEAT_RT_PET_Final_Stat_Tractor";
    case PEAT_RT_PET_Final_Stat_Tractor_Total:
        return "PEAT_RT_PET_Final_Stat_Tractor_Total";
    case PEAT_RT_PET_Final_Stat_Estim:
        return "PEAT_RT_PET_Final_Stat_Estim";
    case PEAT_RT_PET_Final_Stat_Estim_Total:
        return "PEAT_RT_PET_Final_Stat_Estim_Total";
    case PEAT_RT_PET_MPI_PControl_Stat_Orig:
        return "PEAT_RT_PET_MPI_PControl_Stat_Orig";
    case PEAT_RT_PET_MPI_PControl_Stat_Tractor:
        return "PEAT_RT_PET_MPI_PControl_Stat_Tractor";
    case PEAT_RT_PET_MPI_PControl_Stat_Estim:
        return "PEAT_RT_PET_MPI_PControl_Stat_Estim";
    case PEAT_RT_VAPA_Translation:
        return "PEAT_RT_VAPA_Translation";
    case PEAT_RT_Bind_Collective:
        return "PEAT_RT_Bind_Collective";
    case PEAT_RT_Bind_Peer:
        return "PEAT_RT_Bind_Peer";
    case PEAT_RT_Bind_Probe:
        return "PEAT_RT_Bind_Probe";
    case PEAT_RT_Bind_Initiation:
        return "PEAT_RT_Bind_Initiation";
    case PEAT_RT_Bind_Completion:
        return "PEAT_RT_Bind_Completion";
    case PEAT_RT_Bind_Destroying:
        return "PEAT_RT_Bind_Destroying";
    case PEAT_RT_Mat_Ranks:
        return "PEAT_RT_Mat_Ranks";
    case PEAT_RT_Trace_Times:
        return "PEAT_RT_Trace_Times";
    case PEAT_RT_Sync_Point:
        return "PEAT_RT_Sync_Point";
    case PEAT_RT_HWLOC_Node_Record:
        return "PEAT_RT_HWLOC_Node_Record";
    case PEAT_RT_HWLOC_Proc_Record:
        return "PEAT_RT_HWLOC_Proc_Record";
    case PEAT_RT_TRANSPORT_Vars:
        return "PEAT_RT_TRANSPORT_Vars";
    case PEAT_RT_TRANSPORT_Correction_Vars:
        return "PEAT_RT_TRANSPORT_Correction_Vars";
    case PEAT_RT_Func_Dev:
        return "PEAT_RT_Func_Dev";
    case PEAT_RT_Func_Split:
        return "PEAT_RT_Func_Split";
    case PEAT_RT_Profile_Info:
        return "PEAT_RT_Profile_Info";
    case PEAT_RT_Record_Cost:
        return "PEAT_RT_Record_Cost";
    case PEAT_RT_MET_P2P_Record:
        return "PEAT_RT_MET_P2P_Record";
    case PEAT_RT_MET_COLLECTIVE_Record:
        return "PEAT_RT_MET_COLLECTIVE_Record";
    case PEAT_RT_End_Of_Definitions:
        return "PEAT_RT_End_Of_Definitions";
    default:
        return 0;
    }
}


enum PEAT_Property {
    PEAT_PROPERTY_NONE,
    PEAT_PROP_CLASS_START,
    PEAT_PROP_CLASS_P2P,
    PEAT_PROP_CLASS_PROBE,
    PEAT_PROP_CLASS_REQUEST,
    PEAT_PROP_CLASS_LOCAL,
    PEAT_PROP_CLASS_COLLECTIVE,
    PEAT_PROP_CLASS_BUF_LOCAL,
    PEAT_PROP_CLASS_OSC,
    PEAT_PROP_CLASS_FIO,
    PEAT_PROP_CLASS_COMM,
    PEAT_PROP_CLASS_PSM2,
    PEAT_PROP_CLASS_PSM3,
    PEAT_PROP_CLASS_VERBS,
    PEAT_PROP_CLASS_SMPI,
    PEAT_PROP_CLASS_SHM,
    PEAT_PROP_CLASS_UCX,
    PEAT_PROP_CLASS_OFI,
    PEAT_PROP_CLASS_CL,
    PEAT_PROP_CLASS_ZE,
    PEAT_PROP_CLASS_OMPT,
    PEAT_PROP_CLASS_GPU, // CL, ZE and ACC
    PEAT_PROP_CLASS_ACC, // OpenACC profiling interface functions; consumers see them as PEAT_PROP_CLASS_GPU
    PEAT_PROP_CLASS_LLAMA, // llama.cpp/ggml pipeline stages; written as plain records, consumers see them as PEAT_PROP_CLASS_LOCAL
    PEAT_PROP_CLASS_GGML_CPU, // ggml CPU backend kernels (per thread, per node); plain records as PEAT_PROP_CLASS_LLAMA
    PEAT_PROP_CLASS_CUDA,     // CUPTI: GPU activity (kernels, copies, ...) on stream lanes and host CUDA runtime calls; plain records
    PEAT_PROP_CLASS_CUBLAS,   // cuBLAS compute calls (dlsym wrappers); plain records
    PEAT_PROP_CLASS_END,
    PEAT_PROP_T_PREFIX,
    PEAT_PROP_MV2_PREFIX,
    PEAT_PROP_CODE_USER,
    PEAT_PROP_CODE_TRACTOR_OVERHEAD,
    PEAT_PROP_CODE_ALL,
    PEAT_PROP_MV2_PROXY,
    PEAT_PROP_CREATE_ALLOC,
    PEAT_PROP_SKIP,
    PEAT_PROP_MPI_INTERNAL,
    PEAT_PROP_CALL_INTERNAL,
    PEAT_PROP_IGNORE,
    PEAT_PROP_BYTES,
    PEAT_PROP_PARTITIONS,
    PEAT_PROP_TAG,
    PEAT_PROP_PEER,
    PEAT_PROP_DATA_NONE,
    PEAT_PROP_DATA_LOCAL,
    PEAT_PROP_DATA_TX,
    PEAT_PROP_DATA_CTX,
    PEAT_PROP_DATA_RX,
    PEAT_PROP_DATA_CRX,
    PEAT_PROP_DATA_TXRX,
    PEAT_PROP_DATA_COLLECTIVE,
    PEAT_PROP_DATA_SYNC,
    PEAT_PROP_RMA_COLLECTIVE,
    PEAT_PROP_RMA_SYNC,
    PEAT_PROP_RMA_START,
    PEAT_PROP_RMA_COMPLETE,
    PEAT_PROP_COMM,
    PEAT_PROP_MPI1,
    PEAT_PROP_MPI2,
    PEAT_PROP_MPI3,
    PEAT_PROP_MPI4,
    PEAT_PROP_MPI4_1, // MPI-4.1 additions (need MPI_SUBVERSION>=1 on a 4.x library)
    PEAT_PROP_MPI5,
    PEAT_PROP_NON_BLOCK,
    PEAT_PROP_REQUEST,
    PEAT_PROP_STATUS,
    PEAT_PROP_MSTATUSES,
    PEAT_PROP_MESSAGE,
    PEAT_PROP_COMPRESSIBLE,
    PEAT_PROP_PERSISTENT_REQUEST_INIT,
    PEAT_PROP_PERSISTENT_REQUEST_START,
    PEAT_PROP_INPUT_REQUEST_SINGLE,
    PEAT_PROP_INPUT_REQUEST_MULTIPLE,
    PEAT_PROP_REQUEST_DIRECT,
    PEAT_PROP_FLAG,
    PEAT_PROP_INDEX,
    PEAT_PROP_INDICES,
    PEAT_PROP_ROOT_SEND,
    PEAT_PROP_ROOT_RECV,
    PEAT_PROP_SCALAR_SEND,
    PEAT_PROP_VECTOR_SEND,
    PEAT_PROP_SCALAR_RECV,
    PEAT_PROP_VECTOR_RECV,
    PEAT_PROP_SCALAR_TYPE,
    PEAT_PROP_VECTOR_TYPE,
    PEAT_PROP_TYPEMATCH,
    PEAT_PROP_COUNTMATCH,
    PEAT_PROP_SAMEBUF,
    PEAT_PROP_WINDOW,
    PEAT_PROP_PWINDOW,
    PEAT_PROP_FILE_HANDLE,
    PEAT_PROP_FILE_POINTER_INPUT,
    PEAT_PROP_FILE_POINTER_OUTPUT,
    PEAT_PROP_RBUF,
    PEAT_PROP_CBUF,
    PEAT_PROP_BUF,
    PEAT_PROP_OFFSET,
    PEAT_PROP_MPI_INFO,
    PEAT_PROP_STRING,
    PEAT_PROP_IMP_ADDRESS,
    PEAT_PROP_BUILTIN,
    PEAT_PROP_NON_DETERMINISTIC,
    PEAT_PROP_SIZE,
    PEAT_POPERTY_SIZE
};
static inline const char *print_record_properties(PEAT_Property id)
{
    switch (id) {
    case PEAT_PROP_CODE_TRACTOR_OVERHEAD:
        return "Tractor Overhead";
    case PEAT_PROP_CODE_USER:
        return "Unknown/User Code";
    case PEAT_PROP_CLASS_START:
        return "Completion/Start";
    case PEAT_PROP_CLASS_P2P:
        return "Point to Point";
    case PEAT_PROP_CLASS_PROBE:
        return "Probes";
    case PEAT_PROP_CLASS_REQUEST:
        return "Completion/Start";
    case PEAT_PROP_CLASS_LOCAL:
        return "Locals";
    case PEAT_PROP_CLASS_COLLECTIVE:
        return "Collectives";
    case PEAT_PROP_CLASS_BUF_LOCAL:
        return "Buffered Locals";
    case PEAT_PROP_CLASS_OSC:
        return "RMA";
    case PEAT_PROP_CLASS_FIO:
        return "File IO";
    case PEAT_PROP_CLASS_COMM:
        return "Communicators";
    case PEAT_PROP_CLASS_OMPT:
        return "OMP Clauses";
    case PEAT_PROP_CLASS_GPU:
        return "GPU Related";
    case PEAT_PROP_CLASS_ACC:
        return "OpenACC Events";
    case PEAT_PROP_CLASS_LLAMA:
        return "llama.cpp Pipeline";
    case PEAT_PROP_CLASS_GGML_CPU:
        return "ggml CPU Kernels";
    case PEAT_PROP_CLASS_CUDA:
        return "CUDA";
    case PEAT_PROP_CLASS_CUBLAS:
        return "cuBLAS";
    case PEAT_PROP_CODE_ALL:
        return "All Functions";
    default:
        return "Unclassified";
    }
}

#ifdef _WIN32
#define DIR_DELIMITER '\\'
#define DIR_DELIMITER_CSTR "\\"
#define strcasecmp _stricmp
#else
#define DIR_DELIMITER '/'
#define DIR_DELIMITER_CSTR "/"
#ifndef MAX_PATH
#define MAX_PATH 2048
#endif
#endif

/* an OpenMP pragma that compiles to nothing (instead of an -Wunknown-pragmas warning) when OpenMP is off */
#ifdef _OPENMP
#define PEAT_OMP_PRAGMA(x) _Pragma(#x)
#else
#define PEAT_OMP_PRAGMA(x)
#endif

#ifdef __cplusplus
/* PEAT_OMP must be decided here, where PEAT_Mutex is defined: a translation unit that includes this header before
   common_types.h would otherwise see an empty mutex and a different layout of every object holding one.
   std::shared_mutex needs C++17; older dialects (the tractor is built with -std=c++11 by some compilers) keep
   the empty mutex, as they never had a real one. */
#if defined(_OPENMP) && !defined(PEAT_OMP) && defined(__cplusplus) && __cplusplus >= 201703L
#define PEAT_OMP
#endif
#ifdef PEAT_OMP
#include <shared_mutex>
#endif
struct PEAT_Mutex
#ifdef PEAT_OMP
    : public std::shared_mutex
#endif
{
    PEAT_Mutex()
#ifdef PEAT_OMP
        : std::shared_mutex()
#endif
    {
    }
    PEAT_Mutex(const PEAT_Mutex &) {}
#ifdef PEAT_OMP
    void lock()
    {
        std::shared_mutex::lock();
    }
    PEAT_Bool try_lock()
    {
        return std::shared_mutex::try_lock();
    }
    void unlock()
    {
        std::shared_mutex::unlock();
    }
    void lock_shared()
    {
        std::shared_mutex::lock_shared();
    }
    void unlock_shared()
    {
        std::shared_mutex::unlock_shared();
    }
#else
    void lock()
    {
    }
    void unlock()
    {
    }
    void lock_shared()
    {
    }
    void unlock_shared()
    {
    }
    PEAT_Bool try_lock()
    {
        return false;
    }
#endif // PEAT_OMP
};
#else
struct PEAT_Mutex {
};
#endif

#endif // __COMMON_PLAIN_TYPES_H__
