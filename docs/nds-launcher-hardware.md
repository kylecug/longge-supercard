# Longge DS：NDS 读写 Supercard（SuperChis）的实测记录

（这份和 longge-ds-launcher 仓库的 `docs/LonggeDS-Hardware.md` 是同一份。固件这边相关的是 `src/ndshandoff.h`、`src/ndsinfo.c`，以及 v0.65 起的 `menu_open_launch_path()`。）

这份记录是 2026-12-14 在 DS Lite + DSpico + SuperChis（Longge SC 固件）上通过 DSpico 的 USB 串口实测得到的。
测试脚本（`phi_write_test.py`、`phi_write_test_10cyc.py`、`sdram_full_test.py`）在测试用的电脑上，配合
`tools/longge_usb.py` 的串口命令使用。

## 结论

- **NDS 读写卡带的 SDRAM，第一次访问必须是 10 个周期**（EXMEMCNT 低字节 0x03，即 bit2-3 = 0）。
  6 和 8 周期读回来的是总线上残留的地址（读 08000000 得到 0000 0001 0002 0003），18 周期读回来全是 ffff。
  PHI 输出（关、4/8/16 MHz）和 bit4 都没有影响。`GbaCart::ClaimSlot()` 现在固定用这个设置，ARM9 和 ARM7 都是。
- 原因推测：固件在 GBA 上用 WAITCNT 0x40c0（第一次约 298ns，连续约 179ns），换算成 NDS 33.5MHz 正好是 10/6 周期。
- SRAM（0x0A000000）照旧用 18 周期，8 位读写。
- 模式寄存器 0x09FFFFFE：先写两次 A55A，再写两次模式。bit0 = SDRAM（否则闪存），bit1 = SD 接口，bit2 = 可写。
  SuperChis 的 SRAM 分两个 64KB 的 bank：模式 0x70 | (bank << 3)。
- 交接区在 SDRAM 0x09DFF000（`common/longgeHandoff.h`，和固件的 `src/ndshandoff.h` 必须一致）。
  NDS 写进去以后切到 GBA 模式，固件开机能读到，内容保留。
- 不要在 NDS 端读回交接区再去清它：0.2～0.6 读回来不对（当时还是 18 周期），启动器自己把标记清掉了，
  固件就显示"没收到"。0.3 起读回只用来在边框上显示结果。

## 测试过程

| 轮次 | 设置 | 结果 |
|---|---|---|
| 1 | exmem e88f，ex 0f/2f/4f/6f | 全部读到 ffff ffff |
| 1 | ex 0b/17 | 读到 ff80 ff81 |
| 1 | 闪存头 | 002e ea00 ff24 51ae 9a69 21a2 843d 0a82（读闪存正常） |
| 2 | ex 0f/0b/17 × PHI 0-3，共 24 种 | 0/24 通过 |
| 2 | 6/8 周期 | 读到地址残留；18 周期读到 ffff；ex 0b-6b 下 sc 5 写不进模式 |
| 3 | 10 周期，ex 03..73 | 8/8 通过；sc 5 生效；aaaa/5555 写读正常 |

### ex 03 下整片 SDRAM 测试（26/26 通过，约 200 秒）

- 数据线：72/72
- 地址线 A1-A24：49/49，跑了两遍
- 容量：1024/1024，跑了两遍，完整 32MB，没有镜像
- 6 个 4KB 块读写正常
- 整片 32MB 的 CRC 读两遍一致
- 放 3 分钟后内容还在
- 写了 13344 个半字；最后 256 字节（模式寄存器所在）没碰
- 没测：大块高速写入

### USB

- DSpico 的 USB-C 由正在运行的 NDS 程序驱动（卡命令 E8-EB，TinyUSB）。
- **C 对 C 的线电脑认不出来，A 对 C 的线可以**（硬件原因，不是程序问题）。
- Longge DS 0.9（10 周期）放到 DSpico 上，边框显示 "W ok C ok"，NDS 读 SDRAM 正常。

## Longge DS 0.10 新增的 SD 卡访问（还没上真机）

- `arm9/source/gbaSlot/scsd` 移植自 SuperFW 的 `supercard_driver.c` / `supercard_io.S`（GPLv3）。
- SD 寄存器：0x09000000 写/DAT，0x09100000 读/轮询（DAT0 = bit8），0x09200000 SuperChis 32 位读，0x09800000 CMD。
- 4 位总线写入用交织的 64 位 CRC16。
- 每次写完按 8 个扇区一组读回比较，不一致就报错（文件管理器会停下并提示）。
- 用完 GBA 卡的 SD 卡后，模式切回闪存（0x0），再交给 GBA。
