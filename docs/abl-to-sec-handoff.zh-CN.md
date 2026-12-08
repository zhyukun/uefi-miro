# miro (SM8750 / `sun`) — ABL → SEC → XNU 交接笔记

[English](abl-to-sec-handoff.md) | 中文

面向在 Redmi K80 Pro / POCO F7 Ultra（`miro`，Qualcomm SM8750）上把自建 UEFI 顶进 fastboot、
并把 XNU 内核接过去的人。

本文只写**已经过真机取证或已逐行静态核对**的部分。仍在推断中的内容一律不写；
不含任何二进制、镜像或厂商文件。

平台前提：`miro` 在 K80 Pro 与 POCO F7 Ultra（`24122RKC7G`）上是同一 SoC 代号，
但 **DTBO / 板级配置不同**，DTB 与 `miro.toml` 必须按目标机替换。

---

## 1. 链条长什么样

```
fastboot boot boot.img
  └─ ABL（Android bootloader）
       └─ boot shim（boot.img 的 kernel 段，gzip）
            └─ 解压出 (shim + UEFI FD) 拼在一起的载荷
                 └─ SEC
                      └─ miroPkg（Mu_Basecore 平台）
                           └─ DarwinBoot.efi（UniXNU 的 loader 驱动）
                                └─ ExitBootServices → br 内核入口
```

关键点：**全程 `fastboot boot` 进 RAM，不碰任何分区**。固件、payload、内核都在同一个
`boot.img` 里，`--ramdisk none`。

屏幕上是能在真机上看到这条链走完的：控制台打完 `inputs validated; exiting boot services`
之后才切到内核画的那根横条。

---

## 2. boot.img 的硬约束（ABL 侧）

| 项 | 实测值 / 结论 |
|---|---|
| boot header | `header_version = 4`（见 `Resources/Configs/miro.toml`） |
| ramdisk | v4 头下**上限约 2 MiB**。64 MiB 的 payload 塞不进去，会被 ABL 拒掉或裁掉 |
| 固件放哪 | 塞进 **kernel 段的额外数据**（`bootimg --ramdisk none --kernel-extra`），与 shim 一起 gzip |
| FD 落点 | `[uefi_fd] base = 0xA7100000 size = 0x300000`（3 MiB，固定） |
| 镜像实测 | 12,337,152 B；`ramdisk_size = 0`（整个载荷都走 kernel 段） |

不要走的两条路：

1. **用 2 MiB 小 ramdisk 去“试探”尺寸上限** —— 根因是 header v4 本身，不是我们塞的东西太大。
2. **为造一个 `linux` 分区去改 GPT** —— `userdata` 有约 478 GiB，但 `oops` 只有 16 MiB，
   塞不下 64 MiB payload；改 GPT 的代价远超收益。

---

## 3. ABL 递过来的 DT 不能当内存依据

ABL 给的 DTB（miro 上 957,596 B）里：

- `/memory` 的 `reg` 被**掩成 `0x0 + 0x0`** —— 内存大小得自己测，别指望它。
- 但有三个区域是有用的，且都在我们必须避开的范围内：
  - `xbl_ramdump_region@0xb8000000` + `0x200000`
  - `tz_merged_region@0xd8000000`、`hwfence-shmem@0xd4e23000`
  - `splash_region 0xfc800000` + `0x2b00000`（framebuffer，见第 8 节）

**结论**：UEFI 的内存映射和 ABL 的 DT 都不是唯一依据，两个都得自己实测复核。

---

## 4. 这块板子的 DRAM 是“有围栏”的（最贵的教训）

- 逐段写、每 8 MB 印一行验证：**usable 到 `0xC0000000` 为止**，一路正常。
- **`0xC0000000` 以上不是我们能用的 DRAM**：写进去会被接受、然后丢弃；读回来是**固定的外部数据**
  `0x0800000003000000`，两轮开机逐字节相同。
- 想按 3 GiB 扩窗口 → `Synchronous Exception at 0xD19DD1AC`，直接崩。
- 按 UEFI 内存映射走 → 同样崩。

