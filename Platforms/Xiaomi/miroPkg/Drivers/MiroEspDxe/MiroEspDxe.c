/** @file
  Publish the FAT image embedded in the firmware volume as a read-only block
  device, so PartitionDxe and the FAT driver bind it and UniXNU sees a real
  volume with \EFI\UniXNU\unixnu.toml on it.

  This is the non-destructive half of the port: the phone never gets written to,
  the "ESP" lives in firmware-volume memory, and the image is replaced by a real
  UFS partition later on.

  Copyright (c) 2026 Project Silicium contributors. SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/DxeServicesLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>

//
// GUID of the FREEFORM file that carries the FAT image (see miro.fdf).
//
STATIC CONST EFI_GUID  mEspFileGuid = {
  0x3B2C8A11, 0x7D4E, 0x4F62, { 0x91, 0xC5, 0x2A, 0x6B, 0x8E, 0xD4, 0x53, 0xA7 }
};

#define ESP_BLOCK_SIZE  512

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} ESP_DEVICE_PATH;
#pragma pack()

STATIC ESP_DEVICE_PATH       mDevicePath = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { (UINT8)sizeof (VENDOR_DEVICE_PATH), (UINT8)(sizeof (VENDOR_DEVICE_PATH) >> 8) } },
    { 0x6C1D4B52, 0x3E77, 0x4A90, { 0xB3, 0x8D, 0x51, 0x2F, 0x77, 0x04, 0xC9, 0x1E } }
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC UINT8                *mEspBase;
STATIC UINTN                 mEspBytes;
STATIC EFI_BLOCK_IO_MEDIA    mMedia;
STATIC EFI_BLOCK_IO_PROTOCOL mBlockIo;

STATIC
EFI_STATUS
EFIAPI
EspReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  )
  {
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
EspReadBlocks (
  IN  EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                 MediaId,
  IN  EFI_LBA                Lba,
  IN  UINTN                  BufferSize,
  OUT VOID                   *Buffer
  )
{
  if (MediaId != mMedia.MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if ((BufferSize == 0) || ((BufferSize % mMedia.BlockSize) != 0)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if (Lba > mMedia.LastBlock) {
    return EFI_INVALID_PARAMETER;
  }

  if (((UINT64)Lba * mMedia.BlockSize + BufferSize) > (UINT64)mEspBytes) {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (Buffer, mEspBase + (UINT64)Lba * mMedia.BlockSize, BufferSize);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
EspWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  )
{
  return EFI_WRITE_PROTECTED;
}

STATIC
EFI_STATUS
EFIAPI
EspFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
MiroEspDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  Handle;
  UINTN       Size;

  Size   = 0;
  Status = GetSectionFromAnyFv (&mEspFileGuid, EFI_SECTION_RAW, 0, (VOID **)&mEspBase, &Size);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "MiroEsp: image not found in the FV (%r)\n", Status));
    return Status;
  }

  if ((Size < ESP_BLOCK_SIZE) || ((Size % ESP_BLOCK_SIZE) != 0)) {
    DEBUG ((DEBUG_ERROR, "MiroEsp: image size %d is not a multiple of %d\n", Size, ESP_BLOCK_SIZE));
    return EFI_COMPROMISED_DATA;
  }

  mEspBytes = Size;

  ZeroMem (&mMedia, sizeof (mMedia));
  mMedia.MediaId          = 1;
  mMedia.RemovableMedia   = FALSE;
  mMedia.MediaPresent     = TRUE;
  mMedia.LogicalPartition = FALSE;
  mMedia.ReadOnly         = TRUE;
  mMedia.WriteCaching     = FALSE;
  mMedia.BlockSize        = ESP_BLOCK_SIZE;
  mMedia.IoAlign          = 0;
  mMedia.LastBlock        = (EFI_LBA)(Size / ESP_BLOCK_SIZE) - 1;

  mBlockIo.Revision    = EFI_BLOCK_IO_PROTOCOL_REVISION;
  mBlockIo.Media       = &mMedia;
  mBlockIo.Reset       = EspReset;
  mBlockIo.ReadBlocks  = EspReadBlocks;
  mBlockIo.WriteBlocks = EspWriteBlocks;
  mBlockIo.FlushBlocks = EspFlushBlocks;

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiBlockIoProtocolGuid,
                  &mBlockIo,
                  &gEfiDevicePathProtocolGuid,
                  &mDevicePath,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "MiroEsp: install failed (%r)\n", Status));
    return Status;
  }

  DEBUG ((DEBUG_INFO, "MiroEsp: %d bytes published, %ld blocks\n", Size, mMedia.LastBlock + 1));
  return EFI_SUCCESS;
}
