#include "../UEFITool/uefitool.h"
#include "../common/ffs.h"
#include "../common/intel_fit.h"
#include "../common/intel_microcode.h"
#include "../common/utility.h"

#include <QAction>
#include <QApplication>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTreeView>
#include <cstring>
#include <iostream>

static unsigned failures = 0;

static void expect(bool condition, const char* name)
{
    if (!condition) {
        std::cerr << "FAIL: " << name << '\n';
        failures++;
    }
}

static QByteArray makeSimpleVolumeImage(const EFI_GUID& g1, const EFI_GUID& g2)
{
    auto makeSec = [](UINT8 type, const QByteArray& body) {
        QByteArray hdr(sizeof(EFI_COMMON_SECTION_HEADER), '\0');
        EFI_COMMON_SECTION_HEADER* h = (EFI_COMMON_SECTION_HEADER*)hdr.data();
        uint32ToUint24((UINT32)(hdr.size() + body.size()), h->Size);
        h->Type = type;
        return hdr + body;
    };
    auto makeFile = [](const EFI_GUID& guid, const QByteArray& body) {
        QByteArray hdr(sizeof(EFI_FFS_FILE_HEADER), '\0');
        EFI_FFS_FILE_HEADER* fh = (EFI_FFS_FILE_HEADER*)hdr.data();
        fh->Name = guid;
        fh->Type = EFI_FV_FILETYPE_FREEFORM;
        fh->Attributes = FFS_ATTRIB_CHECKSUM;
        uint32ToUint24((UINT32)(hdr.size() + body.size()), fh->Size);
        fh->State = (UINT8)~(EFI_FILE_HEADER_CONSTRUCTION | EFI_FILE_HEADER_VALID | EFI_FILE_DATA_VALID);
        fh->IntegrityCheck.Checksum.Header = (UINT8)(0x100U - (calculateSum8((const UINT8*)hdr.constData(), (UINT32)hdr.size()) - fh->State));
        fh->IntegrityCheck.Checksum.File = calculateChecksum8((const UINT8*)body.constData(), (UINT32)body.size());
        return hdr + body;
    };

    QByteArray f1 = makeFile(g1, makeSec(EFI_SECTION_RAW, QByteArray("KEEP_THIS_FILE")));
    QByteArray f2 = makeFile(g2, makeSec(EFI_SECTION_RAW, QByteArray("DELETE_ME_FILE")));
    QByteArray files = f1;
    while (files.size() % 8 != 0) files.append('\xFF');
    files.append(f2);

    const UINT32 totalSize = 0x2000;
    const UINT32 headerLen = sizeof(EFI_FIRMWARE_VOLUME_HEADER) + 2 * sizeof(EFI_FV_BLOCK_MAP_ENTRY);
    QByteArray vol(totalSize, '\xFF');
    EFI_FIRMWARE_VOLUME_HEADER* vh = (EFI_FIRMWARE_VOLUME_HEADER*)vol.data();
    std::memset(vh, 0, sizeof(EFI_FIRMWARE_VOLUME_HEADER));
    std::memcpy(&vh->FileSystemGuid, EFI_FIRMWARE_FILE_SYSTEM2_GUID.constData(), sizeof(EFI_GUID));
    vh->FvLength = totalSize;
    vh->Signature = EFI_FV_SIGNATURE;
    vh->Attributes = EFI_FVB2_READ_ENABLED_CAP | EFI_FVB2_READ_STATUS | EFI_FVB2_ERASE_POLARITY | EFI_FVB2_ALIGNMENT_4K;
    vh->HeaderLength = (UINT16)headerLen;
    vh->Revision = 2;
    EFI_FV_BLOCK_MAP_ENTRY* bm = (EFI_FV_BLOCK_MAP_ENTRY*)(vol.data() + sizeof(EFI_FIRMWARE_VOLUME_HEADER));
    bm[0].NumBlocks = 2;
    bm[0].Length = 0x1000;
    bm[1].NumBlocks = 0;
    bm[1].Length = 0;
    vh->Checksum = calculateChecksum16((const UINT16*)vh, vh->HeaderLength);
    std::memcpy(vol.data() + headerLen, files.constData(), (size_t)files.size());
    return vol;
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    app.setOrganizationName("UEFIToolTests");
    app.setApplicationName("EditorUI");

    QTemporaryDir tempDir;
    if (!tempDir.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tempDir.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, tempDir.path());

    EFI_GUID g1 = {0x11223344, 0x5566, 0x7788, {0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01}};
    EFI_GUID g2 = {0x22334455, 0x6677, 0x8899, {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01, 0x02}};

    QString inPath = tempDir.filePath("input.rom");
    QString outPath = tempDir.filePath("output.rom");
    {
        QFile f(inPath);
        if (!f.open(QFile::WriteOnly))
            return 3;
        f.write(makeSimpleVolumeImage(g1, g2));
        f.close();
    }

    UEFITool window;
    window.show();
    app.processEvents();

    window.openImageFile(inPath);
    app.processEvents();

    auto* saveAct = window.findChild<QAction*>("actionSaveImageFile");
    auto* rebuildAct = window.findChild<QAction*>("actionRebuild");
    auto* doNotRebuildAct = window.findChild<QAction*>("actionDoNotRebuild");
    auto* removeAct = window.findChild<QAction*>("actionRemove");
    auto* replaceAct = window.findChild<QAction*>("actionReplace");
    auto* replaceBodyAct = window.findChild<QAction*>("actionReplaceBody");
    auto* insertIntoAct = window.findChild<QAction*>("actionInsertInto");
    auto* insertBeforeAct = window.findChild<QAction*>("actionInsertBefore");
    auto* insertAfterAct = window.findChild<QAction*>("actionInsertAfter");
    auto* tree = window.findChild<QTreeView*>("structureTreeView");

    expect(saveAct && saveAct->isEnabled(), "Save image action enabled after open");
    expect(tree && tree->model(), "structureTreeView has model");
    if (!tree || !tree->model())
        return 1;

    // Select Volume -> Image -> child 0
    QModelIndex imageIdx = tree->model()->index(0, 0);
    QModelIndex volIdx = tree->model()->index(0, 0, imageIdx);
    expect(volIdx.isValid(), "volume node exists");

    tree->selectionModel()->setCurrentIndex(volIdx, QItemSelectionModel::SelectCurrent | QItemSelectionModel::Rows);
    app.processEvents();
    expect(rebuildAct && rebuildAct->isEnabled(), "Rebuild enabled on Volume");
    expect(doNotRebuildAct && doNotRebuildAct->isEnabled(), "DoNotRebuild enabled on Volume");
    expect(insertIntoAct && insertIntoAct->isEnabled(), "InsertInto enabled on FFSv2 Volume");
    expect(replaceAct && replaceAct->isEnabled(), "Replace enabled on Volume");
    expect(replaceBodyAct && replaceBodyAct->isEnabled(), "ReplaceBody enabled on Volume");

    // Select second file (g2) and remove it via real QAction
    QModelIndex f1Idx = tree->model()->index(0, 0, volIdx);
    QModelIndex f2Idx = tree->model()->index(1, 0, volIdx);
    expect(f1Idx.isValid() && f2Idx.isValid(), "both files present in tree");

    tree->selectionModel()->setCurrentIndex(f2Idx, QItemSelectionModel::SelectCurrent | QItemSelectionModel::Rows);
    app.processEvents();
    expect(removeAct && removeAct->isEnabled(), "Remove enabled on File");
    expect(insertBeforeAct && insertBeforeAct->isEnabled(), "InsertBefore enabled on File");
    expect(insertAfterAct && insertAfterAct->isEnabled(), "InsertAfter enabled on File");

    removeAct->trigger();
    app.processEvents();

    // Save reconstructed image through production saveImageFile
    expect(window.saveImageFile(outPath, false) == U_SUCCESS, "saveImageFile succeeds after Remove");

    // Re-open saved file and verify g2 is gone and g1 remains
    window.openImageFile(outPath);
    app.processEvents();

    QModelIndex newImg = tree->model()->index(0, 0);
    QModelIndex newVol = tree->model()->index(0, 0, newImg);
    expect(newVol.isValid(), "re-opened volume is valid");
    // Volume should now have 2 children: f1 + FreeSpace (no f2)
    expect(tree->model()->rowCount(newVol) == 2, "removed file no longer present in saved volume");

    // Verify FIT Editor toolbar and live FIT edit + save + reload in production Qt window
    {
        EFI_GUID gFitFile = {0xB52282EE, 0x9B66, 0x44B9, {0xB1, 0xCF, 0x7E, 0x50, 0x40, 0xF7, 0x87, 0xC1}};
        EFI_GUID gVtf = *(const EFI_GUID*)EFI_FFS_VOLUME_TOP_FILE_GUID.constData();
        EFI_GUID padGuid = *(const EFI_GUID*)EFI_FFS_PAD_FILE_GUID.constData();

        auto makeRawFile = [](const EFI_GUID& guid, UINT8 type, UINT8 attrs, const QByteArray& body) {
            QByteArray hdr(sizeof(EFI_FFS_FILE_HEADER), '\0');
            EFI_FFS_FILE_HEADER* fh = (EFI_FFS_FILE_HEADER*)hdr.data();
            fh->Name = guid;
            fh->Type = type;
            fh->Attributes = attrs;
            uint32ToUint24((UINT32)(hdr.size() + body.size()), fh->Size);
            fh->State = (UINT8)~(EFI_FILE_HEADER_CONSTRUCTION | EFI_FILE_HEADER_VALID | EFI_FILE_DATA_VALID);
            fh->IntegrityCheck.Checksum.Header = (UINT8)(0x100U - (calculateSum8((const UINT8*)hdr.constData(), (UINT32)hdr.size()) - fh->State));
            fh->IntegrityCheck.Checksum.File = (attrs & FFS_ATTRIB_CHECKSUM)
                ? calculateChecksum8((const UINT8*)body.constData(), (UINT32)body.size())
                : FFS_FIXED_CHECKSUM2;
            return hdr + body;
        };

        const UINT32 totalSize = 0x4000;
        const UINT32 volBase = (UINT32)(0x100000000ULL - totalSize);
        const UINT32 headerLen = 0x48;
        const UINT32 fitPhys = volBase + headerLen + sizeof(EFI_FFS_FILE_HEADER);

        std::vector<INTEL_FIT_ENTRY> initFit(2);
        std::memset(initFit.data(), 0, 2 * sizeof(INTEL_FIT_ENTRY));
        initFit[0].Address = INTEL_FIT_SIGNATURE;
        initFit[0].Size = 2;
        initFit[0].Version = 0x0100;
        initFit[0].Type = INTEL_FIT_TYPE_HEADER;
        initFit[0].ChecksumValid = 1;
        initFit[1].Address = 0x007D040100710070ULL;
        initFit[1].Version = 0x0000;
        initFit[1].Type = INTEL_FIT_TYPE_TXT_POLICY;
        QByteArray fitSer;
        UString err;
        expect(FitEditor::serializeFitTable(initFit, fitSer, err) == U_SUCCESS, "UI test serialize FIT");

        QByteArray fitBody(0x80, '\xFF');
        std::memcpy(fitBody.data(), fitSer.constData(), (size_t)fitSer.size());
        QByteArray fitFile = makeRawFile(gFitFile, EFI_FV_FILETYPE_RAW, FFS_ATTRIB_CHECKSUM | FFS_ATTRIB_FIXED, fitBody);

        QByteArray vtfBody(0x60, '\0');
        std::memcpy(vtfBody.data() + vtfBody.size() - INTEL_FIT_POINTER_OFFSET, &fitPhys, sizeof(fitPhys));
        QByteArray vtfFile = makeRawFile(gVtf, EFI_FV_FILETYPE_RAW, 0, vtfBody);

        UINT32 padSize = (totalSize - headerLen - (UINT32)vtfFile.size()) - ALIGN8((UINT32)fitFile.size());
        QByteArray padFile = makeRawFile(padGuid, EFI_FV_FILETYPE_PAD, 0, QByteArray((int)(padSize - sizeof(EFI_FFS_FILE_HEADER)), '\xFF'));

        QByteArray files = fitFile;
        while (files.size() % 8 != 0) files.append('\xFF');
        files.append(padFile);
        while (files.size() % 8 != 0) files.append('\xFF');
        files.append(vtfFile);

        QByteArray vol(totalSize, '\xFF');
        EFI_FIRMWARE_VOLUME_HEADER* vh = (EFI_FIRMWARE_VOLUME_HEADER*)vol.data();
        std::memset(vh, 0, sizeof(EFI_FIRMWARE_VOLUME_HEADER));
        std::memcpy(&vh->FileSystemGuid, EFI_FIRMWARE_FILE_SYSTEM2_GUID.constData(), sizeof(EFI_GUID));
        vh->FvLength = totalSize;
        vh->Signature = EFI_FV_SIGNATURE;
        vh->Attributes = EFI_FVB2_READ_ENABLED_CAP | EFI_FVB2_READ_STATUS | EFI_FVB2_ERASE_POLARITY | EFI_FVB2_ALIGNMENT_4K;
        vh->HeaderLength = (UINT16)headerLen;
        vh->Revision = 2;
        EFI_FV_BLOCK_MAP_ENTRY* bm = (EFI_FV_BLOCK_MAP_ENTRY*)(vol.data() + sizeof(EFI_FIRMWARE_VOLUME_HEADER));
        bm[0].NumBlocks = 4;
        bm[0].Length = 0x1000;
        bm[1].NumBlocks = 0;
        bm[1].Length = 0;
        vh->Checksum = calculateChecksum16((const UINT16*)vh, vh->HeaderLength);
        std::memcpy(vol.data() + headerLen, files.constData(), (size_t)files.size());

        QString fitIn = tempDir.filePath("fit_in.rom");
        QString fitOut = tempDir.filePath("fit_out.rom");
        QFile f(fitIn);
        expect(f.open(QFile::WriteOnly), "write fit_in.rom");
        f.write(vol);
        f.close();

        // Open FIT image on a brand-new UEFITool window to verify toolbar is enabled on first open
        UEFITool freshWindow;
        freshWindow.show();
        app.processEvents();
        freshWindow.openImageFile(fitIn);
        app.processEvents();

        auto* fitAddBtn = freshWindow.findChild<QPushButton*>("fitAddButton");
        auto* fitRegenBtn = freshWindow.findChild<QPushButton*>("fitRegenerateButton");
        auto* fitCapLbl = freshWindow.findChild<QLabel*>("fitCapacityLabel");
        expect(fitAddBtn && fitAddBtn->isEnabled(), "FIT Add button enabled on first open");
        expect(fitRegenBtn && fitRegenBtn->isEnabled(), "FIT Regenerate button enabled on first open");
        expect(fitCapLbl && fitCapLbl->text().contains("2 / 8"), "FIT capacity label reports 2 / 8 slots on first open");

        auto entries = freshWindow.fitEntries();
        INTEL_FIT_ENTRY bp = {};
        bp.Address = 0x00000000FFFFE000ULL;
        bp.Size = 0x20;
        bp.Version = 0x0100;
        bp.Type = INTEL_FIT_TYPE_BIOS_POLICY;
        entries.push_back(bp);

        expect(freshWindow.applyFitEntries(entries) == U_SUCCESS, "applyFitEntries succeeds in GUI");
        expect(freshWindow.fitEntries().size() == 3, "GUI FIT entries updated to 3");
        expect(freshWindow.saveImageFile(fitOut, false) == U_SUCCESS, "saveImageFile persists FIT edit");

        freshWindow.openImageFile(fitOut);
        app.processEvents();
        auto reloaded = freshWindow.fitEntries();
        expect(reloaded.size() == 3 && reloaded[1].Type == INTEL_FIT_TYPE_BIOS_POLICY && reloaded[2].Type == INTEL_FIT_TYPE_TXT_POLICY,
               "reloaded FIT table contains sorted BIOS Policy + TXT Policy entries");
    }

    if (!failures)
        std::cout << "Editor UI tests passed\n";
    return failures ? 1 : 0;
}
