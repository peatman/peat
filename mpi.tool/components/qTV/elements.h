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

#ifndef __ELEMENTS_H__
#define __ELEMENTS_H__

#include <QFileInfo>
#include <QPen>
#include <QProgressBar>
#include <QProgressDialog>
#include <QScrollBar>
#include <QStatusBar>
#include <QTableWidget>
#include <QTreeWidget>
#include <array>
#include <atomic>
#include <mutex>

#include "globals.h"
#include "trace_info.h"
#include "tv_event.h"
#define QTV_TR_VECTOR

#define outputDouble(x) QString("%L1").arg(PEAT_Ratio(x), 8, 'f', 0)
struct QTV_Viewport {
    PEAT_Clock start, end;
    QTV_Viewport(PEAT_Clock s = 0, PEAT_Clock e = 0) : start(s), end(e) {};
};
// Layout of the picture: a rank has TV_MAX_TIMELINES timelines from top to bottom, a timeline has rows (threads) of
// thread_height pixels; a timeline without rows takes no place.
struct Elements_Paint {
    int width, height;
    int thread_height;
    int class_timeline[TV_CLASS_MAX]; // TV_Class -> timeline, as the picture was drawn (TV_TraceParts::timeline_of)
    std::vector<qint32> rank_ulc;     // per drawn rank: top of its first timeline
    std::vector<qint32> rank_height;  // per drawn rank: all of its rows
    std::vector<qint32> tl_ulc;       // per drawn rank and timeline (r * TV_MAX_TIMELINES + timeline): top of the timeline
    std::vector<qint32> tl_rows;      // per drawn rank and timeline: number of rows
    std::vector<char> hidden; // per drawn row: the rank was hidden (TV_TraceParts::hidden_ranks) when the picture was made
    void clear(int ranks)
    {
        width = height = thread_height = 0;
        for (int c = 0; c < TV_CLASS_MAX; c++)
            class_timeline[c] = 0;
        hidden.assign(ranks > 0 ? ranks : 0, 0);
        rank_ulc.assign(ranks > 0 ? ranks : 0, 0);
        rank_height.assign(ranks > 0 ? ranks : 0, 0);
        tl_ulc.assign(ranks > 0 ? size_t(ranks) * TV_MAX_TIMELINES : 0, 0);
        tl_rows.assign(ranks > 0 ? size_t(ranks) * TV_MAX_TIMELINES : 0, 0);
    }
    qint32 timeline_ulc(int r, int tl) const { return tl_ulc.at(size_t(r) * TV_MAX_TIMELINES + tl); }
    qint32 timeline_rows(int r, int tl) const { return tl_rows.at(size_t(r) * TV_MAX_TIMELINES + tl); }
    int timeline_of(int c) const { return class_timeline[c]; }
    // top of row 0 of the timeline of the class in drawn rank r
    qint32 class_ulc(int r, TV_Class c) const { return timeline_ulc(r, class_timeline[c]); }
    // top of the row of the event (e->thread) in drawn rank r
    qint32 event_y(int r, const TV_Event *e) const { return class_ulc(r, e->tv_class()) + thread_height * e->thread; }
    Elements_Paint() { clear(0); }
};
class Elements
{
    std::vector<std::list<TV_Event *>> psection;
#ifdef _OPENMP
    String_Split *trace_line_MPIs;
    String_Split *trace_line_TRCs; // trace-specific lines
    String_Split *trace_line_binds;
    String_Split *trace_line_transports;
#else
    String_Split trace_line_MPI;
    String_Split trace_line_TRC; // trace-specific line
    String_Split trace_line_bind;
    String_Split trace_line_transport;
#endif
    PTP *ptp; 
    Model_ID *model_id; 
    std::vector<PEAT_Clock> tsc_predictor;
    std::vector<PEAT_Clock> transport_tsc_predictor;
  public:
    Elements(QFileInfo &name, TV_TraceParts *swn);
    ~Elements();
    bool load_model_data(QProgressBar *pb, QScrollBar *sr,
                         std::map<PEAT_Rank, std::string> &mpi_file_names,
                         std::map<PEAT_Rank, std::string> &bind_file_names,
                         std::map<PEAT_Rank, std::string> &transport_file_names,
                         const std::set<PEAT_Rank> &ranks_to_load,
                         int tmin, int tmax, int load_threads, TV_TraceParts &ign);
    bool parse_trace_info_file(
        QFileInfo &trace_info,
        std::map<PEAT_Rank, std::string> &mpi_file_names,
        std::map<PEAT_Rank, std::string> &bind_file_names,
        std::map<PEAT_Rank, std::string> &transport_file_names,
        const std::set<PEAT_Rank> &ranks_to_load);

