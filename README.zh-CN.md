# uefi-miro

[English](README.md) | 中文

**Redmi K80 Pro**（代号 `miro`，Qualcomm SM8750）的 Mu-Silicium（EDK II）板级固件，
供 [UniXNU](https://github.com/UniXNU/UniXNU) 的 [`Nanawwa/UniXNU-miro`](https://github.com/Nanawwa/UniXNU-miro)
移植使用。

本仓库只放**这块板子自己的新增部分**，架在上游 Mu-Silicium 分支
[`iola1999/hackios-mu-silicium`](https://github.com/iola1999/hackios-mu-silicium) 之上，
因此体量很小，也不含任何厂商二进制。

基线：上游 commit `90721af9041bcf8683d12583cc12ba4e4658a48b`，在其上打 `patches/` 里的两个补丁。

## 现状

固件能启动、能挂上配置卷、能解析 `unixnu.toml`、payload 校验通过、能走到 `ExitBootServices`，
并把机器交给内核。

- **已跑通全程**：`fastboot boot` → ABL → boot shim → SEC → `miroPkg` → `DarwinBoot` →
  `ExitBootServices` → 内核入口。
- **尚未做到**：内核自己还没有任何输出。交接完成后机器即静默。这是移植到这一阶段的常见状态，
  可能的原因写在 [`docs/abl-to-sec-handoff.zh-CN.md`](docs/abl-to-sec-handoff.zh-CN.md) 第 4 节与第 9 节。
- **从不写任何分区**。每次都是 `fastboot boot` 直接进 RAM。

本仓库不发布任何厂商固件、镜像或设备数据（`Resources/miro-esp.img` 只是个空 FAT 模板）。

## 文档

| 文档 | 中文 | English |
| --- | --- | --- |
| ABL → SEC → XNU 交接笔记 | [`docs/abl-to-sec-handoff.zh-CN.md`](docs/abl-to-sec-handoff.zh-CN.md) | [`docs/abl-to-sec-handoff.md`](docs/abl-to-sec-handoff.md) |

交接笔记记录的是这块板子上“必须实测、不能假设”的那些事：真实的 DRAM 天花板、boot_args 的精确契约、
内核默默依赖的两条对齐规则、loader 的 input 列表为什么从来没被写过，以及在一台没有串口的设备上
怎么弄出任何诊断信息。

## 目录内容

| 路径 | 内容 |
| --- | --- |
| `Platforms/Xiaomi/miroPkg/` | 板级包：`miro.dsc`、`miro.fdf`、`DeviceBuild.py`、内存映射与配置库、`MiroDiag` 自检、`PmicKeysDxe`、`FdtBlob` |
| `Resources/Configs/miro.toml` | boot-shim 与 boot 镜像配置（FD base/size、header v4、gzip、append_dtb） |
| `Resources/DTBs/` | 设备树目录（`miro.dtb` 需自备，见下节） |
| `patches/0001-bootshim-image-size.patch` | ARM64 的 `image_size` 必须覆盖 shim **加上**固件卷 |
| `patches/0002-bds-timeout-15.patch` | `PcdPlatformBootTimeOut` 3 → 15，让屏幕上的日志来得及看完再继续 BDS |

`miroPkg/FdtBlob/` 与 `Resources/DTBs/` 里放的是同一份合并设备树，以 RAW section 嵌在固件卷里。
这份 DTB 和 `RawFiles/` 下的面板命令表都是从本机固件里提取的厂商数据，**不在本仓库里**，
构建前按下一节自行生成。

## 固定值

| 项 | 值 |
| --- | --- |
| UEFI FD base / size | `0xA7100000` / `0x300000` —— 预检拒绝其它任何取值 |
| Platform GUID | `7B1C64D2-3E58-4A9F-9C21-5D8F2A6B4E37` |
| `SOC_TYPE` | 0（SM8750-AB） |
| Framebuffer | 1440 × 3200、32 bpp、行 5760 B、base `0xFC800000` |
| Boot 镜像 | Android header v4、页大小 2048、gzip 内核、追加 DTB |
| Mu_Basecore | `3c9c7b2e211e`（edk2-stable201903-11131-g3c9c7b2e21） |
| 上游基线 | `90721af9041bcf8683d12583cc12ba4e4658a48b` |
| 物理 DRAM 可用天花板 | `0xBFC00000` —— `0xC0000000` 以上不是可用 DRAM |

## 未包含、但构建必需

固件卷会嵌入 UniXNU 与 DarwinBoot，所以构建前这些树必须存在：

- **两份厂商数据**（不入库，需自己从本机固件生成）：
  - `Platforms/Xiaomi/miroPkg/FdtBlob/sm8750-xiaomi-miro.dtb` 与 `Resources/DTBs/miro.dtb`
    —— 同一份合并设备树。取 `vendor_boot` 的 dtb 段作基础 DT，用 `dtbo` 的 overlay 合并：
    `fdtoverlay -i base.dtb -o miro.dtb dtbo_a.dtb`
  - `Platforms/Xiaomi/miroPkg/RawFiles/Panel_xiaomi_o11u_42_02_0a_dsc_cmd.xml`
    —— 由 DT 里 `qcom,mdss_dsi_o11u_42_02_0a_dsc_cmd` 节点的 timing 与 DSI 命令表转出
- `Vendor/UniXNU/package` —— 来自 `UniXNU/UniXNU` 的 `UniXNUPkg`
  （`UniXNU.inf`、`UniXNUDxe.inf`、`UniXNURamDiskDxe.inf`、`UniXNULib`）
- `Vendor/UniXNU/drivers` —— 来自 `UniXNU/DarwinBoot` 的 `DarwinBootPkg`
- `Binaries` —— 厂商设备二进制（上游分支的 submodule）。此处未获再分发许可，请自备对应分支的检出。
- 上述 pin 的 `Mu_Basecore`，以及上游构建会打的五个 Mu_Basecore 补丁
  （`AsmMacroLib`、`Auth-Service`、`Boot-Manager`、`Timer`、`Usb-Bus`）。

## 构建

```sh
# 1. 取上游分支，打本仓库的补丁
git clone https://github.com/iola1999/hackios-mu-silicium
cd hackios-mu-silicium
git checkout 90721af9041bcf8683d12583cc12ba4e4658a48b
git apply ../uefi-miro/patches/0001-bootshim-image-size.patch
git apply ../uefi-miro/patches/0002-bds-timeout-15.patch

# 2. 放入本仓库的板级文件，并按上一节补齐两份厂商数据
cp -a ../uefi-miro/Platforms/Xiaomi/miroPkg Platforms/Xiaomi/
cp ../uefi-miro/Resources/Configs/miro.toml Resources/Configs/
cp miro.dtb                                   Resources/DTBs/
cp miro.dtb                                   Platforms/Xiaomi/miroPkg/FdtBlob/sm8750-xiaomi-miro.dtb
cp Panel_xiaomi_o11u_42_02_0a_dsc_cmd.xml     Platforms/Xiaomi/miroPkg/RawFiles/

# 3. 备齐 vendor 树后构建
python3 build_uefi.py -d miro -r RELEASE
```

产物：`Build/miroPkg/RELEASE_CLANGPDB/FV/SILICIUM_UEFI.fd`（必须恰好 3,145,728 字节）
与 `Mu-miro.img`。

### 怎么弄进机器

固件卷不进任何分区。它和 UEFI boot shim 一起被 gzip 后追加到 `boot.img` 的 **kernel 段**，
从 RAM 里跑：

```sh
fastboot boot boot.img      # boot.img 用 --ramdisk none --kernel-extra <fd> 生成
```

v4 boot header 把 ramdisk 卡在约 2 MiB，所以 64 MiB 的 UniXNU payload 走不了那里，
必须改由 FAT 卷提供。实测数字见
[`docs/abl-to-sec-handoff.zh-CN.md`](docs/abl-to-sec-handoff.zh-CN.md) 第 2 节。

## 包内固化的设备事实

- 面板节点 `qcom,mdss_dsi_o11u_42_02_0a_dsc_cmd`（1440×3200，60 Hz）；DSI 命令表由本机的面板
  节点转出，落在 `RawFiles/Panel_xiaomi_o11u_42_02_0a_dsc_cmd.xml`（自备，不入库）。
- `vol_up` 是 SoC 的 TLMM GPIO 6，不是 PMIC 的 SPMI GPIO，所以 `PmicKeysDxe` 以
  `PMIC_KEYS_HAS_VOLUP 0` 构建，只走 PON 电源键那条路。
- 保留区间（splash `0xfc800000`、ramoops `0xa3500000`、Gunyah `0x80000000`）取自官方设备树，
  不是猜的。

## 已知限制

- 没有 ACPI 表（`AcpiTables.inf` 被注释掉了）。
- `MiroDiag` 把日志画进 framebuffer，所以 debug 构建会在 logo 上叠字；它是自检程序，
  不在正常启动路径上。
- RAM ESP 路径（`MiroEspDxe` + `Resources/miro-esp.img`）在，但**已关闭**：配置卷预期由
  boot 镜像的 FAT initrd 经 `UniXNURamDiskDxe` 提供。两者都不提供时，固件会显示 UniXNU 内置菜单
  和一个空条目列表，因为找不到 `unixnu.toml`。
- 交接之后 XNU 侧还没有输出（见 **现状**）。
- 只在单台零售机上验证过，没有 CI。

## 许可

EDK II 组件为 `BSD-2-Clause-Patent`；见 `LICENSE` 与各文件头。`miroPkg` 派生自 Mu-Silicium
上游的设备包，保留其声明。
