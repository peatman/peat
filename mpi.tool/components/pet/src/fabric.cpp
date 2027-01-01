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

#include "fabric.h"
#include "pet_core.h"
#include "pet_event.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>

PET_Fabric::PET_Fabric(const std::string &file_name, const std::vector<std::string> &node_names, PEAT_Float ticks_per_ns) : file(file_name), nodes_num(node_names.size())
{
    for (const std::string &name : node_names) {
        if (vertices.count(name))
            peat_throw_error((file + ": two target nodes have the name " + name + ", give them names of their own by --target-map\n").c_str());
        add_vertex(name);
    }
    read(ticks_per_ns);
    paths.resize(nodes_num * nodes_num);
    for (size_t dst = 0; dst < nodes_num; dst++)
        find_paths(dst);
}
size_t PET_Fabric::add_vertex(const std::string &name)
{
    const auto place = vertices.emplace(name, names.size());
    if (place.second) {
        names.push_back(name);
        links.emplace_back();
    }
    return place.first->second;
}
/* One direction. With route static every line is a link of its own, a pair of nodes takes one of them */
void PET_Fabric::add_link(size_t from, size_t to, PEAT_Float bw, PEAT_Num count, PEAT_Float latency, PEAT_Float buffer)
{
    const std::string name = names[from] + " > " + names[to];
    const PEAT_Num lines = spread ? count : 1;
    for (PEAT_Num i = 0; i < count; i += lines) {
        Resource line;
        line.name = lines < count ? name + " #" + std::to_string(i + 1) : name;
        line.capacity = bw * lines;
        line.lines = lines;
        line.buffer = buffer;
        links[from].push_back({from, to, resources.size(), latency, lines});
        resources.push_back(line);
    }
}
/* leaf[1-4,7] -> leaf1 leaf2 leaf3 leaf4 leaf7; false: it is written wrong */
static PEAT_Bool expand_names(const std::string &text, std::vector<std::string> &names)
{
    const size_t open = text.find('['), close = text.find(']');
    if (open == std::string::npos && close == std::string::npos) {
        names.push_back(text);
        return true;
    }
    if (open == std::string::npos || close == std::string::npos || close < open || text.find_first_of("[]", close + 1) != std::string::npos || text.find('[', open + 1) != std::string::npos)
        return false;
    std::istringstream ranges(text.substr(open + 1, close - open - 1));
    for (std::string range; std::getline(ranges, range, ',');) {
        const size_t dash = range.find('-');
        const std::string first = range.substr(0, dash), last = dash == std::string::npos ? first : range.substr(dash + 1);
        for (const std::string &number : {first, last})
            if (number.empty() || number.size() > 6 || number.find_first_not_of("0123456789") != std::string::npos)
                return false;
        if (std::stoi(first) > std::stoi(last))
            return false;
        for (int i = std::stoi(first); i <= std::stoi(last); i++)
            names.push_back(text.substr(0, open) + std::to_string(i) + text.substr(close + 1));
    }
    return !names.empty();
}
void PET_Fabric::read(PEAT_Float ticks_per_ns)
{
    std::ifstream input(file);
    if (!input)
        peat_throw_error(("Can't open the fabric file " + file + "\n").c_str());
    struct Link_Line {
        int line_num;
        std::vector<std::string> left, right;
        PEAT_Float bw, count, latency, buffer;
    };
    std::vector<Link_Line> link_lines; // a name is a node only if no line makes it a switch, count depends on route: added at the end
    int line_num = 0;
    const auto wrong_line = [&](const std::string &reason) { peat_throw_error((file + ":" + std::to_string(line_num) + ": " + reason + "\n").c_str()); };
    std::string line;
    while (std::getline(input, line)) {
        line_num++;
        std::istringstream line_str(line.substr(0, line.find('#')));
        std::vector<std::string> words;
        for (std::string word; line_str >> word;)
            words.push_back(word);
        if (words.empty())
            continue;
        const std::string statement = words[0];
        const size_t names_num = statement == "switch" ? 1 : statement == "link" ? 2 : 0;
        if (names_num == 0 && statement != "route" && statement != "profile")
            wrong_line("\"" + statement + "\" is not known, expected switch, link, route or profile");
        if (statement == "route") {
            if (words.size() != 2 || (words[1] != "static" && words[1] != "spread"))
                wrong_line("expected route static or route spread");
            spread = words[1] == "spread";
            continue;
        }
        if (words.size() < 1 + names_num)
            wrong_line(statement + ": the names are missing");
        std::vector<std::string> expanded[2];
        for (size_t i = 0; i < names_num; i++)
            if (words[1 + i].find('=') != std::string::npos || !expand_names(words[1 + i], expanded[i]))
                wrong_line("\"" + words[1 + i] + "\" is not a name, expected name or name[1-4,7]");
        std::map<std::string, PEAT_Float> values;
        for (size_t i = 1 + names_num; i < words.size(); i++) {
            const size_t eq = words[i].find('=');
            const std::string key = words[i].substr(0, eq), value = eq == std::string::npos ? "" : words[i].substr(eq + 1);
            if (!(key == "latency" || key == "buffer" || (statement == "switch" && key == "capacity") || (statement == "link" && (key == "bw" || key == "count"))))
                wrong_line("\"" + words[i] + "\" is not known for " + statement);
            std::istringstream value_str(value);
            PEAT_Float number = 0;
            if (!(value_str >> number) || value_str.peek() != std::char_traits<char>::eof() || !std::isfinite(number) || number < 0 || (key != "latency" && key != "buffer" && number <= 0) || (key == "count" && number != std::floor(number)))
                wrong_line("\"" + words[i] + "\": wrong number");
            if (!values.emplace(key, number).second)
                wrong_line(key + " is given twice");
        }
        const PEAT_Float latency = values.count("latency") ? values["latency"] * ticks_per_ns : 0;
        if (statement == "profile") {
            if (values.count("buffer"))
                wrong_line("buffer is not known for profile");
            profile_latency = latency;
        } else if (statement == "switch") {
            for (const std::string &name : expanded[0]) {
                if (vertices.count(name) && vertices[name] < nodes_num)
                    wrong_line(name + " is a target node, not a switch");
                PET_Switch added;
                added.latency = latency;
                added.buffer = values.count("buffer") ? values["buffer"] : 0;
                if (values.count("capacity")) {
                    added.capacity = resources.size();
                    resources.push_back({name, values["capacity"] / ticks_per_ns, 1});
                }
                if (!switches.emplace(add_vertex(name), added).second)
                    wrong_line("there is a switch " + name + " already");
            }
        } else {
            link_lines.push_back({line_num, expanded[0], expanded[1], values.count("bw") ? values["bw"] / ticks_per_ns : 0, values.count("count") ? values["count"] : 1, latency, values.count("buffer") ? values["buffer"] : -1});
        }
    }
    std::map<std::pair<size_t, size_t>, int> linked; // -> the line of the file
    for (const Link_Line &l : link_lines) {
        line_num = l.line_num;
        for (const std::string &left : l.left) {
            for (const std::string &right : l.right) {
                if (left == right)
                    continue;
                const size_t from = add_vertex(left), to = add_vertex(right);
                const auto pair = linked.emplace(std::minmax(from, to), line_num);
                if (!pair.second) {
                    if (pair.first->second == line_num) // the same names on both sides: every pair comes twice
                        continue;
                    wrong_line(left + " and " + right + " are linked by line " + std::to_string(pair.first->second) + " already, use count");
                }
                add_link(from, to, l.bw, (PEAT_Num)l.count, l.latency, l.buffer >= 0 || !switches.count(from) ? std::max(l.buffer, 0.0) : switches[from].buffer);
                add_link(to, from, l.bw, (PEAT_Num)l.count, l.latency, l.buffer >= 0 || !switches.count(to) ? std::max(l.buffer, 0.0) : switches[to].buffer);
            }
        }
    }
}
/* The shortest paths, by the number of links, of all nodes to dst. They go through switches only */
void PET_Fabric::find_paths(size_t dst)
{
    const size_t FAR_AWAY = (size_t)-1;
    std::vector<size_t> distance(names.size(), FAR_AWAY), order(1, dst); // to dst; the vertices from the nearest one on
    distance[dst] = 0;
    for (size_t i = 0; i < order.size(); i++) {
        const size_t vertex = order[i];
        if (vertex != dst && !switches.count(vertex))
            continue; // a node does not pass on what is not for it
        for (const Link &link : links[vertex]) // every link has both directions
            if (distance[link.to] == FAR_AWAY) {
                distance[link.to] = distance[vertex] + 1;
                order.push_back(link.to);
            }
    }
    next_links.resize(nodes_num * names.size());
    for (size_t vertex : order)
        for (size_t i = 0; i < links[vertex].size(); i++) {
            const Link &link = links[vertex][i];
            if (distance[link.to] != FAR_AWAY && distance[link.to] + 1 == distance[vertex] && (link.to == dst || switches.count(link.to)))
                next_links[dst * names.size() + vertex].push_back(i);
        }
    for (size_t src = 0; src < nodes_num; src++) {
        if (src == dst)
            continue;
        if (distance[src] == FAR_AWAY)
            peat_throw_error((file + ": there is no way from node " + names[src] + " to " + names[dst] + "\n").c_str());
        Path &path = paths[src * nodes_num + dst];
        std::map<size_t, PEAT_Float> coming = {{src, 1.0}}; // the vertices at the same distance -> the part of the message that is there
        size_t choice = dst;
        for (int level = 0; coming.begin()->first != dst; level += 2) {
            std::map<size_t, PEAT_Float> next;
            const auto take_link = [&](const Link &link, PEAT_Float share) {
                path.parts.push_back({link.resource, share, level});
                path.latency += share * link.latency;
                next[link.to] += share;
            };
            for (const auto &here : coming) {
                if (!spread) {
                    take_link(get_next_link(here.first, dst, choice), here.second);
                    continue;
                }
                PEAT_Num lines = 0;
                const std::vector<size_t> &forward = next_links[dst * names.size() + here.first];
                for (size_t i : forward)
                    lines += links[here.first][i].lines;
                for (size_t i : forward)
                    take_link(links[here.first][i], here.second * links[here.first][i].lines / lines);
            }
            for (const auto &there : next) {
                const PET_Switch *sw = get_switch(there.first);
                if (sw == NULL)
                    continue;
                path.latency += there.second * sw->latency;
                if (sw->capacity != PET_Switch::ANY_SPEED)
                    path.parts.push_back({sw->capacity, there.second, level + 1});
            }
            coming.swap(next);
        }
    }
}
const PET_Switch *PET_Fabric::get_switch(size_t vertex) const
{
    const auto sw = switches.find(vertex);
    return sw == switches.end() ? NULL : &sw->second;
}
/* Every fork takes another digit of the choice, so that the levels of a tree do not choose alike */
const PET_Fabric::Link &PET_Fabric::get_next_link(size_t vertex, PEAT_Node dst, size_t &choice) const
{
    const std::vector<size_t> &forward = next_links[dst * names.size() + vertex];
    size_t ways = 0;
    for (size_t i : forward)
        ways += links[vertex][i].lines;
    size_t way = choice % ways;
    choice /= ways;
    size_t i = 0;
    while (way >= (size_t)links[vertex][forward[i]].lines)
        way -= links[vertex][forward[i++]].lines;
    return links[vertex][forward[i]];
}
PEAT_Clock PET_Fabric::get_latency_change(PEAT_Node src, PEAT_Node dst) const
{
    return (PEAT_Clock)std::llround(get_path(src, dst).latency - profile_latency);
}

