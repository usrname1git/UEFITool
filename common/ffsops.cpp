/* fssops.cpp
 
 Copyright (c) 2015, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php
 
 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.
 
 */

#include "ffsops.h"
#include "ffs.h"
#include "utility.h"
#include "parsingdata.h"
#include "nvram.h"

#include <cctype>
#include <cstring>

static UINT8 getVolumeFfsVersionForOps(const TreeModel* model, const UModelIndex& index)
{
    UModelIndex vol = (model->type(index) == Types::Volume)
        ? index
        : model->findParentOfType(index, Types::Volume);
    if (vol.isValid() && !model->hasEmptyParsingData(vol) && (size_t)model->parsingData(vol).size() >= sizeof(VOLUME_PARSING_DATA)) {
        const VOLUME_PARSING_DATA* pdata = (const VOLUME_PARSING_DATA*)model->parsingData(vol).constData();
        if (pdata->ffsVersion == 2 || pdata->ffsVersion == 3)
            return pdata->ffsVersion;
    }
    return 2;
}

static UINT8 getVolumeRevisionForOps(const TreeModel* model, const UModelIndex& index)
{
    UModelIndex vol = (model->type(index) == Types::Volume)
        ? index
        : model->findParentOfType(index, Types::Volume);
    if (vol.isValid() && !model->hasEmptyParsingData(vol) && (size_t)model->parsingData(vol).size() >= sizeof(VOLUME_PARSING_DATA)) {
        const VOLUME_PARSING_DATA* pdata = (const VOLUME_PARSING_DATA*)model->parsingData(vol).constData();
        if (pdata->revision)
            return pdata->revision;
    }
    return 2;
}

static bool isCompressedAncestor(const TreeModel* model, const UModelIndex& index)
{
    for (UModelIndex p = index; p.isValid() && model->type(p) != Types::Root; p = p.parent()) {
        if (model->compressed(p))
            return true;
    }
    return false;
}

