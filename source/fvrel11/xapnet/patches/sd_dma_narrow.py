# 0143 (SD_DMA_ISSUE_ZH.md): SD DMA writes read memory 32 bits at a time.
# Circle's CDMAChannel::SetupIOWrite() sets TI_SRC_WIDTH (128-bit source reads); the SDHOST
# data FIFO is 32 bits wide and paced by DREQ 13.  Linux's bcm2835 sdhost driver uses a
# 4-byte bus width for both directions.  Suspected cause of corrupted files and bus freezes
# with SD DMA on (0135); test with SDDMA ON.
# SD DMA 寫入改用 32-bit 來源寬度（和 Linux 一樣），疑為寫壞檔案與當機的原因。
import sys
h, c = sys.argv[1], sys.argv[2]
s = open(h, encoding='latin-1').read()
a = "private:\n\tvoid InterruptHandler (void);\n\tstatic void InterruptStub (void *pParam);\n"
if s.count(a) != 1:
    sys.exit("dmachannel.h: private section not found")
s = s.replace(a, "\t/// XDOS 0143: 32-bit source reads for the transfer set up last (SDHOST FIFO)\n"
                 "\tvoid XdosNarrowSource (void) { m_pControlBlock[0]->nTransferInformation &= ~TI_SRC_WIDTH; }\n\n" + a)
open(h, 'w', encoding='latin-1').write(s)
s = open(c, encoding='latin-1').read()
a = "m_pXdosDMA->SetupIOWrite (ARM_SDHOST_BASE + SDDATA, pDma, nLen, XDOS_DREQ_SDHOST);\n"
if s.count(a) != 1:
    sys.exit("sdhost.cpp: SetupIOWrite not found (sdhost_dma.py first)")
s = s.replace(a, a + "\t\t\t\tm_pXdosDMA->XdosNarrowSource ();\t// 0143\n")
open(c, 'w', encoding='latin-1').write(s)
print("sdhost: DMA writes with 32-bit source width (0143)")
