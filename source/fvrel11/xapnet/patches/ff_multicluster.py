"""XDOS 0156 (O1 SD speed): FatFs reads/writes across contiguous clusters in one disk request.
FatFs clips every direct transfer at the cluster boundary, so on a card with 8 KB clusters an
8 MB file took ~1,000 SD commands of ~7.4 KB, each with ~0.27 ms fixed cost (command, card
access time, stop). Like Linux merging contiguous clusters, f_read now extends a transfer while
the next cluster in the chain is the physically next one, and f_write does the same when
create_chain() hands out the next cluster (create_chain on a cluster that already has a successor
just returns it, so a non-contiguous one is kept for the next loop turn). At most XDOS_FF_MAX_SECT
sectors per request (SDHOST block count is 9 bits). Not used with fast seek tables.
usage: ff_multicluster.py ff.c"""
import sys
p = sys.argv[1]
s = open(p, encoding="latin-1").read()
def rep(old, new):
    global s
    assert s.count(old) == 1, old[:70]
    s = s.replace(old, new)
read_old = """				if (csect + cc > fs->csize) {	/* Clip at cluster boundary */
					cc = fs->csize - csect;
				}
				if (disk_read(fs->pdrv, rbuff, sect, cc) != RES_OK) ABORT(fs, FR_DISK_ERR);"""
read_new = """				if (csect + cc > fs->csize) {	/* Clip at cluster boundary */
					UINT want = cc;
					cc = fs->csize - csect;
					if (!xdos_ff_noextend XDOS_FF_NO_CLTBL) {	/* XDOS 0156: go on over contiguous clusters */
						DWORD c = fp->clust;
						while (want - cc >= fs->csize && cc + fs->csize <= xdos_ff_max_sect) {
							DWORD n = get_fat(&fp->obj, c);
							if (n != c + 1 || n >= fs->n_fatent) break;
							c = n; cc += fs->csize;
						}
						fp->clust = c;			/* last cluster this transfer covers */
					}
				}
				xdos_ff_reads++; xdos_ff_read_sect += cc;
				if (disk_read(fs->pdrv, rbuff, sect, cc) != RES_OK) ABORT(fs, FR_DISK_ERR);"""
rep(read_old, read_new)
write_old = """				if (csect + cc > fs->csize) {	/* Clip at cluster boundary */
					cc = fs->csize - csect;
				}
				if (disk_write(fs->pdrv, wbuff, sect, cc) != RES_OK) ABORT(fs, FR_DISK_ERR);"""
write_new = """				if (csect + cc > fs->csize) {	/* Clip at cluster boundary */
					UINT want = cc;
					cc = fs->csize - csect;
					if (!xdos_ff_noextend XDOS_FF_NO_CLTBL) {	/* XDOS 0156: go on over contiguous clusters */
						DWORD c = fp->clust;
						while (want - cc >= fs->csize && cc + fs->csize <= xdos_ff_max_sect) {
							DWORD n = create_chain(&fp->obj, c);	/* next cluster: existing or new */
							if (n < 2 || n == 0xFFFFFFFF || n != c + 1) break;	/* errors and gaps: next loop turn */
							c = n; cc += fs->csize;
						}
						fp->clust = c;
					}
				}
				xdos_ff_writes++; xdos_ff_write_sect += cc;
				if (disk_write(fs->pdrv, wbuff, sect, cc) != RES_OK) ABORT(fs, FR_DISK_ERR);"""
rep(write_old, write_new)
head = """/* XDOS 0156: multi-cluster transfers (patches/ff_multicluster.py) */
#ifndef XDOS_FF_MAX_SECT
#define XDOS_FF_MAX_SECT	64		/* 32 KiB per SD request (0157: 128 KiB PIO stalled the USB mouse) */
#endif
#if FF_USE_FASTSEEK
#define XDOS_FF_NO_CLTBL	&& !fp->cltbl
#else
#define XDOS_FF_NO_CLTBL
#endif
volatile unsigned xdos_ff_max_sect = XDOS_FF_MAX_SECT;
volatile unsigned xdos_fetch_pipe = 1;	/* 0160 UART FETCHPIPE (kernel/uart_service.h); lives here as a C global */
volatile unsigned xdos_ff_noextend, xdos_ff_reads, xdos_ff_read_sect, xdos_ff_writes, xdos_ff_write_sect;
"""
anchor = "#include \"ff.h\""
assert s.count(anchor) >= 1
i = s.index(anchor); j = s.index("\n", i) + 1
s = s[:j] + head + s[j:]
open(p, "w", encoding="latin-1").write(s)
print("fatfs: multi-cluster transfers (XDOS 0156)")