static int hexNibbleValue(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool buildUpdatedFileBlob(const TreeModel* model, const UModelIndex& index, const UByteArray& newBody, UByteArray& outBlob)
{
    UByteArray header = model->header(index);
    if ((UINT32)header.size() < sizeof(EFI_FFS_FILE_HEADER))
        return false;

    const UINT8 ffsVersion = getVolumeFfsVersionForOps(model, index);
    const UINT8 revision = getVolumeRevisionForOps(model, index);
    EFI_FFS_FILE_HEADER* fhdr = (EFI_FFS_FILE_HEADER*)header.data();
    const UINT8 tailSize = (revision == 1 && (fhdr->Attributes & FFS_ATTRIB_TAIL_PRESENT)) ? (UINT8)sizeof(UINT16) : 0;

    const bool isLenovoLarge = (ffsVersion == 2 && revision == 2 && (fhdr->Attributes & FFS_ATTRIB_LARGE_FILE) && header.size() == (int)sizeof(EFI_FFS_FILE_HEADER2_LENOVO));
    const bool isFfs3Large = (ffsVersion == 3 && ((fhdr->Attributes & FFS_ATTRIB_LARGE_FILE) || (sizeof(EFI_FFS_FILE_HEADER) + newBody.size() + tailSize >= 0xFFFFFF)));

    if (isFfs3Large) {
        if (header.size() < (int)sizeof(EFI_FFS_FILE_HEADER2))
            header += UByteArray((int)sizeof(EFI_FFS_FILE_HEADER2) - header.size(), '\x00');
        fhdr = (EFI_FFS_FILE_HEADER*)header.data();
        fhdr->Attributes |= FFS_ATTRIB_LARGE_FILE;
        uint32ToUint24(0, fhdr->Size);
        EFI_FFS_FILE_HEADER2* fhdr2 = (EFI_FFS_FILE_HEADER2*)header.data();
        fhdr2->ExtendedSize = (UINT64)sizeof(EFI_FFS_FILE_HEADER2) + (UINT64)newBody.size() + (UINT64)tailSize;
    }
    else if (isLenovoLarge) {
        fhdr = (EFI_FFS_FILE_HEADER*)header.data();
        uint32ToUint24(0, fhdr->Size);
        EFI_FFS_FILE_HEADER2_LENOVO* lhdr = (EFI_FFS_FILE_HEADER2_LENOVO*)header.data();
        lhdr->ExtendedSize = (UINT32)(sizeof(EFI_FFS_FILE_HEADER2_LENOVO) + newBody.size() + tailSize);
    }
    else {
        UINT64 total = (UINT64)sizeof(EFI_FFS_FILE_HEADER) + (UINT64)newBody.size() + (UINT64)tailSize;
        if (total >= 0xFFFFFFULL)
            return false;
        if (header.size() > (int)sizeof(EFI_FFS_FILE_HEADER))
            header = header.left(sizeof(EFI_FFS_FILE_HEADER));
        fhdr = (EFI_FFS_FILE_HEADER*)header.data();
        uint32ToUint24((UINT32)total, fhdr->Size);
    }

    fhdr->IntegrityCheck.Checksum.Header = 0;
    fhdr->IntegrityCheck.Checksum.File = 0;
    fhdr->IntegrityCheck.Checksum.Header = (UINT8)(0x100U - (calculateSum8((const UINT8*)header.constData(), (UINT32)header.size()) - fhdr->State));
    if (fhdr->Attributes & FFS_ATTRIB_CHECKSUM)
        fhdr->IntegrityCheck.Checksum.File = calculateChecksum8((const UINT8*)newBody.constData(), (UINT32)newBody.size());
    else
        fhdr->IntegrityCheck.Checksum.File = (revision == 1) ? FFS_FIXED_CHECKSUM : FFS_FIXED_CHECKSUM2;

    outBlob = header + newBody;
    if (tailSize) {
        outBlob += (char)(UINT8)(~fhdr->IntegrityCheck.Checksum.Header);
        outBlob += (char)(UINT8)(~fhdr->IntegrityCheck.Checksum.File);
    }
    return true;
}

static bool buildUpdatedSectionBlob(const TreeModel* model, const UModelIndex& index, const UByteArray& newBody, UByteArray& outBlob)
{
    UByteArray header = model->header(index);
    if ((UINT32)header.size() < sizeof(EFI_COMMON_SECTION_HEADER))
        return false;

    const UINT8 ffsVersion = getVolumeFfsVersionForOps(model, index);
    const UINT8 subtype = model->subtype(index);
    const EFI_COMMON_SECTION_HEADER* commonHdr = (const EFI_COMMON_SECTION_HEADER*)header.constData();
    const bool isExtended = (ffsVersion == 3 && uint24ToUint32(commonHdr->Size) == EFI_SECTION2_IS_USED);

    UINT64 totalSize = (UINT64)header.size() + (UINT64)newBody.size();
    if (isExtended) {
        if (totalSize > 0xFFFFFFFFULL)
            return false;
        EFI_COMMON_SECTION_HEADER2* hdr2 = (EFI_COMMON_SECTION_HEADER2*)header.data();
        uint32ToUint24(EFI_SECTION2_IS_USED, hdr2->Size);
        hdr2->ExtendedSize = (UINT32)totalSize;
    }
    else if (totalSize >= 0xFFFFFFULL) {
        if (ffsVersion != 3)
            return false;
        UByteArray extHeader(sizeof(EFI_COMMON_SECTION_HEADER2), '\x00');
        EFI_COMMON_SECTION_HEADER2* hdr2 = (EFI_COMMON_SECTION_HEADER2*)extHeader.data();
        uint32ToUint24(EFI_SECTION2_IS_USED, hdr2->Size);
        hdr2->Type = header.at(3);
        UByteArray rest = header.mid(sizeof(EFI_COMMON_SECTION_HEADER));
        if (subtype == EFI_SECTION_GUID_DEFINED && (UINT32)rest.size() >= sizeof(EFI_GUID_DEFINED_SECTION)) {
            EFI_GUID_DEFINED_SECTION* g = (EFI_GUID_DEFINED_SECTION*)rest.data();
            g->DataOffset = (UINT16)(g->DataOffset + sizeof(UINT32));
        }
        header = extHeader + rest;
        totalSize = (UINT64)header.size() + (UINT64)newBody.size();
        if (totalSize > 0xFFFFFFFFULL)
            return false;
        ((EFI_COMMON_SECTION_HEADER2*)header.data())->ExtendedSize = (UINT32)totalSize;
    }
    else {
        EFI_COMMON_SECTION_HEADER* hdr = (EFI_COMMON_SECTION_HEADER*)header.data();
        uint32ToUint24((UINT32)totalSize, hdr->Size);
    }

    outBlob = header + newBody;
    return true;
}

void FfsOperations::markParentRebuild(const UModelIndex & index)
{
    UModelIndex parent = index.parent();
    while (parent.isValid() && model->type(parent) != Types::Root) {
        if (model->action(parent) == Actions::NoAction) {
            model->setAction(parent, Actions::Rebuild);
        }
        parent = parent.parent();
    }
}

void FfsOperations::rebasePeiFiles(const UModelIndex & index)
{
    if (!index.isValid())
        return;

    UModelIndex fileIndex;
    if (model->type(index) == Types::Volume && model->rowCount(index) > 0)
        fileIndex = index.model()->index(0, 0, index);
    else if (model->type(index) == Types::File)
        fileIndex = index;
    else if (model->type(index) == Types::Section)
        fileIndex = model->findParentOfType(index, Types::File);
    else
        return;

    if (!fileIndex.isValid())
        return;

    UModelIndex volumeIndex = fileIndex.parent();
    if (!volumeIndex.isValid() || model->type(volumeIndex) != Types::Volume)
        return;

    // Compressed volumes do not execute in place and do not need PEI rebasing
    if (isCompressedAncestor(model, volumeIndex))
        return;

    for (int i = fileIndex.row(); i < model->rowCount(volumeIndex); i++) {
        UModelIndex currentFile = volumeIndex.model()->index(i, 0, volumeIndex);
        if (model->type(currentFile) != Types::File)
            continue;
        UINT8 st = model->subtype(currentFile);
        if (st != EFI_FV_FILETYPE_SECURITY_CORE
            && st != EFI_FV_FILETYPE_PEI_CORE
            && st != EFI_FV_FILETYPE_PEIM
            && st != EFI_FV_FILETYPE_COMBINED_PEIM_DRIVER)
            continue;
        if (model->action(currentFile) == Actions::Remove || model->action(currentFile) == Actions::DoNotRebuild)
            continue;

        for (int j = 0; j < model->rowCount(currentFile); j++) {
            UModelIndex sec = currentFile.model()->index(j, 0, currentFile);
            if (model->type(sec) == Types::Section
                && (model->subtype(sec) == EFI_SECTION_PE32 || model->subtype(sec) == EFI_SECTION_TE)
                && model->action(sec) == Actions::NoAction) {
                model->setAction(sec, Actions::Rebase);
                if (model->action(currentFile) == Actions::NoAction)
                    model->setAction(currentFile, Actions::Rebuild);
            }
        }
    }
}

USTATUS FfsOperations::extract(const UModelIndex & index, UString & name, UByteArray & extracted, const UINT8 mode)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    name = uniqueItemName(index);

    if (mode == EXTRACT_MODE_AS_IS) {
        extracted = model->full(index);
    }
    else if (mode == EXTRACT_MODE_BODY) {
        name += UString("_body");
        extracted = model->body(index);
    }
    else if (mode == EXTRACT_MODE_UNCOMPRESSED) {
        name += UString("_uncompressed");
        extracted = model->uncompressedData(index);
    }
    else
        return U_UNKNOWN_EXTRACT_MODE;

    return U_SUCCESS;
}

