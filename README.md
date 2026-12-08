# uefi-miro

English | [中文](README.zh-CN.md)

Mu-Silicium (EDK II) board firmware for the **Redmi K80 Pro** (codename `miro`, Qualcomm SM8750),
as used by the [UniXNU](https://github.com/UniXNU/UniXNU) port
[`Nanawwa/UniXNU-miro`](https://github.com/Nanawwa/UniXNU-miro).

This repository carries **only the board's own additions** on top of the upstream Mu-Silicium fork
[`iola1999/hackios-mu-silicium`](https://github.com/iola1999/hackios-mu-silicium), so it stays small
and the vendor blobs stay out of it.

Base: upstream commit `90721af9041bcf8683d12583cc12ba4e4658a48b` — apply the two patches in `patches/` on top of it.

## Status

The firmware boots, the configuration volume is found, `unixnu.toml` is parsed, the payload
validates, and `ExitBootServices` is reached. The kernel is entered and takes over the machine.

- **Working end to end:** `fastboot boot` → ABL → boot shim → SEC → `miroPkg` → `DarwinBoot` →
  `ExitBootServices` → kernel entry.
- **Not yet reached:** any output from the kernel itself. After the handoff the machine goes quiet.
  That is expected on a port at this stage, and the reasons it can happen are documented in
  [`docs/abl-to-sec-handoff.md`](docs/abl-to-sec-handoff.md) section 4 and 9.
- **Nothing is ever written to a partition.** Every run is `fastboot boot` straight into RAM.

No vendor firmware, images or device data are published here (`Resources/miro-esp.img` is just an
empty FAT template).

## Documentation

| Document | English | 中文 |
| --- | --- | --- |
| ABL → SEC → XNU handoff notes | [`docs/abl-to-sec-handoff.md`](docs/abl-to-sec-handoff.md) | [`docs/abl-to-sec-handoff.zh-CN.md`](docs/abl-to-sec-handoff.zh-CN.md) |

The handoff notes record what had to be measured rather than assumed on this board: the real DRAM
ceiling, the exact boot_args contract, the two alignment rules the kernel silently depends on, why
the loader's input list never gets written, and how to get any diagnostics at all out of a device
with no serial port.

## What is here

| Path | Contents |
| --- | --- |
| `Platforms/Xiaomi/miroPkg/` | The board package: `miro.dsc`, `miro.fdf`, `DeviceBuild.py`, memory-map and configuration libraries, `MiroDiag` self test, `PmicKeysDxe`, `FdtBlob` |
| `Resources/Configs/miro.toml` | Boot-shim and boot-image configuration (FD base/size, header v4, gzip, append_dtb) |
| `Resources/DTBs/` | Device tree directory (`miro.dtb` must be supplied locally, see below) |
| `patches/0001-bootshim-image-size.patch` | ARM64 `image_size` must cover the shim **plus** the firmware volume |
| `patches/0002-bds-timeout-15.patch` | `PcdPlatformBootTimeOut` 3 -> 15 so the on-screen log can be read before BDS continues |

`miroPkg/FdtBlob/` and `Resources/DTBs/` hold the same merged device tree, embedded as a RAW
section in the firmware volume. That DTB, and the panel command table under `RawFiles/`, are vendor
data extracted from the stock firmware and are **not** part of this repository — generate them
locally as described in the next section.

## Pinned values

| Item | Value |
| --- | --- |
| UEFI FD base / size | `0xA7100000` / `0x300000` — the preflight refuses anything else |
| Platform GUID | `7B1C64D2-3E58-4A9F-9C21-5D8F2A6B4E37` |
| `SOC_TYPE` | 0 (SM8750-AB) |
| Framebuffer | 1440 x 3200, 32 bpp, 5760 B per row, base `0xFC800000` |
| Boot image | Android header v4, page size 2048, gzip kernel, DTB appended |
| Mu_Basecore | `3c9c7b2e211e` (edk2-stable201903-11131-g3c9c7b2e21) |
| Upstream base | `90721af9041bcf8683d12583cc12ba4e4658a48b` |
| Physical DRAM usable ceiling | `0xBFC00000` — above `0xC0000000` is not usable DRAM |

## Not included, required at build time

The firmware volume embeds UniXNU and DarwinBoot, so these trees must exist before building:

- **Two pieces of vendor data** (not in the repository — generate them from your own device):
  - `Platforms/Xiaomi/miroPkg/FdtBlob/sm8750-xiaomi-miro.dtb` and `Resources/DTBs/miro.dtb` —
    the same merged device tree. Take the dtb section of `vendor_boot` as the base DT and merge
    the `dtbo` overlay: `fdtoverlay -i base.dtb -o miro.dtb dtbo_a.dtb`
  - `Platforms/Xiaomi/miroPkg/RawFiles/Panel_xiaomi_o11u_42_02_0a_dsc_cmd.xml` — converted from the
    timing and DSI command table of the `qcom,mdss_dsi_o11u_42_02_0a_dsc_cmd` node in the DT
- `Vendor/UniXNU/package` — `UniXNUPkg` from `UniXNU/UniXNU`
  (`UniXNU.inf`, `UniXNUDxe.inf`, `UniXNURamDiskDxe.inf`, `UniXNULib`)
- `Vendor/UniXNU/drivers` — `DarwinBootPkg` from `UniXNU/DarwinBoot`
- `Binaries` — vendor device binaries (submodule of the upstream fork). Redistribution is not
  granted here; supply your own checkout of the matching branch.
- `Mu_Basecore` at the pin above, and the five Mu_Basecore patches the upstream build applies
  (`AsmMacroLib`, `Auth-Service`, `Boot-Manager`, `Timer`, `Usb-Bus`).

## Build

```sh
# 1. upstream fork, then apply this repository's patches
git clone https://github.com/iola1999/hackios-mu-silicium
cd hackios-mu-silicium
git checkout 90721af9041bcf8683d12583cc12ba4e4658a48b
git apply ../uefi-miro/patches/0001-bootshim-image-size.patch
git apply ../uefi-miro/patches/0002-bds-timeout-15.patch

# 2. drop this repository's board files in, plus the two vendor files from the previous section
cp -a ../uefi-miro/Platforms/Xiaomi/miroPkg Platforms/Xiaomi/
cp ../uefi-miro/Resources/Configs/miro.toml Resources/Configs/
cp miro.dtb                                   Resources/DTBs/
cp miro.dtb                                   Platforms/Xiaomi/miroPkg/FdtBlob/sm8750-xiaomi-miro.dtb
cp Panel_xiaomi_o11u_42_02_0a_dsc_cmd.xml     Platforms/Xiaomi/miroPkg/RawFiles/

# 3. vendor trees, then build
python3 build_uefi.py -d miro -r RELEASE
```

Artifacts: `Build/miroPkg/RELEASE_CLANGPDB/FV/SILICIUM_UEFI.fd` (must be exactly 3,145,728 bytes)
and `Mu-miro.img`.

### Getting it onto the device

The firmware volume does not go into a partition. It is appended to the **kernel segment** of a
`boot.img` together with the UEFI boot shim, gzipped, and booted from RAM:

```sh
fastboot boot boot.img      # boot.img built with --ramdisk none --kernel-extra <fd>
```

A v4 boot header caps the ramdisk at roughly 2 MiB, which is why the 64 MiB UniXNU payload cannot
travel there and has to come from the FAT volume instead. See
[`docs/abl-to-sec-handoff.md`](docs/abl-to-sec-handoff.md) section 2 for the measured numbers.

## Device facts the package encodes

- Panel node `qcom,mdss_dsi_o11u_42_02_0a_dsc_cmd` (1440x3200, 60 Hz); the DSI command table is
  converted from that node into `RawFiles/Panel_xiaomi_o11u_42_02_0a_dsc_cmd.xml` (supply it
  locally, it is not tracked).
- `vol_up` is SoC TLMM GPIO 6, not a PMIC SPMI GPIO, so `PmicKeysDxe` is built with
  `PMIC_KEYS_HAS_VOLUP 0` and only the PON power key path is used.
- Reserved ranges (splash `0xfc800000`, ramoops `0xa3500000`, Gunyah `0x80000000`) come from the
  stock device tree, not from guesswork.

## Known limitations

- No ACPI tables (`AcpiTables.inf` is commented out).
- `MiroDiag` draws its log into the framebuffer, so a debug build shows text over the logo; it is a
  self-test application, not part of the normal boot path.
- The RAM ESP path (`MiroEspDxe` + `Resources/miro-esp.img`) is present but **disabled**: the
  configuration volume is expected to come from the boot image's FAT initrd through
  `UniXNURamDiskDxe`. A firmware built with neither source will show the UniXNU built-in menu and
  an empty entry list, because no `unixnu.toml` can be found.
- The XNU side has no output yet after the handoff (see **Status**).
- Verified only on a single retail unit; no CI.

## License

EDK II components are `BSD-2-Clause-Patent`; see `LICENSE` and the per-file headers. `miroPkg` was
derived from the upstream device packages of the Mu-Silicium fork and keeps their notices.
