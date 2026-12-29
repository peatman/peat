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

#ifndef __TV_EVENT_H__
#define __TV_EVENT_H__

#include "../common/common_types.h"
#include "../common/func_id.h"
#include "globals.h"
#include <assert.h>

enum TV_Event_Type {
    TV_EVENT_TYPE_NONE = 0,
    TV_EVENT_TYPE_LOCAL,
    TV_EVENT_TYPE_LOCAL_BUF,
    TV_EVENT_TYPE_FAKE,
    TV_EVENT_TYPE_COLL,
    TV_EVENT_TYPE_COLLECTIVE,
    TV_EVENT_TYPE_COMM,
    TV_EVENT_TYPE_TOR,
    TV_EVENT_TYPE_TAR,
    TV_EVENT_TYPE_START,
    TV_EVENT_TYPE_COMPLETION,
    TV_EVENT_TYPE_OMPT_LOCAL,
    TV_EVENT_TYPE_OMPT_TARGET_DATA,
    TV_EVENT_TYPE_OMPT_PARALLEL,
    TV_EVENT_TYPE_GPU_LOCAL,
    TV_EVENT_TYPE_GPU_TRANSFER,
    TV_EVENT_TYPE_GPU_EXECUTION,
    TV_EVENT_TYPE_TRANSPORT,
    TV_EVENT_TYPE_OSC,
    TV_EVENT_TYPE_MAX
};
#if 0
//debug function
static PEAT_Bool equal(TV_Event_Type send, TV_Event_Type recv)
{
	if (send == recv) return true;
	if (send == TV_EVENT_TYPE_TAR && recv == TV_EVENT_TYPE_START) return true;
	if (recv == TV_EVENT_TYPE_TAR && send == TV_EVENT_TYPE_START) return true;
	return false;
}
#endif
struct TV_Coll_Event;

// The CUDA functions and the GPU kernels. The ids above TMPIfunc_id_Size are the kernels, named in the records, and the functions
// qTV does not know (Elements::add_unknown_functions()).
inline PEAT_Bool tv_is_cuda_func_id(long long func_id)
{
    return peat_is_cuda_func_id(func_id) && (func_id < TMPIfunc_id_Size || global_func_id.check_property(static_cast<PEAT_MPI_Func_ID>(func_id), PEAT_PROP_CLASS_CUDA));
}

// Class of a trace record by its function id (the records of the *.transport files are TV_CLASS_TRANSPORT whatever
// their id, see TV_Event::tv_class()). Same id ranges as in Elements::get_event, which picks the record type.
inline TV_Class tv_class_of_func_id(long long func_id)
{
    if (func_id >= OMPT_START_GROUP && func_id < OMPT_END_GROUP)
        return TV_CLASS_OPENMP;
    if (func_id >= ACC_START_GROUP && func_id < ACC_END_GROUP)
        return TV_CLASS_OPENACC;
    if (func_id >= CL_START_GROUP && func_id < CL_END_GROUP)
        return TV_CLASS_OPENCL;
    if (func_id >= ZE_START_GROUP && func_id < ZE_END_GROUP)
        return TV_CLASS_LEVEL_ZERO;
    if (func_id >= LLAMA_START_GROUP && func_id < LLAMA_END_GROUP)
        return TV_CLASS_LLAMA;
    if (func_id >= GGML_CPU_START_GROUP && func_id < GGML_CPU_END_GROUP)
        return TV_CLASS_GGML_CPU;
    if (tv_is_cuda_func_id(func_id))
        return TV_CLASS_CUDA;
    return TV_CLASS_MPI;
}

