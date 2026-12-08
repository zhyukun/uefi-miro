/** @file
  miro platform self-test driver.

  This runs as a DXE driver, so it does not depend on BDS ever launching it. On a
  device with no EFI variable store there is no Boot#### option and BootFwUi is
  always FALSE, so a normal application would never be started.

  Sequence:
    * poll for GOP
    * try to detect whether a text console is actually attached to the panel
      (before BDS' ConnectAll the console devices are not bound yet, so text
      would be silently dropped)
    * draw a geometry test pattern (border, corner blocks, 100 px rulers)
    * once the console is live, print GOP / memory / block-device state as text
    * keep toggling a heartbeat square forever

  Copyright (c) 2026 Project Silicium contributors. SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/PrintLib.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/BlockIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>
#include <Protocol/DevicePath.h>
#include <Guid/FileInfo.h>

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL  *mGop       = NULL;
STATIC EFI_EVENT                      mTimer     = NULL;
STATIC BOOLEAN                        mTextOk    = FALSE;
STATIC BOOLEAN                        mPrinted   = FALSE;
STATIC BOOLEAN                        mDrawn     = FALSE;
STATIC UINTN                          mTicks     = 0;
STATIC UINTN                          mBeat      = 0;

STATIC VOID
FillRect (
  IN UINTN  X,
  IN UINTN  Y,
  IN UINTN  W,
  IN UINTN  H,
  IN UINT8  R,
  IN UINT8  G,
  IN UINT8  B
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Px;

  Px.Blue     = B;
  Px.Green    = G;
  Px.Red      = R;
  Px.Reserved = 0;
  mGop->Blt (mGop, &Px, EfiBltVideoFill, 0, 0, X, Y, W, H, 0);
}

/**
  Read one pixel straight out of the frame buffer memory. Used only as a fallback
  when Blt cannot read the video buffer back.
**/
STATIC UINT32
PeekPixel (
  IN UINTN  X,
  IN UINTN  Y
  )
{
  UINT32  *Row;

  Row = (UINT32 *)((UINT8 *)mGop->Mode->FrameBufferBase +
                   (UINTN)mGop->Mode->Info->PixelsPerScanLine * 4 * Y);
  return Row[X];
}

/**
  Return TRUE if any pixel in the rectangle is not black.
  Blt read-back is preferred; direct memory access is the fallback.
**/
STATIC BOOLEAN
RectHasInk (
  IN UINTN  X,
  IN UINTN  Y,
  IN UINTN  W,
  IN UINTN  H
  )
{
  EFI_STATUS                     Status;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Buf;
  UINTN                          i;
  UINTN                          N;
  BOOLEAN                        Found;

  Found = FALSE;
  Buf   = AllocatePool (W * H * sizeof (EFI_GRAPHICS_OUTPUT_BLT_PIXEL));
  if (Buf != NULL) {
    Status = mGop->Blt (mGop, Buf, EfiBltVideoToBltBuffer, X, Y, 0, 0, W, H, 0);
    if (!EFI_ERROR (Status)) {
      N = W * H;
      for (i = 0; i < N; i++) {
        if ((Buf[i].Red != 0) || (Buf[i].Green != 0) || (Buf[i].Blue != 0)) {
          Found = TRUE;
          break;
        }
      }
    }

    FreePool (Buf);
    if ((!EFI_ERROR (Status)) && Found) {
      return TRUE;
    }
  }

  // Fallback: sample every 4th pixel, direct memory.
  for (i = 0; i < H; i += 2) {
    UINTN  j;
    for (j = 0; j < W; j += 4) {
      if (PeekPixel (X + j, Y + i) != 0) {
        return TRUE;
      }
    }
  }

  return FALSE;
}

/**
  Try to find out whether characters sent to ConOut reach the panel.
  We clear a black rectangle, print one word, then look for non-black pixels.
**/
STATIC BOOLEAN
ProbeConsole (
  VOID
  )
{
  UINTN  W;

  W = mGop->Mode->Info->HorizontalResolution;
  if (W < 400) {
    W = 400;
  }

  FillRect (0, 0, 400, 64, 0, 0, 0);
  gST->ConOut->SetCursorPosition (gST->ConOut, 0, 0);
  Print (L"MiroDiag");
  return RectHasInk (0, 0, 400, 64);
}

