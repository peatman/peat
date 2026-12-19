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

#ifndef __PET_BIND_H__
#define __PET_BIND_H__

#include "common_types.h"
#include <map>
#include <vector>

/* Identity of one trace record for bind-file lookups: (rank, full id path, init id path). Mirrors PET_Event_Definition
   (pet_core.h) but doesn't need a thread id, since a bind file line always names a specific record unambiguously.
   An operation started by MPI_Start(all) is named by the start's ids and the ids of the MPI_*_init it was started from
   (one start may start several); init_ids is empty for any other record (see peat_bind_ids_string). */
struct PET_Bind_Key {
    PEAT_Rank rank;
    PEAT_Event_IDs ids;
    PEAT_Event_IDs init_ids;
    PET_Bind_Key() : rank(-1) {}
    PET_Bind_Key(PEAT_Rank r, const PEAT_Event_IDs &i, const PEAT_Event_IDs &init) : rank(r), ids(i), init_ids(init) {}
    PEAT_Bool operator<(const PET_Bind_Key &rhs) const
    {
        if (rank != rhs.rank)
            return rank < rhs.rank;
        if (ids != rhs.ids)
            return ids < rhs.ids;
        return init_ids < rhs.init_ids;
    }
    PEAT_Bool valid() const { return rank >= 0 && !ids.empty() && ids[0] >= 0; }
};

/* Reads the tractor_t.bind.<rank>.out.gz files mat writes (peer/completion/collective relationships,
   computed once, offline, over the whole trace) and serves them as direct (rank,ids) lookups: pet binds
   peers, completions and collectives by them. */
class PET_Bind_Store
{
    /* mat's Bind_Peer line is always "sender-half : receiver-half" (see P2PAL::print_bind), never symmetric.
       A plain send/recv record appears in only one of these maps, consistently. A sendrecv (TaR) record
       shares one (rank,ids) for both roles - its send-half and receive-half are matched independently by
       mat - so it legitimately gets an entry in *both* maps under the same key: send_peer_map for who it
       sends to, recv_peer_map for who it receives from. */
    std::map<PET_Bind_Key, PET_Bind_Key> send_peer_map; // this record is the sender-half of some line: who receives it
    std::map<PET_Bind_Key, PET_Bind_Key> recv_peer_map; // this record is the receiver-half of some line: who sends to it
    std::map<PET_Bind_Key, PET_Bind_Key> completion_map;  // initiator/request -> the record that completes it (Bind_Completion/Destroying)
    std::map<PET_Bind_Key, std::vector<PET_Bind_Key>> completed_map; // reverse of completion_map: completion record -> all it completes
    std::vector<std::vector<PET_Bind_Key>> collectives;  // every member of each collective call (Bind_Collective), one list per call
    std::map<PET_Bind_Key, size_t> collective_index;     // any member -> its call in collectives
    std::map<PET_Bind_Key, PET_Bind_Key> probe_map;      // probe -> the receive (same rank) that got the message it saw (Bind_Probe)
    std::map<PET_Bind_Key, PEAT_MPI_Func_ID> probe_recv_func; // probe -> that receive's function
    std::map<PET_Bind_Key, std::pair<PEAT_MPI_Func_ID, PEAT_LNum>> recv_send_info; // receiver-half -> its sender's function and the size (Bind_Peer)
    PEAT_Bool loaded;
    PEAT_LNum peer_count, completion_count, initiation_count, collective_count, parse_errors;

  public:
    PET_Bind_Store() : loaded(false), peer_count(0), completion_count(0), initiation_count(0), collective_count(0), parse_errors(0) {}
    /* Reads the <trace_files>.bind.<rank> files in <input_path> for every rank in ranks (mat writes them next to the
       trace unless it runs with -f/--full). Missing files are not an error: is_loaded()
       is only true once at least one bind file was found, so callers can fall back or report clearly.
       user_region_file supplies each rank's id_columns (see Address_File_Storage::get_id_columns). */
    void load(const Global_Parameters &globals, const Address_File_Storage &user_region_file, const std::vector<PEAT_Rank> &ranks, int verbose);
    PEAT_Bool is_loaded() const { return loaded; }
    void print_stats(FILE *fp) const;

    const PET_Bind_Key *find_send_peer(const PET_Bind_Key &key) const; // this record sends: who receives it
    const PET_Bind_Key *find_recv_peer(const PET_Bind_Key &key) const; // this record receives: who sends to it
    const PET_Bind_Key *find_completion(const PET_Bind_Key &key) const;      // this record is the initiator: what completes it
    const PET_Bind_Key *find_completed_event(const PET_Bind_Key &key) const; // this record is the completion of a single request: what it completes
    const std::vector<PET_Bind_Key> *find_completed_events(const PET_Bind_Key &key) const; // of any number of them
    const std::vector<PET_Bind_Key> *find_collective(const PET_Bind_Key &key) const;
    const PET_Bind_Key *find_probe_recv(const PET_Bind_Key &key, PEAT_MPI_Func_ID *recv_func_id = NULL) const; // this record is a probe: the receive of its message
    // this record receives: the function of the record sending to it and the message size, known even after that record is gone
    PEAT_Bool find_send_info(const PET_Bind_Key &key, PEAT_MPI_Func_ID &send_func_id, PEAT_LNum &size) const;

  private:
    void parse_rank_file(const Global_Parameters &globals, PEAT_Rank rank, int id_columns, int verbose);
};

#endif //__PET_BIND_H__
