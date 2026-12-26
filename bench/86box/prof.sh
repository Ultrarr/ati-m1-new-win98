# prof.sh SCENE X CORES API: where the guest's cycles go in one scene
. ~/e; s=$1 x=$2 c=$3 a=$4 t=p$4-$1
XR=$D3BENCH VMEM=8 SYNC3D=1 bash go.sh rw pcib $t $x 'MODE 640 480 16' "C:\\D3BENCH.EXE /$a /S $s /M 600000" >/dev/null 2>&1
taskset -acp $c $(cat vm/$t/pid) >/dev/null
for i in $(seq 1 50); do sleep 1; grep -aq 'HAL of' vm/$t/e9.log 2>/dev/null && break; done; sleep 5
timeout 5 python3 a.py vm/$t "screenshot $PWD/vm/$t/e.png" >/dev/null
echo "== dx$a scene $s"; python3 samp.py vm/$t 10 vm/$t/samp.txt 2>&1; kill -9 $(cat vm/$t/pid)