// Text descriptions of TV_Event::get_event_group() and TV_Event::get_event_type().
inline const char *tv_event_group_name(int group)
{
    switch (group) {
    case 0:
        return "MPI";
    case 1:
        return "OpenMP";
    case 2:
        return "GPU";
    case 3:
        return "Transport";
    }
    return "Unknown";
}
inline const char *tv_event_type_name(TV_Event_Type type)
{
    switch (type) {
    case TV_EVENT_TYPE_NONE:
        return "None";
    case TV_EVENT_TYPE_LOCAL:
        return "Local";
    case TV_EVENT_TYPE_LOCAL_BUF:
        return "Local with buffer";
/*    case TV_EVENT_TYPE_FAKE:
        return "Fake";
    case TV_EVENT_TYPE_COLL:
        return "Collective base"; */
    case TV_EVENT_TYPE_COLLECTIVE:
        return "Collective";
    case TV_EVENT_TYPE_COMM:
        return "Communicator management";
    case TV_EVENT_TYPE_TOR:
    case TV_EVENT_TYPE_TAR:
        return "Point to Point";
    case TV_EVENT_TYPE_START:
        return "Persistent Request start";
    case TV_EVENT_TYPE_COMPLETION:
        return "Request completion";
    case TV_EVENT_TYPE_OMPT_LOCAL:
        return "OpenMP local";
    case TV_EVENT_TYPE_OMPT_TARGET_DATA:
        return "OpenMP target data";
    case TV_EVENT_TYPE_OMPT_PARALLEL:
        return "OpenMP parallel";
    case TV_EVENT_TYPE_GPU_LOCAL:
        return "GPU local";
    case TV_EVENT_TYPE_GPU_TRANSFER:
        return "GPU transfer";
    case TV_EVENT_TYPE_GPU_EXECUTION:
        return "GPU execution";
    case TV_EVENT_TYPE_TRANSPORT:
        return "Transport";
    case TV_EVENT_TYPE_OSC:
        return "RMA";
    case TV_EVENT_TYPE_MAX:
        break;
    }
    return "Unknown";
}

struct TV_Event {
    PEAT_Time e_time;
    PEAT_MPI_Func_ID func_id;
    PEAT_Event_IDs ids; // id path of the record: ids[0] is the top-level id, the others -1 for a top-level record
    PEAT_Rank rank;
    PEAT_Thread thread;
    Event_Address_Info *addrs;

  public:
    virtual TV_Event_Type get_event_type() const = 0; // { assert(0); return TV_EVENT_TYPE_NONE; }
    virtual int get_event_group() const = 0;          // { assert(0); return 0; }
    TV_Event();
    virtual ~TV_Event();
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
    virtual PEAT_Bool check_tx() const
    {
        return (global_func_id.check_property(func_id, PEAT_PROP_DATA_TX) || global_func_id.check_property(func_id, PEAT_PROP_DATA_TXRX));
    }
    virtual PEAT_Bool check_rx() const
    {
        return (global_func_id.check_property(func_id, PEAT_PROP_DATA_RX) || global_func_id.check_property(func_id, PEAT_PROP_DATA_TXRX));
    }
    virtual PEAT_Message_Size get_tx_bytes() const { return PEAT_INVALID_SIZE; };
    virtual PEAT_Message_Size get_rx_bytes() const { return PEAT_INVALID_SIZE; };
    virtual PEAT_Message_Size get_tx_bytes(PEAT_Rank) const { return PEAT_INVALID_SIZE; };
    virtual PEAT_Message_Size get_rx_bytes(PEAT_Rank) const { return PEAT_INVALID_SIZE; };
    virtual PEAT_Clock get_message_draw_start() const { return e_time.func.in; }
    virtual PEAT_Clock get_message_draw_end() const { return e_time.func.out; }
    virtual PEAT_Rank get_root() const { return PEAT_INVALID_INDEX; };
    virtual PEAT_Bool get_comm(PEAT_MPI_Comm &) const { return false; } // true if the event has a communicator

