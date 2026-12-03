--[[ ===========================================================================
  Z80 BOARD SCHEMATIC  -  wiring and placement for the emulator's schematic window
  ---------------------------------------------------------------------------
  Transcribed from the hand-drawn iPad schematic.  A "?" means I could not read
  that part of the drawing reliably - please check those against the paper.

  HOW IT WORKS
    * The little toolbox right below collects what is written in this file; SCHEMATIC.build() (called by C++ once the
      whole file and config.lua have run) turns it into the tables C++ reads. Nothing is checked here: C++ prints
      unknown part types, parts and pins, and pins that are in two nets, on stderr when it loads.
    * What a chip looks like and what pins it has comes from its datasheet (Bus::Datasheets, found by name).
    * part("AND", "D5", "D7")      WHICH chips are on the board: a datasheet name and the ids ("id=text" adds text to the title)
      at("D5", x, y)               WHERE a chip is (pixels)
      net("RD", { pins = {...}, routes = {...} })   WHAT IS CONNECTED: a net is its name + its pins + the routes drawn between them
      wire("RD", "D1.RD", "D2.OE", "D3.OE")         short form of net(): a route from the first pin to each of the others
                                                    (no name = automatic one; last argument { dx = 150 } = distance of the vertical leg)
      tags("D1", "RD WR A0..15 CS=IO2")             a net with a single pin (drawn as a stub with the name) on many pins of one chip;
                                                    "PIN=NET" renames, "A0..15" / "Q0..7=IE0..7" are ranges
      note(x, y, "text")           free text on the sheet
    * Pin names may be written with or without the datasheet marks: "D5.<A", "D5.A>" and "D5.A" are the same pin.
    * Net names are the signal names from the drawing (RD, IO8, INT7, CS1 ...).  The same names are
      used for live signals in C++:  schematic->Bind("INT7", ...).
    * Drag parts in the viewer, then paste the block printed by  Layout > Print moved parts  at the bottom
      of this file / into config.lua.  It overrides the at(...) positions.

  ADDRESS MAP (from the decoders below)
    memory   0000-3FFF ROM W27C512 (MEM0)      4000-5FFF SRAM IMS1423 (MEM10/MEM11)
             6000      RTC MC146818 (MEM12)    8000 SRAM HY62256A (MEM2)     C000 EEPROM KM28C17 (MEM3)
    ports    10 HEX   20-23 PPI (IO2)   30 UART (IO3)   40 KEYBOARD (IO4)   50 INT status / IE mask (IO5)
             80-83 PIT (IO8)

  STILL UNREAD ("?" in the drawing):  RTC ack path, INT1/INT0 sources, RTC wait-state machine details,
  PS/2 receiver gates, a few memory chip enables, polarity of INTx into the INT line gates.
=========================================================================== ]]

--==========================================================================
-- TOOLBOX
--==========================================================================

local parts, placed, notes, nets = {}, {}, {}, {}