    void draw_elements(QProgressBar *pb, QScrollBar *sr, QImage *finalImage, QImage *threadImages[], int render_threads, qint32 start, qint32 stop);
    void draw_elements(QProgressBar *pb, QScrollBar *sr, QImage *finalImage, QImage *threadImages[], int render_threads, const qreal start_time, const qreal stop_time);
    void move_viewport(int direction);
    void add_unknown_functions();
    PEAT_Bool get_event(const PEAT_Rank rank, File_Storage_GZ *input_MPI, PEAT_Clock min_clock, PEAT_Clock max_clock, TV_Event **event, PTP *ptp = NULL);
    PEAT_Bool get_message(const PEAT_Rank rank, File_Storage_GZ *input_bind, TV_TraceParts &tp);
    PEAT_Bool get_transport_event(const PEAT_Rank rank, File_Storage_GZ *input_transport, TV_Transport_Event **event);
    void compact_events(int nthreads);
    void compact_transport_events(int nthreads);
    
    bool find_idx(PEAT_Rank rank, PEAT_UID idx);
    TV_Event *find_event(PEAT_Rank rank, PEAT_UID top_id) const;             // top-level record by its id
    TV_Event *find_event(PEAT_Rank rank, const PEAT_Event_IDs &ids) const;    // any record by its id path
    int bind_ids(const String_Split &line, int pos, PEAT_Rank rank, PEAT_Event_IDs &ids) const; // id and init id columns of a bind record, returns the next field
    // the top-level records on the row (timeline, thread) of the rank that cover clk, appended to found in start order
    template <typename T>
    void events_at(const std::vector<T *> &v, PEAT_Clock max_duration, PEAT_Clock clk, int thread, int timeline, std::vector<TV_Event *> &found) const;
    void resolve_collectives(TV_TraceParts &tp); // draws pending_colls once bind_completion_map is complete
    TV_Transport_Event *find_transport_event(PEAT_Rank rank, PEAT_Clock clk, int thread) const;

    void clear();
    inline PEAT_UID fsize() const
    { // number of function stored
        PEAT_UID result = 0;
        for (std::vector<std::vector<TV_Event *>>::const_iterator it_rank = eventsV.begin(); it_rank != eventsV.end(); ++it_rank) {
            result += it_rank->size();
        }
        return result;
    }
    inline PEAT_UID transport_size() const
    { // number of transport events stored
        PEAT_UID result = 0;
        for (std::vector<std::vector<TV_Transport_Event *>>::const_iterator it_rank = events_transportV.begin(); it_rank != events_transportV.end(); ++it_rank) {
            result += it_rank->size();
        }
        return result;
    }
    inline PEAT_UID msize() const
    { // number of messages stored
        PEAT_UID result = 0;
        for (std::vector<std::map<PEAT_Clock, TV_Message>>::const_iterator it_rank = messages.begin(); it_rank != messages.end(); ++it_rank) {
            result += it_rank->size();
        }
        return result;
    }
    // most threads of the class in drawn rank t
    inline PEAT_Thread get_class_threads(PEAT_Rank t, int c) const
    {
        return max_class_tid.at(ranks_to_load_v.at(t))[c];
    }