STATIC VOID
DrawTestPattern (
  VOID
  )
{
  UINTN  W;
  UINTN  H;
  UINTN  i;

  W = mGop->Mode->Info->HorizontalResolution;
  H = mGop->Mode->Info->VerticalResolution;

  // Black background over the whole visible area.
  FillRect (0, 0, W, H, 0, 0, 0);

  // 12 px white border: proves the whole buffer is addressable.
  FillRect (0, 0, W, 12, 255, 255, 255);
  FillRect (0, H - 12, W, 12, 255, 255, 255);
  FillRect (0, 0, 12, H, 255, 255, 255);
  FillRect (W - 12, 0, 12, H, 255, 255, 255);

  // Corner markers, 160x160: TL red, TR green, BL blue, BR yellow.
  FillRect (12, 12, 160, 160, 255, 0, 0);
  FillRect (W - 172, 12, 160, 160, 0, 255, 0);
  FillRect (12, H - 172, 160, 160, 0, 0, 255);
  FillRect (W - 172, H - 172, 160, 160, 255, 255, 0);

  // Bottom + left rulers: 100 px alternating blocks, countable on the photo.
  for (i = 0; i * 100 < W; i++) {
    UINT8  v = ((i & 1) == 0) ? 255 : 0;
    UINTN  x = i * 100;
    UINTN  w = ((x + 100) > W) ? (W - x) : 100;
    FillRect (x, H - 44, w, 30, v, v, v);
  }

  for (i = 0; i * 100 < H; i++) {
    UINT8  v = ((i & 1) == 0) ? 255 : 0;
    UINTN  y = i * 100;
    UINTN  h = ((y + 100) > H) ? (H - y) : 100;
    FillRect (44, y, 30, h, v, v, v);
  }
}

STATIC VOID
ReportGop (
  VOID
  )
{
  Print (L"MIRO DIAG v5   expect 1440x3200\r\n");
  Print (L"\r\n");
  Print (L"GOP mode=%d max=%d\r\n", mGop->Mode->Mode, mGop->Mode->MaxMode);
  Print (L"GOP res  %dx%d   pitch %d\r\n",
         mGop->Mode->Info->HorizontalResolution,
         mGop->Mode->Info->VerticalResolution,
         mGop->Mode->Info->PixelsPerScanLine);
  Print (L"GOP fmt  %d      base 0x%lx\r\n",
         mGop->Mode->Info->PixelFormat,
         (UINT64)mGop->Mode->FrameBufferBase);
  Print (L"GOP size 0x%lx\r\n", (UINT64)mGop->Mode->FrameBufferSize);
}

STATIC VOID
ReportMemory (
  VOID
  )
{
  EFI_STATUS             Status;
  EFI_MEMORY_DESCRIPTOR  *Map;
  UINTN                  MapSize;
  UINTN                  MapKey;
  UINTN                  DescSize;
  UINT32                 DescVer;
  UINTN                  Count;
  UINTN                  i;
  UINT64                 TotalPages;
  UINT64                 LargestPages;
  UINT64                 LargestBase;

  Map     = NULL;
  MapSize = 0;
  Status  = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSize, &DescVer);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    Print (L"MEM  cannot size map (%r)\r\n", Status);
    return;
  }

  MapSize += 8 * DescSize;
  Map      = AllocatePool (MapSize);
  if (Map == NULL) {
    Print (L"MEM  alloc failed\r\n");
    return;
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (EFI_ERROR (Status)) {
    Print (L"MEM  get failed (%r)\r\n", Status);
    FreePool (Map);
    return;
  }

  Count        = MapSize / DescSize;
  TotalPages   = 0;
  LargestPages = 0;
  LargestBase  = 0;
  for (i = 0; i < Count; i++) {
    EFI_MEMORY_DESCRIPTOR  *D = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + i * DescSize);
    if (D->Type == EfiConventionalMemory) {
      TotalPages += D->NumberOfPages;
      if (D->NumberOfPages > LargestPages) {
        LargestPages = D->NumberOfPages;
        LargestBase  = D->PhysicalStart;
      }
    }
  }

  Print (L"MEM  %d desc, conv %lu MB\r\n", Count, TotalPages * 4096 / (1024 * 1024));
  Print (L"MEM  max run %lu MB @ 0x%lx\r\n",
         LargestPages * 4096 / (1024 * 1024),
         LargestBase);
  FreePool (Map);
}