PEAT_Float Fabric_Timeline::get_speed(size_t resource, PEAT_Float bw) const
{
    const PET_Fabric::Resource &r = fabric.resources[resource];
    return r.capacity > 0 ? r.capacity : bw * r.lines;
}
PEAT_Bool Fabric_Timeline::is_full(size_t resource) const
{
    const PET_Fabric::Resource &r = fabric.resources[resource];
    return flows_num[resource] > 0 && capacity_left[resource] <= 1e-6 * (r.capacity > 0 ? r.capacity : (PEAT_Float)r.lines);
}
/* The speeds of the flows and of the queues of packets: they grow together until one has its own bandwidth or something on its way is full */
void Fabric_Timeline::share(State &s)
{
    struct Sharing {
        PEAT_Float limit;               // the speed alone
        PEAT_Float link_bw;             // on a link without bw: a byte takes 1 / link_bw of its time
        const PET_Fabric::Part *parts;
        size_t parts_num;
        PEAT_Float *speed;              // the result
    };
    const PEAT_Float near_enough = 1 + 1e-9;
    const std::vector<PET_Fabric::Resource> &resources = fabric.resources;
    s.speeds_known = true;
    flows_num.assign(resources.size(), 0);
    for (const Flow &flow : s.flows)
        if (flow.begins <= s.time)
            for (const PET_Fabric::Part &part : flow.path->parts)
                flows_num[part.resource]++;
    std::vector<Sharing> growing, queues;
    std::vector<PET_Fabric::Part> queue_parts;
    queue_parts.reserve(s.queues.size()); // queues has pointers to them
    for (Flow &flow : s.flows)
        if (flow.begins <= s.time)
            growing.push_back({flow.bw, flow.bw, flow.path->parts.data(), flow.path->parts.size(), &flow.speed});
    for (auto &q : s.queues) {
        Queue &queue = q.second;
        queue.speed = get_speed(q.first, queue.bw);
        queue.shared = flows_num[q.first] > 0;
        if (queue.shared && queue.bytes > 0) {
            queue_parts.push_back({q.first, 1.0, 0});
            queues.push_back({queue.speed, queue.bw, &queue_parts.back(), 1, &queue.speed});
        }
    }
    if (s.flows.empty())
        return;
    capacity_left.resize(resources.size());
    load.resize(resources.size());
    filled.resize(resources.size());
    // what a byte per tick of the flow takes of the resource: bytes, or the time of a link without bw
    const auto take = [&](const Sharing &one, const PET_Fabric::Part &part) { return resources[part.resource].capacity > 0 ? part.share : part.share / one.link_bw; };
    const auto fill = [&](std::vector<Sharing> growing) {
        for (size_t i = 0; i < resources.size(); i++)
            capacity_left[i] = resources[i].capacity > 0 ? resources[i].capacity : (PEAT_Float)resources[i].lines;
        while (!growing.empty()) {
            std::fill(load.begin(), load.end(), 0);
            PEAT_Float speed = growing.front().limit;
            for (const Sharing &one : growing) {
                speed = std::min(speed, one.limit);
                for (size_t i = 0; i < one.parts_num; i++)
                    load[one.parts[i].resource] += take(one, one.parts[i]);
            }
            for (size_t i = 0; i < load.size(); i++)
                if (load[i] > 0)
                    speed = std::min(speed, std::max(capacity_left[i], 0.0) / load[i]);
            std::vector<Sharing> still_growing, stopped;
            for (const Sharing &one : growing) {
                PEAT_Bool stops = one.limit <= speed * near_enough;
                for (size_t i = 0; i < one.parts_num; i++)
                    stops = stops || capacity_left[one.parts[i].resource] <= load[one.parts[i].resource] * speed * near_enough;
                (stops ? stopped : still_growing).push_back(one);
            }
            for (const Sharing &one : stopped) {
                *one.speed = speed;
                for (size_t i = 0; i < one.parts_num; i++)
                    capacity_left[one.parts[i].resource] -= take(one, one.parts[i]) * speed;
            }
            growing.swap(still_growing);
        }
    };
    /* Where the flows stand does not depend on the packets: of two equal links one after another the bytes stand before the first one, also while
       packets take a part of the second */
    fill(growing);
    for (size_t i = 0; i < resources.size(); i++)
        filled[i] = is_full(i);
    if (queues.empty())
        return;
    growing.insert(growing.end(), queues.begin(), queues.end());
    fill(growing);
}
PEAT_Bool Fabric_Timeline::may_start(const State &s, const TE_Event &evt) const
{
    if (max_per_node == 0 && max_per_pair == 0)
        return true;
    PEAT_Num of_node = 0, of_pair = 0;
    for (const Flow &flow : s.flows) {
        const TE_Event &other = write_requests.at(flow.id);
        of_node += other.n_src == evt.n_src;
        of_pair += other.src == evt.src && other.dst == evt.dst;
    }
    for (const Packet &packet : s.packets) {
        if (packet.is_sent)
            continue;
        of_node += packet.n_src == evt.n_src;
        of_pair += packet.src == evt.src && packet.dst == evt.dst;
    }
    return (max_per_node == 0 || of_node < max_per_node) && (max_per_pair == 0 || of_pair < max_per_pair);
}
void Fabric_Timeline::start_transfers(State &s)
{
    while (!s.waiting.empty() && (PEAT_Float)s.waiting.begin()->start <= s.time) {
        const TE_Event &evt = write_requests.at(s.waiting.begin()->id);
        const PEAT_Bool is_packet = evt.remainder <= unit_length;
        PEAT_Float begins = s.time;
        for (const PET_Fabric::Part &part : fabric.get_path(evt.n_src, evt.n_dst).parts) {
            const PEAT_Float buffer = fabric.resources[part.resource].buffer;
            if (buffer <= 0 || (is_packet && part.level > 0)) // without a buffer the transfers take turns; a packet waits link by link
                continue;
            if (!s.speeds_known)
                share(s);
            PEAT_Float units;
            const PEAT_Float bytes = get_queue(s, part.resource, units);
            // a flow takes turns with the others from its first unit on: their units are in its speed
            begins += part.share * (is_packet ? bytes : bytes - units) / get_speed(part.resource, evt.tr_env.general_bw);
        }
        s.ready.push_back({evt.uniq_id, begins});
        s.waiting.erase(s.waiting.begin());
    }
    for (std::vector<Ready_Transfer>::iterator it = s.ready.begin(); it != s.ready.end();) {
        const TE_Event &evt = write_requests.at(it->id);
        if (!may_start(s, evt)) {
            ++it;
            continue;
        }
        const PEAT_Float length = (PEAT_Float)evt.remainder;
        if (evt.remainder > unit_length) {
            s.flows.push_back({evt.uniq_id, &fabric.get_path(evt.n_src, evt.n_dst), evt.tr_env.general_bw, length, it->begins});
            s.speeds_known = false;
        } else {
            const size_t choice = fabric.is_spread() ? s.packets_num++ : (size_t)evt.n_dst;
            s.packets.push_back({evt.uniq_id, evt.n_src, evt.n_dst, evt.src, evt.dst, length, evt.tr_env.general_bw, (size_t)evt.n_src, choice, s.time, s.time + length / evt.tr_env.general_bw, it->begins});
        }
        it = s.ready.erase(it);
    }
}
/* The transfers that stand before the link and what is left of them: the link is full and nothing before it holds them up. Those that wait
   for the end of another one of their node or pair follow it without a gap, they stand there too */
