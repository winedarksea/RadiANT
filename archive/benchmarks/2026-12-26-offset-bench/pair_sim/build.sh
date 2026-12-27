#!/bin/bash
# build.sh <tag>: ten programs from snap/<tag>.tar, a `git archive` of the tree, patched, into bld_<tag>/<name>
cd ~/radiant-ws; source env.sh; t=$1; rm -rf app_$t bld_$t; mkdir -p app_$t bld_$t; tar -xf snap/$t.tar -C app_$t; python3 snap/$t.sim/patch.py app_$t || exit 1
P=$PWD/app_$t/radiant/tests/pair_eq
for v in on off; do for n in rear front; do for m in d m; do
 c="prj.conf;$n.conf;relay.conf"; [ $m = m ] && c="$c;mpsl.conf"
 (nice west build --no-sysbuild -b native_sim -d bld_$t/${n}_$v$m $P -- "-DCONF_FILE=$c" -DPAIR_LOG=2000000 -DCONFIG_RADIANT_FAST_SLOT_OFFSET=$([ $v = on ] && echo y || echo n) > bld_$t/${n}_$v$m.log 2>&1 || echo FAIL $n $v $m) &
done; wait; done
(nice west build --no-sysbuild -b native_sim -d bld_$t/lever_$v $P -- -DPAIR_LEVER=1 -DCONF_FILE=lever.conf -DPAIR_LOG=2000000 -DCONFIG_RADIANT_FAST_SLOT_OFFSET=$([ $v = on ] && echo y || echo n) > bld_$t/lever_$v.log 2>&1 || echo FAIL lever $v)
done
ls bld_$t/*/zephyr/zephyr.exe; echo BUILD_DONE
