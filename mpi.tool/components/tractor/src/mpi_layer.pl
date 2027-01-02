#!/usr/bin/perl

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

use strict;
use Env;
use Switch;
#use List::Util qw(min);
use FindBin;
use lib("$FindBin::RealBin/../../common"); # relative to this script, not the cwd (CMake runs it in the build dir)
use t_comm_func;

####################################################################################

sub make_dup_call {
my $funcname=shift;
my $funcpars=shift;
$funcpars=t_comm_func::remove_typenames($funcpars);
if ($funcpars eq 'void' || $funcpars eq '') {
  return "${funcname}_internal(return_addr)";
}else{
  return "${funcname}_internal($funcpars,return_addr)";
}
}

my $print_extended_stuff=0;
my $use_pragma_weak=0;
my $parse_mpi_internal=0;
my $mpifuncs;
my $mpilayer;
my $mpi_h_file="";
my $mpilevel=1;
my $funccount=0;
# the event-class wrappers below are set by the *_shim_file subs only: they go to the shim sources, never to the core
my $parse_gpu_cl=0; # OpenCL wrappers (-C cl=<file>, gpu_shim_file)
my $parse_gpu_ze=0; # Level Zero wrappers (-C ze=<file>, gpu_shim_file)
my $parse_llama=0;  # llama.cpp pipeline stage wrappers (-G <file>, llama_shim_file)
my $parse_ggml=0;   # ggml CPU kernel wrappers (-K <file>, llama_shim_file)
my $parse_cuda=0;   # cuBLAS wrappers of the CUDA shim (-U <file>, cuda_shim_file)
my $cuda_shim_out=""; # -U <file>: the source of the CUDA shim (cuBLAS wrappers only)
my $llama_shim_out=""; # -G <file>: the source of the llama.cpp shim (CLASS_LLAMA wrappers only)
my $ggml_shim_out="";  # -K <file>: the source of the ggml CPU kernel shim (CLASS_GGML_CPU wrappers only)
my @gpu_shim_out;      # -C cl=<file> / -C ze=<file>: the sources of the OpenCL / Level Zero shims
my $skip_core=0;
sub make_dup;
my @transport_layers; 
my $transport_reentrant_declared=0; # set once the t_transport_reentrant guard has been printed into the current output file

#my $prolog="
#$line[4]=~s/ //g;
#$line[5]=~s/ //g;
#$line[6]=~s/ //g;
#$line[7]=~s/ //g;
#$line[8]=~s/ //g;
#";

sub make_class_request {
my $line=shift;
my @line=@$line;

my $retcode=$line[1];
my $funcname=$line[2];
my $funcpars=$line[3];
my $properties=$line[6];
my $c_prototype="$retcode $funcname($funcpars)";
$funcpars=t_comm_func::remove_typenames($funcpars);
my $c_call="$funcname($funcpars)";
my $return="return rv;";
my $Preturn="rv";
my $prototype=$c_prototype;
my $funcid_through="$line[0]_THROUGH";
my $funcid="$line[0]";
my $declare_input_request;
my $declare_ignore_status;
my $if_ignore_status;
my $declare_l_flag="int l_flag=0;" if $properties =~/FLAG/;
my $event_flag="event->requests.flag=1;"; # for wait there no flag
$event_flag="event->requests.flag=l_flag;" if $properties =~/FLAG/;
my $event_request;
my $event_status;
my $record_input_request;
my $event_record_input_request;
my $event_rbuf;
my $event_sbuf;
my $event_record_input_request_addr;
my $mpi_internal="mpi_internal_" if $properties =~/MPI_INTERNAL/; # MPI-internal helper variants (T_Type_size_mpi_internal, mpi_internal_get_rank_from_req, stack_unwind_mpi_internal)
my $global_mpi_time;

$global_mpi_time="global_mpi_time+=tsc_mpi_exit-tsc_mpi_entry;" if !($properties=~/MPI_INTERNAL/);
#if ($properties=~/INPUT_REQUEST_POINTER_MULTIPLE/) { 
#   $record_input_request="__msl_record_requests(tid,*requests,inum);";
#   $record_input_request="__msl_record_drequests(tid,*requests,inum);" if $properties =~/MPI_INTERNAL/;
#   $event_record_input_request="event->requests.input_request_num=inum;";
#   $event_rbuf="event->requests.requests.virt_addr=*requests;event->requests.requests.size=inum*sizeof(MPI_Request);" if $print_extended_stuff;
#   $event_record_input_request_addr="event->requests.request_addr=(PEAT_Addr)*requests;";
#}
my $declare_local_comms;
my $save_local_comms;
my $save_input_request;
my $reused="if (event==NULL) reused=__msl_reuse_event(tid,level,&event,&counters,$funcid_through); if (!reused) " if $properties =~/COMPRESSIBLE/ ;
my $skip_parse_update;
if ($properties =~/FLAG/) {
   my $add_l_flag="l_flag=((*flag)>0) && (!is_empty(status));" if $properties =~/STATUS/;
   $add_l_flag="l_flag=((*flag)>0) && (!is_all_empty(inum,statuses));" if $properties =~/MSTATUSES/;
   $skip_parse_update="l_flag=*flag;";
   $skip_parse_update="$add_l_flag l_skip_parse=(l_flag==0) && ((gt_info(compress_events) & 2)!=0); if (l_skip_parse) l_skip_parse=__msl_discard_event(tid, level, &event, children_base);" if $properties =~/COMPRESSIBLE/ ;
} else {
   $skip_parse_update="l_skip_parse=(*onum==0) && ((gt_info(compress_events) & 2)!=0); if (l_skip_parse) l_skip_parse=__msl_discard_event(tid, level, &event, children_base);" if $properties =~/COMPRESSIBLE/ ;
}
# a traced call only (level>=0): the status (MPI_STATUS_IGNORE replaced on entry) and tid are set up there
$skip_parse_update="if (level>=0) { $skip_parse_update }" if $skip_parse_update;

if ($properties=~/INPUT_REQUEST_MULTIPLE/) { 
   $declare_input_request="MPI_Request t_req[inum];";
   $save_input_request="__msl_dup_requests(t_req, requests, inum);"; 
   $save_input_request="
   #ifndef _OPENMPI_
       __msl_cvt_drequests(t_req,(const MPID_Request **) requests, inum);
   #else
       mpi_internal_get_requests(inum, requests, t_req); // maps OpenMPI's shared inline-completion sentinel to MPI_REQUEST_NULL per entry
   #endif
   " if $properties =~/MPI_INTERNAL/;

   $save_local_comms="mpi_internal_get_comms(inum,requests,local_comms);" if $properties =~/MPI_INTERNAL/;
   $record_input_request="__msl_record_requests(tid,level,t_req,inum);";

   $event_record_input_request="event->requests.input_request_num=inum;";
   $event_rbuf="event->requests.requests.virt_addr=requests;event->requests.requests.size=inum*sizeof(MPI_Request);" if $print_extended_stuff;
   $event_record_input_request_addr="event->requests.request_addr=(PEAT_Addr)requests;";
   $declare_local_comms="
   #ifndef _OPENMPI_ 
       MPID_Comm *local_comms[inum];
   #else
       MPI_Comm local_comms[inum];
   #endif
   " if $properties =~/MPI_INTERNAL/;
}

if ($properties=~/INPUT_REQUEST_SINGLE/) {
   $declare_input_request="MPI_Request t_req;";
   $declare_local_comms="
   #ifndef _OPENMPI_ 
       MPID_Comm *local_comm;
   #else
       MPI_Comm local_comm;
   #endif" if $properties =~/MPI_INTERNAL/;
   my $request_value=($properties =~/PEAT_PROP_REQUEST_DIRECT/) ? "request" : "*request"; # MPI_Request by value or by address
   if ($properties =~/MPI_INTERNAL/) {
       $save_input_request="
   #ifndef _OPENMPI_
       t_req=__msl_get_drequest((const MPID_Request *) request); // the internals of MPICH always pass a pointer to the request object
   #else
       t_req=mpi_internal_get_request($request_value); // maps OpenMPI's shared inline-completion sentinel to MPI_REQUEST_NULL
   #endif
   ";
   } else {
       $save_input_request="t_req=$request_value;";
   }

   $save_local_comms="
   #ifndef _OPENMPI_ 
       local_comm=mpi_internal_get_comm(request);
   #else
       local_comm=mpi_internal_get_comm(*request);
   #endif
   " if $properties =~/MPI_INTERNAL/;
   $save_local_comms="local_comm=mpi_internal_get_comm(request);" if $properties =~/MPI_INTERNAL/ && $properties =~/PEAT_PROP_REQUEST_DIRECT/;

   $record_input_request="__msl_record_request(tid,level,t_req);";

   $event_record_input_request="event->requests.input_request_num=1;";
   $event_rbuf="event->requests.requests.virt_addr=request;event->requests.requests.size=sizeof(MPI_Request);" if $print_extended_stuff;
   $event_record_input_request_addr="event->requests.request_addr=(PEAT_Addr)request;";
   if ($properties =~/PEAT_PROP_REQUEST_DIRECT/) { # MPI_Request by value (MPI_Pready/MPI_Parrived): there is no request address
       $event_rbuf="event->requests.requests.virt_addr=NULL;event->requests.requests.size=0;" if $print_extended_stuff;
       $event_record_input_request_addr="event->requests.request_addr=0;";
   }
   # partitioned calls on one request (MPI_Pready*, MPI_Parrived): the partitions they name, as a count and the first one
   my $partitions_count;
   my $partitions_first;
   if ($c_prototype =~/\bpartition_low\b/) {
       $partitions_count="partition_high-partition_low+1";
       $partitions_first="partition_low";
   } elsif ($c_prototype =~/\barray_of_partitions\b/) {
       $partitions_count="length";
       $partitions_first="length>0 ? array_of_partitions[0] : -1";
   } elsif ($c_prototype =~/\bint partition\b/) {
       $partitions_count="1";
       $partitions_first="partition";
   }
   if (defined $partitions_count) {
       $event_status="
        {
            long long TSC[2];
            TSC[0]=$partitions_count;
            TSC[1]=$partitions_first;
            __msl_write_records(tid,level,TSC,2);
        }";
   }
}

if ($properties=~/MSTATUSES/) {
   $event_sbuf="event->requests.statuses.virt_addr=statuses;event->requests.statuses.size=inum*sizeof(MPI_Status);" if $print_extended_stuff;
   if ($properties=~/INDICES/) {   # wait/test SOME
    $event_status="
    if (*onum!=MPI_UNDEFINED) {
        event->requests.flag=1;
        event->requests.triggered_request_num=*onum;
        long long TSC[inum*4];
        for (i=0;i<*onum;i++) { // statuses[i] is the status of request indx[i] (not statuses[indx[i]])
            TSC[i*4+0]=indx[i];
            TSC[i*4+1]=statuses[i].MPI_TAG;
            TSC[i*4+2]=${mpi_internal}get_rank_from_comm(local_comms[indx[i]],statuses[i].MPI_SOURCE); ;
            TSC[i*4+3]=completed_bytes(&statuses[i]);
        }
        __msl_write_records(tid,level,TSC,(*onum)*4);
    }";
   } else { # wait/test ALL
    $event_status="
    if (event->requests.flag) { 
        event->requests.triggered_request_num=inum;
        long long TSC[inum*4];
        for (i=0;i<inum;i++) { 
            TSC[i*4+0]=i;
            TSC[i*4+1]=statuses[i].MPI_TAG;
            TSC[i*4+2]=${mpi_internal}get_rank_from_comm(local_comms[i],statuses[i].MPI_SOURCE);
            TSC[i*4+3]=completed_bytes(&statuses[i]);
        }
        __msl_write_records(tid,level,TSC,inum*4);
    }";
   };
    $if_ignore_status="if (statuses==MPI_STATUSES_IGNORE) statuses=local_statuses;";
    $declare_ignore_status="MPI_Status local_statuses[inum];"
} else {
    if ($properties=~/STATUS/ ) { # wait test, ANY
        my $lcomm=($properties=~/INPUT_REQUEST_SINGLE/) ? "local_comm" : "local_comms[temp_index]";
        $event_sbuf="event->requests.statuses.virt_addr=status;event->requests.statuses.size=sizeof(MPI_Status);" if $print_extended_stuff;
        $event_status="
        if (event->requests.flag) { 
            event->requests.triggered_request_num=1;
            long long TSC[4];
            TSC[0]=temp_index;
            TSC[1]=status->MPI_TAG;
            TSC[2]=${mpi_internal}get_rank_from_comm($lcomm,status->MPI_SOURCE);
            TSC[3]=completed_bytes(status);
           __msl_write_records(tid,level,TSC,4);
        }";
        $event_status="
        temp_index=*indx;
        $event_status 
        " if ($properties=~/INDEX/); #append index into extra info

        $if_ignore_status="if (status==MPI_STATUS_IGNORE) status=&local_status; status->MPI_TAG=~MPI_ANY_TAG;";
        $declare_ignore_status="MPI_Status local_status;"
   } else {
        $event_status="
        {
            event->requests.triggered_request_num=1;
            long long TSC[4];
            MPI_Status status;int flag=0;
            PMPI_Request_get_status(t_req,&flag,&status);
            if (flag) {
                TSC[0]=0;
                TSC[1]=status.MPI_TAG;
                TSC[2]=${mpi_internal}get_rank_from_comm(local_comm,status.MPI_SOURCE); ;
                TSC[3]=completed_bytes(&status);
            } else {
                TSC[0]=0;
                TSC[1]=-1;
                TSC[2]=-2;
                TSC[3]=-1;
            }
           __msl_write_records(tid,level,TSC,4);
       }
       " if $properties =~/MPI_INTERNAL/ && $properties =~/INPUT_REQUEST_SINGLE/ && !($properties =~/PERSISTENT_REQUEST_START/); #only apply to single-request MPIC_XXX / ompi_coll_p2p completion routines. Exclude MPI_STARTXXX.
   }

}
my $print_code=`cat pinc/request.code.inc`;
eval $print_code;
print STDERR "Function $prototype:$@ generated\n";
}

