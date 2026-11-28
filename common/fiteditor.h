/* fiteditor.h

Copyright (c) 2026, UEFITool contributors. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef FITEDITOR_H
#define FITEDITOR_H

#include <vector>

#include "basetypes.h"
#include "intel_fit.h"
#include "treemodel.h"
#include "ubytearray.h"
#include "ustring.h"

class FfsOperations;

class FitEditor
{
public:
    static USTATUS computeMaxEntries(const TreeModel* model,
                                     const UModelIndex& fitIndex,
                                     UINT32 fitOffset,
                                     UINT32 oldEntryCount,
                                     UINT32& maxEntries,
                                     UINT8& emptyByte);

    static USTATUS serializeFitTable(std::vector<INTEL_FIT_ENTRY> entries,
                                     UByteArray& outBytes,
                                     UString& errorMsg);

    static std::vector<UINT64> collectMicrocodeAddresses(const TreeModel* model,
                                                         UINT64 addressDiff);

    static USTATUS regenerateMicrocodeEntries(const std::vector<INTEL_FIT_ENTRY>& existingEntries,
                                              const std::vector<UINT64>& microcodeAddresses,
                                              std::vector<INTEL_FIT_ENTRY>& outEntries,
                                              bool& changed);

    static USTATUS applyEntriesToModel(TreeModel* model,
                                       FfsOperations* ops,
                                       const UModelIndex& fitIndex,
                                       UINT32 fitOffset,
                                       UINT32 oldEntryCount,
                                       const std::vector<INTEL_FIT_ENTRY>& newEntries,
                                       UModelIndex& updatedFitIndex,
                                       std::vector<std::pair<UString, UModelIndex> >& messages);

    static USTATUS syncMicrocodeEntriesInImage(UByteArray& image,
                                               bool forceSync,
                                               bool& changed,
                                               std::vector<std::pair<UString, UModelIndex> >& messages);
};

#endif // FITEDITOR_H
