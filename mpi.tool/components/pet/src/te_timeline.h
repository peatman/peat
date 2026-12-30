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

#ifndef __TE_TIMELINE_H__
#define __TE_TIMELINE_H__
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <vector>

#include "pet_types.h"
#include "ptp.h"
#include "te_event.h"
#include "transport.h"
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>

#ifdef PEAT_MPI
#include <mpi.h>
#endif
/* Defines below are temporal solution*/

#define PET_NIC_PACKET_LENGTH 64
#define PET_NIC_UNIT_LENGTH 1492
#define MAX_NIC_CHAINS 1024

#define PET_QPI_PACKET_LENGTH 64
#define PET_QPI_UNIT_LENGTH 64
#define MAX_QPI_CHAINS LLONG_MAX

#define PET_MEM_PACKET_LENGTH 64
#define PET_MEM_UNIT_LENGTH 64
#define MAX_MEM_CHAINS LLONG_MAX

#define PET_DDR_PACKET_LENGTH 64
#define PET_DDR_UNIT_LENGTH 64
#define MAX_DDR_CHAINS LLONG_MAX

struct TE_Interval {
    PEAT_Clock start, finish;
    PEAT_LNum t_units;
    TE_Event *evt;
};
/* A channel of one node: the transfers waiting for it or going through it, those being sent apart from those being received.

   PET_Core::estimate() works with it in two steps:
   1. update_write(clk, false), update_read(clk, false): which transfer ends first, if it ends by clk. This is a prediction, the
      transfers stay as they are: an event estimated later may still insert a transfer that starts before this end.
   2. complete(), that is update_...(LLONG_MAX, true): the same calculation once more, now its result is kept. The transfer
      leaves the channel, its owner gets on_update(), and a sent one appears among the requests to read of the receiving node.

   SEQ_Timeline: the transfers share the bandwidth (a network). PAR_Timeline: each has all of it (memory). */
class TE_Timeline
{
    PEAT_LNum max_chains; // messages that share the channel at once, the next one waits for one of them to end; 0: any number

  protected:
    static TE_Event empty_event;
    static PEAT_UID global_order_id;
    static TE_Event last_deleted_event;
    TE_Event last_evt; // the last completed one: no transfer may be sent or end before it any more
    std::map<PEAT_UID, TE_Event> write_requests; // to be sent, in the order of their starts
    typedef std::map<std::pair<PEAT_Float, PEAT_UID>, TE_Event> Read_Requests; // by stage_finish and uniq_id: many units may come within a tick
    Read_Requests read_requests;                 // on their way to this node, in the order of their arrival
    PEAT_UID order_id, completed_id;
    PEAT_LNum unit_length;      // the portion that a transfer sends in its turn, bytes
    PEAT_LNum packet_length;    // the size of a transfer is rounded up to whole packets
    PEAT_Float last_read_clock; // the receiving side is busy until then
    PEAT_Bool estimate_read;    // a network: every unit takes its time on the receiving side too; otherwise only the last one is passed there
    PEAT_LNum get_unit_length()
    {
        return unit_length;
    }

    TE_Event tuw_event, tur_event; // the transfer completed by the last call, sent and received
    PEAT_Mutex *event_mutex;

  public:
    static FILE *fp_debug;
    TE_Timeline(PEAT_LNum max_c, PEAT_LNum l, PEAT_LNum p) : max_chains(max_c), order_id(0), completed_id(0), unit_length(l), packet_length(p), last_read_clock(0), estimate_read(false)
    {
        event_mutex = new PEAT_Mutex;
    };
    virtual ~TE_Timeline()
    {
        delete event_mutex;
    }

    void set_estimate_read(PEAT_Bool r) { estimate_read = r; }
    PEAT_Bool remove_event(TE_Event *evt);
    virtual TE_Event *update_completed_event(PEAT_Bool isread);
    PEAT_BW get_bw(TE_Event *evt);
    PEAT_Clock get_lat(TE_Event *evt);
    PEAT_Clock get_multiplexing_lat(TE_Event *evt);
    PEAT_Num get_max_chain_num() { return max_chains; };

    virtual TE_Event *insert(TE_Event *evt);
    // TE_Event *get_event(PEAT_UID uniq_id, PET_Event *owner, TE_Queue queue);
    virtual TE_Event *update_write(PEAT_Clock clk, PEAT_Bool write) = 0;
    virtual TE_Event *update_read(PEAT_Clock clk, PEAT_Bool write) = 0;
    virtual TE_Event *complete(TE_Event *);
    static std::pair<PEAT_Float, PEAT_UID> arrival_key(const TE_Event &evt) { return std::make_pair(evt.stage_finish, evt.uniq_id); }
    Read_Requests &get_read_requests() { return read_requests; };
    virtual void clear_cache(PEAT_Bool isread) {}
};
/* Use of one side of a channel, for the report */
struct PET_Channel_Use {
    PEAT_Num messages = 0, bytes = 0; // data only, a part of a partitioned message counts as one
    PEAT_Float busy = 0, shared = 0;  // time with a transfer (RTS, CTS and ACK too), with more than one there or waiting
    PEAT_Num max_transfers = 0;       // at once
};
/* A channel whose transfers share the bandwidth. A transfer is cut into units; those in the channel (active_events) send
   one unit each in turn. Two limits hold the others back:
   max_chains:   how many transfers take turns at once. The next ones stay in write_requests;
   max_per_pair: the same for the transfers of one rank to another. The next ones go to waiting_events; when one of the pair
                 ends, the first of them takes its place in the channel. */