sub make_class_p2p {
my ($line,$basic_struct)=@_;
my @line=@$line;
$basic_struct="p2p_pr_pb" if $basic_struct eq "";
my $retcode=$line[1];
my $funcname=$line[2];
my $funcpars=$line[3];
my $properties=$line[6];
my $c_prototype="$retcode $funcname($funcpars)";
$funcpars=t_comm_func::remove_typenames($funcpars);
my $c_call="$funcname($funcpars)";
my $return="return rv;";
my $Preturn="rv";
my $prototype=$c_prototype;
my $funcid_through="$line[0]_THROUGH";
my $funcid="$line[0]";
my $datasize;
my $event_buf;
my $internal_comm_tracking;

my $mpi_internal="mpi_internal_" if $properties =~/MPI_INTERNAL/; # MPI-internal helper variants
my $reused="reused=__msl_reuse_event(tid,level,&event,&counters,$funcid_through); if (!reused) " if $properties =~/PEAT_PROP_COMPRESSIBLE/ ;
my $skip_parse_update="if (level>=0) { l_skip_parse=(*flag==0) && ((gt_info(compress_events) & 2)!=0); if (l_skip_parse) l_skip_parse=__msl_discard_event(tid, level, &event, children_base); }" if $properties =~/PEAT_PROP_COMPRESSIBLE/ ; # a traced call only: tid is set up there
my $global_mpi_time;
$global_mpi_time="global_mpi_time+=tsc_mpi_exit-tsc_mpi_entry;" if !($properties=~/MPI_INTERNAL/);

if ($properties =~/DATA_TXRX/) {
my $comm="comm";
#$comm="MPI_COMM_WORLD" if $properties =~/MPI_INTERNAL/;
#$comm="(long long) comm" if $properties=~/COMM/ && $properties=~/MPI_INTERNAL/ ;
$comm="mpi_internal_get_comm_handle_from_comm(comm)" if $properties=~/COMM/ && $properties=~/MPI_INTERNAL/;
#$comm="last_coll_comm" if $properties =~/MPI_INTERNAL/;
my $stag="stag";
my $dest="dest";

$dest="mpi_internal_get_rank_from_comm(comm,dest)" if $properties =~/MPI_INTERNAL/;

my $sbuf_bottom;
my $rbuf_bottom;
if ($funcid=~/REPLACE/) {
    $datasize="${mpi_internal}T_Type_size(type,&s_data_size);r_data_size=s_data_size;s_count=r_count=count;";
    $event_buf="
        event[1]->p2p_pr_pb.buf.virt_addr=buf;
        event[1]->p2p_pr_pb.buf.size=event[1]->p2p_pr_pb.transfer_bytes;
        event[0]->p2p_pr_pb.buf.virt_addr=buf;
        event[0]->p2p_pr_pb.buf.size=event[0]->p2p_pr_pb.transfer_bytes;
    " if $print_extended_stuff;

} else {
    $datasize="${mpi_internal}T_Type_size(stype,&s_data_size);${mpi_internal}T_Type_size(rtype,&r_data_size);s_count=scount;r_count=rcount;";
    $event_buf="
        event[1]->p2p_pr_pb.buf.virt_addr=rbuf;
        event[1]->p2p_pr_pb.buf.size=event[1]->p2p_pr_pb.transfer_bytes;
        event[0]->p2p_pr_pb.buf.virt_addr=sbuf;
        event[0]->p2p_pr_pb.buf.size=event[0]->p2p_pr_pb.transfer_bytes;
    " if $print_extended_stuff;
}
my $status_peer="src >=0 ? src : status->MPI_SOURCE";

$status_peer="mpi_internal_get_rank_from_comm(comm,$status_peer)" if $properties =~ /MPI_INTERNAL/;
# $internal_comm_tracking="track_internal_comm(event[0]->$basic_struct.comm,tsc_mpi_exit);" if $properties=~/COMM/ && $properties=~/MPI_INTERNAL/;

# blocking: receive side is described by the returned status
my $declare_status="MPI_Status local_status;";
my $fix_status="if (status==MPI_STATUS_IGNORE) status=&local_status;";
my $recv_tag="status->MPI_TAG";
my $recv_peer=$status_peer;
my $recv_bytes="MPI_STATUS_GET_COUNT_P(status)";
my $event_request="";
if ($properties =~/NON_BLOCK/) { # MPI_Isendrecv*: no status yet, record the posted receive and the request
    $declare_status="";
    $fix_status="";
    $recv_tag="rtag";
    $recv_peer="src";
    $recv_peer="mpi_internal_get_rank_from_comm(comm,src)" if $properties =~ /MPI_INTERNAL/;
    $recv_bytes="(r_count*r_data_size)";
    $event_request="event[1]->p2p_pr_pb.request=*request;";
}

my $print_code=`cat pinc/sendrecv.code.inc`;
eval $print_code;
print STDERR "Function $prototype:$@ generated\n";
} else {
my $event_request;
my $event_status;
my $if_ignore_status;
my $declare_ignore_status;
my $tag_peer;
my $pre_event_message;
my $post_event_message;
my $comm;
my $transfer_bytes;
my $get_datasize;
my $event_flag;
my $pre_handle;
my $post_handle;
my $offset;
my $buf_bottom;
my $rbuf_bottom;
my $cbuf_bottom;
my $event_rbuf;
my $event_cbuf;
my $event_status_begin="{";
my $event_status_end="}";

$event_request="event->$basic_struct.request=*request;" if $properties=~/REQUEST/;
$event_request="event->$basic_struct.request=mpi_internal_get_request(*request);" if $properties=~/REQUEST/ && $properties=~/MPI_INTERNAL/; #casting from MPID_Request*
$tag_peer="event->$basic_struct.tag=tag;" if $properties=~/TAG/;
$tag_peer="$tag_peer event->$basic_struct.peer=peer_rank;" if $properties=~/PEER/;
#$internal_comm_tracking="track_internal_comm(event->$basic_struct.comm,tsc_mpi_exit);" if $properties=~/COMM/ && $properties=~/MPI_INTERNAL/;

# MPIC_Probe is the one mpi_internal helper that takes the MPI_Comm handle (not MPIR_Comm*), so probe-class mpi_internal
# functions use comm and ranks as they are, without the MPID->MPI comm / rank translation.
my $mpi_internal_mpid_comm = ($properties=~/MPI_INTERNAL/ && $properties!~/CLASS_PROBE/);
$tag_peer="$tag_peer event->$basic_struct.peer=mpi_internal_get_rank_from_comm(comm,peer_rank);" if $properties=~/PEER/ && $mpi_internal_mpid_comm;

$pre_handle="event->$basic_struct.window=win;" if $properties=~/WINDOW/ && $properties=~/CLASS_OSC/;
$pre_handle="event->$basic_struct.window=*win;" if $properties=~/PWINDOW/ && $properties=~/CLASS_OSC/;
$pre_handle="event->$basic_struct.fh=MPI_File_c2f(fh);" if $properties=~/FILE_HANDLE/ && $properties=~/CLASS_FIO/;
$pre_handle="event->$basic_struct.fh=MPI_File_c2f(*fh);" if $properties=~/FILE_POINTER_INPUT/ && $properties=~/CLASS_FIO/;
$post_handle="event->$basic_struct.fh=MPI_File_c2f(*fh);" if $properties=~/FILE_POINTER_OUTPUT/ && $properties=~/CLASS_FIO/;

$offset="event->$basic_struct.offset=offset;" if $properties=~/OFFSET/ && $properties=~/CLASS_FIO/;
$pre_event_message="event->$basic_struct.message=*message;" if $properties=~/MESSAGE/ && $properties=~/CLASS_P2P/;
$post_event_message="event->$basic_struct.message=*message;" if $properties=~/MESSAGE/ && $properties=~/CLASS_PROBE/;

$comm="event->$basic_struct.comm=comm;" if $properties=~/COMM/;
#$comm="event->$basic_struct.comm=(long long) comm;" if $properties=~/COMM/ && $properties=~/MPI_INTERNAL/ ;
#$comm="event->$basic_struct.comm=MPI_COMM_WORLD;" if $properties=~/COMM/ && $properties=~/MPI_INTERNAL/;

$comm="event->$basic_struct.comm=mpi_internal_get_comm_handle_from_comm(comm);" if $properties=~/COMM/ && $mpi_internal_mpid_comm;

#$comm="event->$basic_struct.comm=last_coll_comm;" if $properties=~/COMM/ && $properties=~/MPI_INTERNAL/;
$get_datasize="${mpi_internal}T_Type_size(type,&data_size);"if $properties=~/BYTES/;
$transfer_bytes="event->$basic_struct.transfer_bytes=(count*data_size);"if $properties=~/BYTES/;
$transfer_bytes="event->$basic_struct.transfer_bytes=((long long)partitions*(long long)count*data_size); event->$basic_struct.partitions=partitions;" if $properties=~/BYTES/ && $properties=~/PARTITIONS/; 
$transfer_bytes="event->$basic_struct.transfer_bytes=size;"if $properties=~/SIZE/;
$event_buf="
        event->$basic_struct.buf.virt_addr=buf;
        event->$basic_struct.buf.size=event->$basic_struct.transfer_bytes;
" if $print_extended_stuff && ($properties=~/DATA_TX/ || $properties=~/DATA_RX/|| $properties=~/DATA_TXRX/ || $properties=~/BUF/  );

$event_rbuf="
        event->$basic_struct.rbuf.virt_addr=rbuf;
        event->$basic_struct.rbuf.size=event->$basic_struct.transfer_bytes;
" if $print_extended_stuff && $properties=~/RBUF/;

$event_cbuf="
        event->$basic_struct.cbuf.virt_addr=cbuf;
        event->$basic_struct.cbuf.size=event->$basic_struct.transfer_bytes;
" if $print_extended_stuff && $properties=~/CBUF/;

if ($properties=~/STATUS/) {
    $event_status_begin="if (*flag) {" if $properties=~/FLAG/;
    $event_status="event->$basic_struct.transfer_bytes=MPI_STATUS_GET_COUNT_P(status);";
    $event_status="$event_status event->$basic_struct.tag=status->MPI_TAG;" if $properties=~/TAG/;
    if ($mpi_internal_mpid_comm) {
        $event_status="$event_status event->$basic_struct.peer=mpi_internal_get_rank_from_comm(comm,peer_rank>=0 ? peer_rank : status->MPI_SOURCE);" if $properties=~/PEER/;
    } else  {
        $event_status="$event_status event->$basic_struct.peer=peer_rank>=0 ? peer_rank : status->MPI_SOURCE;" if $properties=~/PEER/;
    }

    $event_status_end="} // if (*flag)" if $properties=~/FLAG/; 

#    $event_status_end="$event_status_end
#    if (t_mpi_rank==1) {
#    if (event->$basic_struct.peer<0 ) {
#        fprintf(stderr,\"Incorrect rank translation: %d->%d on comm %lx\\n\",peer_rank, event->$basic_struct.peer,comm);
#        event->$basic_struct.peer=mpi_internal_get_rank_from_comm_v(comm,peer_rank>=0 ? peer_rank : status->MPI_SOURCE);
#        //MPI_Abort(MPI_COMM_WORLD,0);
#    } else {
#        fprintf(stderr,\"Correct rank translation: %d->%d on comm %lx\\n\",peer_rank, event->$basic_struct.peer,comm);
#        event->$basic_struct.peer=mpi_internal_get_rank_from_comm_v(comm,peer_rank>=0 ? peer_rank : status->MPI_SOURCE);
#    }
#    }
#    " if $funcid=~/MPIC_RECV_ID/;# ||  $funcid=~/MPIC_SEND_ID/; 

    $if_ignore_status="if (status==MPI_STATUS_IGNORE) status=&local_status;";
    $declare_ignore_status="MPI_Status local_status;";
    undef $tag_peer; undef $transfer_bytes;
}
$event_flag="event->$basic_struct.flag=*flag;" if ($properties=~/FLAG/);

my $print_code=`cat pinc/rt.code.inc`;
eval $print_code;
print STDERR "Function $prototype:$@ generated\n";
}
}

