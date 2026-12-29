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

#include "pet_bind.h"
#include "file_io.h"
#include "utils.h"
#include <cstdio>
#include <unistd.h>

struct Lock { // of one bind file, for the time of a lookup
    PEAT_Mutex &mutex;
    explicit Lock(PEAT_Mutex &m) : mutex(m) { mutex.lock(); }
    ~Lock() { mutex.unlock(); }
};

void PET_Bind_Store::parse_line(Bind_File &file, PEAT_Rank rank, int id_columns)
{
    const String_Split &line = file.line;
    if (line.size() < 2)
        return;
    PEAT_Record_Type type = PEAT_RT_Remark;
    extract(type, line.at(0));
    switch (type) {
    // every record named in a line is its ids followed by its init ids (peat_bind_ids_string)
    case PEAT_RT_Bind_Peer: { // func_A:rank_A:idsA:initA:func_B:rank_B:idsB:initB:size - both sides at phase[1] (the post); see P2PAL::print_P2PF
        PEAT_Rank rank_a = PEAT_ERROR_INVALID_PARAM;
        extract(rank_a, line.at(2));
        PEAT_Event_IDs ids_a, init_a;
        int pos = peat_bind_ids_parse(line, 3, id_columns, ids_a, init_a);
        PEAT_Rank rank_b = PEAT_ERROR_INVALID_PARAM;
        extract(rank_b, line.at(pos + 1));
        PEAT_Event_IDs ids_b, init_b;
        int pos_b = peat_bind_ids_parse(line, pos + 2, id_columns, ids_b, init_b);
        const PET_Bind_Key key_a(rank_a, ids_a, init_a), key_b(rank_b, ids_b, init_b);
        // the line is always sender-half:receiver-half (see P2PAL::print_bind); never symmetric
        file.send_peer_map[key_a] = key_b;
        file.recv_peer_map[key_b] = key_a;
        PEAT_LNum size = PEAT_INVALID_SIZE;
        if (pos_b < (int)line.size()) // pos_b: the field after init_b
            extract(size, line.at(pos_b));
        file.recv_send_info[key_b] = std::make_pair(global_func_id.idx_by_name(line.at(1)), size);
        file.peer_count++;
    } break;
    case PEAT_RT_Bind_Initiation: // init -> a start of it: the started operations are named by (start, init) themselves
        file.initiation_count++;
        break;
    case PEAT_RT_Bind_Completion:
    case PEAT_RT_Bind_Destroying: { // func_A:idsA:initA:func_B:idsB:initB (both records belong to this rank)
        PEAT_Event_IDs ids_a, init_a;
        int pos = peat_bind_ids_parse(line, 2, id_columns, ids_a, init_a);
        PEAT_Event_IDs ids_b, init_b;
        peat_bind_ids_parse(line, pos + 1, id_columns, ids_b, init_b);
        const PET_Bind_Key key_a(rank, ids_a, init_a), key_b(rank, ids_b, init_b);
        file.completion_map[key_a] = key_b; // A is the initiator/request: B completes it
        file.completion_count++;
    } break;
    case PEAT_RT_Bind_Probe: { // func_P:idsP:initP:func_R:idsR:initR (both records belong to this rank)
        PEAT_Event_IDs ids_p, init_p;
        int pos = peat_bind_ids_parse(line, 2, id_columns, ids_p, init_p);
        PEAT_Event_IDs ids_r, init_r;
        peat_bind_ids_parse(line, pos + 1, id_columns, ids_r, init_r);
        const PET_Bind_Key key_p(rank, ids_p, init_p);
        file.probe_map[key_p] = PET_Bind_Key(rank, ids_r, init_r);
        file.probe_recv_func[key_p] = global_func_id.idx_by_name(line.at(pos)); // pos: the field after init_p
    } break;
    case PEAT_RT_Bind_Collective: { // func:(rank:ids:init)*
        std::vector<PET_Bind_Key> members;
        for (int i = 2; i + 2 * id_columns < (int)line.size();) {
            PEAT_Rank member_rank = PEAT_ERROR_INVALID_PARAM;
            extract(member_rank, line.at(i));
            PEAT_Event_IDs member_ids, member_init;
            i = peat_bind_ids_parse(line, i + 1, id_columns, member_ids, member_init);
            members.push_back(PET_Bind_Key(member_rank, member_ids, member_init));
        }
        file.collectives.push_back(members);
        for (size_t i = 0; i < members.size(); i++)
            file.collective_index[members[i]] = --file.collectives.end();
        file.collective_count++;
    } break;
    default:
        break;
    }
}

