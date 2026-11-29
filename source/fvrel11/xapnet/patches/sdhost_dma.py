# 0132 (user 03:48 "可以0資料搬移DMA"): SD card data by DMA. Circle's SDHOST driver moved
# every word through the FIFO register with the CPU (PIO, in the interrupt handler). Like
# Linux drivers/mmc/host/bcm2835.c: multi-block transfers use a DMA channel paced by DREQ 13
# (SDHOST); reads leave the last 3 words to the CPU (the FIFO DREQ is not handled for the
# tail of multi-block reads); the DMA completion interrupt finishes the data phase.
# Buffers that are not cache-line aligned go through an aligned bounce buffer.
# 0135: a DMA *lite* channel (transfers up to 64 KiB; larger requests use PIO): taking a normal
# channel left none for the WLAN driver and Wi-Fi could not send.
# Off at boot; "@XDOS SDDMA ON" switches it on until the next reset (xdos_sd_dma).
# SD 卡資料改用 DMA 搬移（多區塊），開機預設關閉，UART SDDMA ON 開啟。
import sys
h, c = sys.argv[1], sys.argv[2]
s = open(h, encoding='latin-1').read()
def rep(a, b, where):
    global s
    if s.count(a) != 1:
        sys.exit("%s: not found: %r" % (where, a[:60]))
    s = s.replace(a, b)
rep("#include <circle/types.h>", "#include <circle/types.h>\n#include <circle/dmachannel.h>", "sdhost.h")
rep("\tvoid set_ios (mmc_host *mmc, mmc_ios *ios);",
    "\tvoid set_ios (mmc_host *mmc, mmc_ios *ios);\n\n"
    "\t// XDOS 0132 data by DMA\n"
    "\tstatic void XdosDmaComplete (unsigned nChannel, unsigned nBuffer, boolean bStatus, void *pParam);\n"
    "\tvoid XdosDmaDone (boolean bStatus);\n"
    "\tCDMAChannel *m_pXdosDMA;\n"
    "\tu8 *m_pXdosBounce;\n"
    "\tu8 *m_pXdosUser;\n"
    "\tu8 *m_pXdosDrainPtr;\n"
    "\tunsigned m_nXdosLen;\n"
    "\tunsigned m_nXdosDrain;\n"
    "\tvolatile boolean m_bXdosDMA;\t\t// the current data phase uses DMA\n"
    "\tboolean m_bXdosDMAStart;\t\t// start it when the command has been written\n"
    "\tboolean m_bXdosRead;\n"
    "\tboolean m_bXdosBounced;", "sdhost.h")
open(h, 'w', encoding='latin-1').write(s)

s = open(c, encoding='latin-1').read()
rep("boolean CSDHOSTDevice::Initialize (void)\n{\n",
    "#ifndef XDOS_SD_BOUNCE\n#define XDOS_SD_BOUNCE\t(128 * 1024)\n#endif\n"
    "#ifndef XDOS_SD_DMA_DEFAULT\n#define XDOS_SD_DMA_DEFAULT\t0\n#endif\n"
    "#define XDOS_DREQ_SDHOST\t((TDREQ) 13)\n"
    "extern \"C\" { volatile int xdos_sd_dma = XDOS_SD_DMA_DEFAULT; volatile unsigned xdos_sd_dma_n, xdos_sd_pio_n, xdos_sd_dma_bounce; }\n\n"
    "boolean CSDHOSTDevice::Initialize (void)\n{\n"
    "\tm_pXdosDMA = new CDMAChannel (DMA_CHANNEL_LITE, m_pInterruptSystem);\t// 0135: the normal channels stay for the WLAN driver\n"
    "\tm_pXdosBounce = new u8[XDOS_SD_BOUNCE];\n"
    "\tm_bXdosDMA = FALSE;\n\tm_bXdosDMAStart = FALSE;\n", "sdhost.cpp Initialize")
