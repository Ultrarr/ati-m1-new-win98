# run.sh TAG X CORES PARENT ARGS: D3BENCH on a disposable copy, its lines
. ~/e; t=$1 x=$2 c=$3 b=$4; shift 4
XR=$D3BENCH VMEM=8 SYNC3D=${SYNC3D-1} bash go.sh rw $b $t $x 'MODE 640 480 16' "C:\\D3BENCH.EXE $*" >/dev/null 2>&1
taskset -acp $c $(cat vm/$t/pid) >/dev/null
for i in $(seq 1 ${T:-90}); do sleep 1; grep -aq 'RUN done\|PANIC' vm/$t/e9.log && break; done
echo "== $t: $i s"; grep -a 'D3BENCH: \|RUN exit\|PANIC\|HAL of' vm/$t/e9.log | cut -c1-170
timeout 5 python3 a.py vm/$t "screenshot $PWD/vm/$t/e.png" >/dev/null; kill -9 $(cat vm/$t/pid)
