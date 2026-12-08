# miro (SM8750 / `sun`) — ABL → SEC → XNU handoff notes

English | [中文](abl-to-sec-handoff.zh-CN.md)

For anyone pushing a self-built UEFI into `fastboot` on the Redmi K80 Pro / POCO F7 Ultra
(`miro`, Qualcomm SM8750) and then handing the machine over to an XNU kernel.

This document contains **only what has been proven on real hardware or verified line by line
against source**. Anything still under investigation is deliberately absent. No binaries, no
images, no vendor blobs.

Platform note: `miro` is the same SoC codename on the K80 Pro and the POCO F7 Ultra
(`24122RKC7G`), but the **DTBO and board configuration differ** — the DTB and `miro.toml`
must be swapped per target.

---

## 1. The chain

```
fastboot boot boot.img
  └─ ABL (Android bootloader)
       └─ boot shim (kernel segment of boot.img, gzip)
            └─ decompresses to (shim + UEFI FD) concatenated
                 └─ SEC
                      └─ miroPkg (Mu_Basecore platform)
                           └─ DarwinBoot.efi (UniXNU loader driver)
                                └─ ExitBootServices → br kernel entry
```

The important part: **it is always `fastboot boot`, straight into RAM, no partition is touched.**
Firmware, payload and kernel all live inside one `boot.img`, with `--ramdisk none`.

You can watch the chain complete on the panel: the console prints
`inputs validated; exiting boot services` before the kernel's own colour bar appears.

---

## 2. boot.img hard constraints (ABL side)

| Item | Measured value / conclusion |
| --- | --- |
| boot header | `header_version = 4` (see `Resources/Configs/miro.toml`) |
| ramdisk | under a v4 header the cap is **roughly 2 MiB**; a 64 MiB payload does not fit — ABL rejects or truncates it |
| where the firmware goes | into the **kernel segment's extra data** (`bootimg --ramdisk none --kernel-extra`), gzipped together with the shim |
| FD placement | `[uefi_fd] base = 0xA7100000 size = 0x300000` (3 MiB, fixed) |
| image as built | 12,337,152 B; `ramdisk_size = 0` (the whole payload rides in the kernel segment) |

Two roads not to take:

1. **Probing the size limit with a small 2 MiB ramdisk.** The limiting factor is `header_version = 4`
   itself, not the size of what you stuffed in.
2. **Rewriting the GPT to create a `linux` partition.** `userdata` is ~478 GiB, but `oops` is only
   16 MiB and cannot hold a 64 MiB payload; changing the GPT costs far more than it buys.

---

## 3. The device tree ABL hands you is not a memory map

In the DTB ABL passes (957,596 B on miro):

- `/memory`'s `reg` is **masked to `0x0 + 0x0`** — you have to measure the RAM yourself.
- Three regions are real and useful, and all three are inside the range you must avoid:
  - `xbl_ramdump_region@0xb8000000` + `0x200000`
  - `tz_merged_region@0xd8000000`, `hwfence-shmem@0xd4e23000`
  - `splash_region 0xfc800000` + `0x2b00000` (framebuffer, see section 8)

**Conclusion:** neither the UEFI memory map nor ABL's DT can be taken as the sole source.
Verify both by measurement.

---

## 4. This board's DRAM is fenced (the most expensive lesson)

- Writing segment by segment, printing a line every 8 MB: **usable up to `0xC0000000`**, all fine.
- **Above `0xC0000000` is not DRAM we can use.** Writes are accepted and then discarded; reads
  return a **fixed external value** `0x0800000003000000`, byte-identical across reboots.
- Trying to widen the window to 3 GiB traps at `Synchronous Exception at 0xD19DD1AC`.
- Following the UEFI memory map instead traps the same way.

So the **window ceiling handed to XNU is `0xBFC00000`** (3 GiB − 4 MiB).

XNU builds page tables for exactly as much memory as you claim. Claim too much (for example the
256 MiB default sitting in the DT) and it will treat the fenced range as RAM; the page tables turn
to garbage on the spot. The symptom is "kernel takes over, then long silence, no output at all".
The kernel has not hung — the memory you gave it was not real.

---

## 5. The handoff contract: XNU takes exactly one argument

From a line-by-line read of `osfmk/arm64/start.s`:

- `_start` is a single instruction, `b start_first_cpu`;
- the first instruction of `start_first_cpu` is `msr vbar_el1, x0` — **the kernel takes VBAR back
  immediately**, so any vector table you installed in UEFI does not survive the first instruction;
- then `mov x20, x0`, `ldr x22, [x20, BA_VIRT_BASE]`, …

**The kernel takes exactly one input: `x0` = the physical address of boot_args.** Any C call before
the jump (even one that only draws a bar) clobbers `x0–x5` per AAPCS64. Reload `x0`, zero `x1`, then
branch:

```asm
mov x0, x19        ; boot_args PA
mov x1, xzr
br  x20            ; kernel entry
```

