#!/bin/bash
# Build and run the llama.cpp test under tractor, in two builds:
#   serial  llama_test without MPI (the usual llama.cpp application): the core and the llama.cpp shim preloaded,
#           one-process trace tractor_t_<pid>.*
#   mpi     llama_test_mpi (-DUSE_MPI), <ranks> ranks: the MPI layer (it loads the core) and the llama.cpp shim,
#           trace tractor_t.*.<rank>
#   ./run.sh [tokens] [ranks] [threads] [serial|mpi|both]
# llama_test: every process loads the model (CPU only), decodes a prompt, generates <tokens> tokens greedily, then
# decodes the prompt again in a context with n_ubatch = 2 (chunked prefill: one llama_process, several graph runs);
# it prints how many times it called each wrapped llama.cpp function and how many graph runs
# (ggml_backend_sched_graph_compute_async) its llama_process calls make, and the trace of every process must have
# exactly as many records (llama_get_logits_ith: at least as many, llama_sampler_sample calls it too).
# The output under tractor must equal the output of the plain run.
# Runs of each build (trace dirs trace.<build>.<run>; the old ones are removed at the start, CLEAN=1 removes them when all checks pass):
# A class records when its shim is loaded (there are no run-time switches): the runs differ in what they preload.
#   stages   the core (serial) or the MPI layer (mpi) and the llama.cpp shim: llama.cpp stages, no ggml CPU kernels
#   kernels  the same plus the ggml CPU kernel shim: ggml_graph_compute and ggml_compute_forward_* / ggml_cpu_extra_compute_forward
#   off      no llama.cpp shim: no llama.cpp records (mpi: the MPI records still there; serial: maybe no trace)
# Environment:
#   LLAMA_ROOT=<llama.cpp tree>   default ~/llama.cpp; libraries from $LLAMA_ROOT/build-linux/bin (LLAMA_LIB=<dir>),
#                                 built with shared libraries and GCC (the wrappers need the calls to go through the PLT)
#                                 and frame pointers (CMAKE_C_FLAGS/CMAKE_CXX_FLAGS="-fno-omit-frame-pointer
#                                 -mno-omit-leaf-frame-pointer": tractor unwinds the stack along them)
#   LLAMA_MODEL=<model.gguf>      default $LLAMA_ROOT/models/7B/ggml-model-q4_0.gguf
#   TRACTOR_CORE=<lib>            serial: the core, default lib/gnu/libtractor.core.so
#   TRACTOR_MPI=<lib>             mpi: the MPI layer, default lib/gnu/libtractor.mpich5.eng.so
#   TRACTOR_LLAMA=<lib>           the llama.cpp shim, default lib/gnu/libtractor.llama.so
#   TRACTOR_GGML=<lib>            the ggml CPU kernel shim, default lib/gnu/libtractor.ggml.so
#   TRACTOR=0                     only the plain runs
#   PEAT_TRACTOR_RETURN_LEVELS=<list>  the stack levels of every record, default 0,1,2,3,4 (llama_test runs its calls 4
#                                 levels below main, llama.cpp and llama_test are built with frame pointers);
#                                 the ggml CPU records get the first return address only (PEAT_TRACTOR_FULL_GGML_UNWIND=0,
#                                 the default: they also run in the OpenMP worker threads)
#   MAT=<path to mat>             also run mat on every trace
#   CLEAN=1                       remove the trace dirs when all checks pass
#   OMPT=1                        also preload the OpenMP shim (lib/gnu/libtractor.ompt.so): the ggml CPU backend's
#                                 OpenMP regions are recorded (ompt_* records, " OMPT" in the Modules remark).
#                                 GCC's libgomp has no OMPT, so an OpenMP runtime with OMPT is preloaded first, also in
#                                 the plain runs: OMP_RUNTIME=<lib>, default /usr/lib/libomp.so (LLVM; it has the GOMP_*
#                                 entry points libggml-cpu calls). OMP_RUNTIME= (empty) keeps libgomp: no OMPT records.

tokens=${1:-8}
ranks=${2:-2}
threads=${3:-2}
builds=${4:-both}
[ "$builds" == both ] && builds="serial mpi"

# the trace dirs of earlier runs (also the old trace.<build>.<run>.<pid> ones)
rm -rf trace.serial.* trace.mpi.* ref.serial ref.mpi ref.*.[0-9]*

export compiler=gcc
export mpi_type=${mpi_type:-mpich:5.0.2g-mt-ofi-eng}
#export libfabric_eng='-eng'
. env.sh
set +x

