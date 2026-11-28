/* uefireplace_main.cpp

Copyright (c) 2017, mxxxc. All rights reserved.
Copyright (c) 2026, UEFITool contributors. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#include <cstdlib>
#include <cstring>
#include <iostream>

#include "../version.h"
#include "../common/utility.h"
#include "uefireplace.h"

int main(int argc, char *argv[])
{
    if (argc < 5) {
        std::cout << "UEFIReplace " PROGRAM_VERSION " - UEFI image file replacement utility" << std::endl << std::endl
                  << "Usage: UEFIReplace image_file guid section_type contents_file [-o output] [-all] [-asis] [-nofit]" << std::endl;
        return U_SUCCESS;
    }

    UString inPath(argv[1]);
    UString guidStr(argv[2]);
    const char* sectionTypeStr = argv[3];
    UString contentPath(argv[4]);
    UString outPath = inPath + UString(".patched");

    EFI_GUID guid = {};
    if (!ustringToGuid(guidStr, guid)) {
        std::cerr << "Invalid GUID: " << argv[2] << std::endl;
        return U_INVALID_PARAMETER;
    }

    char* endPtr = NULL;
    unsigned long parsedType = std::strtoul(sectionTypeStr, &endPtr, 16);
    if (endPtr == sectionTypeStr || *endPtr != '\0' || parsedType > 0xFF) {
        std::cerr << "Invalid section type: " << sectionTypeStr << std::endl;
        return U_INVALID_PARAMETER;
    }
    UINT8 sectionType = (UINT8)parsedType;

    bool replaceOnce = true;
    bool replaceAsIs = false;
    bool autoSyncFit = true;
    for (int i = 5; i < argc; i++) {
        if ((std::strcmp(argv[i], "-o") == 0 || std::strcmp(argv[i], "--output") == 0) && i + 1 < argc) {
            outPath = UString(argv[++i]);
        }
        else if (std::strcmp(argv[i], "-all") == 0) {
            replaceOnce = false;
        }
        else if (std::strcmp(argv[i], "-asis") == 0) {
            replaceAsIs = true;
        }
        else if (std::strcmp(argv[i], "-nofit") == 0) {
            autoSyncFit = false;
        }
        else {
            std::cerr << "Unknown option: " << argv[i] << std::endl;
            return U_INVALID_PARAMETER;
        }
    }

    UEFIReplace r;
    USTATUS result = r.replace(inPath, guid, sectionType, contentPath, outPath, replaceAsIs, replaceOnce, autoSyncFit);

    auto msgs = r.getBuilderMessages();
    for (size_t i = 0; i < msgs.size(); i++) {
        std::cerr << msgs[i].first.toLocal8Bit() << std::endl;
    }

    if (result == U_SUCCESS) {
        std::cout << "File replaced" << std::endl;
    }
    else {
        std::cerr << errorCodeToUString(result).toLocal8Bit() << std::endl;
    }

    return (int)result;
}
