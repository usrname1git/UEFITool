/* ffscompress.cpp

Copyright (c) 2026, UEFITool contributors. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#include "ffscompress.h"
#include "utility.h"
#include "ffs.h"
#include "Tiano/EfiTianoCompress.h"
#include "LZMA/LzmaCompress.h"
#include "LZMA/SDK/C/Bra.h"
#include "zlib/zlib.h"
#include "brotli/include/brotli/encode.h"

#include <cstdlib>
#include <cstring>
#include <vector>

USTATUS gzipCompress(const UByteArray & input, UByteArray & output)
{
    output.clear();

    z_stream stream = {};
    stream.zalloc = Z_NULL;
    stream.zfree = Z_NULL;
    stream.opaque = Z_NULL;

    int ret = deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 | 16, 8, Z_DEFAULT_STRATEGY);
    if (ret != Z_OK)
        return U_GZIP_COMPRESSION_FAILED;

    stream.next_in = (Bytef*)(input.isEmpty() ? nullptr : input.constData());
    stream.avail_in = (uInt)input.size();

    while (ret == Z_OK) {
        Bytef out[0x4000];
        stream.next_out = out;
        stream.avail_out = sizeof(out);
        ret = deflate(&stream, Z_FINISH);
        if ((ret == Z_OK || ret == Z_STREAM_END) && stream.avail_out != sizeof(out))
            output += UByteArray((const char*)out, (int)(sizeof(out) - stream.avail_out));
    }

    deflateEnd(&stream);
    return ret == Z_STREAM_END ? U_SUCCESS : U_GZIP_COMPRESSION_FAILED;
}

USTATUS zlibCompress(const UByteArray & input, UByteArray & output)
{
    output.clear();

    z_stream stream = {};
    stream.zalloc = Z_NULL;
    stream.zfree = Z_NULL;
    stream.opaque = Z_NULL;

    int ret = deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15, 8, Z_DEFAULT_STRATEGY);
    if (ret != Z_OK)
        return U_ZLIB_COMPRESSION_FAILED;

    stream.next_in = (Bytef*)(input.isEmpty() ? nullptr : input.constData());
    stream.avail_in = (uInt)input.size();

    while (ret == Z_OK) {
        Bytef out[0x4000];
        stream.next_out = out;
        stream.avail_out = sizeof(out);
        ret = deflate(&stream, Z_FINISH);
        if ((ret == Z_OK || ret == Z_STREAM_END) && stream.avail_out != sizeof(out))
            output += UByteArray((const char*)out, (int)(sizeof(out) - stream.avail_out));
    }

    deflateEnd(&stream);
    return ret == Z_STREAM_END ? U_SUCCESS : U_ZLIB_COMPRESSION_FAILED;
}

USTATUS brotliCompress(const UByteArray & input, UByteArray & output)
{
    output.clear();

    size_t maxSize = BrotliEncoderMaxCompressedSize((size_t)input.size());
    if (maxSize == 0)
        maxSize = (size_t)input.size() + 64;

    std::vector<uint8_t> buf(maxSize);
    size_t encodedSize = buf.size();
    BROTLI_BOOL ok = BrotliEncoderCompress(
        BROTLI_DEFAULT_QUALITY,
        BROTLI_DEFAULT_WINDOW,
        BROTLI_MODE_GENERIC,
        (size_t)input.size(),
        (const uint8_t*)(input.isEmpty() ? nullptr : input.constData()),
        &encodedSize,
        buf.data()
    );
    if (ok != BROTLI_TRUE || encodedSize > (size_t)INT32_MAX)
        return U_BROTLI_COMPRESSION_FAILED;

    output = UByteArray((const char*)buf.data(), (int)encodedSize);
    return U_SUCCESS;
}

static USTATUS compressEfiOrTiano(const UByteArray & data, bool useTiano, UByteArray & compressedData)
{
    UINT32 compressedSize = 0;
    USTATUS status = useTiano
        ? TianoCompressLegacy(data.constData(), (UINT32)data.size(), NULL, &compressedSize)
        : EfiCompressLegacy(data.constData(), (UINT32)data.size(), NULL, &compressedSize);
    if (status == U_BUFFER_TOO_SMALL && compressedSize > 0) {
        std::vector<UINT8> buf(compressedSize);
        status = useTiano
            ? TianoCompressLegacy(data.constData(), (UINT32)data.size(), buf.data(), &compressedSize)
            : EfiCompressLegacy(data.constData(), (UINT32)data.size(), buf.data(), &compressedSize);
        if (status == U_SUCCESS) {
            UByteArray candidate((const char*)buf.data(), (int)compressedSize);
            UByteArray decompressed;
            UByteArray efiDecompressed;
            UINT8 alg = COMPRESSION_ALGORITHM_UNKNOWN;
            UINT32 dict = 0;
            if (decompress(candidate, EFI_STANDARD_COMPRESSION, alg, dict, decompressed, efiDecompressed) == U_SUCCESS) {
                const UByteArray & verified = (!useTiano && alg == COMPRESSION_ALGORITHM_UNDECIDED) ? efiDecompressed : decompressed;
                if (verified == data) {
                    compressedData = candidate;
                    return U_SUCCESS;
                }
            }
        }
    }

    compressedSize = 0;
    status = useTiano
        ? TianoCompress(data.constData(), (UINT32)data.size(), NULL, &compressedSize)
        : EfiCompress(data.constData(), (UINT32)data.size(), NULL, &compressedSize);
    if (status != U_BUFFER_TOO_SMALL || compressedSize == 0)
        return U_STANDARD_COMPRESSION_FAILED;

    std::vector<UINT8> buf(compressedSize);
    status = useTiano
        ? TianoCompress(data.constData(), (UINT32)data.size(), buf.data(), &compressedSize)
        : EfiCompress(data.constData(), (UINT32)data.size(), buf.data(), &compressedSize);
    if (status != U_SUCCESS)
        return U_STANDARD_COMPRESSION_FAILED;

    compressedData = UByteArray((const char*)buf.data(), (int)compressedSize);
    return U_SUCCESS;
}

USTATUS compress(const UByteArray & data, const UINT8 algorithm, const UINT32 dictionarySize, UByteArray & compressedData, const UByteArray & legacyPrefix)
{
    const UINT32 dictSize = dictionarySize ? dictionarySize : DEFAULT_LZMA_DICTIONARY_SIZE;

    switch (algorithm) {
        case COMPRESSION_ALGORITHM_NONE:
            compressedData = data;
            return U_SUCCESS;

        case COMPRESSION_ALGORITHM_EFI11:
            return compressEfiOrTiano(data, false, compressedData);

        case COMPRESSION_ALGORITHM_TIANO:
        case COMPRESSION_ALGORITHM_UNDECIDED:
            return compressEfiOrTiano(data, true, compressedData);

        case COMPRESSION_ALGORITHM_LZMA: {
            UINT32 compressedSize = 0;
            if (LzmaCompress((const UINT8*)data.constData(), (UINT32)data.size(), NULL, &compressedSize, dictSize) != U_BUFFER_TOO_SMALL)
                return U_CUSTOMIZED_COMPRESSION_FAILED;
            std::vector<UINT8> buf(compressedSize);
            if (LzmaCompress((const UINT8*)data.constData(), (UINT32)data.size(), buf.data(), &compressedSize, dictSize) != U_SUCCESS)
                return U_CUSTOMIZED_COMPRESSION_FAILED;
            compressedData = UByteArray((const char*)buf.data(), (int)compressedSize);
            return U_SUCCESS;
        }

        case COMPRESSION_ALGORITHM_LZMA_INTEL_LEGACY: {
            UByteArray prefix = legacyPrefix;
            if (prefix.size() != (int)sizeof(UINT32)) {
                UINT32 uncompressedSize = (UINT32)data.size();
                prefix = UByteArray((const char*)&uncompressedSize, sizeof(UINT32));
            }
            UINT32 compressedSize = 0;
            if (LzmaCompress((const UINT8*)data.constData(), (UINT32)data.size(), NULL, &compressedSize, dictSize) != U_BUFFER_TOO_SMALL)
                return U_CUSTOMIZED_COMPRESSION_FAILED;
            std::vector<UINT8> buf(compressedSize);
            if (LzmaCompress((const UINT8*)data.constData(), (UINT32)data.size(), buf.data(), &compressedSize, dictSize) != U_SUCCESS)
                return U_CUSTOMIZED_COMPRESSION_FAILED;
            compressedData = prefix + UByteArray((const char*)buf.data(), (int)compressedSize);
            return U_SUCCESS;
        }

        case COMPRESSION_ALGORITHM_LZMAF86: {
            UByteArray filtered = data;
            if (!filtered.isEmpty()) {
                UINT32 state = Z7_BRANCH_CONV_ST_X86_STATE_INIT_VAL;
                z7_BranchConvSt_X86_Enc((Byte*)filtered.data(), (SizeT)filtered.size(), 0, &state);
            }
            UINT32 compressedSize = 0;
            if (LzmaCompress((const UINT8*)filtered.constData(), (UINT32)filtered.size(), NULL, &compressedSize, dictSize) != U_BUFFER_TOO_SMALL)
                return U_CUSTOMIZED_COMPRESSION_FAILED;
            std::vector<UINT8> buf(compressedSize);
            if (LzmaCompress((const UINT8*)filtered.constData(), (UINT32)filtered.size(), buf.data(), &compressedSize, dictSize) != U_SUCCESS)
                return U_CUSTOMIZED_COMPRESSION_FAILED;
            compressedData = UByteArray((const char*)buf.data(), (int)compressedSize);
            return U_SUCCESS;
        }

        case COMPRESSION_ALGORITHM_GZIP:
            return gzipCompress(data, compressedData);

        case COMPRESSION_ALGORITHM_ZLIB:
            return zlibCompress(data, compressedData);

        case COMPRESSION_ALGORITHM_BROTLI:
            return brotliCompress(data, compressedData);

        default:
            return U_UNKNOWN_COMPRESSION_ALGORITHM;
    }
}