所以：**给 XNU 的窗口天花板封在 `0xBFC00000`（3 GiB − 4 MiB）**。

窗口给多大，XNU 就真拿多大去建页表。给多了（例如 DT 里那个 256 MiB 默认值），它会把围栏区
当内存用，页表立刻变垃圾 —— 表现就是“内核接管后长期静默、无任何输出”。这不是内核挂了，
是给它的内存是假的。

---

## 5. 交接契约：XNU 只收一个参数

静态读 `osfmk/arm64/start.s` 得到（已逐行核对）：

- `_start` 只有一句 `b start_first_cpu`；
- `start_first_cpu` 第一条就是 `msr vbar_el1, x0` —— **内核会立刻把 VBAR 夺回去**，
  你在 UEFI 里装的异常向量活不过第一句；
- 紧接着 `mov x20, x0`、`ldr x22, [x20, BA_VIRT_BASE]` ……

**内核只收一个入参：`x0` = boot_args 的物理地址。** 任何在跳转前调用 C 函数（哪怕只是画一根
横条）都会按 AAPCS64 覆盖 `x0–x5`。跳之前必须把 `x0` 重新装回去，并把 `x1` 清零：

```asm
mov x0, x19        ; boot_args PA
mov x1, xzr
br  x20            ; 内核入口
```

两条对齐硬要求：

1. **内核基址必须与 DarwinBoot 侧给的 pa 2 MiB 同余** —— `create_l2_block_entries` 按 2 MiB
   块建 V=P 映射，两边低 21 位必须一致。
2. **窗口大小要凑成整数个 2 MiB 块**：块数从 Mach-O 头偏移起算 `(MemorySize - mach_header_offset) >> 21`，
   除不尽的尾部会被**静默丢掉** —— 那几 MB 既报给内核说能用、又没真正映射。

---

## 6. boot_args

结构体 0x480 字节，已与 XNU `pexpert/arm64/boot.h` 逐字段对齐，并加 `STATIC_ASSERT` 兜底。
`Revision = 2`、`Version = 2`，满足 `kBootArgsRevision2`。

我们核过并在用的字段（偏移相对结构体起始）：

| 偏移 | 字段 |
|---|---|
| `0x08` | `virtBase` |
| `0x10` | `physBase` |
| `0x18` | `memSize` |
| `0x20` | `topOfKernelData` |
| `0x28` | `Video` |
| `0x58` | `machineType` |
| `0x60` | `deviceTreeP` |
| `0x68` | `deviceTreeLength` |
| `0x6C` | `CommandLine` |
| `0x470` | `bootFlags` |
| `0x478` | `memSizeActual` |

`topOfKernelData` 的语义值得单独说：`arm_vm_init.c` 里 `first_avail_phys = avail_start = args->topOfKernelData`，
物理页分配器**从这里往上发**。全树 grep 确认 **XNU 没有任何代码从 `topOfKernelData` 往下分配**。
这条结论很省时间：记录页/诊断区放在 `topOfKernelData` 之上，写花的锅不在 XNU 分配器身上。

另外，`start.s` 里异常栈与中断栈的 SP 取自镜像内的 `excepstack_top` / `intstack_top`，
**与 `topOfKernelData` 无关** —— 所以“内核一进来就把 SP 压到我们的记录页上”这个假设是错的。

---

## 7. loader 的 input 列表为什么从来没被写过

`kernel.macho.adt`（12,180 B，FDT 格式）的 `/chosen` 里 21 个属性，关键几条：

| 属性 | 值 |
|---|---|
| `dram-base` | `0x80000000` |
| `dram-size` | `0x80000000` |
| `darwinboot-memory-size` | `0x10000000`（256 MiB） |
| `random-seed` | 256 B |
| `text-fixups` | 232 B |
| `root-matching` | 171 B |

根节点：`model = iPad7,1`、`target-type = J120`。
`/chosen/memory-map` 只有 `PackedRAMDisk`(全 0) 与 `TrustCache`(全 0)，**没有 `RAMDisk`**。

