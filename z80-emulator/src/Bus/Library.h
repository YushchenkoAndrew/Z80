#pragma once

#include "src/Bus/Datasheet.h"
#include <string>
#include <unordered_map>

// Every datasheet there is, found by name: the name written in Lua  part("AND", "D5", "D7").
// Library::Initialize() registers them (Registry::Initialize calls it first, before the Schematic is created, because that loads in its constructor).
// A new datasheet = define it below and add it to Initialize().  Library::Z80 etc. can also be returned by a device's GetDatasheet().
class Library {
public:
  static void Initialize() {
    Add(Z80); Add(KR580VV55); Add(KR580VI53); Add(MC146818); Add(W27C512); Add(IMS1423);
    Add(HY62256A); Add(KM28C17); Add(SN74LS139); Add(K155ID4); Add(SN74HC244);
    Add(K155LA6); Add(K555IE2); Add(XTAL); Add(SR); Add(PS2RX); Add(RTC_SM);
    Add(AND); Add(NAND); Add(K155LL1); Add(NOR); Add(K155LN1); Add(SCN2661AC1N28);
    Add(SEGMENT); Add(K555IR23); Add(K155LI1); Add(K155LA3); Add(K555IE5);
    Add(SN74HC257);
  }

  static const Bus::Datasheet* Find(const std::string& name) {
    const auto it = sheets.find(name);
    return it == sheets.end() ? nullptr : it->second;
  }

private:
  inline static void Add(const Bus::Datasheet& d) { sheets.emplace(d.name, &d); }    // the first one wins if a name is used twice

private:
  inline static std::unordered_map<std::string, const Bus::Datasheet*> sheets;

public:
  inline static const Bus::Datasheet Z80 = Bus::Datasheet("Z80").LABEL("CPU")
    .L("</M1",    27).L("_").L("</MREQ", 19)  .L("</IORQ", 20) .L("</RD", 21)  .L("</WR", 22) .L("_")  .L("</RFSH", 28) .L("_")  .L("</HALT", 18)  .L("_") 
    .L("/WAIT>",  24).L("_").L("/INT>", 16)   .L("/NMI>",  17) .L("_").L("/RESET>", 26)       .L("_")
    .L("/BUSREQ>",25).L("</BUSACK", 23).L("_").L("/CLK>",  6)
    .R("A0>", 30)  .R("A1>", 31)  .R("A2>", 32)  .R("A3>", 33)  .R("A4>", 34)  .R("A5>", 35)  .R("A6>", 36)  .R("A7>", 37)
    .R("A8>", 38)  .R("A9>", 39)  .R("A10>", 40) .R("A11>", 1)  .R("A12>", 2)  .R("A13>", 3)  .R("A14>", 4)  .R("A15>", 5) .R("_")
    .R("<D0>", 14) .R("<D1>", 15) .R("<D2>", 12) .R("<D3>", 8) .R("<D4>", 7) .R("<D5>", 9) .R("<D6>", 10) .R("<D7>", 13);

  inline static const Bus::Datasheet SCN2661AC1N28 = Bus::Datasheet("SCN2661AC1N28").LABEL("EPCI").W(13)
    .L("<D0>",27) .L("<D1>",28)  .L("<D2>", 1) .L("<D3>", 2).L("<D4>", 5) .L("<D5>", 6) .L("<D6>", 7) .L("<D7>", 8).L("_")
    .L("A0>", 12) .L("A1>", 10)  .L("_")
    .L("/RD>",13) .L("/CS>",11)  .L("SR>",21)  .L("CLK>", 20)
    .R("<RxD", 3)  .R("/RxRDY>",14) .R("TxD>",29) .R("/TxRDY>", 15) .R("_")
    .R("<RxC>", 9) .R("<TxC>",25)   .R("/DTR>",24) .R("/RTS>",23) .R("</DSR",22) .R("</CTS",17) .R("</DCD",16);

