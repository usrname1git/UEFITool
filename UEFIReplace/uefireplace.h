/* uefireplace.h

Copyright (c) 2017, mxxxc. All rights reserved.
Copyright (c) 2026, UEFITool contributors. All rights reserved.
This program and the accompanying materials
are licensed and made available under the terms and conditions of the BSD License
which accompanies this distribution.  The full text of the license may be found at
http://opensource.org/licenses/bsd-license.php

THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

*/

#ifndef UEFIREPLACE_H
#define UEFIREPLACE_H

#include "../common/basetypes.h"
#include "../common/ustring.h"
#include "../common/ubytearray.h"
#include "../common/treemodel.h"
#include "../common/ffsparser.h"
#include "../common/ffsops.h"
#include "../common/ffsbuilder.h"

class UEFIReplace
{
public:
    UEFIReplace();
    ~UEFIReplace();

    USTATUS replace(const UString & inPath, const EFI_GUID & guid, const UINT8 sectionType,
                    const UString & contentPath, const UString & outPath,
                    bool replaceAsIs = false, bool replaceOnce = true, bool autoSyncFit = true);

    std::vector<std::pair<UString, UModelIndex> > getBuilderMessages() const {
        return ffsBuilder ? ffsBuilder->getMessages() : std::vector<std::pair<UString, UModelIndex> >();
    }

private:
    TreeModel* model;
    FfsParser* ffsParser;
    FfsOperations* ffsOps;
    FfsBuilder* ffsBuilder;

    USTATUS replaceInFile(const UModelIndex & index, const EFI_GUID & guid, const UINT8 sectionType,
                          const UByteArray & newData, const UINT8 mode, bool replaceOnce);
};

#endif // UEFIREPLACE_H