**缺 `darwinboot-loader-inputs`**，后果是链式的：

1. loader 拿不到这个属性 ⇒ `InputsOffset` 保持 `MAX_UINTN`；
2. 于是 `LocateInputs` / `DarwinDescribeInputs` / `DarwinWriteInputs` 全部被跳过；
3. 内核**从头到尾没被告知 payload 盘和 initrd 在哪**。

症状很有辨识度：屏幕上那两个“input 偏移/长度”字段恒为 0，而交接本身是成功的。
注意这是“这段代码没被走到”，不是“这段代码失败”。

如果你要补这个属性，`AdtNode` 的校验是硬的：

- 长度必须**恰好**等于 `DARWIN_INPUT_COUNT(2) × DARWIN_INPUT_RECORD_SIZE(32) = 64` 字节；
- 内容必须全零；
- 否则启动直接被拒，返回 `EFI_COMPROMISED_DATA`。

另外 `darwinboot-memory-excluded` 也是缺的，所以窗口走的是 `AllocateWindow` 分支而不是
`AllocateSpan`；同时 `darwinboot-memory-size` 给的 256 MiB 高过 `0xBFC00000` 天花板，
实际分配后必须自己收窄（见第 4 节）。

---

## 8. 没有串口怎么活

miro 上没有任何可用日志口，诊断必须自己造。下面四条都在真机上用起来了：

1. **GOP framebuffer 直画**：`splash_region` 在 `0xfc800000`，1440×3200×32、行 5760 B。
   Mu 的控制台字体是内置 8×19 位图、没有字号 PCD，想要“字够大、能拍照”只能自己用 5×12 字模
   放大 4 倍直接往显存里写。
2. **色条编码当前 EL**：顶部横条按 EL 变色，一眼看出交接落在 EL1 还是 EL2。
   **警告：我们最早看到的“蓝条”其实是自己的异常处理器画的，绿条才代表 EL1** ——
   别把自家诊断的输出当成证据。
3. **异常捕手**：`DarwinVectors`（16×128 全 `b trap`）+ 保存 ESR/FAR/ELR/SPSR/TTBR0/TTBR1/
   SCTLR/TCR/SP，大字打出来。抓到的第一条真故障是 `ESR 96000047`（EC=0x25 同级数据中止、
   DFSC=7 L3 转换错、WnR=1 写），FAR 只有 `0x22A31` —— 根因是**我们自己在 `bl` 之后没保住 `x0`**。
   第一次抓到的往往是自己的 bug，这条要有心理准备。
4. **跨重启记录页**：开 MMU 之后写内存要走 cache，只 `dsb` 不够，**必须 `dc civac` 刷出去**，
   否则重启后读回旧值。

记录页放哪也有讲究：

- **必须落在真实 DRAM 内**（别再往 `0xC0000000` 以上放）；
- **不要放在内核“可用”区间**。我们最初放在窗口 +96 MB 处，内核一分配就把那页写花了 ——
  我们自己的标记 `0x42535453` 读回来变成 `0x42505450`，而同一页的计数器却正常递增
  （两个字段被改的方式不一样，说明不是整体错位）。
- 放在 loader head（`Address .. Address + HeadSize`）里更稳：XNU 当保留区不分配，
  但 KVA 仍然映射，loader 侧读写都通。

---

## 9. 按症状查的坑

| 症状 | 真因 |
|---|---|
| boot 菜单不出现、手机直接断电 | payload 卷标 `MIROESP` 只有 7 字符，撞上 UniXNU `RamDiskDxe` 的 **8 字节 `CompareMem`**，NUL 顶掉了 BPB 里本该是空格的那一字节；要补齐到字段宽度并在编译期断言 |
| 装好的异常向量不生效 | 拷贝循环把 `x9` 推到桩末尾之后，`msr vbar_el1, x9` 指向空白 |
| 开 MMU 后第一次访问就崩 | `TCR_EL1 = 0` 却 `SCTLR.M = 1` 的架构矛盾；我们直接主动关 MMU 绕过，没深究根因 |
| 内核静默无输出 | 三个可能：窗口吃进围栏区、`x0` 被覆盖、2 MiB 块截断。逐个排除，别同时改 |
| `bl` 改 `b` 之后跳飞 | `common_start` 里 `mov x19, lr`，`bl` 会污染 `lr`；只有明确需要保持 `lr` 语义的调用点才用 `bl` |

