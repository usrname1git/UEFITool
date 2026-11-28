/* fssbuilder.h

Copyright (c) 2016, Nikolaj Schlej. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef FFSBUILDER_H
#define FFSBUILDER_H

#include <vector>

#include "basetypes.h"
#include "ubytearray.h"
#include "ustring.h"
#include "treemodel.h"

class FfsBuilder
{
public:
    FfsBuilder(const TreeModel * treeModel)
        : model(treeModel), oldPeiCoreEntryPoint(0), newPeiCoreEntryPoint(0), autoSyncFitMicrocodes(true) {}
    ~FfsBuilder() {}

    void setAutoSyncFitMicrocodes(bool enabled) { autoSyncFitMicrocodes = enabled; }
    bool getAutoSyncFitMicrocodes() const { return autoSyncFitMicrocodes; }

    std::vector<std::pair<UString, UModelIndex> > getMessages() const { return messagesVector; }
    void clearMessages() { messagesVector.clear(); }

    USTATUS build(const UModelIndex & root, UByteArray & image);

private:
    const TreeModel* model;
    UINT32 oldPeiCoreEntryPoint;
    UINT32 newPeiCoreEntryPoint;
    bool autoSyncFitMicrocodes;
    std::vector<std::pair<UString, UModelIndex> > messagesVector;
    void msg(const UString & message, const UModelIndex &index = UModelIndex()) {
        messagesVector.push_back(std::pair<UString, UModelIndex>(message, index));
    }

    USTATUS buildCapsule(const UModelIndex & index, UByteArray & capsule);
    USTATUS buildIntelImage(const UModelIndex & index, UByteArray & intelImage);
    USTATUS buildRawArea(const UModelIndex & index, UByteArray & rawArea, bool includeHeader = true, bool enforceExactSize = true);
    USTATUS buildPadding(const UModelIndex & index, UByteArray & padding);
    USTATUS buildVolume(const UModelIndex & index, UByteArray & volume);
    USTATUS buildNvramVolume(const UModelIndex & index, UByteArray & volume);
    USTATUS buildNvramStore(const UModelIndex & index, UByteArray & store);
    USTATUS buildNonUefiData(const UModelIndex & index, UByteArray & data);
    USTATUS buildFreeSpace(const UModelIndex & index, UByteArray & freeSpace);
    USTATUS buildPadFile(const UByteArray & guid, const UINT32 size, const UINT8 ffsVersion, const UINT8 revision, const UINT8 erasePolarity, UByteArray & pad);
    USTATUS buildFile(const UModelIndex & index, const UINT8 ffsVersion, const UINT8 revision, const UINT8 erasePolarity, const UINT32 base, UByteArray & file);
    USTATUS buildSection(const UModelIndex & index, const UINT8 ffsVersion, const UINT32 base, UByteArray & section);

    // Utility functions
    USTATUS erase(const UModelIndex & index, UByteArray & erased);
    USTATUS growVolume(UByteArray & header, const UINT32 size, UINT32 & newSize);
    USTATUS getBase(const UByteArray & file, const UModelIndex & sectionIndex, UINT32 & base);
    USTATUS getEntryPoint(const UByteArray & file, const UModelIndex & sectionIndex, UINT32 & entryPoint);
    USTATUS rebase(UByteArray & executable, const UINT32 base, const UModelIndex & index);
};

#endif // FFSBUILDER_H
