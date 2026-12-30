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

#include "te_timeline.h"
#include "pet_core.h"
#include "pet_event.h"
#include <algorithm>

PEAT_UID TE_Timeline::global_order_id = 0;
TE_Event TE_Timeline::last_deleted_event;

TE_Event TE_Timeline::empty_event;
FILE *TE_Timeline::fp_debug = NULL;

/* Makes the receiving part of src: the unit that sets out at last_start arrives a latency later. */
void TE_Event::convert_event(TE_Event *src, PEAT_Clock last_start)
{
    *this = *src;
    PEAT_Clock diff = last_start - src->start;
    if (diff < 0)
        diff = 0;
    start = src->start + diff + src->tr_env.general_lat;
    uniq_id = start;
    // last_start: the last unit sets out, the ones before it are in stage_finish already
    stage_finish = __max__(src->stage_finish, (PEAT_Float)last_start) + src->tr_env.general_lat;
    ideal_finish = src->ideal_finish + src->tr_env.general_lat;
    switch (src->type) {
    case TE_Event_RTS:
        type = TE_Event_RTS_R;
        owner = src->owner->get_peer_for_send();
        break;
    case TE_Event_Message_TX:
        type = TE_Event_Message_RX;
        owner = src->owner->get_peer_for_send();
        break;
    case TE_Event_CTS:
        type = TE_Event_CTS_R;
        owner = src->owner->get_peer_for_recv();
        break;
    case TE_Event_ACK:
        type = TE_Event_ACK_R;
        owner = src->owner->get_peer_for_recv();
        break;
    default:
        pet_throw_error(src->owner->pet_core, src->owner, src, "Wrong Message Type.\n");
        break;
    }
    assert(owner);
}

PEAT_BW TE_Timeline::get_bw(TE_Event *evt)
{
    assert(evt);
    return evt->tr_env.general_bw;
}
PEAT_Clock TE_Timeline::get_lat(TE_Event *evt)
{
    assert(evt);
    return (PEAT_Clock)evt->tr_env.general_lat;
}
PEAT_Clock TE_Timeline::get_multiplexing_lat(TE_Event *evt)
{
    assert(evt);
    return (PEAT_Clock)evt->tr_env.cross_packet_delay;
}

#ifdef PET_CHECK_REFS
/* a transfer names its owner and, on the sending side, the event it goes to: the owner of its receiving part, which
   convert_event() creates when the sending one is over */
static void count_refs(TE_Event &evt)
{
    switch (evt.type) {
    case TE_Event_RTS:
    case TE_Event_Message_TX:
        evt.counted_peer = evt.owner->get_peer_for_send();
        break;
    case TE_Event_CTS:
    case TE_Event_ACK:
        evt.counted_peer = evt.owner->get_peer_for_recv();
        break;
    default:
        evt.counted_peer = NULL;
        break;
    }
    evt.owner->increase_te_events();
    if (evt.counted_peer)
        evt.counted_peer->increase_te_events();
}
static void uncount_refs(const TE_Event &evt)
{
    evt.owner->decrease_te_events();
    if (evt.counted_peer)
        evt.counted_peer->decrease_te_events();
}
#endif

PEAT_Bool TE_Timeline::remove_event(TE_Event *evt)
{
    PEAT_Bool deleted = false;
    TE_Queue queue = TE_None;
    switch (evt->type) {
    case TE_Event_RTS:
    case TE_Event_Message_TX:
    case TE_Event_CTS:
    case TE_Event_ACK:
        queue = TE_Write;
        break;
    case TE_Event_RTS_R:
    case TE_Event_CTS_R:
    case TE_Event_Message_RX:
    case TE_Event_ACK_R:
        queue = TE_Read;
        break;
    default:
        assert(0);
        break;
    }
    if (queue == TE_Read) {
        if (read_requests.count(arrival_key(*evt)) > 0) {
            if (read_requests.at(arrival_key(*evt)).owner == evt->owner) {
#ifdef PET_CHECK_REFS
                uncount_refs(read_requests.at(arrival_key(*evt)));
#endif
                read_requests.erase(arrival_key(*evt));
                deleted = true;
            } else {
                assert(0);
            }
        }
    }
    if (queue == TE_Write) {
        if (write_requests.count(evt->uniq_id) > 0) {
            if (write_requests.at(evt->uniq_id).owner == evt->owner) {
#ifdef PET_CHECK_REFS
                uncount_refs(write_requests.at(evt->uniq_id));
#endif
                write_requests.erase(evt->uniq_id);
                deleted = true;
            } else {
                assert(0);
            }
        }
    }
    return deleted;
}

