/* uefipatch_main.cpp

Copyright (c) 2018, LongSoft. All rights reserved.
Copyright (c) 2026, UEFITool contributors. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#include <cstring>
#include <iostream>

#include "../version.h"
#include "../common/utility.h"
#include "uefipatch.h"

int main(int argc, char *argv[])
{
    if (argc < 2) {
        std::cout << "UEFIPatch " PROGRAM_VERSION " - UEFI image file patching utility" << std::endl << std::endl
                  << "Usage: UEFIPatch image_file [patches.txt] [-o output] [-nofit]" << std::endl
                  << "Usage: UEFIPatch image_file [-p \"Guid SectionType Patch\"] [-o output] [-nofit]" << std::endl << std::endl
                  << "Patches will be read from patches.txt file by default" << std::endl;
        return U_SUCCESS;
    }

    UString inputPath(argv[1]);
    UString patches("patches.txt");
    UString outputPath = inputPath + UString(".patched");
    bool patchFromArg = false;
    bool patchesSet = false;
    bool autoSyncFit = true;

    for (int i = 2; i < argc; i++) {
        if ((std::strcmp(argv[i], "-p") == 0 || std::strcmp(argv[i], "--patch") == 0) && i + 1 < argc) {
            patchFromArg = true;
            patches = UString(argv[++i]);
        }
        else if ((std::strcmp(argv[i], "-o") == 0 || std::strcmp(argv[i], "--output") == 0) && i + 1 < argc) {
            outputPath = UString(argv[++i]);
        }
        else if (std::strcmp(argv[i], "-nofit") == 0) {
            autoSyncFit = false;
        }
        else if (!patchesSet && !patchFromArg) {
            patches = UString(argv[i]);
            patchesSet = true;
        }
        else {
            std::cerr << "Invalid argument: " << argv[i] << std::endl;
            return U_INVALID_PARAMETER;
        }
    }

    UEFIPatch patcher;
    USTATUS result = patchFromArg
        ? patcher.patchFromArg(inputPath, patches, outputPath, autoSyncFit)
        : patcher.patchFromFile(inputPath, patches, outputPath, autoSyncFit);

    auto msgs = patcher.getBuilderMessages();
    for (size_t i = 0; i < msgs.size(); i++) {
        std::cerr << msgs[i].first.toLocal8Bit() << std::endl;
    }

    if (result == U_SUCCESS) {
        std::cout << "Image patched" << std::endl;
    }
    else {
        std::cerr << errorCodeToUString(result).toLocal8Bit() << std::endl;
    }

    return (int)result;
}
