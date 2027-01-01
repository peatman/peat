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

#ifndef __FABRIC_H__
#define __FABRIC_H__
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "te_timeline.h"

/* A switch: every message that goes through it is late by its latency, all of them together are not faster than its capacity */
struct PET_Switch {
    static constexpr size_t ANY_SPEED = (size_t)-1;
    PEAT_Float latency = 0;      // from port to port, ticks
    size_t capacity = ANY_SPEED; // the resource that the messages share (PET_Fabric::resources); ANY_SPEED: it is as fast as all its ports
    PEAT_Float buffer = 0;       // bytes that wait before a port of it that has more to send than it can; 0: every transfer sends a unit in turn
};

/* The network between the target nodes, read from --fabric-file: switches and the links between them. Without the file a message goes
   straight from the channel of its node to that of the receiver (SEQ_Timeline). The file, a line per statement, # begins a comment:
     switch  <names>          [latency=ns] [capacity=bytes/ns] [buffer=bytes]
     link    <names> <names>  [bw=bytes/ns] [count=N] [latency=ns] [buffer=bytes]
     route   static | spread
     profile latency=ns
   Names may have a range: leaf[1-4], node[1-8,12]. A name that is no switch is a node. link connects every one of the left names with
   every one of the right ones, count links each; bw and count are those of each direction. A link without bw is as fast as the
   transport profile says for the message that goes through it.
   buffer: the bytes that stand before a busy port, a message that comes there waits for them, for a unit of every flow that
   stands there at least. That of a link (both ends) goes before that of the switch.
   route: static - a pair of nodes has one of the shortest paths, chosen by the receiver; spread - its messages use all of them evenly.
   profile latency: that of the switches the latency of the transport profile has in it already. */
class PET_Fabric
{
  public:
    struct Resource { // one direction of a link or a whole switch: what the transfers going through it share
        std::string name;
        PEAT_Float capacity;       // bytes in a tick; 0: a link without bw, its time is shared: a transfer alone has the bandwidth of the profile
        PEAT_Num lines;            // of a link
        PEAT_Float buffer = 0;     // before it, bytes
        PEAT_Float bytes = 0;      // these are for the report
        PEAT_Float busy = 0, full = 0; // time with a transfer, with nothing left for one more
        PEAT_Num max_transfers = 0;
    };
    struct Part {
        size_t resource;
        PEAT_Float share; // of the message that goes through it
        int level;        // the resources between the sender and this one have smaller ones
    };
    struct Path {
        PEAT_Float latency = 0; // of the switches and the links, ticks
        std::vector<Part> parts;
    };
    struct Link {
        size_t from, to;
        size_t resource;
        PEAT_Float latency;
        PEAT_Num lines;
    };
    // node_names: of the target nodes; ticks in a nanosecond
    PET_Fabric(const std::string &file_name, const std::vector<std::string> &node_names, PEAT_Float ticks_per_ns);
    const Path &get_path(PEAT_Node src, PEAT_Node dst) const { return paths[src * nodes_num + dst]; }
    PEAT_Clock get_latency_change(PEAT_Node src, PEAT_Node dst) const; // to be added to the latency of the transport profile
    PEAT_Float get_profile_latency() const { return profile_latency; }
    PEAT_Bool is_spread() const { return spread; }
    const PET_Switch *get_switch(size_t vertex) const; // NULL: it is a node
    /* The link that a message for dst takes from this vertex. choice tells which of equally short ways: it is used up from fork to fork */
    const Link &get_next_link(size_t vertex, PEAT_Node dst, size_t &choice) const;
    std::vector<Resource> resources;

  private:
    std::string file;
    size_t nodes_num;
    PEAT_Bool spread = false;
    PEAT_Float profile_latency = 0;
    std::vector<std::string> names;                 // of the vertices: the target nodes, then the switches and the other nodes of the file
    std::map<std::string, size_t> vertices;         // name -> index in names
    std::map<size_t, PET_Switch> switches;          // by the vertex
    std::vector<std::vector<Link>> links;           // of a vertex, those going out of it
    std::vector<Path> paths;
    std::vector<std::vector<size_t>> next_links; // [dst * number of vertices + vertex] -> in links[vertex], those of the shortest paths to dst

    void read(PEAT_Float ticks_per_ns);
    void find_paths(size_t dst);
    size_t add_vertex(const std::string &name);
    void add_link(size_t from, size_t to, PEAT_Float bw, PEAT_Num count, PEAT_Float latency, PEAT_Float buffer);
};

/* The channel of the whole network, one for all nodes. The steps (prediction, completion) are those of TE_Timeline.

   A long transfer is a flow: it goes through all links of its path at once. All flows get the same speed until some link or switch on their
   way is full, those going through it keep that speed, the others share what is left (max-min fairness). The speeds change only when a
   transfer begins or ends. The channels of the sender and the receiver are links too, so the receiving part of a flow only comes its
   latency later. A flow that comes to a full link with a buffer begins when the bytes standing there have gone through, but for a unit of
   every flow there: it takes turns with them, that is in its speed.

   A short one (a unit at most; RTS, CTS and ACK too) is a packet: it goes from link to link. Its beginning is passed on before its end has come
   (cut-through). Before every link it waits for the packets that came there earlier and for the bytes of the flows that stand there. The packets
   of a link take their part of it from the flows: their queue shares the link as one more flow does. */