TE_Event *TE_Timeline::insert(TE_Event *evt)
{
    TE_Event inserted_event;
    event_mutex->lock();
    if (evt->start > 0 && evt->uniq_id < 0) {
        evt->uniq_id = evt->start;
    }
    evt->src_timeline = evt->src_timeline == NULL ? this : evt->src_timeline;
    // the receiving side lives on the node of dst (assign_transport sets n_dst): PET_Core::complete_te_event completes it there
    evt->dst_timeline = evt->dst_timeline == NULL ? evt->owner->get_core()->get_pet_node(evt->n_dst)->get_transenv(evt->tr_env.t_id) : evt->dst_timeline;
    evt->stage_finish = evt->stage_finish < 0 ? (PEAT_Float)evt->start : evt->stage_finish;
    assert(evt->uniq_id >= 0);
    // assert(evt->start >= last_evt->finish);
    switch (evt->type) {
    case TE_Event_RTS:
    case TE_Event_Message_TX:
    case TE_Event_CTS:
    case TE_Event_ACK:
        std::map<PEAT_UID, TE_Event> *write_requests_local;
        write_requests_local = &write_requests;
        if (evt->start < last_evt.finish) {
            pet_throw_error(evt->owner->pet_core, evt->owner, evt, "Current (te) event starts before already estimated one.\n");
        }
        if (evt->start < last_deleted_event.finish) {
            pet_throw_error(evt->owner->pet_core, evt->owner, evt, "Current (te) event starts before already estimated one.\n");
        }
        while (write_requests_local->count(evt->uniq_id) > 0)
            evt->uniq_id++;
        evt->order_id = order_id++;
        evt->global_order_id = global_order_id;
#pragma omp atomic
        global_order_id++;
        (*write_requests_local)[evt->uniq_id] = *evt;
#ifdef PET_CHECK_REFS
        count_refs(write_requests_local->at(evt->uniq_id));
#endif
        if (fp_debug)
            evt->print(fp_debug, "INSERTED: ");
        event_mutex->unlock();
        return &(write_requests_local->at(evt->uniq_id));
        break;
    case TE_Event_RTS_R:
    case TE_Event_CTS_R:
    case TE_Event_Message_RX:
    case TE_Event_ACK_R:
        Read_Requests *read_requests_local;
        read_requests_local = &evt->dst_timeline->get_read_requests();
        while (read_requests_local->count(arrival_key(*evt)) > 0) {
            if (read_requests_local->at(arrival_key(*evt)) == *evt) {
                event_mutex->unlock();
                return &empty_event;
            }
            evt->uniq_id++;
        }
        /*if (evt->start < last_evt.finish) {
            pet_throw_error(evt->owner->pet_core, evt->owner, evt, "Current (te) event starts before already estimated one.\n");
        }
        if (evt->start < last_deleted_event.finish) {
            pet_throw_error(evt->owner->pet_core, evt->owner, evt, "Current (te) event starts before already estimated one.\n");
        }*/
        evt->order_id = evt->order_id < 0 ? order_id++ : evt->order_id;
        if (evt->global_order_id < 0) {
            evt->global_order_id = global_order_id;
#pragma omp atomic
            global_order_id++;
        }
        (*read_requests_local)[arrival_key(*evt)] = *evt;
#ifdef PET_CHECK_REFS
        count_refs(read_requests_local->at(arrival_key(*evt)));
#endif
        if (fp_debug)
            evt->print(fp_debug, "INSERTED: ");
        evt->dst_timeline->clear_cache(true);
        event_mutex->unlock();
        return &read_requests_local->at(arrival_key(*evt));
        break;
    default:
        assert(0);
        break;
    }
    event_mutex->unlock();
    return &empty_event;
}