/**
  Force the storage stack to bind: walk every BlockIo handle and connect it
  recursively. BDS' ConnectAll normally does this, but it happens at boot-option
  time, i.e. after this driver would already have frozen.
**/
STATIC VOID
ForceConnect (
  VOID
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       i;

  Count   = 0;
  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return;
  }

  for (i = 0; i < Count; i++) {
    gBS->ConnectController (Handles[i], NULL, NULL, TRUE);
  }

  FreePool (Handles);
}

/**
  Read the GPT header at LBA1 of a physical disk and dump the partition names.
  Done through BlockIo directly so it works even when PartitionDxe has not run.
**/
STATIC VOID
DumpGpt (
  IN EFI_BLOCK_IO_PROTOCOL  *Bio
  )
{
  EFI_STATUS  Status;
  UINT8       *Hdr;
  UINT8       *Ent;
  UINT8       *Type;
  UINT64      EntryLba;
  UINT64      FirstLba;
  UINT64      LastLba;
  UINT32      NumEnt;
  UINT32      EntSize;
  UINTN       Bytes;
  UINTN       i;
  UINTN       k;
  UINTN       Shown;
  BOOLEAN     Empty;
  CHAR16      *Name;

  if ((Bio->Media == NULL) || (Bio->Media->BlockSize == 0)) {
    return;
  }

  Hdr = AllocatePool (Bio->Media->BlockSize);
  if (Hdr == NULL) {
    return;
  }

  Status = Bio->ReadBlocks (Bio, Bio->Media->MediaId, 1, Bio->Media->BlockSize, Hdr);
  if (EFI_ERROR (Status)) {
    Print (L"     gpt read failed (%r)\r\n", Status);
    FreePool (Hdr);
    return;
  }

  if (CompareMem (Hdr, "EFI PART", 8) != 0) {
    Print (L"     no GPT header at LBA1\r\n");
    FreePool (Hdr);
    return;
  }

  EntryLba = *(UINT64 *)(Hdr + 72);
  NumEnt   = *(UINT32 *)(Hdr + 80);
  EntSize  = *(UINT32 *)(Hdr + 84);
  if ((NumEnt == 0) || (NumEnt > 256) || (EntSize < 128)) {
    Print (L"     gpt header odd: %d entries x %d B\r\n", NumEnt, EntSize);
    FreePool (Hdr);
    return;
  }

  Bytes = NumEnt * EntSize;
  Ent   = AllocatePool (Bytes);
  if (Ent == NULL) {
    FreePool (Hdr);
    return;
  }

  Status = Bio->ReadBlocks (Bio, Bio->Media->MediaId, EntryLba, Bytes, Ent);
  if (EFI_ERROR (Status)) {
    Print (L"     gpt entries read failed (%r)\r\n", Status);
    FreePool (Ent);
    FreePool (Hdr);
    return;
  }

  Print (L"     gpt %d entries, table @LBA %lu\r\n", NumEnt, EntryLba);

  Shown = 0;
  for (i = 0; (i < NumEnt) && (Shown < 8); i++) {
    Type = Ent + i * EntSize;
    Empty = TRUE;
    for (k = 0; k < 16; k++) {
      if (Type[k] != 0) {
        Empty = FALSE;
        break;
      }
    }

    if (Empty) {
      continue;
    }

    FirstLba = *(UINT64 *)(Type + 32);
    LastLba  = *(UINT64 *)(Type + 40);
    Name     = (CHAR16 *)(Type + 56);

    Print (L"      %d %s  %lu KB\r\n",
           i,
           Name,
           (LastLba - FirstLba + 1) * Bio->Media->BlockSize / 1024);
    Shown++;
  }

  FreePool (Ent);
  FreePool (Hdr);
}