class SEQ_Timeline : public TE_Timeline
{
    TE_Event tw_event, tr_event; // the last predictions, valid until a transfer is inserted before them or completed
    PEAT_Float last_write_clock = 0; // the sending side is busy until then
    std::vector<TE_Event> active_events; // the transfers that share the channel, they send a unit each in this order
    PEAT_Num active_event = 0;           // the index of the one whose turn is the next
    PEAT_Num max_per_pair;               // 0: any number
    std::vector<TE_Event> waiting_events; // in the order of their arrival; there are some only while max_per_pair of their pair are in the channel
    /* The units of a transfer come to read_requests all at once, when its last one has set out: the receiving side may have
       taken later ones of other transfers by then. They get the time it was idle, not the time after last_read_clock. */
    std::multiset<PEAT_Clock> units_on_way;      // the earliest arrival of the first unit, of every transfer whose units are to come
    std::map<PEAT_Float, PEAT_Float> idle_reads; // the idle periods before last_read_clock that such units may still use: start -> end
    std::map<const PET_Event *, PEAT_Float> receiving; // the transfers on the receiving side and when their last units there end
    PEAT_Float waited_till = 0;                        // the end of the last wait of a unit for another transfer there
    void count_received_unit(const TE_Event &unit, PEAT_Float length, PEAT_Float finish);
    PEAT_Bool is_pair_full(const std::vector<TE_Event> &active, const TE_Event &evt) const; // max_per_pair transfers from the rank to the rank of evt are there

  public:
    PET_Channel_Use sent, received; // received: only with estimate_read, else the receiving side takes no time
    SEQ_Timeline(PEAT_Num max_c = MAX_NIC_CHAINS, PEAT_LNum l = PET_NIC_UNIT_LENGTH, PEAT_LNum p = PET_NIC_PACKET_LENGTH, PEAT_Num max_pair = 0) : TE_Timeline(max_c, l, p), max_per_pair(max_pair) {};
    PEAT_LNum get_unit_length(PEAT_LNum message_size)
    {
        if (message_size < 3 * unit_length / 4)
            return packet_length;
        return unit_length;
    }

    virtual TE_Event *update_completed_event(PEAT_Bool isread);
    virtual TE_Event *update_write(PEAT_Clock clk, PEAT_Bool write);
    virtual TE_Event *update_read(PEAT_Clock clk, PEAT_Bool write);
    TE_Event *re_arrange_chunks(PEAT_Clock clk, PEAT_Bool write); // update_read() without the cached prediction
    PEAT_Float receive_unit(PEAT_Float arrival, PEAT_Float length, PEAT_Float &busy_till, std::map<PEAT_Float, PEAT_Float> &idle) const;
    void forget_idle_reads();

    void check_and_correct_write(PEAT_Clock clk); // closes a prediction: it holds until clk, its end is not before the ideal one
    void check_and_correct_read(PEAT_Clock clk);
    TE_Event *insert_req_chunk(TE_Event *evt, PEAT_Clock last_start); // the unit of evt that sets out at last_start goes to the requests to read of the receiving node
    /*void clear_tmp_read_requests(PEAT_Clock valid_till) {
        for(std::map <PEAT_UID, TE_Event>::iterator evt_it = temp_read_requests.lower_bound(valid_till); evt_it != temp_read_requests.end();) {
            temp_read_requests.erase(evt_it);
        }
    }*/
    virtual TE_Event *insert(TE_Event *evt);
    virtual void clear_cache(PEAT_Bool isread)
    {
        if (isread)
            tr_event = empty_event;
        else
            tw_event = empty_event;
    }
};
class PAR_Timeline : public TE_Timeline
{
  public:
    PAR_Timeline(PEAT_Num max_c = MAX_MEM_CHAINS, PEAT_LNum l = PET_MEM_UNIT_LENGTH, PEAT_LNum p = PET_MEM_PACKET_LENGTH) : TE_Timeline(max_c, l, p) {};
    // PAR_Timeline(PEAT_LNum max_c = MAX_MEM_CHAINS) : TE_Timeline(max_buffers, PET_MEM_UNIT_LENGTH) {};
    virtual TE_Event *update_write(PEAT_Clock clk, PEAT_Bool write);
    virtual TE_Event *update_read(PEAT_Clock clk, PEAT_Bool write);
    virtual TE_Event *insert(TE_Event *evt);
};

#if 0
class NIC_Timeline : public SEQ_Timeline {
	virtual PEAT_LNum get_unit_length() { return PET_NIC_UNIT_LENGTH; };
public:
	NIC_Timeline() : SEQ_Timeline(MAX_NIC_BUFFERS) {};
};

class QPI_Timeline : public SEQ_Timeline {
	virtual PEAT_LNum get_unit_length() { return PET_QPI_UNIT_LENGTH; };
public:
	QPI_Timeline() : SEQ_Timeline(MAX_QPI_BUFFERS) {};
};

class DDR_Timeline : public PAR_Timeline {
	virtual PEAT_LNum get_unit_length() { return PET_DDR_UNIT_LENGTH; };
public:
	DDR_Timeline() : PAR_Timeline(MAX_DDR_BUFFERS) {};
};
#endif

#endif // __TE_TIMELINE_H__