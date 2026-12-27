-- GHDL testbench: the MOD player's copper program on the core's own copper, sample engine and sample RAM, wired as
-- in pokeymax.vhd. Run with tests/player/run_vhdl.sh.
-- It writes each register write of the copper to a file, to compare with the copper model's, and checks that a
-- sample that is started begins at its own address, not at its loop's, which is written straight afterwards. The
-- 6502 hands over the rows when the signals ask for them, and otherwise reads registers at odd times.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.textio.all;

entity tb_modplay is
  generic (IMAGE, ROWS, LOG : string; ENTRY, TICKS : natural; LINES : natural := 10);
end entity;

architecture sim of tb_modplay is
  constant TCLK : time := 17.438 ns;
  signal clk, reset_n : std_logic := '0';
  signal cpu_want, cpu_req, cpu_after, cpu_wn : std_logic := '0';
  signal cpu_addr, cpu_d : std_logic_vector(7 downto 0) := (others => '0');
  signal cop_req, cop_we, cycle, request, wn, irq : std_logic;
  signal cop_addr, cop_do, addr, wd, do : std_logic_vector(7 downto 0);
  signal sam_we, scan : std_logic := '0';
  signal ra : std_logic_vector(15 downto 0);
  signal rwe, rbusy, half179 : std_logic := '1';
  signal rq, rd : std_logic_vector(7 downto 0);
  signal done, playing : boolean := false;
  signal starts, bad_starts, errors : natural := 0;
  signal p0, p1, p2, p3 : unsigned(16 downto 0);
  function to_01(b : boolean) return std_logic is begin if b then return '1'; else return '0'; end if; end function;