    inline PEAT_Rank get_draw_rank_count() const
    {
        return ranks_to_load_v.size();
    }
    inline PEAT_Rank get_total_rank_count() const
    {
        return ranks_to_load_v_rev.size();
    }
    inline qreal get_left_bound() const
    {
        return zoom_time_start;
    }
    inline qreal get_right_bound() const
    {
        return zoom_time_stop;
    }
    inline qreal get_model_left_bound() const
    {
        return model_time_start;
    }
    inline qreal get_model_right_bound() const
    {
        return model_time_stop;
    }
    inline qreal get_frequency() const
    {
        return trace_info.freq;
    }
    inline qreal get_no_draw_elems() const
    {
        return no_draw_elems;
    }
    inline int get_current_candidate() const
    {
        return current_candidate;
    }
    void reset_zoom()
    {
        zoom_time_start = model_time_start;
        zoom_time_stop = model_time_stop;
    }
    void update_zoom(qreal zt, qreal zp)
    {
        zoom_time_start = zt;
        zoom_time_stop = zp;
    }
    std::vector<PEAT_Rank> &get_loaded_ranks()
    {
        return ranks_to_load_v;
    }
    // Ranks hidden in the picture on the screen (not the ones requested for the next redraw): by row and by rank.
    inline bool row_hidden(size_t row) const
    {
        return row < paint.hidden.size() && paint.hidden[row];
    }
    inline bool rank_hidden(PEAT_Rank rank) const
    {
        return rank >= 0 && static_cast<size_t>(rank) < ranks_to_load_v_rev.size() && row_hidden(ranks_to_load_v_rev[rank]);
    }
    // current, min, max are the mouse cursor coordinates
    inline PEAT_Clock convert_mouse_to_ticks(long current, long min, long max) const
    {
        return static_cast<PEAT_Clock>(zoom_time_start + (((zoom_time_stop - zoom_time_start) * current) / qAbs(max - min)));
    }

    inline void get_minmax(int &tmin, int &tmax) const
    {
        tmin = (zoom_time_start - trace_info.rank_times.at(0).t1) * 100 / (trace_info.rank_times.at(0).t4 - trace_info.rank_times.at(0).t1);
        tmax = (zoom_time_stop - trace_info.rank_times.at(0).t1) * 100 / (trace_info.rank_times.at(0).t4 - trace_info.rank_times.at(0).t1);
        if (tmax == tmin) {
            if (tmax < 100)
                tmax++;
            else
                tmin--;
        }
        return;
    }

    void get_functions_in_region(QTableWidget *mpi_tw, QTableWidget *omp_tw, QTableWidget *gpu_tw, QTableWidget *transport_tw, const PEAT_Clock start, const PEAT_Clock stop, const PEAT_Num height) const;
    void get_messages_in_region(QTableWidget *initiation, QTableWidget *completion, QTableWidget *p2p, QTreeWidget *collective, QTableWidget *gpu, const PEAT_Clock start, const PEAT_Clock stop, const PEAT_Num height) const;
    void get_user_addresses_in_region(QTreeWidget *tw, const PEAT_Clock start, const PEAT_Clock stop, const PEAT_Num height) const;
    TV_Event *get_event(int x, int y, int width) const;                       // the first of get_events, NULL if none
    void get_events(int x, int y, int width, std::vector<TV_Event *> &found) const; // all records under the point: every class on its timeline
    Trace_Info &get_trace_info()
    {
        return trace_info;
    }
    void update_src_dirs() { trace_info.update_src_dirs(); };
    PEAT_Bool find_coll_most_imbalance();
    PEAT_Bool find_coll_least_bw(PEAT_Message_Size cutoff);
    PEAT_Bool find_p2p_most_imbalance();
    PEAT_Bool find_p2p_least_bw(PEAT_Message_Size cutoff);
    // The views found by the last find_coll_*/find_p2p_* call, ordered from the best one (key is the metric).
    const std::map<double, QTV_Viewport> &get_candidates() const
    {
        return candidates;
    }
    bool select_candidate(int index); // zooms to the candidate, false if there is no such one
    PEAT_Bool find_p2p_late(bool sender); // late sender (true) or late receiver (false) messages, the longest wait first

    // Rendering can be cancelled from the event loop it runs (see draw_elements): the picture stays incomplete.
    // Loading can be cancelled the same way: what has been read by then stays loaded.
    void cancel_loading() { cancel_load = true; }
    bool loading_cancelled() const { return cancel_load; }
    void cancel_drawing() { cancel_draw = true; }
    bool drawing_cancelled() const { return cancel_draw; }
    QRect get_event_rect(const TV_Event *e, int width) const;                         // place of an event in the picture of the current view
    void get_peers(const TV_Event *e, std::vector<const TV_Event *> &peers) const; // events joined with it by message lines