llama_root=${LLAMA_ROOT:-$HOME/llama.cpp}
llama_lib=${LLAMA_LIB:-$llama_root/build-linux/bin}
model=${LLAMA_MODEL:-$llama_root/models/7B/ggml-model-q4_0.gguf}
[ -f "$llama_lib/libllama.so" ] || { echo "no libllama.so in $llama_lib"; exit 2; }
[ -f "$model" ] || { echo "no model: $model"; exit 2; }

llama_flags="-O1 -g -fno-omit-frame-pointer -Wall -I$llama_root/include -I$llama_root/ggml/include"
llama_link="-L$llama_lib -Wl,-rpath,$llama_lib -lllama -lggml-base"
mpi_root=$(dirname $(dirname $(which mpiexec)))
gcc $llama_flags llama_test.c -o llama_test $llama_link || exit 1
gcc $llama_flags -DUSE_MPI -I$mpi_root/include llama_test.c -o llama_test_mpi $llama_link \
    -L$mpi_root/lib -Wl,-rpath,$mpi_root/lib -Wl,--allow-shlib-undefined -lmpi || exit 1

libdir=$(realpath ../../../../lib/gnu)
# mat only when MAT=<path> is given
mat=${MAT:-}
[ -z "$mat" ] || [ -x "$mat" ] || { echo "no mat: $mat"; exit 2; }
core_lib=${TRACTOR_CORE:-$libdir/libtractor.core.so}
mpi_layer_lib=${TRACTOR_MPI:-$libdir/libtractor.mpich5.eng.so}
llama_shim=${TRACTOR_LLAMA:-$libdir/libtractor.llama.so}
ggml_shim=${TRACTOR_GGML:-$libdir/libtractor.ggml.so}
for f in $llama_shim $ggml_shim ; do [ -f $f ] || { echo "no $f"; exit 2; }; done
# the shims of the run (set by run: llama.cpp, plus ggml for the kernels, none for off) after the core or MPI layer
run_shims=
serial_lib=$core_lib
mpi_lib=$mpi_layer_lib
# OpenMP shim, optional; the runtime goes first in every preload, the plain runs preload it alone
ompt=${OMPT:-0}
omp_runtime=
if [ "$ompt" == 1 ] ; then
    omp_runtime=${OMP_RUNTIME-/usr/lib/libomp.so}
    [ -z "$omp_runtime" ] || [ -f "$omp_runtime" ] || { echo "no OpenMP runtime: $omp_runtime"; exit 2; }
    [ -f $libdir/libtractor.ompt.so ] || { echo "no $libdir/libtractor.ompt.so"; exit 2; }
    serial_lib=$serial_lib:$libdir/libtractor.ompt.so
    mpi_lib=$mpi_lib:$libdir/libtractor.ompt.so
    if [ -n "$omp_runtime" ] ; then
        serial_lib=$omp_runtime:$serial_lib
        mpi_lib=$omp_runtime:$mpi_lib
    fi
fi

export FI_PROVIDER=shm
export PEAT_TRACTOR_PRINT_FUNC_NAMES=1
export PEAT_TRACTOR_WRITE_TRACE=1
export PEAT_TRACTOR_RETURN_LEVELS=${PEAT_TRACTOR_RETURN_LEVELS:-0,1,2,3,4}
export PEAT_TRACTOR_TMP_DIR=/tmp
# the llama.cpp stages, the ggml CPU kernels (a record per worker thread) and the CUDA stream lanes need more threads and
# nesting levels than the defaults
export PEAT_TRACTOR_MAX_THREADS=${PEAT_TRACTOR_MAX_THREADS:-$(( $(nproc) + 24 ))}
export PEAT_TRACTOR_MAX_NESTING_LEVELS=${PEAT_TRACTOR_MAX_NESTING_LEVELS:-8}

status=0
fail() { echo "FAIL: $*"; status=1; }

# launch <dir> <with tractor 0|1> [VAR=value...]: the test of the current build in <dir>, stdout to <dir>/out.txt
launch() {
    local dir=$1 traced=$2 ; shift 2
    if [ $build == mpi ] ; then
        local preload= ; [ -n "$omp_runtime" ] && preload="-genv LD_PRELOAD $omp_runtime"
        [ $traced == 1 ] && preload="-genv LD_PRELOAD $mpi_lib$run_shims"
        ( cd $dir && env "$@" mpiexec -np $ranks $preload ../llama_test_mpi $model $tokens $threads > out.txt )
    else
        local preload= ; [ -n "$omp_runtime" ] && preload="LD_PRELOAD=$omp_runtime"
        [ $traced == 1 ] && preload="LD_PRELOAD=$serial_lib$run_shims"
        ( cd $dir && env "$@" $preload ../llama_test $model $tokens $threads > out.txt )
    fi
}

