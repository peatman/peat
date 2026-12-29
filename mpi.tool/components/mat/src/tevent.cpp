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

#include "tevent.h"
#include "communicators.h"
#include "model_id.h"
#include "utils.h"

#include <assert.h>
#include <stdexcept>

Phase::Phase(Tractor_Event& t) : func_id(t.func_id), ids(t.ids), thread_id(t.thread_id), addrs(t.addrs), tsc_u_time(t.tsc_u_time), tsc_time(t.tsc_time) {}

void Tractor_Event::write_trace_line(File_Storage_GZ *out) const
{
    if (second_line) // shares the trace-specific line of the send part
        return;
    out->printf(rank, "%s:%lld:%lld:%lld:%lld", header_str().c_str(),
                tsc_time.mpi.in,
                tsc_time.mpi.out,
                tsc_time.pe.in,
                tsc_time.pe.out);
    for (PEAT_Num i = 0; i < addrs.size(); i++) {
        out->printf(rank, ":%lld", addrs.at(i));
    }
    out->printf(rank, "\n");
}

void Tractor_Event::write_params_line(File_Storage_GZ *out) const
{
    out->printf(rank, "%s:%zu:%zu:%zu", global_func_id.name_by_idx(func_id), params.size(), out_params.size(), extra_params.size());
    for (size_t p = 0; p < params.size(); p++) {
        out->printf(rank, ":%llx", params[p]);
    }
    for (size_t p = 0; p < out_params.size(); p++) {
        out->printf(rank, ":%llx", out_params[p]);
    }
    for (size_t p = 0; p < extra_params.size(); p++) {
        out->printf(rank, ":%llx", extra_params[p]);
    }
    out->printf(rank, "\n");
}

