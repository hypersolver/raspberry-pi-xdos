# FVREL11 release source

Raspberry Pi 3B+ ARM32. Firmware source checkpoint: `07b2e32`. Bilingual release notes checkpoint: `0f69b94`. Circle build baseline: `76efe1e` with the XDOS build-time patches.

- [Release changes, installation and test results](FVREL11_EN.md)
- [Development record](DEVELOPMENT_EN.md)
- [Operations and recovery](../../OPERATIONS.md)
- [Doom build dependencies and licenses](DOOM_EN.md)

Back up the microSD and `config.txt` and verify the release checksums before installing. On an existing XDOS card, put the paired files in `XDOS/INBOX` and select the new matching image with XDOS BOOT. For manual selection, put the IMG at the boot partition root and set `kernel=FVREL11.IMG` in `config.txt`. Restore the previous kernel setting and paired files to roll back.

## 繁體中文

- [版本變更、安裝與實測紀錄](FVREL11_ZH.md)
- [研發紀錄](DEVELOPMENT_ZH.md)
- [操作與回退](../v0.6.2-rc3-xapp6/OPERATIONS_ZH.md)

安裝前備份 microSD 與 `config.txt` 並核對 SHA-256。既有 XDOS 可將配對檔放入 `XDOS/INBOX` 後使用 BOOT 切換。手動切換時，把 IMG 放在開機分割區根目錄並設定 `kernel=FVREL11.IMG`。回退時請還原原本的開機設定與配對檔。
