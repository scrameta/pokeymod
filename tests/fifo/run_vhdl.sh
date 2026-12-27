#!/bin/bash
# run_vhdl.sh POKEYV2: the loader's copper program on the core's VHDL (needs GHDL 4).
# POKEYV2 is atari_xl_fpga's atari_800xl/atari_chips/pokeyv2.
set -eo pipefail
T=$(cd "$(dirname "$0")/../.." && pwd); W=$(mktemp -d)
python3 "$T/tests/fifo/vhdl_data.py" "$W" "$1/copper_tools" > "$W/generics"
cd "$1"
A="ghdl -a --std=08 -frelaxed --workdir=$W"
$A complete_address_decoder.vhdl synchronizer.vhdl delay_line.vhdl latch_delay_line.vhdl wide_delay_line.vhdl \
   syncreset_enable_divider.vhd enable_divider.vhdl pokey/pokey_*.vhdl pokey/pokey.vhdl sample/copper.vhdl
sed 's/^when "111" =>/when others =>/' sample/adpcm.vhdl > "$W/adpcm.vhdl"
$A -fsynopsys generic_ram_infer.vhdl m9k_grouped.vhdl "$W/adpcm.vhdl" sample/channel.vhdl sample/top.vhdl "$T/tests/fifo/tb_modload.vhd"
cd "$W"
ghdl --elab-run --std=08 -frelaxed -fsynopsys --workdir="$W" tb_modload $(cat generics) ${BIT_CLOCKS:+-gBIT_CLOCKS=$BIT_CLOCKS} --ieee-asserts=disable | sed 's/.*(report [a-z]*): //'