---

## 10. 内核侧打桩的几条铁律

为了在没有日志的情况下知道内核走到哪，我们在 `__TEXT` 的 NOP 填充里挖代码洞挂进度桩。
几条是踩出来的硬规矩：

1. **只能进 `x16` / `x17`**。**`x18` 绝对不碰** —— 在 Darwin 上它是 slide，一动就是满盘随机页错误。
2. 站点改 `b` 进、桩尾 `b` 回。**别用 `bl`**，除非你确认站点所在函数已经保存了 `lr`
   （`x30`），否则返回值就废了。
3. **不要在洞里原样搬运 PC 相对指令**（`adrp` / `adr` / `ldr =literal`）。
   洞和原站点不在同一个页内，搬过去算出来的地址就是错的。要取常量地址，改成从已知基址算偏移。
4. 桩里写内存后同样要 `dc civac` 才能跨重启看到。
5. 三处 `msr vbar_el1` 站点（`__TEXT` 内）在 bring-up 阶段被我们 NOP 掉过，否则内核一进来就把
   我们的向量表换掉。**这只是调试手段，不是修复**；真要让内核自己接管异常，得把这三处还原。

---

## 11. 一个实际在跑的地址布局（示例）

这不是通用常量，只是我们当前这版配置的一个自洽例子，用来对照各量之间的关系：

| 项 | 值 |
|---|---|
| 内核 Mach-O 基址 VA | `0xFFFFFFF00427C000` |
| 装载物理基址 `Address` | `0xB927C000` |
| `__TEXT` VA | `0xFFFFFFF007004000`（PA `Address + 0x2D88000`） |
| 入口 `_start` | VA `0xFFFFFFF007421488` / PA `0xBC421488` |
| boot_args PA | `0xBD3F8000` |
| owned / 窗口上限 | `0x10000000` 请求 / 天花板 `0xBFC00000` |
| framebuffer | base `0xFC800000`，1440×3200×32，行 5760 B |

换算关系（两式等价，任取其一）：

```
file_offset = VA - 0xFFFFFFF007004000
PA          = Address + (VA - Kernel.Base)
```

---

## 12. 本文不含、也不代表已解决的部分

为了避免误导，明确划出去的范围：

- **本文不解决“交接之后内核静默”这个当前问题**。链条走通、`ExitBootServices` 成功、
  横条画出来，然后没有后续输出 —— 这是**已确认的现象**，但成因仍在排查，本文不含结论。
- 不覆盖任何**逐版本**的调试脚手架（进度桩的具体偏移、记录页槽位编码、跨版本读数对照）。
  这些是临时的，换一版布局就全变，写进文档只会误导人。
- 不覆盖双系统安装/切换方案。
- 不覆盖驱动、pmap 后期、launchd / 用户态 —— 我们还没走到。
- 所有数值只在**这一版固件 + 这一颗 SoC + 这一份 payload** 上验证过。换 `Address`、
  换窗口、换 payload 布局，第 11 节整张表都要重算。

---

## 13. 可以按文件粒度给的改动

我们这一侧所有改动都能整理成 patch：

- `DarwinBootPkg`：异常捕手 / 大字诊断 / 跨重启记录页；
- `bootimg.py` + `cli.py` 的 `--kernel-extra`；
- 内核侧启动进度桩（NOP 洞、`b` 进 `b` 出、不污染 `lr`）；
- payload 卷标长度的编译期断言。

需要哪一块，按文件整理，含每处改动的理由和对应上机读数。
