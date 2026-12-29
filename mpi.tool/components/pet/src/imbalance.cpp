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

#include <algorithm>

#include "imbalance.h"
#include "pet_core.h"

PET_Imbalance::Member PET_Imbalance::make_member(const PET_Event &event)
{
    const PET_Event &call = event.starter_event ? *event.starter_event : event; // MPI_Start(all)
    Member member;
    member.rank = event.rank;
    member.func_id = event.func_id;
    member.entered[ORIGINAL] = call.get_core()->get_traced_time(call).in;
    member.entered[ESTIMATED] = call.e_time.mpi.in;
    member.waits[ORIGINAL] = member.waits[ESTIMATED] = true;
    return member;
}

PET_Imbalance::Calls PET_Imbalance::make_calls(const PET_Event &call, const PET_Bind_Key &key)
{
    const PEAT_Bool is_nested = call.nesting_level() > 0 || peat_ids_nested(key.ids);
    Calls calls;
    calls.run[ORIGINAL] = std::make_shared<PEAT_Late_Call>(call.rank, 0, is_nested, call.get_core()->get_traced_time(call));
    if (!call.get_core()->no_estimation())
        calls.run[ESTIMATED] = std::make_shared<PEAT_Late_Call>(call.rank, 0, is_nested, call.e_time.mpi);
    return calls;
}

void PET_Imbalance::enter_pair(const PET_ToR_Event &event)
{
    PET_Bind_Store &bind_store = event.get_core()->get_bind_store();
    const PET_Bind_Key key = event.bind_key();
    std::vector<std::pair<Place, Member>> places;
    if (event.check_tx()) {
        const PET_Bind_Key *const receiver = bind_store.find_send_peer(key, event.peer_rank);
        if (receiver && !(peat_ids_nested(key.ids) && peat_ids_nested(receiver->ids))) {
            Member member = make_member(event);
            member.waits[ORIGINAL] = global_func_id.check_property(event.func_id, PEAT_PROP_DATA_SYNC);
            member.waits[ESTIMATED] = member.waits[ORIGINAL] || event.is_rdv(PET_DIRECTION_TX);
            places.push_back(std::make_pair(Place(key, SENDER), member));
        }
    }
    if (event.check_rx()) {
        const PET_Bind_Key *const sender = bind_store.find_recv_peer(key);
        if (sender && !(peat_ids_nested(key.ids) && peat_ids_nested(sender->ids)))
            places.push_back(std::make_pair(Place(*sender, RECEIVER), make_member(event)));
    }
    if (places.empty())
        return;
#pragma omp critical(pet_imbalance) // the records are written by the threads of all nodes
    {
        for (const std::pair<Place, Member> &place : places)
            operations[place.first.first].size = 2;
        enter(event, places);
    }
}

void PET_Imbalance::enter_collective(const PET_Collective_Event &event, const std::map<PEAT_Rank, PET_Bind_Key> &members)
{
    const PET_Bind_Key &first = members.begin()->second;
    if (!PEAT_Collective_Partners::is_known(event.func_id) || peat_ids_nested(first.ids) || event.get_core()->get_comm()->is_intercommunicator(event.comm))
        return;
    const std::vector<std::pair<Place, Member>> places(1, std::make_pair(Place(first, event.rank), make_member(event)));
#pragma omp critical(pet_imbalance)
    {
        Operation &operation = operations[first];
        operation.size = members.size();
        operation.is_collective = true;
        operation.comm = event.comm;
        operation.root = (PEAT_Rank)event.root;
        enter(event, places);
    }
}

void PET_Imbalance::enter(const PET_Event &event, const std::vector<std::pair<Place, Member>> &places)
{
    const PET_Bind_Key key = event.bind_key();
    const PEAT_Bool is_completed_later = event.get_mpi_request() != 0 && event.get_completion() && !event.is_ended_by_local_call();
    Calls calls;
    if (event.get_mpi_request() == 0)
        calls = make_calls(event, key);
    for (const std::pair<Place, Member> &entry : places) {
        const Place &place = entry.first;
        Member &member = operations[place.first].members[place.second];
        member = entry.second;
        member.calls = calls;
        if (is_completed_later)
            incomplete[key].push_back(place);
        else
            set_ready(place, *event.get_core()->get_comm());
    }
}

