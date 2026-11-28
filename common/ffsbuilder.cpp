/* fssbuilder.cpp
 
 Copyright (c) 2015, Nikolaj Schlej. All rights reserved.
 This program and the accompanying materials
 are licensed and made available under the terms and conditions of the BSD License
 which accompanies this distribution.  The full text of the license may be found at
 http://opensource.org/licenses/bsd-license.php
 
 THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.
 
 */
#include "ffsbuilder.h"

#include "descriptor.h"
#include "ffs.h"
#include "ffscompress.h"
#include "fiteditor.h"
#include "peimage.h"
#include "utility.h"
#include "nvram.h"
#include "parsingdata.h"
#include "zlib/zlib.h"

#include <cstring>

static UINT8 getParentVolumeFfsVersion(const TreeModel* model, const UModelIndex& index)
{
    UModelIndex vol = (model->type(index) == Types::Volume)
        ? index
        : model->findParentOfType(index, Types::Volume);
    if (vol.isValid() && !model->hasEmptyParsingData(vol)) {
        UByteArray data = model->parsingData(vol);
        if ((size_t)data.size() >= sizeof(VOLUME_PARSING_DATA)) {
            const VOLUME_PARSING_DATA* pdata = (const VOLUME_PARSING_DATA*)data.constData();
            if (pdata->ffsVersion == 2 || pdata->ffsVersion == 3)
                return pdata->ffsVersion;
        }
    }
    return 2;
}

static UINT32 computeFileAlignment(const UINT8 attributes, const UINT8 revision)
{
    UINT8 power = ffsAlignmentTable[(attributes & FFS_ATTRIB_DATA_ALIGNMENT) >> 3];
    if (revision > 1 && (attributes & FFS_ATTRIB_DATA_ALIGNMENT2)) {
        power = ffsAlignment2Table[(attributes & FFS_ATTRIB_DATA_ALIGNMENT) >> 3];
    }
    if (power >= 31)
        return 1U;
    return (UINT32)(1UL << power);
}

static UINT32 computeFileHeaderSize(const UINT8 attributes, const UINT8 ffsVersion, const UINT8 revision)
{
    if (attributes & FFS_ATTRIB_LARGE_FILE) {
        if (ffsVersion == 3)
            return sizeof(EFI_FFS_FILE_HEADER2);
        if (ffsVersion == 2 && revision == 2)
            return sizeof(EFI_FFS_FILE_HEADER2_LENOVO);
    }
    return sizeof(EFI_FFS_FILE_HEADER);
}

static bool isVolumeInsideCompressedAncestor(const TreeModel* model, const UModelIndex& index)
{
    if (model->compressed(index))
        return true;
    for (UModelIndex p = index.parent(); p.isValid() && model->type(p) != Types::Root; p = p.parent()) {
        if (model->compressed(p))
            return true;
    }
    return false;
}

static bool subtreeContainsMicrocode(const TreeModel* model, const UModelIndex& index)
{
    if (!index.isValid())
        return false;
    if (model->type(index) == Types::IntelMicrocode)
        return true;
    for (int i = 0; i < model->rowCount(index); i++) {
        if (subtreeContainsMicrocode(model, index.model()->index(i, 0, index)))
            return true;
    }
    return false;
}

static bool hasMicrocodeTreeChanges(const TreeModel* model, const UModelIndex& index)
{
    if (!index.isValid())
        return false;
    const UINT8 act = model->action(index);
    const UINT8 type = model->type(index);
    if (type == Types::IntelMicrocode && act != Actions::NoAction && act != Actions::DoNotRebuild)
        return true;
    if ((act == Actions::Replace || act == Actions::Remove || act == Actions::Insert || act == Actions::Erase)
        && type != Types::Capsule && type != Types::Image
        && subtreeContainsMicrocode(model, index))
        return true;
    for (int i = 0; i < model->rowCount(index); i++) {
        if (hasMicrocodeTreeChanges(model, index.model()->index(i, 0, index)))
            return true;
    }
    return false;
}

static bool isNvramStoreType(const UINT8 type)
{
    switch (type) {
        case Types::VssStore:
        case Types::Vss2Store:
        case Types::FtwStore:
        case Types::FdcStore:
        case Types::SysFStore:
        case Types::EvsaStore:
        case Types::PhoenixFlashMapStore:
        case Types::InsydeFlashDeviceMapStore:
        case Types::DellDvarStore:
        case Types::CmdbStore:
        case Types::NvarGuidStore:
            return true;
        default:
            return false;
    }
}

USTATUS FfsBuilder::erase(const UModelIndex & index, UByteArray & erased)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    // Try to get emptyByte value from item's parsing data
    UINT8 emptyByte = 0xFF;
    if (!model->hasEmptyParsingData(index)) {
        if (model->type(index) == Types::Volume && (size_t)model->parsingData(index).size() >= sizeof(VOLUME_PARSING_DATA)) {
            VOLUME_PARSING_DATA pdata = *(const VOLUME_PARSING_DATA*)model->parsingData(index).constData();
            emptyByte = pdata.emptyByte;
        }
        else if (model->type(index) == Types::File && (size_t)model->parsingData(index).size() >= sizeof(FILE_PARSING_DATA)) {
            FILE_PARSING_DATA pdata = *(const FILE_PARSING_DATA*)model->parsingData(index).constData();
            emptyByte = pdata.emptyByte;
        }
    }

    erased = UByteArray(model->fullSize(index), (char)emptyByte);
    return U_SUCCESS;
}

USTATUS FfsBuilder::build(const UModelIndex & root, UByteArray & image)
{
    // Sanity check
    if (!root.isValid())
        return U_INVALID_PARAMETER;

    const bool isTopLevel = (!root.parent().isValid() || model->type(root.parent()) == Types::Root);
    const UINT8 rootAction = model->action(root);
    USTATUS result = U_NOT_IMPLEMENTED;

    switch (model->type(root)) {
        case Types::Capsule:
            result = buildCapsule(root, image);
            break;
        case Types::Image:
            if (model->subtype(root) == Subtypes::IntelImage)
                result = buildIntelImage(root, image);
            else
                result = buildRawArea(root, image, true, true);
            break;
        case Types::Region:
            result = buildRawArea(root, image, true, true);
            break;
        case Types::Padding:
            result = buildPadding(root, image);
            break;
        case Types::FreeSpace:
            result = buildFreeSpace(root, image);
            break;
        case Types::Volume:
            result = buildVolume(root, image);
            break;
        case Types::File: {
            UINT8 ffsVersion = getParentVolumeFfsVersion(model, root);
            UINT8 revision = 2;
            UINT8 polarity = ERASE_POLARITY_TRUE;
            UModelIndex vol = model->findParentOfType(root, Types::Volume);
            if (vol.isValid() && !model->hasEmptyParsingData(vol) && (size_t)model->parsingData(vol).size() >= sizeof(VOLUME_PARSING_DATA)) {
                const VOLUME_PARSING_DATA* pdata = (const VOLUME_PARSING_DATA*)model->parsingData(vol).constData();
                revision = pdata->revision;
                polarity = pdata->emptyByte ? ERASE_POLARITY_TRUE : ERASE_POLARITY_FALSE;
            }
            result = buildFile(root, ffsVersion, revision, polarity, 0, image);
            break;
        }
        case Types::Section: {
            UINT8 ffsVersion = getParentVolumeFfsVersion(model, root);
            result = buildSection(root, ffsVersion, 0, image);
            break;
        }
        default:
            if (isNvramStoreType(model->type(root)))
                result = buildNvramStore(root, image);
            else if (model->action(root) == Actions::NoAction || model->action(root) == Actions::DoNotRebuild) {
                image = model->full(root);
                result = U_SUCCESS;
            }
            else if (model->action(root) == Actions::Remove) {
                image.clear();
                result = U_SUCCESS;
            }
            else if (model->action(root) == Actions::Erase) {
                result = erase(root, image);
            }
            else if (model->action(root) == Actions::Replace || model->action(root) == Actions::Insert) {
                image = model->full(root);
                result = U_SUCCESS;
            }
            else {
                msg(UString("build: unsupported item type ") + itemTypeToUString(model->type(root)), root);
                return U_NOT_IMPLEMENTED;
            }
            break;
    }

    if (result != U_SUCCESS)
        return result;

#ifdef U_ENABLE_FIT_PARSING_SUPPORT
    if (isTopLevel && autoSyncFitMicrocodes
        && rootAction != Actions::NoAction && rootAction != Actions::DoNotRebuild
        && (model->type(root) == Types::Capsule || model->type(root) == Types::Image)
        && hasMicrocodeTreeChanges(model, root)) {
        bool fitChanged = false;
        std::vector<std::pair<UString, UModelIndex> > fitMsgs;
        USTATUS fitRes = FitEditor::syncMicrocodeEntriesInImage(image, false, fitChanged, fitMsgs);
        for (size_t i = 0; i < fitMsgs.size(); i++)
            messagesVector.push_back(fitMsgs[i]);
        if (fitRes != U_SUCCESS)
            return fitRes;
    }
#endif

    return U_SUCCESS;
}