  inline static const Bus::Datasheet KR580VV55 = Bus::Datasheet("KR580VV55").LABEL("PPI").W(13)
    .L("RES>",35) .L("_")
    .L("/RD>", 5) .L("/WR>", 36).L("_")
    .L("/CS>", 6) .L("_")
    .L("A0>",  8) .L("A1>", 9) .L("_")
    .L("<D0>", 34).L("<D1>", 33).L("<D2>", 32).L("<D3>", 31).L("<D4>", 30).L("<D5>", 29).L("<D6>", 28).L("<D7>", 27)  .L("_") .L("_") .L("_") .L("_")
    .R("<PA0>", 4).R("<PA1>", 3).R("<PA2>", 2).R("<PA3>", 1).R("<PA4>",40).R("<PA5>",39).R("<PA6>",38).R("<PA7>",37).R("_")
    .R("<PB0>",18).R("<PB1>",19).R("<PB2>",20).R("<PB3>",21).R("<PB4>",22).R("<PB5>",23).R("<PB6>",24).R("<PB7>",25).R("_")
    .R("<PC0>",14).R("<PC1>",15).R("<PC2>",16).R("<PC3>",17).R("<PC4>",13).R("<PC5>",12).R("<PC6>",11).R("<PC7>",10);

  inline static const Bus::Datasheet KR580VI53 = Bus::Datasheet("KR580VI53").LABEL("PIT").W(13)
    .L("<D0>", 8).L("<D1>", 7).L("<D2>", 6).L("<D3>", 5).L("<D4>", 4).L("<D5>", 3).L("<D6>", 2).L("<D7>", 1).L("_")
    .L("/RD>",22).L("/WR>",23).L("_")
    .L("A0>",19) .L("A1>",20) .L("_")
    .L("/CS>",21)
    .R("<CLK0", 9).R("<GATE0",11).R("OUT0>",10).R("_")
    .R("<CLK1",15).R("<GATE1",14).R("OUT1>",13).R("_")
    .R("<CLK2",18).R("<GATE2",16).R("OUT2>",17);

  inline static const Bus::Datasheet MC146818 = Bus::Datasheet("MC146818").LABEL("RLT").W(13)
    .L("OSC1>", 2).L("<OSC2", 3).L("_")
    .L("/CE>", 13).L("DS>",  17).L("RW>",  15).L("AS>",  14).L("_")
    .L("<AD0>", 4).L("<AD1>", 5).L("<AD2>", 6).L("<AD3>", 7).L("<AD4>", 8).L("<AD5>", 9).L("<AD6>",10).L("<AD7>",11)
    .R("CKOUT>",21).R("<CKFS", 20).R("_")
    .R("SQW>", 23).R("_")
    .R("/IRQ>",19).R("/STBY>",16).R("MOT>", 1).R("_")
    .R("</RESET",18).R("<PS", 22);

  inline static const Bus::Datasheet W27C512 = Bus::Datasheet("W27C512").LABEL("ROM").W(13)
    .L("A0>", 10) .L("A1>",  9) .L("A2>",   8).L("A3>", 7)  .L("A4>", 6)  .L("A5>",   5).L("A6>",   4) .L("A7>", 3)
    .L("A8>", 25) .L("A9>", 24) .L("A10>", 21).L("A11>", 23).L("A12>", 2) .L("A13>", 26).L("A14>", 27).L("A15>", 1).L("_")
    .R("<Q0>",11) .R("<Q1>",12) .R("<Q2>", 13).R("<Q3>", 15).R("<Q4>", 16).R("<Q5>", 17).R("<Q6>", 18).R("<Q7>", 19).R("_")
    .R("/CE>",20) .R("/OE>",22) .R("_").R("_").R("_").R("_").R("_").R("_");

