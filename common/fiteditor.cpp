/* fiteditor.cpp

Copyright (c) 2026, UEFITool contributors. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#include "fiteditor.h"

#include "ffsbuilder.h"
#include "ffsops.h"
#include "ffsparser.h"
#include "parsingdata.h"
#include "utility.h"

#include <algorithm>
#include <cstring>

static void collectMicrocodesRecursive(const TreeModel* model,
                                       const UModelIndex& index,
                                       UINT64 addressDiff,
                                       std::vector<UINT64>& addresses)
{
    if (!index.isValid())
        return;

    if (model->action(index) == Actions::Remove)
        return;

    // FIT microcodes must be uncompressed and directly addressable in CPU-mapped BIOS flash
    if (model->compressed(index))
        return;

    if (model->type(index) == Types::Region) {
        const UINT8 st = model->subtype(index);
        if (st != Subtypes::BiosRegion && st != Subtypes::MicrocodeRegion && st != Subtypes::Bios2Region)
            return;
    }

    if (model->type(index) == Types::IntelMicrocode) {
        UINT64 physAddr = (UINT64)model->base(index) + addressDiff;
        // Intel x86 CPU maps top 16 MiB of SPI flash at 0xFF000000..0xFFFFFFFF
        if (physAddr >= 0xFF000000ULL && physAddr < 0x100000000ULL && (physAddr & 0xFULL) == 0) {
            addresses.push_back(physAddr);
        }
        return;
    }

    for (int i = 0; i < model->rowCount(index); i++) {
        collectMicrocodesRecursive(model, index.model()->index(i, 0, index), addressDiff, addresses);
    }
}

static UINT8 detectFitEmptyByte(const TreeModel* model,
                                const UModelIndex& fitIndex,
                                const UByteArray& fitBody,
                                UINT32 fitEndOffset)
{
    // Prefer the byte immediately following the FIT table if it is 0xFF or 0x00
    if (fitEndOffset < (UINT32)fitBody.size()) {
        UINT8 nextByte = (UINT8)fitBody.at(fitEndOffset);
        if (nextByte == 0xFF || nextByte == 0x00)
            return nextByte;
    }

    UModelIndex vol = model->findParentOfType(fitIndex, Types::Volume);
    if (vol.isValid() && !model->hasEmptyParsingData(vol)
        && (size_t)model->parsingData(vol).size() >= sizeof(VOLUME_PARSING_DATA)) {
        const VOLUME_PARSING_DATA* pdata = (const VOLUME_PARSING_DATA*)model->parsingData(vol).constData();
        return pdata->emptyByte;
    }

    return 0xFF;
}

static bool isFormattedEmptyFitSlot(const UByteArray& slot)
{
    if (slot.size() != (int)sizeof(INTEL_FIT_ENTRY))
        return false;
    const INTEL_FIT_ENTRY* e = (const INTEL_FIT_ENTRY*)slot.constData();
    return e->Type == INTEL_FIT_TYPE_EMPTY
        && e->Size == 0
        && e->Reserved == 0
        && e->ChecksumValid == 0
        && (e->Version == 0x0100 || e->Version == 0xFFFF)
        && (e->Address == 0ULL || e->Address == 0xFFFFFFFFFFFFFFFFULL);
}

USTATUS FitEditor::computeMaxEntries(const TreeModel* model,
                                     const UModelIndex& fitIndex,
                                     UINT32 fitOffset,
                                     UINT32 oldEntryCount,
                                     UINT32& maxEntries,
                                     UINT8& emptyByte)
{
    maxEntries = 0;
    emptyByte = 0xFF;

    if (!model || !fitIndex.isValid() || oldEntryCount == 0)
        return U_INVALID_PARAMETER;

    UByteArray body = model->body(fitIndex);
    const UINT64 bodySize64 = (UINT64)body.size();
    const UINT64 oldByteSize64 = (UINT64)oldEntryCount * (UINT64)sizeof(INTEL_FIT_ENTRY);
    if ((UINT64)fitOffset > bodySize64 || oldByteSize64 > bodySize64 - (UINT64)fitOffset)
        return U_INVALID_FIT;

    UINT32 endOff = (UINT32)((UINT64)fitOffset + oldByteSize64);
    emptyByte = detectFitEmptyByte(model, fitIndex, body, endOff);

    UINT32 extraSlots = 0;
    while (endOff <= (UINT32)body.size() && (UINT32)body.size() - endOff >= sizeof(INTEL_FIT_ENTRY)) {
        UByteArray slot = body.mid(endOff, sizeof(INTEL_FIT_ENTRY));
        if (isUniformByte(slot, emptyByte) || isFormattedEmptyFitSlot(slot)) {
            extraSlots++;
            endOff += sizeof(INTEL_FIT_ENTRY);
        }
        else {
            break;
        }
    }

    maxEntries = oldEntryCount + extraSlots;
    return U_SUCCESS;
}

USTATUS FitEditor::serializeFitTable(std::vector<INTEL_FIT_ENTRY> entries,
                                     UByteArray& outBytes,
                                     UString& errorMsg)
{
    outBytes.clear();
    errorMsg.clear();

    if (entries.empty()) {
        errorMsg = UString("FIT table must contain a header entry");
        return U_INVALID_FIT;
    }

    if (entries[0].Type != INTEL_FIT_TYPE_HEADER || entries[0].Address != INTEL_FIT_SIGNATURE) {
        errorMsg = UString("Entry 0 must be a valid _FIT_ header entry");
        return U_INVALID_FIT;
    }

    if (entries.size() > 0xFFFFFFU) {
        errorMsg = UString("FIT entry count exceeds 24-bit header limit");
        return U_INVALID_FIT;
    }

    for (size_t i = 1; i < entries.size(); i++) {
        if (entries[i].Type == INTEL_FIT_TYPE_HEADER) {
            errorMsg = UString("Duplicate FIT header entry is not allowed");
            return U_INVALID_FIT;
        }
        if ((entries[i].Type == INTEL_FIT_TYPE_MICROCODE || entries[i].Type == INTEL_FIT_TYPE_STARTUP_AC_MODULE)
            && (entries[i].Address & 0xFULL) != 0) {
            errorMsg = usprintf("FIT entry #%u (type %02Xh) address %016" PRIX64 "h is not 16-byte aligned",
                                (UINT32)i, (UINT32)entries[i].Type, entries[i].Address);
            return U_INVALID_FIT;
        }
    }

    // Per Intel FIT spec r1.4, entries after header must be in ascending order of Type
    std::stable_sort(entries.begin() + 1, entries.end(),
                     [](const INTEL_FIT_ENTRY& a, const INTEL_FIT_ENTRY& b) {
                         return a.Type < b.Type;
                     });

    entries[0].Size = (UINT32)entries.size();
    entries[0].Reserved = 0;
    entries[0].Checksum = 0;

    const UINT32 totalBytes = (UINT32)(entries.size() * sizeof(INTEL_FIT_ENTRY));
    outBytes = UByteArray(totalBytes, '\x00');
    std::memcpy(outBytes.data(), entries.data(), totalBytes);

    if (entries[0].ChecksumValid) {
        UINT8 csum = calculateChecksum8((const UINT8*)outBytes.constData(), totalBytes);
        INTEL_FIT_ENTRY* hdr = (INTEL_FIT_ENTRY*)outBytes.data();
        hdr->Checksum = csum;
    }

    return U_SUCCESS;
}

std::vector<UINT64> FitEditor::collectMicrocodeAddresses(const TreeModel* model, UINT64 addressDiff)
{
    std::vector<UINT64> addresses;
    if (!model || addressDiff > 0xFFFFFFFFULL)
        return addresses;

    collectMicrocodesRecursive(model, model->index(0, 0), addressDiff, addresses);
    return addresses;
}

USTATUS FitEditor::regenerateMicrocodeEntries(const std::vector<INTEL_FIT_ENTRY>& existingEntries,
                                              const std::vector<UINT64>& microcodeAddresses,
                                              std::vector<INTEL_FIT_ENTRY>& outEntries,
                                              bool& changed)
{
    outEntries.clear();
    changed = false;

    if (existingEntries.empty()
        || existingEntries[0].Type != INTEL_FIT_TYPE_HEADER
        || existingEntries[0].Address != INTEL_FIT_SIGNATURE) {
        return U_INVALID_FIT;
    }

    std::vector<UINT64> existingUcodeAddrs;
    for (size_t i = 1; i < existingEntries.size(); i++) {
        if (existingEntries[i].Type == INTEL_FIT_TYPE_MICROCODE)
            existingUcodeAddrs.push_back(existingEntries[i].Address);
    }

    if (existingUcodeAddrs == microcodeAddresses) {
        outEntries = existingEntries;
        changed = false;
        return U_SUCCESS;
    }

    outEntries.push_back(existingEntries[0]);

    for (size_t i = 0; i < microcodeAddresses.size(); i++) {
        INTEL_FIT_ENTRY e = {};
        e.Address = microcodeAddresses[i];
        e.Size = 0;
        e.Reserved = 0;
        e.Version = 0x0100;
        e.Type = INTEL_FIT_TYPE_MICROCODE;
        e.ChecksumValid = 0;
        e.Checksum = 0;
        outEntries.push_back(e);
    }

    for (size_t i = 1; i < existingEntries.size(); i++) {
        if (existingEntries[i].Type != INTEL_FIT_TYPE_MICROCODE)
            outEntries.push_back(existingEntries[i]);
    }

    std::stable_sort(outEntries.begin() + 1, outEntries.end(),
                     [](const INTEL_FIT_ENTRY& a, const INTEL_FIT_ENTRY& b) {
                         return a.Type < b.Type;
                     });

    outEntries[0].Size = (UINT32)outEntries.size();
    changed = true;
    return U_SUCCESS;
}

USTATUS FitEditor::applyEntriesToModel(TreeModel* model,
                                       FfsOperations* ops,
                                       const UModelIndex& fitIndex,
                                       UINT32 fitOffset,
                                       UINT32 oldEntryCount,
                                       const std::vector<INTEL_FIT_ENTRY>& newEntries,
                                       UModelIndex& updatedFitIndex,
                                       std::vector<std::pair<UString, UModelIndex> >& messages)
{
    updatedFitIndex = UModelIndex();
    if (!model || !ops || !fitIndex.isValid())
        return U_INVALID_PARAMETER;

    // Resolve live row index in case earlier siblings were inserted/replaced
    UModelIndex liveFitIndex = model->updatedIndex(&fitIndex);
    if (!liveFitIndex.isValid() || model->action(liveFitIndex) == Actions::Remove) {
        messages.push_back(std::make_pair(UString("fitEditor: FIT container node is no longer active in tree"), fitIndex));
        return U_INVALID_FIT;
    }

    UINT32 maxEntries = 0;
    UINT8 emptyByte = 0xFF;
    USTATUS res = computeMaxEntries(model, liveFitIndex, fitOffset, oldEntryCount, maxEntries, emptyByte);
    if (res) {
        messages.push_back(std::make_pair(UString("fitEditor: failed to determine FIT capacity"), liveFitIndex));
        return res;
    }

    if ((UINT32)newEntries.size() > maxEntries) {
        messages.push_back(std::make_pair(
            usprintf("fitEditor: FIT table requires %u entries (%Xh bytes), but only %u slot(s) are available without moving _FIT_",
                     (UINT32)newEntries.size(), (UINT32)(newEntries.size() * sizeof(INTEL_FIT_ENTRY)), maxEntries),
            liveFitIndex));
        return U_INVALID_FIT;
    }

    UByteArray serialized;
    UString errMsg;
    res = serializeFitTable(newEntries, serialized, errMsg);
    if (res) {
        messages.push_back(std::make_pair(UString("fitEditor: ") + errMsg, liveFitIndex));
        return res;
    }

    UByteArray newBody = model->body(liveFitIndex);
    const UINT32 oldByteSize = oldEntryCount * (UINT32)sizeof(INTEL_FIT_ENTRY);
    const UINT32 newByteSize = (UINT32)serialized.size();

    // Write serialized FIT bytes in place, clearing any freed trailing slots with emptyByte
    std::memcpy(newBody.data() + fitOffset, serialized.constData(), newByteSize);
    if (newByteSize < oldByteSize) {
        std::memset(newBody.data() + fitOffset + newByteSize, emptyByte, oldByteSize - newByteSize);
    }

    const UINT8 fitNodeType = model->type(liveFitIndex);
    const UINT8 replaceMode = (fitNodeType == Types::Padding) ? REPLACE_MODE_AS_IS : REPLACE_MODE_BODY;
    res = ops->replace(liveFitIndex, newBody, replaceMode);
    if (res) {
        messages.push_back(std::make_pair(UString("fitEditor: failed to apply FIT update: ") + errorCodeToUString(res), liveFitIndex));
        return res;
    }

    // Re-query live row of liveFitIndex and pick the newly created replacement immediately after it
    UModelIndex refreshedOld = model->updatedIndex(&liveFitIndex);
    UModelIndex parent = refreshedOld.parent();
    if (refreshedOld.isValid() && parent.isValid() && refreshedOld.row() + 1 < model->rowCount(parent)) {
        updatedFitIndex = parent.model()->index(refreshedOld.row() + 1, 0, parent);
        model->setFixed(updatedFitIndex, true);
    }

    return U_SUCCESS;
}

USTATUS FitEditor::syncMicrocodeEntriesInImage(UByteArray& image,
                                               bool forceSync,
                                               bool& changed,
                                               std::vector<std::pair<UString, UModelIndex> >& messages)
{
    changed = false;

    TreeModel tmpModel;
    FfsParser tmpParser(&tmpModel);
    USTATUS res = tmpParser.parse(image);
    if (res)
        return res;

    UModelIndex fitIndex = tmpParser.getFitIndex();
    if (!fitIndex.isValid())
        return U_SUCCESS;

    std::vector<INTEL_FIT_ENTRY> existingEntries = tmpParser.getFitEntries();
    if (existingEntries.empty())
        return U_SUCCESS;

    bool hadMicrocodeEntries = false;
    for (size_t i = 1; i < existingEntries.size(); i++) {
        if (existingEntries[i].Type == INTEL_FIT_TYPE_MICROCODE) {
            hadMicrocodeEntries = true;
            break;
        }
    }

    if (!forceSync && !hadMicrocodeEntries)
        return U_SUCCESS;

    std::vector<UINT64> ucodeAddrs = collectMicrocodeAddresses(&tmpModel, tmpParser.getAddressDiff());
    if (ucodeAddrs.empty() && !forceSync)
        return U_SUCCESS;

    std::vector<INTEL_FIT_ENTRY> updatedEntries;
    bool diff = false;
    res = regenerateMicrocodeEntries(existingEntries, ucodeAddrs, updatedEntries, diff);
    if (res)
        return res;

    if (!diff)
        return U_SUCCESS;

    if (tmpParser.hasBootGuard()) {
        messages.push_back(std::make_pair(
            UString("fitEditor: Boot Guard components detected in FIT; verify platform Boot Guard policy before flashing"),
            UModelIndex()));
    }

    FfsOperations tmpOps(&tmpModel);
    UModelIndex updatedFitIndex;
    res = applyEntriesToModel(&tmpModel, &tmpOps, fitIndex, tmpParser.getFitOffset(),
                              (UINT32)existingEntries.size(), updatedEntries, updatedFitIndex, messages);
    if (res)
        return res;

    FfsBuilder tmpBuilder(&tmpModel);
    tmpBuilder.setAutoSyncFitMicrocodes(false);
    UByteArray rebuilt;
    res = tmpBuilder.build(tmpModel.index(0, 0), rebuilt);
    if (res) {
        auto bmsgs = tmpBuilder.getMessages();
        for (size_t i = 0; i < bmsgs.size(); i++)
            messages.push_back(std::make_pair(bmsgs[i].first, UModelIndex()));
        return res;
    }

    image = rebuilt;
    changed = true;
    messages.push_back(std::make_pair(
        usprintf("fitEditor: regenerated FIT table (%u microcode entries, %u total entries)",
                 (UINT32)ucodeAddrs.size(), (UINT32)updatedEntries.size()),
        UModelIndex()));
    return U_SUCCESS;
}