void Tractor_Event::get_extra_txrx(const String_Split &/*line*/, const Communicators * /*comm_store*/)
{

    /*
    const int block_main_event_info_length = 5;
    const int block_tsc_start = block_main_event_info_length;
    const int block_hw_start = block_tsc_start + comm_store->frames.at(rank).size_tsc_block;
    const int block_auxiliary_start = block_hw_start + comm_store->frames.at(rank).size_hw_block;
    PEAT_Signed_Num aux_fields_num = 0; extract(aux_fields_num, line.at(block_auxiliary_start));
    assert(aux_fields_num == 3);
    extract(P2P.peer, line.at(block_auxiliary_start + 1), 16);
    extract(P2P.tag, line.at(block_auxiliary_start+2), 16);
    extract(P2P.bytes, line.at(block_auxiliary_start+3), 16);
    */
}
Tractor_Event::Tractor_Event(const PEAT_Rank r, const String_Split &line_mpi, const String_Split &line_trace, const PEAT_Bool read_times, const PEAT_Num num_hwcs, const PEAT_Num num_addrs, Address_File_Storage *user_region_file, const Communicators * /*comm_store*/, const Model_ID &model_id) : rank(r), num_children(0), level(0)
{
    // no need to check line.size() due line.at() throw an exception
    //  First read the record header (ids, thread, nesting)
    PEAT_Record_Header hdr;
    user_region_file->parse_record_header(hdr, line_trace, rank);
    ids = hdr.ids;
    thread_id = hdr.thread_id;
    level = hdr.level;
    num_children = hdr.num_children;
    const int b = hdr.payload;       // function name on the function-specific line, its parameters follow
    const int h = hdr.trace_payload; // first tsc on the trace-specific line
    func_id = model_id.get_function_id(line_mpi.at(b)); // names and the collector's numeric ids

    if (read_times) { // not in matching_only mode
        extract(tsc_time.func.in, line_trace.at(h), 10);
        extract(tsc_time.mpi.in, line_trace.at(h + 1), 10);
        extract(tsc_time.mpi.out, line_trace.at(h + 2), 10);
        extract(tsc_time.func.out, line_trace.at(h + 3), 10);
        tsc_time.mpi.out = tsc_time.func.out - tsc_time.mpi.out;
        for (int i = 0; i < static_cast<int>(num_addrs); i++) {
            PEAT_UID addr;
            extract(addr, line_trace.at(h + 4 + i));
            addrs.push_back(addr);
            // addrs.push_back(user_region_file->get_addr_by_id(rank, addr)->addr);
        }
        //  Hardware counters are following to addrs (num_hwcs)
        // memory info is 8 cells, since not widely used  skip for now
        PEAT_Num trace_size = static_cast<PEAT_Num>(line_trace.size());
        for (PEAT_Num i = h + 4 + num_hwcs + num_addrs; i < trace_size; i += 2) {
            PEAT_MPI_Memory_Buffer buf;
            if (strlen(line_trace.at(i)) > 0) { // bug in soe versions of tractor
                extract(buf.addr, line_trace.at(i), 16);
                extract(buf.size, line_trace.at(i + 1));
            }
            buffers.push_back(buf);
        }

#if 0
        assert(tsc_time.func.in >= 0);
        assert(tsc_time.mpi.in >= 0);
        assert(tsc_time.mpi.out >= 0);
        assert(tsc_time.func.out >= 0);
#else // correction instead of assert
        // no check of tsc_time.func.in: it is the step from the start of the previous record of the merged trace, negative
        // when a record of another thread started before the last nested record written (threads with nested records)
        assert(tsc_time.mpi.in >= 0);
        if (tsc_time.mpi.out < tsc_time.mpi.in)
            tsc_time.mpi.out = tsc_time.mpi.in;
        if (tsc_time.func.out < tsc_time.mpi.out)
            tsc_time.func.out = tsc_time.mpi.out;
#endif
    } else { // binding only: the start and the end of the call (relative, mat makes them absolute), for the request handles
        extract(tsc_u_time.func.in, line_trace.at(h), 10);
        extract(tsc_u_time.func.out, line_trace.at(h + 3), 10);
    }
    if (func_id == MPI_PCONTROL_ID) {
        extract(PControl.ctl, line_mpi.at(b + 1));
    }

    func_class = PEAT_PROP_CLASS_LOCAL; /* (default decision) */
    landbuf.buf_size = PEAT_INVALID_SIZE;
    landbuf.buf_count = PEAT_INVALID_SIZE;
    // class dependent part
    if (func_id >= MPI_START_FILE_GROUP && func_id < MPI_END_FILE_GROUP) {
        func_class = PEAT_PROP_CLASS_FIO;
        extract(MPIFIO.fh, line_mpi.at(b + 1), 16);
        extract(MPIFIO.comm, line_mpi.at(b + 2), 16);
        extract(MPIFIO.request, line_mpi.at(b + 3), 16);
        extract(MPIFIO.offset, line_mpi.at(b + 4), 10);
        extract(MPIFIO.bytes, line_mpi.at(b + 5), 10);
    }

    if (func_id >= MPI_START_BUFFERED_LOCAL_GROUP && func_id < MPI_END_BUFFERED_LOCAL_GROUP) {
        func_class = PEAT_PROP_CLASS_BUF_LOCAL;
        extract(landbuf.buf_count, line_mpi.at(b + 1));
        extract(landbuf.buf_size, line_mpi.at(b + 2));
    }
    if (((func_id >= MPI_START_COMM_COLLECTIVE_GROUP) && (func_id < MPI_END_COMM_COLLECTIVE_GROUP)) || (func_id == MPI_COMM_FREE_ID)) {
        func_class = PEAT_PROP_CLASS_COMM;
        extract(Comms.comm, line_mpi.at(b + 1), 16);
        extract(Comms.newcomm, line_mpi.at(b + 2), 16);
        extract(Comms.remote_comm, line_mpi.at(b + 3), 16);
        extract(Comms.request, line_mpi.at(b + 4), 16);
    }
    if (
        ((func_id >= MPI_P2P_TRANSFER_START) && (func_id < MPI_P2P_TRANSFER_END)) ||
        ((func_id >= MPI_P2P_PERSISTENT_INIT_START) && (func_id < MPI_P2P_PERSISTENT_INIT_END)) ||
        ((func_id >= MPI_PROBE_START) && (func_id < MPI_PROBE_END)) ||
        ((func_id >= MPI_P2P_COLL_TRANSFER_START) && (func_id < MPI_P2P_COLL_TRANSFER_END)) ||
        ((func_id >= MPI_P2P_COLL_PROBE_START) && (func_id < MPI_P2P_COLL_PROBE_END))) {
        extract(P2P.comm, line_mpi.at(b + 1), 16);
        extract(P2P.peer, line_mpi.at(b + 2)); // COMMWORLD based No need to translate
        extract(P2P.request, line_mpi.at(b + 3), 16);
        extract(P2P.message, line_mpi.at(b + 4), 16);
        extract(P2P.tag, line_mpi.at(b + 5));
        extract(P2P.transfered_bytes, line_mpi.at(b + 6));

        /*
        if(global_func_id.check_property(func_id, PEAT_PROP_PERSISTENT_REQUEST)) {
            pet_core->add_persistent_request(this);
        }*/
        if (((func_id >= MPI_PROBE_START) && (func_id < MPI_PROBE_END)) ||
            ((func_id >= MPI_P2P_COLL_PROBE_START) && (func_id < MPI_P2P_COLL_PROBE_END))) {
            func_class = PEAT_PROP_CLASS_PROBE;
        } else {
            func_class = PEAT_PROP_CLASS_P2P;
        }
    }
    if (func_id >= MPI_START_OSC_GROUP && func_id < MPI_END_OSC_GROUP) {
        func_class = PEAT_PROP_CLASS_OSC;
        extract(one_sided_comm.comm, line_mpi.at(b + 1), 16);
        extract(one_sided_comm.peer, line_mpi.at(b + 2)); // already rank-resolved
        extract(one_sided_comm.request, line_mpi.at(b + 3), 16);
        extract(one_sided_comm.window, line_mpi.at(b + 4), 16);
        extract(one_sided_comm.size, line_mpi.at(b + 5));
        extract(one_sided_comm.bytes, line_mpi.at(b + 6));
    }

    if (((func_id >= MPI_REQUEST_START) && (func_id < MPI_REQUEST_END)) ||
        ((func_id >= MPI_MISC_REQUEST_START) && (func_id < MPI_MISC_REQUEST_END)) ||
        ((func_id >= MPI_P2P_COLL_REQUEST_START) && (func_id < MPI_P2P_COLL_REQUEST_END))) {

        Requests.flag = false;
        Requests.is_part = false;

        extract(Requests.input_request_num, line_mpi.at(b + 1));
        extract(Requests.triggered_request_num, line_mpi.at(b + 2));
        extract(Requests.flag, line_mpi.at(b + 3));
        extract(Requests.buf, line_mpi.at(b + 4), 16);
        if (func_id == MPI_STARTALL_ID || func_id == MPI_START_ID || func_id == MPI_REQUEST_FREE_ID || func_id == MPI_CANCEL_ID) {
            for (int i = 0; i < static_cast<int>(Requests.input_request_num); i++) {
                PEAT_MPI_Request req;
                extract(req, line_mpi.at(b + 5 + i), 16);
                requests.push_back(req);
            }

        } else {
            for (int i = 0; i < static_cast<int>(Requests.input_request_num); i++) {
                PEAT_MPI_Request req;
                extract(req, line_mpi.at(b + 5 + i), 16);
                requests.push_back(req);
            }

            // 4 - tuples(index, tag, source, bytes)
            for (int i = 0; i < static_cast<int>(Requests.triggered_request_num); i++) {
                PEAT_MPI_R4Status status;
                extract(status.index, line_mpi.at(b + 5 + Requests.input_request_num + i * 4 + 0));
                extract(status.tag, line_mpi.at(b + 5 + Requests.input_request_num + i * 4 + 1));
                extract(status.src, line_mpi.at(b + 5 + Requests.input_request_num + i * 4 + 2));
                extract(status.bytes, line_mpi.at(b + 5 + Requests.input_request_num + i * 4 + 3));
                statuses.push_back(status);
            }
        }
        func_class = PEAT_PROP_CLASS_REQUEST;
    }
    if (func_id >= MPI_START_GENERAL_COLLECTIVE_GROUP && func_id < MPI_END_GENERAL_COLLECTIVE_GROUP) {
        // collectives      5  6  7  8  9  10 11
        extract(Collective.comm, line_mpi.at(b + 1), 16);
        extract(Collective.root, line_mpi.at(b + 2));
        extract(Collective.request, line_mpi.at(b + 3), 16);
        extract(Collective.rw_fields0, line_mpi.at(b + 4));
        extract(Collective.rw_fields1, line_mpi.at(b + 5));

        // PEAT_Message_Size size_msg_collective = -1;

        send_bytes.reserve(Collective.rw_fields0);
        recv_bytes.reserve(Collective.rw_fields1);

        for (PEAT_Signed_Num j = 0; j < Collective.rw_fields0; j++) {
            PEAT_Message_Size bytes;
            extract(bytes, line_mpi.at(b + 6 + j));
            send_bytes.push_back(bytes);
        }
        for (PEAT_Signed_Num j = 0; j < Collective.rw_fields1; j++) {
            PEAT_Message_Size bytes;
            extract(bytes, line_mpi.at(b + 6 + Collective.rw_fields0 + j));
            recv_bytes.push_back(bytes);
        }

        func_class = PEAT_PROP_CLASS_COLLECTIVE;
    }
    if (((func_id >= CL_START_GROUP) && (func_id < CL_END_GROUP)) || ((func_id >= ZE_START_GROUP) && (func_id < ZE_END_GROUP)) || ((func_id >= ACC_START_GROUP) && (func_id < ACC_END_GROUP)) || peat_is_cuda_func_id(func_id) || peat_is_llama_func_id(func_id)) { // llama.cpp: the GPU layout, but a local event
        if (!peat_is_llama_func_id(func_id))
            func_class = PEAT_PROP_CLASS_GPU;
        size_t num_params = 0, num_out_params = 0, num_extra_params = 0;
        extract(num_params, line_mpi.at(b + 1));
        params.resize(num_params);
        extract(num_out_params, line_mpi.at(b + 2));
        out_params.resize(num_out_params);
        extract(num_extra_params, line_mpi.at(b + 3));
        extra_params.resize(num_extra_params);
        for (size_t p = 0; p < num_params; p++) {
            extract(params[p], line_mpi.at(b + 4 + p), 16);
        }
        for (size_t p = 0; p < num_out_params; p++) {
            extract(out_params[p], line_mpi.at(b + 4 + num_params + p), 16);
        }
        for (size_t p = 0; p < num_extra_params; p++) {
            extract(extra_params[p], line_mpi.at(b + 4 + num_params + num_out_params + p), 16);
        }
    }
    if (func_id >= OMPT_START_GROUP && func_id < OMPT_END_GROUP) {
        func_class = PEAT_PROP_CLASS_OMPT;
        // tractor writes kind:endpoint:task_data:parallel_data:addr_id after the function id (tractor.cpp, OMPT group)
        OMPT.kind = PEAT_INVALID_INDEX;
        OMPT.endpoint = PEAT_INVALID_INDEX;
        OMPT.task_data = PEAT_INVALID_INDEX;
        OMPT.parallel_data = PEAT_INVALID_INDEX;
        OMPT.addr_id = PEAT_INVALID_INDEX;
        extract(OMPT.kind, line_mpi.at(b + 1));
        extract(OMPT.endpoint, line_mpi.at(b + 2));
        extract(OMPT.task_data, line_mpi.at(b + 3));
        extract(OMPT.parallel_data, line_mpi.at(b + 4));
        extract(OMPT.addr_id, line_mpi.at(b + 5));
    }
    if (read_times && func_class == PEAT_PROP_CLASS_LOCAL) {
        for (PEAT_Num i = b + 1; i < static_cast<PEAT_Num>(line_mpi.size()); i++) {
            function_fields += ":";
            function_fields += line_mpi.at(i);
        }
    }
}
 

