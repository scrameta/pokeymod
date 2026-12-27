-- GHDL testbench: the MOD loader's copper program on the core's own copper, sample engine, sample RAM
-- and POKEY with the SIO FIFO, wired as in pokeymax.vhd. Run with tests/fifo/run_vhdl.sh.
-- Two sectors come in over the serial line at divisor 0 while thread 1 turns the sector before into
-- ADPCM. It checks the received bytes, the nibbles and the signals, and reports the times.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.textio.all;

entity tb_modload is
  generic (PROG, SECTOR, EXPECT : string; ORG, BUF0, BUF1, RX, CVINIT, CV : natural; BIT_CLOCKS : natural := 448);
end entity;

architecture sim of tb_modload is
  constant TCLK : time := 17.438 ns;
  signal clk, reset_n, en179 : std_logic := '0';
  signal cpu_want, cpu_req, cpu_after, cpu_wn, sam_re : std_logic := '0';
  signal cpu_addr, cpu_d : std_logic_vector(7 downto 0) := (others => '0');
  signal cop_req, cop_we, cycle, request, wn : std_logic;
  signal cop_addr, cop_do, addr, wd, do, sam_do, pok_do : std_logic_vector(7 downto 0);
  signal sam_we, pok_we, pop, pop_reg, scan, ext_we : std_logic := '0';
  signal ext_addr : std_logic_vector(2 downto 0) := "111";
  signal ra : std_logic_vector(15 downto 0);
  signal rwe, rbusy, sio, half179 : std_logic := '1';
  signal rq, rd : std_logic_vector(7 downto 0);
  signal go, sent, done : boolean := false;
  type bytes is array (natural range <>) of natural;
  signal sec : bytes(0 to 255);