    PEAT_Bool is_nested() const { return peat_ids_nested(ids); }
    /* records the progress engine issued inside this call, in trace order.
       Default: the flat list of the top-level call (every nested record, any depth, shown one level under the call).
       With QTV_NESTED_TREE defined the records form a tree: every record holds its direct children only. */
    std::vector<TV_Event *> t_events;
    TV_Event *find_event(const PEAT_Event_IDs &path) const // any record of the subtree by its id path
    {
        for (size_t i = 0; i < t_events.size(); i++) {
            TV_Event *child = t_events[i];
            if (child == NULL)
                continue;
            if (child->ids == path)
                return child;
            TV_Event *found = child->find_event(path);
            if (found)
                return found;
        }
        return NULL;
    }
    TV_Event *find_container(const PEAT_Event_IDs &path) // the record a path is directly nested in (this for depth one)
    {
        int level = peat_ids_level(path);
        if (level <= 1)
            return this;
        PEAT_Event_IDs parent(path);
        for (size_t i = level; i < parent.size(); i++)
            parent[i] = PEAT_INVALID_INDEX;
        TV_Event *container = find_event(parent);
        return container ? container : this;
    }
    PEAT_Bool put_event(TV_Event *event) // called on the top-level record
    {
        if (event->ids[0] != ids[0] || !event->is_nested())
            return false;
#ifdef QTV_NESTED_TREE
        find_container(event->ids)->t_events.push_back(event); // attach to the direct parent
#else
        t_events.push_back(event); // flat list under the top-level call
#endif
        return true;
    }
    void collect_subtree(std::vector<const TV_Event *> &out) const // this record and every nested one, pre-order
    {
        out.push_back(this);
        for (size_t i = 0; i < t_events.size(); i++) {
            if (t_events[i])
                t_events[i]->collect_subtree(out);
        }
    }
    const TV_Event *get_child(int f) const
    {
        if (f >= 0 && static_cast<size_t>(f) < t_events.size())
            return t_events[f];
        return NULL;
    }
    ALT_ALLOCATOR()
    virtual bool is_mpi() const { return true; }
    virtual bool is_omp() const { return false; }
    virtual bool is_gpu() const { return false; }
    virtual bool is_transport() const { return false; }
    TV_Class tv_class() const { return is_transport() ? TV_CLASS_TRANSPORT : tv_class_of_func_id(func_id); }
};

struct TV_Local_Event : public TV_Event {
    PEAT_Signed_Num p_control_id;

  public:
    virtual int get_event_group() const { return 0; }
    virtual TV_Event_Type get_event_type() const { return TV_EVENT_TYPE_LOCAL; }
    TV_Local_Event() : TV_Event(), p_control_id(0) {}
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
};

struct TV_Local_Buf_Event : public TV_Local_Event {
    PEAT_Signed_Num buf_size, buf_count;

  public:
    virtual TV_Event_Type get_event_type() const { return TV_EVENT_TYPE_LOCAL_BUF; }
    TV_Local_Buf_Event() : TV_Local_Event(), buf_size(PEAT_INVALID_SIZE), buf_count(PEAT_INVALID_SIZE) {}
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
};
struct TV_OSC_Event : public TV_Local_Event {
    PEAT_MPI_Comm comm;
    PEAT_Rank peer_rank;
    PEAT_MPI_Request request;
    PEAT_MPI_Window window;
    PEAT_LNum size, t_bytes;

  public:
    virtual TV_Event_Type get_event_type() const { return TV_EVENT_TYPE_OSC; }
    virtual PEAT_Bool get_comm(PEAT_MPI_Comm &c) const
    {
        c = comm;
        return true;
    }
    TV_OSC_Event() : TV_Local_Event(), comm(0), peer_rank(PEAT_ERROR_INVALID_PARAM), request(0), window(0), size(0), t_bytes(0) {}
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
    virtual PEAT_Message_Size get_tx_bytes() const { return check_tx() ? t_bytes : PEAT_INVALID_SIZE; }
    virtual PEAT_Message_Size get_rx_bytes() const { return check_rx() ? t_bytes : PEAT_INVALID_SIZE; }
};
struct TV_ToR_Event : public TV_Local_Event {
    PEAT_LNum t_bytes;
    PEAT_Rank peer_rank;
    PEAT_MPI_Tag tag;
    PEAT_MPI_Comm comm;
    PEAT_MPI_Request request;
    PEAT_MPI_Message message;
    TV_Event *aux_event, *aux_event_2;

