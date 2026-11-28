/* uefipatch.cpp

Copyright (c) 2018, LongSoft. All rights reserved.
Copyright (c) 2026, UEFITool contributors. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#include "uefipatch.h"
#include "../common/filesystem.h"
#include "../common/ffs.h"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

UEFIPatch::UEFIPatch()
{
    model = new TreeModel();
    ffsParser = new FfsParser(model);
    ffsOps = new FfsOperations(model);
    ffsBuilder = new FfsBuilder(model);
}

UEFIPatch::~UEFIPatch()
{
    delete ffsBuilder;
    delete ffsOps;
    delete ffsParser;
    delete model;
}

static std::string trimLine(const std::string & s)
{
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n'))
        start++;
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n'))
        end--;
    return s.substr(start, end - start);
}

USTATUS UEFIPatch::parsePatchLine(const std::string & rawLine, EFI_GUID & guid, UINT8 & sectionType, std::vector<PatchData> & patches)
{
    patches.clear();
    std::string line = trimLine(rawLine);
    if (line.empty() || line[0] == '#')
        return U_NOTHING_TO_PATCH;

    // Strip inline comments starting with '#'
    size_t hashPos = line.find('#');
    if (hashPos != std::string::npos)
        line = trimLine(line.substr(0, hashPos));
    if (line.empty())
        return U_NOTHING_TO_PATCH;

    std::istringstream iss(line);
    std::vector<std::string> tokens;
    std::string tok;
    while (iss >> tok)
        tokens.push_back(tok);

    if (tokens.size() < 3)
        return U_INVALID_PARAMETER;

    if (!ustringToGuid(UString(tokens[0].c_str()), guid))
        return U_INVALID_PARAMETER;

    char* endPtr = NULL;
    unsigned long parsedType = std::strtoul(tokens[1].c_str(), &endPtr, 16);
    if (endPtr == tokens[1].c_str() || *endPtr != '\0' || parsedType > 0xFF)
        return U_INVALID_PARAMETER;
    sectionType = (UINT8)parsedType;

    for (size_t i = 2; i < tokens.size(); i++) {
        const std::string & patchStr = tokens[i];
        std::vector<std::string> parts;
        size_t prev = 0;
        size_t curr = 0;
        while ((curr = patchStr.find(':', prev)) != std::string::npos) {
            parts.push_back(patchStr.substr(prev, curr - prev));
            prev = curr + 1;
        }
        parts.push_back(patchStr.substr(prev));

        if (parts.size() != 3 || parts[0].size() != 1)
            return U_INVALID_PARAMETER;

        PatchData p;
        p.type = (UINT8)parts[0][0];
        if (p.type == PATCH_TYPE_PATTERN) {
            p.offset = 0xFFFFFFFF;
            p.hexFindPattern = UByteArray(parts[1].c_str(), (int)parts[1].size());
            p.hexReplacePattern = UByteArray(parts[2].c_str(), (int)parts[2].size());
            patches.push_back(p);
        }
        else if (p.type == PATCH_TYPE_OFFSET) {
            char* offEnd = NULL;
            unsigned long offVal = std::strtoul(parts[1].c_str(), &offEnd, 16);
            if (offEnd == parts[1].c_str() || *offEnd != '\0')
                return U_INVALID_PARAMETER;
            p.offset = (UINT32)offVal;
            p.hexReplacePattern = UByteArray(parts[2].c_str(), (int)parts[2].size());
            patches.push_back(p);
        }
        else {
            return U_UNKNOWN_PATCH_TYPE;
        }
    }

    return patches.empty() ? U_NOTHING_TO_PATCH : U_SUCCESS;
}

USTATUS UEFIPatch::patchFromFile(const UString & inPath, const UString & patchesPath, const UString & outPath, bool autoSyncFit)
{
    if (!isExistOnFs(patchesPath))
        return U_INVALID_FILE;

    std::ifstream patchesFile(patchesPath.toLocal8Bit());
    if (!patchesFile)
        return U_INVALID_FILE;

    std::vector<std::string> lines;
    std::string line;
    while (std::getline(patchesFile, line))
        lines.push_back(line);

    return applyLinesAndSave(inPath, lines, outPath, autoSyncFit);
}

USTATUS UEFIPatch::patchFromArg(const UString & inPath, const UString & patchLine, const UString & outPath, bool autoSyncFit)
{
    std::vector<std::string> lines;
    lines.push_back(std::string(patchLine.toLocal8Bit()));
    return applyLinesAndSave(inPath, lines, outPath, autoSyncFit);
}

USTATUS UEFIPatch::applyLinesAndSave(const UString & inPath, const std::vector<std::string> & lines, const UString & outPath, bool autoSyncFit)
{
    if (!isExistOnFs(inPath))
        return U_FILE_OPEN;

    UByteArray buffer;
    if (!readFileIntoBuffer(inPath, buffer))
        return U_FILE_READ;

    USTATUS result = ffsParser->parse(buffer);
    if (result)
        return result;

    bool anyPatched = false;
    for (size_t i = 0; i < lines.size(); i++) {
        EFI_GUID guid = {};
        UINT8 sectionType = 0;
        std::vector<PatchData> patches;
        USTATUS parseRes = parsePatchLine(lines[i], guid, sectionType, patches);
        if (parseRes == U_NOTHING_TO_PATCH)
            continue;
        if (parseRes != U_SUCCESS)
            return parseRes;

        USTATUS patchRes = patchFile(model->index(0, 0), guid, sectionType, patches);
        if (patchRes == U_SUCCESS)
            anyPatched = true;
        else if (patchRes != U_NOTHING_TO_PATCH)
            return patchRes;
    }

    if (!anyPatched)
        return U_NOTHING_TO_PATCH;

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

USTATUS UEFIPatch::patchFile(const UModelIndex & index, const EFI_GUID & fileGuid, const UINT8 sectionType, const std::vector<PatchData> & patches)
{
    if (!model || !index.isValid())
        return U_INVALID_PARAMETER;

    bool patched = false;
    if (model->action(index) != Actions::Remove) {
        if (model->type(index) == Types::Section && model->subtype(index) == sectionType) {
            UModelIndex fileIndex = model->findParentOfType(index, Types::File);
            if (fileIndex.isValid()) {
                UByteArray hdrGuid = model->header(fileIndex).left(sizeof(EFI_GUID));
                if (hdrGuid.size() == (int)sizeof(EFI_GUID)
                    && std::memcmp(hdrGuid.constData(), &fileGuid, sizeof(EFI_GUID)) == 0) {
                    USTATUS res = ffsOps->patch(index, patches);
                    if (res == U_SUCCESS)
                        return U_SUCCESS;
                    if (res != U_NOTHING_TO_PATCH)
                        return res;
                }
            }
        }
    }

    // Snapshot existing children so a replacement node created during this call isn't patched twice in the same line
    std::vector<UModelIndex> children;
    children.reserve((size_t)model->rowCount(index));
    for (int i = 0; i < model->rowCount(index); i++) {
        UModelIndex child = index.model()->index(i, 0, index);
        if (model->action(child) != Actions::Remove)
            children.push_back(child);
    }

    for (size_t i = 0; i < children.size(); i++) {
        UModelIndex child = model->updatedIndex(&children[i]);
        if (!child.isValid() || model->action(child) == Actions::Remove)
            continue;
        USTATUS res = patchFile(child, fileGuid, sectionType, patches);
        if (res == U_SUCCESS) {
            patched = true;
            break;
        }
        else if (res != U_NOTHING_TO_PATCH) {
            return res;
        }
    }

    return patched ? U_SUCCESS : U_NOTHING_TO_PATCH;
}