PEAT_Float Fabric_Timeline::get_standing_bytes(const State &s, size_t resource, PEAT_Num &transfers) const
{
    PEAT_Float bytes = 0;
    transfers = 0;
    if (s.flows.empty() || !filled[resource])
        return 0;
    const auto stands_here = [&](const PET_Fabric::Path &path) {
        int level = -1, full_level = -1; // of this link, of the first full one
        for (const PET_Fabric::Part &part : path.parts) {
            if (part.resource == resource)
                level = part.level;
            if (full_level < 0 && filled[part.resource])
                full_level = part.level;
        }
        return level >= 0 && full_level == level;
    };
    for (const Flow &flow : s.flows)
        if (stands_here(*flow.path)) {
            transfers++;
            bytes += flow.left;
        }
    for (const Ready_Transfer &ready : s.ready) {
        const TE_Event &evt = write_requests.at(ready.id);
        if (stands_here(fabric.get_path(evt.n_src, evt.n_dst)))
            bytes += (PEAT_Float)evt.remainder;
    }
    return bytes;
}
/* The bytes that go through the link before those of a transfer that comes now: a unit of every flow that stands there (units), and what
   more the buffer has */
PEAT_Float Fabric_Timeline::get_queue(const State &s, size_t resource, PEAT_Float &units) const
{
    PEAT_Num transfers;
    const PEAT_Float bytes = get_standing_bytes(s, resource, transfers);
    units = std::min(bytes, (PEAT_Float)transfers * (PEAT_Float)unit_length);
    return std::max(units, std::min(bytes, fabric.resources[resource].buffer));
}
/* How long the bytes of the flows that stand before the link hold a packet up */
PEAT_Float Fabric_Timeline::get_flows_wait(State &s, size_t resource, PEAT_Float bw)
{
    if (!s.speeds_known)
        share(s);
    if (s.flows.empty() || flows_num[resource] == 0)
        return 0;
    const PET_Fabric::Resource &r = fabric.resources[resource];
    const PEAT_Float unit = (PEAT_Float)unit_length, speed = get_speed(resource, bw); // bw: of the packet alone
    if (!filled[resource]) // nothing stands there; a unit may be going through, a half of it is left on average
        return (1 - capacity_left[resource] / (r.capacity > 0 ? r.capacity : (PEAT_Float)r.lines)) * unit / speed / 2;
    PEAT_Float units;
    const PEAT_Float bytes = get_queue(s, resource, units);
    return (bytes > 0 ? bytes : unit / 2) / speed;
}
/* A packet comes to a link or a switch at the time given; returns when it begins to go through. flows_wait:
   for the bytes of the flows, get_flows_wait() */
