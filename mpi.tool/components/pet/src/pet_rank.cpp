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
#include <list>
#include <stdexcept>

#include <assert.h>
#include <limits.h>

#include "func_id.h"
#include "pet_event.h"
#include "pet_rank.h"
#include "utils.h"

#define P2PDELIM '|'

PEAT_LNum PET_Rank::total_transport_events = 0;
PEAT_LNum PET_Rank::total_transport_events_added = 0;
PEAT_LNum PET_Rank::total_transport_events_removed = 0;

void PET_Rank::collect_garbage()
{
    PEAT_Clock unused_before = 0; // the transport records of the events deleted, but none an event of another thread still needs
    for (std::vector<PET_Thread *>::iterator thread_it = threads.begin(); thread_it != threads.end(); ++thread_it) {
        PEAT_Clock deleted_clock = (*thread_it)->delete_processed_events();
        unused_before = __max__(deleted_clock, unused_before);
    }
    for (std::vector<PET_Thread *>::iterator thread_it = threads.begin(); thread_it != threads.end(); ++thread_it) {
        if (!(*thread_it)->active_events.empty())
            unused_before = __min__(unused_before, (*thread_it)->active_events.front()->ut_time.func.in);
    }
    remove_transport_events(unused_before);
}
void PET_Rank::register_parallel_region(PET_Event *event)
{
    PET_Local_Event *evt = (PET_Local_Event *)event;
    if (event->func_id != MPI_INIT_ID && event->func_id != MPI_INIT_THREAD_ID &&
        event->func_id != MPI_FINALIZE_ID && event->func_id != MPI_PCONTROL_ID)
        return;
    if (evt->p_control_id <= 0) {
        std::list<PET_Region> &region_list = parallel_regions[-evt->p_control_id];
        for (std::list<PET_Region>::iterator region_it = region_list.begin(); region_it != region_list.end(); ++region_it) {
            PET_Region &reg = *region_it;
            if (reg.o_exit.in < 0) { // enough to check any single value
                reg.o_exit = evt->o_time.func;
                reg.t_exit = evt->t_time.func;
                reg.e_exit = evt->e_time.func;
                return; // ok we've found one... exit
            }
        }
        if (evt->p_control_id == 0) {
            PET_Region t_region;
            t_region.o_entry = evt->o_time.func;
            t_region.t_entry = evt->t_time.func;
            t_region.e_entry = evt->e_time.func;
            region_list.push_back(t_region);
        } else {
            pet_throw_error(this, NULL, NULL, "No suitable PControl region found.\n");
        }
    }
    if (evt->p_control_id > 0) {
        std::list<PET_Region> &region_list = parallel_regions[evt->p_control_id];
        PET_Region t_region;
        t_region.o_entry = evt->o_time.func;
        t_region.t_entry = evt->t_time.func;
        t_region.e_entry = evt->e_time.func;
        region_list.push_back(t_region);
    }
}
void PET_Rank::add_transport_cost(PEAT_Thread thread, PEAT_Clock in, PEAT_Clock cost)
{
    std::deque<Transport_Record_Cost> &costs = transport_costs[thread];
    size_t i = costs.size();
    while (i > 0 && costs[i - 1].in > in) // the end of a record is known before the records inside it
        i--;
    costs.insert(costs.begin() + i, {in, cost, 0});
    for (; i < costs.size(); i++)
        costs[i].before = i > 0 ? costs[i - 1].before + costs[i - 1].cost : 0;
}
PEAT_Clock PET_Rank::without_transport_cost(PEAT_Thread thread, PEAT_Clock clk) const
{
    const std::map<PEAT_Thread, std::deque<Transport_Record_Cost>>::const_iterator costs = transport_costs.find(thread);
    if (costs == transport_costs.end())
        return clk;
    std::deque<Transport_Record_Cost>::const_iterator it = std::upper_bound(costs->second.begin(), costs->second.end(), clk,
                                                                          [](PEAT_Clock c, const Transport_Record_Cost &r) { return c < r.in; });
    if (it == costs->second.begin())
        return it == costs->second.end() ? clk : clk - it->before;
    --it;
    return clk - it->before - __min__(clk - it->in, it->cost);
}
void PET_Rank::drop_transport_costs(PEAT_Thread thread, PEAT_Clock clk)
{
    std::deque<Transport_Record_Cost> &costs = transport_costs[thread];
    while (costs.size() > 1 && costs[1].in < clk) // the last one before clk has the sum
        costs.pop_front();
}
PEAT_Bool PET_Rank::insert_transport_event(PET_Transport_Event &event)
{
    event.latest_out = event.ut_time.func.out;
    if (!transport_events.empty())
        event.latest_out = __max__(event.latest_out, transport_events.back().latest_out);
    transport_events.push_back(event);
#pragma omp atomic
    total_transport_events++;
#pragma omp atomic
    total_transport_events_added++;
    return true;
}

/* drops the records over before clk (ut_time, as the records have it) */
PEAT_Bool PET_Rank::remove_transport_events(PEAT_Clock clk)
{
    while (!transport_events.empty() && transport_events.front().ut_time.func.out < clk) {
        transport_events.pop_front();
#pragma omp atomic
        total_transport_events--;
#pragma omp atomic
        total_transport_events_removed++;
    }
    return true;
}

std::deque<PET_Transport_Event>::iterator PET_Rank::first_transport_event(PEAT_Clock clk)
{
    return std::lower_bound(transport_events.begin(), transport_events.end(), clk,
                            [](const PET_Transport_Event &event, PEAT_Clock c) { return event.latest_out < c; });
}

PET_Event *PET_Rank::get_start_omp_paralel_section(PET_Event *event) const
{
    for (std::list<PET_Event *>::const_reverse_iterator event_it = omp_parallel_sections.crbegin(); event_it != omp_parallel_sections.crend(); ++event_it) {
        if ((*event_it)->e_time.func.in < event->e_time.func.in)
            return *event_it;
    }
    return NULL;
}

PET_Event *PET_Rank::get_finish_omp_paralel_section(PET_Event *event) const
{
    for (std::list<PET_Event *>::const_iterator event_it = omp_parallel_sections.cbegin(); event_it != omp_parallel_sections.cend(); ++event_it) {
        if ((*event_it)->e_time.func.out > event->e_time.func.in)
            return *event_it;
    }
    return NULL;
}

// the partitioned send started on request req last before the record before (by MPI_Start(all), driven by its start or
// already taken over by its completion), NULL if none
PET_ToR_Event *PET_Rank::find_started_partitioned_send(PEAT_MPI_Request req, PEAT_UID before)
{
    PET_ToR_Event *found = NULL;
    for (PET_Thread *thread : threads) {
        for (PET_Event *evt : thread->active_events) {
            PET_Start_Event *start = dynamic_cast<PET_Start_Event *>(evt);
            if (start == NULL)
                continue;
            for (const PET_Request &entry : start->started) {
                if (!entry.adopted || entry.request != req)
                    continue;
                PET_ToR_Event *send = dynamic_cast<PET_ToR_Event *>(entry.event);
                if (send == NULL || send->partitions == 0 || !send->check_tx() || send->start_ids.empty() || send->start_ids[0] >= before)
                    continue;
                if (found == NULL || send->start_ids[0] > found->start_ids[0])
                    found = send;
            }
        }
    }
    return found;
}