sub make_class_buf_local {
my $line=shift;
my @line=@$line;
my $retcode=$line[1];
my $funcname=$line[2];
my $funcpars=$line[3];
my $properties=$line[6];
my $c_prototype="$retcode $funcname($funcpars)";
$funcpars=t_comm_func::remove_typenames($funcpars);
my $c_call="$funcname($funcpars)";
my $return="return rv;";
my $Preturn="rv";
my $prototype=$c_prototype;
my $funcid_through="$line[0]_THROUGH";
my $funcid="$line[0]";
my $count="event->buf_local.count=count*data_size;";
my $type="T_Type_size(type,&data_size);";
my $size="event->buf_local.size=size;";
my $sbuf_bottom;
my $rbuf_bottom;
my $event_sbuf="event->buf_local.buf[0].virt_addr=buf;event->buf_local.buf[0].size=event->buf_local.count;" if $print_extended_stuff;
my $event_rbuf="event->buf_local.buf[1].virt_addr=outbuf;event->buf_local.buf[1].size=event->buf_local.size;" if $print_extended_stuff;
my $print_code=`cat pinc/buf_local.code.inc`;
eval $print_code;
print STDERR "Function $prototype:$@ generated\n";
}

sub make_class_local {
my $line=shift;
my @line=@$line;
my $retcode=$line[1];
my $funcname=$line[2];
my $funcpars=$line[3];
my $properties=$line[6];
my $c_prototype="$retcode $funcname($funcpars)";
$funcpars=t_comm_func::remove_typenames($funcpars);
my $c_call="$funcname($funcpars)";
my $return="return rv;";
my $Preturn="rv";
my $prototype=$c_prototype;
my $funcid_through="$line[0]_THROUGH";
my $funcid="$line[0]";
my $print_code=`cat pinc/local.code.inc`;
eval $print_code;
print STDERR "Function $prototype:$@ generated\n";
}