    // The nearest call of a function (top-level or nested into another call) that starts after (direction > 0)
    // or before (direction < 0) the given time, on one rank or on any loaded one (rank < 0). NULL when there is none.
    const TV_Event *find_function(PEAT_MPI_Func_ID func_id, PEAT_Rank rank, int direction, PEAT_Clock from) const;

    // Aggregated numbers of the events and p2p messages of a time window.
    struct Func_Stat {
        PEAT_UID calls = 0;
        double total = 0; // clocks inside the window
        double full = 0;  // clocks of the whole calls, also outside of the window
        PEAT_Clock min = LLONG_MAX, max = 0;
        int group = 0; // see tv_event_group_name()
    };
    struct Rank_Stat {
        PEAT_UID mpi_calls = 0;
        double mpi_time = 0; // clocks inside the window, summed over the threads
    };
    struct Pair_Stat {
        PEAT_UID messages = 0;
        PEAT_Message_Size bytes = 0;
    };
    struct Statistics {
        std::map<std::pair<PEAT_MPI_Func_ID, bool>, Func_Stat> funcs; // function, and whether these are calls nested into other calls
        std::map<PEAT_Rank, Rank_Stat> ranks; // every loaded rank
        std::map<std::pair<PEAT_Rank, PEAT_Rank>, Pair_Stat> pairs; // sender, receiver
    };
    void get_statistics(PEAT_Clock start, PEAT_Clock stop, Statistics &stats) const;
    // rank statistic
    Address_File_Storage *user_regions;

    friend QDebug operator<<(QDebug, Elements const &);
    ALT_ALLOCATOR()

  private:
    std::vector<PEAT_Rank> ranks_to_load_v;
    std::vector<PEAT_Rank> ranks_to_load_v_rev;

    // Event data structures
    // typedef std::map<PEAT_Clock, TV_Event*>::const_iterator EventRankTypeConstIter;
    typedef std::vector<TV_Event *>::const_iterator EventRankTypeConstIter;
    // Local (non-std) binary search by e_time.func.in, tolerant of NULL entries (see compact_events/
    // compact_transport_events). Templated on the pointee type so it works for both TV_Event and TV_Transport_Event.
    template <typename T>
    typename std::vector<T *>::const_iterator lower_bound(const std::vector<T *> &it_rank, PEAT_Clock start_time) const
    {
        PEAT_UID index = 0;
        PEAT_UID max_index = it_rank.size() - 1;
        PEAT_UID min_index = 0;
        do {
            index = (min_index + max_index) / 2;
            const T *event = it_rank.at(index);
            while (event == NULL && index < max_index - 1) {
                event = it_rank.at(++index);
            };

            if (event == NULL)
                index = (min_index + max_index) / 2; // restart

            while (event == NULL && index > min_index + 1) {
                event = it_rank.at(--index);
            };

            if (event == NULL)
                break;

            if (event->e_time.func.in == start_time)
                break;

            if (event->e_time.func.in < start_time) {
                min_index = index;
                // continue;
            }
            if (event->e_time.func.in > start_time) {
                max_index = index;
                // continue;
            }
        } while (max_index - min_index > 1);
        if (min_index < max_index) {
            const T *event = it_rank.at(max_index);
            if (event->e_time.func.in < start_time) {
                return it_rank.begin() + max_index;
            }
        }
        return it_rank.begin() + min_index;
    }

    // std::map<PEAT_Rank, std::map<PEAT_Clock, TV_Event*> > events;//map<rank, map<tscIn, Function> >
    std::vector<std::array<PEAT_Thread, TV_CLASS_MAX>> max_class_tid; // rank -> TV_Class -> most threads

    // rank -> (post ids -> completion ids), from PEAT_RT_Bind_Completion/Initiation/Destroying lines, filled
    // while reading that rank's own bind file. A PEAT_RT_Bind_Peer line's receiver side names the post
    // (phase[1]); this lets get_message substitute the completion event instead, without mat having to
    // duplicate the completion's ids into every peer line (see P2PAL::print_bind).
    std::vector<std::map<PEAT_Event_IDs, PEAT_Event_IDs>> bind_completion_map;

