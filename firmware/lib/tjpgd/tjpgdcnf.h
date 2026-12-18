/*----------------------------------------------*/
/* TJpgDec System Configurations R0.03          */
/*----------------------------------------------*/
/* Project changes (CH32V203 + ST7789):
 *  - every option is wrapped in #ifndef so it can be overridden with -D
 *  - defaults: RGB565, no descaling
 *  - JD_RGB565_BE added (see tjpgd.c, end of mcu_output) */

#ifndef JD_SZBUF
#define	JD_SZBUF		512
#endif
/* Specifies size of stream input buffer */

#ifndef JD_FORMAT
#define JD_FORMAT		1
#endif
/* Specifies output pixel format.
/  0: RGB888 (24-bit/pix)
/  1: RGB565 (16-bit/pix)
/  2: Grayscale (8-bit/pix)
*/

#ifndef JD_RGB565_BE
#define JD_RGB565_BE	1
#endif
/* Byte order of the RGB565 output (JD_FORMAT == 1 only). [project addition]
/  0: native uint16_t (little-endian on RISC-V)
/  1: big-endian byte stream (MSB first), as the ST7789 expects on RAMWR
*/

#ifndef JD_USE_SCALE
#define	JD_USE_SCALE	0
#endif
/* Switches output descaling feature.
/  0: Disable
/  1: Enable
*/

#ifndef JD_TBLCLIP
#define JD_TBLCLIP		1
#endif
/* Use table conversion for saturation arithmetic. A bit faster, but increases 1 KB of code size.
/  0: Disable
/  1: Enable
*/

#ifndef JD_FASTDECODE
#define JD_FASTDECODE	1
#endif
/* Optimization level
/  0: Basic optimization. Suitable for 8/16-bit MCUs.
/  1: + 32-bit barrel shifter. Suitable for 32-bit MCUs.
/  2: + Table conversion for huffman decoding (wants 6 << HUFF_BIT bytes of RAM)
*/