begin
  clk <= not clk after TCLK / 2 when not done else '0';
  process (clk) variable n : natural := 0; begin
    if rising_edge(clk) then
      n := (n + 1) mod 32; en179 <= '0'; half179 <= '0';
      if n = 0 then en179 <= '1'; end if;
      if n mod 16 = 0 then half179 <= '1'; end if;
      cpu_after <= cpu_req; pop_reg <= pop;
    end if;
  end process;

  -- as CPU_WAIT in pokeymax.vhd: no access to the sample RAM while it finishes a write
  cpu_req <= cpu_want and not rbusy when cpu_addr(7 downto 1) = "1000011" else cpu_want;
  cycle <= cop_req and not cpu_req and not cpu_after;
  request <= cpu_req or cycle;
  addr <= cpu_addr when (cpu_req or cpu_after) = '1' else cop_addr;
  wd <= cpu_d when (cpu_req or cpu_after) = '1' else cop_do;
  wn <= cpu_wn when (cpu_req or cpu_after) = '1' else not cop_we;
  sam_we <= request and not wn when addr(7 downto 5) = "100" else '0';
  sam_re <= cpu_req and wn when addr(7 downto 5) = "100" else '0';
  pok_we <= request and not wn when addr(7 downto 4) = "0000" else '0';
  pop <= request and wn when addr = x"0D" else '0';
  do <= pok_do when addr(7 downto 4) = "0000" else sam_do;

  s : entity work.sample_top generic map (enable_record => 0, enable_copper => 1)
    port map (CLK => clk, RESET_N => reset_n, ENABLE => half179, ENABLE_SCANLINE => scan, REQUEST => request,
      WRITE_ENABLE => sam_we, READ_ENABLE => sam_re, ADDR => addr(4 downto 0), DI => wd, DO => sam_do, AUDIO0 => open, AUDIO1 => open,
      IRQ => open, AUDIO_IN0 => (others => '0'), AUDIO_IN1 => (others => '0'), AUDIO_IN2 => (others => '0'),
      AUDIO_IN3 => (others => '0'), RAM_ADDR => ra, RAM_WRITE_ENABLE => rwe, RAM_DATA => rq, RAM_BUSY => rbusy,
      RAM_WRITE_DATA => rd, INTBUS_REQUEST => cop_req, INTBUS_ACK => cycle, INTBUS_ADDR => cop_addr,
      INTBUS_WRITE_ENABLE => cop_we, INTBUS_DI => do, INTBUS_WRITE_DATA => cop_do, ADPCM_STEP_ADDR => open,
      ADPCM_STEP_REQUEST => open, ADPCM_STEP_READY => '1', ADPCM_STEP_VALUE => (others => '0'));
  r : entity work.m9k_grouped port map (clk, reset_n, rd, ra, rwe, rq, rbusy);
  p : entity work.pokey generic map (CUSTOM_KEYBOARD_SCAN => 2, SIO_FIFO_DEPTH_LOG2 => 10)
    port map (CLK => clk, ENABLE_179 => en179, ADDR => addr(3 downto 0), DATA_IN => wd, WR_EN => pok_we,
      RESET_N => reset_n, ENABLE_SCANLINE => scan, keyboard_scan_enable => '0', keyboard_scan => open,
      keyboard_scan_update => open, keyboard_response => "11", POT_IN => (others => '0'), SIO_IN1 => sio,
      DATA_OUT => pok_do, CHANNEL_0_OUT => open, CHANNEL_1_OUT => open, CHANNEL_2_OUT => open,
      CHANNEL_3_OUT => open, IRQ_N_OUT => open, SIO_OUT1 => open, SIO_OUT2 => open, SIO_OUT3 => open,
      SIO_CLOCKIN_IN => '1', SIO_CLOCKIN_OUT => open, SIO_CLOCKIN_OE => open, SIO_CLOCKOUT => open,
      POT_RESET => open, SERIN_POP => pop_reg, SIO_EXT_WE => ext_we, SIO_EXT_ADDR => ext_addr, SIO_EXT_DO => open);

  drive : process
    procedure send(b : natural) is
      variable f : std_logic_vector(9 downto 0) := '1' & std_logic_vector(to_unsigned(b, 8)) & '0';
    begin
      for i in 0 to 9 loop
        sio <= f(i); for c in 1 to BIT_CLOCKS loop wait until rising_edge(clk); end loop;
      end loop;
    end procedure;
    variable sum : natural := 0;
  begin
    wait until go; send(16#20#); send(16#41#); wait for 300 us; send(16#43#);
    for i in 0 to 255 loop
      send(sec(i)); sum := sum + sec(i); if sum > 255 then sum := sum - 255; end if;
    end loop;
    send(sum); sent <= true; wait until not go; sent <= false;
  end process;

  main : process
    procedure bus6502(a : natural; d : natural; wr : boolean) is begin
      cpu_addr <= std_logic_vector(to_unsigned(a, 8)); cpu_d <= std_logic_vector(to_unsigned(d, 8));
      cpu_wn <= '0' when wr else '1'; cpu_want <= '1';
      wait until rising_edge(clk) and cpu_req = '1'; cpu_want <= '0';
      wait until rising_edge(clk);
    end procedure;
    -- (closer together than a 6502's, to keep the simulation short)
    procedure poke(a, d : natural) is begin
      bus6502(a, d, true); for i in 1 to 14 loop wait until rising_edge(clk); end loop;
    end procedure;
    procedure peek(a : natural; v : out natural) is begin
      bus6502(a, 0, false); v := to_integer(unsigned(do)); for i in 1 to 14 loop wait until rising_edge(clk); end loop;
    end procedure;
    procedure ext(a, d : natural) is begin
      cpu_addr <= x"80"; wait until rising_edge(clk); cpu_d <= std_logic_vector(to_unsigned(d, 8)); cpu_wn <= '0';
      ext_addr <= std_logic_vector(to_unsigned(a, 3)); cpu_want <= '1'; cpu_addr <= x"81"; ext_we <= '1';
      wait until rising_edge(clk); ext_we <= '0'; cpu_want <= '0'; ext_addr <= "111"; wait for 1 us;
    end procedure;
    procedure ptr(a : natural) is begin poke(16#84#, a mod 256); poke(16#85#, a / 256); end procedure;
    procedure start(t, entry : natural; par : bytes) is variable v : natural; begin
      loop peek(16#95#, v); exit when v / 64 mod 2 = 0; end loop;
      poke(16#96#, entry mod 256); poke(16#97#, entry / 256); poke(16#9D#, 0);
      for i in par'range loop poke(16#9E#, par(i)); end loop;
      poke(16#98#, t);
    end procedure;
    procedure wait_sig(m : natural; variable t : out time) is variable v : natural; variable t0 : time := now; begin
      loop peek(16#9A#, v); exit when v / m mod 2 = 1; assert now - t0 < 60 ms report "FAIL: no signal" severity failure; end loop;
      t := now - t0; poke(16#9A#, m);
    end procedure;
    file f : text; variable l : line; variable v, n, reads : natural; variable t, t0 : time;
    constant DEST : natural := 16#E07D#;        -- RAM pages that take 8 clocks to write, too
    variable bad : natural := 0;
    procedure upload(name : string; a : natural) is begin
      ptr(a); file_open(f, name, read_mode);
      while not endfile(f) loop readline(f, l); read(l, v); poke(16#87#, v); end loop; file_close(f);
    end procedure;
    procedure compare(name : string; a : natural; what : string) is variable x : natural; variable e : natural := 0; begin
      n := 0; file_open(f, name, read_mode);
      while not endfile(f) loop
        readline(f, l); read(l, x); ptr(a + n); peek(16#86#, v);
        if v /= x then e := e + 1; end if; n := n + 1;
      end loop; file_close(f);
      if e > 0 then report "FAIL: " & what & ", " & integer'image(e) & " bytes differ" severity error; bad := bad + e;
      else report what & ": " & integer'image(n) & " bytes right"; end if;
    end procedure;
  begin
    wait for 1 us; reset_n <= '1'; wait for 1 us;
    n := 0; file_open(f, SECTOR, read_mode);
    while not endfile(f) loop readline(f, l); read(l, v); sec(n) <= v; n := n + 1; end loop; file_close(f);
    poke(16#0F#, 3); poke(16#04#, 0); poke(16#06#, 0); poke(16#08#, 16#28#); poke(16#0F#, 16#13#);
    ext(2, 8); ext(0, 16#BF#); ext(0, 0);
    poke(16#95#, 3); upload(PROG, ORG); upload(SECTOR, BUF0);
    poke(16#9B#, 1); poke(16#9C#, 0); poke(16#95#, 9); poke(16#9A#, 255);     -- 1 ms ticks
    start(1, CVINIT, (0 => 1)); wait_sig(8, t);
    -- a try that gets no answer, with the command frame as src/fifo_sio.c sends it, and then another
    for try in 1 to 3 loop
      poke(16#0F#, 16#23#);
      for i in 0 to 4 loop
        poke(16#0E#, 0); poke(16#0E#, 16#10#); poke(16#0D#, 16#31# + 17 * i);
        loop peek(16#0E#, v); exit when v / 16 mod 2 = 0; end loop;
      end loop;
      loop peek(16#0E#, v); exit when v / 8 mod 2 = 0; end loop;
      peek(16#0B#, v); if v /= 0 then report "bytes in the FIFO after sending: " & integer'image(v); end if;
      poke(16#0F#, 16#13#); wait for 100 us;
      peek(16#0B#, v); if v /= 0 then report "bytes in the FIFO after the switch: " & integer'image(v); end if;
      ext(0, 0); poke(16#9A#, 7);
      start(0, RX, (BUF1 mod 256, BUF1 / 256, 16, 0, 3));
      exit when try = 3;
      wait for 700 us;
      peek(16#9A#, v); if v /= 0 then report "FAIL: a signal without an answer, " & integer'image(v) severity error; bad := bad + 1; end if;
      poke(16#99#, 1); wait for 100 us;
    end loop;
    go <= true; t0 := now;
    start(1, CV, (BUF0 mod 256, BUF0 / 256, 0, DEST mod 256, DEST / 256));
    wait_sig(8, t); report "ADPCM of 256 samples while a sector arrives: " & integer'image((now - t0) / 1 us) & " us";
    -- the 6502 copies the other buffer meanwhile (src/ram_to_bank.s), with different times between its reads
    n := 0; reads := 0;
    while not sent loop
      ptr(BUF0);
      for i in 0 to 255 loop
        peek(16#87#, v); reads := reads + 1; if v /= sec(i) then n := n + 1; end if;
        for k in 1 to (reads + reads / 256) mod 7 loop wait until rising_edge(clk); end loop;
      end loop;
    end loop;
    t0 := now;
    if n > 0 then report "FAIL: " & integer'image(n) & " wrong reads of RAMDATAINC" severity error; bad := bad + 1;
    else report "RAMDATAINC: " & integer'image(reads) & " reads right while a sector arrives"; end if;
    wait_sig(1, t); report "the sector is ready " & integer'image((now - t0) / 1 us) & " us after its last bit";
    peek(16#9A#, v); if v /= 4 then report "FAIL: signals " & integer'image(v) severity error; bad := bad + 1; end if;
    peek(16#99#, v); if v /= 0 then report "FAIL: a thread stopped with an error" severity error; bad := bad + 1; end if;
    wait_sig(16, t); report "the gap of 3 ticks is over " & integer'image((now - t0) / 1 us) & " us after its last bit";
    if now - t0 < 2 ms or now - t0 > 3200 us then report "FAIL: the gap" severity error; bad := bad + 1; end if;
    compare(EXPECT, DEST, "ADPCM");
    compare(SECTOR, BUF1, "sector");
    if bad = 0 then report "ALL PASSED"; end if;
    done <= true; wait;
  end process;
end architecture;