STATIC VOID
ReportBlocks (
  VOID
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       i;

  Count   = 0;
  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Count == 0)) {
    Print (L"BIO  none - no block device\r\n");
    if (Handles != NULL) {
      FreePool (Handles);
    }

    return;
  }

  Print (L"BIO  %d block device(s)\r\n", Count);

  for (i = 0; (i < Count) && (i < 3); i++) {
    EFI_BLOCK_IO_PROTOCOL  *Bio;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[i], &gEfiBlockIoProtocolGuid, (VOID **)&Bio))) {
      continue;
    }

    Print (L"  [%d] bs %d  %lu MB%s\r\n",
           i,
           Bio->Media->BlockSize,
           (UINT64)(Bio->Media->LastBlock + 1) * Bio->Media->BlockSize / (1024 * 1024),
           Bio->Media->LogicalPartition ? L" (part)" : L" (disk)");

    if (!Bio->Media->LogicalPartition) {
      DumpGpt (Bio);
    }
  }

  if (Count > 3) {
    Print (L"  ... %d more\r\n", Count - 3);
  }

  FreePool (Handles);
}

/**
  Report whether a UniXNU config actually exists on a mounted FAT volume, and
  what the volume's \\EFI directory looks like.
**/
STATIC VOID
ReportFs (
  VOID
  )
{
  EFI_STATUS                       Status;
  EFI_HANDLE                       *Handles;
  UINTN                            Count;
  UINTN                            i;
  UINTN                            j;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *Dir;
  EFI_FILE_INFO                    *Info;
  UINT8                            *Buf;
  UINTN                            Sz;

  Count   = 0;
  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || (Count == 0)) {
    Print (L"FS   none - no FAT volume mounted\r\n");
    if (Handles != NULL) {
      FreePool (Handles);
    }

    return;
  }

  Print (L"FS   %d volume(s)\r\n", Count);

  for (i = 0; (i < Count) && (i < 2); i++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[i], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs))) {
      continue;
    }

    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status)) {
      Print (L"  [%d] OpenVolume failed (%r)\r\n", i, Status);
      continue;
    }

    Dir    = NULL;
    Status = Root->Open (Root, &Dir, L"\\EFI\\UniXNU\\unixnu.toml", EFI_FILE_MODE_READ, 0);
    Print (L"  [%d] \\EFI\\UniXNU\\unixnu.toml : %r\r\n", i, Status);
    if (!EFI_ERROR (Status)) {
      Dir->Close (Dir);
    }

    Dir    = NULL;
    Status = Root->Open (Root, &Dir, L"\\EFI", EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR (Status)) {
      Print (L"  [%d] no \\EFI directory\r\n", i);
      Root->Close (Root);
      continue;
    }

    Buf = AllocatePool (1024);
    if (Buf == NULL) {
      Dir->Close (Dir);
      Root->Close (Root);
      continue;
    }

    Print (L"  [%d] \\EFI:\r\n", i);
    for (j = 0; j < 6; j++) {
      Sz     = 1024;
      Status = Dir->Read (Dir, &Sz, Buf);
      if (EFI_ERROR (Status) || (Sz == 0)) {
        break;
      }

      Info = (EFI_FILE_INFO *)Buf;
      Print (L"      %s%s\r\n",
             Info->FileName,
             (Info->Attribute & EFI_FILE_DIRECTORY) ? L"\\" : L"");
    }

    FreePool (Buf);
    Dir->Close (Dir);
    Root->Close (Root);
  }

  FreePool (Handles);
}

/**
  Count console input handles - this is exactly what UniXNULib' HasInput looks
  at - and show the first node of each device path.
**/
STATIC VOID
ReportInput (
  VOID
  )
{
  EFI_STATUS                Status;
  EFI_HANDLE                *Handles;
  UINTN                     Count;
  UINTN                     CountEx;
  UINTN                     i;
  EFI_DEVICE_PATH_PROTOCOL  *Dp;

  Count   = 0;
  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    Count = 0;
  }

  CountEx = 0;
  if (Handles != NULL) {
    FreePool (Handles);
  }

  Handles = NULL;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInputExProtocolGuid, NULL, &CountEx, &Handles))) {
    FreePool (Handles);
  }

  Print (L"IN   %d SimpleTextIn, %d TextInputEx\r\n", Count, CountEx);

  Handles = NULL;
  Count   = 0;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }

  for (i = 0; (i < Count) && (i < 3); i++) {
    Dp     = NULL;
    Status = gBS->HandleProtocol (Handles[i], &gEfiDevicePathProtocolGuid, (VOID **)&Dp);
    if (EFI_ERROR (Status) || (Dp == NULL)) {
      Print (L"  [%d] no device path\r\n", i);
      continue;
    }

    Print (L"  [%d] dp %d/%d len %d\r\n", i, Dp->Type, Dp->SubType, Dp->Length);
  }

  FreePool (Handles);
}