PEAT_Bool PET_Bind_Store::read_line(Bind_File &file)
{
    for (; file.current < file.ranks.size(); file.current++) {
        const PEAT_Rank rank = file.ranks[file.current].first;
        try {
            if (file.input->read_lines(file.line, rank, ':')) {
                parse_line(file, rank, file.ranks[file.current].second);
                return true;
            }
        } catch (const std::exception &e) {
            peat_throw_error(("Can't read the bind file " + file.names.at(rank) + ": " + e.what() + "\nRun mat on the trace again.\n").c_str());
        }
    }
    return false;
}

PEAT_Bool PET_Bind_Store::read_mat_ranks(const PET_Parameters &globals)
{
    String_Split line;
    PEAT_Bool is_known = read_trace_info_line(globals.input_path, globals.trace_files, PEAT_RT_Mat_Ranks, line) && line.size() > 2;
    if (is_known) {
        int on_send = 0;
        extract(mat_ranks, line.at(1));
        extract(on_send, line.at(2));
        one_file = on_send != 0;
        if (mat_ranks < 1)
            peat_throw_error("Wrong number of mat processes in trace.info\n");
    }
    if (globals.mat_ranks > 0) {
        if (is_known && (mat_ranks != globals.mat_ranks || one_file != globals.mat_print_on_send) && 0 == globals.comm_rank) {
            fprintf(stderr, "WARNING: --mat-ranks=%d:%d is used, but trace.info tells %d:%d.\n", globals.mat_ranks, globals.mat_print_on_send ? 1 : 0,
                    mat_ranks, one_file ? 1 : 0);
        }
        mat_ranks = globals.mat_ranks;
        one_file = globals.mat_print_on_send;
        is_known = true;
    }
    return is_known;
}

void PET_Bind_Store::load(const PET_Parameters &globals, const Address_File_Storage &user_region_file, const std::vector<PEAT_Rank> &ranks, int verbose)
{
    const std::map<PEAT_Rank, std::string> names = get_file_names(globals.input_path, globals.trace_files, globals.bind_files, false);
    std::vector<PEAT_Rank> missing;
    const PEAT_Bool is_known = read_mat_ranks(globals);
    collective_calls.resize(ranks.size());
    for (size_t i = 0; i < ranks.size(); i++) {
        const std::map<PEAT_Rank, std::string>::const_iterator file = names.find(ranks[i]);
        if (file == names.end()) {
            missing.push_back(ranks[i]);
            continue;
        }
        Bind_File &bind_file = files[one_file ? 0 : ranks[i]];
        bind_file.ranks.push_back(std::make_pair(ranks[i], user_region_file.get_id_columns(ranks[i])));
        bind_file.names[ranks[i]] = file->second;
    }
    for (std::map<PEAT_Rank, Bind_File>::iterator it = files.begin(); it != files.end(); ++it)
        it->second.input = new File_Storage_GZ(it->second.names, PEAT_FIO_FLAG_READ | PEAT_FIO_FLAG_LAZY | PEAT_FIO_FLAG_ICLOSE, NULL, verbose);
    if (!is_known && !files.empty() && 0 == globals.comm_rank) {
        fprintf(stderr, "WARNING: %s.trace.info in %s does not tell how mat has been run: 1 MPI rank without --print_on_send is assumed. If it was not so, calls are not matched: rerun with --mat-ranks=<MPI ranks of mat>:<1 with --print_on_send, else 0>.\n",
                globals.trace_files.c_str(), globals.input_path.c_str());
    }
    if (!missing.empty() && 0 == globals.comm_rank) {
        fprintf(stderr, "WARNING: no bind files %s%s.<rank> in %s for %zu of %zu ranks, the first is %d. Has mat been run on this trace? Without them the calls of these ranks are not matched.\n",
                globals.trace_files.c_str(), globals.bind_files.c_str(), globals.input_path.c_str(), missing.size(), ranks.size(), missing.front());
    }
}