USTATUS FfsOperations::insert(const UModelIndex & index, const UByteArray & data, const UINT8 mode)
{
    if (!index.isValid() || data.isEmpty())
        return U_INVALID_PARAMETER;

    if (mode != CREATE_MODE_PREPEND && mode != CREATE_MODE_APPEND && mode != CREATE_MODE_BEFORE && mode != CREATE_MODE_AFTER)
        return U_INVALID_PARAMETER;

    UModelIndex parent = (mode == CREATE_MODE_BEFORE || mode == CREATE_MODE_AFTER) ? index.parent() : index;
    if (!parent.isValid() || model->type(parent) == Types::Root)
        return U_INVALID_PARAMETER;

    FfsParser parser(model);
    UModelIndex created;
    USTATUS result = U_NOT_IMPLEMENTED;
    const UINT32 localOffset = (mode == CREATE_MODE_BEFORE || mode == CREATE_MODE_AFTER)
        ? model->offset(index)
        : model->headerSize(parent);

    const UINT8 parentType = model->type(parent);
    if ((mode == CREATE_MODE_BEFORE || mode == CREATE_MODE_AFTER) && model->type(index) == Types::IntelMicrocode) {
        result = parser.parseIntelMicrocodeHeader(data, localOffset, index, created, mode);
        if (result)
            return result;
    }
    else if (parentType == Types::Volume) {
        if (model->subtype(parent) != Subtypes::Ffs2Volume && model->subtype(parent) != Subtypes::Ffs3Volume)
            return U_NOT_IMPLEMENTED;
        if ((UINT32)data.size() < sizeof(EFI_FFS_FILE_HEADER))
            return U_INVALID_FILE;
        result = parser.parseFileHeader(data, localOffset, index, created, false, mode);
        if (result)
            return result;
        result = parser.parseFileBody(created);
        if (result && result != U_VOLUMES_NOT_FOUND && result != U_INVALID_VOLUME && result != U_STORES_NOT_FOUND)
            return result;
    }
    else if (parentType == Types::File || parentType == Types::Section) {
        if (parentType == Types::File) {
            UINT8 st = model->subtype(parent);
            if (st == EFI_FV_FILETYPE_PAD)
                return U_NOT_IMPLEMENTED;
        }
        else if (parentType == Types::Section) {
            UINT8 st = model->subtype(parent);
            if (st != EFI_SECTION_COMPRESSION && st != EFI_SECTION_GUID_DEFINED && st != EFI_SECTION_DISPOSABLE)
                return U_NOT_IMPLEMENTED;
        }
        if ((UINT32)data.size() < sizeof(EFI_COMMON_SECTION_HEADER))
            return U_INVALID_SECTION;
        result = parser.parseSectionHeader(data, localOffset, index, created, false, mode);
        if (result)
            return result;
        result = parser.parseSectionBody(created);
        if (result && result != U_VOLUMES_NOT_FOUND && result != U_INVALID_VOLUME && result != U_STORES_NOT_FOUND)
            return result;
    }
    else {
        return U_NOT_IMPLEMENTED;
    }

    auto parserMsgs = parser.getMessages();
    for (size_t i = 0; i < parserMsgs.size(); i++)
        messagesVector.push_back(parserMsgs[i]);

    if (!created.isValid())
        return U_INVALID_PARAMETER;

    model->setAction(created, Actions::Insert);
    if (model->action(parent) == Actions::NoAction)
        model->setAction(parent, Actions::Rebuild);
    markParentRebuild(parent);
    rebasePeiFiles(created);

    return U_SUCCESS;
}