  inline static const Bus::Datasheet IMS1423 = Bus::Datasheet("IMS1423").LABEL("RAM").W(13)
    .L("A0>") .L("A1>") .L("A2>") .L("A3>") .L("A4>") .L("A5>")
    .L("A6>") .L("A7>") .L("A8>") .L("A9>") .L("A10>").L("A11>").L("_")
    .R("<IO0>").R("<IO1>").R("<IO2>").R("<IO3>").R("_")
    .R("/E>")  .R("/W>")  .R("_")    .R("_")    .R("_")
    .R("_")    .R("_");

  inline static const Bus::Datasheet HY62256A = Bus::Datasheet("HY62256A").LABEL("RAM").W(13)
    .L("A0>") . L("A1>")  .L("A2>") . L("A3>")  .L("A4>")  .L("A5>")  .L("A6>")  .L("A7>")
    .L("A8>") . L("A9>")  .L("A10>"). L("A11>") .L("A12>") .L("A13>") .L("A14>") .L("_")
    .R("<IO1>").R("<IO2>").R("<IO3>").R("<IO4>").R("<IO5>").R("<IO6>").R("<IO7>").R("<IO8>")
    .R("/CS>"). R("/WE>") .R("/OE>") .R("_")    .R("_")    .R("_");

  inline static const Bus::Datasheet KM28C17 = Bus::Datasheet("KM28C17").LABEL("ROM").W(13)
    .L("A0>")  .L("A1>")  .L("A2>")  .L("A3>") .L("A4>") .L("A5>")
    .L("A6>")  .L("A7>")  .L("A8>")  .L("A9>") .L("A10>").L("_")
    .L("/CE>") .L("/WE>") .L("/OE>")
    .R("<IO0>").R("<IO1>").R("<IO2>").R("<IO3>").R("<IO4>").R("<IO5>").R("<IO6>").R("<IO7>")
    .R("RDY/BSY>");

  inline static const Bus::Datasheet SN74LS139 = Bus::Datasheet("74LS139").LABEL("DC")
    .L("/1G>") .L("1A>")  .L("1B>").L("_")
    .L("/2G>") .L("2A>")  .L("2B>")
    .R("/1Y0>").R("/1Y1>").R("/1Y2>").R("/1Y3>").R("_")
    .R("/2Y0>").R("/2Y1>").R("/2Y2>").R("/2Y3>");

  inline static const Bus::Datasheet K155ID4 = Bus::Datasheet("K155ID4").LABEL("DC")
    .L("A>",  13)  .L("B>",    3)
    .L("D>",   1)  .L("/E>",  15)  .L("_")
    .L("/S1>", 2)  .L("/S2>", 14)
    .R("/D0>", 9)  .R("/D1>", 10).R("/D2>", 11).R("/D3>", 12).R("_")
    .R("/E0>", 7)  .R("/E1>",  6).R("/E2>",  5).R("/E3>",  4);

  inline static const Bus::Datasheet K555IE2 = Bus::Datasheet("K555IE2").LABEL("CT")
    .L("A>",   14).L("B>",    1)
    .L("R0(1)>",2).L("R0(2)>",3)
    .L("R9(1)>",6).L("R9(2)>",7)
    .R("QA>",  12).R("QB>",   9)
    .R("QC>",   8).R("QD>",  11);

  inline static const Bus::Datasheet K555IE5 = Bus::Datasheet("K555IE5").LABEL("CT").H(7)
    .L("A>",   14).L("B>",    1)
    .L("_",     0).L("_",     0)
    .L("R9(1)>",2).L("R9(2)>",3)
    .R("QA>",  12).R("QB>",   9)
    .R("QC>",   8).R("QD>",  11);

  inline static const Bus::Datasheet K555IR23 = Bus::Datasheet("K555IR23").LABEL("RG").W(10)
    .L("/ER>",  1).L("C>",   11).L("_")
    .L("D0>",   3).L("D1>",   4).L("D2>",   7).L("D3>",   8)
    .L("D4>",  13).L("D5>",  14).L("D6>",  17).L("D7>",  18)
    .R("Q0>",   2).R("Q1>",   5).R("Q2>",   6).R("Q3>",   9)
    .R("Q4>",  12).R("Q5>",  15).R("Q6>",  16).R("Q7>",  19);

