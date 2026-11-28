/* uefireplace.cpp

Copyright (c) 2017, mxxxc. All rights reserved.
Copyright (c) 2026, UEFITool contributors. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#include "uefireplace.h"
#include "../common/filesystem.h"
#include "../common/ffs.h"

#include <cstring>
#include <fstream>

UEFIReplace::UEFIReplace()
{
    model = new TreeModel();
    ffsParser = new FfsParser(model);
    ffsOps = new FfsOperations(model);
    ffsBuilder = new FfsBuilder(model);
}

UEFIReplace::~UEFIReplace()
{
    delete ffsBuilder;
    delete ffsOps;
    delete ffsParser;
    delete model;
}

USTATUS UEFIReplace::replace(const UString & inPath, const EFI_GUID & guid, const UINT8 sectionType,
                             const UString & contentPath, const UString & outPath,
                             bool replaceAsIs, bool replaceOnce, bool autoSyncFit)
{
    if (!isExistOnFs(inPath))
        return U_FILE_OPEN;
    if (!isExistOnFs(contentPath))
        return U_INVALID_FILE;

    UByteArray buffer;
    if (!readFileIntoBuffer(inPath, buffer))
        return U_FILE_READ;

    UByteArray contents;
    if (!readFileIntoBuffer(contentPath, contents))
        return U_FILE_READ;

    USTATUS result = ffsParser->parse(buffer);
    if (result)
        return result;

    result = replaceInFile(model->index(0, 0), guid, sectionType, contents,
                           replaceAsIs ? REPLACE_MODE_AS_IS : REPLACE_MODE_BODY, replaceOnce);
    if (result)
        return result;

    UByteArray reconstructed;
    ffsBuilder->clearMessages();
    ffsBuilder->setAutoSyncFitMicrocodes(autoSyncFit);
    result = ffsBuilder->build(model->index(0, 0), reconstructed);
    if (result)
        return result;
    if (reconstructed == buffer)
        return U_NOTHING_TO_PATCH;

    std::ofstream outputFile(outPath.toLocal8Bit(), std::ios::out | std::ios::binary | std::ios::trunc);
    if (!outputFile)
        return U_FILE_WRITE;
    outputFile.write(reconstructed.constData(), reconstructed.size());
    outputFile.close();
    if (!outputFile)
        return U_FILE_WRITE;

    return U_SUCCESS;
}

USTATUS UEFIReplace::replaceInFile(const UModelIndex & index, const EFI_GUID & guid, const UINT8 sectionType,
                                   const UByteArray & newData, const UINT8 mode, bool replaceOnce)
{
    if (!model || !index.isValid())
        return U_INVALID_PARAMETER;

    bool patched = false;
    const UINT8 itemType = model->type(index);
    const UINT8 itemAction = model->action(index);

    if (itemAction != Actions::Replace && itemAction != Actions::Remove) {
        bool typeMatches = false;
        bool guidMatches = false;

        if (sectionType == EFI_SECTION_ALL) {
            if (itemType == Types::File) {
                typeMatches = true;
                UByteArray fileGuid = model->header(index).left(sizeof(EFI_GUID));
                guidMatches = (fileGuid.size() == (int)sizeof(EFI_GUID)
                               && std::memcmp(fileGuid.constData(), &guid, sizeof(EFI_GUID)) == 0);
            }
        }
        else if (itemType == Types::Section && model->subtype(index) == sectionType) {
            typeMatches = true;
            UModelIndex fileIndex = model->findParentOfType(index, Types::File);
            if (fileIndex.isValid()) {
                UByteArray fileGuid = model->header(fileIndex).left(sizeof(EFI_GUID));
                guidMatches = (fileGuid.size() == (int)sizeof(EFI_GUID)
                               && std::memcmp(fileGuid.constData(), &guid, sizeof(EFI_GUID)) == 0);
            }
            if (!guidMatches && sectionType == EFI_SECTION_FREEFORM_SUBTYPE_GUID) {
                UByteArray hdr = model->header(index);
                UINT32 commonSize = sizeof(EFI_COMMON_SECTION_HEADER);
                if (hdr.size() >= (int)sizeof(EFI_COMMON_SECTION_HEADER)
                    && uint24ToUint32(((const EFI_COMMON_SECTION_HEADER*)hdr.constData())->Size) == EFI_SECTION2_IS_USED) {
                    commonSize = sizeof(EFI_COMMON_SECTION_HEADER2);
                }
                if ((UINT32)hdr.size() >= commonSize + sizeof(EFI_GUID)) {
                    guidMatches = (std::memcmp(hdr.constData() + commonSize, &guid, sizeof(EFI_GUID)) == 0);
                }
            }
        }

        if (typeMatches && guidMatches) {
            USTATUS result = ffsOps->replace(index, newData, mode);
            if (replaceOnce || (result != U_SUCCESS && result != U_NOTHING_TO_PATCH))
                return result;
            patched = (result == U_SUCCESS);
        }
    }

    for (int i = 0; i < model->rowCount(index); i++) {
        UModelIndex child = index.model()->index(i, 0, index);
        if (model->action(child) == Actions::Replace || model->action(child) == Actions::Remove)
            continue;
        USTATUS result = replaceInFile(child, guid, sectionType, newData, mode, replaceOnce);
        if (result == U_SUCCESS) {
            patched = true;
            if (replaceOnce)
                break;
        }
        else if (result != U_NOTHING_TO_PATCH) {
            return result;
        }
    }

    return patched ? U_SUCCESS : U_NOTHING_TO_PATCH;
}
