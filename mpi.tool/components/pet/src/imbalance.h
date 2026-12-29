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

#ifndef __IMBALANCE_H__
#define __IMBALANCE_H__

#include "communicators.h"
#include "late_partners.h"
#include "pet_event.h"

/* The waits for late partners (late_partners.h) in the original run and in the estimated one. An operation is counted when all its
   members and the calls completing them are written: a record tells here what is needed of it then, it may be deleted before its
   partners are written.
   Whether an ordinary send of the original run waited for its receive is not known, only the synchronous ones are counted. In the
   estimated run a rendezvous send waits too. */
class PET_Imbalance
{
  public:
    enum Run { ORIGINAL, ESTIMATED, RUNS };
    struct Function_Cost {
        PEAT_Clock late = 0;   // the waits for late partners
        PEAT_Clock length = 0; // of the calls that could wait
    };
    PEAT_Late_Partners partners[RUNS];
    std::map<PEAT_MPI_Func_ID, Function_Cost> functions[RUNS];

    void enter_pair(const PET_ToR_Event &event); // MPI_Sendrecv: both of its pairs
    void enter_collective(const PET_Collective_Event &event, const std::map<PEAT_Rank, PET_Bind_Key> &members);
    void complete(const PET_Completion_Event &call, const std::set<PET_Event *> &operations);

  private:
    struct Calls {
        std::shared_ptr<PEAT_Late_Call> run[RUNS];
    };
    struct Member {
        PEAT_Rank rank;
        PEAT_MPI_Func_ID func_id;
        PEAT_Clock entered[RUNS];
        PEAT_Bool waits[RUNS];
        Calls calls; // that completed it; none: it is not known when it was over
    };
    struct Operation {
        size_t size = 0;               // the number of members
        size_t ready = 0;              // of them with their calls
        std::map<int, Member> members; // a collective: [rank], a pair: [SENDER], [RECEIVER]
        PEAT_Bool is_collective = false;
        PEAT_MPI_Comm comm = 0;
        PEAT_Rank root = PEAT_ERROR_INVALID_PARAM;
    };
    enum { SENDER, RECEIVER };
    typedef std::pair<PET_Bind_Key, int> Place;            // an operation and the member of it
    std::map<PET_Bind_Key, Operation> operations;          // [the send of the pair, the first member of the collective]
    std::map<PET_Bind_Key, std::vector<Place>> incomplete; // [a nonblocking operation]: its places

    static Member make_member(const PET_Event &event);
    static Calls make_calls(const PET_Event &call, const PET_Bind_Key &key);
    void enter(const PET_Event &event, const std::vector<std::pair<Place, Member>> &places);
    void set_ready(const Place &place, const Communicators &comms);
    void count_pair(const Operation &operation);
    void count_collective(const Operation &operation, const Communicators &comms);
    void add(int run, const Member &member, PEAT_Rank partner, PEAT_Clock entered);
};

#endif // __IMBALANCE_H__
