VOID
GetFbPositions (
  IN  EFI_PHYSICAL_ADDRESS        FbBase,
  IN  UINT64                      FbLength,
  IN  UINT8                       FontScale,
  OUT EFI_FRAME_BUFFER_POSITION **CurrentPosition,
  OUT EFI_FRAME_BUFFER_POSITION  *MaxPosition)
{
  EFI_FRAME_BUFFER_POSITION LocalMaxPosition;
  UINT32                   *CursorMagic;

  // Place magic signature right before CurrentPosition at the tail of Display Reserved
  CursorMagic      = (UINT32 *)(FbBase + FbLength - sizeof (EFI_FRAME_BUFFER_POSITION) - sizeof (UINT32));
  *CurrentPosition = (EFI_FRAME_BUFFER_POSITION *)(FbBase + FbLength - sizeof (EFI_FRAME_BUFFER_POSITION));

  // Calculate Max Positions
  LocalMaxPosition.XPos = FB_WIDTH  / ((FONT_WIDTH  + 1) * FontScale);
  LocalMaxPosition.YPos = FB_HEIGHT / ((FONT_HEIGHT - 4) * FontScale);

  // Initialize or reset cursor if uninitialized or out of bounds
  if (*CursorMagic != 0x53494C49 ||
      (*CurrentPosition)->XPos >= LocalMaxPosition.XPos ||
      (*CurrentPosition)->YPos >= LocalMaxPosition.YPos) {
    *CursorMagic             = 0x53494C49;
    (*CurrentPosition)->XPos = 0;
    (*CurrentPosition)->YPos = 0;
  }

  // Pass Max Position
  *MaxPosition = LocalMaxPosition;
}
