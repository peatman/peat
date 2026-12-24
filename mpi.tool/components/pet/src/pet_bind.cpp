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

void PET_Bind_Store::parse_rank_file(const std::string &file_name, PEAT_Rank rank, int id_columns, int verbose)
{
    std::map<PEAT_Rank, std::string> one_file;
    one_file[rank] = file_name;
    File_Storage_GZ bind_file(one_file, PEAT_FIO_FLAG_READ | PEAT_FIO_FLAG_LAZY | PEAT_FIO_FLAG_ICLOSE, NULL, verbose);
    String_Split line;
    while (bind_file.read_lines(line, rank, ':')) {
        if (line.size() < 2)
            continue;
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
            send_peer_map[key_a] = key_b;
            recv_peer_map[key_b] = key_a;
            PEAT_LNum size = PEAT_INVALID_SIZE;
            if (pos_b < (int)line.size()) // pos_b: the field after init_b
                extract(size, line.at(pos_b));
            recv_send_info[key_b] = std::make_pair(global_func_id.idx_by_name(line.at(1)), size);
            peer_count++;
        } break;
        case PEAT_RT_Bind_Initiation: // init -> a start of it: the started operations are named by (start, init) themselves
            initiation_count++;
            break;
        case PEAT_RT_Bind_Completion:
        case PEAT_RT_Bind_Destroying: { // func_A:idsA:initA:func_B:idsB:initB (both records belong to this rank)
            PEAT_Event_IDs ids_a, init_a;
            int pos = peat_bind_ids_parse(line, 2, id_columns, ids_a, init_a);
            PEAT_Event_IDs ids_b, init_b;
            peat_bind_ids_parse(line, pos + 1, id_columns, ids_b, init_b);
            const PET_Bind_Key key_a(rank, ids_a, init_a), key_b(rank, ids_b, init_b);
            completion_map[key_a] = key_b; // A is the initiator/request: B completes it
            completed_map[key_b].push_back(key_a); // B is the completion: it completes A, and may be more
            completion_count++;
        } break;
        case PEAT_RT_Bind_Probe: { // func_P:idsP:initP:func_R:idsR:initR (both records belong to this rank)
            PEAT_Event_IDs ids_p, init_p;
            int pos = peat_bind_ids_parse(line, 2, id_columns, ids_p, init_p);
            PEAT_Event_IDs ids_r, init_r;
            peat_bind_ids_parse(line, pos + 1, id_columns, ids_r, init_r);
            const PET_Bind_Key key_p(rank, ids_p, init_p);
            probe_map[key_p] = PET_Bind_Key(rank, ids_r, init_r);
            probe_recv_func[key_p] = global_func_id.idx_by_name(line.at(pos)); // pos: the field after init_p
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
            for (size_t i = 0; i < members.size(); i++)
                collective_index[members[i]] = collectives.size();
            collectives.push_back(members);
            collective_count++;
        } break;
        default:
            break;
        }
    }
}

void PET_Bind_Store::load(const Global_Parameters &globals, const Address_File_Storage &user_region_file, const std::vector<PEAT_Rank> &ranks, int verbose)
{
    const std::map<PEAT_Rank, std::string> files = get_file_names(globals.input_path, globals.trace_files, globals.bind_files, false);
    std::vector<PEAT_Rank> missing;
    for (size_t i = 0; i < ranks.size(); i++) {
        const std::map<PEAT_Rank, std::string>::const_iterator file = files.find(ranks[i]);
        if (file == files.end()) {
            missing.push_back(ranks[i]);
            continue;
        }
        try {
            parse_rank_file(file->second, ranks[i], user_region_file.get_id_columns(ranks[i]), verbose);
        } catch (const std::exception &e) {
            peat_throw_error(("Can't read the bind file " + file->second + ": " + e.what() + "\nRun mat on the trace again.\n").c_str());
        }
    }
    if (!missing.empty() && 0 == globals.comm_rank) {
        fprintf(stderr, "WARNING: no bind files %s%s.<rank> in %s for %zu of %zu ranks, the first is %d. Has mat been run on this trace? Without them the calls of these ranks are not matched.\n",
                globals.trace_files.c_str(), globals.bind_files.c_str(), globals.input_path.c_str(), missing.size(), ranks.size(), missing.front());
    }
}

void PET_Bind_Store::print_stats(FILE *fp) const
{
    fprintf(fp, "Bind store: peers=%lld completions=%lld initiations=%lld collectives=%lld\n",
            (long long)peer_count, (long long)completion_count, (long long)initiation_count, (long long)collective_count);
}

const PET_Bind_Key *PET_Bind_Store::find_send_peer(const PET_Bind_Key &key) const
{
    std::map<PET_Bind_Key, PET_Bind_Key>::const_iterator it = send_peer_map.find(key);
    return it == send_peer_map.end() ? NULL : &it->second;
}

const PET_Bind_Key *PET_Bind_Store::find_recv_peer(const PET_Bind_Key &key) const
{
    std::map<PET_Bind_Key, PET_Bind_Key>::const_iterator it = recv_peer_map.find(key);
    return it == recv_peer_map.end() ? NULL : &it->second;
}

const PET_Bind_Key *PET_Bind_Store::find_completion(const PET_Bind_Key &key) const
{
    std::map<PET_Bind_Key, PET_Bind_Key>::const_iterator it = completion_map.find(key);
    return it == completion_map.end() ? NULL : &it->second;
}

const PET_Bind_Key *PET_Bind_Store::find_completed_event(const PET_Bind_Key &key) const
{
    const std::vector<PET_Bind_Key> *keys = find_completed_events(key);
    return keys ? &keys->back() : NULL;
}

const std::vector<PET_Bind_Key> *PET_Bind_Store::find_completed_events(const PET_Bind_Key &key) const
{
    std::map<PET_Bind_Key, std::vector<PET_Bind_Key>>::const_iterator it = completed_map.find(key);
    return it == completed_map.end() ? NULL : &it->second;
}

const std::vector<PET_Bind_Key> *PET_Bind_Store::find_collective(const PET_Bind_Key &key) const
{
    std::map<PET_Bind_Key, size_t>::const_iterator it = collective_index.find(key);
    return it == collective_index.end() ? NULL : &collectives[it->second]; // one list for all members: compared by address
}

const PET_Bind_Key *PET_Bind_Store::find_probe_recv(const PET_Bind_Key &key, PEAT_MPI_Func_ID *recv_func_id) const
{
    std::map<PET_Bind_Key, PET_Bind_Key>::const_iterator it = probe_map.find(key);
    if (it == probe_map.end())
        return NULL;
    if (recv_func_id)
        *recv_func_id = probe_recv_func.at(it->first);
    return &it->second;
}

PEAT_Bool PET_Bind_Store::find_send_info(const PET_Bind_Key &key, PEAT_MPI_Func_ID &send_func_id, PEAT_LNum &size) const
{
    std::map<PET_Bind_Key, std::pair<PEAT_MPI_Func_ID, PEAT_LNum>>::const_iterator it = recv_send_info.find(key);
    if (it == recv_send_info.end())
        return false;
    send_func_id = it->second.first;
    size = it->second.second;
    return true;
}