sub make_class_collective {
my $line=shift;
my @line=@$line;
my $retcode=$line[1];
my $funcname=$line[2];
my $funcpars=$line[3];
my $properties=$line[6];
my $c_prototype="$retcode $funcname($funcpars)";
$funcpars=t_comm_func::remove_typenames($funcpars);
my $c_call="$funcname($funcpars)";
my $return="return rv;";
my $Preturn="rv";
my $prototype=$c_prototype;
my $funcid_through="$line[0]_THROUGH";
my $funcid="$line[0]";
my $root="event->collective.root=-1;";
my $event_request;
my $s_count;
my $r_count;
my $comm_size;
my $comm="comm";
#my $comm="event->collective.comm=comm;";
my $amiroot;
$amiroot="PMPI_Comm_rank(comm,&amiroot);amiroot=(amiroot==root);" if ($properties=~/ROOT/);
$root="event->collective.root=root;" if ($properties=~/ROOT/) ;
$event_request="event->collective.request=*request;" if $properties=~/REQUEST/;
#defaults for barrier
my $s_type_size;
my $r_type_size;
my $buf_in_place;
my $sbuf_bottom;
my $rbuf_bottom;
my $event_sbuf;
my $event_rbuf;

if ($properties=~/DATA_COLLECTIVE/) {
if ($properties=~/TYPEMATCH/) {
    $s_type_size="T_Type_size(type,&s_type_size);r_type_size=s_type_size;" if $properties=~/SCALAR_TYPE/;
    undef $r_type_size;
} else {
    $s_type_size="T_Type_size(stype,&s_type_size);" if $properties=~/SCALAR_TYPE/;
    $r_type_size="T_Type_size(rtype,&r_type_size);" if $properties=~/SCALAR_TYPE/;
}
if ($properties=~/VECTOR/) {
    # entries of the per-peer arrays: comm size, remote size on an inter-communicator, or the
    # topology's out/in degree for neighbourhood collectives (see determine_comm_size in t_mpidef.h)
    my $size_kind="T_COMM_SIZE_PEERS";
    $size_kind="T_COMM_SIZE_NEIGHBORS" if $line[2]=~/Neighbor_/i;
    $size_kind="T_COMM_SIZE_LOCAL" if $properties=~/COUNTMATCH/; # MPI_Reduce_scatter: recvcounts covers the local group
    $comm_size="determine_comm_size(comm, $size_kind, &comm_size, &comm_rsize);";

    if ($properties=~/COUNTMATCH/) {
        $s_count="event->collective.sr_bytes[0]=1;__msl_write_record(tid,level,((long long)count*(long long)s_type_size));" if $properties=~/SCALAR_SEND/;
        $s_count="event->collective.sr_bytes[0]=comm_size;
        { 
            long long s_bytes[comm_size]; 
            for (i=0;i<comm_size;i++) { 
                s_bytes[i]=(long long)counts[i]*(long long)s_type_size; 
#ifdef _TRACTOR_EXTRA_FIELDS_
                ts_bytes+=s_bytes[i]; 
#endif
            }
            __msl_write_records(tid,level,s_bytes,comm_size);
        }" if $properties=~/VECTOR_SEND/;
        undef $r_count;
    } else {
        if ($properties=~/ROOT_SEND/) {
	        $s_count="if (amiroot) { event->collective.sr_bytes[0]=1;__msl_write_record(tid,level,((long long)scount*(long long)s_type_size));} else event->collective.sr_bytes[0]=0;" if $properties=~/SCALAR_SEND/;
	} else {
	        $s_count="event->collective.sr_bytes[0]=1;__msl_write_record(tid,level,((long long)scount*(long long)s_type_size));" if $properties=~/SCALAR_SEND/;
	}
        if ($properties=~/ROOT_RECV/) {
	        $r_count="if (amiroot) { event->collective.sr_bytes[1]=1;__msl_write_record(tid,level,((long long)rcount*(long long)r_type_size));} else event->collective.sr_bytes[1]=0;" if $properties=~/SCALAR_RECV/;
	} else {
	        $r_count="event->collective.sr_bytes[1]=1;__msl_write_record(tid,level,((long long)rcount*(long long)r_type_size));" if $properties=~/SCALAR_RECV/;
	}
        my $s_type_size_v;
        my $r_type_size_v;
        $s_type_size_v="T_Type_size(stypes[i],&s_type_size);" if $properties=~/VECTOR_TYPE/;
        $r_type_size_v="T_Type_size(rtypes[i],&r_type_size);" if $properties=~/VECTOR_TYPE/;
        if ($properties=~/ROOT_SEND/) {
        $s_count="
        if (amiroot) {
            event->collective.sr_bytes[0]=comm_size;
            { 
                long long s_bytes[comm_size]; 
                for (i=0;i<comm_size;i++) {
                    $s_type_size_v s_bytes[i]=(long long)scounts[i]*(long long)s_type_size;
#ifdef _TRACTOR_EXTRA_FIELDS_
                    ts_bytes+=s_bytes[i]; 
#endif
                } 
                __msl_write_records(tid,level,s_bytes,comm_size);
            }
        } else event->collective.sr_bytes[0]=0;
        " if $properties=~/VECTOR_SEND/;
        } else {
        $s_count="
        event->collective.sr_bytes[0]=comm_size;
        { 
            long long s_bytes[comm_size]; 
            for (i=0;i<comm_size;i++) {
                $s_type_size_v s_bytes[i]=(long long)scounts[i]*(long long)s_type_size;
#ifdef _TRACTOR_EXTRA_FIELDS_
                ts_bytes+=s_bytes[i]; 
#endif
            } 
            __msl_write_records(tid,level,s_bytes,comm_size);
        }" if $properties=~/VECTOR_SEND/;

        }
        if ($properties=~/ROOT_RECV/) {
        $r_count="
        if (amiroot) {
            event->collective.sr_bytes[1]=comm_rsize;
            { 
                long long r_bytes[comm_rsize]; 
                for (i=0;i<comm_rsize;i++) {
                    $r_type_size_v r_bytes[i]=(long long)rcounts[i]*(long long)r_type_size;
#ifdef _TRACTOR_EXTRA_FIELDS_
                    tr_bytes+=r_bytes[i]; 
#endif
                } 
                __msl_write_records(tid,level,r_bytes,comm_rsize);
            }
        } else event->collective.sr_bytes[1]=0;" if $properties=~/VECTOR_RECV/;
        } else {
        $r_count="
        event->collective.sr_bytes[1]=comm_rsize;
        { 
            long long r_bytes[comm_rsize]; 
            for (i=0;i<comm_rsize;i++) {
                $r_type_size_v r_bytes[i]=(long long)rcounts[i]*(long long)r_type_size;
#ifdef _TRACTOR_EXTRA_FIELDS_
                tr_bytes+=r_bytes[i]; 
#endif
            } 
            __msl_write_records(tid,level,r_bytes,comm_rsize);
        }" if $properties=~/VECTOR_RECV/;
        }
    }

} else {
    if ($properties=~/COUNTMATCH/) {
        if ($properties=~/SCALAR_SEND/ && $properties=~/SCALAR_RECV/) { 
            $s_count="event->collective.sr_bytes[0]=1; __msl_write_record(tid,level,((long long)count*(long long)s_type_size));";
            $r_count="event->collective.sr_bytes[1]=1; __msl_write_record(tid,level,((long long)count*(long long)s_type_size));";
        } 
        if ($properties=~/ROOT_SEND/) {
           $s_count="if (amiroot) { event->collective.sr_bytes[0]=1;__msl_write_record(tid,level,((long long)count*(long long)s_type_size));} else event->collective.sr_bytes[0]=0;" ;
           $r_count="if (!amiroot) { event->collective.sr_bytes[1]=1;__msl_write_record(tid,level,((long long)count*(long long)r_type_size));} else event->collective.sr_bytes[1]=0;" if $properties=~/SCALAR_SEND/;
        }
        if ($properties=~/ROOT_RECV/) {
           $s_count="if (!amiroot) { event->collective.sr_bytes[0]=1;__msl_write_record(tid,level,((long long)count*(long long)s_type_size));} else event->collective.sr_bytes[0]=0;" if $properties=~/SCALAR_SEND/;
           $r_count="if (amiroot) { event->collective.sr_bytes[1]=1;__msl_write_record(tid,level,((long long)count*(long long)r_type_size));} else event->collective.sr_bytes[1]=0;" if $properties=~/SCALAR_RECV/;
        }
    } else {
        if ($properties=~/ROOT_SEND/) {
            $s_count="if (amiroot) { event->collective.sr_bytes[0]=1;__msl_write_record(tid,level,((long long)scount*(long long)s_type_size));} else event->collective.sr_bytes[0]=0;" if $properties=~/SCALAR_SEND/;
        } else {
            $s_count="event->collective.sr_bytes[0]=1;__msl_write_record(tid,level,((long long)scount*(long long)s_type_size));" if $properties=~/SCALAR_SEND/;
        }
        if ($properties=~/ROOT_RECV/) {
            $r_count="if (amiroot) { event->collective.sr_bytes[1]=1;__msl_write_record(tid,level,((long long)rcount*(long long)r_type_size));} else event->collective.sr_bytes[1]=0;" if $properties=~/SCALAR_RECV/;
        } else {
            $r_count="event->collective.sr_bytes[1]=1;__msl_write_record(tid,level,((long long)rcount*(long long)r_type_size));" if $properties=~/SCALAR_RECV/;
       }
    }
}
if ($properties=~/SAMEBUF/) {
    $event_sbuf="event->collective.buf[0].virt_addr=buf;event->collective.buf[0].size=((long long)count*(long long)s_type_size);" if $print_extended_stuff;
    $event_rbuf="event->collective.buf[1].virt_addr=buf;event->collective.buf[1].size=((long long)count*(long long)s_type_size);" if $print_extended_stuff;
} else {
    if ($properties=~/COUNTMATCH/) {
        $event_sbuf="event->collective.buf[0].virt_addr=sbuf;event->collective.buf[0].size=((long long)count*(long long)s_type_size);" if $print_extended_stuff && $properties=~/SCALAR_SEND/;
        $event_rbuf="event->collective.buf[1].virt_addr=rbuf;event->collective.buf[1].size=((long long)count*(long long)r_type_size);" if $print_extended_stuff && $properties=~/SCALAR_RECV/;
    } else {
        $event_sbuf="event->collective.buf[0].virt_addr=sbuf;event->collective.buf[0].size=((long long)scount*(long long)s_type_size);" if $print_extended_stuff && $properties=~/SCALAR_SEND/;
        $event_rbuf="event->collective.buf[1].virt_addr=rbuf;event->collective.buf[1].size=((long long)rcount*(long long)r_type_size);" if $print_extended_stuff && $properties=~/SCALAR_RECV/;
    }
    $event_sbuf="event->collective.buf[0].virt_addr=sbuf;event->collective.buf[0].size=ts_bytes;" if $print_extended_stuff && $properties=~/VECTOR_SEND/;
    $event_rbuf="event->collective.buf[1].virt_addr=rbuf;event->collective.buf[1].size=tr_bytes;" if $print_extended_stuff && $properties=~/VECTOR_RECV/;
}
}
my $print_code=`cat pinc/collective.code.inc`;
eval $print_code;
print STDERR "Function $prototype:$@ generated\n";
}

sub make_class_osc {
my $line=shift;
my @line=@$line;
my $retcode=$line[1];
my $funcname=$line[2];
my $funcpars=$line[3];
my $properties=$line[6];
my $c_prototype="$retcode $funcname($funcpars)";
$funcpars=t_comm_func::remove_typenames($funcpars);
my $c_call="$funcname($funcpars)";
my $funcid_through="$line[0]_THROUGH";
my $funcid="$line[0]";
my $global_mpi_time;
$global_mpi_time="global_mpi_time+=tsc_mpi_exit-tsc_mpi_entry;" if !($properties=~/MPI_INTERNAL/);

if ($properties=~/CREATE_ALLOC/) {
my $size;
$size="event->one_sided_comm.size=size;" if $properties=~/SIZE/;
my $comm="comm";
my $return="return rv;";
my $Preturn="rv";
my $prototype=$c_prototype;
my $basic_struct="one_sided_comm";
my $event_handle="event->one_sided_comm.window=*win;";
my $event_buf="event->one_sided_comm.buf.virt_addr=buf;event->one_sided_comm.buf.size=size;" if $print_extended_stuff && !($properties=~/IMP_ADDRESS/);
my $event_buf="MPI_Aint addr;PMPI_Get_address(MPI_BOTTOM,&addr);event->one_sided_comm.buf.virt_addr=(void *)addr;event->one_sided_comm.buf.size=0;" if $print_extended_stuff && ($properties=~/IMP_ADDRESS/);
my $print_code=`cat pinc/create_alloc.code.inc`;

eval $print_code;
print STDERR "Function $prototype:$@ generated\n";
} else {
make_class_p2p($line,"one_sided_comm");
}
}

sub make_class_fio {
my $line=shift;
my @line=@$line;
my $retcode=$line[1];
my $funcname=$line[2];
my $funcpars=$line[3];
my $properties=$line[6];
my $c_prototype="$retcode $funcname($funcpars)";
$funcpars=t_comm_func::remove_typenames($funcpars);
my $c_call="$funcname($funcpars)";
my $funcid_through="$line[0]_THROUGH";
my $funcid="$line[0]";
if ($properties=~/CREATE_ALLOC/) {
my $size;
my $comm="comm";
#$size="event->one_sided_comm.size=size;" if $properties=~/SIZE/;
my $return="return rv;";
my $Preturn="rv";
my $prototype=$c_prototype;
my $basic_struct="mpi_fio";
my $event_handle="event->mpi_fio.fh=MPI_File_c2f(*fh);";
my $event_buf;

my $print_code=`cat pinc/create_alloc.code.inc`;
eval $print_code;
print STDERR "Function $prototype:$@ generated\n";
} else {
make_class_p2p($line,"mpi_fio");
}
}