class Fabric_Timeline : public TE_Timeline
{
    struct Flow {
        PEAT_UID id; // in write_requests
        const PET_Fabric::Path *path;
        PEAT_Float bw;   // the transfer alone
        PEAT_Float left; // bytes
        PEAT_Float begins; // before that it waits for what stood before the links of its path when it came there
        PEAT_Float speed = 0;
    };
    struct Packet {
        PEAT_UID id; // in write_requests
        PEAT_Node n_src, n_dst;
        PEAT_Rank src, dst;
        PEAT_Float length, bw;     // bytes; the transfer alone
        size_t vertex;             // the node or the switch it has come to
        size_t choice;             // of its way, see PET_Fabric::get_next_link
        PEAT_Float head;           // its beginning is at the vertex; at the node of the receiver: the whole of it is received
        PEAT_Float tail;           // the same of its end
        PEAT_Float begins;         // at the first link: not before, see Flow
        PEAT_Float sent = 0;       // the end has left the sender
        PEAT_Bool is_sent = false; // and that is completed
        PEAT_UID received_id = PEAT_INVALID_INDEX; // then: the uniq_id of its receiving part
    };
    struct Queue { // the packets of a link or a switch
        PEAT_Float bytes = 0;      // still to go
        PEAT_Float speed = 0;      // they go
        PEAT_Float bw = 0;         // of the last packet alone, for a link without bw
        PEAT_Float last_start = 0; // of the last packet: they do not overtake each other
        PEAT_Bool shared = false;  // with flows
    };
    struct Waiting_Transfer {
        PEAT_Clock start;
        PEAT_Rank src;
        PEAT_UID id; // in write_requests
        // the sender goes before the id: the order does not depend on which thread has inserted its transfer first
        PEAT_Bool operator<(const Waiting_Transfer &other) const
        {
            if (start != other.start)
                return start < other.start;
            if (src != other.src)
                return src < other.src;
            return id < other.id;
        }
    };
    typedef std::set<Waiting_Transfer> Waiting;
    struct Ready_Transfer { // it waits for the end of another transfer of its node or pair, already standing before the links with a buffer
        PEAT_UID id;        // in write_requests
        PEAT_Float begins;  // when the bytes that stood there have gone through
    };
    struct State { // of the network; a prediction works with a copy
        PEAT_Float time = 0;
        Waiting waiting;             // not ready to go yet
        std::vector<Ready_Transfer> ready;
        std::vector<Flow> flows;     // in the order of their starts, as the packets
        std::vector<Packet> packets;
        std::map<size_t, Queue> queues; // by the resource, those not empty
        size_t packets_num = 0;      // sent so far: with route spread they take the ways in turn
        PEAT_Bool speeds_known = false;
    };
    enum End_Type {
        END_NONE,
        END_FLOW_SENT,
        END_PACKET_SENT,
        END_PACKET_RECEIVED
    };
    struct End { // of a transfer or of a part of it, the next one in the network
        End_Type type = END_NONE;
        PEAT_UID id = 0; // in write_requests; END_PACKET_RECEIVED: the uniq_id in read_requests
        PEAT_Clock finish = 0;
    };
    static constexpr PEAT_Float ON_ITS_WAY = 1e300; // stage_finish of the receiving part of a packet: not known yet, the last in read_requests
    PET_Fabric &fabric;
    PEAT_Mutex insert_mutex;
    State state;                         // at the last completed end
    End next_end;                        // the prediction
    PEAT_Clock valid_till = PEAT_INVALID_CLOCK; // nothing ends by then, if there is no next_end
    PEAT_Num max_per_node, max_per_pair; // transfers that a node sends at once, one rank to another; 0: any number
    TE_Event tw_event, tr_event;         // the last predictions
    std::vector<PEAT_Float> capacity_left, load; // by the resource, for share(); the first one also tells what is full
    std::vector<PEAT_Num> flows_num;             // by the resource
    std::vector<char> filled;                    // by the resource: the flows alone make it full, for share()

    PEAT_Float get_speed(size_t resource, PEAT_Float bw) const; // of all its lines; bw: of a transfer alone
    PEAT_Bool is_full(size_t resource) const;
    void share(State &s);
    PEAT_Bool may_start(const State &s, const TE_Event &evt) const;
    void start_transfers(State &s);
    void move_packets(State &s, PEAT_Bool write);
    PEAT_Float enter_queue(State &s, size_t resource, const Packet &packet, PEAT_Float time, PEAT_Float flows_wait, PEAT_Bool write);
    PEAT_Float get_standing_bytes(const State &s, size_t resource, PEAT_Num &transfers) const;
    PEAT_Float get_queue(const State &s, size_t resource, PEAT_Float &units) const;
    PEAT_Float get_flows_wait(State &s, size_t resource, PEAT_Float bw);
    void count_use(const State &s, PEAT_Float time);
    End run(State &s, PEAT_Clock clk, PEAT_Bool write);
    void predict(PEAT_Clock clk);

  public:
    Fabric_Timeline(PET_Fabric &f, const PET_Transport_Environment &nic, PEAT_Num pair_num) : TE_Timeline(nic.chain_num, nic.unit_size, nic.packet_size), fabric(f), max_per_node(nic.chain_num), max_per_pair(pair_num) {}
    virtual TE_Event *insert(TE_Event *evt);
    virtual TE_Event *update_write(PEAT_Clock clk, PEAT_Bool write);
    virtual TE_Event *update_read(PEAT_Clock clk, PEAT_Bool write);
    virtual void clear_cache(PEAT_Bool isread) {} // see insert(): a receiving part does not change the network
    void print_use(PEAT_Ratio run_time, PEAT_Ratio freq) const;
};
#endif // __FABRIC_H__