  public:
    virtual TV_Event_Type get_event_type() const { return TV_EVENT_TYPE_TOR; }
    virtual PEAT_Bool get_comm(PEAT_MPI_Comm &c) const
    {
        c = comm;
        return true;
    }
    TV_ToR_Event() : TV_Local_Event(), t_bytes(0), peer_rank(PEAT_ERROR_INVALID_PARAM), tag(PEAT_ERROR_INVALID_PARAM), comm(0), request(0), message(0),
                     aux_event(NULL), aux_event_2(NULL)
    {
    }

    TV_ToR_Event(const TV_ToR_Event &s) : TV_Local_Event(), t_bytes(s.t_bytes), peer_rank(s.peer_rank), tag(s.tag), comm(s.comm),
                                          request(s.request), message(s.message), aux_event(s.aux_event), aux_event_2(s.aux_event_2)
    {
        func_id = s.func_id;
        ids = s.ids;
        rank = s.rank;
        thread = s.thread;
    }
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
    virtual PEAT_Message_Size get_tx_bytes() const
    {
        if (check_tx())
            return t_bytes;
        return PEAT_INVALID_SIZE;
    };
    virtual PEAT_Message_Size get_rx_bytes() const
    {
        if (check_rx())
            return t_bytes;
        return PEAT_INVALID_SIZE;
    };
};

struct TV_TaR_Event : public TV_ToR_Event {
    PEAT_LNum t_bytes_2;
    PEAT_MPI_Tag tag_2;
    PEAT_Bool process_second_line;
    // for RX part
    PEAT_Rank peer_rank_2;
    PEAT_MPI_Func_ID peer_func_id_2, peer_parent_func_id_2;

  public:
    TV_TaR_Event() : TV_ToR_Event(), t_bytes_2(0),
                     tag_2(PEAT_ERROR_INVALID_PARAM), process_second_line(false), peer_rank_2(PEAT_ERROR_INVALID_PARAM),
                     peer_func_id_2(TMPI_FUNC_ID_NONE), peer_parent_func_id_2(TMPI_FUNC_ID_NONE)
    {
    }
    TV_TaR_Event(const TV_TaR_Event &s) : TV_ToR_Event(), t_bytes_2(s.t_bytes_2),
                                          tag_2(s.tag_2), process_second_line(s.process_second_line), peer_rank_2(s.peer_rank_2), peer_func_id_2(s.peer_func_id_2), peer_parent_func_id_2(s.peer_parent_func_id_2)
    {
    }
    virtual TV_Event_Type get_event_type() const { return TV_EVENT_TYPE_TAR; }
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
    virtual PEAT_Message_Size get_tx_bytes() const { return t_bytes; };
    virtual PEAT_Message_Size get_rx_bytes() const { return t_bytes_2; };
};

struct TV_Coll_Event : public TV_Local_Event {
  protected:
    PEAT_Num int_event_index;

  public:
    virtual TV_Event_Type get_event_type() const
    {
        assert(0);
        return TV_EVENT_TYPE_COLL;
    }
    PEAT_MPI_Comm comm;
    virtual PEAT_Bool get_comm(PEAT_MPI_Comm &c) const
    {
        c = comm;
        return true;
    }
    TV_Coll_Event() : TV_Local_Event(), int_event_index(0), comm(0) {}
    virtual ~TV_Coll_Event();
};
struct TV_Collective_Bytes {
    PEAT_Collective_Bytes tx_bytes, rx_bytes;
    bool operator==(const TV_Collective_Bytes s)
    {
        return (tx_bytes == s.tx_bytes) && (rx_bytes == s.rx_bytes);
    }
    void clear()
    {
        tx_bytes.clear();
        rx_bytes.clear();
    }
};