sub make_class_transport {
my $line=shift;
my $transport_layer=shift;
my @line=@$line;
my $funcretcode=$line[1];
my $funcname=$line[2];
my $funcpars=$line[3];
my $c_prototype="$funcretcode $funcname($funcpars)";
#my $t_prototype;
my $properties=$line[6];

#my $funcretcode=t_comm_func::remove_typenames_retcode($retcode);
my $t_func_pointer;
my $rtdl; 
my $funcname_t="t_$funcname";
#psm2_error_t(*t_psm_profiler::t_psm2_mq_send)(psm2_mq_t, psm2_epaddr_t, uint32_t, uint64_t,const void *, uint32_t) = 0;
#psm2_error_t(*t_psm_profiler::t_psm2_mq_send2)(psm2_mq_t, psm2_epaddr_t, uint32_t,psm2_mq_tag_t *, const void *, uint32_t ) = 0;
#print STDERR "Writing Headers $funcname on layer $transport_layer\n";

#print STDERR "----$c_prototype, $properties----\n";
#die;
# static: two libraries with the same wrappers loaded at once (a shim loaded twice, the psm2 layer of a TARGET=mvapich2
# library next to the psm2 shim) must not share the pointer - the first would store the second's wrapper in it, and the
# second would call itself through it endlessly
$t_func_pointer="static $funcretcode (*t_$funcname)($funcpars) = 0;"  if ($properties=~/PSM2|PSM3|UCX|OFI|CLASS_SHM/);
$t_func_pointer="$funcretcode $funcname_t($funcpars);" if ($properties=~/T_PREFIX/); 
$rtdl="if(!$funcname_t) { $funcname_t = reinterpret_cast<$funcretcode (*)($funcpars)>(dlsym(RTLD_NEXT, \"$funcname\")); }\n" if ($properties=~/PSM2|PSM3|UCX|OFI|CLASS_SHM/); 

$c_prototype="$funcretcode mv2_$funcname($funcpars)" if ($properties=~/MV2_PREFIX/ );
$c_prototype="$funcretcode mv2_proxy_$funcname($funcpars)" if ($properties=~/MV2_PROXY/ );

#print "static $funcretcode (*$funcname_t)($funcpars);\n" if ($properties=~/PSM2/); 
#print OUT_CPP "$funcretcode (*t_transport_profiler::$funcname_t)($funcpars) = 0;\n" if ($properties=~/PSM2/); 
#print "$funcretcode (*$funcname_t)($funcpars) = 0;\n" if ($properties=~/PSM2/); 
   

$funcpars=t_comm_func::remove_typenames($funcpars);
$funcretcode=t_comm_func::purify_val($funcretcode);

my $return;
my $declare;
my $call;
if ($funcretcode ne "void") {
  $call="rv = ";
  $declare="$funcretcode rv;";
  $return="return rv;";
}
#$call="$call t_" if $properties =~ /SMPI/;
my $prototype=$c_prototype;
my $funcid_through="$line[0]_THROUGH";
my $funcid="$line[0]";
my $print_code;

$funcname=$funcname_t if ($properties=~/T_PREFIX/); 

# the calls a transport library makes to its own API inside of a call are no records. The shm layer has no such calls: a copy
# between processes inside of a received cell is a record of its own, one made by another transport library is none
my ($reentrant_skip,$reentrant_enter,$reentrant_leave)=("t_transport_reentrant ||","bool l_was_reentrant=t_transport_reentrant;\n    t_transport_reentrant=true;","t_transport_reentrant=l_was_reentrant;");
($reentrant_skip,$reentrant_enter,$reentrant_leave)=("","","") if ($properties =~ /CLASS_SHM/);
$reentrant_skip="!t_shm_called_by_mpi(__builtin_return_address(0)) ||" if ($properties =~ /CLASS_SHM/ && $funcid =~ /^PROCESS_VM_/);
# the poll has brought something: the series of empty polls in one record ends with it
my $poll_found="(rv == PSM2_OK)"; # *_ipeek*, psm3 has the same codes
$poll_found="(rv != 0)" if ($properties =~ /VERBS/); # ibv_poll_cq: the number of completions, < 0 is an error
if ($properties =~ /VERBS/ || $properties =~ /SMPI/) {
    if ($funcid =~ /POLL/) {
        $print_code=`cat pinc/transport.poll.direct.code.inc`;
    } else {
        $print_code=`cat pinc/transport.direct.code.inc`;
    }
} else {
    if ($funcid =~ /IPEEK/ ) { #|| $funcid eq "FI_CQ_READ_ID") {
        $print_code=`cat pinc/transport.ipeek.code.inc`;
    } else {
       $print_code=`cat pinc/transport.code.inc`;
    }
}
eval $print_code;
print STDERR "Function $prototype:$@ on layer $transport_layer generated\n";
$funccount++;
}


sub make_class_gpu {
my $line=shift;
my @line=@$line;
my $retcode=$line[1];
my $funcname=$line[2];
my $funcpars=$line[3];
my $funcoutpars=$line[5];
my $properties=$line[6];
$retcode=t_comm_func::remove_retcode_extern($retcode);
#print STDERR "Generating $funcname\n";
my $c_prototype="$retcode $funcname($funcpars)";
my $funcretcode=t_comm_func::remove_typenames_retcode($retcode);
# static: two loaded copies of the shim must not share the pointer (each finds the next one of its own)
# the export attribute (ZE_APIEXPORT) belongs on the wrapper definition only: GCC warns that it is ignored on a function pointer type
(my $ptr_retcode=$retcode) =~ s/\bZE_APIEXPORT\s+//g;
my $t_func_pointer="static $ptr_retcode (*t_$funcname)($funcpars) = 0;";
my $rtdl="if(!t_$funcname) { t_$funcname = reinterpret_cast<$ptr_retcode (*)($funcpars)>(dlsym(RTLD_NEXT, \"$funcname\")); }\n" ;
my ($gpu_inert,$gpu_time,$gpu_unwind)=($properties =~ /CLASS_CL/) ? ("t_cl_inert","t_cl_time","t_cl_full_unwind") : ("t_ze_inert","t_ze_time","t_ze_full_unwind"); # gpu_general.code.inc
#print STDERR "Include written\n";

#if ($funcname =~/clCreateContext/) {
#print STDERR "$funcpars\n";die;
#}
$funcpars=t_comm_func::refine_params($funcpars);
my @funcpars_with_type=split(',',$funcpars);
$funcpars=t_comm_func::remove_typenames($funcpars);
my @funcpars=split(',',$funcpars);
my @funcoutpars=split(',',$funcoutpars);
my $num_params=@funcpars;
my $num_out_params=@funcoutpars;
# wait list: Level Zero numWaitEvents/phWaitEvents, OpenCL enqueue calls num_events_in_wait_list/event_wait_list,
# clWaitForEvents num_events/event_list. Recorded as the extra parameters (their handles), counted as 0 for a NULL list.
my ($extra_count,$extra_list);
if ($funcpars =~ /\bnumWaitEvents\b/ && $funcpars =~ /\bphWaitEvents\b/) {
  ($extra_count,$extra_list)=("numWaitEvents","phWaitEvents");
} elsif ($funcpars =~ /\bnum_events_in_wait_list\b/ && $funcpars =~ /\bevent_wait_list\b/) {
  ($extra_count,$extra_list)=("num_events_in_wait_list","event_wait_list");
} elsif ($funcpars =~ /\bnum_events\b/ && $funcpars =~ /\bevent_list\b/) {
  ($extra_count,$extra_list)=("num_events","event_list");
}
my $num_extra_params="0";
   $num_extra_params="($extra_list ? (int)$extra_count : 0)" if $extra_count;
my $record_params;
if ($num_params>0) {
  if ($num_params==1) {
    $record_params="__msl_write_record(tid,level,(long long)$funcpars);";
  } else {
    $record_params="{
long long params[$num_params];
";
    for (my $i=0;$i<$num_params;$i++) {
      $funcpars[$i]="&$funcpars[$i]" if (($funcpars_with_type[$i]=~/ze_ipc_event_pool_handle_t/ ||  $funcpars_with_type[$i]=~/ze_ipc_mem_handle_t/) &&  (!($funcpars_with_type[$i]=~/\*/))); #supply adress instead of real structure 
      $record_params="$record_params
      params[$i]=(long long) $funcpars[$i];";
    }
    $record_params="$record_params
__msl_write_records(tid,level,params,$num_params);
};
";
  }
}
my $record_out_params;
if ($num_out_params>0) {
  if ($num_out_params==1) {
    $record_out_params="__msl_write_record(tid,level,(long long)$funcoutpars);";
  } else {
    $record_out_params="{
long long params[$num_out_params];
";
    for (my $i=0;$i<$num_out_params;$i++) {
      $record_out_params="$record_out_params
      params[$i]=(long long) $funcoutpars[$i];";
    }
    $record_out_params="$record_out_params
__msl_write_records(tid,level,params,$num_out_params);
};
";
  }
}

my $record_extra_params="";
if ($extra_count) {
  $record_extra_params="if ($num_extra_params > 0) {
long long extra_params[$num_extra_params];
for (int ex=0;ex<$num_extra_params;ex++) extra_params[ex]=(long long)$extra_list\[ex];
__msl_write_records(tid,level,extra_params,$num_extra_params);
}
";
}
my $c_call="$funcname($funcpars)";
my $return="return rv;";
my $Preturn="rv";
my $prototype=$c_prototype;
my $funcid_through="$line[0]_THROUGH";
my $funcid="$line[0]";
my $return;
my $declare;
my $call;
if ($funcretcode ne "void") {
  $call="rv = ";
  $declare="$funcretcode rv;";
  $return="return rv;";
}

my $print_code=`cat pinc/gpu_general.code.inc`;


eval $print_code;
print STDERR "Function $prototype:$@ generated\n";
}