TE_Event *PAR_Timeline::insert(TE_Event *evt)
{
    if (evt->size == 0) {
        evt->num_units = 0;
    } else {
        evt->num_units = evt->size / get_unit_length();
        evt->remainder = evt->size % get_unit_length();
        if (evt->remainder == 0) {
            evt->num_units--;
        }
    }
    evt->remainder = get_unit_length();
    PEAT_BW bw = get_bw(evt);
    PEAT_Float time_packet = get_unit_length() / bw;
    PEAT_Float time = (PEAT_Float(evt->num_units + 1)) * time_packet;
    evt->ideal_finish = (PEAT_Clock)(((PEAT_Float)evt->start) + time);
    // evt->is_blocking = true;
    return TE_Timeline::insert(evt);
}
TE_Event *SEQ_Timeline::insert(TE_Event *evt)
{
    // a message takes whole packets; they leave unit by unit, the last unit may be shorter
    const PEAT_LNum unit = get_unit_length(evt->size), packets = evt->size > 0 ? (evt->size + packet_length - 1) / packet_length : 1;
    const PEAT_LNum length = packets * packet_length;
    evt->num_units = (length - 1) / unit; // besides the last one
    evt->remainder = length - evt->num_units * unit;
    const PEAT_BW bw = get_bw(evt);
    const PEAT_Float time_unit = unit / bw, time_last = evt->remainder / bw;
    evt->ideal_finish = (PEAT_Clock)((PEAT_Float)evt->start + (PEAT_Float)evt->num_units * time_unit + time_last);

    PEAT_Float ideal_finish = (PEAT_Float)evt->start;
    for (PEAT_LNum i = 0; i < evt->num_units; i++)
        ideal_finish += time_unit;
    ideal_finish += time_last;
    if (ideal_finish < evt->ideal_finish) {
        pet_warning(evt->owner->pet_core, evt->owner, "Precision lost during event length idealization\n");
        evt->ideal_finish = (PEAT_Clock)ideal_finish;
    }
    if (evt->get_evt_tr_type() == TR_TYPE_TRANSMIT) {
        if (evt->start < tw_event.t_finish) {
            SEQ_Timeline::clear_cache(false); // tw_event = empty_event; // clear cache
        }
    }
    if (evt->get_evt_tr_type() == TR_TYPE_RECEIVE) {
        if (evt->start < tr_event.t_finish) {
            SEQ_Timeline::clear_cache(true); // tr_event = empty_event; // clear cache
        }
    }
    TE_Event *inserted = TE_Timeline::insert(evt);
    if (estimate_read && evt->get_evt_tr_type() == TR_TYPE_TRANSMIT)
        static_cast<SEQ_Timeline *>(evt->dst_timeline)->units_on_way.insert(evt->start + get_lat(evt));
    return inserted;
}
void SEQ_Timeline::check_and_correct_write(PEAT_Clock clk)
{
    tw_event.valid_till = clk;
    if (tw_event.t_finish > 0 && tw_event.t_finish < tw_event.ideal_finish) {
        pet_warning(tw_event.owner->pet_core, tw_event.owner, "Actual finish is earlier than ideal(selection): precision lost\n");
        tw_event.t_finish = tw_event.ideal_finish;
    }
}
void SEQ_Timeline::check_and_correct_read(PEAT_Clock clk)
{
    tr_event.valid_till = clk;
    if (tr_event.t_finish > 0 && tr_event.t_finish < tr_event.ideal_finish) {
        pet_warning(tr_event.owner->pet_core, tr_event.owner, "Actual finish is earlier than ideal(selection): precision lost\n");
        tr_event.t_finish = tr_event.ideal_finish;
    }
}

TE_Event *SEQ_Timeline::insert_req_chunk(TE_Event *evt, PEAT_Clock last_start)
{
    TE_Event tmp = *evt;
    tmp.convert_event(evt, last_start);
#if 1
    return TE_Timeline::insert(&tmp);
#else
    if (write) {
        std::map<PEAT_UID, TE_Event> &target_rr = evt->dst_timeline->get_read_requests();
        while (target_rr.find(tmp.stage_finish) != target_rr.end())
            tmp.stage_finish++;
        target_rr[tmp.stage_finish] = tmp;
        return &target_rr.at(tmp.stage_finish);
    } else {
        std::map<PEAT_UID, TE_Event> &target_rr = evt->dst_timeline->get_temp_read_requests();
        while (target_rr.find(tmp.stage_finish) != target_rr.end())
            tmp.stage_finish++;
        target_rr[tmp.stage_finish] = tmp;
        return &target_rr.at(tmp.stage_finish);
    }
#endif
}

PEAT_Bool SEQ_Timeline::is_pair_full(const std::vector<TE_Event> &active, const TE_Event &evt) const
{
    if (max_per_pair == 0)
        return false;
    PEAT_Num same = 0;
    for (const TE_Event &other : active)
        same += other.src == evt.src && other.dst == evt.dst;
    return same >= max_per_pair;
}
/* The transfer that is the first to be sent completely, NULL if none is by clk. write: false predicts it, true completes it,
   see TE_Timeline.

   Plays the channel forward from last_write_clock, unit by unit, until some transfer has sent its last unit. Every round of
   the outer loop takes the next request in the order of the starts:
   1. the transfers in the channel send their units in turn until the request is ready; with no request left, until one ends;
   2. the request enters the channel and sends its first unit at once, unless one of the limits holds it back. */