local function part(kind, ...)                           -- part("AND", "D5", "D7=label")
  for _, token in ipairs({ ... }) do
    local id, label = token:match("^([^=]+)=?(.*)$")
    parts[#parts + 1] = { id = id, type = kind, label = label }
  end
end

local function at(id, x, y)   placed[id] = { x = x, y = y } end                        -- at("D1", 760, 60)
local function note(x, y, text) notes[#notes + 1] = { x = x, y = y, text = text } end -- note(x, y, "text")

local function net(name, spec)                           -- net("RD", { pins = { "D1.RD", "D2.OE" }, routes = { { from = "D1.RD", to = "D2.OE", dx = 150 } } })
  local n = nets[name] or { pins = {}, routes = {}, tagged = {} }   -- the same name again adds to the net
  nets[name] = n
  for _, p in ipairs(spec.pins or {})   do n.pins[#n.pins + 1] = p end
  for _, r in ipairs(spec.routes or {}) do n.routes[#n.routes + 1] = r end
  for _, p in ipairs(spec.tagged or {}) do n.tagged[#n.tagged + 1] = p end   -- pins that carry the name (see tags)
end

local auto = 0
local function expand(token)                             -- "A0..15" -> A0 ... A15, "D3" -> D3
  local base, lo, hi = token:match("^(.-)(%d+)%.%.(%d+)$")
  if not base then return { token } end
  local out = {}
  for i = tonumber(lo), tonumber(hi) do out[#out + 1] = base .. i end
  return out
end

local function isPin(s) return (s:gsub("%.%.%d+", "")):find(".", 1, true) ~= nil end   -- "D1.A0..15" is a pin range, "A0..15" is a net name

local function wire(...)
  local args = { ... }
  local opts = type(args[#args]) == "table" and table.remove(args) or {}
  local names                                            -- optional first argument: the net name ("A0..15" = one name per route)
  if args[1] and not args[1]:find("=", 1, true) and not isPin(args[1]) then names = expand(table.remove(args, 1)) end

  local k = 0
  local function connect(a, b)                           -- one route a -> b, in the named net or in a net of its own
    k = k + 1
    local name = names and (names[k] or names[1])
    if not name then repeat auto = auto + 1 until not nets["_" .. auto]; name = "_" .. auto end
    net(name, { pins = { a, b }, routes = { { from = a, to = b, dx = opts.dx } } })
  end

  local first                                            -- old form: the first pin to each of the others
  for _, arg in ipairs(args) do
    for token in arg:gmatch("%S+") do
      local l, r = token:match("^([^=]+)=(.+)$")
      if l then
        local from, to = expand(l), expand(r)
        for i = 1, math.max(#from, #to) do connect(from[i] or from[1], to[i] or to[1]) end
      elseif not first then first = token
      else connect(first, token) end
    end
  end
end

local function tags(chip, spec)                          -- tags("D7", "RES=RESET WR RD Q0..7=IE0..7")
  for token in spec:gmatch("%S+") do
    local pin, netname = token:match("^([^=]+)=(.+)$")
    local pins, names = expand(pin or token), expand(netname or pin or token)
    for i, p in ipairs(pins) do net(names[i] or names[1], { pins = { chip .. "." .. p }, tagged = { chip .. "." .. p } }) end
  end
end

--==========================================================================
-- 1. RESET + CLOCK
--==========================================================================
note(295, 180, "[32MHz]")
part("CLK", "X1"); at("X1", 245, 180); wire("_W1", "X1.OUT", "D12.A");

note(515, 150, "[16MHz]"); note(580, 231, "[4MHz]")
part("K555IE2", "D12"); at("D12",   420, 180); tags("D12", "QC=CLK R9(1)=GND R9(2)=GND"); wire("_W12_1", "D12.R0(1)=D12.R0(2) D12.R0(2)=D12.QD"); wire("D12.B=D12.QA");

note(1500,1740, "[500KHz]"); note(1775,1740, "[31KHz]")
part("K555IE2", "D27"); at("D27", 1400, 1700); tags("D27", "R9(1)=GND R9(2)=GND A=CLK QC=CLK/8");wire("_W27_1", "D27.R0(1)=D27.R0(2) D27.R0(2)=D27.QD"); wire("D27.B=D27.QA");
part("K555IE5", "D25"); at("D25", 1660, 1700); tags("D25", "R9(1)=GND R9(2)=GND");wire("D25.B=D25.QA"); wire("CLK/8", "D27.QC=D25.A");
part("K555IE5", "D24"); at("D24", 1920, 1700); tags("D24", "R9(1)=GND R9(2)=GND");wire("D24.B=D24.QA"); wire("D25.QC=D24.A");
part("K155LN1", "D20e");at("D20e",2070, 1728); wire("_W20e_1","D24.QC=D20e.A D24.QC=D23.ER D24.QC=SEG.E1");
part("SEGMENT", "SEG"); at("SEG", 2210, 1680); wire("_WSEG_1","SEG.E2=D20e.Y D20e.Y=D22.ER"); tags("SEG", "A B C D E F G")

part("K555IR23","D22"); at("D22", 2210, 1820); tags("D22", "D0..7 Q0=A Q1=B Q2=C Q3=D Q4=E Q5=F Q6=G")
part("K555IR23","D23"); at("D23", 2210, 2020); tags("D23", "D0..7 Q0=A Q1=B Q2=C Q3=D Q4=E Q5=F Q6=G")

part("K155LL1", "D21a");at("D21a",1920, 1820); tags("D21a","A=IO1 B=D7"); wire("_W21a", "D21a.Y=D22.C");
part("K155LL1", "D21b");at("D21b",1920, 2020); tags("D21b","A=IO1");      wire("_W21b", "D21b.Y=D23.C");
part("K155LN1", "D20d");at("D20d",1790, 2030); tags("D20d","A=D7");       wire("_W20d", "D20d.Y=D21b.B");

--==========================================================================
-- 2. CPU
--==========================================================================
note(760, 32, "^CPU")
part("Z80", "D1"); at("D1", 760, 60); tags("D1", "RESET CLK RD WR MREQ IORQ INT WAIT=Vcc BUSREQ=Vcc NMI=Vcc A0..15 D0..7")

--==========================================================================
-- 3. IO DECODE   D9 / D10 (K155ID4 as 3-to-8):  A4..A6 pick the 16-port block, A7 picks the half
--      ports 00-7F -> IO0..IO7        ports 80-FF -> IO8..IOF
--      enable (1G+2G) = OR(IORQ, A7)  for D9,   OR(IORQ, not A7)  for D10
--      outputs 0-3 are 2Y0..2Y3, outputs 4-7 are 1Y0..1Y3
--==========================================================================
note(190,380, "^IO DECODE")
note(270,720, "A4..A6 pick the IOn, A7 picks the chip")
part("K155LL1", "D16d"); at("D16d", 215, 484); tags("D16d", "A=IORQ B=A7"); wire("_W16d", "D16d.Y=D9.S2 D9.S1=D9.S2");
part("K155LL1", "D16c"); at("D16c", 215, 654); tags("D16c", "A=IORQ"); wire("_W16c", "D16c.Y=D10.S2 D10.S1=D10.S2");
part("K155LN1", "D20a"); at("D20a", 50,  668); tags("D20a", "A=A7"); wire("_W20a", "D20a.Y=D16c.B");

part("K155ID4", "D9");  at("D9",  400, 400); tags("D9",  "A=A4 B=A5 D=A6 D0=IO0 D1=IO1 D2=IO2  D3=IO3  E0=IO4  E1=IO5  E2=IO6  E3=IO7");  wire("A6", "D9.D=D9.E")
part("K155ID4", "D10"); at("D10", 400, 570); tags("D10", "A=A4 B=A5 D=A6 D0=IO8 D1=IO9 D2=IO10 D3=IO11 E0=IO12 E1=IO13 E2=IO14 E3=IO15"); wire("A6", "D10.D=D10.E")

--==========================================================================
-- 4. MEMORY DECODE   D11 (74LS139)
--      1 :  A15:A14 -> MEM0..MEM3   (enabled by MREQ)
--      2 :  A13:A12 -> MEM10..MEM13 (only inside MEM1 = 4000-7FFF)
--==========================================================================
note(1150, 32, "^ADDR=0000")
part("W27C512", "D2");    at("D2",    1150, 60); tags("D2", "A0..13 Q0..7=D0..7 OE=RD CE=MEM0 A14=AA0 A15=AA1"); 
part("74LS139", "D11");   at("D11",   1150,350); tags("D11", "1A=A14 1B=A15 1G=MREQ 1Y0=MEM0 1Y1=MEM1 1Y2=MEM2 1Y3=MEM3 2A=A12 2B=A13 2G=MEM1 2Y0=MEM10 2Y1=MEM11 2Y2=MEM12 2Y3=MEM13")

note(1450, 32, "^ADDR=4000")
part("IMS1423", "D5(1)"); at("D5(1)", 1450, 60); tags("D5(1)", "A0..11 IO0..3=D0..3 W=WR E=MEM10");
part("IMS1423", "D5(2)"); at("D5(2)", 1450,280); tags("D5(2)", "A0..11 IO0..3=D4..7 W=WR E=MEM10")

note(1750, 32, "^ADDR=5000")
part("IMS1423", "D12(1)");at("D12(1)",1750, 60); tags("D12(1)","A0..11 IO0..3=D0..3 W=WR E=MEM11");
part("IMS1423", "D12(2)");at("D12(2)",1750,280); tags("D12(2)","A0..11 IO0..3=D4..7 W=WR E=MEM11")

note(2050, 32, "^ADDR=8000")
part("HY62256A","D3");   at("D3",    2050, 60); tags("D3", "A0..11 IO1..8=D0..7 CS=MEM2 OE=RD WE=WR");

note(2050,318, "^ADDR=C000")
part("KM28C17", "D4");   at("D4",    2050, 350);tags("D4", "A0..10 IO0..7=D0..7 CE=MEM3 OE=RD WE=WR");

--==========================================================================
-- 5. PPI  D7 (KR580VV55A), port 20-23 = IO2.   Port C bits are the board's control lines:
--      C0 CS0 (PIT gate 0)   C1 CS1 (PIT gate 1+2)   C2 CSA   C3 CSW   C7 CSB
--      C4..C6 go through D14 (decoder) -> CE1..CE7   (C4 alone = LCD enable)
--==========================================================================
-- note(760, 32, "PPI  (port 0x20..0x23 = IO2)")

part("KR580VV55", "D7"); at("D7", 760, 480); tags("D7", "RES=RESET WR RD CS=IO2 A0 A1 D0..7 PA0..7=DA0..7 PB0..7=AA0..7 PC0=CS0 PC1=CS1 PC2=CSA PC3=CSW PC7=CSB")
part("K155ID4",   "D14");at("D14",1050,774); wire("_W14_1", "D14.D=D14.E D14.D=D7.PC6"); wire("D14.A=D7.PC4 D14.B=D7.PC5"); tags("D14", "S1=GND S2=GND D1=CE1 D2=CE2 D3=CE3 E0=CE4 E1=CE5 E2=CE6 E3=CE7");

--==========================================================================
-- 6. PIT  D54 (KR580VI53), port 80-83 = IO8.  All three CLK inputs = CLK8 (500 kHz).
--      GATE0 = CS0,  GATE1 and GATE2 BOTH = CS1  (one gate for both timers!)
--      OUT1 / OUT2 are the timer interrupt requests (CT_IRQ1 / CT_IRQ2)
--==========================================================================
note(1400, 670, "^PIT [IO8]")
note(1530, 700, "CT_IRQ0 goes to speaker")
part("KR580VI53", "D54=IO8"); at("D54", 1400,700); tags("D54", "CS=IO8 RD WR D0..7 A0 A1 CLK0=CLK/8 CLK1=CLK/8 CLK2=CLK/8 GATE0=CS0 GATE1=CS1 GATE2=CS1 OUT0=/CT_IRQ0 OUT1=/CT_IRQ1 OUT2=/CT_IRQ2")

--==========================================================================
-- 7. RTC  D42 (MC146818) at MEM12 = 6000, with a wait-state machine (only a sketch in the drawing)
--==========================================================================
-- note(1400,2560, "^ADDR=[6000]")
part("MC146818", "D42"); at("D42",1550,2800); tags("D42", "AD0..7 CE=MEM13 DS=/RLT_R AS PS RW=/RLT_W OSC1 RESET IRQ=IRLT CKFS=GND STBY=GND MOT=GND")
part("SN74HC257","D38"); at("D38",2000,2430); tags("D38","A0..3=A0..3 D0..3=D0..3 Q0..3=AD0..3")
part("SN74HC257","D39"); at("D39",2000,2630); tags("D39","A0..3=A4..7 D0..3=D4..7 Q0..3=AD4..7")
part("SN74HC244","D40"); at("D40",2000,2830); tags("D40","1A1=AD0 1A2=AD1 1A3=AD2 1A4=AD3 2A1=AD4 2A2=AD5 2A3=AD6 2A4=AD7 1Y1=D0 1Y2=D1 1Y3=D2 1Y4=D3 2Y1=D4 2Y2=D5 2Y3=D6 2Y4=D7"); wire("_W40", "D40.1OE=D40.2OE"); tags("D40", "2OE=RLT_R")

part("K555IE5", "D43");  at("D43", 1500,2260); wire("_W43",  "D46d.A=D43.QA D43.B=D43.QA D48c.A=D43.QA"); wire("_W43a", "D43.R9(1)=D43.R9(2)"); tags("D43", "R9(2)=/MEM13 B=QA")
part("K155LI1", "D46d"); at("D46d",1670,2270); wire("_W47d", "D46d.B=D43.QB D46d.B=D45b.A D43.QB=D50d.A");
part("K155LI1", "D45b"); at("D45b",1670,2350); tags("D45b", "B=/MEM13 Y=/WAIT")
part("K155LA3", "D48c"); at("D48c",1850,2250); wire("_W48c", "D48c.B=D46d.Y D44c.B=D48c.B")
part("K155LL1", "D45a"); at("D45a",2000,2200); wire("_W45a", "D45a.B=D48c.Y D44b.A=D48c.Y D46c.B=D48c.Y"); tags("D45a", "A=/WR Y=/RLT_W")
part("K155LL1", "D44b"); at("D44b",2000,2310); tags("D44b", "B=/RD Y=/RLT_R")
part("K155LL1", "D46c"); at("D46c",2200,2240); tags("D46c", "A=QA Y=AS")
part("K155LL1", "D44c"); at("D44c",1850,2170); wire("_W44c", "D44c.Y=D43.A"); tags("D44c", "A=CLK")
part("K155LN1", "D50d"); at("D50d",1670,2430); wire("_W50d", "D50d.Y=D38.A/B D50d.Y=D39.A/B")

part("K155LI1", "D46a"); at("D46a",1690,2620); wire("_W46a", "D38.G=D46a.Y D39.G=D46a.Y")
part("K155LL1", "D53d"); at("D53d",1570,2580); wire("_W53d", "D46a.A=D53d.Y"); tags("D53d", "A=/MEM13 B=/WR")
part("K155LL1", "D53a"); at("D53a",1570,2660); wire("_W53a", "D46a.B=D53a.Y"); tags("D53a", "A=/MEM13")
part("K155LN1", "D51c"); at("D51c",1420,2680); wire("_W51c", "D53a.B=D51c.Y"); tags("D51c", "A=/RLT_R")

--==========================================================================
-- 8. KEYBOARD   PS/2 receiver (one byte, interrupt INT_PS2)  +  IN 0x40 strobe
--==========================================================================
-- note(2000, 272, "KEYBOARD  (PS/2, set 2)")
-- part("PS/2", "PS2");  part("NOR", "KB=IN 0x40")
-- at("PS2", 2000, 300);  at("KB", 2000, 460)              -- KB: RD + IO4 -> KEYBOARD (also the INT7 ack)
-- tags("PS2", "PS2C PS2D KEYBOARD INT_PS2 DATA=D[7:0]")
-- tags("KB", "A=RD B=IO4 Y=KEYBOARD")
-- note(2000, 520, "? 74HC595 + counter + SR-edge logic")
-- note(2000, 532, "  (CNT=11) collapsed into this block")

--==========================================================================
-- 9. INTERRUPT LATCHES  (74LS00 SR latches, one row per interrupt)
--      R gate: the MASK (IEn) gates the request BEFORE the latch
--      S gate: ack clears the request.  CT1 and CT2 share the same ack: IO8 = any access to 0x80-0x8F
--==========================================================================
note(2500, 20, "INTERRUPT LATCHES (74LS00 SR latches).  IEn = mask bit, ack = strobe that clears the request")

part("K155LA3", "D33a"); at("D33a", 960,1080); wire("INT7", "D33a.A=D33b.Y"); tags("D33a", "Y=/INT7")
part("K155LA3", "D33b"); at("D33b", 960,1185); wire("/INT7", "D33b.A=D33a.Y"); tags("D33b", "Y=INT7")
part("K155LI1", "D49c"); at("D49c", 790,1094); wire("_W46c", "D49c.Y=D33a.B"); tags("D49c", "A=/RESET B=/KEYBOARD")
part("K155LA3", "D56d"); at("D56d", 790,1199); wire("_W56d", "D56d.Y=D33b.B"); tags("D56d", "A=IPS2 B=IE7")


part("K155LA3", "D33d"); at("D33d", 960,1305); wire("INT6", "D33d.B=D33c.Y"); tags("D33d", "Y=/INT6 A=/RxRST")
part("K155LA3", "D33c"); at("D33c", 960,1410); wire("/INT6", "D33c.B=D33d.Y"); tags("D33c", "Y=INT6")
part("K155LA3", "D56c"); at("D56c", 790,1396); wire("_W56c", "D56c.Y=D33c.A"); tags("D56c", "A=RxRDY B=IE6")

part("K155LA3", "D34a"); at("D34a", 960,1530); wire("INT5", "D34a.A=D34b.Y"); tags("D34a", "Y=/INT5 B=/TxRST")
part("K155LA3", "D34b"); at("D34b", 960,1635); wire("/INT5", "D34b.A=D34a.Y"); tags("D34b", "Y=INT5")
part("K155LA3", "D56b"); at("D56b", 790,1649); wire("_W56b", "D56b.Y=D34b.B"); tags("D56b", "A=TxRDY B=IE5")


part("K155LA3", "D34d"); at("D34d", 960,1755); wire("INT4", "D34d.B=D34c.Y"); tags("D34d", "Y=/INT4")
part("K155LA3", "D34c"); at("D34c", 960,1860); wire("/INT4", "D34c.B=D34d.Y"); tags("D34c", "Y=INT4")
part("K155LI1", "D49a"); at("D49a", 790,1741); wire("_W46a", "D49a.Y=D34d.A"); tags("D49a", "B=/RESET")
part("K155LA3", "D56a"); at("D56a", 790,1846); wire("_W56a", "D56a.Y=D34c.A"); tags("D56a", "B=IE4")
part("K155LL1", "D53c"); at("D53c", 650,1727); wire("_W53c", "D53c.Y=D49a.A"); tags("D53c", "B=/MEM13")
part("K155LI1", "D49b"); at("D49b", 510,1713); wire("_W46b", "D49b.Y=D53c.A"); tags("D49b", "A=/RLT_R B=/RLT_W")
part("K155LN1", "D50f"); at("D50f", 650,1832); wire("_W50f", "D50f.Y=D56a.A"); tags("D50f", "A=/IRLT")


part("K155LA3", "D35a"); at("D35a", 960,1980); wire("INT3", "D35a.A=D35b.Y"); tags("D35a", "Y=/INT3")
part("K155LA3", "D35b"); at("D35b", 960,2085); wire("/INT3", "D35b.A=D35a.Y"); tags("D35b", "Y=INT3")
part("K155LI1", "D47d"); at("D47d", 790,1994); wire("_W47d", "D47d.Y=D35a.B D47d.Y=D35d.A"); tags("D47d", "A=/RESET B=/IO8")
part("K155LA3", "D55d"); at("D55d", 790,2099); wire("_W55d", "D55d.Y=D35b.B"); tags("D55d", "B=IE3")
part("K155LN1", "D50c"); at("D50c", 650,2085); wire("_W50c", "D50c.Y=D55d.A"); tags("D50c", "A=/CT_IRQ1")

part("K155LA3", "D35d"); at("D35d", 960,2205); wire("INT2", "D35d.B=D35c.Y"); tags("D35d", "Y=/INT2")
part("K155LA3", "D35c"); at("D35c", 960,2310); wire("/INT2", "D35c.B=D35d.Y"); tags("D35c", "Y=INT2")
part("K155LA3", "D55c"); at("D55c", 790,2296); wire("_W55c", "D55c.Y=D35c.A"); tags("D55c", "B=IE2")
part("K155LN1", "D50e"); at("D50e", 650,2282); wire("_W50e", "D50e.Y=D55c.A"); tags("D50e", "A=/CT_IRQ2")

part("K155LA3", "D36a"); at("D36a", 960,2430); wire("INT1", "D36a.A=D36b.Y"); tags("D36a", "Y=/INT1 B=Vcc")
part("K155LA3", "D36b"); at("D36b", 960,2535); wire("/INT1", "D36b.A=D36a.Y"); tags("D36b", "Y=INT1")
part("K155LA3", "D55b"); at("D55b", 790,2549); wire("_W55b", "D55b.Y=D36b.B"); tags("D55b", "B=IE1")

part("K155LA3", "D36d"); at("D36d", 960,2655); wire("INT0", "D36d.B=D36c.Y"); tags("D36d", "Y=/INT0 A=Vcc")
part("K155LA3", "D36c"); at("D36c", 960,2760); wire("/INT0", "D36c.B=D36d.Y"); tags("D36c", "Y=INT0")
part("K155LA3", "D55a"); at("D55a", 790,2746); wire("_W55a", "D55a.Y=D36c.A"); tags("D55a", "B=IE0")

--==========================================================================
-- 10. IE register D30 (OUT 0x50)  -  the interrupt MASK bits IE0..IE7
--==========================================================================
-- note(2500, 700, "IE REGISTER  (OUT 0x50)")
part("K555IR23", "D30"); at("D30", 400,1020); tags("D30", "ER=GND D0..7 Q0..7=IE0..7")
part("K155LL1",  "D53b");at("D53b",260,1020); wire("_W53b","D53b.Y=D30.C"); tags("D53b", "A=/WR B=/IO5")

part("K155LI1", "D28a"); at("D28a",500, 820); tags("D28a", "Y=/TxRST")
part("K155LI1", "D28d"); at("D28d",500, 924); wire("/RESET", "D28a.B=D28d.B"); tags("D28d", "B=/RESET Y=/RxRST")
part("K155LL1", "D19d"); at("D19d",300, 806); wire("_W19d", "D19d.Y=D28a.A"); tags("D19d", "A=/RD")
part("K155LL1", "D19c"); at("D19c",300, 910); wire("_W19c", "D19c.Y=D28d.A"); tags("D19c", "B=/WR")
part("K155LL1", "D19b"); at("D19b",164, 860); wire("_W19b", "D19c.A=D19d.B D19c.A=D19b.Y"); tags("D19b", "B=/IO3")
part("K155LL1", "D19a"); at("D19a", 40, 841); wire("_W19a", "D19a.Y=D19b.A"); tags("D19a", "A=A0 B=A1")
-- part("K155LI1", "D46b"); at("D46b", 460,1713); wire("_W46b", "D46b.Y=D53c.A"); tags("D46b", "A=/RLT_R B=/RLT_W")

--==========================================================================
-- 11. INT LINE (to the CPU) and INT STATUS (IN 0x50)
--      The latch outputs INT7..INT0 are NOT gated by the mask here:
--      D37 (two NAND4) -> OR -> NOT -> INT       and       D31 (74HC244) puts INT7..INT0 on the data bus
--==========================================================================
-- note(1250,1100, "INT LINE  (D37 2xNAND4 -> OR -> NOT)")
part("K155LA6", "D37a"); at("D37a",1400,1100); tags("D37a", "A=INT7 B=INT6 C=INT5 D=INT4")
part("K155LA6", "D37b"); at("D37b",1410,1204); tags("D37b", "A=INT3 B=INT2 C=INT1 D=INT0")
part("K155LL1", "D44a"); at("D44a",1570,1121); wire("_W44a", "D44a.A=D37a.Y D44a.B=D37b.Y")
part("K155LN1", "D51f"); at("D51f",1700,1121); wire("_W51f", "D51f.A=D44a.Y"); tags("D51f", "Y=INT")

part("K155LL1", "D44d"); at("D44d",1430,1350); wire("_W44d", "D44d.Y=D31.1OE D44d.Y=D31.2OE"); tags("D44d", "A=/RD B=/IO5")
part("SN74HC244","D31"); at("D31", 1550,1350); tags("D31", "1A1=INT7 1A2=INT6 1A3=INT5 1A4=INT4 2A1=INT3 2A2=INT2 2A3=INT1 2A4=INT0 1Y1=D7 1Y2=D6 1Y3=D5 1Y4=D4 2Y1=D3 2Y2=D2 2Y3=D1 2Y4=D0")

--==========================================================================
-- 12. UART interface over USB
--==========================================================================
note(1720, 930, "4.9152MHz")
part("CLK", "X2");            at("X2",  1670,910); wire("_W2", "X2.OUT=D8.CLK");
part("SCN2661AC1N28", "D8");  at("D8",  1850,700); tags("D8", "A0..1 D0..7 RD CS=IO3 SR=RESET RxD TxD DTR RTS DSR CTS DCD");
part("K155LN1",       "D20b");at("D20b",2080,728); tags("D20b", "Y=/RxRDY"); wire("_W20b", "D20b.A=D8.RxRDY");
part("K155LN1",       "D20f");at("D20f",2080, 812); tags("D20f", "Y=/TxRDY"); wire("_W20f", "D20f.A=D8.TxRDY");

-- the tables C++ reads (see Schematic.h):
--   SCHEMATIC.parts = { { id, type, title, x, y, bx, by } }   x,y = where the chip is now, bx,by = where this file put it (both nil: not placed)
--   SCHEMATIC.nets  = { RD = { pins = { "D1.RD", ... }, routes = { { from = "D1.RD", to = "D2.OE", dx = 150 }, ... } } }
--   SCHEMATIC.notes = { { x, y, text } }
-- positions: SCHEMATIC_LAYOUT (pasted from Layout > Print moved parts) over at(). A chip with no position at all has no x, y: C++ parks it
-- in a column to the right (it knows the sizes), and a chip that is only in SCHEMATIC_LAYOUT has x, y but no bx, by.
SCHEMATIC = { parts = {}, nets = nets, notes = notes }

for _, p in ipairs(parts) do
  local now = placed[p.id]
  SCHEMATIC.parts[#SCHEMATIC.parts + 1] = {
    id = p.id, type = p.type, title = p.id .. " " .. p.type .. (p.label ~= "" and " " .. p.label or ""),
    x = now and now.x, y = now and now.y, bx = b and b.x, by = b and b.y,
  }
end