void PET_Bind_Store::print_stats(FILE *fp) const
{
    PEAT_LNum peers = 0, completions = 0, initiations = 0, colls = 0, read_ahead[PEAT_RT_Bind_Destroying - PEAT_RT_Bind_Collective + 1] = {};
    for (std::map<PEAT_Rank, Bind_File>::const_iterator it = files.begin(); it != files.end(); ++it) {
        peers += it->second.peer_count;
        completions += it->second.completion_count;
        initiations += it->second.initiation_count;
        colls += it->second.collective_count;
        for (int i = 0; i <= PEAT_RT_Bind_Destroying - PEAT_RT_Bind_Collective; i++)
            read_ahead[i] += it->second.read_ahead[i];
    }
    fprintf(fp, "Bind store: peers=%lld completions=%lld initiations=%lld collectives=%lld\n", (long long)peers, (long long)completions, (long long)initiations, (long long)colls);
    fprintf(fp, "Bind store, lookups of what is not in the files: collectives=%lld peers=%lld probes=%lld completions=%lld\n",
            (long long)read_ahead[0], (long long)read_ahead[PEAT_RT_Bind_Peer - PEAT_RT_Bind_Collective],
            (long long)read_ahead[PEAT_RT_Bind_Probe - PEAT_RT_Bind_Collective], (long long)read_ahead[PEAT_RT_Bind_Completion - PEAT_RT_Bind_Collective]);
    size_t left[5] = {};
    for (std::map<PEAT_Rank, Bind_File>::const_iterator it = files.begin(); it != files.end(); ++it) {
        left[0] += it->second.collectives.size();
        left[1] += it->second.send_peer_map.size();
        left[2] += it->second.recv_peer_map.size();
        left[3] += it->second.probe_map.size();
        left[4] += it->second.completion_map.size();
    }
    fprintf(fp, "Bind store, not dropped: collectives=%zu sends=%zu receives=%zu probes=%zu completions=%zu\n", left[0], left[1], left[2], left[3], left[4]);
}

PET_Bind_Store::Bind_File *PET_Bind_Store::get_file(PEAT_Rank rank)
{
    std::map<PEAT_Rank, Bind_File>::iterator it = files.find(one_file ? 0 : rank);
    return it == files.end() ? NULL : &it->second;
}

PEAT_Rank PET_Bind_Store::collective_file_rank(PEAT_Rank rank, PEAT_MPI_Comm comm, PEAT_MPI_Func_ID func_id, PEAT_Rank lowest_member)
{
    if (mat_ranks == 1)
        return lowest_member;
    int &calls = collective_calls.at(rank)[std::make_pair(comm, func_id)];
    const PEAT_Rank process = calls;
    calls = (calls + 1) % mat_ranks;
    return process; // the ranks of a mat process are process, process + mat_ranks, ...
}

const PET_Bind_Key *PET_Bind_Store::find_send_peer(const PET_Bind_Key &key, PEAT_Rank receiver)
{
    Bind_File *file = get_file(receiver);
    if (file == NULL)
        return NULL;
    Lock guard(file->lock);
    std::map<PET_Bind_Key, PET_Bind_Key>::const_iterator it;
    while ((it = file->send_peer_map.find(key)) == file->send_peer_map.end()) {
        if (!read_line(*file)) {
            file->read_ahead[PEAT_RT_Bind_Peer - PEAT_RT_Bind_Collective]++;
            return NULL;
        }
    }
    return &it->second;
}

const PET_Bind_Key *PET_Bind_Store::find_recv_peer(const PET_Bind_Key &key)
{
    Bind_File *file = get_file(key.rank);
    if (file == NULL)
        return NULL;
    Lock guard(file->lock);
    std::map<PET_Bind_Key, PET_Bind_Key>::const_iterator it;
    while ((it = file->recv_peer_map.find(key)) == file->recv_peer_map.end()) {
        if (!read_line(*file)) {
            file->read_ahead[PEAT_RT_Bind_Peer - PEAT_RT_Bind_Collective]++;
            return NULL;
        }
    }
    return &it->second;
}

