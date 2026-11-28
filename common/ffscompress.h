/* ffscompress.h

Copyright (c) 2026, UEFITool contributors. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef FFSCOMPRESS_H
#define FFSCOMPRESS_H

#include "basetypes.h"
#include "ubytearray.h"

USTATUS compress(const UByteArray & data, const UINT8 algorithm, const UINT32 dictionarySize, UByteArray & compressedData, const UByteArray & legacyPrefix = UByteArray());
USTATUS gzipCompress(const UByteArray & input, UByteArray & output);
USTATUS zlibCompress(const UByteArray & input, UByteArray & output);
USTATUS brotliCompress(const UByteArray & input, UByteArray & output);

#endif // FFSCOMPRESS_H
