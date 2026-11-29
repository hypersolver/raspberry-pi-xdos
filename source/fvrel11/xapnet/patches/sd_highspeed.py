"""XDOS 0154 (O1 SD speed): enable Circle's SD high speed (CMD6 SDR25, 50 MHz) like Linux
and record what happened for UART SDBENCH:
  xdos_sd_hs: 0 not tried, 1 card lacks high speed, 2 switch command failed, 3 switched
  xdos_sd_clock: last SD clock in Hz set on the SDHOST controller (after the divider)
usage: sd_highspeed.py emmc.cpp sdhost.cpp"""
import sys
emmc, sdhost = sys.argv[1], sys.argv[2]
s = open(emmc, encoding="latin-1").read()
def rep(old, new):
    global s
    assert s.count(old) == 1, old[:60]
    s = s.replace(old, new)
rep("//#define SD_HIGH_SPEED\n", "#define SD_HIGH_SPEED\t// XDOS 0154 (O1 SD speed)\nextern \"C\" { volatile unsigned xdos_sd_hs, xdos_sd_clock; }\n")
rep("\t\t\t\tm_card_supports_hs = (cmd6_resp[13] >> 1) & 0x1;\n",
    "\t\t\t\tm_card_supports_hs = (cmd6_resp[13] >> 1) & 0x1;\n\t\t\t\txdos_sd_hs = m_card_supports_hs ? 2 : 1;\t// XDOS 0154\n")
rep("\t\t\t\t\t\tm_Host.SetClock (SD_CLOCK_HIGH);\n",
    "\t\t\t\t\t\tm_Host.SetClock (SD_CLOCK_HIGH);\n\t\t\t\t\t\txdos_sd_hs = 3;\t// XDOS 0154\n")
# 0156 timing for SDBENCH: time in EnsureDataMode (CMD13 before every transfer) and in
# DoDataCommand (command + data + stop), per read and write.
rep("int CEMMCDevice::DoRead (u8 *buf, size_t buf_size, u32 block_no)\n{\n\t// Check the status of the card\n\tif (EnsureDataMode () != 0)\n\t{\n\t\treturn -1;\n\t}\n",
    "extern \"C\" { volatile unsigned xdos_sd_rd_n, xdos_sd_rd_ens_us, xdos_sd_rd_cmd_us, xdos_sd_wr_n, xdos_sd_wr_ens_us, xdos_sd_wr_cmd_us; }\t// XDOS 0156\n"
    "int CEMMCDevice::DoRead (u8 *buf, size_t buf_size, u32 block_no)\n{\n\tunsigned xdos_t0 = CTimer::GetClockTicks ();\n\t// Check the status of the card\n\tif (EnsureDataMode () != 0)\n\t{\n\t\treturn -1;\n\t}\n\tunsigned xdos_t1 = CTimer::GetClockTicks ();\n\txdos_sd_rd_ens_us += xdos_t1 - xdos_t0;\n\txdos_sd_rd_n++;\n")
rep("\tif (DoDataCommand (0, buf, buf_size, block_no) < 0)\n\t{\n\t\treturn -1;\n\t}\n",
    "\tif (DoDataCommand (0, buf, buf_size, block_no) < 0)\n\t{\n\t\treturn -1;\n\t}\n\txdos_sd_rd_cmd_us += CTimer::GetClockTicks () - xdos_t1;\n")
rep("int CEMMCDevice::DoWrite (u8 *buf, size_t buf_size, u32 block_no)\n{\n\t// Check the status of the card\n\tif (EnsureDataMode() != 0)\n\t{\n\t\treturn -1;\n\t}\n",
    "int CEMMCDevice::DoWrite (u8 *buf, size_t buf_size, u32 block_no)\n{\n\tunsigned xdos_t0 = CTimer::GetClockTicks ();\n\t// Check the status of the card\n\tif (EnsureDataMode() != 0)\n\t{\n\t\treturn -1;\n\t}\n\tunsigned xdos_t1 = CTimer::GetClockTicks ();\n\txdos_sd_wr_ens_us += xdos_t1 - xdos_t0;\n\txdos_sd_wr_n++;\n")
rep("\tif (DoDataCommand (1, buf, buf_size, block_no) < 0)\n\t{\n\t\treturn -1;\n\t}\n",
    "\tif (DoDataCommand (1, buf, buf_size, block_no) < 0)\n\t{\n\t\treturn -1;\n\t}\n\txdos_sd_wr_cmd_us += CTimer::GetClockTicks () - xdos_t1;\n")
open(emmc, "w", encoding="latin-1").write(s)
t = open(sdhost, encoding="latin-1").read()
old = "\t\tclock = host->max_clk / (div + 2);\n"
assert t.count(old) == 1
t = t.replace(old, old + "\t\t{ extern volatile unsigned xdos_sd_clock; xdos_sd_clock = clock; }\t// XDOS 0154\n")
t = t.replace("#include <circle/", "extern \"C\" { extern volatile unsigned xdos_sd_clock; }\n#include <circle/", 1) if "extern volatile unsigned xdos_sd_clock" not in t.split("set_clock")[0] else t
open(sdhost, "w", encoding="latin-1").write(t)
print("sd: high speed enabled (XDOS 0154)")