const PET_Bind_Key *PET_Bind_Store::find_completion(const PET_Bind_Key &key)
{
    Bind_File *file = get_file(key.rank);
    if (file == NULL)
        return NULL;
    Lock guard(file->lock);
    std::map<PET_Bind_Key, PET_Bind_Key>::const_iterator it;
    while ((it = file->completion_map.find(key)) == file->completion_map.end()) {
        if (!read_line(*file)) {
            file->read_ahead[PEAT_RT_Bind_Completion - PEAT_RT_Bind_Collective]++;
            return NULL;
        }
    }
    return &it->second;
}

const std::vector<PET_Bind_Key> *PET_Bind_Store::find_collective(const PET_Bind_Key &key, PEAT_Rank file_rank)
{
    Bind_File *file = get_file(file_rank);
    if (file == NULL)
        return NULL;
    Lock guard(file->lock);
    std::map<PET_Bind_Key, std::list<std::vector<PET_Bind_Key>>::iterator>::const_iterator it;
    while ((it = file->collective_index.find(key)) == file->collective_index.end()) {
        if (!read_line(*file)) {
            file->read_ahead[PEAT_RT_Bind_Collective - PEAT_RT_Bind_Collective]++;
            return NULL;
        }
    }
    return &*it->second; // one list for all members: compared by address
}

const PET_Bind_Key *PET_Bind_Store::find_probe_recv(const PET_Bind_Key &key, PEAT_MPI_Func_ID *recv_func_id)
{
    Bind_File *file = get_file(key.rank);
    if (file == NULL)
        return NULL;
    Lock guard(file->lock);
    std::map<PET_Bind_Key, PET_Bind_Key>::const_iterator it;
    while ((it = file->probe_map.find(key)) == file->probe_map.end()) {
        if (!read_line(*file)) {
            file->read_ahead[PEAT_RT_Bind_Probe - PEAT_RT_Bind_Collective]++;
            return NULL;
        }
    }
    if (recv_func_id)
        *recv_func_id = file->probe_recv_func.at(key);
    return &it->second;
}

PEAT_Bool PET_Bind_Store::find_send_info(const PET_Bind_Key &key, PEAT_MPI_Func_ID &send_func_id, PEAT_LNum &size)
{
    Bind_File *file = get_file(key.rank);
    if (file == NULL)
        return false;
    Lock guard(file->lock);
    std::map<PET_Bind_Key, std::pair<PEAT_MPI_Func_ID, PEAT_LNum>>::const_iterator it;
    while ((it = file->recv_send_info.find(key)) == file->recv_send_info.end()) {
        if (!read_line(*file)) {
            file->read_ahead[PEAT_RT_Bind_Peer - PEAT_RT_Bind_Collective]++;
            return false;
        }
    }
    send_func_id = it->second.first;
    size = it->second.second;
    return true;
}

void PET_Bind_Store::drop_send(const PET_Bind_Key &key, PEAT_Rank receiver)
{
    Bind_File *file = get_file(receiver);
    if (file == NULL)
        return;
    Lock guard(file->lock);
    file->send_peer_map.erase(key);
}

void PET_Bind_Store::drop_operation(const PET_Bind_Key &key)
{
    Bind_File *file = get_file(key.rank);
    if (file == NULL)
        return;
    Lock guard(file->lock);
    file->recv_peer_map.erase(key);
    file->recv_send_info.erase(key);
    file->completion_map.erase(key);
}

void PET_Bind_Store::drop_probe(const PET_Bind_Key &key)
{
    Bind_File *file = get_file(key.rank);
    if (file == NULL)
        return;
    Lock guard(file->lock);
    file->probe_map.erase(key);
    file->probe_recv_func.erase(key);
}

void PET_Bind_Store::drop_collective(const std::vector<PET_Bind_Key> *members, PEAT_Rank file_rank)
{
    Bind_File *file = get_file(file_rank);
    if (file == NULL || members->empty())
        return;
    Lock guard(file->lock);
    const std::list<std::vector<PET_Bind_Key>>::iterator call = file->collective_index.at(members->front());
    for (size_t i = 0; i < call->size(); i++)
        file->collective_index.erase((*call)[i]);
    file->collectives.erase(call);
}