USTATUS FfsBuilder::buildCapsule(const UModelIndex & index, UByteArray & capsule)
{
    // Sanity check
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction || action == Actions::DoNotRebuild) {
        capsule = model->full(index);
        return U_SUCCESS;
    }

    if (action == Actions::Rebuild || action == Actions::Replace) {
        if (model->subtype(index) == Subtypes::AptioSignedCapsule) {
            msg(UString("buildCapsule: Aptio signed capsule signature may become invalid after modifications"), index);
        }

        if (model->rowCount(index) > 0) {
            capsule.clear();
            for (int i = 0; i < model->rowCount(index); i++) {
                UModelIndex childIndex = index.model()->index(i, 0, index);
                if (model->action(childIndex) == Actions::Remove)
                    continue;

                UByteArray childData;
                USTATUS result = build(childIndex, childData);
                if (result) {
                    msg(UString("buildCapsule: building of ") + model->name(childIndex) + UString(" failed with error ") + errorCodeToUString(result), childIndex);
                    return result;
                }
                capsule += childData;
            }

            UINT32 newSize = (UINT32)capsule.size();
            UINT32 oldSize = model->bodySize(index);
            if (newSize != oldSize) {
                msg(usprintf("buildCapsule: new capsule body size %Xh (%u) differs from original %Xh (%u)", newSize, newSize, oldSize, oldSize), index);
                return U_INVALID_CAPSULE;
            }
        }
        else {
            capsule = model->body(index);
        }

        capsule = model->header(index) + capsule + model->tail(index);
        return U_SUCCESS;
    }

    msg(UString("buildCapsule: unexpected action ") + actionTypeToUString(action), index);
    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildIntelImage(const UModelIndex & index, UByteArray & intelImage)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction || action == Actions::DoNotRebuild) {
        intelImage = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        intelImage.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Rebuild || action == Actions::Replace) {
        intelImage.clear();

        for (int i = 0; i < model->rowCount(index); i++) {
            UModelIndex currentChild = index.model()->index(i, 0, index);
            const UINT8 childAction = model->action(currentChild);
            if (childAction == Actions::Remove)
                continue;

            UByteArray childData;
            USTATUS result = U_SUCCESS;
            const UINT8 type = model->type(currentChild);

            if (type == Types::Padding) {
                result = buildPadding(currentChild, childData);
            }
            else if (type == Types::Region) {
                const UINT8 regionType = model->subtype(currentChild);
                if (childAction == Actions::NoAction || childAction == Actions::DoNotRebuild) {
                    childData = model->full(currentChild);
                }
                else if (childAction == Actions::Erase) {
                    result = erase(currentChild, childData);
                }
                else if (regionType == Subtypes::BiosRegion
                         || regionType == Subtypes::PdrRegion
                         || (model->rowCount(currentChild) > 0 && childAction == Actions::Rebuild)) {
                    result = buildRawArea(currentChild, childData, true, true);
                }
                else if (childAction == Actions::Replace || childAction == Actions::Rebuild) {
                    childData = model->full(currentChild);
                }
                else {
                    msg(UString("buildIntelImage: unexpected action on region ") + regionTypeToUString(regionType), currentChild);
                    return U_NOT_IMPLEMENTED;
                }
                if (result) {
                    msg(UString("buildIntelImage: building of region ") + regionTypeToUString(regionType) + UString(" failed with error ") + errorCodeToUString(result), currentChild);
                    return result;
                }
            }
            else {
                result = build(currentChild, childData);
            }

            if (result)
                return result;

            intelImage += childData;
        }

        UINT32 newSize = (UINT32)intelImage.size();
        UINT32 oldSize = model->bodySize(index);
        if (newSize != oldSize) {
            msg(usprintf("buildIntelImage: new image size %Xh (%u) differs from original %Xh (%u)", newSize, newSize, oldSize, oldSize), index);
            return U_INVALID_IMAGE;
        }

        intelImage = model->header(index) + intelImage + model->tail(index);
        return U_SUCCESS;
    }

    msg(UString("buildIntelImage: unexpected action ") + actionTypeToUString(action), index);
    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildRawArea(const UModelIndex & index, UByteArray & rawArea, bool includeHeader, bool enforceExactSize)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction || action == Actions::DoNotRebuild) {
        rawArea = includeHeader ? model->full(index) : (model->body(index) + model->tail(index));
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        rawArea.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Erase) {
        return erase(index, rawArea);
    }

    if (action == Actions::Rebuild || action == Actions::Replace || action == Actions::Insert) {
        if (model->rowCount(index) > 0) {
            rawArea.clear();

            for (int i = 0; i < model->rowCount(index); i++) {
                UModelIndex currentChild = index.model()->index(i, 0, index);
                if (model->action(currentChild) == Actions::Remove)
                    continue;

                UByteArray currentData;
                USTATUS result = U_SUCCESS;
                const UINT8 childType = model->type(currentChild);

                if (childType == Types::Volume) {
                    result = buildVolume(currentChild, currentData);
                }
                else if (childType == Types::Padding) {
                    result = buildPadding(currentChild, currentData);
                }
                else if (childType == Types::FreeSpace) {
                    result = buildFreeSpace(currentChild, currentData);
                }
                else if (isNvramStoreType(childType)) {
                    result = buildNvramStore(currentChild, currentData);
                }
                else {
                    result = build(currentChild, currentData);
                }

                if (result) {
                    msg(UString("buildRawArea: building of ") + model->name(currentChild) + UString(" failed with error ") + errorCodeToUString(result), currentChild);
                    return result;
                }
                rawArea += currentData;
            }

            if (enforceExactSize) {
                UINT32 newSize = (UINT32)rawArea.size();
                UINT32 oldSize = model->bodySize(index);
                if (newSize != oldSize) {
                    msg(usprintf("buildRawArea: new area size %Xh (%u) differs from original %Xh (%u)", newSize, newSize, oldSize, oldSize), index);
                    return U_INVALID_RAW_AREA;
                }
            }
        }
        else {
            rawArea = model->body(index);
        }

        if (includeHeader)
            rawArea = model->header(index) + rawArea + model->tail(index);
        else
            rawArea = rawArea + model->tail(index);
        return U_SUCCESS;
    }

    msg(UString("buildRawArea: unexpected action ") + actionTypeToUString(action), index);
    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildPadding(const UModelIndex & index, UByteArray & padding)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction || action == Actions::DoNotRebuild || action == Actions::Insert) {
        padding = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Rebuild || action == Actions::Replace) {
        if (model->rowCount(index) > 0)
            return buildRawArea(index, padding, true, false);
        padding = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        padding.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Erase) {
        return erase(index, padding);
    }

    msg(UString("buildPadding: unexpected action ") + actionTypeToUString(action), index);
    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildNonUefiData(const UModelIndex & index, UByteArray & data)
{
    return buildPadding(index, data);
}

USTATUS FfsBuilder::buildFreeSpace(const UModelIndex & index, UByteArray & freeSpace)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    if (model->action(index) == Actions::Remove) {
        freeSpace.clear();
        return U_SUCCESS;
    }
    freeSpace = model->full(index);
    return U_SUCCESS;
}

USTATUS FfsBuilder::growVolume(UByteArray & header, const UINT32 size, UINT32 & newSize)
{
    if ((UINT32)header.size() < sizeof(EFI_FIRMWARE_VOLUME_HEADER))
        return U_INVALID_VOLUME;

    EFI_FIRMWARE_VOLUME_HEADER* volumeHeader = (EFI_FIRMWARE_VOLUME_HEADER*)header.data();
    if (volumeHeader->HeaderLength < sizeof(EFI_FIRMWARE_VOLUME_HEADER) || volumeHeader->HeaderLength > (UINT32)header.size())
        return U_INVALID_VOLUME;

    UINT32 blockMapSize = volumeHeader->HeaderLength - sizeof(EFI_FIRMWARE_VOLUME_HEADER);
    if (blockMapSize % sizeof(EFI_FV_BLOCK_MAP_ENTRY) != 0)
        return U_INVALID_VOLUME;
    UINT32 blockMapCount = blockMapSize / sizeof(EFI_FV_BLOCK_MAP_ENTRY);
    if (blockMapCount < 2)
        return U_INVALID_VOLUME;

    EFI_FV_BLOCK_MAP_ENTRY* blockMap = (EFI_FV_BLOCK_MAP_ENTRY*)(header.data() + sizeof(EFI_FIRMWARE_VOLUME_HEADER));
    if (blockMap[blockMapCount - 1].NumBlocks != 0 || blockMap[blockMapCount - 1].Length != 0)
        return U_INVALID_VOLUME;
    if (blockMapCount > 2)
        return U_COMPLEX_BLOCK_MAP;
    if (blockMap[0].Length == 0)
        return U_INVALID_VOLUME;
    if (newSize <= size)
        return U_INVALID_PARAMETER;

    UINT32 remainder = newSize % blockMap[0].Length;
    if (remainder != 0)
        newSize += blockMap[0].Length - remainder;

    blockMap[0].NumBlocks = newSize / blockMap[0].Length;
    volumeHeader->FvLength = (UINT64)blockMap[0].NumBlocks * (UINT64)blockMap[0].Length;
    volumeHeader->Checksum = 0;
    volumeHeader->Checksum = calculateChecksum16((const UINT16*)volumeHeader, volumeHeader->HeaderLength);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildPadFile(const UByteArray & guid, const UINT32 size, const UINT8 ffsVersion, const UINT8 revision, const UINT8 erasePolarity, UByteArray & pad)
{
    if (size < sizeof(EFI_FFS_FILE_HEADER) || erasePolarity == ERASE_POLARITY_UNKNOWN || guid.size() != (int)sizeof(EFI_GUID))
        return U_INVALID_PARAMETER;

    const bool useLargeHeader = (size >= 0xFFFFFF);
    if (useLargeHeader) {
        if (ffsVersion != 3 || size < sizeof(EFI_FFS_FILE_HEADER2))
            return U_INVALID_PARAMETER;
    }

    const char empty = (erasePolarity == ERASE_POLARITY_TRUE) ? '\xFF' : '\x00';
    pad = guid + UByteArray(size - guid.size(), empty);

    EFI_FFS_FILE_HEADER* header = (EFI_FFS_FILE_HEADER*)pad.data();
    UINT32 headerSize = sizeof(EFI_FFS_FILE_HEADER);
    if (useLargeHeader) {
        headerSize = sizeof(EFI_FFS_FILE_HEADER2);
        header->Attributes = FFS_ATTRIB_LARGE_FILE;
        uint32ToUint24(0, header->Size);
        EFI_FFS_FILE_HEADER2* header2 = (EFI_FFS_FILE_HEADER2*)pad.data();
        header2->ExtendedSize = size;
    }
    else {
        header->Attributes = 0x00;
        uint32ToUint24(size, header->Size);
    }

    header->Type = EFI_FV_FILETYPE_PAD;
    header->State = EFI_FILE_HEADER_CONSTRUCTION | EFI_FILE_HEADER_VALID | EFI_FILE_DATA_VALID;
    if (erasePolarity == ERASE_POLARITY_TRUE)
        header->State = (UINT8)~header->State;

    header->IntegrityCheck.Checksum.Header = 0;
    header->IntegrityCheck.Checksum.File = 0;
    header->IntegrityCheck.Checksum.Header = (UINT8)(0x100U - (calculateSum8((const UINT8*)header, headerSize) - header->State));
    header->IntegrityCheck.Checksum.File = (revision == 1) ? FFS_FIXED_CHECKSUM : FFS_FIXED_CHECKSUM2;

    return U_SUCCESS;
}

USTATUS FfsBuilder::buildNvramVolume(const UModelIndex & index, UByteArray & volume)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction || action == Actions::DoNotRebuild) {
        volume = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        volume.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Erase) {
        return erase(index, volume);
    }

    if (action == Actions::Replace || action == Actions::Rebuild) {
        UByteArray header = model->header(index);
        UByteArray origBody = model->body(index);
        if ((UINT32)header.size() < sizeof(EFI_FIRMWARE_VOLUME_HEADER)) {
            msg(UString("buildNvramVolume: invalid volume header"), index);
            return U_INVALID_VOLUME;
        }
        EFI_FIRMWARE_VOLUME_HEADER* volumeHeader = (EFI_FIRMWARE_VOLUME_HEADER*)header.data();
        if (volumeHeader->HeaderLength < sizeof(EFI_FIRMWARE_VOLUME_HEADER) || volumeHeader->HeaderLength > (UINT32)header.size()) {
            msg(UString("buildNvramVolume: invalid volume header length"), index);
            return U_INVALID_VOLUME;
        }

        volumeHeader->Checksum = 0;
        volumeHeader->Checksum = calculateChecksum16((const UINT16*)volumeHeader, volumeHeader->HeaderLength);

        if (model->rowCount(index) > 0) {
            volume.clear();
            for (int i = 0; i < model->rowCount(index); i++) {
                UModelIndex currentIndex = index.model()->index(i, 0, index);
                if (model->action(currentIndex) == Actions::Remove)
                    continue;
                UByteArray store;
                USTATUS result = buildNvramStore(currentIndex, store);
                if (result)
                    return result;
                volume += store;
            }
            if ((UINT32)volume.size() != (UINT32)origBody.size()) {
                msg(usprintf("buildNvramVolume: reconstructed body size %Xh differs from original %Xh", (UINT32)volume.size(), (UINT32)origBody.size()), index);
                return U_INVALID_VOLUME;
            }
        }
        else {
            volume = origBody;
        }

        volume = header + volume + model->tail(index);
        return U_SUCCESS;
    }

    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildNvramStore(const UModelIndex & index, UByteArray & store)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction || action == Actions::DoNotRebuild) {
        store = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        store.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Erase) {
        return erase(index, store);
    }

    UByteArray header = model->header(index);
    UByteArray body = model->body(index);
    const UINT8 type = model->type(index);

    if (action == Actions::Replace || action == Actions::Rebuild) {
        UINT8 emptyByte = 0xFF;
        UModelIndex parentVol = model->findParentOfType(index, Types::Volume);
        if (parentVol.isValid() && !model->hasEmptyParsingData(parentVol)
            && (size_t)model->parsingData(parentVol).size() >= sizeof(VOLUME_PARSING_DATA)) {
            const VOLUME_PARSING_DATA* vp = (const VOLUME_PARSING_DATA*)model->parsingData(parentVol).constData();
            emptyByte = vp->emptyByte;
        }

        if (type == Types::FdcStore && model->rowCount(index) > 0) {
            if ((UINT32)header.size() >= sizeof(INSYDE_FDC_STORE_HEADER)) {
                INSYDE_FDC_STORE_HEADER* fdcHdr = (INSYDE_FDC_STORE_HEADER*)header.data();
                EFI_FIRMWARE_VOLUME_HEADER* vh = &fdcHdr->VolumeHeader;
                const UINT32 vhOffset = (UINT32)((UINT8*)vh - (UINT8*)fdcHdr);
                if (vh->Signature == EFI_FV_SIGNATURE
                    && vh->HeaderLength >= sizeof(EFI_FIRMWARE_VOLUME_HEADER)
                    && vhOffset <= (UINT32)header.size()
                    && vh->HeaderLength <= (UINT32)header.size() - vhOffset) {
                    vh->Checksum = 0;
                    vh->Checksum = calculateChecksum16((const UINT16*)vh, vh->HeaderLength);
                }
            }
            body.clear();
            for (int i = 0; i < model->rowCount(index); i++) {
                UByteArray child;
                USTATUS res = buildNvramStore(index.model()->index(i, 0, index), child);
                if (res)
                    return res;
                body += child;
            }
        }
        else if ((type == Types::VssStore || type == Types::Vss2Store) && model->rowCount(index) > 0 && action == Actions::Rebuild) {
            body.clear();
            for (int i = 0; i < model->rowCount(index); i++) {
                UModelIndex currentIndex = index.model()->index(i, 0, index);
                UINT8 currentAction = model->action(currentIndex);
                if (currentAction == Actions::Remove)
                    continue;
                UByteArray currentHeader = model->header(currentIndex);
                UByteArray currentBody = model->body(currentIndex);
                if ((currentAction == Actions::Rebuild || currentAction == Actions::Replace)
                    && model->type(currentIndex) == Types::VssEntry
                    && model->subtype(currentIndex) == Subtypes::AppleVssEntry
                    && (UINT32)currentHeader.size() >= sizeof(VSS_APPLE_VARIABLE_HEADER)) {
                    VSS_APPLE_VARIABLE_HEADER* appleHdr = (VSS_APPLE_VARIABLE_HEADER*)currentHeader.data();
                    appleHdr->DataCrc32 = (UINT32)crc32(0, (const UINT8*)currentBody.constData(), (uInt)currentBody.size());
                }
                body += currentHeader + currentBody + model->tail(currentIndex);
                // VSS2 variable entries are 4-byte aligned inside the store
                if (type == Types::Vss2Store && model->type(currentIndex) == Types::VssEntry) {
                    UINT32 align4 = (UINT32)body.size() % 4;
                    if (align4)
                        body += UByteArray(4 - align4, (char)emptyByte);
                }
            }
        }
        else if (type == Types::SysFStore && body.size() >= (int)sizeof(UINT32)) {
            UByteArray combined = header + body;
            UINT32 calculatedCrc = (UINT32)crc32(0, (const UINT8*)combined.constData(), (uInt)(combined.size() - sizeof(UINT32)));
            std::memcpy(body.data() + body.size() - sizeof(UINT32), &calculatedCrc, sizeof(UINT32));
        }
        else if (type == Types::EvsaStore && header.size() >= (int)sizeof(EVSA_ENTRY_HEADER)) {
            UByteArray combined = header + body;
            const EVSA_STORE_ENTRY* evsaStoreHeader = (const EVSA_STORE_ENTRY*)combined.constData();
            if (evsaStoreHeader->Header.Size >= 2 && evsaStoreHeader->Header.Size <= (UINT32)combined.size()) {
                EVSA_ENTRY_HEADER* hdr = (EVSA_ENTRY_HEADER*)header.data();
                hdr->Checksum = calculateChecksum8(((const UINT8*)evsaStoreHeader) + 2, evsaStoreHeader->Header.Size - 2);
            }
        }
        else if (type == Types::FtwStore && header.size() >= (int)sizeof(EFI_FAULT_TOLERANT_WORKING_BLOCK_HEADER32)) {
            UByteArray hdrCopy = header;
            EFI_FAULT_TOLERANT_WORKING_BLOCK_HEADER32* ftwHdr = (EFI_FAULT_TOLERANT_WORKING_BLOCK_HEADER32*)hdrCopy.data();
            ftwHdr->Crc = emptyByte ? 0xFFFFFFFFU : 0x00000000U;
            ftwHdr->State = emptyByte ? 0xFF : 0x00;
            UINT32 crc = (UINT32)crc32(0, (const UINT8*)hdrCopy.constData(), (uInt)hdrCopy.size());
            EFI_FAULT_TOLERANT_WORKING_BLOCK_HEADER32* realHdr = (EFI_FAULT_TOLERANT_WORKING_BLOCK_HEADER32*)header.data();
            realHdr->Crc = crc;
        }
    }

    store = header + body + model->tail(index);
    return U_SUCCESS;
}