STATIC VOID
DrawHeartbeat (
  VOID
  )
{
  UINTN  W;
  UINTN  H;

  W = mGop->Mode->Info->HorizontalResolution;
  H = mGop->Mode->Info->VerticalResolution;

  if ((mBeat & 1) == 0) {
    FillRect (W - 236, H / 2 - 96, 192, 192, 0, 255, 0);
  } else {
    FillRect (W - 236, H / 2 - 96, 192, 192, 255, 0, 255);
  }
}

STATIC VOID
PrintAll (
  VOID
  )
{
  UINTN  W;
  UINTN  H;

  W = mGop->Mode->Info->HorizontalResolution;
  H = mGop->Mode->Info->VerticalResolution;

  // Clear a text area, keep the border and rulers visible.
  FillRect (80, 200, W - 340, H - 460, 0, 0, 0);
  FillRect (80, H - 250, W - 340, 40, 0, 0, 0);

  gST->ConOut->SetCursorPosition (gST->ConOut, 12, 14);
  ReportGop ();
  Print (L"\r\n");
  ReportMemory ();
  Print (L"\r\n");
  ReportBlocks ();
  Print (L"\r\n");
  ReportFs ();
  Print (L"\r\n");
  ReportInput ();
  Print (L"\r\n");
  Print (L"HB alive - vol- down, power enter\r\n");
}

STATIC
VOID
EFIAPI
MiroDiagTimer (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (mGop == NULL) {
    if (EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&mGop))) {
      mGop = NULL;
      return;
    }
  }

  mTicks++;

  // MiroDiag: freeze after 6 s - from there on the screen belongs to UniXNU.
  if (mTicks > 24) {
    return;
  }

  // Stage 1: keep probing whether characters actually reach the panel.
  if ((!mTextOk) && (mTicks <= 12)) {
    if (!mDrawn) {
      DrawTestPattern ();
      mDrawn = TRUE;
    }

    if (ProbeConsole ()) {
      mTextOk = TRUE;
    }

    DrawHeartbeat ();
    mBeat++;
    return;
  }

  // Stage 2: paint the full screen once the console state is settled.
  if (!mDrawn) {
    DrawTestPattern ();
    mDrawn = TRUE;
  }

  // Storage has to be connected before the survey is useful: PartitionDxe and Fat
  // only bind inside BDS' ConnectAll, which is much later than this timer.
  if (mTicks == 6) {
    ForceConnect ();
  }

  if (mTextOk && (!mPrinted) && (mTicks >= 8)) {
    DrawTestPattern ();
    PrintAll ();
    mPrinted = TRUE;
  }

  if (!mTextOk && (mTicks == 25)) {
    // No console: permanent yellow marker instead of text.
    FillRect (600, 180, 240, 40, 255, 255, 0);
  }

  // One redraw at 10 s, i.e. before BDS gives up waiting and starts the menu.
  if (mTextOk && mPrinted && (mTicks == 20)) {
    DrawTestPattern ();
    PrintAll ();
  }

  DrawHeartbeat ();
  mBeat++;
}

EFI_STATUS
EFIAPI
MiroDiagEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  mGop = NULL;
  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&mGop))) {
    // GOP is already installed: nothing to do here, the timer will paint.
  }

  Status = gBS->CreateEvent (
                  EVT_TIMER | EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  MiroDiagTimer,
                  NULL,
                  &mTimer
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->SetTimer (mTimer, TimerPeriodic, 500 * 1000);
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (mTimer);
    return Status;
  }

  return EFI_SUCCESS;
}