  inline static const Bus::Datasheet SN74HC244 = Bus::Datasheet("SN74HC244").LABEL("GT").W(10)
    .L("/1OE>").L("/2OE>").L("_")
    .L("1A1>", 2).L("1A2>", 4).L("1A3>", 6).L("1A4>", 8).L("2A1>", 11).L("2A2>", 13).L("2A3>", 15).L("2A4>", 17)
    .R("1Y1>",18).R("1Y2>",16).R("1Y3>",14).R("1Y4>",12).R("2Y1>", 9).R("2Y2>", 7).R("2Y3>", 5).R("2Y4>", 3);

  inline static const Bus::Datasheet SN74HC257 = Bus::Datasheet("SN74HC257").LABEL("MX").W(10)
    .L("/G>", 15).L("/A/B>", 1).L("_")
    .L("A0>",  2).L("D0>",   3)
    .L("A1>",  5).L("D1>",   6)
    .L("A2>", 11).L("D2>",  10)
    .L("A3>", 14).L("D3>",  13)
    .R("Q0>",  4).R("Q1>",  7).R("Q2>",  9).R("Q3>", 12);

  inline static const Bus::Datasheet K155LN1 = Bus::Datasheet("K155LN1").LABEL("   1").H(4).W(5)
    .L("A>").R("/Y>");

  inline static const Bus::Datasheet K155LL1 = Bus::Datasheet("K155LL1").LABEL("   1").H(4).W(5)
    .L("A>").L("_").L("B>").R("Y>");

  inline static const Bus::Datasheet K155LI1 = Bus::Datasheet("K155LI1").LABEL("   &").H(4).W(5)
    .L("A>").L("_").L("B>").R("Y>");

  inline static const Bus::Datasheet K155LA3 = Bus::Datasheet("K155LA3").LABEL("   &").H(4).W(5)
    .L("A>").L("_").L("B>").R("/Y>");

  inline static const Bus::Datasheet K155LA6 = Bus::Datasheet("K155LA6").LABEL("   &").H(5).W(5)
    .L("A>").L("B>").L("C>").L("D>").R("/Y>");

  inline static const Bus::Datasheet SEGMENT = Bus::Datasheet("SEGMENT").W(10)
    .L("E1>",5).L("_").L("_").L("E2>",10)
    .R("<A", 3).R("<B", 9)    .R("<C",  8).R("<D", 6).R("<E", 7).R("<F", 4).R("<G", 1);

  // ---------------------------------------------------------------- board-specific blocks
  inline static const Bus::Datasheet XTAL   = Bus::Datasheet("CLK")   .R("OUT>");
  inline static const Bus::Datasheet SR     = Bus::Datasheet("SR")    .L("/S>")   .L("/R>")  .R("Q>")       .R("/QN>");
  inline static const Bus::Datasheet PS2RX  = Bus::Datasheet("PS/2")  .L("PS2C>") .L("PS2D>").L("KEYBOARD>").R("INT_PS2>").R("DATA>");
  inline static const Bus::Datasheet RTC_SM = Bus::Datasheet("RTC_SM").L("MEM12>").L("RD>")  .L("WR>")      .L("CLK>")    .R("AS>")  .R("RLT_R>").R("RLT_W>").R("WAIT>");

  // ---------------------------------------------------------------- common logic
  inline static const Bus::Datasheet AND  = Bus::Datasheet("AND") .L("A>").L("B>").R("Y>");
  inline static const Bus::Datasheet NAND = Bus::Datasheet("NAND").L("A>").L("B>").R("/Y>");
  inline static const Bus::Datasheet NOR  = Bus::Datasheet("NOR") .L("A>").L("B>").R("/Y>");
};