Two alignment rules that are not optional:

1. **The kernel base must be 2 MiB congruent with the physical base the DarwinBoot side reports.**
   `create_l2_block_entries` builds V=P mappings in 2 MiB blocks, so the low 21 bits on both sides
   must agree.
2. **The window size must be a whole number of 2 MiB blocks**, counted from the Mach-O header
   offset: `(MemorySize - mach_header_offset) >> 21`. The remainder is **silently dropped** — those
   megabytes are reported to the kernel as usable while never being mapped.

---

## 6. boot_args

The struct is `0x480` bytes, aligned field by field with XNU's `pexpert/arm64/boot.h` and guarded
with `STATIC_ASSERT`. `Revision = 2`, `Version = 2`, satisfying `kBootArgsRevision2`.

Offsets relative to the start of the struct, for the fields we actually fill and rely on:

| Offset | Field |
| --- | --- |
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

`topOfKernelData` deserves its own paragraph. In `arm_vm_init.c`,
`first_avail_phys = avail_start = args->topOfKernelData`, and the physical page allocator hands out
memory **upward from there**. A grep across the whole tree confirms that **no XNU code allocates
downward from `topOfKernelData`**. That conclusion saves real time: if a page placed above
`topOfKernelData` gets scribbled on, the culprit is not XNU's allocator.

Separately, the exception and interrupt stacks in `start.s` take their SP from `excepstack_top` /
`intstack_top` **inside the image**, unrelated to `topOfKernelData`. The assumption "the kernel
drops its SP onto our record page the moment it starts" is simply wrong.

---

## 7. Why the loader's input list is never written

`kernel.macho.adt` (12,180 B, FDT) has 21 properties under `/chosen`. The relevant ones:

| Property | Value |
| --- | --- |
| `dram-base` | `0x80000000` |
| `dram-size` | `0x80000000` |
| `darwinboot-memory-size` | `0x10000000` (256 MiB) |
| `random-seed` | 256 B |
| `text-fixups` | 232 B |
| `root-matching` | 171 B |

Root node: `model = iPad7,1`, `target-type = J120`.
`/chosen/memory-map` contains only `PackedRAMDisk` (all zero) and `TrustCache` (all zero) —
**there is no `RAMDisk` entry**.

**`darwinboot-loader-inputs` is missing**, and the consequences chain:

1. the loader cannot find the property ⇒ `InputsOffset` stays `MAX_UINTN`;
2. therefore `LocateInputs` / `DarwinDescribeInputs` / `DarwinWriteInputs` are all skipped;
3. the kernel is **never told where the payload volume or the initrd is**.

The symptom is easy to recognise: the two on-screen input offset/length fields read 0 forever,
while the handoff itself succeeds. Note this is "the code was never reached", not "the code failed".

If you do add the property, `AdtNode` validates it strictly:

- the length must be **exactly** `DARWIN_INPUT_COUNT(2) × DARWIN_INPUT_RECORD_SIZE(32) = 64` bytes;
- the content must be all zero;
- otherwise boot is refused with `EFI_COMPROMISED_DATA`.

`darwinboot-memory-excluded` is missing too, so the window goes through the `AllocateWindow` branch
rather than `AllocateSpan`. And the 256 MiB in `darwinboot-memory-size` sits above the `0xBFC00000`
ceiling, so the allocation has to be narrowed afterwards by your own code (section 4).

---

## 8. Surviving without a serial port

There is no usable log port on miro, so diagnostics must be built. All four of these worked on
real hardware:

1. **Draw straight into the GOP framebuffer.** `splash_region` is at `0xfc800000`,
   1440×3200×32, 5760 B per row. Mu's console font is a built-in 8×19 bitmap with no size PCD, so
   "big enough to photograph" means scaling a 5×12 glyph 4× and writing it into VRAM yourself.
2. **Encode the current EL in a colour bar.** The top bar changes colour per EL, so you can see at
   a glance whether the handoff landed in EL1 or EL2.
   **Warning: our first "blue bar" was drawn by our own fault handler; only the green bar means
   EL1.** Never mistake your own diagnostics for evidence.
3. **A fault catcher.** `DarwinVectors` (16×128, all `b trap`) plus a dump of ESR/FAR/ELR/SPSR/
   TTBR0/TTBR1/SCTLR/TCR/SP in large text. The first genuine fault it caught was `ESR 96000047`
   (EC=0x25, same-EL data abort, DFSC=7, L3 translation fault, WnR=1 write) with FAR of only
   `0x22A31`. Root cause: **we failed to preserve `x0` across our own `bl`.** Expect the first
   catch to be your own bug.
4. **A cross-reboot record page.** Once the MMU is on, writes go through the cache; `dsb` alone is
   not enough, **you must `dc civac`** or you read stale values after a reboot.

Where that record page lives matters too:

- **It must sit in real DRAM** — no longer above `0xC0000000`;
- **it must not sit in memory the kernel considers usable.** We first placed it at window +96 MB;
  the kernel allocated it and scribbled it flat — our marker `0x42535453` came back as `0x42505450`
  while the counter on the same page kept incrementing normally (two fields corrupted differently,
  so this was not a wholesale offset shift).
- Placing it in the loader head (`Address .. Address + HeadSize`) is more stable: XNU treats it as
  reserved and does not allocate it, while the KVA stays mapped, so the loader can read and write it.

---

## 9. Pitfalls, looked up by symptom

| Symptom | Real cause |
| --- | --- |
| boot menu never appears, phone cuts power | the payload label `MIROESP` is 7 characters but UniXNU's `RamDiskDxe` does an **8-byte `CompareMem`**, so the NUL overwrote the space in the BPB; pad to field width and assert it at compile time |
| installed exception vectors have no effect | the copy loop pushed `x9` past the end of the stub, so `msr vbar_el1, x9` pointed at blank memory |
| crash on the very first access after enabling the MMU | architectural contradiction: `TCR_EL1 = 0` while `SCTLR.M = 1`; we bypass it by turning the MMU off deliberately and never dug into the root cause |
| kernel silent, no output | three candidates: window eating the fenced range, `x0` clobbered, 2 MiB block truncation. Eliminate one at a time, never two at once |
| jumps into the weeds after changing `bl` to `b` | `common_start` does `mov x19, lr`, and `bl` pollutes `lr`; keep `bl` only at call sites that genuinely need `lr` preserved |

---

## 10. Rules for instrumenting the kernel

To learn where the kernel gets to without any log, we carve code caves into the NOP padding of
`__TEXT` and hang progress probes there. A few rules were learned the hard way:

1. **Use only `x16` / `x17`. Never touch `x18`** — on Darwin it holds the slide, and one write to it
   is an instant avalanche of random page faults.
2. Enter a site with `b` and leave the cave with `b`. **Do not use `bl`** unless the enclosing
   function has already saved `lr` (`x30`), or the return address is destroyed.
3. **Never copy PC-relative instructions into the cave verbatim** (`adrp` / `adr` / `ldr =literal`).
   The cave and the original site are not in the same page, so the computed address is wrong.
   Derive constant addresses as an offset from a known base instead.
4. Writes from inside the cave need the same `dc civac` treatment to survive a reboot.
5. The three `msr vbar_el1` sites inside `__TEXT` were NOP'd during bring-up, otherwise the kernel
   swaps our vector table out the moment it starts. **This is a debug measure, not a fix** — restore
   all three once you want the kernel to own its exceptions.

---

## 11. A real address layout (worked example)

These are not universal constants. They are one self-consistent snapshot of our current
configuration, useful for seeing how the numbers relate:

| Item | Value |
| --- | --- |
| kernel Mach-O base VA | `0xFFFFFFF00427C000` |
| load physical base `Address` | `0xB927C000` |
| `__TEXT` VA | `0xFFFFFFF007004000` (PA `Address + 0x2D88000`) |
| entry `_start` | VA `0xFFFFFFF007421488` / PA `0xBC421488` |
| boot_args PA | `0xBD3F8000` |
| owned / window ceiling | `0x10000000` requested / ceiling `0xBFC00000` |
| framebuffer | base `0xFC800000`, 1440×3200×32, 5760 B per row |

The two conversions (equivalent, use either):

```
file_offset = VA - 0xFFFFFFF007004000
PA          = Address + (VA - Kernel.Base)
```

---

## 12. What this document does not cover

Scope fences, stated explicitly to avoid misleading anyone:

- **It does not solve the current problem of "kernel goes silent after the handoff".** The chain
  completes, `ExitBootServices` succeeds, the colour bar is drawn, and then there is no further
  output. That is a **confirmed observation**; the cause is still under investigation and no
  conclusion is included here.
- It does not cover any **per-version** debugging scaffolding (exact probe offsets, record-page slot
  encoding, cross-version reading comparisons). Those change with every layout revision; documenting
  them would only mislead.
- It does not cover dual-boot installation or switching schemes.
- It does not cover drivers, late pmap work, launchd or userspace — we have not got there.
- Every number here is verified only on **this firmware revision, this SoC, this payload layout**.
  Change `Address`, the window, or the payload layout, and the whole table in section 11 has to be
  recomputed.

---

## 13. Changes we can hand over as patches

Everything on our side can be turned into patches:

- `DarwinBootPkg`: fault catcher / large-text diagnostics / cross-reboot record page;
- `--kernel-extra` support in `bootimg.py` and `cli.py`;
- kernel-side boot progress probes (NOP caves, `b` in / `b` out, no `lr` pollution);
- a compile-time assertion on the payload label length.

Tell me which one you need and it will be prepared per file, with the rationale for each edit and
the corresponding on-device readings.
