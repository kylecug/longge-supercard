# 救卡：固件被擦掉后用 GBxCart RW + FlashGBX 写回

## 症状

- GBA 上开机**看不到 Nintendo 标志**，换别的 GBA 也一样。
- NDS 上 Longge DS 启动器的 GBA 卡槽页显示"没检测到 GBA 卡带"。
- 按住 L 开机也进不了救砖程序：GBA 读不出卡头，根本不会运行卡里的任何程序，救砖程序也在同一个扇区里。

用 FlashGBX 的 **Analyze Flash Cart** 看，闪存芯片能识别（SuperChis 上是 Micron/Intel M29EW 系列，
ID `89 00 7E 22 00 00 19 00`，128 MiB），但 `[ROM]` 一行读出来全是 `FF`：闪存开头被擦空了。
芯片本身没坏，把固件写回去即可。

## 原因（v0.58～v0.69 的 bug，v0.70 修好）

写游戏进 NOR 时，固件把 ROM 分段擦写。本分支 v0.58 起把分段从 2 MiB 改成了 1.5 MiB
（暂存区让出 512 KiB 给收藏夹等列表），而 NOR 按 4 MiB 一块分给游戏，1.5 MiB 不能整除 4 MiB，
最后一段又没有限制在游戏大小以内。于是 **4、8、16 MiB 这类游戏的最后一段擦除会越过游戏最后一块的边界**，
落到映射窗口里没分配的块上，而没分配的块映射到闪存第 0 块，也就是固件块：
**固件开头的 512 KiB（卡头、救砖程序、主固件开头）被擦掉**。固件当时在内存里运行，下次开机才变砖。

v0.70 的保护（`src/loader.c` 的 `flash_gba_nor`，`src/menu.c` 写 NOR 的地方）：

1. 分段取能整除 4 MiB 的 2 的幂（现在是 1 MiB）。
2. 擦除只到游戏实际大小为止。
3. 给游戏分配 NOR 块失败时不再继续（原来忽略失败，用全 0 的映射去写，等于直接写固件块）。
4. 每次擦除、写入前读一下映射窗口开头：和固件块开头一样，说明卡上 CPLD 的映射已经丢了
   （例如电压掉下去时 CPLD 先复位），立即停止。

## 写回固件：方法一，用 NDS（launcher v0.2.13 起）

把卡插在 DS / DS Lite 的 GBA 槽，开 Longge 启动器：START → GBA → GBA 卡槽 → Tools → **强制写入（救砖）**。
它不看卡头，发 CPLD 解锁后按闪存芯片自己的 ID 和 CFI 识别，选 DS 卡根目录或 `/_pico/longge` 里的 `.fw`，
从闪存开头写入完整映像（救砖程序和卡头一起），卡头最后写，然后读回校验。只写 2 MiB 固件区，NOR 游戏不动。
电量低时不让写。卡上电就短路、或者芯片认不出来时，这个方法和下面的方法都救不了。

## 写回固件：方法二，用 GBxCart RW + FlashGBX

需要 GBxCart RW（固件 L16 以上）和 FlashGBX 5.x。

1. 把 `tools/flashgbx/fc_AGB_SuperChis_LonggeSC.txt` 复制到 FlashGBX 的配置目录
   （FlashGBX 的 `settings.ini` 所在的 `config` 文件夹，例如 `D:\tools\FlashGBX\FlashGBX\config`），
   **重启 FlashGBX**。
   - 这个卡型在写之前先给 SuperCard 的 CPLD 发解锁：往 `0x09FFFFFE` 连写两次 `0xA55A`，再写两次 `0x0004`
     （映射内部闪存、允许写、关掉 SD），和固件 `flash.c` 写闪存前做的一样。
   - 命令是标准 AMD 闪存命令（SuperChis 没有地址打乱），扇区大小从芯片的 CFI 读。
   - **故意没有"整片擦除"**：只按扇区擦写写入的那一段，NOR 里的游戏和目录表不受影响。
2. 先把超级卡上的 **microSD 卡拔掉**，插到 GBxCart 上，平台选 Game Boy Advance（3.3V）。
   如果报"无法打开卡带供电"，照提示拔插 USB、重新 Connect、选平台、插卡再 Refresh。
3. 点 **Analyze Flash Cart**，在匹配列表里选 **"00 SuperChis Longge SC (SuperCard) firmware rescue"**，Apply。
   不要选 insideGadgets 那几个：它们不发 CPLD 解锁，可能用整片擦除。
4. 点 **Write ROM**，选发布包里的 `superfw-chis.fw`（含救砖程序的完整固件映像，约 2 MiB）。
   FlashGBX 会校验。
5. 插回 GBA 开机，能看到 Nintendo 标志并进 SuperFW 就好了。再插回 SD 卡。
6. 当时正在写的那个 NOR 游戏不完整，在 NOR 页里删掉重写。

2026-12-17 用这个方法救回了一张卡（写 NOR 后开机认不到，开头全 FF）。
