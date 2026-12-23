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
$prototype {
    __DEBUG_PROLOG_MPI_LAYER__
    $buf_bottom
    $rbuf_bottom
    $cbuf_bottom
#ifndef _TRACTOR_PASSTHROUGH_
    int rv, i, comm_rank;
    MPI_Aint data_size = 0;
    int reused=0;
    int level=-1;              /* nesting level of this call, -1 if not traced */
    long long children_base=0; /* records of the next level existing at entry */
    long long tsc_entry,tsc_exit,tsc_mpi_entry,tsc_mpi_exit,local_tool_overhead,local_mpi_time;
    const PEAT_MPI_Func_ID_Through fidc=$funcid_through;
    int tid;
    msl_extras_counters counters;
    msl_mpi_event *event=NULL;
    bool l_skip_parse=mpi_skip_parse;

T_COUNTERS_DECL();

    $declare_ignore_status
    if(__builtin_expect((counting_permission[$funcid_through]>0 && !l_skip_parse),1)) {
        tsc_entry = peat_get_time();
        counting_permit+=2*counting_permission_pcontrol[$funcid_through];
        tid=__msl_get_tid();
        level=__msl_enter_call(tid);
        children_base=__msl_child_base(tid,level);
        __msl_allocate_event(tid,level,1,&event,&counters); //unconditional allocate
        $get_datasize
        $if_ignore_status
        $pre_event_message
        $pre_handle
T_COUNTERS_ENTRY();
        tsc_mpi_entry=peat_get_time();
    } //if(__builtin_expect((counting_permission[$funcid_through]>0 && !l_skip_parse),1))
#else
    int rv;
#endif
#ifdef _TRACTOR_PCALL_
    $Preturn=P$c_call;
#endif
#ifndef _TRACTOR_PASSTHROUGH_
    $skip_parse_update //conditional discard (potential reuse below)
    if (level>=0) __msl_leave_call(tid); /* also when the record was discarded */
    if(__builtin_expect((counting_permission[$funcid_through]>0 && !l_skip_parse),1)) {
        tsc_mpi_exit = peat_get_time();
        $reused if (event==NULL) __msl_allocate_event(tid,level,1,&event,&counters); //conditional allocate (if discared but couldn't be reused)
        if (!reused) ${mpi_internal}stack_unwind(gt_info(max_ret_level),counters.addrs,gt_info(ret_levels));
        event->func_id = $funcid_through;
        event->num_children += (short)(__msl_child_base(tid,level) - children_base);
        $transfer_bytes
        $comm
        $tag_peer
        $post_handle
        $offset
        $event_flag
        $event_request
        $event_status_begin
        $event_status
        $event_status_end
        $post_event_message
        $internal_comm_tracking
#ifdef _TRACTOR_EXTRA_FIELDS_
        $event_buf
        $event_rbuf
        $event_cbuf
#endif

        if (!reused) {
            event->tscs[0] = tsc_entry;
            event->tscs[1] = tsc_mpi_entry;
        }
T_COUNTERS_EXIT(counters);
        // counting_permit-=2*counting_permission_pcontrol[$funcid_through];
        event->tscs[2] = tsc_mpi_exit;
        T_VIRT2PHYS(event);
#ifdef _TRACTOR_COLLECT_STAT_
        overall_durations[$funcid_through] += tsc_mpi_exit - tsc_mpi_entry;
        overall_entries[$funcid_through]++;
        T_PREFETCH_COUNTER(overall_tool_overhead[$funcid_through]);
#endif
        T_PREFETCH_COUNTER(global_tool_overhead);
        $global_mpi_time
        tsc_exit = peat_get_time();
        event->tscs[3] = tsc_exit;
        __msl_check_chain(tid,level);
        local_tool_overhead=tsc_mpi_entry-tsc_entry+tsc_exit-tsc_mpi_exit;
        global_tool_overhead += local_tool_overhead;
#ifdef _TRACTOR_COLLECT_STAT_
        overall_tool_overhead[$funcid_through] += local_tool_overhead;
#endif
    } //if(__builtin_expect((counting_permission[$funcid_through]>0 && !l_skip_parse),1))
#endif
    __DEBUG_EPILOG_MPI_LAYER__
    $return
}

EOF
