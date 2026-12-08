/* tjpgdcnf.h — TJpgDec configuration for the Photos app (NumWorks N0120).
 * The bridge sends JPEGs already sized for the screen, so no scaling. */
#ifndef PHOTOS_TJPGDCNF_H
#define PHOTOS_TJPGDCNF_H

#define JD_SZBUF           512   /* stream input buffer */
#define JD_FORMAT          1     /* RGB565, the display's own format */
#define JD_USE_SCALE       0
#define JD_TBLCLIP         1     /* table saturation: a bit faster, +1 KB */
#define JD_FASTDECODE      1     /* 32-bit barrel shifter (Cortex-M7) */
#define JD_DEFAULT_HUFFMAN 0

#endif