USTATUS FfsBuilder::buildVolume(const UModelIndex & index, UByteArray & volume)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    if (model->subtype(index) == Subtypes::NvramVolume)
        return buildNvramVolume(index, volume);

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction || action == Actions::DoNotRebuild) {
        volume = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        volume.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Erase) {
        return erase(index, volume);
    }

    if (action != Actions::Replace && action != Actions::Rebuild) {
        msg(UString("buildVolume: unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    if (model->subtype(index) == Subtypes::AppleMicrocodeVolume) {
        if (model->rowCount(index) > 0) {
            UByteArray rebuiltBody;
            USTATUS res = buildRawArea(index, rebuiltBody, false, true);
            if (res)
                return res;
            UByteArray hdr = model->header(index);
            if ((UINT32)hdr.size() >= sizeof(EFI_FIRMWARE_VOLUME_HEADER)) {
                EFI_FIRMWARE_VOLUME_HEADER* vh = (EFI_FIRMWARE_VOLUME_HEADER*)hdr.data();
                if (vh->Signature == EFI_FV_SIGNATURE && vh->HeaderLength >= sizeof(EFI_FIRMWARE_VOLUME_HEADER) && vh->HeaderLength <= (UINT32)hdr.size()) {
                    vh->Checksum = 0;
                    vh->Checksum = calculateChecksum16((const UINT16*)vh, vh->HeaderLength);
                }
            }
            volume = hdr + rebuiltBody + model->tail(index);
            return U_SUCCESS;
        }
        volume = model->full(index);
        return U_SUCCESS;
    }

    if (model->subtype(index) != Subtypes::Ffs2Volume && model->subtype(index) != Subtypes::Ffs3Volume) {
        volume = model->full(index);
        return U_SUCCESS;
    }

    UByteArray header = model->header(index);
    UByteArray origBody = model->body(index);
    if ((UINT32)header.size() < sizeof(EFI_FIRMWARE_VOLUME_HEADER)) {
        msg(UString("buildVolume: invalid volume header size"), index);
        return U_INVALID_VOLUME;
    }

    EFI_FIRMWARE_VOLUME_HEADER* volumeHeader = (EFI_FIRMWARE_VOLUME_HEADER*)header.data();
    if (volumeHeader->HeaderLength < sizeof(EFI_FIRMWARE_VOLUME_HEADER) || volumeHeader->HeaderLength > (UINT32)header.size()) {
        msg(UString("buildVolume: invalid volume header length, reconstruction is not possible"), index);
        return U_INVALID_VOLUME;
    }

    VOLUME_PARSING_DATA pdata = {};
    if (!model->hasEmptyParsingData(index) && (size_t)model->parsingData(index).size() >= sizeof(VOLUME_PARSING_DATA)) {
        pdata = *(const VOLUME_PARSING_DATA*)model->parsingData(index).constData();
    }
    else {
        pdata.emptyByte = (volumeHeader->Attributes & EFI_FVB_ERASE_POLARITY) ? 0xFF : 0x00;
        pdata.ffsVersion = (model->subtype(index) == Subtypes::Ffs3Volume) ? 3 : 2;
        pdata.revision = volumeHeader->Revision;
    }

    const UINT8 ffsVersion = (pdata.ffsVersion == 3) ? 3 : 2;
    const UINT8 revision = pdata.revision ? pdata.revision : volumeHeader->Revision;
    const UINT8 polarity = pdata.emptyByte ? ERASE_POLARITY_TRUE : ERASE_POLARITY_FALSE;
    const char empty = (char)pdata.emptyByte;

    volumeHeader->Checksum = 0;
    volumeHeader->Checksum = calculateChecksum16((const UINT16*)volumeHeader, volumeHeader->HeaderLength);

    UINT32 volumeSize = (UINT32)(header.size() + origBody.size());
    UINT32 freeSpaceOffset = 0;

    if (model->rowCount(index) > 0) {
        volume.clear();

        // Save/restore PEI entry point tracking for nested volumes
        const UINT32 savedOldPei = oldPeiCoreEntryPoint;
        const UINT32 savedNewPei = newPeiCoreEntryPoint;
        oldPeiCoreEntryPoint = 0;
        newPeiCoreEntryPoint = 0;

        // Calculate volume base address for uncompressed volumes
        UINT32 volumeBase = 0;
        bool baseFound = false;
        bool hasVtf = false;

        for (int i = 0; i < model->rowCount(index); i++) {
            UModelIndex child = index.model()->index(i, 0, index);
            if (model->type(child) == Types::File && model->action(child) != Actions::Remove) {
                UByteArray fhdr = model->header(child);
                if (fhdr.size() >= (int)sizeof(EFI_GUID) && fhdr.left(sizeof(EFI_GUID)) == EFI_FFS_VOLUME_TOP_FILE_GUID) {
                    hasVtf = true;
                    baseFound = true;
                    volumeBase = (UINT32)(0x100000000ULL - volumeSize);
                    break;
                }
            }
        }

        const bool inCompressedVolume = isVolumeInsideCompressedAncestor(model, index);
        if (inCompressedVolume) {
            baseFound = true;
            volumeBase = 0;
        }

        // Capture original PEI Core entry point if VTF is present
        if (hasVtf && volumeBase != 0) {
            for (int i = 0; i < model->rowCount(index); i++) {
                UModelIndex child = index.model()->index(i, 0, index);
                if (model->type(child) == Types::File
                    && model->subtype(child) == EFI_FV_FILETYPE_PEI_CORE
                    && model->action(child) != Actions::Insert) {
                    for (int j = 0; j < model->rowCount(child); j++) {
                        UModelIndex sec = child.model()->index(j, 0, child);
                        if (model->type(sec) == Types::Section
                            && (model->subtype(sec) == EFI_SECTION_PE32 || model->subtype(sec) == EFI_SECTION_TE)) {
                            UINT32 ep = 0;
                            if (getEntryPoint(model->body(sec), sec, ep) == U_SUCCESS) {
                                oldPeiCoreEntryPoint = ep;
                                break;
                            }
                        }
                    }
                    if (oldPeiCoreEntryPoint)
                        break;
                }
            }
        }

        // Fallback: determine volume base from first uncompressed PEI file
        if (!baseFound) {
            for (int i = 0; i < model->rowCount(index); i++) {
                UModelIndex child = index.model()->index(i, 0, index);
                if (model->type(child) != Types::File)
                    continue;
                if (model->action(child) == Actions::Remove || model->action(child) == Actions::Insert)
                    continue;
                UINT8 st = model->subtype(child);
                if (st != EFI_FV_FILETYPE_PEI_CORE && st != EFI_FV_FILETYPE_PEIM && st != EFI_FV_FILETYPE_COMBINED_PEIM_DRIVER)
                    continue;

                UINT32 fileRelOffset = model->offset(child);
                for (int j = 0; j < model->rowCount(child); j++) {
                    UModelIndex sec = child.model()->index(j, 0, child);
                    if (model->type(sec) == Types::Section
                        && (model->subtype(sec) == EFI_SECTION_PE32 || model->subtype(sec) == EFI_SECTION_TE)
                        && model->action(sec) != Actions::Remove && model->action(sec) != Actions::Insert) {
                        UINT32 relBase = fileRelOffset + model->offset(sec) + model->headerSize(sec);
                        UINT32 imageBase = 0;
                        if (getBase(model->body(sec), sec, imageBase) == U_SUCCESS && imageBase >= relBase) {
                            volumeBase = imageBase - relBase;
                            baseFound = true;
                            break;
                        }
                    }
                }
                if (baseFound)
                    break;
            }
        }

        UINT32 offset = 0;
        UByteArray padFileGuid = EFI_FFS_PAD_FILE_GUID;
        UByteArray vtf;
        UModelIndex vtfIndex;
        UINT32 nonUefiDataOffset = 0;
        UByteArray nonUefiData;

        for (int i = 0; i < model->rowCount(index); i++) {
            UModelIndex child = index.model()->index(i, 0, index);
            const UINT8 childType = model->type(child);
            const UINT8 childAction = model->action(child);

            if (childAction == Actions::Remove)
                continue;

            if (childType == Types::File) {
                UByteArray origChildHeader = model->header(child);
                if ((UINT32)origChildHeader.size() < sizeof(EFI_FFS_FILE_HEADER)) {
                    oldPeiCoreEntryPoint = savedOldPei;
                    newPeiCoreEntryPoint = savedNewPei;
                    msg(UString("buildVolume: invalid file header in volume"), child);
                    return U_INVALID_FILE;
                }
                const EFI_FFS_FILE_HEADER* origFhdr = (const EFI_FFS_FILE_HEADER*)origChildHeader.constData();

                // Empty pad files are skipped and regenerated as needed for alignment/fixed gaps
                if (origFhdr->Type == EFI_FV_FILETYPE_PAD) {
                    padFileGuid = origChildHeader.left(sizeof(EFI_GUID));
                    if (model->rowCount(child) == 0 && isUniformByte(model->body(child), pdata.emptyByte)) {
                        continue;
                    }
                }

                // Defer Volume Top File to end of volume
                if (origChildHeader.left(sizeof(EFI_GUID)) == EFI_FFS_VOLUME_TOP_FILE_GUID) {
                    vtfIndex = child;
                    USTATUS res = buildFile(child, ffsVersion, revision, polarity, 0, vtf);
                    if (res) {
                        oldPeiCoreEntryPoint = savedOldPei;
                        newPeiCoreEntryPoint = savedNewPei;
                        return res;
                    }
                    continue;
                }

                // Align to 8-byte boundary
                UINT32 align8 = offset % 8;
                if (align8) {
                    align8 = 8 - align8;
                    offset += align8;
                    volume += UByteArray(align8, empty);
                }

                // Preserve exact offset for Fixed files and non-empty pad files in uncompressed volumes (FIT / Startup AP / ROM holes)
                const bool isNonEmptyPad = (origFhdr->Type == EFI_FV_FILETYPE_PAD);
                const bool mustStayFixed = !inCompressedVolume
                    && (model->fixed(child) || (origFhdr->Attributes & FFS_ATTRIB_FIXED) || isNonEmptyPad)
                    && childAction != Actions::Insert
                    && model->offset(child) >= (UINT32)header.size();

                if (mustStayFixed) {
                    const UINT32 targetOffset = model->offset(child) - (UINT32)header.size();
                    if (offset > targetOffset) {
                        oldPeiCoreEntryPoint = savedOldPei;
                        newPeiCoreEntryPoint = savedNewPei;
                        msg(usprintf("buildVolume: fixed file cannot be placed at offset %Xh (current offset %Xh, overflow by %Xh (%u) bytes)",
                            targetOffset + (UINT32)header.size(), offset + (UINT32)header.size(), offset - targetOffset, offset - targetOffset), child);
                        return U_INVALID_VOLUME;
                    }
                    if (targetOffset > offset) {
                        UINT32 gap = targetOffset - offset;
                        if (gap < sizeof(EFI_FFS_FILE_HEADER)) {
                            oldPeiCoreEntryPoint = savedOldPei;
                            newPeiCoreEntryPoint = savedNewPei;
                            msg(usprintf("buildVolume: gap before fixed file (%u bytes) is smaller than minimum pad file size (%u bytes)",
                                gap, (UINT32)sizeof(EFI_FFS_FILE_HEADER)), child);
                            return U_INVALID_VOLUME;
                        }
                        UByteArray pad;
                        USTATUS res = buildPadFile(padFileGuid, gap, ffsVersion, revision, polarity, pad);
                        if (res) {
                            oldPeiCoreEntryPoint = savedOldPei;
                            newPeiCoreEntryPoint = savedNewPei;
                            return res;
                        }
                        volume += pad;
                        offset += gap;
                    }
                }

                // First build pass to determine final header attributes/size
                UINT32 fileBase = volumeBase ? (volumeBase + (UINT32)header.size() + offset) : 0;
                UByteArray file;
                USTATUS result = buildFile(child, ffsVersion, revision, polarity, fileBase, file);
                if (result) {
                    oldPeiCoreEntryPoint = savedOldPei;
                    newPeiCoreEntryPoint = savedNewPei;
                    return result;
                }
                if (file.isEmpty())
                    continue;

                const EFI_FFS_FILE_HEADER* builtFhdr = (const EFI_FFS_FILE_HEADER*)file.constData();
                UINT32 builtHeaderSize = computeFileHeaderSize(builtFhdr->Attributes, ffsVersion, revision);
                UINT32 alignment = computeFileAlignment(builtFhdr->Attributes, revision);
                UINT32 alignmentBase = (UINT32)header.size() + offset + builtHeaderSize;
                if (!mustStayFixed && alignment > 1 && (alignmentBase % alignment) != 0) {
                    UINT32 padSize = alignment - (alignmentBase % alignment);
                    while (padSize < sizeof(EFI_FFS_FILE_HEADER))
                        padSize += alignment;
                    UByteArray pad;
                    result = buildPadFile(padFileGuid, padSize, ffsVersion, revision, polarity, pad);
                    if (result) {
                        oldPeiCoreEntryPoint = savedOldPei;
                        newPeiCoreEntryPoint = savedNewPei;
                        return result;
                    }
                    volume += pad;
                    offset += padSize;

                    // Rebuild file with updated base if rebasing is active
                    if (volumeBase != 0) {
                        fileBase = volumeBase + (UINT32)header.size() + offset;
                        file.clear();
                        result = buildFile(child, ffsVersion, revision, polarity, fileBase, file);
                        if (result) {
                            oldPeiCoreEntryPoint = savedOldPei;
                            newPeiCoreEntryPoint = savedNewPei;
                            return result;
                        }
                    }
                }

                volume += file;
                offset += (UINT32)file.size();
            }
            else if (childType == Types::FreeSpace) {
                // Check if non-UEFI data follows this free space item
                if (i + 1 < model->rowCount(index)) {
                    UModelIndex nextChild = index.model()->index(i + 1, 0, index);
                    if (model->action(nextChild) != Actions::Remove) {
                        USTATUS res = build(nextChild, nonUefiData);
                        if (res) {
                            oldPeiCoreEntryPoint = savedOldPei;
                            newPeiCoreEntryPoint = savedNewPei;
                            return res;
                        }
                        if (model->offset(nextChild) >= (UINT32)header.size())
                            nonUefiDataOffset = model->offset(nextChild) - (UINT32)header.size();
                        else if ((UINT32)origBody.size() >= (UINT32)nonUefiData.size())
                            nonUefiDataOffset = (UINT32)origBody.size() - (UINT32)nonUefiData.size();
                        break;
                    }
                }
            }
            else if (childType == Types::Padding) {
                USTATUS res = build(child, nonUefiData);
                if (res) {
                    oldPeiCoreEntryPoint = savedOldPei;
                    newPeiCoreEntryPoint = savedNewPei;
                    return res;
                }
                if (model->offset(child) >= (UINT32)header.size())
                    nonUefiDataOffset = model->offset(child) - (UINT32)header.size();
                else if ((UINT32)origBody.size() >= (UINT32)nonUefiData.size())
                    nonUefiDataOffset = (UINT32)origBody.size() - (UINT32)nonUefiData.size();
                break;
            }
        }

        if (!vtf.isEmpty() && !nonUefiData.isEmpty()) {
            oldPeiCoreEntryPoint = savedOldPei;
            newPeiCoreEntryPoint = savedNewPei;
            msg(UString("buildVolume: both VTF and non-UEFI data found in the volume, reconstruction is not possible"), index);
            return U_INVALID_VOLUME;
        }

        if (pdata.hasValidUsedSpace) {
            UINT32 alignedOff = ALIGN8(offset);
            freeSpaceOffset = (UINT32)header.size() + alignedOff;
        }

        if (!vtf.isEmpty()) {
            // Align current end to 8 bytes before placing pad / VTF
            UINT32 align8 = offset % 8;
            if (align8) {
                align8 = 8 - align8;
                offset += align8;
                volume += UByteArray(align8, empty);
            }

            if ((UINT32)vtf.size() > (UINT32)origBody.size()) {
                oldPeiCoreEntryPoint = savedOldPei;
                newPeiCoreEntryPoint = savedNewPei;
                msg(UString("buildVolume: VTF is larger than volume body"), index);
                return U_INVALID_FILE;
            }
            UINT32 vtfOffset = (UINT32)origBody.size() - (UINT32)vtf.size();
            if (vtfOffset % 8 != 0) {
                oldPeiCoreEntryPoint = savedOldPei;
                newPeiCoreEntryPoint = savedNewPei;
                msg(UString("buildVolume: wrong size of the Volume Top File"), index);
                return U_INVALID_FILE;
            }
            if (offset > vtfOffset) {
                oldPeiCoreEntryPoint = savedOldPei;
                newPeiCoreEntryPoint = savedNewPei;
                msg(usprintf("buildVolume: no space left to insert VTF, need %Xh (%u) byte(s) more",
                    offset - vtfOffset, offset - vtfOffset), index);
                return U_INVALID_VOLUME;
            }
            if (vtfOffset > offset) {
                UINT32 gap = vtfOffset - offset;
                if (gap < sizeof(EFI_FFS_FILE_HEADER)) {
                    oldPeiCoreEntryPoint = savedOldPei;
                    newPeiCoreEntryPoint = savedNewPei;
                    msg(usprintf("buildVolume: gap before VTF (%u bytes) is smaller than minimum pad file size", gap), index);
                    return U_INVALID_VOLUME;
                }
                UByteArray pad;
                USTATUS res = buildPadFile(padFileGuid, gap, ffsVersion, revision, polarity, pad);
                if (res) {
                    oldPeiCoreEntryPoint = savedOldPei;
                    newPeiCoreEntryPoint = savedNewPei;
                    return res;
                }
                volume += pad;
                offset += gap;
            }

            // Rebuild VTF at its final base and patch PEI Core entry point if it moved
            UINT32 vtfBase = volumeBase ? (volumeBase + (UINT32)header.size() + vtfOffset) : 0;
            vtf.clear();
            USTATUS res = buildFile(vtfIndex, ffsVersion, revision, polarity, vtfBase, vtf);
            if (res) {
                oldPeiCoreEntryPoint = savedOldPei;
                newPeiCoreEntryPoint = savedNewPei;
                return res;
            }

            if (oldPeiCoreEntryPoint != 0 && newPeiCoreEntryPoint != 0 && oldPeiCoreEntryPoint != newPeiCoreEntryPoint) {
                EFI_FFS_FILE_HEADER* vtfHdr = (EFI_FFS_FILE_HEADER*)vtf.data();
                UINT32 vtfHdrSize = computeFileHeaderSize(vtfHdr->Attributes, ffsVersion, revision);
                UINT32 vtfTailSize = (revision == 1 && (vtfHdr->Attributes & FFS_ATTRIB_TAIL_PRESENT)) ? (UINT32)sizeof(UINT16) : 0;
                if ((UINT32)vtf.size() > vtfHdrSize + vtfTailSize) {
                    UByteArray vtfBodyView = vtf.mid(vtfHdrSize, (int)((UINT32)vtf.size() - vtfHdrSize - vtfTailSize));
                    UByteArray oldBytes((const char*)&oldPeiCoreEntryPoint, sizeof(oldPeiCoreEntryPoint));
                    int bodyPos = vtfBodyView.lastIndexOf(oldBytes);
                    if (bodyPos == -1) {
                        msg(UString("buildVolume: PEI Core entry point changed but could not be located in VTF"), vtfIndex);
                    }
                    else {
                        std::memcpy(vtf.data() + vtfHdrSize + bodyPos, &newPeiCoreEntryPoint, sizeof(newPeiCoreEntryPoint));
                        // Recalculate VTF data checksum and revision-1 tail if present
                        if (vtfHdr->Attributes & FFS_ATTRIB_CHECKSUM) {
                            UINT32 bodyLen = (UINT32)vtf.size() - vtfHdrSize - vtfTailSize;
                            vtfHdr->IntegrityCheck.Checksum.File = calculateChecksum8((const UINT8*)vtf.constData() + vtfHdrSize, bodyLen);
                            if (vtfTailSize) {
                                vtf.data()[vtf.size() - 2] = (char)(UINT8)(~vtfHdr->IntegrityCheck.Checksum.Header);
                                vtf.data()[vtf.size() - 1] = (char)(UINT8)(~vtfHdr->IntegrityCheck.Checksum.File);
                            }
                        }
                    }
                }
            }

            volume += vtf;
        }
        else if (!nonUefiData.isEmpty()) {
            if (offset > nonUefiDataOffset) {
                oldPeiCoreEntryPoint = savedOldPei;
                newPeiCoreEntryPoint = savedNewPei;
                msg(usprintf("buildVolume: no space left to insert non-UEFI data, need %Xh (%u) byte(s) more",
                    offset - nonUefiDataOffset, offset - nonUefiDataOffset), index);
                return U_INVALID_VOLUME;
            }
            if (nonUefiDataOffset > offset) {
                volume += UByteArray(nonUefiDataOffset - offset, empty);
            }
            volume += nonUefiData;
            if ((UINT32)volume.size() < (UINT32)origBody.size()) {
                volume += UByteArray((UINT32)origBody.size() - (UINT32)volume.size(), empty);
            }
        }
        else {
            if ((UINT32)origBody.size() > (UINT32)volume.size()) {
                volume += UByteArray((UINT32)origBody.size() - (UINT32)volume.size(), empty);
            }
            else if ((UINT32)volume.size() > (UINT32)origBody.size()) {
                UINT8 parentType = model->type(index.parent());
                if (parentType != Types::File && parentType != Types::Section) {
                    oldPeiCoreEntryPoint = savedOldPei;
                    newPeiCoreEntryPoint = savedNewPei;
                    msg(usprintf("buildVolume: root volume cannot be grown, need %Xh (%u) byte(s) more",
                        (UINT32)volume.size() - (UINT32)origBody.size(),
                        (UINT32)volume.size() - (UINT32)origBody.size()), index);
                    return U_INVALID_VOLUME;
                }

                UINT32 newSize = (UINT32)(header.size() + volume.size());
                USTATUS growRes = growVolume(header, volumeSize, newSize);
                if (growRes) {
                    oldPeiCoreEntryPoint = savedOldPei;
                    newPeiCoreEntryPoint = savedNewPei;
                    msg(UString("buildVolume: growVolume failed with error ") + errorCodeToUString(growRes), index);
                    return growRes;
                }

                volume += UByteArray(newSize - (UINT32)header.size() - (UINT32)volume.size(), empty);
                volumeSize = newSize;
            }
        }

        oldPeiCoreEntryPoint = savedOldPei;
        newPeiCoreEntryPoint = savedNewPei;
    }
    else {
        volume = origBody;
    }

    if ((UINT32)(header.size() + volume.size()) != volumeSize) {
        msg(usprintf("buildVolume: reconstructed volume size %Xh differs from expected %Xh",
            (UINT32)(header.size() + volume.size()), volumeSize), index);
        return U_INVALID_VOLUME;
    }

    volume = header + volume;

    // Update Apple ZeroVector fields if present
    volumeHeader = (EFI_FIRMWARE_VOLUME_HEADER*)volume.data();
    bool headerModified = false;
    if (pdata.hasAppleCrc32) {
        UINT32 currentCrc = readUnaligned((const UINT32*)(volume.constData() + 8));
        UINT32 crc = (UINT32)crc32(0, (const UINT8*)volume.constData() + volumeHeader->HeaderLength, (uInt)(volume.size() - volumeHeader->HeaderLength));
        if (currentCrc != crc) {
            std::memcpy(volume.data() + 8, &crc, sizeof(crc));
            headerModified = true;
        }
    }
    if (pdata.hasValidUsedSpace && freeSpaceOffset != 0) {
        UINT32 currentFso = readUnaligned((const UINT32*)(volume.constData() + 12));
        if (currentFso != freeSpaceOffset) {
            std::memcpy(volume.data() + 12, &freeSpaceOffset, sizeof(freeSpaceOffset));
            headerModified = true;
        }
    }
    if (headerModified) {
        volumeHeader = (EFI_FIRMWARE_VOLUME_HEADER*)volume.data();
        volumeHeader->Checksum = 0;
        volumeHeader->Checksum = calculateChecksum16((const UINT16*)volumeHeader, volumeHeader->HeaderLength);
    }

    return U_SUCCESS;
}

USTATUS FfsBuilder::buildFile(const UModelIndex & index, const UINT8 ffsVersion, const UINT8 revision, const UINT8 erasePolarity, const UINT32 base, UByteArray & reconstructed)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction || action == Actions::DoNotRebuild) {
        // model->full(index) already includes header + body + tail
        reconstructed = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        reconstructed.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Erase) {
        return erase(index, reconstructed);
    }

    if (action == Actions::Insert || action == Actions::Replace || action == Actions::Rebuild || action == Actions::Rebase) {
        UByteArray header = model->header(index);
        if ((UINT32)header.size() < sizeof(EFI_FFS_FILE_HEADER)) {
            msg(UString("buildFile: invalid file header size"), index);
            return U_INVALID_FILE;
        }

        if (erasePolarity == ERASE_POLARITY_UNKNOWN) {
            msg(UString("buildFile: unknown erase polarity"), index);
            return U_INVALID_PARAMETER;
        }

        EFI_FFS_FILE_HEADER* fileHeader = (EFI_FFS_FILE_HEADER*)header.data();

        // Check file state when rebuilding existing files
        UINT8 state = fileHeader->State;
        if (state & EFI_FILE_ERASE_POLARITY)
            state = (UINT8)~state;

        if (action == Actions::Rebuild) {
            if (state & EFI_FILE_HEADER_INVALID) {
                msg(UString("buildFile: file in HEADER_INVALID state removed during rebuild"), index);
                reconstructed.clear();
                return U_SUCCESS;
            }
            if (state & EFI_FILE_DELETED) {
                msg(UString("buildFile: file in DELETED state removed during rebuild"), index);
                reconstructed.clear();
                return U_SUCCESS;
            }
            if (state & EFI_FILE_MARKED_FOR_UPDATE) {
                msg(UString("buildFile: file MARKED_FOR_UPDATE state cleared"), index);
            }
            else if (!(state & EFI_FILE_DATA_VALID)) {
                msg(UString("buildFile: file without DATA_VALID state removed during rebuild"), index);
                reconstructed.clear();
                return U_SUCCESS;
            }
        }

        // Reconstruct file body
        if (model->rowCount(index) > 0) {
            reconstructed.clear();
            const UINT8 subtype = model->subtype(index);

            if (subtype == EFI_FV_FILETYPE_PAD) {
                // Non-empty pad file: rebuild from children so edits inside it (e.g. FIT in pad file) take effect
                USTATUS res = buildRawArea(index, reconstructed, false, false);
                if (res)
                    return res;
            }
            else if ((subtype == EFI_FV_FILETYPE_RAW || subtype == EFI_FV_FILETYPE_ALL)
                     && model->type(index.model()->index(0, 0, index)) != Types::Section) {
                // Check if this is an NVAR store (whose children are NVAR entries rather than raw-area volumes)
                UModelIndex firstChild = index.model()->index(0, 0, index);
                UINT8 firstType = model->type(firstChild);
                if (firstType == Types::NvarEntry || firstType == Types::NvarGuidStore) {
                    reconstructed = model->body(index);
                }
                else {
                    USTATUS res = buildRawArea(index, reconstructed, false, false);
                    if (res)
                        return res;
                }
            }
            else {
                // File contains sections
                UINT32 offset = 0;
                const UINT32 headerSize = (UINT32)header.size();

                for (int i = 0; i < model->rowCount(index); i++) {
                    UModelIndex child = index.model()->index(i, 0, index);
                    if (model->action(child) == Actions::Remove)
                        continue;

                    if (model->type(child) == Types::Section) {
                        UINT8 align4 = offset % 4;
                        if (align4) {
                            align4 = 4 - align4;
                            offset += align4;
                            reconstructed += UByteArray(align4, '\x00');
                        }

                        UINT32 sectionBase = base ? (base + headerSize + offset) : 0;
                        UByteArray section;
                        USTATUS res = buildSection(child, ffsVersion, sectionBase, section);
                        if (res)
                            return res;
                        if (section.isEmpty())
                            continue;

                        reconstructed += section;
                        offset += (UINT32)section.size();
                    }
                    else if (model->type(child) == Types::Padding) {
                        UByteArray padData;
                        USTATUS res = buildPadding(child, padData);
                        if (res)
                            return res;
                        reconstructed += padData;
                        offset += (UINT32)padData.size();
                    }
                    else {
                        UByteArray otherData;
                        USTATUS res = build(child, otherData);
                        if (res)
                            return res;
                        reconstructed += otherData;
                        offset += (UINT32)otherData.size();
                    }
                }
            }
        }
        else {
            reconstructed = model->body(index);
        }

        // Update file header size (handling FFSv2, Lenovo FFSv2 large, and FFSv3 large files)
        const UINT8 tailSize = (revision == 1 && (fileHeader->Attributes & FFS_ATTRIB_TAIL_PRESENT)) ? (UINT8)sizeof(UINT16) : 0;
        const bool isLenovoLarge = (ffsVersion == 2 && revision == 2 && (fileHeader->Attributes & FFS_ATTRIB_LARGE_FILE) && header.size() == (int)sizeof(EFI_FFS_FILE_HEADER2_LENOVO));
        const bool isFfs3Large = (ffsVersion == 3 && ((fileHeader->Attributes & FFS_ATTRIB_LARGE_FILE) || (sizeof(EFI_FFS_FILE_HEADER) + reconstructed.size() + tailSize >= 0xFFFFFF)));

        if (isFfs3Large) {
            if (header.size() < (int)sizeof(EFI_FFS_FILE_HEADER2)) {
                header += UByteArray((int)sizeof(EFI_FFS_FILE_HEADER2) - header.size(), '\x00');
            }
            fileHeader = (EFI_FFS_FILE_HEADER*)header.data();
            fileHeader->Attributes |= FFS_ATTRIB_LARGE_FILE;
            uint32ToUint24(0, fileHeader->Size);
            EFI_FFS_FILE_HEADER2* fileHeader2 = (EFI_FFS_FILE_HEADER2*)header.data();
            fileHeader2->ExtendedSize = (UINT64)sizeof(EFI_FFS_FILE_HEADER2) + (UINT64)reconstructed.size() + (UINT64)tailSize;
        }
        else if (isLenovoLarge) {
            fileHeader = (EFI_FFS_FILE_HEADER*)header.data();
            uint32ToUint24(0, fileHeader->Size);
            EFI_FFS_FILE_HEADER2_LENOVO* lenovoHdr = (EFI_FFS_FILE_HEADER2_LENOVO*)header.data();
            lenovoHdr->ExtendedSize = (UINT32)(sizeof(EFI_FFS_FILE_HEADER2_LENOVO) + reconstructed.size() + tailSize);
        }
        else {
            UINT64 total = (UINT64)sizeof(EFI_FFS_FILE_HEADER) + (UINT64)reconstructed.size() + (UINT64)tailSize;
            if (total >= 0xFFFFFFULL) {
                msg(UString("buildFile: resulting file size exceeds 24-bit FFSv2 limit"), index);
                return U_INVALID_FILE;
            }
            if (header.size() > (int)sizeof(EFI_FFS_FILE_HEADER))
                header = header.left(sizeof(EFI_FFS_FILE_HEADER));
            fileHeader = (EFI_FFS_FILE_HEADER*)header.data();
            uint32ToUint24((UINT32)total, fileHeader->Size);
        }

        // Recalculate header checksum (excluding IntegrityCheck and State)
        fileHeader->IntegrityCheck.Checksum.Header = 0;
        fileHeader->IntegrityCheck.Checksum.File = 0;
        fileHeader->IntegrityCheck.Checksum.Header = (UINT8)(0x100U - (calculateSum8((const UINT8*)header.constData(), (UINT32)header.size()) - fileHeader->State));

        // Recalculate data checksum
        if (fileHeader->Attributes & FFS_ATTRIB_CHECKSUM) {
            fileHeader->IntegrityCheck.Checksum.File = calculateChecksum8((const UINT8*)reconstructed.constData(), (UINT32)reconstructed.size());
        }
        else {
            fileHeader->IntegrityCheck.Checksum.File = (revision == 1) ? FFS_FIXED_CHECKSUM : FFS_FIXED_CHECKSUM2;
        }

        // Append revision 1 tail if present
        if (tailSize) {
            UINT8 ht = (UINT8)~fileHeader->IntegrityCheck.Checksum.Header;
            UINT8 ft = (UINT8)~fileHeader->IntegrityCheck.Checksum.File;
            reconstructed += (char)ht;
            reconstructed += (char)ft;
        }

        // Set valid file state
        UINT8 newState = EFI_FILE_DATA_VALID | EFI_FILE_HEADER_VALID | EFI_FILE_HEADER_CONSTRUCTION;
        if (erasePolarity == ERASE_POLARITY_TRUE)
            newState = (UINT8)~newState;
        fileHeader->State = newState;

        reconstructed = header + reconstructed;
        return U_SUCCESS;
    }

    msg(UString("buildFile: unexpected action ") + actionTypeToUString(action), index);
    return U_NOT_IMPLEMENTED;
}