# count <rank> <function>: records of the function in the rank's trace (prefix $tp)
count() { zcat $trace/$tp.mpi.$1.gz | grep -cE "^$2(:|\$)"; }

# run <run> [VAR=value...]: the test under tractor in trace.<build>.<run>, with the shims of the run (stages: llama.cpp,
# kernels: llama.cpp and ggml, off: none); sets trace, tp (trace prefix), nproc
run() {
    local name=$1 r ; shift
    case $name in
        stages)  run_shims=:$llama_shim ;;
        kernels) run_shims=:$llama_shim:$ggml_shim ;;
        *)       run_shims= ;;
    esac
    trace=trace.$build.$name
    mkdir -p $trace
    echo "== $build $name ${run_shims:-(no llama.cpp shims)} $*"
    launch $trace 1 "$@" || { fail "$build $name: llama_test under tractor"; return 1; }
    cmp -s $ref/out.txt $trace/out.txt || { diff $ref/out.txt $trace/out.txt; fail "$build $name: output differs from the run without tractor"; }
    if [ $build == mpi ] ; then
        tp=tractor_t ; nproc=$ranks
    else
        tp=$(cd $trace && ls tractor_t_*.app.gz 2>/dev/null) ; nproc=1
        [ $(echo -n "$tp" | grep -c .) -le 1 ] || { echo "$tp"; fail "$build $name: more than one trace"; return 1; }
        tp=${tp%.app.gz}
        [ -n "$tp" ] || { tp=none ; return 2; } # no trace
    fi
    for ((r = 0; r < nproc; r++)) ; do
        [ -s $trace/$tp.mpi.$r.gz ] || { fail "$build $name: no trace of rank $r"; return 1; }
    done
    echo "   $(zcat $trace/$tp.com.0.gz | grep -m1 ":Modules: " | cut -d: -f2-)"
    if [ "$ompt" == 1 ] && [ -n "$omp_runtime" ] ; then
        zcat $trace/$tp.com.0.gz | grep -m1 ":Modules: " | grep -qw OMPT || fail "$build $name: no OMPT in the Modules remark"
        for ((r = 0; r < nproc; r++)) ; do
            [ $(zcat $trace/$tp.mpi.$r.gz | grep -c "^ompt_") -gt 0 ] || fail "$build $name: rank $r: no OMPT records"
        done
        echo "   rank 0: $(zcat $trace/$tp.mpi.0.gz | grep -o "^ompt_[a-z_]*" | sort | uniq -c | awk '{printf "%s=%s ", $2, $1}')"
    fi
    return 0
}