    // rank -> (persistent init ids -> ids of the Start records that started it, in trace order), from
    // PEAT_RT_Bind_Initiation lines. Lets resolve_collectives() find the k-th start of a persistent collective.
    std::vector<std::map<PEAT_Event_IDs, std::vector<PEAT_Event_IDs>>> bind_initiation_map;

    // PEAT_RT_Bind_Peer lines, kept until every bind file is read: the receiver's completion line may follow
    // the peer line (or live in another file than the peer line), so they are resolved after the read loop.
    struct Pending_Peer {
        PEAT_Rank from_rank;
        PEAT_Event_IDs from_ids;
        PEAT_Rank to_rank;
        PEAT_Event_IDs to_ids;
    };
    std::vector<std::vector<Pending_Peer>> pending_peers; // indexed by the rank of the file the line was read from
    std::vector<std::vector<size_t>> pending_colls;       // same indexing: positions in coll[file rank] whose messages are drawn once completions are known

    // Messages related data structures
    std::vector<std::map<PEAT_UID, TV_Message>> messages;
    std::map<double, QTV_Viewport> candidates;
    std::map<double, QTV_Viewport>::iterator candidates_it;
    int current_candidate;
#ifdef _OPENMP
    std::mutex *locks;
#endif
    // Collective related data structures
    struct Collective {
        PEAT_MPI_Func_ID func_id;
        PEAT_Bool completion; // events are the completions (Wait/Test/...) of a nonblocking/persistent collective, not its starts
        Collective() : func_id(TMPI_FUNC_ID_NONE), completion(false) {}
        std::map<PEAT_Rank, TV_Event *> events;
        ALT_ALLOCATOR()
    };
    std::vector<std::vector<Collective>> coll; // techically outer vector is not required. It's only to get rid of lock/unlock while doing push_back to coll
    std::vector<std::vector<TV_Event *>> eventsV;
    std::vector<std::vector<TV_Transport_Event *>> events_transportV;
    // per rank: the longest top-level record of eventsV / events_transportV; the records covering a moment start
    // no earlier than this before it (see events_at)
    std::vector<PEAT_Clock> max_event_duration, max_transport_duration;
#ifdef QTV_TR_VECTOR
    std::vector<std::vector<PEAT_UID>> events_tr;
    std::vector<std::vector<PEAT_UID>> events_transport_tr;
#else
    std::vector<std::map<PEAT_UID, TV_Event*>> events_tr;
    std::vector<std::map<PEAT_UID, TV_Event*>> events_transport_tr;
#endif

    bool find_collective(Collective &entry);
    Trace_Info trace_info;
    QFileInfo trace_info_file;
    PEAT_Clock model_time_stop;
    PEAT_Clock model_time_start;
    qreal zoom_time_start;
    qreal zoom_time_stop;
    qint32 no_draw_elems;
    std::atomic<bool> cancel_draw{false};
    std::atomic<bool> cancel_load{false};
    TV_TraceParts *shown;
    bool add_event(TV_Event* event, TV_TraceParts& tp);
    bool add_transport_event(TV_Transport_Event* event, TV_TraceParts& tp);
    void add_message(TV_Event *from, TV_Event *to, TV_Pen_Message_Type type, TV_TraceParts &tp, PEAT_Rank rank = PEAT_ERROR_INVALID_PARAM, PEAT_UID index = PEAT_INVALID_INDEX);
    void cut_events(PEAT_Rank rank, PEAT_UID max_uid)
    {
        eventsV[rank].resize(max_uid);
#ifdef QTV_TR_VECTOR
        events_tr[rank].resize(max_uid);
#endif
    }
    void cut_transport_events(PEAT_Rank rank, PEAT_UID max_uid)
    {
        events_transportV[rank].resize(max_uid);
#ifdef QTV_TR_VECTOR
        events_transport_tr[rank].resize(max_uid);
#endif
    }

  public:
    Elements_Paint paint;
};

#endif // __ELEMENTS_H__