USTATUS FfsBuilder::buildSection(const UModelIndex & index, const UINT8 ffsVersion, const UINT32 base, UByteArray & reconstructed)
{
    if (!index.isValid())
        return U_INVALID_PARAMETER;

    const UINT8 action = model->action(index);
    if (action == Actions::NoAction || action == Actions::DoNotRebuild) {
        reconstructed = model->full(index);
        return U_SUCCESS;
    }
    if (action == Actions::Remove) {
        reconstructed.clear();
        return U_SUCCESS;
    }
    if (action == Actions::Erase) {
        return erase(index, reconstructed);
    }

    if (action != Actions::Insert && action != Actions::Replace && action != Actions::Rebuild && action != Actions::Rebase) {
        msg(UString("buildSection: unexpected action ") + actionTypeToUString(action), index);
        return U_NOT_IMPLEMENTED;
    }

    UByteArray header = model->header(index);
    if ((UINT32)header.size() < sizeof(EFI_COMMON_SECTION_HEADER)) {
        msg(UString("buildSection: invalid section header size"), index);
        return U_INVALID_SECTION;
    }

    const UINT8 subtype = model->subtype(index);
    const EFI_COMMON_SECTION_HEADER* commonHdr = (const EFI_COMMON_SECTION_HEADER*)header.constData();
    const bool isExtendedHeader = (ffsVersion == 3 && uint24ToUint32(commonHdr->Size) == EFI_SECTION2_IS_USED);
    const UINT32 commonHdrSize = isExtendedHeader ? (UINT32)sizeof(EFI_COMMON_SECTION_HEADER2) : (UINT32)sizeof(EFI_COMMON_SECTION_HEADER);

    if (model->rowCount(index) > 0) {
        reconstructed.clear();

        if (subtype == EFI_SECTION_FIRMWARE_VOLUME_IMAGE
            || subtype == EFI_SECTION_RAW
            || subtype == EFI_SECTION_FREEFORM_SUBTYPE_GUID) {
            // Raw-area container section (e.g., nested Firmware Volume)
            bool hasNonRawChild = false;
            for (int i = 0; i < model->rowCount(index); i++) {
                UModelIndex child = index.model()->index(i, 0, index);
                if (model->type(child) == Types::NvarEntry || model->type(child) == Types::NvarGuidStore) {
                    hasNonRawChild = true;
                    break;
                }
            }
            if (hasNonRawChild) {
                reconstructed = model->body(index);
            }
            else {
                for (int i = 0; i < model->rowCount(index); i++) {
                    UModelIndex child = index.model()->index(i, 0, index);
                    if (model->action(child) == Actions::Remove)
                        continue;
                    UByteArray childData;
                    USTATUS res = build(child, childData);
                    if (res)
                        return res;
                    reconstructed += childData;
                }
            }
        }
        else {
            // Encapsulation section containing child sections
            UINT32 offset = 0;
            for (int i = 0; i < model->rowCount(index); i++) {
                UModelIndex child = index.model()->index(i, 0, index);
                if (model->action(child) == Actions::Remove)
                    continue;

                if (model->type(child) == Types::Section) {
                    UINT8 align4 = offset % 4;
                    if (align4) {
                        align4 = 4 - align4;
                        offset += align4;
                        reconstructed += UByteArray(align4, '\x00');
                    }

                    UByteArray childData;
                    USTATUS res = buildSection(child, ffsVersion, 0, childData);
                    if (res)
                        return res;
                    if (childData.isEmpty())
                        continue;

                    reconstructed += childData;
                    offset += (UINT32)childData.size();
                }
                else {
                    UByteArray childData;
                    USTATUS res = build(child, childData);
                    if (res)
                        return res;
                    reconstructed += childData;
                    offset += (UINT32)childData.size();
                }
            }

            if (subtype == EFI_SECTION_COMPRESSION) {
                if ((UINT32)header.size() < commonHdrSize + sizeof(EFI_COMPRESSION_SECTION)) {
                    msg(UString("buildSection: truncated compression section header"), index);
                    return U_INVALID_SECTION;
                }
                UINT8 algorithm = COMPRESSION_ALGORITHM_NONE;
                UINT32 dictSize = 0;
                if (!model->hasEmptyParsingData(index) && (size_t)model->parsingData(index).size() >= sizeof(COMPRESSED_SECTION_PARSING_DATA)) {
                    const COMPRESSED_SECTION_PARSING_DATA* pdata = (const COMPRESSED_SECTION_PARSING_DATA*)model->parsingData(index).constData();
                    algorithm = pdata->algorithm;
                    dictSize = pdata->dictionarySize;
                }
                else {
                    const EFI_COMPRESSION_SECTION* ch = (const EFI_COMPRESSION_SECTION*)(header.constData() + commonHdrSize);
                    if (ch->CompressionType == EFI_STANDARD_COMPRESSION)
                        algorithm = COMPRESSION_ALGORITHM_TIANO;
                    else if (ch->CompressionType == EFI_CUSTOMIZED_COMPRESSION)
                        algorithm = COMPRESSION_ALGORITHM_LZMA;
                    else if (ch->CompressionType == EFI_CUSTOMIZED_COMPRESSION_LZMAF86)
                        algorithm = COMPRESSION_ALGORITHM_LZMAF86;
                    else
                        algorithm = COMPRESSION_ALGORITHM_NONE;
                }

                EFI_COMPRESSION_SECTION* compHdr = (EFI_COMPRESSION_SECTION*)(header.data() + commonHdrSize);
                compHdr->UncompressedLength = (UINT32)reconstructed.size();

                UByteArray legacyPrefix;
                if (algorithm == COMPRESSION_ALGORITHM_LZMA_INTEL_LEGACY && model->bodySize(index) >= sizeof(UINT32))
                    legacyPrefix = model->body(index).left(sizeof(UINT32));

                UByteArray compressed;
                USTATUS res = compress(reconstructed, algorithm, dictSize, compressed, legacyPrefix);
                if (res) {
                    msg(UString("buildSection: compression failed with error ") + errorCodeToUString(res), index);
                    return res;
                }

                if (algorithm == COMPRESSION_ALGORITHM_NONE)
                    compHdr->CompressionType = EFI_NOT_COMPRESSED;
                else if (algorithm == COMPRESSION_ALGORITHM_EFI11 || algorithm == COMPRESSION_ALGORITHM_TIANO || algorithm == COMPRESSION_ALGORITHM_UNDECIDED)
                    compHdr->CompressionType = EFI_STANDARD_COMPRESSION;
                else if (algorithm == COMPRESSION_ALGORITHM_LZMA || algorithm == COMPRESSION_ALGORITHM_LZMA_INTEL_LEGACY)
                    compHdr->CompressionType = EFI_CUSTOMIZED_COMPRESSION;
                else if (algorithm == COMPRESSION_ALGORITHM_LZMAF86)
                    compHdr->CompressionType = EFI_CUSTOMIZED_COMPRESSION_LZMAF86;
                else
                    return U_UNKNOWN_COMPRESSION_ALGORITHM;

                reconstructed = compressed;
            }
            else if (subtype == EFI_SECTION_GUID_DEFINED) {
                if ((UINT32)header.size() < commonHdrSize + sizeof(EFI_GUID_DEFINED_SECTION)) {
                    msg(UString("buildSection: truncated GUID-defined section header"), index);
                    return U_INVALID_SECTION;
                }
                EFI_GUID_DEFINED_SECTION* guidHdr = (EFI_GUID_DEFINED_SECTION*)(header.data() + commonHdrSize);
                UByteArray baGuid((const char*)&guidHdr->SectionDefinitionGuid, sizeof(EFI_GUID));

                UINT8 algorithm = COMPRESSION_ALGORITHM_NONE;
                UINT32 dictSize = 0;
                if (!model->hasEmptyParsingData(index) && (size_t)model->parsingData(index).size() >= sizeof(GUIDED_SECTION_PARSING_DATA)) {
                    const GUIDED_SECTION_PARSING_DATA* pdata = (const GUIDED_SECTION_PARSING_DATA*)model->parsingData(index).constData();
                    algorithm = pdata->algorithm;
                    dictSize = pdata->dictionarySize;
                }

                // Fallback algorithm inference from GUID if parsingData didn't specify one
                if (algorithm == COMPRESSION_ALGORITHM_NONE || algorithm == COMPRESSION_ALGORITHM_UNKNOWN) {
                    if (baGuid == EFI_GUIDED_SECTION_TIANO)
                        algorithm = COMPRESSION_ALGORITHM_TIANO;
                    else if (baGuid == EFI_GUIDED_SECTION_LZMA || baGuid == EFI_GUIDED_SECTION_LZMA_HP || baGuid == EFI_GUIDED_SECTION_LZMA_MS)
                        algorithm = COMPRESSION_ALGORITHM_LZMA;
                    else if (baGuid == EFI_GUIDED_SECTION_LZMAF86)
                        algorithm = COMPRESSION_ALGORITHM_LZMAF86;
                    else if (baGuid == EFI_GUIDED_SECTION_GZIP)
                        algorithm = COMPRESSION_ALGORITHM_GZIP;
                    else if (baGuid == EFI_GUIDED_SECTION_ZLIB_AMD)
                        algorithm = COMPRESSION_ALGORITHM_ZLIB;
                    else if (baGuid == EFI_GUIDED_SECTION_BROTLI)
                        algorithm = COMPRESSION_ALGORITHM_BROTLI;
                    else
                        algorithm = COMPRESSION_ALGORITHM_NONE;
                }

                UByteArray processed;
                if (algorithm != COMPRESSION_ALGORITHM_NONE) {
                    USTATUS res = compress(reconstructed, algorithm, dictSize, processed);
                    if (res) {
                        msg(UString("buildSection: GUIDed section compression failed with error ") + errorCodeToUString(res), index);
                        return res;
                    }

                    // Update format-specific embedded headers inside section header
                    const UINT32 extraOffset = commonHdrSize + (UINT32)sizeof(EFI_GUID_DEFINED_SECTION);
                    if (baGuid == EFI_GUIDED_SECTION_ZLIB_AMD && (UINT32)header.size() >= extraOffset + sizeof(EFI_AMD_ZLIB_SECTION_HEADER)) {
                        EFI_AMD_ZLIB_SECTION_HEADER* amdHdr = (EFI_AMD_ZLIB_SECTION_HEADER*)(header.data() + extraOffset);
                        amdHdr->CompressedSize = (UINT32)processed.size();
                    }
                    else if (baGuid == EFI_GUIDED_SECTION_BROTLI && (UINT32)header.size() >= extraOffset + sizeof(EFI_BROTLI_SECTION_HEADER)) {
                        EFI_BROTLI_SECTION_HEADER* brotliHdr = (EFI_BROTLI_SECTION_HEADER*)(header.data() + extraOffset);
                        brotliHdr->DecompressedSize = (UINT64)reconstructed.size();
                    }
                }
                else {
                    processed = reconstructed;
                }

                // Update CRC32 or warn on cryptographic signatures
                if (baGuid == EFI_GUIDED_SECTION_CRC32) {
                    const UINT32 crcOffset = commonHdrSize + (UINT32)sizeof(EFI_GUID_DEFINED_SECTION);
                    if ((UINT32)header.size() < crcOffset + sizeof(UINT32)) {
                        msg(UString("buildSection: invalid CRC32 section header size"), index);
                        return U_INVALID_SECTION;
                    }
                    UINT32 crc = (UINT32)crc32(0, (const UINT8*)processed.constData(), (uInt)processed.size());
                    std::memcpy(header.data() + crcOffset, &crc, sizeof(crc));
                }
                else if (baGuid == EFI_FIRMWARE_CONTENTS_SIGNED_GUID
                         || baGuid == EFI_CERT_TYPE_RSA2048_SHA256_GUID
                         || (guidHdr->Attributes & EFI_GUIDED_SECTION_AUTH_STATUS_VALID)) {
                    msg(UString("buildSection: GUID-defined section signature may become invalid (") + guidToUString(guidHdr->SectionDefinitionGuid, false) + UString(")"), index);
                }

                reconstructed = processed;
            }
        }
    }
    else {
        // Leaf section
        reconstructed = model->body(index);

        // Rebase uncompressed PE32/TE PEI executables when base is known
        if (base != 0 && (subtype == EFI_SECTION_PE32 || subtype == EFI_SECTION_TE)) {
            UModelIndex parentFile = model->findParentOfType(index, Types::File);
            if (parentFile.isValid()) {
                const UINT8 fileType = model->subtype(parentFile);
                if (fileType == EFI_FV_FILETYPE_SECURITY_CORE
                    || fileType == EFI_FV_FILETYPE_PEI_CORE
                    || fileType == EFI_FV_FILETYPE_PEIM
                    || fileType == EFI_FV_FILETYPE_COMBINED_PEIM_DRIVER) {
                    USTATUS res = rebase(reconstructed, base + (UINT32)header.size(), index);
                    if (res) {
                        msg(UString("buildSection: rebase failed with error ") + errorCodeToUString(res), index);
                        return res;
                    }
                    if (fileType == EFI_FV_FILETYPE_PEI_CORE) {
                        UINT32 ep = 0;
                        if (getEntryPoint(reconstructed, index, ep) == U_SUCCESS)
                            newPeiCoreEntryPoint = ep;
                    }
                }
            }
        }
    }

    // Update section size header (promoting to EFI_COMMON_SECTION_HEADER2 on FFSv3 when >= 0xFFFFFF)
    UINT64 totalSize = (UINT64)header.size() + (UINT64)reconstructed.size();
    if (isExtendedHeader) {
        if (totalSize > 0xFFFFFFFFULL) {
            msg(UString("buildSection: resulting section size exceeds 32-bit FFSv3 limit"), index);
            return U_INVALID_SECTION;
        }
        EFI_COMMON_SECTION_HEADER2* hdr2 = (EFI_COMMON_SECTION_HEADER2*)header.data();
        uint32ToUint24(EFI_SECTION2_IS_USED, hdr2->Size);
        hdr2->ExtendedSize = (UINT32)totalSize;
    }
    else if (totalSize >= 0xFFFFFFULL) {
        if (ffsVersion != 3) {
            msg(UString("buildSection: resulting section size exceeds 24-bit FFSv2 limit"), index);
            return U_INVALID_SECTION;
        }
        // Promote 4-byte common header to 8-byte extended header
        UByteArray extHeader(sizeof(EFI_COMMON_SECTION_HEADER2), '\x00');
        EFI_COMMON_SECTION_HEADER2* hdr2 = (EFI_COMMON_SECTION_HEADER2*)extHeader.data();
        uint32ToUint24(EFI_SECTION2_IS_USED, hdr2->Size);
        hdr2->Type = header.at(3);
        UByteArray restOfHeader = header.mid(sizeof(EFI_COMMON_SECTION_HEADER));
        if (subtype == EFI_SECTION_GUID_DEFINED && (UINT32)restOfHeader.size() >= sizeof(EFI_GUID_DEFINED_SECTION)) {
            EFI_GUID_DEFINED_SECTION* g = (EFI_GUID_DEFINED_SECTION*)restOfHeader.data();
            g->DataOffset = (UINT16)(g->DataOffset + sizeof(UINT32));
        }
        header = extHeader + restOfHeader;
        totalSize = (UINT64)header.size() + (UINT64)reconstructed.size();
        if (totalSize > 0xFFFFFFFFULL) {
            msg(UString("buildSection: resulting section size exceeds 32-bit FFSv3 limit"), index);
            return U_INVALID_SECTION;
        }
        ((EFI_COMMON_SECTION_HEADER2*)header.data())->ExtendedSize = (UINT32)totalSize;
    }
    else {
        EFI_COMMON_SECTION_HEADER* hdr = (EFI_COMMON_SECTION_HEADER*)header.data();
        uint32ToUint24((UINT32)totalSize, hdr->Size);
    }

    reconstructed = header + reconstructed;
    return U_SUCCESS;
}