# check_calls <run>: the records of every rank against the calls llama_test reports
check_calls() {
    local r f n c
    for ((r = 0; r < nproc; r++)) ; do
        for f in $(grep "^calls $r:" $trace/out.txt | cut -d: -f2) ; do
            n=${f#*=} ; f=${f%=*}
            c=$(count $r $f)
            if [ $f == llama_get_logits_ith ] ; then
                [ $c -ge $n ] || fail "$build $1: rank $r: $c $f records, $n calls"
            else
                [ $c -eq $n ] || fail "$build $1: rank $r: $c $f records, $n calls"
            fi
        done
        # the arguments of llama_process (type:tokens:outputs, then the return value; hex): all decoder passes, and the
        # tokens and outputs of the batches the program passed (the shim counts them in llama_batch_ext_add_token & co.)
        local name ni no ne type tok out rv t=0 o=0
        c=0
        while IFS=: read name ni no ne type tok out rv ; do
            [ "$ni:$no:$ne" == "3:1:0" ] || { c=$((c + 1)) ; continue ; }
            t=$((t + 16#$tok)) ; o=$((o + 16#$out))
            [ "$type" == 1 ] && [ "$rv" == 0 ] || c=$((c + 1))
        done < <(zcat $trace/$tp.mpi.$r.gz | grep -E "^llama_process:")
        n=$(grep "^batches $r:" $trace/out.txt | sed 's/.*tokens=\([0-9]*\) outputs=\([0-9]*\)/\1 \2/')
        [ "$t $o" == "$n" ] || fail "$build $1: rank $r: llama_process arguments: tokens and outputs $t $o, the program's $n"
        [ "$c" == 0 ] || fail "$build $1: rank $r: $c llama_process records not a decoder pass or failed"
        [ $(count $r llama_process_encode) -eq 0 ] || fail "$build $1: rank $r: llama_process_encode records, the program only decodes"
        # llama_memory_seq_rm(mem, 0, -1, -1): seq_id, p0, p1 in, the result (true) out
        [ $(count $r "llama_memory_seq_rm:3:1:0:0:ffffffffffffffff:ffffffffffffffff:1") -eq 1 ] || fail "$build $1: rank $r: llama_memory_seq_rm arguments"
        # the chunked prefill: more graph runs than llama_process calls
        n=$(count $r llama_process)
        c=$(count $r ggml_backend_sched_graph_compute_async)
        [ $c -gt $n ] || fail "$build $1: rank $r: $c ggml_backend_sched_graph_compute_async records, $n llama_process: no chunked prefill"
    done
}
# run_mat <run>: mat on the trace (writes <trace>.bind.<rank>.gz and <trace>.trace.info next to it); every rank gets a bind file
run_mat() {
    [ -n "$mat" ] || return 0
    local r
    $mat -w $trace -i $tp > $trace/mat.log 2>&1 || { tail $trace/mat.log; fail "$build $1: mat"; return 1; }
    grep -q "End processing" $trace/mat.log || fail "$build $1: mat did not finish"
    ! grep -q "not in the trace's function name/ID table" $trace/mat.log || fail "$build $1: mat: function ids missing from the .app table"
    for ((r = 0; r < nproc; r++)) ; do
        [ -f $trace/$tp.bind.$r.gz ] || fail "$build $1: mat wrote no $tp.bind.$r.gz"
    done
    echo "   mat: $(cat $trace/$tp.bind.*.gz | zcat | wc -l) bind lines"
}
kernel_re='(ggml_compute_forward_[a-z0-9_]+|ggml_cpu_extra_compute_forward)'

for build in $builds ; do
    # the reference: no tractor
    ref=ref.$build
    mkdir -p $ref
    launch $ref 0 || { cat $ref/out.txt; fail "$build: llama_test fails without tractor"; continue; }
    echo "== $build reference"
    cat $ref/out.txt
    [ "${TRACTOR:-1}" != "0" ] || { rm -rf $ref; continue; }

    if run stages ; then
        zcat $trace/$tp.com.0.gz | grep -m1 ":Modules: " | grep -q " llama\.cpp" || fail "$build stages: no llama.cpp class in the Modules remark"
        ! zcat $trace/$tp.com.0.gz | grep -m1 ":Modules: " | grep -q "ggml CPU" || fail "$build stages: ggml CPU class in the Modules remark without the ggml shim"
        check_calls stages
        n=$(zcat $trace/$tp.mpi.0.gz | grep -cE "^($kernel_re|ggml_graph_compute)(:|\$)")
        [ $n -eq 0 ] || fail "$build stages: $n CPU kernel records without the ggml shim"
        run_mat stages
    elif [ $? == 2 ] ; then fail "$build stages: no trace written"
    fi

    if run kernels ; then
        zcat $trace/$tp.com.0.gz | grep -m1 ":Modules: " | grep -q "ggml CPU" || fail "$build kernels: no ggml CPU class in the Modules remark"
        check_calls kernels
        for ((r = 0; r < nproc; r++)) ; do
            n=$(count $r ggml_backend_sched_graph_compute_async)
            c=$(count $r ggml_graph_compute)
            [ $c -ge $n ] || fail "$build kernels: rank $r: $c ggml_graph_compute records, $n graph runs"
            k=$(zcat $trace/$tp.mpi.$r.gz | grep -cE "^$kernel_re(:|\$)")
            [ $k -gt 0 ] || fail "$build kernels: rank $r: no ggml CPU kernel records"
        done
        echo "   rank 0: $(zcat $trace/$tp.mpi.0.gz | grep -oE "^$kernel_re" | sort | uniq -c | sort -rn | head -5 | awk '{printf "%s=%s ", $2, $1}')"
        run_mat kernels
    elif [ $? == 2 ] ; then fail "$build kernels: no trace written"
    fi

    run off ; rc=$?
    if [ $rc == 0 ] ; then
        n=$(zcat $trace/$tp.mpi.0.gz | grep -cE "^(llama_|ggml_)")
        [ $n -eq 0 ] || fail "$build off: $n llama.cpp records without the llama.cpp shim"
        [ $build != mpi ] || [ $(count 0 MPI_Gather) -eq 1 ] || fail "$build off: no MPI_Gather record"
        run_mat off
    elif [ $rc == 2 ] ; then
        echo "   no trace written (nothing recorded)"
    fi
    rm -rf $ref
done

rm -f llama_test llama_test_mpi
[ "${CLEAN:-0}" == 1 ] && [ $status -eq 0 ] && rm -rf trace.*
[ $status -eq 0 ] && echo "LLAMA TEST PASSED" || echo "LLAMA TEST FAILED"
ls -d trace.* 2>/dev/null | sed 's/^/trace dir: /'
exit $status