# llama.cpp / ggml pipeline stages (CLASS_LLAMA): the real function is found with dlsym(RTLD_NEXT) like the GPU
# layer, the record is nested (stages called from inside a stage become its children). The CLASS_LLAMA records carry
# argument values in the GPU layout (num_arguments:num_out_arguments:0:values): field 4 of the mpi_func.inc entry lists
# the C expressions recorded before the call (the input values), field 5 those recorded after it (may use rv), both
# separated by ';' (no '/', '{', '}' or '"' in them: the parser removes those). The ggml CPU kernels and cuBLAS calls
# (same template) have none: their records stay plain (ggml) or have no arguments (cuBLAS, GPU layout of the CUDA group).
sub make_class_llama {
my $line=shift;
my $skip_flag=shift; # the inert flag of this copy of the class: t_llama_inert, t_ggml_inert or t_cuda_inert
(my $unwind_flag=$skip_flag) =~ s/_inert$/_full_unwind/; # its t_shim_class::full_unwind: t_llama_full_unwind, ...
my @line=@$line;
my $retcode=t_comm_func::purify_val($line[1]);
my $funcname=$line[2];
my $funcpars=t_comm_func::purify_val($line[3]);
my $prototype="$retcode $funcname($funcpars)";
# the export attribute (ZE_APIEXPORT) belongs on the wrapper definition only: GCC warns that it is ignored on a function pointer type
(my $ptr_retcode=$retcode) =~ s/\bZE_APIEXPORT\s+//g;
my $t_func_pointer="static $ptr_retcode (*t_$funcname)($funcpars) = 0;";
my $rtdl="if (!t_$funcname) { t_$funcname = reinterpret_cast<$ptr_retcode (*)($funcpars)>(dlsym(RTLD_NEXT, \"$funcname\")); }";
# call arguments: the last identifier of every parameter (this class has no function pointer or array parameters)
my @args;
foreach my $par (split(',',$funcpars)) {
  next if $par =~ /^\s*void\s*$/;
  die "make_class_llama: can't find the parameter name in '$par' ($funcname)" unless $par =~ /(\w+)\s*$/;
  push @args,$1;
}
my $args=join(', ',@args);
my $funcid_through="$line[0]_THROUGH";
# llama_process does the encoder and the decoder passes, told apart by its first argument (type). Its id comes from
# T_LLAMA_PROCESS_ID (t_llama_batch.h): LLAMA_PROCESS_ID, or with _T_LLAMA_PROCESS_ENCODE_ID_ defined an id of its own for
# the encoder pass (LLAMA_PROCESS_ENCODE_ID, an entry without a wrapper)
$funcid_through="T_LLAMA_PROCESS_ID(type)" if $funcname eq "llama_process";
my ($declare,$call,$return)=("","","");
if ($retcode ne "void") {
  $declare="$retcode rv;";
  $call="rv = ";
  $return="return rv;";
}
# the argument values (CLASS_LLAMA only: the writer reads them for the llama.cpp group, see make_llama_values)
my @in_values=llama_values($line[4]);
my @out_values=llama_values($line[5]);
die "make_class_llama: argument values for $funcname, which is not CLASS_LLAMA" if (@in_values || @out_values) && $line[6] !~ /CLASS_LLAMA/;
die "make_class_llama: $funcname records rv but returns void" if $retcode eq "void" && grep { /\brv\b/ } @out_values;
my ($num_in,$num_out)=(scalar(@in_values),scalar(@out_values));
my $record_in=make_llama_values(\@in_values);
my $record_out=make_llama_values(\@out_values);
my $print_code=`cat pinc/llama.code.inc`;
eval $print_code;
print STDERR "Function $prototype:$@ generated\n";
}


