/**
 * @file ImageWriter.h
 * @brief Escritor de PNG sin dependencias, 8 bits y 16 bits, CON compresión real.
 *
 * Codificador propio (filtros de fila + DEFLATE con Huffman fijo y LZ77 + CRC32/Adler32) para que el
 * motor guarde PNG estándar sin arrastrar stb_image_write ni zlib. La razón de no usar
 * `stbi_write_png` no es la dependencia: es que **no sabe escribir 16 bits**, y el horneado de altura
 * del planeta los necesita (a 8 bits la elevación se cuantizaría a 78 m).
 *
 * Incompressible data does not grow: if fixed Huffman would make it larger, a "stored" block is
 * written instead. See docs/history/2026-08-12-png-writer-uncompressed.md
 * único. `tests/IO/TestImageWriter.cpp` verifica la ida y vuelta contra el inflate de stb_image, que
 * es un decodificador ajeno: es la única forma de detectar un error de empaquetado de bits.
 */
#pragma once

#include <string>

namespace Haruka::IO {

/**
 * @brief Writes an 8-bit PNG. `channels` = 3 (RGB) or 4 (RGBA).
 * @param pixels row-major, **top-to-bottom**, `w*h*channels` bytes.
 * @return false on bad args or file-open failure.
 */
bool writePNG(const std::string& path, int w, int h, int channels, const unsigned char* pixels);

/**
 * @brief Writes a 16-bit GRAYSCALE PNG (color type 0, bit depth 16, big-endian).
 * @param gray row-major, **top-to-bottom**, `w*h` samples in HOST byte order.
 * @return false on bad args or file-open failure.
 */
bool writePNG16(const std::string& path, int w, int h, const unsigned short* gray);

} // namespace Haruka::IO