TE_Event *SEQ_Timeline::update_write(PEAT_Clock clk, PEAT_Bool write)
{
    if (!write) {
        // the last prediction may answer: a transfer that ends by clk, or none until valid_till
        if (tw_event.finish > 0 && tw_event.finish <= clk) {
            return &tw_event;
        }
        if (tw_event.valid_till >= clk && tw_event.finish < 0) {
            return NULL;
        }
        SEQ_Timeline::clear_cache(false);
        // tw_event = empty_event;
    }
    // The work goes on a copy of the channel and leaves write_requests alone, both are updated only when a transfer is completed:
    // so a prediction changes nothing
    std::vector<TE_Event> active_events_wrk = active_events;
    PEAT_Num current = active_event;
    std::map<PEAT_UID, TE_Event>::iterator r_it = write_requests.begin(); // the next request, those before it are in active_events_wrk
    PEAT_Float prev_finish = last_write_clock;                            // the channel was busy until then when the last request entered it
    PEAT_Float last_start = prev_finish;                                  // the channel is busy until then: the next unit sets out here
    PEAT_Clock max_allowed_clock = clk;

    PEAT_Float cur_start = 0;                    // when the next request may enter the channel
    auto count_use = [&](PEAT_Float len) { // for the report: the unit sent just now took len of the channel
        if (!write)
            return;
        PEAT_Num present = active_events_wrk.size() + waiting_events.size();
        sent.busy += len;
        if (present > 1)
            sent.shared += len;
        // those ready but not started: the second one shares the channel since it is ready
        for (std::map<PEAT_UID, TE_Event>::const_iterator it = r_it; it != write_requests.end() && it->second.start < last_start; ++it)
            if (++present == 2)
                sent.shared += last_start - __max__((PEAT_Float)it->second.start, last_start - len);
        sent.max_transfers = __max__(sent.max_transfers, present);
    };

    while (r_it != write_requests.end() || !active_events_wrk.empty()) {
        TE_Event *evt = NULL;
        if (r_it != write_requests.end()) {
            // the request with the earliest start
            evt = &r_it->second;
            cur_start = (PEAT_Float)evt->start;
        }
        cur_start = __max__(cur_start, prev_finish);
    continue_filling: // step 1; comes here again while max_chains transfers take turns: only the end of one lets the request in
        if (!active_events_wrk.empty()) {
            const PEAT_Num ae_size = active_events_wrk.size();
            while (cur_start >= last_start || r_it == write_requests.end()) { // until the request is ready
                TE_Event *evt = &active_events_wrk[current];
                assert(evt->finish > evt->start || evt->finish < 0);
                PEAT_BW bw = get_bw(evt);
                PEAT_Clock mult_lat = get_multiplexing_lat(evt);
                PEAT_Float time_mtu = ((PEAT_Float)(get_unit_length(evt->size)) / bw);
                if (evt->num_units > 0) { // a unit, more of them follow
                    if (write && estimate_read)
                        insert_req_chunk(evt, last_start);
                    last_start += time_mtu + mult_lat * (ae_size > 1);
                    count_use(time_mtu + mult_lat * (ae_size > 1));
                    evt->num_units--;
                    evt->stage_finish = last_start;
                    ++current;
                    if (last_start > max_allowed_clock) {
                        if (!write) {
                            check_and_correct_write(clk);
                            return NULL;
                        }
                        pet_throw_error(evt->owner->pet_core, evt->owner, evt, "Updating (SEQ/TE) Pipeline Error");
                    };

                } else { // the last unit: this transfer is the one
                    if (write) // a prediction may still change
                        insert_req_chunk(evt, last_start); // last chunk is always inserted
                    PEAT_Float time_packet = ((PEAT_Float)(evt->remainder) / bw);
                    last_start += time_packet;
                    count_use(time_packet);
                    evt->stage_finish = last_start;
                    evt->finish = evt->t_finish = (PEAT_Clock)ceil(last_start);
                    if (last_start > max_allowed_clock) {
                        if (!write) {
                            check_and_correct_write(clk);
                            return NULL;
                        }
                        pet_throw_error(evt->owner->pet_core, evt->owner, evt, "Updating (SEQ/TE) Pipeline Error");
                    };
                    if (write) {
                        tuw_event = *evt;
                        last_write_clock = last_start;
#ifdef PET_CHECK_REFS
                        uncount_refs(*evt); // it left write_requests with its first unit: remove_event() will not find it there
#endif
                        auto next = std::find_if(waiting_events.begin(), waiting_events.end(), [&](const TE_Event &w) { return w.src == tuw_event.src && w.dst == tuw_event.dst; });
                        if (next != waiting_events.end()) { // the next of the pair takes the place, its turn comes after the others
                            active_events_wrk[current++] = *next;
                            waiting_events.erase(next);
                        } else {
                            active_events_wrk.erase(active_events_wrk.begin() + current); // the turn goes to the one behind it
                        }
                        if (current == active_events_wrk.size())
                            current = 0;
                        // the played state of the channel becomes the real one
                        active_events.swap(active_events_wrk);
                        active_event = current;
                        write_requests.erase(write_requests.begin(), r_it);
                        if (tw_event.uniq_id != tuw_event.uniq_id) {
                            pet_throw_error(tuw_event.owner->pet_core, tuw_event.owner, &tuw_event, "Write/no_write mistmatch");
                        }
                        update_completed_event(false);
                        return &tuw_event;
                    } else {
                        tw_event = *evt;
                        check_and_correct_write(clk);
                        return &tw_event;
                    }
                }
                if (current == active_events_wrk.size())
                    current = 0;
            };
        }
        if (evt == NULL)
            pet_throw_error(tuw_event.owner->pet_core, tuw_event.owner, &tuw_event, "Event wasn't read on time");
        // step 2: the request is ready
        cur_start = __max__(cur_start, last_start);
        if (is_pair_full(active_events_wrk, *evt)) {
            if (write) // a prediction ends before any of the waiting ones is needed
                waiting_events.push_back(*evt);
            prev_finish = last_start;
            ++r_it;
            continue;
        }
        if (get_max_chain_num() > 0 && active_events_wrk.size() >= get_max_chain_num())
            goto continue_filling;
        TE_Event taken = r_it->second; // a copy: write_requests keeps the untouched one for the next prediction
        evt = &taken;
        last_start = __max__(last_start, cur_start);
        PEAT_BW bw = get_bw(evt);
        PEAT_Float time_mtu = ((PEAT_Float)(get_unit_length(evt->size)) / bw);
        PEAT_BW bw_packet = bw;

        if (evt->num_units > 0) { // the first unit, the others will take turns
            if (write && estimate_read)
                insert_req_chunk(evt, last_start);
            evt->num_units--;
            last_start += time_mtu;
            count_use(time_mtu);
            evt->stage_finish = last_start;
            if (last_start > max_allowed_clock) {
                if (!write) {
                    check_and_correct_write(clk);
                    return NULL;
                }
                pet_throw_error(evt->owner->pet_core, evt->owner, evt, "Updating (SEQ/TE) Pipeline Error");
            };
            active_events_wrk.push_back(*evt);
        } else { // it has the only unit: it goes ahead of those in the channel and is over
            if (write) // a prediction may still change
                insert_req_chunk(evt, last_start); // last chunk is always inserted
            PEAT_Float time_packet = (PEAT_Float)(evt->remainder) / bw_packet;
            last_start += time_packet;
            count_use(time_packet);
            evt->stage_finish = last_start;
            evt->finish = evt->t_finish = (PEAT_Clock)ceil(last_start);
            if (last_start > max_allowed_clock) {
                if (!write) {
                    check_and_correct_write(clk);
                    return NULL;
                }
                pet_throw_error(evt->owner->pet_core, evt->owner, evt, "Updating (SEQ/TE) Pipeline Error");
            };
            if (write) {
                tuw_event = *evt;
                last_write_clock = last_start;
                active_events.swap(active_events_wrk);
                active_event = current;
                write_requests.erase(write_requests.begin(), r_it); // update_completed_event() takes this one out
                if (tw_event.uniq_id != tuw_event.uniq_id) {
                    pet_throw_error(tuw_event.owner->pet_core, tuw_event.owner, &tuw_event, "Write/no_write mistmatch");
                }
                update_completed_event(false);
                return &tuw_event;
            } else {
                tw_event = *evt;
                check_and_correct_write(clk);
                return &tw_event;
            }
        }
        prev_finish = last_start;
        ++r_it;
        // assert(prev_finish <= evt->start);
    }
    if (write)
        pet_throw_error(NULL, NULL, NULL, "Event Stage Finish calculation error.");
    return NULL;
}
/* The end of a unit that takes length of the receiving side from its arrival on: first the idle periods, then the time after busy_till. */
PEAT_Float SEQ_Timeline::receive_unit(PEAT_Float arrival, PEAT_Float length, PEAT_Float &busy_till, std::map<PEAT_Float, PEAT_Float> &idle) const
{
    std::map<PEAT_Float, PEAT_Float>::iterator it = idle.upper_bound(arrival);
    if (it != idle.begin() && std::prev(it)->second > arrival)
        --it; // it comes in the middle of this one
    while (it != idle.end()) {
        const PEAT_Float idle_start = it->first, idle_end = it->second;
        const PEAT_Float start = __max__(idle_start, arrival);
        it = idle.erase(it);
        if (start > idle_start)
            idle[idle_start] = start;
        if (idle_end - start >= length) {
            if (idle_end - start > length)
                idle[start + length] = idle_end;
            return start + length;
        }
        length -= idle_end - start;
    }
    const PEAT_Float start = __max__(busy_till, arrival);
    if (start > busy_till && estimate_read)
        idle[busy_till] = start;
    busy_till = start + length;
    return busy_till;
}
/* For the report: a unit is received, it took length of this side */
void SEQ_Timeline::count_received_unit(const TE_Event &unit, PEAT_Float length, PEAT_Float finish)
{
    const PEAT_Float arrival = unit.stage_finish, start = finish - length;
    for (std::map<const PET_Event *, PEAT_Float>::iterator it = receiving.begin(); it != receiving.end();) {
        if (it->second <= arrival)
            it = receiving.erase(it);
        else
            ++it;
    }
    received.busy += length;
    receiving[unit.owner] = finish;
    if (receiving.size() > 1) { // it waits for the others
        received.shared += __max__(start - __max__(arrival, waited_till), (PEAT_Float)0);
        waited_till = __max__(waited_till, start);
    }
    received.max_transfers = __max__(received.max_transfers, (PEAT_Num)receiving.size());
}
/* Drops the idle periods too old for any unit still to come */
void SEQ_Timeline::forget_idle_reads()
{
    PEAT_Float oldest = last_read_clock;
    if (!units_on_way.empty())
        oldest = __min__(oldest, (PEAT_Float)*units_on_way.begin());
    if (!read_requests.empty())
        oldest = __min__(oldest, read_requests.begin()->first.first);
    while (!idle_reads.empty() && idle_reads.begin()->second <= oldest)
        idle_reads.erase(idle_reads.begin());
}
/* The receiving side: the units come in one after another in the order of their arrival, each takes its time of the channel. A
   transfer is received with its last unit (num_units is 0). write: false only predicts it, true also removes the units passed by. */