# the ';'-separated C expressions of an argument field of a CLASS_LLAMA entry
sub llama_values {
  my $field=shift;
  $field="" unless defined $field;
  return grep { $_ ne "" } map { s/^\s+|\s+$//gr } split(';',$field);
}
# the code that writes the values into the extras of the current record
sub make_llama_values {
  my $values=shift;
  my $n=@$values;
  return "" if $n==0;
  return "__msl_write_record(tid,level,(long long)($$values[0]));" if $n==1;
  my $code="{ long long values[$n];";
  for (my $i=0;$i<$n;$i++) { $code.=" values[$i]=(long long)($$values[$i]);"; }
  return "$code __msl_write_records(tid,level,values,$n); }";
}

sub make_internal_call {
my $line=shift;
my @line=@$line;
my $c_prototype="$line[1] $line[2]($line[3])";
my $properties=$line[6];
return if $properties=~/IGNORE/;
my $c_call=make_dup_call($line[2],$line[3]);
my $funcid_through="$line[0]_THROUGH";
my $funcid="$line[0]";
# the MPI-internal hooks (mpi_internal_comm_create/free) are called inside the MPI library, built without frame pointers:
# no walk of the frame chain, as for the other MPI_INTERNAL wrappers (mpi_internal_stack_unwind)
my $unwind=($properties =~/MPI_INTERNAL/) ? "mpi_internal_stack_unwind" : "stack_unwind";
print <<EOF;
$c_prototype {
    void *return_addr[gt_info(num_addrs)];
    const int fidc=$funcid_through;
    $unwind(gt_info(max_ret_level),return_addr,gt_info(ret_levels));
    return ($c_call);
}
EOF
}

#ugly but simple check
sub check_mpi_v {
my $properties=shift;
my $class=1;
$class=1 if $properties =~/MPI1/;
$class=2 if $properties =~/MPI2/;
$class=3 if $properties =~/MPI3/;
$class=4 if $properties =~/MPI4/;
$class=5 if $properties =~/MPI5/;
return ($class>$mpilevel);
}

# MPI_VERSION / MPI_SUBVERSION guard derived from the PEAT_PROP_MPIx tag, so a wrapper is
# only compiled when the mpi.h being built against actually declares the function
sub mpi_version_guard {
my $properties=shift;
my $name=shift;
return "#if MPI_VERSION >= 5\n" if $properties =~/PEAT_PROP_MPI5\b/;
return "#if (MPI_VERSION > 4) || (MPI_VERSION == 4 && MPI_SUBVERSION >= 1)\n" if $properties =~/PEAT_PROP_MPI4_1\b/;
return "#if MPI_VERSION >= 4 || defined(_HAS_${name}_)\n" if $properties =~/PEAT_PROP_MPI4\b/; # see print_declared_mpi4()
return "";
}

# A library may have a part of MPI 4.0 and still call itself MPI 3.1 (Open MPI 5.0). mpi_h_file (-H): its mpi.h, preprocessed.
# Every MPI 4.0 function declared there gets _HAS_<name>_, which the version guards accept
sub print_declared_mpi4 {
my %declared;
open(IN,$mpi_h_file) or die "Can't open input file: $mpi_h_file !";
while (<IN>) { $declared{$1}=1 while /\b(MPI_\w+)\s*\(/g; }
close(IN);
open(IN,$mpifuncs) or die "Can't open input file: $mpifuncs !";
while (<IN>) {
  next unless /^\{/ && /PEAT_PROP_MPI4\b/;
  my $name=(split(' COMMA '))[2];
  $name=~s/[ "]//g;
  print "#define _HAS_${name}_\n" if delete $declared{$name};
}
close(IN);
}

sub make_c_func {
my $lineref=shift;
my $transport_layer=shift;
my $guard=mpi_version_guard($$lineref[6],$$lineref[2]);
print $guard if $guard ne "";
make_c_func_body($lineref,$transport_layer);
print "#endif /* MPI version guard */\n" if $guard ne "";
return;
}

sub make_c_func_body {
my $lineref=shift;
my $transport_layer=shift;

# divide functions into 'classes' 
# clases are:
# p2p transfer + persistant init (CLASS_P2P)
# waitxxx/testxxx/startxxx (CLASS_REQUEST)
# probexxx (CLASS_PROBE)
# collective (CLASS_COLLECTIVE)
# One sided communication (CLASS_OSC)
# buffered local (CLASS_BLOCAL)
# simple local (CLASS_LOCAL just register occurence)
my $properties=$$lineref[6];
return if $properties=~/BUILTIN/;
return if $parse_mpi_internal==0 && $properties =~/MPI_INTERNAL/;
return if $properties =~/SKIP/;
return if check_mpi_v($properties);
$funccount++;
if ($properties =~/CALL_INTERNAL/) { make_internal_call($lineref);return;} 
if ($properties =~/CLASS_P2P/ || $properties =~/CLASS_PROBE/) { make_class_p2p($lineref);return;} 
if ($properties =~/CLASS_REQUEST/) { make_class_request($lineref);return;} 
if ($properties =~/CLASS_COLLECTIVE/) { make_class_collective($lineref);return;} 
if ($properties =~/CLASS_BUF_LOCAL/) { make_class_buf_local($lineref);return;} 
if ($properties =~/CLASS_OSC/) { make_class_osc($lineref);return;} 
if ($properties =~/CLASS_FIO/) { make_class_fio($lineref);return;} 
if ($properties =~/CLASS_CL/) { make_class_gpu($lineref) if $parse_gpu_cl;return;} 
if ($properties =~/CLASS_ZE/) { make_class_gpu($lineref) if $parse_gpu_ze;return;}
if ($properties =~/CLASS_LLAMA/) { make_class_llama($lineref,"t_llama_inert") if $parse_llama;return;}
if ($properties =~/CLASS_GGML_CPU/) { make_class_llama($lineref,"t_ggml_inert") if $parse_ggml;return;}
if ($properties =~/CLASS_CUBLAS/) { make_class_llama($lineref,"t_cuda_inert") if $parse_cuda;return;}
if ($properties =~/CLASS_PSM2/) { make_class_transport($lineref,$transport_layer);return;} 
if ($properties =~/CLASS_PSM3/) { make_class_transport($lineref,$transport_layer);return;} 
if ($properties =~/CLASS_VERBS/) { make_class_transport($lineref,$transport_layer);return;} 
if ($properties =~/CLASS_SMPI/) { make_class_transport($lineref,$transport_layer);return;} 
if ($properties =~/CLASS_SHM/) { make_class_transport($lineref,$transport_layer);return;} 
if ($properties =~/CLASS_UCX/) { make_class_transport($lineref,$transport_layer);return;} 
if ($properties =~/CLASS_OFI/) { make_class_transport($lineref,$transport_layer);return;} 
make_class_local($lineref); #any other functions
return;
}



####################################################################################
sub parse_file{
my $file=shift;
my @line;
my $event;
my $rank=0;
my $linecount=0;
my $next_percentage=10;
my $cur_percentage=0;
my @fw_underscores=("","_");
my @bw_underscores=("","_","__");
my @uppercase=(0,1);

open(IN,$file) or die "Can't open input file: $file !" ;
print STDERR "Parsing file $file\n";

while( <IN> ) {
  chomp($_);
  my $line="$_ "; #cpp removes trailing spaces
  last if ($line =~/exit_parsing_here/);

  $line=~s/\/\/*//g;
  $line=~s/\"//g;
  $line=~s/{//g;
  $line=~s/}//g;
  #$line=~s/ +/ /g;

  @line = split(' COMMA ',$line);
  $line[0]=~s/ //g;
  $line[2]=~s/ //g;
  if ($line[2] eq "") {next;}
  if ($line[6] =~ /COMMA/) {
      print STDERR "Separator detected in $line[6] while parsing \n$line\n";
      die;
  }
  $linecount++;
  make_c_func(\@line);
}

# no OpenCL / Level Zero, llama.cpp, ggml or CUDA section here: those wrappers go to their shims only (-C, -G, -K, -U)

close (IN);

return $linecount;
}

# The cuBLAS wrappers, from the input (IN) at any place before cuda_layer_starts_here up to its exit_parsing_here,
# into the source of the CUDA shim (-U <file>, cuda_shim_file); the core never has them.
sub cuda_section {
  my $count=0;
  my @line;
  while( <IN> ) {
    last if (/cuda_layer_starts_here/);
  }
  print "#ifdef _T_CUPTI_\n";
  print "#include <dlfcn.h>\n";
  # each copy of the CUDA class has its own (t_cupti.cpp): the wrappers of a copy that is not the registered one pass through
  print "extern bool t_cuda_inert __attribute__((visibility(\"hidden\")));\n";
  print "extern int t_cuda_full_unwind __attribute__((visibility(\"hidden\")));\n";
  # the cuBLAS headers bring C++ (cuda_fp16.h operators): included outside the extern "C" block of mpi_layer.cpp.in
  print "#if defined(__CPLUSPLUS__) || defined(__cplusplus)\n}\n#endif\n";
  print "#include <cublas_v2.h>\n";
  print "#include <cublasLt.h>\n";
  print "#if defined(__CPLUSPLUS__) || defined(__cplusplus)\nextern \"C\" {\n#endif\n";
  while( <IN> ) {
    chomp($_);
    my $line=$_;
    last if ($line =~/exit_parsing_here/);

    $line=~s/\/\/*//g;
    $line=~s/\"//g;
    $line=~s/{//g;
    $line=~s/}//g;

    @line = split(' COMMA ',$line);
    $line[0]=~s/ //g;
    $line[2]=~s/ //g;
    if ($line[2] eq "") {next;}
    $count++;
    make_c_func(\@line);
  }
  print "#endif // _T_CUPTI_\n";
  return $count;
}

# The OpenCL / Level Zero wrappers ($parse_gpu_cl, $parse_gpu_ze), from the input (IN) at any place before
# cl_layer_starts_here up to its exit_parsing_here, into the source of a shim (-C cl=<file>, -C ze=<file>); the core
# never has them. The section registers its classes itself (OpenCL, LevelZero; t_shim_state.h): a second copy of a
# class stays inert.
sub gpu_section {
  my $count=0;
  my @line;
  while( <IN> ) {
    last if (/cl_layer_starts_here/);
  }
  print "#ifdef GPUPARSE\n";
  # the OpenCL headers' own default (3.0), set so that they do not report it with a #pragma message
  print "#ifndef CL_TARGET_OPENCL_VERSION\n#define CL_TARGET_OPENCL_VERSION 300\n#endif\n#include \"CL/cl.h\"\n" if $parse_gpu_cl;
  print "#include \"level_zero/ze_api.h\"\n" if $parse_gpu_ze;
  # clCreateCommandQueueWithProperties takes a zero-terminated list of name/value pairs; record the queue properties bit field
  print "static long long t_cl_queue_properties(const cl_queue_properties *p) { if (p) for (; p[0]; p += 2) if (p[0] == CL_QUEUE_PROPERTIES) return (long long)p[1]; return 0; }\n" if $parse_gpu_cl;
  # each copy of a class has its own: the wrappers of a copy that is not the registered one pass the calls through
  print "__attribute__((visibility(\"hidden\"))) bool t_cl_inert = false;\n" if $parse_gpu_cl;
  print "__attribute__((visibility(\"hidden\"))) bool t_ze_inert = false;\n" if $parse_gpu_ze;
  # the time of the class (t_shim_class::time), summed into the GPU time by the core
  print "static long long t_cl_time = 0;\n" if $parse_gpu_cl;
  print "static long long t_ze_time = 0;\n" if $parse_gpu_ze;
  # the frame chain of the records (t_shim_class::full_unwind): off by default, the API may be called by a runtime or
  # library without frame pointers (SYCL, oneDNN, ...)
  print "__attribute__((visibility(\"hidden\"))) int t_cl_full_unwind = 0;\n" if $parse_gpu_cl;
  print "__attribute__((visibility(\"hidden\"))) int t_ze_full_unwind = 0;\n" if $parse_gpu_ze;
  print "__attribute__((constructor)) static void t_gpu_register(void)\n{\n";
  print "    const bool core_ok = t_shim_state_check(&t_shared, \"OpenCL/LevelZero\");\n";
  if ($parse_gpu_cl) {
    print "    static const struct t_shim_class t_cl_class = {\"OpenCL\", NULL, NULL, NULL, &t_cl_time, \"GPU\", CL_START_GROUP_THROUGH, CL_END_GROUP_THROUGH, \"OPENCL\", 0, &t_cl_full_unwind};\n";
    print "    if (!core_ok || !t_shared.register_class(&t_cl_class))\n        t_cl_inert = true; /* no core, or another copy records */\n";
  }
  if ($parse_gpu_ze) {
    print "    static const struct t_shim_class t_ze_class = {\"LevelZero\", NULL, NULL, NULL, &t_ze_time, \"GPU\", ZE_START_GROUP_THROUGH, ZE_END_GROUP_THROUGH, \"LEVELZERO\", 0, &t_ze_full_unwind};\n";
    print "    if (!core_ok || !t_shared.register_class(&t_ze_class))\n        t_ze_inert = true;\n";
  }
  print "}\n";
  while( <IN> ) {
    chomp($_);
    my $line=$_;
    last if ($line =~/exit_parsing_here/);

    $line=~s/\/\/*//g;
    $line=~s/\"//g;
    $line=~s/{//g;
    $line=~s/}//g;

    @line = split(' COMMA ',$line);
    $line[0]=~s/ //g;
    $line[2]=~s/ //g;
    if ($line[2] eq "") {next;}
    $count++;
    make_c_func(\@line);
  }
  print "#endif // GPUPARSE\n";
  return $count;
}

# the source of an OpenCL or Level Zero shim (TARGET=class_layers): that API's wrappers alone, through t_shared
sub gpu_shim_file {
  my $file=shift;
  my $api=shift; # cl or ze
  my $outfile=shift;
  open(IN,$file) or die "Can't open input file: $file !" ;
  open(GPUOUT,">$outfile") or die ("Cannot open $outfile for writing");
  my $old=select(GPUOUT);
  ($parse_gpu_cl,$parse_gpu_ze)=($api eq "cl" ? 1 : 0, $api eq "ze" ? 1 : 0);
  print "#include \"mpi.h\"\n#include \"mpi_func_ids.h\"\n#include \"tractor.h\"\n#include <dlfcn.h>\n";
  print "#if defined(__CPLUSPLUS__) || defined(__cplusplus)\nextern \"C\" {\n#endif\n";
  print "#include \"t_extradef.h\"\n";
  print "#include \"t_class_shim.h\" /* -D_T_CLASS_SHIM_: gt_info and the __msl_ macros are t_shared */\n";
  # the core's globals (counting_permit, global_tool_overhead, ...) are t_shared's (t_shim_state.h, -D_T_CLASS_SHIM_)
  my $count=gpu_section();
  print "#if defined(__CPLUSPLUS__) || defined(__cplusplus)\n}\n#endif\n";
  select($old);
  close(GPUOUT);
  close(IN);
  return $count;
}

# The llama.cpp stage (CLASS_LLAMA, $which "llama") or ggml CPU kernel (CLASS_GGML_CPU, $which "ggml") wrappers, from the
# input (IN) at any place before llama_layer_starts_here up to its exit_parsing_here, into the source of that shim
# (-G <file> / -K <file>, TARGET=class_layers); the core never has them. The section registers its class itself
# (t_shim_state.h): a second copy of the shim stays inert. Both shims record when they are loaded, no run-time switch.
sub llama_section {
  my $which=shift;
  my $count=0;
  my @line;
  while( <IN> ) {
    last if (/llama_layer_starts_here/);
  }
  my ($inert,$class,$check)=$which eq "ggml" ? ("t_ggml_inert","ggml CPU","ggml CPU kernels") : ("t_llama_inert","llama.cpp","llama.cpp");
  # ggml: its functions also run in the OpenMP worker threads, whose stack starts in the runtime (no frame pointers)
  my ($key,$unwind_flag,$unwind_default,$unwind_why)=$which eq "ggml"
      ? ("GGML","t_ggml_full_unwind",0,"off by default, the functions also run in the OpenMP worker threads, whose stack starts in\n   the runtime (no frame pointers)")
      : ("LLAMA","t_llama_full_unwind",1,"on by default, called by the application");
  print "#ifdef _T_LLAMA_\n";
  print "#include <dlfcn.h>\n";
  print "#include \"llama.h\" /* by-value parameters (llama_model_params, llama_context_params) need the real layouts */\n";
  print "struct ggml_compute_params; /* ggml-cpu internals: the CLASS_GGML_CPU wrappers only pass the pointers on */\n";
  print "struct ggml_threadpool;\n";
  print <<"EOC";
/* this copy of the $class class is not the registered one (another library has it set up): its wrappers pass the
   calls through. Hidden: each copy has its own. */
__attribute__((visibility("hidden"))) bool $inert = false;
/* the frame chain of the records (t_shim_class::full_unwind, PEAT_TRACTOR_FULL_${key}_UNWIND): $unwind_why */
__attribute__((visibility("hidden"))) int $unwind_flag = $unwind_default;
__attribute__((constructor)) static void ${inert}_register(void)
{
    static const struct t_shim_class t_class = {"$class", NULL, NULL, NULL, NULL, NULL, 0, 0, "$key", $unwind_default, &$unwind_flag};
    if (!t_shim_state_check(&t_shared, "$check") || !t_shared.register_class(&t_class))
        $inert = true; /* no core, or another copy records */
}
EOC
  print "#include \"t_llama_batch.h\" /* batch token counts and other helpers of the argument values */\n" if $which eq "llama";
  while( <IN> ) {
    chomp($_);
    my $line=$_;
    last if ($line =~/exit_parsing_here/);

    $line=~s/\/\/*//g;
    $line=~s/\"//g;
    $line=~s/{//g;
    $line=~s/}//g;

    @line = split(' COMMA ',$line);
    $line[0]=~s/ //g;
    $line[2]=~s/ //g;
    if ($line[2] eq "") {next;}
    $count++;
    make_c_func(\@line);
  }
  print "#endif // _T_LLAMA_\n";
  return $count;
}

# the source of the llama.cpp shim ($which "llama") or of the ggml CPU kernel shim ($which "ggml") (TARGET=class_layers):
# the wrappers of that class alone, through t_shared
sub llama_shim_file {
  my $file=shift;
  my $outfile=shift;
  my $which=shift;
  open(IN,$file) or die "Can't open input file: $file !" ;
  open(LLAMAOUT,">$outfile") or die ("Cannot open $outfile for writing");
  my $old=select(LLAMAOUT);
  ($parse_llama,$parse_ggml)=($which eq "ggml" ? (0,1) : (1,0));
  print "#include \"mpi.h\"\n#include \"mpi_func_ids.h\"\n#include \"tractor.h\"\n";
  print "#if defined(__CPLUSPLUS__) || defined(__cplusplus)\nextern \"C\" {\n#endif\n";
  print "#include \"t_extradef.h\"\n";
  print "#include \"t_class_shim.h\" /* -D_T_CLASS_SHIM_: gt_info and the __msl_ macros are t_shared */\n";
  # the core's globals (counting_permit, global_tool_overhead, ...) are t_shared's (t_shim_state.h, -D_T_CLASS_SHIM_)
  my $count=llama_section($which);
  print "#if defined(__CPLUSPLUS__) || defined(__cplusplus)\n}\n#endif\n";
  ($parse_llama,$parse_ggml)=(0,0);
  select($old);
  close(LLAMAOUT);
  close(IN);
  return $count;
}

# the source of the CUDA shim (TARGET=class_layers): the cuBLAS wrappers alone, reaching the core through t_shared
sub cuda_shim_file {
  my $file=shift;
  my $outfile=shift;
  open(IN,$file) or die "Can't open input file: $file !" ;
  open(CUDAOUT,">$outfile") or die ("Cannot open $outfile for writing");
  my $old=select(CUDAOUT);
  $parse_cuda=1;
  print "#include \"mpi.h\"\n#include \"mpi_func_ids.h\"\n#include \"tractor.h\"\n";
  print "#if defined(__CPLUSPLUS__) || defined(__cplusplus)\nextern \"C\" {\n#endif\n";
  print "#include \"t_extradef.h\"\n";
  print "#include \"t_class_shim.h\" /* -D_T_CLASS_SHIM_: gt_info and the __msl_ macros are t_shared */\n";
  # the core's globals are t_shared's (t_shim_state.h, -D_T_CLASS_SHIM_)
  my $count=cuda_section();
  print "#if defined(__CPLUSPLUS__) || defined(__cplusplus)\n}\n#endif\n";
  select($old);
  close(CUDAOUT);
  close(IN);
  return $count;
}

####################################################################################
sub parse_file_transport{
my $file=shift;
my $transport_layer=shift;
my $is_shim=shift; # standalone shim file: always built for exactly one layer, so skip the _TRANSPORT_PROFILE_ guard (it would just leave the shim empty)
my @line;
my $event;
my $rank=0;
my $linecount=0;
my $next_percentage=10;
my $cur_percentage=0;

open(IN,$file) or die "Can't open input file: $file !" ;
print STDERR "Parsing file $file for layer $transport_layer\n";

while( <IN> ) {
  chomp($_);
  my $line=$_;
  last if ($line =~/${transport_layer}_layer_starts_here/);
 }
  print "#if defined(_TRANSPORT_PROFILE_)\n" unless $is_shim;
  print "#include \"t_transport.h\"\n#define T_API_".uc($transport_layer)."\n#include \"t_transport_api.h\"\n";
  if ($is_shim) {
    $transport_reentrant_declared=0;
    # the shim records nothing unless the preloaded core library fits it: its t_shared (t_shim_state.h); a weak
    # reference, NULL without a core library
    print "extern \"C\" struct t_shim_state t_shared __attribute__((weak));\n";
  }
  # the dlsym-interceptable layers register as a class: two copies of a layer (a shim loaded twice, the psm2 layer of
  # a TARGET=mvapich2 library next to the psm2 shim) would record every call twice, the second copy stays inert.
  # verbs/smpi are called directly by the patched MPI, there is no second copy.
  if ($transport_layer=~/^(psm2|psm3|ucx|ofi|shm)$/) {
    my $ok="t_transport_ok_$transport_layer";
    my $check = $is_shim ? "t_transport_shim_check(&t_shared, \"$transport_layer\")" : "true";
    print "static bool $ok = false; /* set by t_transport_register_$transport_layer, nothing is recorded before */\n";
    print "__attribute__((constructor)) static void t_transport_register_$transport_layer(void)\n{\n";
    print "    static const struct t_shim_class t_transport_class = {\"transport-$transport_layer\", NULL, NULL, NULL};\n";
    print "    $ok = $check && t_shared.register_class(&t_transport_class);\n";
    print "}\n";
    print "#undef T_TRANSPORT_SHIM_OK\n#define T_TRANSPORT_SHIM_OK $ok\n";
  } elsif ($is_shim) {
    print "static const bool t_transport_shim_ok = t_transport_shim_check(&t_shared, \"$transport_layer\");\n";
    print "#undef T_TRANSPORT_SHIM_OK\n#define T_TRANSPORT_SHIM_OK t_transport_shim_ok\n";
  } else {
    print "#undef T_TRANSPORT_SHIM_OK\n#define T_TRANSPORT_SHIM_OK true\n"; # the previous layer of the file may have redefined it
  }
  if (!$transport_reentrant_declared) {
    print "static thread_local bool t_transport_reentrant = false;\n";
    $transport_reentrant_declared=1;
  }

while( <IN> ) {
  chomp($_);
  my $line=$_;
  last if ($line =~/exit_parsing_here/);

  $line=~s/\/\/*//g;
  $line=~s/\"//g;
  $line=~s/{//g;
  $line=~s/}//g;
  #$line=~s/ +/ /g;

  @line = split(' COMMA ',$line);
  $line[0]=~s/ //g;
  $line[2]=~s/ //g;

  if ($line[1] eq "") {next;}
  #print STDERR "$line[0] $line[1] $line[2]\n";
  $linecount++;
  make_c_func(\@line,$transport_layer);
}
close (IN);
  if ($transport_layer eq "shm") { # the copies between processes: entries of the smpi layer, where the patched mvapich2 calls them as mv2_*
    open(IN,$file) or die "Can't open input file: $file !" ;
    while( <IN> ) {
      chomp($_);
      my $line=$_;
      next unless $line =~ /^\{ PROCESS_VM_(READV|WRITEV)_ID /;
      $line=~s/\"|\{|\}//g;
      $line=~s/PEAT_PROP_CLASS_SMPI/PEAT_PROP_CLASS_SHM/;
      $line=~s/PEAT_PROP_MV2_PREFIX PROPSEP//;
      @line = split(' COMMA ',$line);
      $line[0]=~s/ //g;
      $line[2]=~s/ //g;
      $linecount++;
      make_c_func(\@line,$transport_layer);
    }
    close (IN);
  }
  print "#endif /* defined(_TRANSPORT_PROFILE_) */\n" unless $is_shim;

return $linecount;
}



####################################################################################
sub parse_command_line {
   my $i;my $arg;
   for ($i=0; $i<=$#ARGV; $i++) {
      $arg=$ARGV[$i];
      switch ($arg) {
         case "-i" {$mpifuncs=$ARGV[$i+1]; $i++}
         case "-o" {$mpilayer=$ARGV[$i+1]; $i++}
         case "-H" {$mpi_h_file=$ARGV[$i+1]; $i++} # preprocessed mpi.h of the library, see print_declared_mpi4()
         case "-m" {$mpilevel=$ARGV[$i+1]; $i++}
         case "-t" {$parse_mpi_internal=1 if $ARGV[$i+1] eq "on"; $i++}
         case "-U" {$cuda_shim_out=$ARGV[$i+1]; $i++} # the cuBLAS wrappers into this file (CUDA shim), not into the core
         case "-G" {$llama_shim_out=$ARGV[$i+1]; $i++} # the llama.cpp stage wrappers into this file (llama shim)
         case "-K" {$ggml_shim_out=$ARGV[$i+1]; $i++} # the ggml CPU kernel wrappers into this file (ggml shim)
         case "-C" {push(@gpu_shim_out,$ARGV[$i+1]); $i++} # cl=<file> or ze=<file>: that API's wrappers into the file (shim)
         case "-e" {$print_extended_stuff=1 if $ARGV[$i+1] eq "on"; $i++}
         case "-p" {$use_pragma_weak=1 if $ARGV[$i+1] eq "on";$i++}
         case "-l" {my $transport_layer = $ARGV[$i+1]; push (@transport_layers,$transport_layer); $i++} 
         case "-s" {$skip_core=1 if $ARGV[$i+1] eq "on"; $i++} # skip core parse_file(): only transport shim files are wanted
         else {print "Unknown switch $ARGV[$i]\n";die;}
      }
   }
   die if $mpifuncs eq "" || $mpilayer eq "";
}


####################################################################################
########################### main program starts here ###############################

my $linecount=0;
parse_command_line;
if ($skip_core) {
   # nothing needs the core mpi_layer.cpp content (e.g. TARGET=transport_layers only
   # wants the per-layer files below); still touch it so Make's timestamp
   # dependency is satisfied without paying for the full parse_file() pass
   `touch $mpilayer`;
   open(OUT,">>$mpilayer") or die ("Cannot open $mpilayer for writing");
} else {
   open(OUT,">$mpilayer") or die ("Cannot open $mpilayer for writing");
   select(OUT);
   print_declared_mpi4() if $mpi_h_file ne "";
   open(IN,"$mpilayer.in") or die "Can't open input file: $mpilayer.in !";
   print while <IN>;
   close(IN);
   $linecount=parse_file($mpifuncs);
}
select(OUT);
foreach my $transport_layer_spec(@transport_layers) {
   # "-l layer" appends the layer into the MPI layer source $mpilayer (TARGET=mvapich2: verbs, smpi, psm2);
   # "-l layer=outfile" writes a standalone shim source for that one layer, built into its own
   # libtractor.transport.<layer>.so and preloaded next to the core.
   my ($transport_layer,$transport_outfile) = split('=',$transport_layer_spec,2);
   if (defined $transport_outfile) {
      open(TRANSPORTOUT,">$transport_outfile") or die ("Cannot open $transport_outfile for writing");
      select(TRANSPORTOUT);
      print "#include \"mpi.h\"\n#include \"mpi_func_ids.h\"\n#include \"tractor.h\"\n";
      print "#if defined(__CPLUSPLUS__) || defined(__cplusplus)\nextern \"C\" {\n#endif\n";
      print "#include \"t_extradef.h\"\n";
      # the core's globals are t_shared's (t_shim_state.h, -D_T_TRANSPORT_SHIM_)
      $linecount+=parse_file_transport($mpifuncs,$transport_layer,1);
      print "#if defined(__CPLUSPLUS__) || defined(__cplusplus)\n}\n#endif\n";
      select(OUT);
      close(TRANSPORTOUT);
   } else {
      $linecount+=parse_file_transport($mpifuncs,$transport_layer,0);
   }
}

select(stdout);
`cat $mpilayer.in.end >> $mpilayer` unless $skip_core;
$linecount+=cuda_shim_file($mpifuncs,$cuda_shim_out) if $cuda_shim_out ne "";
$linecount+=llama_shim_file($mpifuncs,$llama_shim_out,"llama") if $llama_shim_out ne "";
$linecount+=llama_shim_file($mpifuncs,$ggml_shim_out,"ggml") if $ggml_shim_out ne "";
foreach my $spec (@gpu_shim_out) {
   my ($api,$out)=split('=',$spec,2);
   die "-C takes cl=<file> or ze=<file>, not $spec" unless ($api eq "cl" || $api eq "ze") && $out ne "";
   $linecount+=gpu_shim_file($mpifuncs,$api,$out);
}

print "Completed. Parsed: $linecount, Generated $funccount.\n"; 