std::string Phase::to_string() const
{
    return peat_format("{{{},{},{},{}}}", global_func_id.name_by_idx(func_id), peat_ids_string(ids), tsc_time.func.in, tsc_time.func.out);
}

std::string Tractor_Event::to_string() const
{
    std::string out = peat_format("r{} ", rank);
    switch (func_class) {
    case PEAT_PROP_CLASS_PROBE:
    case PEAT_PROP_CLASS_P2P:
        out += peat_format("comm:{} size:{} tag:{} peer:{} req:{} message:{}", P2P.comm, P2P.transfered_bytes, P2P.tag, P2P.peer, P2P.request, P2P.message);
        break;
    case PEAT_PROP_CLASS_REQUEST:
        out += peat_format("req_in:{} req_done:{} flag:{}", Requests.input_request_num, Requests.triggered_request_num, Requests.flag);
        break;
    case PEAT_PROP_CLASS_COLLECTIVE:
        out += peat_format("comm:{} size:{} rw_f0:{} rw_f1:{} root:{} req:{}", Collective.comm, Collective.bytes, Collective.rw_fields0, Collective.rw_fields1, Collective.root, Collective.request);
        break;
    case PEAT_PROP_CLASS_COMM:
        out += peat_format("comm:{} newcomm:{} remote_comm:{} req:{}", Comms.comm, Comms.newcomm, Comms.remote_comm, Comms.request);
        break;
    case PEAT_PROP_CLASS_OSC:
        out += peat_format("comm:{} size:{} peer:{} window:{} req:{}", one_sided_comm.comm, one_sided_comm.bytes, one_sided_comm.peer, one_sided_comm.window, one_sided_comm.request);
        break;
    case PEAT_PROP_CLASS_FIO:
        out += peat_format("comm:{} size:{} offset:{} fh:{} req:{}", MPIFIO.comm, MPIFIO.bytes, MPIFIO.offset, MPIFIO.fh, MPIFIO.request);
        break;
    default:
        break;
    }
    return out + peat_format(" requests:{} send_bytes:{} recv_bytes:{} phase:{}\n", peat_list_string(requests), peat_list_string(send_bytes), peat_list_string(recv_bytes), Phase::to_string());
}