TE_Event *SEQ_Timeline::re_arrange_chunks(PEAT_Clock clk, PEAT_Bool write)
{
    PET_Event *prev_evt_owner = NULL;
    PEAT_Float busy_till = last_read_clock;
    std::map<PEAT_Float, PEAT_Float> idle = idle_reads; // a prediction changes nothing
    for (Read_Requests::iterator req_it = read_requests.begin(); req_it != read_requests.end();) {
        TE_Event *evt = &req_it->second;
        PEAT_BW bw = get_bw(evt);
        PEAT_Clock mult_lat = get_multiplexing_lat(evt);
        PEAT_Float time_mtu = ((PEAT_Float)(evt->num_units > 0 ? get_unit_length(evt->size) : evt->remainder) / bw);
        if (prev_evt_owner == evt->owner)
            mult_lat = 0; // chunks from the same request
        const PEAT_Float finish = receive_unit(evt->stage_finish, time_mtu + mult_lat, busy_till, idle);
        if (finish > clk)
            return NULL;
        prev_evt_owner = evt->owner;
        if (write && estimate_read)
            count_received_unit(*evt, time_mtu + mult_lat, finish);
        if (evt->num_units == 0) {
            TE_Event &received = write ? tur_event : tr_event;
            received = *evt;
            received.finish = received.t_finish = (PEAT_Clock)ceil(finish);
            if (write) {
                last_read_clock = busy_till;
                idle_reads.swap(idle);
                update_completed_event(true);
                forget_idle_reads();
            }
            return &received;
        }
        if (write) {
#ifdef PET_CHECK_REFS
            uncount_refs(*evt);
#endif
            req_it = read_requests.erase(req_it);
        } else {
            ++req_it;
        }
    }
    return NULL;
}
TE_Event *SEQ_Timeline::update_read(PEAT_Clock clk, PEAT_Bool write)
{
    if (!write) {
        if (tr_event.finish > 0 && tr_event.finish <= clk) {
            return &tr_event;
        }
        if (tr_event.valid_till >= clk && tr_event.finish < 0) {
            return NULL;
        }
        SEQ_Timeline::clear_cache(true); // tr_event = empty_event;
    }
    return re_arrange_chunks(clk, write);
}
/* Completes tur_event (isread) or tuw_event: checks that the time does not go back, tells the owner, removes the request. */
TE_Event *TE_Timeline::update_completed_event(PEAT_Bool isread)
{
    if (isread) {
        if (tur_event.finish < 0)
            tur_event.finish = tur_event.t_finish;
        if (fp_debug)
            tur_event.print(fp_debug, "COMPLETED:");
        // assert(evt->finish > evt->start);
        if (tur_event.finish < tur_event.start) {
            pet_throw_error(tur_event.owner->pet_core, tur_event.owner, &tur_event, "Empty Event is being tried to be completed.\n");
        }
        // assert(evt->ideal_finish <= evt->finish);
        if (tur_event.finish < tur_event.ideal_finish) {
            pet_warning(tur_event.owner->pet_core, tur_event.owner, "Actual finish is earlier than ideal: precision lost\n");
            tur_event.finish = tur_event.ideal_finish;
        }
        tur_event.completed_id = completed_id++;
        // assert(evt->finish >= last_evt.finish);
        if (tur_event.finish < last_evt.finish) {
            pet_throw_error(tur_event.owner->pet_core, tur_event.owner, &tur_event, "Current (te)event ends before already estimated one.\n");
        }
        if (tur_event.finish < last_deleted_event.finish) {
            pet_throw_error(tur_event.owner->pet_core, tur_event.owner, &tur_event, "Current (te)event ends before already estimated one.\n");
        }
        tur_event.owner->on_update(&tur_event);
        last_deleted_event = tur_event;
        last_evt = tur_event;
        remove_event(&tur_event);
        return &tur_event;

    } else {
        if (tuw_event.finish < 0)
            tuw_event.finish = tuw_event.t_finish;
        if (fp_debug)
            tuw_event.print(fp_debug, "COMPLETED:");
        // assert(evt->finish > evt->start);
        if (tuw_event.finish < tuw_event.start) {
            pet_throw_error(tuw_event.owner->pet_core, tuw_event.owner, &tuw_event, "Empty Event is being tried to be completed.\n");
        }
        // assert(evt->ideal_finish <= evt->finish);
        if (tuw_event.finish < tuw_event.ideal_finish) {
            pet_warning(tuw_event.owner->pet_core, tuw_event.owner, "Actual finish is earlier than ideal: precision lost\n");
            tuw_event.finish = tuw_event.ideal_finish;
        }
        tuw_event.completed_id = completed_id++;
        // assert(evt->finish >= last_evt.finish);
        if (tuw_event.finish < last_evt.finish) {
            pet_throw_error(tuw_event.owner->pet_core, tuw_event.owner, &tuw_event, "Current (te)event ends before already estimated one.\n");
        }
        if (tuw_event.finish < last_deleted_event.finish) {
            pet_throw_error(tuw_event.owner->pet_core, tuw_event.owner, &tuw_event, "Current (te)event ends before already estimated one.\n");
        }
        tuw_event.owner->on_update(&tuw_event);
        last_deleted_event = tuw_event;
        last_evt = tuw_event;
        remove_event(&tuw_event);
        return &tuw_event;
    }
}