USTATUS FfsOperations::replace(const UModelIndex & index, const UByteArray & data, const UINT8 mode)
{
    if (!index.isValid() || data.isEmpty())
        return U_INVALID_PARAMETER;

    if (mode != REPLACE_MODE_AS_IS && mode != REPLACE_MODE_BODY)
        return U_UNKNOWN_REPLACE_MODE;

    UModelIndex parent = index.parent();
    if (!parent.isValid())
        return U_INVALID_PARAMETER;

    FfsParser parser(model);
    UModelIndex created;
    USTATUS result = U_SUCCESS;
    const UINT32 localOffset = model->offset(index);
    const UINT8 type = model->type(index);

    if (type == Types::Region) {
        const UINT8 subtype = model->subtype(index);
        if (subtype == Subtypes::DescriptorRegion) {
            if ((UINT32)data.size() < FLASH_DESCRIPTOR_SIZE)
                return U_INVALID_FLASH_DESCRIPTOR;
            const FLASH_DESCRIPTOR_HEADER* desc = (const FLASH_DESCRIPTOR_HEADER*)data.constData();
            if (desc->Signature != FLASH_DESCRIPTOR_SIGNATURE)
                return U_INVALID_FLASH_DESCRIPTOR;
            created = model->addItem(localOffset, Types::Region, Subtypes::DescriptorRegion,
                model->name(index), model->text(index), model->info(index),
                UByteArray(), data, UByteArray(), Fixed, index, CREATE_MODE_AFTER);
            if (!created.isValid())
                return U_INVALID_FLASH_DESCRIPTOR;
        }
        else {
            switch (subtype) {
                case Subtypes::BiosRegion:
                    result = parser.parseBiosRegion(data, localOffset, index, created, CREATE_MODE_AFTER);
                    break;
                case Subtypes::MeRegion:
                    result = parser.parseMeRegion(data, localOffset, index, created, CREATE_MODE_AFTER);
                    break;
                case Subtypes::GbeRegion:
                    result = parser.parseGbeRegion(data, localOffset, index, created, CREATE_MODE_AFTER);
                    break;
                case Subtypes::PdrRegion:
                    result = parser.parsePdrRegion(data, localOffset, index, created, CREATE_MODE_AFTER);
                    break;
                case Subtypes::DevExp1Region:
                    result = parser.parseDevExp1Region(data, localOffset, index, created, CREATE_MODE_AFTER);
                    break;
                default:
                    result = parser.parseGenericRegion(subtype, data, localOffset, index, created, CREATE_MODE_AFTER);
                    break;
            }
            if (result && result != U_VOLUMES_NOT_FOUND && result != U_INVALID_VOLUME && result != U_STORES_NOT_FOUND)
                return result;
        }
    }
    else if (type == Types::Padding) {
        created = model->addItem(localOffset, Types::Padding, getPaddingType(data),
            model->name(index), UString(), UString(),
            UByteArray(), data, UByteArray(), model->fixed(index) ? Fixed : Movable, index, CREATE_MODE_AFTER);
        if (!created.isValid())
            return U_INVALID_PARAMETER;
    }
    else if (type == Types::Volume) {
        UByteArray volumeBlob = data;
        if (mode == REPLACE_MODE_BODY) {
            UByteArray hdr = model->header(index);
            if ((UINT32)hdr.size() < sizeof(EFI_FIRMWARE_VOLUME_HEADER))
                return U_INVALID_VOLUME;
            volumeBlob = hdr + data;
        }
        result = parser.parseVolumeHeader(volumeBlob, localOffset, index, created, CREATE_MODE_AFTER);
        if (result)
            return result;
        result = parser.parseVolumeBody(created);
        if (result && result != U_VOLUMES_NOT_FOUND && result != U_INVALID_VOLUME && result != U_STORES_NOT_FOUND)
            return result;
    }
    else if (type == Types::File) {
        UByteArray fileBlob;
        if (mode == REPLACE_MODE_BODY) {
            if (!buildUpdatedFileBlob(model, index, data, fileBlob))
                return U_INVALID_FILE;
        }
        else {
            fileBlob = data;
        }
        if ((UINT32)fileBlob.size() < sizeof(EFI_FFS_FILE_HEADER))
            return U_INVALID_FILE;
        result = parser.parseFileHeader(fileBlob, localOffset, index, created, false, CREATE_MODE_AFTER);
        if (result)
            return result;
        result = parser.parseFileBody(created);
        if (result && result != U_VOLUMES_NOT_FOUND && result != U_INVALID_VOLUME && result != U_STORES_NOT_FOUND)
            return result;
    }
    else if (type == Types::Section) {
        UByteArray sectionBlob;
        if (mode == REPLACE_MODE_BODY) {
            if (!buildUpdatedSectionBlob(model, index, data, sectionBlob))
                return U_INVALID_SECTION;
        }
        else {
            sectionBlob = data;
        }
        if ((UINT32)sectionBlob.size() < sizeof(EFI_COMMON_SECTION_HEADER))
            return U_INVALID_SECTION;
        result = parser.parseSectionHeader(sectionBlob, localOffset, index, created, false, CREATE_MODE_AFTER);
        if (result)
            return result;
        result = parser.parseSectionBody(created);
        if (result && result != U_VOLUMES_NOT_FOUND && result != U_INVALID_VOLUME && result != U_STORES_NOT_FOUND)
            return result;
    }
    else if (type == Types::IntelMicrocode) {
        if (mode != REPLACE_MODE_AS_IS)
            return U_NOT_IMPLEMENTED;
        result = parser.parseIntelMicrocodeHeader(data, localOffset, index, created, CREATE_MODE_AFTER);
        if (result)
            return result;
    }
    else if (type == Types::VssStore || type == Types::Vss2Store || type == Types::FtwStore
             || type == Types::FdcStore || type == Types::SysFStore || type == Types::EvsaStore
             || type == Types::PhoenixFlashMapStore || type == Types::CmdbStore) {
        UByteArray hdr = (mode == REPLACE_MODE_BODY) ? model->header(index) : UByteArray();
        UByteArray body = data;
        if ((UINT32)(hdr.size() + body.size()) != model->fullSize(index))
            return U_INVALID_STORE_SIZE;
        created = model->addItem(localOffset, type, model->subtype(index),
            model->name(index), model->text(index), model->info(index),
            hdr, body, UByteArray(), Fixed, index, CREATE_MODE_AFTER);
        if (!created.isValid())
            return U_INVALID_STORE;
    }
    else {
        return U_NOT_IMPLEMENTED;
    }

    auto parserMsgs = parser.getMessages();
    for (size_t i = 0; i < parserMsgs.size(); i++)
        messagesVector.push_back(parserMsgs[i]);

    if (!created.isValid())
        return U_INVALID_PARAMETER;

    model->setAction(index, Actions::Remove);
    model->setAction(created, Actions::Replace);
    markParentRebuild(index);
    rebasePeiFiles(created);

    return U_SUCCESS;
}