USTATUS FfsBuilder::getBase(const UByteArray & file, const UModelIndex & sectionIndex, UINT32 & base)
{
    const UINT32 fileSize = (UINT32)file.size();
    if (fileSize < sizeof(EFI_IMAGE_DOS_HEADER))
        return U_INVALID_FILE;

    const EFI_IMAGE_DOS_HEADER* dosHeader = (const EFI_IMAGE_DOS_HEADER*)file.constData();
    if (dosHeader->e_magic == EFI_IMAGE_DOS_SIGNATURE) {
        UINT32 offset = dosHeader->e_lfanew;
        const UINT32 pePrefix = (UINT32)(sizeof(EFI_IMAGE_PE_HEADER) + sizeof(EFI_IMAGE_FILE_HEADER) + sizeof(UINT16));
        if (offset > fileSize || fileSize - offset < pePrefix)
            return U_UNKNOWN_IMAGE_TYPE;
        const EFI_IMAGE_PE_HEADER* peHeader = (const EFI_IMAGE_PE_HEADER*)(file.constData() + offset);
        if (peHeader->Signature != EFI_IMAGE_PE_SIGNATURE)
            return U_UNKNOWN_IMAGE_TYPE;
        offset += (UINT32)(sizeof(EFI_IMAGE_PE_HEADER) + sizeof(EFI_IMAGE_FILE_HEADER));
        UINT16 magic = readUnaligned((const UINT16*)(file.constData() + offset));
        if (magic == EFI_IMAGE_PE_OPTIONAL_HDR32_MAGIC) {
            if (fileSize - offset < sizeof(EFI_IMAGE_OPTIONAL_HEADER32))
                return U_UNKNOWN_PE_OPTIONAL_HEADER_TYPE;
            const EFI_IMAGE_OPTIONAL_HEADER32* opt = (const EFI_IMAGE_OPTIONAL_HEADER32*)(file.constData() + offset);
            base = opt->ImageBase;
            return U_SUCCESS;
        }
        if (magic == EFI_IMAGE_PE_OPTIONAL_HDR64_MAGIC) {
            if (fileSize - offset < sizeof(EFI_IMAGE_OPTIONAL_HEADER64))
                return U_UNKNOWN_PE_OPTIONAL_HEADER_TYPE;
            const EFI_IMAGE_OPTIONAL_HEADER64* opt = (const EFI_IMAGE_OPTIONAL_HEADER64*)(file.constData() + offset);
            base = (UINT32)opt->ImageBase;
            return U_SUCCESS;
        }
        return U_UNKNOWN_PE_OPTIONAL_HEADER_TYPE;
    }
    if (dosHeader->e_magic == EFI_IMAGE_TE_SIGNATURE) {
        if (fileSize < sizeof(EFI_IMAGE_TE_HEADER))
            return U_INVALID_FILE;
        const EFI_IMAGE_TE_HEADER* teHeader = (const EFI_IMAGE_TE_HEADER*)file.constData();
        if (teHeader->StrippedSize < sizeof(EFI_IMAGE_TE_HEADER))
            return U_INVALID_FILE;
        UINT32 teFixup = teHeader->StrippedSize - (UINT32)sizeof(EFI_IMAGE_TE_HEADER);
        if (sectionIndex.isValid() && !model->hasEmptyParsingData(sectionIndex)
            && (size_t)model->parsingData(sectionIndex).size() >= sizeof(TE_IMAGE_SECTION_PARSING_DATA)) {
            const TE_IMAGE_SECTION_PARSING_DATA* pdata = (const TE_IMAGE_SECTION_PARSING_DATA*)model->parsingData(sectionIndex).constData();
            if (pdata->imageBaseType == EFI_IMAGE_TE_BASE_ADJUSTED) {
                base = pdata->adjustedImageBase;
                return U_SUCCESS;
            }
            if (pdata->imageBaseType == EFI_IMAGE_TE_BASE_ORIGINAL) {
                base = pdata->originalImageBase;
                return U_SUCCESS;
            }
        }
        base = (UINT32)teHeader->ImageBase + teFixup;
        return U_SUCCESS;
    }

    return U_UNKNOWN_IMAGE_TYPE;
}

