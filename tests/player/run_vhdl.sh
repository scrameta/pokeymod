#!/bin/bash
# run_vhdl.sh POKEYV2 [SEED]: the player's copper program on the core's VHDL (needs GHDL 4, py65 and modply.xex).
# POKEYV2 is atari_xl_fpga's atari_800xl/atari_chips/pokeyv2.
set -eo pipefail
T=$(cd "$(dirname "$0")/../.." && pwd); W=$(mktemp -d); export PYTHONPATH="$1/copper_tools:$PYTHONPATH"
python3 "$T/tests/player/vhdl_data.py" "$W" data ${2:-1} > "$W/generics"
cd "$1"
A="ghdl -a --std=08 -frelaxed --workdir=$W"
$A complete_address_decoder.vhdl sample/copper.vhdl
sed 's/^when "111" =>/when others =>/' sample/adpcm.vhdl > "$W/adpcm.vhdl"
$A -fsynopsys generic_ram_infer.vhdl m9k_grouped.vhdl "$W/adpcm.vhdl" sample/channel.vhdl sample/top.vhdl "$T/tests/player/tb_modplay.vhd"
cd "$W"
ghdl --elab-run --std=08 -frelaxed -fsynopsys --workdir="$W" tb_modplay $(cat generics) --ieee-asserts=disable | sed 's/.*(report [a-z]*): //' | tee sim.txt
grep -q ', wrong 0$' sim.txt
python3 "$T/tests/player/vhdl_data.py" "$W" check