struct TV_Collective_Event : public TV_Coll_Event {
    PEAT_Rank root;
    PEAT_MPI_Request request;
    PEAT_MPI_Message message;
    TV_Collective_Bytes bytes;
    TV_Collective_Bytes *msg_bytes;
    TV_Event *completion_event;
    std::map<PEAT_Rank, PEAT_Rank> ranks;

  public:
    TV_Collective_Event() : TV_Coll_Event(), root(PEAT_INVALID_INDEX), request(0), message(0), msg_bytes(NULL), completion_event(NULL) { p_control_id = 0; /* for MPI_INIT/FINALIZE */ }
    TV_Collective_Event(const TV_Collective_Event &s) : TV_Coll_Event(), root(s.root),
                                                        request(s.request), message(s.message), completion_event(s.completion_event)
    {
        func_id = s.func_id;
        ids = s.ids;
        p_control_id = s.p_control_id;
        msg_bytes = s.msg_bytes;
        bytes = s.bytes;
    }
    virtual TV_Event_Type get_event_type() const { return TV_EVENT_TYPE_COLLECTIVE; }
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
    virtual PEAT_Rank get_root() const { return root; };
    virtual PEAT_Message_Size get_tx_bytes(PEAT_Rank rank) const
    {
        if (msg_bytes) {
            return msg_bytes->tx_bytes.get_rank_bytes(rank);
        } else {
            return bytes.tx_bytes.get_rank_bytes(rank);
        }
    };
    virtual PEAT_Message_Size get_rx_bytes(PEAT_Rank rank) const
    {
        if (msg_bytes) {
            return msg_bytes->rx_bytes.get_rank_bytes(rank);
        } else {
            return bytes.rx_bytes.get_rank_bytes(rank);
        }
    };
    virtual PEAT_Message_Size get_tx_bytes() const
    {
        if (msg_bytes) {
            return msg_bytes->tx_bytes.get_total();
        } else {
            return bytes.tx_bytes.get_total();
        }
    }
    virtual PEAT_Message_Size get_rx_bytes() const
    {
        if (msg_bytes) {
            return msg_bytes->rx_bytes.get_total();
        } else {
            return bytes.rx_bytes.get_total();
        }
    }
    std::string tx_bytes_string() const { return (msg_bytes ? msg_bytes->tx_bytes : bytes.tx_bytes).to_string(); }
    std::string rx_bytes_string() const { return (msg_bytes ? msg_bytes->rx_bytes : bytes.rx_bytes).to_string(); }

    virtual PEAT_Clock get_message_draw_start() const { return (e_time.func.in + e_time.func.out) / 2; } // center for collectives
    virtual PEAT_Clock get_message_draw_end() const { return (e_time.func.in + e_time.func.out) / 2; }   // center for collectives
};

struct TV_Comm_Event : public TV_Coll_Event {
    PEAT_MPI_Comm newcomm, remotecomm;
    PEAT_MPI_Request request;

  public:
    TV_Comm_Event() : TV_Coll_Event(), newcomm(0), remotecomm(0), request(0) {}
    virtual TV_Event_Type get_event_type() const { return TV_EVENT_TYPE_COMM; }
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
};
struct TV_Request {
    PEAT_Rank src;
    PEAT_MPI_Tag tag;
    PEAT_LNum t_bytes;
    PEAT_Num index;
    PEAT_MPI_Request request;
    TV_Request() : src(PEAT_ERROR_INVALID_PARAM), tag(PEAT_ERROR_INVALID_PARAM), t_bytes(0), index(PEAT_INVALID_INDEX), request(0) {}
};

struct TV_Start_Event : public TV_Coll_Event {
    PEAT_Num input_request_num, triggered_request_num;
    int flag;
    PEAT_Addr addr;
    std::vector<PEAT_MPI_Request> input_requests;
    std::map<PEAT_MPI_Request, TV_ToR_Event *> tor_events;
    std::map<PEAT_MPI_Request, TV_Collective_Event *> collective_events;
    std::vector<TV_Event *> p_events;