USTATUS FfsBuilder::getEntryPoint(const UByteArray & file, const UModelIndex & sectionIndex, UINT32 & entryPoint)
{
    const UINT32 fileSize = (UINT32)file.size();
    if (fileSize < sizeof(EFI_IMAGE_DOS_HEADER))
        return U_INVALID_FILE;

    const EFI_IMAGE_DOS_HEADER* dosHeader = (const EFI_IMAGE_DOS_HEADER*)file.constData();
    if (dosHeader->e_magic == EFI_IMAGE_DOS_SIGNATURE) {
        UINT32 offset = dosHeader->e_lfanew;
        const UINT32 pePrefix = (UINT32)(sizeof(EFI_IMAGE_PE_HEADER) + sizeof(EFI_IMAGE_FILE_HEADER) + sizeof(UINT16));
        if (offset > fileSize || fileSize - offset < pePrefix)
            return U_UNKNOWN_IMAGE_TYPE;
        const EFI_IMAGE_PE_HEADER* peHeader = (const EFI_IMAGE_PE_HEADER*)(file.constData() + offset);
        if (peHeader->Signature != EFI_IMAGE_PE_SIGNATURE)
            return U_UNKNOWN_IMAGE_TYPE;
        offset += (UINT32)(sizeof(EFI_IMAGE_PE_HEADER) + sizeof(EFI_IMAGE_FILE_HEADER));
        UINT16 magic = readUnaligned((const UINT16*)(file.constData() + offset));
        if (magic == EFI_IMAGE_PE_OPTIONAL_HDR32_MAGIC) {
            if (fileSize - offset < sizeof(EFI_IMAGE_OPTIONAL_HEADER32))
                return U_UNKNOWN_PE_OPTIONAL_HEADER_TYPE;
            const EFI_IMAGE_OPTIONAL_HEADER32* opt = (const EFI_IMAGE_OPTIONAL_HEADER32*)(file.constData() + offset);
            entryPoint = opt->ImageBase + opt->AddressOfEntryPoint;
            return U_SUCCESS;
        }
        if (magic == EFI_IMAGE_PE_OPTIONAL_HDR64_MAGIC) {
            if (fileSize - offset < sizeof(EFI_IMAGE_OPTIONAL_HEADER64))
                return U_UNKNOWN_PE_OPTIONAL_HEADER_TYPE;
            const EFI_IMAGE_OPTIONAL_HEADER64* opt = (const EFI_IMAGE_OPTIONAL_HEADER64*)(file.constData() + offset);
            entryPoint = (UINT32)(opt->ImageBase + opt->AddressOfEntryPoint);
            return U_SUCCESS;
        }
        return U_UNKNOWN_PE_OPTIONAL_HEADER_TYPE;
    }
    if (dosHeader->e_magic == EFI_IMAGE_TE_SIGNATURE) {
        if (fileSize < sizeof(EFI_IMAGE_TE_HEADER))
            return U_INVALID_FILE;
        const EFI_IMAGE_TE_HEADER* teHeader = (const EFI_IMAGE_TE_HEADER*)file.constData();
        if (teHeader->StrippedSize < sizeof(EFI_IMAGE_TE_HEADER))
            return U_INVALID_FILE;
        UINT32 teFixup = teHeader->StrippedSize - (UINT32)sizeof(EFI_IMAGE_TE_HEADER);
        bool isOriginalBase = false;
        if (sectionIndex.isValid() && !model->hasEmptyParsingData(sectionIndex)
            && (size_t)model->parsingData(sectionIndex).size() >= sizeof(TE_IMAGE_SECTION_PARSING_DATA)) {
            const TE_IMAGE_SECTION_PARSING_DATA* pdata = (const TE_IMAGE_SECTION_PARSING_DATA*)model->parsingData(sectionIndex).constData();
            isOriginalBase = (pdata->imageBaseType == EFI_IMAGE_TE_BASE_ORIGINAL);
        }
        // In EDK2 adjusted TE images, ImageBase == flashBase - teFixup, so physical EP == ImageBase + AddressOfEntryPoint.
        // In non-adjusted (original) TE images, ImageBase == flashBase, so physical EP == ImageBase + AddressOfEntryPoint - teFixup.
        entryPoint = isOriginalBase
            ? ((UINT32)teHeader->ImageBase + teHeader->AddressOfEntryPoint - teFixup)
            : ((UINT32)teHeader->ImageBase + teHeader->AddressOfEntryPoint);
        return U_SUCCESS;
    }

    return U_UNKNOWN_IMAGE_TYPE;
}