PEAT_Float Fabric_Timeline::enter_queue(State &s, size_t resource, const Packet &packet, PEAT_Float time, PEAT_Float flows_wait, PEAT_Bool write)
{
    if (!s.speeds_known)
        share(s); // the queue may be new
    Queue &queue = s.queues[resource];
    const PEAT_Float packets_wait = queue.bytes > 0 ? queue.bytes / queue.speed : 0;
    const PEAT_Float start = std::max(time + std::max(packets_wait, flows_wait), queue.last_start);
    queue.bytes += packet.length;
    queue.bw = packet.bw;
    queue.last_start = start;
    s.speeds_known = false;
    if (write)
        fabric.resources[resource].bytes += packet.length;
    return start;
}
/* Every packet whose beginning has come to a switch by now goes to the next link */
void Fabric_Timeline::move_packets(State &s, PEAT_Bool write)
{
    for (PEAT_Bool moved = true; moved;) {
        moved = false;
        for (Packet &packet : s.packets) {
            if (packet.vertex == (size_t)packet.n_dst || packet.head > s.time)
                continue;
            moved = true;
            PEAT_Float start = s.time;
            const PET_Switch *sw = fabric.get_switch(packet.vertex);
            if (sw && sw->capacity != PET_Switch::ANY_SPEED) {
                start = enter_queue(s, sw->capacity, packet, start, get_flows_wait(s, sw->capacity, packet.bw), write);
                packet.tail = std::max(packet.tail, start + packet.length / get_speed(sw->capacity, packet.bw));
            }
            const PET_Fabric::Link &link = fabric.get_next_link(packet.vertex, packet.n_dst, packet.choice);
            const PEAT_Float line_bw = std::min(get_speed(link.resource, packet.bw) / (PEAT_Float)link.lines, packet.bw);
            const PEAT_Bool is_first = packet.vertex == (size_t)packet.n_src;
            const PEAT_Float flows_wait = is_first && fabric.resources[link.resource].buffer > 0 ? packet.begins - s.time : get_flows_wait(s, link.resource, packet.bw);
            start = enter_queue(s, link.resource, packet, start, flows_wait, write);
            packet.tail = std::max(packet.tail, start + packet.length / line_bw);
            if (is_first)
                packet.sent = packet.tail;
            packet.vertex = link.to;
            const PET_Switch *next = fabric.get_switch(link.to);
            const PEAT_Float latency = link.latency + (next ? next->latency : 0);
            packet.head = start + latency;
            packet.tail += latency;
            if (!next) { // received: the rest of the latency is that of the two nodes
                const TE_Event &evt = packet.is_sent ? read_requests.at(std::make_pair(ON_ITS_WAY, packet.received_id)) : write_requests.at(packet.id);
                const PEAT_Float path_latency = (PEAT_Float)fabric.get_latency_change(packet.n_src, packet.n_dst);
                packet.head = packet.tail + std::max((PEAT_Float)evt.tr_env.general_lat - path_latency - fabric.get_profile_latency(), 1.0);
            }
        }
    }
}
/* For the report: the transfers have gone on for this time */
void Fabric_Timeline::count_use(const State &s, PEAT_Float time)
{
    std::map<size_t, PEAT_Num> transfers;
    for (const Flow &flow : s.flows) {
        if (flow.begins > s.time)
            continue;
        for (const PET_Fabric::Part &part : flow.path->parts) {
            transfers[part.resource]++;
            fabric.resources[part.resource].bytes += std::min(flow.speed * time, flow.left) * part.share;
        }
    }
    for (const auto &used : transfers) {
        fabric.resources[used.first].busy += time;
        if (is_full(used.first))
            fabric.resources[used.first].full += time;
    }
    for (const auto &q : s.queues) {
        if (q.second.bytes <= 0)
            continue;
        if (!q.second.shared)
            fabric.resources[q.first].busy += std::min(time, q.second.bytes / q.second.speed);
        transfers[q.first]++;
    }
    for (const auto &used : transfers)
        fabric.resources[used.first].max_transfers = std::max(fabric.resources[used.first].max_transfers, used.second);
}
/* The network goes on until the next end of a transfer, if there is one by clk. write: it is the state of the timeline, not a copy */
Fabric_Timeline::End Fabric_Timeline::run(State &s, PEAT_Clock clk, PEAT_Bool write)
{
    const PEAT_Float nothing = std::numeric_limits<PEAT_Float>::infinity();
    s.speeds_known = false; // capacity_left and flows_num may be those of another state
    for (;;) {
        start_transfers(s);
        move_packets(s, write);
        if (!s.speeds_known)
            share(s);
        End end;
        PEAT_Float till = nothing;
        size_t ended = 0;
        for (size_t i = 0; i < s.flows.size(); i++) {
            if (s.flows[i].begins > s.time) {
                if (s.flows[i].begins < till) {
                    till = s.flows[i].begins;
                    end.type = END_NONE;
                }
                continue;
            }
            const PEAT_Float finish = s.time + s.flows[i].left / s.flows[i].speed;
            if (finish < till) {
                till = finish;
                end.type = END_FLOW_SENT;
                ended = i;
            }
        }
        for (size_t i = 0; i < s.packets.size(); i++) {
            const Packet &packet = s.packets[i];
            const PEAT_Bool received = packet.vertex == (size_t)packet.n_dst;
            const PEAT_Float finish = packet.is_sent ? packet.head : packet.sent;
            if (packet.is_sent && !received) {
                if (packet.head < till) {
                    till = packet.head;
                    end.type = END_NONE;
                }
                continue;
            }
            if (finish < till) {
                till = finish;
                end.type = packet.is_sent ? END_PACKET_RECEIVED : END_PACKET_SENT;
                ended = i;
            }
            if (!received && packet.head < till) {
                till = packet.head;
                end.type = END_NONE;
            }
        }
        for (const auto &q : s.queues)
            if (q.second.shared && q.second.bytes > 0 && s.time + q.second.bytes / q.second.speed < till) {
                till = s.time + q.second.bytes / q.second.speed;
                end.type = END_NONE;
            }
        if (!s.waiting.empty() && (PEAT_Float)s.waiting.begin()->start < till) {
            till = (PEAT_Float)s.waiting.begin()->start;
            end.type = END_NONE;
        }
        if (till == nothing || std::ceil(till) > (PEAT_Float)clk)
            return End();
        const PEAT_Float length = std::max(till - s.time, 0.0);
        if (write)
            count_use(s, length);
        for (Flow &flow : s.flows) {
            if (flow.begins <= s.time)
                flow.left = std::max(flow.left - flow.speed * length, 0.0);
            else if (flow.begins <= till)
                s.speeds_known = false;
        }
        for (std::map<size_t, Queue>::iterator it = s.queues.begin(); it != s.queues.end();) {
            Queue &queue = it->second;
            if (queue.bytes > 0) {
                // by the time of its end, not by the bytes left: rounded, they may be too few to move the time
                const PEAT_Bool is_over = s.time + queue.bytes / queue.speed <= till;
                queue.bytes = is_over ? 0 : std::max(queue.bytes - queue.speed * length, 0.0);
                if (is_over && queue.shared)
                    s.speeds_known = false;
            }
            if (queue.bytes <= 0 && queue.last_start <= till)
                it = s.queues.erase(it);
            else
                ++it;
        }
        s.time = std::max(s.time, till);
        if (end.type == END_NONE)
            continue;
        end.finish = (PEAT_Clock)std::ceil(till);
        if (end.type == END_FLOW_SENT) {
            end.id = s.flows[ended].id;
            s.flows.erase(s.flows.begin() + ended);
            s.speeds_known = false;
        } else {
            end.id = end.type == END_PACKET_SENT ? s.packets[ended].id : s.packets[ended].received_id;
            if (end.type == END_PACKET_SENT)
                s.packets[ended].is_sent = true;
            else
                s.packets.erase(s.packets.begin() + ended);
        }
        return end;
    }
}
TE_Event *Fabric_Timeline::insert(TE_Event *evt)
{
    const PEAT_LNum packets = evt->size > 0 ? (evt->size + packet_length - 1) / packet_length : 1; // as in SEQ_Timeline
    evt->num_units = 0;
    evt->remainder = packets * packet_length;
    evt->ideal_finish = (PEAT_Clock)((PEAT_Float)evt->start + evt->remainder / get_bw(evt));
    evt->src_timeline = evt->dst_timeline = this;
    insert_mutex.lock(); // the nodes are estimated in parallel
    if (next_end.type == END_NONE || evt->start < next_end.finish) {
        next_end = End();
        valid_till = PEAT_INVALID_CLOCK;
    }
    TE_Event *inserted = TE_Timeline::insert(evt);
    state.waiting.insert({evt->start, evt->src, evt->uniq_id});
    insert_mutex.unlock();
    return inserted;
}
void Fabric_Timeline::predict(PEAT_Clock clk)
{
    if (next_end.type != END_NONE || (valid_till != PEAT_INVALID_CLOCK && valid_till >= clk))
        return;
    State copy = state;
    next_end = run(copy, clk, false);
    valid_till = clk;
}
/* The first transfer to be sent completely, NULL if something else ends before or nothing does by clk. write: false predicts it, true completes it */
TE_Event *Fabric_Timeline::update_write(PEAT_Clock clk, PEAT_Bool write)
{
    predict(clk);
    if ((next_end.type != END_FLOW_SENT && next_end.type != END_PACKET_SENT) || next_end.finish > clk) {
        if (write)
            pet_throw_error(NULL, NULL, NULL, "No transfer to complete in the network.\n");
        return NULL;
    }
    TE_Event &sent = write ? tuw_event : tw_event;
    sent = write_requests.at(next_end.id);
    sent.finish = sent.t_finish = std::max(next_end.finish, sent.ideal_finish);
    sent.stage_finish = (PEAT_Float)sent.finish;
    if (!write)
        return &tw_event;
    const End end = run(state, LLONG_MAX, true);
    if (end.id != next_end.id || end.type != next_end.type)
        pet_throw_error(sent.owner->pet_core, sent.owner, &sent, "Write/no_write mistmatch");
    next_end = End();
    valid_till = PEAT_INVALID_CLOCK;
    TE_Event received = sent;
    received.convert_event(&sent, sent.start);
    received.t_finish = LLONG_MAX;
    received.finish = PEAT_INVALID_CLOCK;
    received.ideal_finish = sent.finish + sent.tr_env.general_lat;
    received.stage_finish = end.type == END_PACKET_SENT ? ON_ITS_WAY : (PEAT_Float)received.ideal_finish;
    const PEAT_UID received_id = TE_Timeline::insert(&received)->uniq_id;
    for (Packet &packet : state.packets)
        if (packet.is_sent && packet.received_id == PEAT_INVALID_INDEX)
            packet.received_id = received_id;
    update_completed_event(false);
    return &tuw_event;
}
/* A flow is received its latency after it was sent: the channel of the receiver was among the links already. A packet: when it has come */
TE_Event *Fabric_Timeline::update_read(PEAT_Clock clk, PEAT_Bool write)
{
    predict(clk);
    const PEAT_Bool flow_received = !read_requests.empty() && read_requests.begin()->first.first < ON_ITS_WAY && read_requests.begin()->second.ideal_finish <= clk;
    const PEAT_Bool packet_received = next_end.type == END_PACKET_RECEIVED && next_end.finish <= clk;
    if (!flow_received && !packet_received)
        return NULL;
    TE_Event &received = write ? tur_event : tr_event;
    if (flow_received && !(packet_received && next_end.finish < read_requests.begin()->second.ideal_finish)) {
        received = read_requests.begin()->second;
    } else {
        received = read_requests.at(std::make_pair(ON_ITS_WAY, next_end.id));
        received.ideal_finish = next_end.finish;
        if (write) {
            const End end = run(state, LLONG_MAX, true);
            if (end.id != next_end.id || end.type != next_end.type)
                pet_throw_error(received.owner->pet_core, received.owner, &received, "Write/no_write mistmatch");
            next_end = End();
            valid_till = PEAT_INVALID_CLOCK;
        }
    }
    received.finish = received.t_finish = received.ideal_finish;
    if (write)
        update_completed_event(true);
    return &received;
}
void Fabric_Timeline::print_use(PEAT_Ratio run_time, PEAT_Ratio freq) const
{
    std::vector<const PET_Fabric::Resource *> used;
    size_t width = 8;
    for (const PET_Fabric::Resource &resource : fabric.resources)
        if (resource.max_transfers > 0) {
            used.push_back(&resource);
            width = std::max(width, resource.name.size());
        }
    if (used.empty())
        return;
    std::stable_sort(used.begin(), used.end(), [](const PET_Fabric::Resource *a, const PET_Fabric::Resource *b) { return a->full > b->full; });
    const size_t shown = std::min(used.size(), (size_t)40);
    const std::string rule(width + 78, '-');
    printf("\nEstimated use of the links and switches of the network (the first %zu of %zu): with a transfer (Busy), with no speed left for one more (Full)\n%s\n", shown, used.size(), rule.c_str());
    printf("%-*s  %15s  %11s %6s  %11s %6s  %5s  %8s\n%s\n", (int)width, "Link", "Bytes", "Busy, s", "%", "Full, s", "%", "Max", "Bytes/ns", rule.c_str());
    const auto percent = [&](PEAT_Ratio time) { return run_time > 0 ? 100 * time / run_time : 0; };
    for (size_t i = 0; i < shown; i++) {
        const PEAT_Ratio busy = used[i]->busy / freq, full = used[i]->full / freq;
        printf("%-*s  %15.0f  %11.6f %6.2f  %11.6f %6.2f  %5lld  %8.2f\n", (int)width, used[i]->name.c_str(), used[i]->bytes, busy, percent(busy), full, percent(full), (long long)used[i]->max_transfers,
               busy > 0 ? used[i]->bytes / busy / 1e9 : 0);
    }
    printf("%s\n", rule.c_str());
}
