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

#include "file_io.h"
#include "pet_parameters.h"
#include "pet_types.h"
#include <list>
#include <map>
#include <string>
#include <vector>

/* Identity of one trace record for bind-file lookups: (rank, full id path, init id path). Mirrors PET_Event_Definition
   (pet_core.h) but doesn't need a thread id, since a bind file line always names a specific record unambiguously.
   An operation started by MPI_Start(all) is named by the start's ids and the ids of the MPI_*_init it was started from
   (one start may start several); init_ids is empty for any other record (see peat_bind_ids_string). */
struct PET_Bind_Key {
    PEAT_Rank rank;
    PEAT_Event_IDs ids;
    PEAT_Event_IDs init_ids;
    PET_Bind_Key() : rank(PEAT_ERROR_INVALID_PARAM) {}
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

/* Serves the tractor_t.bind.<rank>.out.gz files mat writes (peer/completion/collective relationships, computed once,
   offline, over the whole trace) as direct (rank,ids) lookups: pet binds peers, completions and collectives by them.
   A file is read on demand: a lookup reads it up to the line it needs, what was passed stays for the lookups to come. A
   line that is not there costs reading to the end of the file, so do not look for what mat never binds.
   What is read is dropped with the record that asks for it (drop_*), it must not be looked up again after that.
   Which file has a line: a pair - its receiver's; a completion, a probe - the one of the rank itself; a collective - see
   collective_file_rank(). The answer never depends on how far another thread has read. */
class PET_Bind_Store
{
    struct Bind_File { // one file and all that is read from it
        PEAT_Mutex lock;
        std::vector<std::pair<PEAT_Rank, int>> ranks; // rank and its id_columns: one file, all of them with --print_on_send
        std::map<PEAT_Rank, std::string> names;
        File_Storage_GZ *input = NULL;
        size_t current = 0; // in ranks
        String_Split line;
        /* mat's Bind_Peer line is always "sender-half : receiver-half" (see P2PAL::print_bind), never symmetric.
           A plain send/recv record appears in only one of these maps, consistently. A sendrecv (TaR) record
           shares one (rank,ids) for both roles - its send-half and receive-half are matched independently by
           mat - so it legitimately gets an entry in *both* maps under the same key: send_peer_map for who it
           sends to, recv_peer_map for who it receives from. */
        std::map<PET_Bind_Key, PET_Bind_Key> send_peer_map; // this record is the sender-half of some line: who receives it
        std::map<PET_Bind_Key, PET_Bind_Key> recv_peer_map; // this record is the receiver-half of some line: who sends to it
        std::map<PET_Bind_Key, PET_Bind_Key> completion_map;  // initiator/request -> the record that completes it (Bind_Completion/Destroying)
        std::list<std::vector<PET_Bind_Key>> collectives;    // every member of each collective call (Bind_Collective), one list per call; their addresses are kept by the callers
        std::map<PET_Bind_Key, std::list<std::vector<PET_Bind_Key>>::iterator> collective_index; // any member -> its call in collectives
        std::map<PET_Bind_Key, PET_Bind_Key> probe_map;      // probe -> the receive (same rank) that got the message it saw (Bind_Probe)
        std::map<PET_Bind_Key, PEAT_MPI_Func_ID> probe_recv_func; // probe -> that receive's function
        std::map<PET_Bind_Key, std::pair<PEAT_MPI_Func_ID, PEAT_LNum>> recv_send_info; // receiver-half -> its sender's function and the size (Bind_Peer)
        PEAT_LNum peer_count = 0, completion_count = 0, initiation_count = 0, collective_count = 0;
        PEAT_LNum read_ahead[PEAT_RT_Bind_Destroying - PEAT_RT_Bind_Collective + 1] = {}; // lookups by the kind of the line that ended at the end of the file
        ~Bind_File() { delete input; }
    };
    std::map<PEAT_Rank, Bind_File> files; // no file is added after load(): looked up without a lock
    int mat_ranks;
    PEAT_Bool one_file; // --print_on_send: the lines of a rank's receives may be in any file, all of them are read as one
    /* how many calls of (communicator, function) the rank has made, modulo mat_ranks: mat gives them to its processes
       in turn (Collectives::send_collective). A rank is read by one thread at a time. */
    std::vector<std::map<std::pair<PEAT_MPI_Comm, PEAT_MPI_Func_ID>, int>> collective_calls;

  public:
    PET_Bind_Store() : mat_ranks(1), one_file(false) {}
    /* Finds the <trace_files>.bind.<rank> files in <input_path> for every rank in ranks (mat writes them next to the
       trace unless it runs with -f/--full) and what trace.info tells of mat. Missing files are reported and are not an
       error, an unreadable one is.
       user_region_file supplies each rank's id_columns (see Address_File_Storage::get_id_columns). */
    void load(const PET_Parameters &globals, const Address_File_Storage &user_region_file, const std::vector<PEAT_Rank> &ranks, int verbose);
    int get_mat_ranks() const { return mat_ranks; }
    PEAT_Bool is_one_file() const { return one_file; }
    void print_stats(FILE *fp) const; // of what is read so far

    /* Whose file has the line of this collective call: the one of its lowest member, with several mat processes the
       first file of the process that got it. To be called once for every record, in the order of the trace. */
    PEAT_Rank collective_file_rank(PEAT_Rank rank, PEAT_MPI_Comm comm, PEAT_MPI_Func_ID func_id, PEAT_Rank lowest_member);

    const PET_Bind_Key *find_send_peer(const PET_Bind_Key &key, PEAT_Rank receiver); // this record sends to the receiver: which record receives it
    const PET_Bind_Key *find_recv_peer(const PET_Bind_Key &key); // this record receives: who sends to it
    const PET_Bind_Key *find_completion(const PET_Bind_Key &key);      // this record is the initiator: what completes it
    const std::vector<PET_Bind_Key> *find_collective(const PET_Bind_Key &key, PEAT_Rank file_rank); // file_rank: collective_file_rank()
    const PET_Bind_Key *find_probe_recv(const PET_Bind_Key &key, PEAT_MPI_Func_ID *recv_func_id = NULL); // this record is a probe: the receive of its message
    // this record receives: the function of the record sending to it and the message size, known even after that record is gone
    PEAT_Bool find_send_info(const PET_Bind_Key &key, PEAT_MPI_Func_ID &send_func_id, PEAT_LNum &size);

    void drop_send(const PET_Bind_Key &key, PEAT_Rank receiver); // the record that sends is gone
    void drop_operation(const PET_Bind_Key &key);  // a record is gone: its completion, its sender if it received
    void drop_probe(const PET_Bind_Key &key);
    void drop_collective(const std::vector<PET_Bind_Key> *members, PEAT_Rank file_rank); // all members of the call have left it

  private:
    Bind_File *get_file(PEAT_Rank rank);
    PEAT_Bool read_line(Bind_File &file); // the next line into the maps, false at the end; under the lock
    void parse_line(Bind_File &file, PEAT_Rank rank, int id_columns);
    /* The number of mat's ranks and its --print_on_send: --mat-ranks, else trace.info, else 1 rank without the key. True
       if it is known, not assumed. */
    PEAT_Bool read_mat_ranks(const PET_Parameters &globals);
};

#endif //__PET_BIND_H__