USTATUS FfsOperations::remove(const UModelIndex & index)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    model->setAction(index, Actions::Remove);
    markParentRebuild(index);
    rebasePeiFiles(index);

    return U_SUCCESS;
}

USTATUS FfsOperations::rebuild(const UModelIndex & index)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    model->setAction(index, Actions::Rebuild);
    markParentRebuild(index);
    rebasePeiFiles(index);

    return U_SUCCESS;
}

USTATUS FfsOperations::doNotRebuild(const UModelIndex & index)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    model->setAction(index, Actions::DoNotRebuild);
    return U_SUCCESS;
}

USTATUS FfsOperations::patchViaOffset(UByteArray & data, const UINT32 offset, const UByteArray & hexReplacePattern)
{
    if (hexReplacePattern.isEmpty() || (hexReplacePattern.size() % 2) != 0)
        return U_INVALID_PARAMETER;

    const UINT32 patchLen = (UINT32)(hexReplacePattern.size() / 2);
    if ((UINT64)offset + (UINT64)patchLen > (UINT64)data.size())
        return U_PATCH_OFFSET_OUT_OF_BOUNDS;

    UByteArray body = data;
    for (UINT32 i = 0; i < patchLen; i++) {
        const char hi = hexReplacePattern.at(2 * i);
        const char lo = hexReplacePattern.at(2 * i + 1);
        UINT8 cur = (UINT8)body.at(offset + i);
        UINT8 next = cur;

        if (hi == '.' && lo == '.') {
            next = cur;
        }
        else if (hi == '.') {
            int lv = hexNibbleValue(lo);
            if (lv < 0) return U_INVALID_SYMBOL;
            next = (UINT8)((cur & 0xF0) | (UINT8)lv);
        }
        else if (lo == '.') {
            int hv = hexNibbleValue(hi);
            if (hv < 0) return U_INVALID_SYMBOL;
            next = (UINT8)((cur & 0x0F) | ((UINT8)hv << 4));
        }
        else {
            int hv = hexNibbleValue(hi);
            int lv = hexNibbleValue(lo);
            if (hv < 0 || lv < 0) return U_INVALID_SYMBOL;
            next = (UINT8)(((UINT8)hv << 4) | (UINT8)lv);
        }

        body.data()[offset + i] = (char)next;
    }

    data = body;
    return U_SUCCESS;
}