  public:
    TV_Start_Event() : TV_Coll_Event(), input_request_num(0), triggered_request_num(0), flag(PEAT_ERROR_INVALID_PARAM), addr(NULL) {}
    virtual ~TV_Start_Event();

    virtual TV_Event_Type get_event_type() const { return TV_EVENT_TYPE_START; }
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
};
struct TV_Completion_Event : public TV_Start_Event {
    std::list<TV_Request> triggered_requests;

  public:
    TV_Completion_Event() : TV_Start_Event() {}
    virtual TV_Event_Type get_event_type() const
    {
        if (flag == 0)
            return TV_EVENT_TYPE_LOCAL;
        else
            return TV_EVENT_TYPE_COMPLETION;
    }
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
};

struct TV_OMPT_Event : public TV_Local_Event {
  public:
    virtual int get_event_group() const { return 1; }
    virtual TV_Event_Type get_event_type() const
    {
        if (func_id == OMPT_PARALLEL_ID)
            return TV_EVENT_TYPE_OMPT_PARALLEL;
        if (func_id == OMPT_TARGET_EMI_ID || func_id == OMPT_TARGET_DATA_OP_EMI_ID || func_id == OMPT_TARGET_SUBMIT_EMU_ID || func_id == OMPT_TARGET_MAP_EMI_ID)
            return TV_EVENT_TYPE_OMPT_TARGET_DATA;
        return TV_EVENT_TYPE_OMPT_LOCAL;
    }
    TV_OMPT_Event() : TV_Local_Event() {}
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
    virtual bool is_mpi() const { return false; }
    virtual bool is_omp() const { return true; }
    virtual bool is_gpu() const { return false; }
};

struct TV_GPU_Event : public TV_Local_Event {
  public:
    virtual int get_event_group() const { return 2; }
    virtual TV_Event_Type get_event_type() const { return TV_EVENT_TYPE_GPU_LOCAL; }
    TV_GPU_Event() : TV_Local_Event() {}
    virtual PEAT_Bool read_event(PEAT_Rank r, const String_Split &mpi_string, const String_Split &trace_string, const PEAT_Time &evt_time, const PEAT_Num num_addrs, const PEAT_Record_Header &hdr);
    virtual bool is_mpi() const { return false; }
    virtual bool is_omp() const { return false; }
    virtual bool is_gpu() const { return true; }
};

// Parsed record from a *.transport[.gz] file written by t_transport_profiler::write_transport_file():
// uid:tid:func_name_or_id:tsc0:tsc1:tsc2:tsc3:total_clocks_bitween_calls:num_calls
struct TV_Transport_Event : public TV_Event {
    PEAT_Clock total_clocks_bitween_calls;
    PEAT_LNum num_calls;

  public:
    virtual int get_event_group() const { return 3; }
    virtual TV_Event_Type get_event_type() const { return TV_EVENT_TYPE_TRANSPORT; }
    TV_Transport_Event() : TV_Event(), total_clocks_bitween_calls(PEAT_INVALID_CLOCK), num_calls(PEAT_INVALID_SIZE) {}
    PEAT_Bool read_transport_event(PEAT_Rank r, const String_Split &transport_string);
    virtual bool is_mpi() const { return false; }
    virtual bool is_omp() const { return false; }
    virtual bool is_gpu() const { return false; }
    virtual bool is_transport() const { return true; }
};

struct TV_Message {
    TV_Event *from;
    TV_Event *to;
    PEAT_Rank rank;
    PEAT_UID index;
    TV_Pen_Message_Type msg_type;
    TV_Message() : from(NULL), to(NULL), rank(PEAT_ERROR_INVALID_PARAM), index(PEAT_INVALID_INDEX), msg_type(TV_PEN_MESSAGE_TYPE_NONE) {};
};

#endif