rep("\thost->data_complete = 0;\n\thost->data->bytes_xfered = 0;\n",
    "\thost->data_complete = 0;\n\thost->data->bytes_xfered = 0;\n\n"
    "\tif (m_bXdosDMA)\t\t\t// left over from a failed request\n\t{\n\t\tm_pXdosDMA->Cancel ();\n\t\tm_bXdosDMA = FALSE;\n\t}\n"
    "\tm_bXdosDMAStart = FALSE;\n"
    "\t{\n"
    "\t\tconst unsigned nLen = data->blksz * data->blocks;\n"
    "\t\tconst boolean bRead = (data->flags & MMC_DATA_READ) != 0;\n"
    "\t\tu8 *pBuf = (u8 *) data->sg;\n"
    "\t\tconst boolean bAligned = !((uintptr) pBuf & 63) && !(nLen & 63);\n"
    "\t\tif (   xdos_sd_dma && m_pXdosDMA != 0 && m_pXdosBounce != 0 && data->blocks > 1 && nLen <= 65024\t// lite channel: < 64 KiB\n"
    "\t\t    && (bAligned || nLen <= XDOS_SD_BOUNCE))\n"
    "\t\t{\n"
    "\t\t\tu8 *pDma = bAligned ? pBuf : m_pXdosBounce;\n"
    "\t\t\tm_bXdosBounced = !bAligned;\n"
    "\t\t\tif (m_bXdosBounced) { xdos_sd_dma_bounce++; if (!bRead) memcpy (pDma, pBuf, nLen); }\n"
    "\t\t\tm_pXdosUser = pBuf;\n"
    "\t\t\tm_nXdosLen = nLen;\n"
    "\t\t\tm_bXdosRead = bRead;\n"
    "\t\t\tm_nXdosDrain = 0;\n"
    "\t\t\tif (bRead)\n\t\t\t{\n"
    "\t\t\t\tm_nXdosDrain = FIFO_READ_THRESHOLD - 1;\n"
    "\t\t\t\tm_pXdosDrainPtr = pDma + nLen - m_nXdosDrain * 4;\n"
    "\t\t\t\tm_pXdosDMA->SetupIORead (pDma, ARM_SDHOST_BASE + SDDATA, nLen - m_nXdosDrain * 4, XDOS_DREQ_SDHOST);\n"
    "\t\t\t}\n\t\t\telse\n\t\t\t{\n"
    "\t\t\t\tm_pXdosDMA->SetupIOWrite (ARM_SDHOST_BASE + SDDATA, pDma, nLen, XDOS_DREQ_SDHOST);\n"
    "\t\t\t}\n"
    "\t\t\tm_pXdosDMA->SetCompletionRoutine (XdosDmaComplete, this);\n"
    "\t\t\tm_bXdosDMA = TRUE;\n\t\t\tm_bXdosDMAStart = TRUE;\n\t\t\txdos_sd_dma_n++;\n"
    "\t\t}\n\t\telse if (data->blocks > 1)\n\t\t{\n\t\t\txdos_sd_pio_n++;\n\t\t}\n"
    "\t}\n", "sdhost.cpp prepare_data")
rep("\thost->hcfg = (host->hcfg & ~all_irqs) | SDHCFG_DATA_IRPT_EN | SDHCFG_BUSY_IRPT_EN;",
    "\thost->hcfg = (host->hcfg & ~all_irqs) | SDHCFG_BUSY_IRPT_EN |\n"
    "\t\t      (m_bXdosDMA ? 0 : SDHCFG_DATA_IRPT_EN);\t// XDOS 0132: DMA ends the data phase", "sdhost.cpp set_transfer_irqs")
rep("\twrite(sdcmd | SDCMD_NEW_FLAG, SDCMD);\n",
    "\twrite(sdcmd | SDCMD_NEW_FLAG, SDCMD);\n\n"
    "\tif (cmd->data && m_bXdosDMAStart)\t// XDOS 0132: DMA transfer starts now\n\t{\n"
    "\t\tm_bXdosDMAStart = FALSE;\n\t\tm_pXdosDMA->Start ();\n\t}\n", "sdhost.cpp send_command")
rep("void CSDHOSTDevice::block_irq (u32 intmask)\n{\n",
    "void CSDHOSTDevice::block_irq (u32 intmask)\n{\n\tif (m_bXdosDMA)\t\t// XDOS 0132: the DMA completion finishes the data phase\n\t{\n\t\treturn;\n\t}\n", "sdhost.cpp block_irq")
s += r'''

// XDOS 0132: DMA completion (interrupt context)
void CSDHOSTDevice::XdosDmaComplete (unsigned nChannel, unsigned nBuffer, boolean bStatus, void *pParam)
{
	CSDHOSTDevice *pThis = (CSDHOSTDevice *) pParam;
	assert (pThis != 0);
	pThis->XdosDmaDone (bStatus);
}

void CSDHOSTDevice::XdosDmaDone (boolean bStatus)
{
	m_SpinLock.Acquire ();

	if (host->data != 0 && m_bXdosDMA)
	{
		if (!bStatus)
		{
			host->data->error = -EILSEQ;
		}
		if (m_bXdosRead)
		{
			// the last words of a multi-block read are read by the CPU (Linux: drain_words)
			u32 *pWord = (u32 *) m_pXdosDrainPtr;
			for (unsigned i = 0; i < m_nXdosDrain; i++)
			{
				const unsigned nStart = m_pTimer->GetClockTicks ();
				while (!((read (SDEDM) >> 4) & 0x1F))
				{
					if (m_pTimer->GetClockTicks () - nStart > 10000)	// 10 ms
					{
						host->data->error = -ETIMEDOUT;
						break;
					}
				}
				if (host->data->error)
				{
					break;
				}
				*pWord++ = read (SDDATA);
			}
			if (m_bXdosBounced && !host->data->error)
			{
				memcpy (m_pXdosUser, m_pXdosBounce, m_nXdosLen);
			}
		}
		m_bXdosDMA = FALSE;
		finish_data ();
	}

	mmiowb ();

	m_SpinLock.Release ();
}
'''
open(c, 'w', encoding='latin-1').write(s)
print("sdhost: DMA (default", "off)")