USTATUS FfsBuilder::rebase(UByteArray & executable, const UINT32 base, const UModelIndex & index)
{
    const UINT32 fileSize = (UINT32)executable.size();
    if (fileSize < sizeof(EFI_IMAGE_DOS_HEADER))
        return U_INVALID_FILE;

    UByteArray file = executable;
    UINT64 delta = 0;
    UINT32 relocOffset = 0;
    UINT32 relocSize = 0;
    UINT32 teFixup = 0;

    EFI_IMAGE_DOS_HEADER* dosHeader = (EFI_IMAGE_DOS_HEADER*)file.data();
    if (dosHeader->e_magic == EFI_IMAGE_DOS_SIGNATURE) {
        UINT32 offset = dosHeader->e_lfanew;
        const UINT32 pePrefix = (UINT32)(sizeof(EFI_IMAGE_PE_HEADER) + sizeof(EFI_IMAGE_FILE_HEADER) + sizeof(UINT16));
        if (offset > fileSize || fileSize - offset < pePrefix)
            return U_UNKNOWN_IMAGE_TYPE;
        EFI_IMAGE_PE_HEADER* peHeader = (EFI_IMAGE_PE_HEADER*)(file.data() + offset);
        if (peHeader->Signature != EFI_IMAGE_PE_SIGNATURE)
            return U_UNKNOWN_IMAGE_TYPE;
        offset += (UINT32)(sizeof(EFI_IMAGE_PE_HEADER) + sizeof(EFI_IMAGE_FILE_HEADER));
        UINT16 magic = readUnaligned((const UINT16*)(file.constData() + offset));
        if (magic == EFI_IMAGE_PE_OPTIONAL_HDR32_MAGIC) {
            if (fileSize - offset < sizeof(EFI_IMAGE_OPTIONAL_HEADER32))
                return U_UNKNOWN_PE_OPTIONAL_HEADER_TYPE;
            EFI_IMAGE_OPTIONAL_HEADER32* opt = (EFI_IMAGE_OPTIONAL_HEADER32*)(file.data() + offset);
            delta = (UINT64)base - (UINT64)opt->ImageBase;
            if (delta == 0)
                return U_SUCCESS;
            relocOffset = opt->DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress;
            relocSize = opt->DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC].Size;
            opt->ImageBase = base;
        }
        else if (magic == EFI_IMAGE_PE_OPTIONAL_HDR64_MAGIC) {
            if (fileSize - offset < sizeof(EFI_IMAGE_OPTIONAL_HEADER64))
                return U_UNKNOWN_PE_OPTIONAL_HEADER_TYPE;
            EFI_IMAGE_OPTIONAL_HEADER64* opt = (EFI_IMAGE_OPTIONAL_HEADER64*)(file.data() + offset);
            delta = (UINT64)base - opt->ImageBase;
            if (delta == 0)
                return U_SUCCESS;
            relocOffset = opt->DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress;
            relocSize = opt->DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC].Size;
            opt->ImageBase = (UINT64)base;
        }
        else {
            return U_UNKNOWN_PE_OPTIONAL_HEADER_TYPE;
        }
    }
    else if (dosHeader->e_magic == EFI_IMAGE_TE_SIGNATURE) {
        if (fileSize < sizeof(EFI_IMAGE_TE_HEADER))
            return U_INVALID_FILE;
        EFI_IMAGE_TE_HEADER* teHeader = (EFI_IMAGE_TE_HEADER*)file.data();
        if (teHeader->StrippedSize < sizeof(EFI_IMAGE_TE_HEADER))
            return U_INVALID_FILE;
        teFixup = teHeader->StrippedSize - (UINT32)sizeof(EFI_IMAGE_TE_HEADER);

        // Per FfsParser::checkTeImageBase:
        // - EFI_IMAGE_TE_BASE_ADJUSTED (standard EDK2): teHeader->ImageBase == flashBase - teFixup
        // - EFI_IMAGE_TE_BASE_ORIGINAL: teHeader->ImageBase == flashBase
        UINT32 targetImageBase = base - teFixup;
        bool knownBaseType = false;
        if (index.isValid() && !model->hasEmptyParsingData(index)
            && (size_t)model->parsingData(index).size() >= sizeof(TE_IMAGE_SECTION_PARSING_DATA)) {
            const TE_IMAGE_SECTION_PARSING_DATA* pdata = (const TE_IMAGE_SECTION_PARSING_DATA*)model->parsingData(index).constData();
            if (pdata->imageBaseType == EFI_IMAGE_TE_BASE_ADJUSTED) {
                targetImageBase = base - teFixup;
                knownBaseType = true;
            }
            else if (pdata->imageBaseType == EFI_IMAGE_TE_BASE_ORIGINAL) {
                targetImageBase = base;
                knownBaseType = true;
            }
        }
        delta = (UINT64)targetImageBase - teHeader->ImageBase;
        if (delta == 0)
            return U_SUCCESS;
        relocOffset = teHeader->DataDirectory[EFI_IMAGE_TE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress;
        relocSize = teHeader->DataDirectory[EFI_IMAGE_TE_DIRECTORY_ENTRY_BASERELOC].Size;
        teHeader->ImageBase = (UINT64)targetImageBase;
        if (!knownBaseType) {
            msg(UString("rebase: TE image base convention unknown, rebased TE image should be verified"), index);
        }
    }
    else {
        return U_UNKNOWN_IMAGE_TYPE;
    }

    if (relocOffset == 0 || relocSize == 0) {
        executable = file;
        return U_SUCCESS;
    }

    if (relocOffset < teFixup || (UINT64)(relocOffset - teFixup) + (UINT64)relocSize > (UINT64)fileSize)
        return U_BAD_RELOCATION_ENTRY;

    UINT32 blockOff = relocOffset - teFixup;
    const UINT32 blockEnd = blockOff + relocSize;

    while (blockOff <= blockEnd && blockEnd - blockOff >= sizeof(EFI_IMAGE_BASE_RELOCATION)) {
        EFI_IMAGE_BASE_RELOCATION block = readUnaligned((const EFI_IMAGE_BASE_RELOCATION*)(file.constData() + blockOff));
        if (block.SizeOfBlock < sizeof(EFI_IMAGE_BASE_RELOCATION) || block.SizeOfBlock > blockEnd - blockOff)
            return U_BAD_RELOCATION_ENTRY;

        const UINT32 entryCount = (block.SizeOfBlock - (UINT32)sizeof(EFI_IMAGE_BASE_RELOCATION)) / (UINT32)sizeof(UINT16);
        const UINT16* entries = (const UINT16*)(file.constData() + blockOff + sizeof(EFI_IMAGE_BASE_RELOCATION));

        for (UINT32 i = 0; i < entryCount; i++) {
            UINT16 entry = readUnaligned(entries + i);
            UINT8 relocType = (UINT8)(entry >> 12);
            if (relocType == EFI_IMAGE_REL_BASED_ABSOLUTE)
                continue;

            UINT64 rva64 = (UINT64)block.VirtualAddress + (UINT64)(entry & 0x0FFFU);
            if (rva64 < (UINT64)teFixup)
                return U_BAD_RELOCATION_ENTRY;
            UINT64 loc64 = rva64 - (UINT64)teFixup;
            if (loc64 > (UINT64)fileSize)
                return U_BAD_RELOCATION_ENTRY;
            UINT32 loc = (UINT32)loc64;

            switch (relocType) {
                case EFI_IMAGE_REL_BASED_HIGH: {
                    if (fileSize - loc < sizeof(UINT16))
                        return U_BAD_RELOCATION_ENTRY;
                    UINT16 val = readUnaligned((const UINT16*)(file.constData() + loc));
                    val = (UINT16)(val + (UINT16)(((UINT32)delta) >> 16));
                    std::memcpy(file.data() + loc, &val, sizeof(val));
                    break;
                }
                case EFI_IMAGE_REL_BASED_LOW: {
                    if (fileSize - loc < sizeof(UINT16))
                        return U_BAD_RELOCATION_ENTRY;
                    UINT16 val = readUnaligned((const UINT16*)(file.constData() + loc));
                    val = (UINT16)(val + (UINT16)delta);
                    std::memcpy(file.data() + loc, &val, sizeof(val));
                    break;
                }
                case EFI_IMAGE_REL_BASED_HIGHLOW: {
                    if (fileSize - loc < sizeof(UINT32))
                        return U_BAD_RELOCATION_ENTRY;
                    UINT32 val = readUnaligned((const UINT32*)(file.constData() + loc));
                    val = (UINT32)(val + (UINT32)delta);
                    std::memcpy(file.data() + loc, &val, sizeof(val));
                    break;
                }
                case EFI_IMAGE_REL_BASED_DIR64: {
                    if (fileSize - loc < sizeof(UINT64))
                        return U_BAD_RELOCATION_ENTRY;
                    UINT64 val = readUnaligned((const UINT64*)(file.constData() + loc));
                    val = val + delta;
                    std::memcpy(file.data() + loc, &val, sizeof(val));
                    break;
                }
                default:
                    return U_UNKNOWN_RELOCATION_TYPE;
            }
        }

        blockOff += block.SizeOfBlock;
    }

    executable = file;
    return U_SUCCESS;
}