TE_Event *SEQ_Timeline::update_completed_event(PEAT_Bool isread)
{
    //  if (isread) tr_event = empty_event; else tw_event = empty_event; // clear cache
    SEQ_Timeline::clear_cache(isread);
    if (!isread && tuw_event.type == TE_Event_Message_TX) {
        sent.messages++;
        sent.bytes += __max__(tuw_event.size, 0);
    }
    if (isread && tur_event.type == TE_Event_Message_RX) {
        received.messages++;
        received.bytes += __max__(tur_event.size, 0);
    }
    if (!isread && estimate_read) { // all its units are there now
        std::multiset<PEAT_Clock> &on_way = static_cast<SEQ_Timeline *>(tuw_event.dst_timeline)->units_on_way;
        on_way.erase(on_way.find(tuw_event.start + get_lat(&tuw_event)));
    }
    return TE_Timeline::update_completed_event(isread);
}

/* The transfers do not disturb each other: each ends at its ideal_finish, the soonest one is taken. */
TE_Event *PAR_Timeline::update_write(PEAT_Clock clk, PEAT_Bool write)
{
    // PEAT_Rank rank = caller_event->owner->rank;
    PEAT_Clock max_allowed_clock = clk;
    // first build working set, ordering it by time
    TE_Event *evt, *ret_evt = NULL;
    for (std::map<PEAT_UID, TE_Event>::iterator r_it = write_requests.begin(); r_it != write_requests.end(); ++r_it) {
        evt = &r_it->second;
        assert(evt->finish > evt->start || evt->finish < 0);
        if (evt->finish > 0) {
            assert(0);
            continue; // already estimated but not removed yet. don't touch
        }
        assert(evt->start > 0);
        PEAT_Clock finish = evt->ideal_finish;
        if (finish < max_allowed_clock) {
            if (ret_evt == NULL) {
                ret_evt = evt;
            } else {
                if (ret_evt->ideal_finish > finish) {
                    ret_evt = evt;
                }
            }
        }
    }
    if (ret_evt) {
        tuw_event = *ret_evt;
        if (write) {
            tuw_event.finish = tuw_event.ideal_finish;
            TE_Event inserted_event;
            inserted_event.convert_event(ret_evt, 0);
            inserted_event.dst_timeline->insert(&inserted_event);
            update_completed_event(false);
            return &tuw_event;
        } else {
            tuw_event.t_finish = tuw_event.ideal_finish;
            return &tuw_event;
        }
    }

    return NULL;
}
TE_Event *PAR_Timeline::update_read(PEAT_Clock clk, PEAT_Bool write)
{
    // PEAT_Rank rank = caller_event->owner->rank;
    PEAT_Clock max_allowed_clock = clk;
    // first build working set, ordering it by time
    TE_Event *evt, *ret_evt = NULL;
    for (Read_Requests::iterator r_it = read_requests.begin(); r_it != read_requests.end(); ++r_it) {
        evt = &r_it->second;
        assert(evt->finish > evt->start || evt->finish < 0);
        if (evt->finish > 0) {
            assert(0);
            continue; // already estimated but not removed yet. don't touch
        }
        assert(evt->start > 0);
        PEAT_Clock finish = evt->ideal_finish;
        if (finish < max_allowed_clock) {
            if (ret_evt == NULL) {
                ret_evt = evt;
            } else {
                if (ret_evt->ideal_finish > finish) {
                    ret_evt = evt;
                }
            }
        }
    }
    if (ret_evt) {
        tur_event = *ret_evt;
        if (write) {
            tur_event.finish = tur_event.ideal_finish;
            update_completed_event(true);
            return &tur_event;
        } else {
            tur_event.t_finish = tur_event.ideal_finish;
            return &tur_event;
        }
    }

    return NULL;
}
#if 0
TE_Event* PAR_Timeline::update(PEAT_Clock clk, PEAT_Bool write)
{
	//PEAT_Rank rank = caller_event->owner->rank;
	PEAT_Clock max_allowed_clock = clk;
	//first build working set, ordering it by time
	TE_Event* read_evt, * read_ret_evt = NULL;
	TE_Event* write_evt, * write_ret_evt = NULL;
	for(std::map <PEAT_UID, TE_Event>::iterator r_it = write_requests.begin(); r_it != write_requests.end(); ++r_it) {
		write_evt = &r_it->second;
		assert(write_evt->finish > write_evt->start || write_evt->finish < 0);
		if(write_evt->finish > 0) {
			assert(0);
			continue; // already estimated but not removed yet. don't touch
		}
		assert(write_evt->start > 0);
		PEAT_Clock finish = write_evt->ideal_finish;
		if(finish < max_allowed_clock) {
			if(write_ret_evt == NULL) {
				write_ret_evt = write_evt;
			} else {
				if(write_ret_evt->ideal_finish > finish) {
					write_ret_evt = write_evt;
				}
			}
		}
		if(write_evt->start > max_allowed_clock) break;
	}
	for(std::map <PEAT_UID, TE_Event>::iterator r_it = read_requests.begin(); r_it != read_requests.end(); ++r_it) {
		read_evt = &r_it->second;
		assert(read_evt->finish > read_evt->start || read_evt->finish < 0);
		if(read_evt->finish > 0) {
			assert(0);
			continue; // already estimated but not removed yet. don't touch
		}
		assert(read_evt->start > 0);
		PEAT_Clock finish = read_evt->ideal_finish;
		if(finish < max_allowed_clock) {
			if(read_ret_evt == NULL) {
				read_ret_evt = read_evt;
			} else {
				if(read_ret_evt->ideal_finish > finish) {
					read_ret_evt = read_evt;
				}
			}
		}
		if(read_evt->start > max_allowed_clock) break;
	}

	TE_Event* ret_evt = NULL;
	if(read_ret_evt && write_ret_evt) {
		// select minimum
		if(write_ret_evt->ideal_finish < read_ret_evt->ideal_finish) {
			ret_evt = write_ret_evt;
		} else {
			ret_evt = read_ret_evt;
		};
	}
	if(read_ret_evt && !write_ret_evt) {
		ret_evt = read_ret_evt;
	}
	if(!read_ret_evt && write_ret_evt) {
		ret_evt = write_ret_evt;
	}
	if(ret_evt) {
		tu_event = *ret_evt;
		if(write) {
			tu_event.finish = tu_event.ideal_finish;
			if(ret_evt == write_ret_evt) {
				TE_Event inserted_event;
				inserted_event.convert_and_insert_event(ret_evt);
				inserted_event.dst_timeline->insert(&inserted_event);
			}
			update_completed_event();
			return &tu_event;
		} else {
			tu_event.t_finish = tu_event.ideal_finish;
			return &tu_event;
		}
	}

	return NULL;
}
#endif
TE_Event *TE_Timeline::complete(TE_Event *evt)
{
    if (evt->get_evt_tr_type() == TR_TYPE_TRANSMIT)
        return update_write(LLONG_MAX, true);
    if (evt->get_evt_tr_type() == TR_TYPE_RECEIVE)
        return update_read(LLONG_MAX, true);
    return NULL;
}
