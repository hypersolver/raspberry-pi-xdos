# 0144: random first ephemeral port at boot (fixes intermittent "FETCH fail=connect").
# Circle started every boot at local port 60000 and counted up.  The PC side closes the HTTP
# connection first and keeps (PC:port, Pi:60000+n) in TIME_WAIT for 2-4 minutes, so the
# first connections after a reboot reused a port pair the PC still held and the SYN was
# refused: "first FETCH after boot fails".  Start at a hardware-random port in the range.
# 開機時用硬體亂數決定第一個本地 port，避免重開後撞到 PC 端 TIME_WAIT 的連線。
import sys
p = sys.argv[1]
s = open(p, encoding='latin-1').read()
a = "#include <assert.h>\n"
if s.count(a) < 1:
    sys.exit("transportlayer.cpp: include not found")
s = s.replace(a, "#include <circle/bcmrandom.h>\n" + a, 1)
a = "\tassert (m_pNetConfig != 0);\n\tassert (m_pNetworkLayer != 0);\n}\n"
if s.count(a) < 1:
    sys.exit("transportlayer.cpp: constructor body not found")
s = s.replace(a, "\tassert (m_pNetConfig != 0);\n\tassert (m_pNetworkLayer != 0);\n\n"
                 "\tCBcmRandomNumberGenerator Random;\t// XDOS 0144: no fixed first port after a reboot\n"
                 "\tm_nOwnPort = OWN_PORT_MIN + Random.GetNumber () % (OWN_PORT_MAX - OWN_PORT_MIN + 1);\n}\n", 1)
open(p, 'w', encoding='latin-1').write(s)
print("net: random first ephemeral port (0144)")