USTATUS FfsOperations::patchViaPattern(UByteArray & data, const UByteArray & hexFindPattern, const UByteArray & hexReplacePattern)
{
    if (hexFindPattern.isEmpty() || hexReplacePattern.isEmpty()
        || (hexFindPattern.size() % 2) != 0 || (hexReplacePattern.size() % 2) != 0)
        return U_INVALID_PARAMETER;

    std::vector<UINT8> pattern;
    std::vector<UINT8> mask;
    std::string patStr(hexFindPattern.constData(), (size_t)hexFindPattern.size());
    if (!makePattern(patStr.c_str(), pattern, mask))
        return U_INVALID_SYMBOL;

    UByteArray body = data;
    UINTN searchOffset = 0;
    while (searchOffset < (UINTN)body.size()) {
        INTN found = findPattern(pattern.data(), mask.data(), pattern.size(),
            (const UINT8*)body.constData(), (UINTN)body.size(), searchOffset);
        if (found < 0)
            break;
        USTATUS res = patchViaOffset(body, (UINT32)found, hexReplacePattern);
        if (res)
            return res;
        searchOffset = (UINTN)found + pattern.size();
    }

    data = body;
    return U_SUCCESS;
}

USTATUS FfsOperations::patch(const UModelIndex & index, const std::vector<PatchData> & patches)
{
    if (!index.isValid() || patches.empty() || model->rowCount(index) > 0)
        return U_INVALID_PARAMETER;

    if (model->action(index) == Actions::Remove)
        return U_NOTHING_TO_PATCH;

    UByteArray body = model->body(index);
    for (size_t i = 0; i < patches.size(); i++) {
        USTATUS res = U_SUCCESS;
        if (patches[i].type == PATCH_TYPE_OFFSET) {
            res = patchViaOffset(body, patches[i].offset, patches[i].hexReplacePattern);
        }
        else if (patches[i].type == PATCH_TYPE_PATTERN) {
            res = patchViaPattern(body, patches[i].hexFindPattern, patches[i].hexReplacePattern);
        }
        else {
            return U_UNKNOWN_PATCH_TYPE;
        }
        if (res)
            return res;
    }

    if (body != model->body(index)) {
        return replace(index, body, REPLACE_MODE_BODY);
    }

    return U_NOTHING_TO_PATCH;
}