void PET_Imbalance::complete(const PET_Completion_Event &call, const std::set<PET_Event *> &completed)
{
#pragma omp critical(pet_imbalance)
    {
        const Calls calls = make_calls(call, call.bind_key());
        if (!call.merged_calls.empty()) { // the original wait is the whole polling loop, without the work between the polls
            PET_Core &core = *call.get_core();
            std::vector<std::pair<PEAT_Clock, PEAT_Clock>> polls; // when they were in the library
            for (const PET_Completion_Event *poll : call.merged_calls) {
                const PEAT_Time_Event time = core.get_traced_time(*poll);
                polls.push_back(std::make_pair(time.in, time.out));
            }
            polls.push_back(std::make_pair(calls.run[ORIGINAL]->in, calls.run[ORIGINAL]->out));
            std::sort(polls.begin(), polls.end());
            for (size_t i = 1; i < polls.size(); i++) {
                const PEAT_Clock gap = polls[i].first - polls[i - 1].second;
                calls.run[ORIGINAL]->in -= polls[i - 1].second - polls[i - 1].first + (gap <= core.get_blank() ? gap : 0);
            }
        }
        for (const PET_Event *event : completed) {
            const std::map<PET_Bind_Key, std::vector<Place>>::iterator entry = incomplete.find(event->bind_key());
            if (entry == incomplete.end())
                continue;
            for (const Place &place : entry->second) {
                operations.at(place.first).members.at(place.second).calls = calls;
                set_ready(place, *call.get_core()->get_comm());
            }
            incomplete.erase(entry);
        }
    }
}

void PET_Imbalance::set_ready(const Place &place, const Communicators &comms)
{
    const std::map<PET_Bind_Key, Operation>::iterator entry = operations.find(place.first);
    Operation &operation = entry->second;
    if (++operation.ready < operation.size)
        return;
    if (operation.is_collective)
        count_collective(operation, comms);
    else
        count_pair(operation);
    operations.erase(entry);
}

void PET_Imbalance::count_pair(const Operation &operation)
{
    const Member &sender = operation.members.at(SENDER), &receiver = operation.members.at(RECEIVER);
    for (int run = 0; run < RUNS; run++) {
        add(run, sender, receiver.rank, receiver.entered[run]);
        add(run, receiver, sender.rank, sender.entered[run]);
    }
}

void PET_Imbalance::count_collective(const Operation &operation, const Communicators &comms)
{
    const std::vector<PEAT_Rank> ranks = comms.order_as_in_comm(operation.comm, operation.members);
    for (int run = 0; run < RUNS; run++) {
        std::vector<PEAT_Collective_Partners::Member> entered;
        for (const PEAT_Rank rank : ranks)
            entered.push_back(std::make_pair(rank, operation.members.at(rank).entered[run]));
        const PEAT_Collective_Partners collective(operation.members.begin()->second.func_id, operation.root, entered);
        for (size_t i = 0; i < ranks.size(); i++) {
            const Member &member = operation.members.at(ranks[i]);
            const PEAT_Late_Call *const call = member.calls.run[run].get();
            const PEAT_Collective_Partners::Member *const partner = call ? collective.find(i, call->out) : NULL;
            if (partner)
                add(run, member, partner->first, partner->second);
        }
    }
}

void PET_Imbalance::add(int run, const Member &member, PEAT_Rank partner, PEAT_Clock entered)
{
    if (!member.calls.run[run] || !member.waits[run])
        return;
    Function_Cost &cost = functions[run][member.func_id];
    partners[run].add(*member.calls.run[run], member.func_id, partner, entered, cost.late, cost.length);
}
