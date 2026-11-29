"""XDOS 0165: read-ahead cache in Circle's FatFs disk layer (addon/fatfs/diskio.cpp).
A small read (fewer sectors than the read-ahead size) that starts right after the previous
read of the same drive is served from one larger read (default 32 KiB = 64 sectors); the
next small sequential reads then come from that buffer. Any write to the drive drops the
buffer (generation counter, so a write that lands while a fill is yielding inside the SD
driver also drops the data of that fill). Only one fill at a time; others bypass the cache.
UART READAHEAD <KB> sets the size (0 = off, up to 64). Counters for SDBENCH / READAHEAD.
No non-ASCII text below: this file is written as latin-1."""
import sys
p = sys.argv[1]
s = open(p, encoding="latin-1").read()
if "XDOS 0165" in s:
    print("diskio: read-ahead already applied"); sys.exit(0)

head = '''
/* XDOS 0165: read-ahead cache (patches/diskio_readahead.py) */
#ifndef XDOS_RA_DEFAULT_KB
#define XDOS_RA_DEFAULT_KB	32	/* 0191: on for FVREL11 (measured in 0165; UART READAHEAD 0 turns it off) */
#endif
#define XDOS_RA_MAX_SECT	128
extern "C" {
volatile unsigned xdos_ra_kb = XDOS_RA_DEFAULT_KB;
volatile unsigned xdos_ra_hits, xdos_ra_fills, xdos_ra_bypass, xdos_ra_drops;
}
static u8 *s_pRaBuf;
static BYTE s_RaDrv = 0xFF;
static LBA_t s_RaStart, s_RaNext[FF_VOLUMES];
static UINT s_RaCount;
static unsigned s_RaGen;
static bool s_RaBusy;
static inline void XdosRaDrop (BYTE pdrv)
{
	++s_RaGen;
	if (s_RaDrv == pdrv) { s_RaDrv = 0xFF; s_RaCount = 0; ++xdos_ra_drops; }
}
'''
anchor = "DRESULT disk_read ("
assert s.count(anchor) == 1
i = s.index("/*-----------------------------------------------------------------------*/\n/* Read Sector(s)")
s = s[:i] + head + "\n" + s[i:]

old_read = '''	/* Ensure that the transfer buffer is word aligned */
	BYTE *pBuffer = buff;
	unsigned nSize = count * SECTOR_SIZE;
	if (((uintptr) pBuffer & 3) != 0)
	{
		if (s_nBufferSize < nSize)
		{
			delete [] s_pBuffer;

			s_nBufferSize = nSize;

			s_pBuffer = new u8[s_nBufferSize];
			assert (s_pBuffer != 0);
		}

		pBuffer = s_pBuffer;
	}

	QWORD offset = sector;
	offset *= SECTOR_SIZE;
	pDevice->Seek (offset);

	if (pDevice->Read (pBuffer, nSize) < 0)
	{
		return RES_ERROR;
	}
'''
assert s.count(old_read) == 1
new_read = '''	/* XDOS 0165: serve small sequential reads from the read-ahead buffer */
	const UINT raSect = xdos_ra_kb * 1024 / SECTOR_SIZE > XDOS_RA_MAX_SECT ? XDOS_RA_MAX_SECT : xdos_ra_kb * 1024 / SECTOR_SIZE;
	if (raSect > count)
	{
		if (s_RaDrv == pdrv && sector >= s_RaStart && sector + count <= s_RaStart + s_RaCount)
		{
			memcpy (buff, s_pRaBuf + (sector - s_RaStart) * SECTOR_SIZE, count * SECTOR_SIZE);
			s_RaNext[pdrv] = sector + count;
			++xdos_ra_hits;
			return RES_OK;
		}
		if (sector == s_RaNext[pdrv] && !s_RaBusy)
		{
			if (!s_pRaBuf) s_pRaBuf = new u8[XDOS_RA_MAX_SECT * SECTOR_SIZE];
			if (s_pRaBuf)
			{
				s_RaBusy = true;
				if (s_RaDrv == pdrv) { s_RaDrv = 0xFF; s_RaCount = 0; }
				const unsigned gen = s_RaGen;
				QWORD raOffset = sector;
				raOffset *= SECTOR_SIZE;
				pDevice->Seek (raOffset);
				const bool ok = pDevice->Read (s_pRaBuf, raSect * SECTOR_SIZE) >= 0;
				s_RaBusy = false;
				if (ok && gen == s_RaGen)
				{
					s_RaDrv = pdrv; s_RaStart = sector; s_RaCount = raSect;
					memcpy (buff, s_pRaBuf, count * SECTOR_SIZE);
					s_RaNext[pdrv] = sector + count;
					++xdos_ra_fills;
					return RES_OK;
				}
				/* failed (end of card?) or a write came in meanwhile: plain read below */
			}
		}
		++xdos_ra_bypass;
	}
	s_RaNext[pdrv] = sector + count;

	/* Ensure that the transfer buffer is word aligned */
	BYTE *pBuffer = buff;
	unsigned nSize = count * SECTOR_SIZE;
	if (((uintptr) pBuffer & 3) != 0)
	{
		if (s_nBufferSize < nSize)
		{
			delete [] s_pBuffer;

			s_nBufferSize = nSize;

			s_pBuffer = new u8[s_nBufferSize];
			assert (s_pBuffer != 0);
		}

		pBuffer = s_pBuffer;
	}

	QWORD offset = sector;
	offset *= SECTOR_SIZE;
	pDevice->Seek (offset);

	if (pDevice->Read (pBuffer, nSize) < 0)
	{
		return RES_ERROR;
	}
'''
s = s.replace(old_read, new_read)

old_w = '''	/* Ensure that the transfer buffer is word aligned */
	const BYTE *pBuffer = buff;'''
assert s.count(old_w) == 1
s = s.replace(old_w, '''	XdosRaDrop (pdrv);	/* XDOS 0165: the read-ahead buffer may hold these sectors */
	s_RaNext[pdrv] = sector + count;

	/* Ensure that the transfer buffer is word aligned */
	const BYTE *pBuffer = buff;''')
# drop again after the write: a read-ahead fill that started before could not see it,
# but the generation check covers that; this keeps the order simple to reason about.
old_wend = '''	if (pDevice->Write (pBuffer, nSize) < 0)
	{
		return RES_ERROR;
	}
'''
assert s.count(old_wend) == 1
s = s.replace(old_wend, '''	const int nWritten = pDevice->Write (pBuffer, nSize);
	XdosRaDrop (pdrv);	/* XDOS 0165: a fill may have run while this write yielded */
	if (nWritten < 0)
	{
		return RES_ERROR;
	}
''')
open(p, "w", encoding="latin-1").write(s)
print("diskio: read-ahead cache (XDOS 0165)")
