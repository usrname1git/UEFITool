/* uefipatch.h

Copyright (c) 2018, LongSoft. All rights reserved.
Copyright (c) 2026, UEFITool contributors. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef UEFIPATCH_H
#define UEFIPATCH_H

#include <string>
#include <vector>

#include "../common/basetypes.h"
#include "../common/ustring.h"
#include "../common/ubytearray.h"
#include "../common/treemodel.h"
#include "../common/ffsparser.h"
#include "../common/ffsops.h"
#include "../common/ffsbuilder.h"

class UEFIPatch
{
public:
    UEFIPatch();
    ~UEFIPatch();

    USTATUS patchFromFile(const UString & inPath, const UString & patchesPath, const UString & outPath, bool autoSyncFit = true);
    USTATUS patchFromArg(const UString & inPath, const UString & patchLine, const UString & outPath, bool autoSyncFit = true);

    std::vector<std::pair<UString, UModelIndex> > getBuilderMessages() const {
        return ffsBuilder ? ffsBuilder->getMessages() : std::vector<std::pair<UString, UModelIndex> >();
    }

private:
    TreeModel* model;
    FfsParser* ffsParser;
    FfsOperations* ffsOps;
    FfsBuilder* ffsBuilder;

    USTATUS applyLinesAndSave(const UString & inPath, const std::vector<std::string> & lines, const UString & outPath, bool autoSyncFit);
    USTATUS parsePatchLine(const std::string & rawLine, EFI_GUID & guid, UINT8 & sectionType, std::vector<PatchData> & patches);
    USTATUS patchFile(const UModelIndex & index, const EFI_GUID & fileGuid, const UINT8 sectionType, const std::vector<PatchData> & patches);
};

#endif // UEFIPATCH_H