begin
  clk <= not clk after TCLK / 2 when not done else '0';
  process (clk) variable n, line : natural := 0; begin
    if rising_edge(clk) then
      n := (n + 1) mod 32; half179 <= '0'; scan <= '0';
      if n mod 16 = 0 then half179 <= '1'; end if;
      if n = 0 then line := line + 1; if line = 114 then line := 0; scan <= '1'; end if; end if;
      cpu_after <= cpu_req;
    end if;
  end process;

  -- as in pokeymax.vhd: an access to RAMDATA waits while the sample RAM finishes a write
  cpu_req <= cpu_want and not (rbusy and to_01(cpu_addr = x"86" or cpu_addr = x"87"));
  cycle <= cop_req and not cpu_req and not cpu_after;
  request <= cpu_req or cycle;
  addr <= cpu_addr when (cpu_req or cpu_after) = '1' else cop_addr;
  wd <= cpu_d when (cpu_req or cpu_after) = '1' else cop_do;
  wn <= cpu_wn when (cpu_req or cpu_after) = '1' else not cop_we;
  sam_we <= request and not wn when addr(7 downto 5) = "100" else '0';

  s : entity work.sample_top generic map (enable_record => 0, enable_copper => 1)
    port map (CLK => clk, RESET_N => reset_n, ENABLE => half179, ENABLE_SCANLINE => scan, REQUEST => request,
      WRITE_ENABLE => sam_we, ADDR => addr(4 downto 0), DI => wd, DO => do, AUDIO0 => open, AUDIO1 => open,
      IRQ => irq, AUDIO_IN0 => (others => '0'), AUDIO_IN1 => (others => '0'), AUDIO_IN2 => (others => '0'),
      AUDIO_IN3 => (others => '0'), RAM_ADDR => ra, RAM_WRITE_ENABLE => rwe, RAM_DATA => rq, RAM_BUSY => rbusy,
      RAM_WRITE_DATA => rd, INTBUS_REQUEST => cop_req, INTBUS_ACK => cycle, INTBUS_ADDR => cop_addr,
      INTBUS_WRITE_ENABLE => cop_we, INTBUS_DI => do, INTBUS_WRITE_DATA => cop_do, ADPCM_STEP_ADDR => open,
      ADPCM_STEP_REQUEST => open, ADPCM_STEP_READY => '1', ADPCM_STEP_VALUE => (others => '0'));
  r : entity work.m9k_grouped port map (clk, reset_n, rd, ra, rwe, rq, rbusy);

  p0 <= << signal .tb_modplay.s.ch0_inst.pointer_reg : unsigned(16 downto 0) >>;
  p1 <= << signal .tb_modplay.s.ch1_inst.pointer_reg : unsigned(16 downto 0) >>;
  p2 <= << signal .tb_modplay.s.ch2_inst.pointer_reg : unsigned(16 downto 0) >>;
  p3 <= << signal .tb_modplay.s.ch3_inst.pointer_reg : unsigned(16 downto 0) >>;
  watch : process (clk)
    file f : text open write_mode is LOG; variable l : line;
    variable a, v, ch, start, wait_for, at : natural := 0;
  begin
    if rising_edge(clk) and playing then
      if wait_for > 0 then
        wait_for := wait_for - 1;
        if wait_for = 0 then
          case ch is when 1 => at := to_integer(p0) / 2; when 2 => at := to_integer(p1) / 2;
                     when 3 => at := to_integer(p2) / 2; when others => at := to_integer(p3) / 2; end case;
          starts <= starts + 1;
          if at < start or at > start + 1 then bad_starts <= bad_starts + 1; report "channel " & integer'image(ch) & " starts at " & integer'image(at) & ", not " & integer'image(start) severity warning; end if;
        end if;
      end if;
      if cycle = '1' and cop_we = '1' then
        a := to_integer(unsigned(cop_addr)); v := to_integer(unsigned(cop_do));
        write(l, a); write(l, ' '); write(l, v); writeline(f, l);
        if a = 16#88# then ch := v; end if;
        if a = 16#89# and wait_for = 0 then start := start / 256 * 256 + v; end if;
        if a = 16#8A# and wait_for = 0 then start := start mod 256 + 256 * v; end if;
        if a = 16#90# and v = 15 then wait_for := 24; end if;
      end if;
    end if;
  end process;

  main : process
    procedure bus6502(a : natural; d : natural; wr : boolean) is begin
      cpu_addr <= std_logic_vector(to_unsigned(a, 8)); cpu_d <= std_logic_vector(to_unsigned(d, 8));
      cpu_wn <= '0' when wr else '1'; cpu_want <= '1';
      loop wait until rising_edge(clk); exit when cpu_req = '1'; end loop; cpu_want <= '0';
      wait until rising_edge(clk);
    end procedure;
    procedure poke(a, d : natural) is begin
      bus6502(a, d, true); for i in 1 to 30 loop wait until rising_edge(clk); end loop;
    end procedure;
    procedure peek(a : natural; v : out natural) is begin
      bus6502(a, 0, false); v := to_integer(unsigned(do)); for i in 1 to 30 loop wait until rising_edge(clk); end loop;
    end procedure;
    procedure ptr(a : natural) is begin poke(16#84#, a mod 256); poke(16#85#, a / 256); end procedure;
    file f, g : text; variable l : line; variable v, n, sig : natural; variable stop : time;
  begin
    wait for 1 us; reset_n <= '1'; wait for 1 us;
    poke(16#95#, 2); poke(16#90#, 0); poke(16#91#, 0); poke(16#93#, 16#F0#); ptr(0);
    file_open(f, IMAGE, read_mode);                         -- the first 2 KB, as cop_play() leaves them
    while not endfile(f) loop readline(f, l); read(l, v); poke(16#87#, v); end loop; file_close(f);
    for ch in 1 to 4 loop
      poke(16#88#, ch); poke(16#8B#, 1); poke(16#8C#, 0); poke(16#8D#, 172); poke(16#8E#, 1); poke(16#8F#, 0);
    end loop;
    poke(16#90#, 15);
    poke(16#9B#, LINES); poke(16#9C#, 0); poke(16#91#, 16#10#);
    poke(16#96#, ENTRY mod 256); poke(16#97#, ENTRY / 256); poke(16#9D#, 16#80#);
    for t in 0 to 3 loop
      poke(16#98#, t);
      loop peek(16#95#, v); exit when v / 64 mod 2 = 0; end loop;
    end loop;
    playing <= true; poke(16#95#, 1); stop := now + (TICKS * LINES - LINES / 2) * 114 * 32 * TCLK;
    file_open(g, ROWS, read_mode); n := 0;
    while now < stop loop
      if irq = '1' then
        peek(16#9A#, sig); poke(16#9A#, sig);
        assert sig = 1 or sig = 2 report "FAIL: signals " & integer'image(sig) severity failure;
        if sig = 1 then ptr(16#212#); else ptr(16#200#); end if;
        for i in 1 to 18 loop readline(g, l); read(l, v); poke(16#87#, v); end loop;
      else
        peek(16#92#, v); n := (n * 5 + 3) mod 23; for i in 0 to n loop wait until rising_edge(clk); end loop;
      end if;
    end loop;
    peek(16#99#, v);
    if v /= 0 then report "FAIL: a thread stopped with an error" severity error; errors <= 1; end if;
    wait for 1 us;
    report "starts " & integer'image(starts) & ", wrong " & integer'image(bad_starts + errors);
    done <= true; wait;
  end process;
end architecture;
