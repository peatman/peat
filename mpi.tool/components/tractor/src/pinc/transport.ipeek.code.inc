#
# This file is part of PEAT (Performance Estimation & Analysing Toolkit).
# Copyright (C) 2026 by Alex Knyazev
#
# PEAT is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# PEAT is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with PEAT.  If not, see <https://www.gnu.org/licenses/>.
#

print <<EOF
$t_func_pointer
$prototype {
    __DEBUG_PROLOG_TRANSPORT_LAYER__
#ifndef _TRACTOR_PASSTHROUGH_
    $declare
    int i,temp_index=0;
    int reused=0;
    long long tsc_entry,tsc_exit,tsc_mpi_entry,tsc_mpi_exit,local_tool_overhead;
    const PEAT_MPI_Func_ID_Through fidc=$funcid_through;
    int tid;
    msl_event *f_event;
    bool l_skip_parse=!T_TRANSPORT_SHIM_OK || tractor_finished || t_transport_reentrant || (T_TRANSPORT_PERMIT==0);
    $rtdl // if necessary initialize pointer
    // init_transport_hooks();
    if(__builtin_expect((!l_skip_parse && counting_permission[$funcid_through]>0),1)) {
        tsc_entry = peat_get_time();
        tid=__msl_transport_get_tid();
        reused=__msl_transport_reuse_event(tid,&f_event,$funcid_through);
        if (!reused) __msl_transport_allocate_event(tid,&f_event,$funcid_through);
        tsc_mpi_entry=peat_get_time();
    } //if(__builtin_expect((!l_skip_parse && counting_permission[$funcid_through]>0),1))
#else
    $declare
#endif
    bool l_was_reentrant=t_transport_reentrant;
    t_transport_reentrant=true;
#ifdef _TRACTOR_PCALL_
    $call t_$funcname($funcpars);
#endif
    t_transport_reentrant=l_was_reentrant;
#ifndef _TRACTOR_PASSTHROUGH_
    if(__builtin_expect((!l_skip_parse && counting_permission[$funcid_through]>0),1)) {
        tsc_mpi_exit = peat_get_time();
#ifdef _TRACTOR_COLLECT_STAT_
        overall_durations[$funcid_through] += tsc_mpi_exit - tsc_mpi_entry;
        overall_entries[$funcid_through]++;
        T_PREFETCH_COUNTER(overall_tool_overhead[$funcid_through]);
#endif
        T_PREFETCH_COUNTER(global_tool_overhead);
        if (!reused) {
            f_event->func_id = $funcid_through;
            f_event->tscs[0] = tsc_entry;
            f_event->tscs[1] = tsc_mpi_entry-tsc_entry;
            f_event->transport.first_call=tsc_entry;
            f_event->transport.num_calls=1;
            f_event->transport.total_clocks_bitween_calls=0;
            tsc_exit = peat_get_time();
            f_event->tscs[2] = tsc_exit - tsc_mpi_exit;
            f_event->tscs[3] = tsc_exit - tsc_entry;
        } else {
            f_event->transport.total_clocks_bitween_calls+=tsc_entry - (f_event->tscs[3]+f_event->transport.first_call);
            f_event->tscs[1] += tsc_mpi_entry-tsc_entry;
            f_event->transport.num_calls++;
            tsc_exit = peat_get_time();
            f_event->tscs[2] += tsc_exit - tsc_mpi_exit;
            f_event->tscs[3] = tsc_exit - f_event->transport.first_call;
        }
        f_event->transport.found = $poll_found;
        local_tool_overhead=tsc_mpi_entry-tsc_entry+tsc_exit-tsc_mpi_exit;
        global_tool_overhead += local_tool_overhead;
#ifdef _TRACTOR_COLLECT_STAT_
        overall_tool_overhead[$funcid_through] += local_tool_overhead;
#endif
    } //if(__builtin_expect((!l_skip_parse && counting_permission[$funcid_through]>0),1))
#endif
    __DEBUG_EPILOG_TRANSPORT_LAYER__
    $return
}

EOF
