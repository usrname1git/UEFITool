#include "../common/basetypes.h"
#include "../common/descriptor.h"
#include "../common/ffs.h"
#include "../common/ffsbuilder.h"
#include "../common/ffscompress.h"
#include "../common/ffsops.h"
#include "../common/ffsparser.h"
#include "../common/peimage.h"
#include "../common/treemodel.h"
#include "../common/utility.h"
#include "../common/zlib/zlib.h"

#include <cstring>
#include <iostream>
#include <vector>

static unsigned failures = 0;

static void expect(bool condition, const char* name)
{
    if (!condition) {
        std::cerr << "FAIL: " << name << '\n';
        failures++;
    }
}

static UByteArray makeSection(UINT8 type, const UByteArray& body)
{
    UByteArray hdr(sizeof(EFI_COMMON_SECTION_HEADER), '\x00');
    EFI_COMMON_SECTION_HEADER* h = (EFI_COMMON_SECTION_HEADER*)hdr.data();
    uint32ToUint24((UINT32)(hdr.size() + body.size()), h->Size);
    h->Type = type;
    return hdr + body;
}

static UByteArray makeCompressedSection(UINT8 compressionType, UINT8 algorithm, const UByteArray& innerSections)
{
    UByteArray compressed;
    USTATUS rc = compress(innerSections, algorithm, 0, compressed);
    expect(rc == U_SUCCESS, "helper compress for EFI_SECTION_COMPRESSION");

    UByteArray hdr(sizeof(EFI_COMMON_SECTION_HEADER) + sizeof(EFI_COMPRESSION_SECTION), '\x00');
    EFI_COMMON_SECTION_HEADER* ch = (EFI_COMMON_SECTION_HEADER*)hdr.data();
    uint32ToUint24((UINT32)(hdr.size() + compressed.size()), ch->Size);
    ch->Type = EFI_SECTION_COMPRESSION;
    EFI_COMPRESSION_SECTION* comp = (EFI_COMPRESSION_SECTION*)(hdr.data() + sizeof(EFI_COMMON_SECTION_HEADER));
    comp->UncompressedLength = (UINT32)innerSections.size();
    comp->CompressionType = compressionType;
    return hdr + compressed;
}

static bool hasUnexpectedMessages(const std::vector<std::pair<UString, UModelIndex> >& msgs)
{
    for (size_t i = 0; i < msgs.size(); i++) {
        UString m = msgs[i].first;
        if (!m.contains("not a single Volume Top File is found"))
            return true;
    }
    return false;
}

static void dumpMessages(const char* label, const std::vector<std::pair<UString, UModelIndex> >& msgs)
{
    for (size_t i = 0; i < msgs.size(); i++) {
        std::cerr << "  [" << label << "] " << msgs[i].first.toLocal8Bit() << '\n';
    }
}

static UByteArray makeGuidedSection(const UByteArray& guidBytes, UINT16 attributes, const UByteArray& extraHdr, const UByteArray& body, bool extraIncludedInDataOffset = true)
{
    const UINT16 dataOffset = (UINT16)(sizeof(EFI_COMMON_SECTION_HEADER) + sizeof(EFI_GUID_DEFINED_SECTION) + (extraIncludedInDataOffset ? extraHdr.size() : 0));
    UByteArray hdr(sizeof(EFI_COMMON_SECTION_HEADER) + sizeof(EFI_GUID_DEFINED_SECTION), '\x00');
    EFI_COMMON_SECTION_HEADER* ch = (EFI_COMMON_SECTION_HEADER*)hdr.data();
    uint32ToUint24((UINT32)(sizeof(EFI_COMMON_SECTION_HEADER) + sizeof(EFI_GUID_DEFINED_SECTION) + extraHdr.size() + body.size()), ch->Size);
    ch->Type = EFI_SECTION_GUID_DEFINED;
    EFI_GUID_DEFINED_SECTION* gh = (EFI_GUID_DEFINED_SECTION*)(hdr.data() + sizeof(EFI_COMMON_SECTION_HEADER));
    std::memcpy(&gh->SectionDefinitionGuid, guidBytes.constData(), sizeof(EFI_GUID));
    gh->DataOffset = dataOffset;
    gh->Attributes = attributes;
    return hdr + extraHdr + body;
}

static UByteArray makeFfsFile(const EFI_GUID& guid, UINT8 type, UINT8 attributes, const UByteArray& body, UINT8 revision = 2, bool erasePolarityTrue = true)
{
    UByteArray hdr(sizeof(EFI_FFS_FILE_HEADER), '\x00');
    EFI_FFS_FILE_HEADER* fh = (EFI_FFS_FILE_HEADER*)hdr.data();
    fh->Name = guid;
    fh->Type = type;
    fh->Attributes = attributes;
    uint32ToUint24((UINT32)(hdr.size() + body.size()), fh->Size);

    UINT8 state = EFI_FILE_HEADER_CONSTRUCTION | EFI_FILE_HEADER_VALID | EFI_FILE_DATA_VALID;
    fh->State = erasePolarityTrue ? (UINT8)~state : state;

    fh->IntegrityCheck.Checksum.Header = 0;
    fh->IntegrityCheck.Checksum.File = 0;
    fh->IntegrityCheck.Checksum.Header = (UINT8)(0x100U - (calculateSum8((const UINT8*)hdr.constData(), (UINT32)hdr.size()) - fh->State));
    if (attributes & FFS_ATTRIB_CHECKSUM)
        fh->IntegrityCheck.Checksum.File = calculateChecksum8((const UINT8*)body.constData(), (UINT32)body.size());
    else
        fh->IntegrityCheck.Checksum.File = (revision == 1) ? FFS_FIXED_CHECKSUM : FFS_FIXED_CHECKSUM2;

    return hdr + body;
}

static UByteArray makeVolume(const UByteArray& fsGuid, UINT32 blockSize, UINT32 numBlocks, const UByteArray& filesBlob)
{
    const UINT32 totalSize = blockSize * numBlocks;
    const UINT32 headerLen = sizeof(EFI_FIRMWARE_VOLUME_HEADER) + 2 * sizeof(EFI_FV_BLOCK_MAP_ENTRY);
    UByteArray vol(totalSize, '\xFF');

    EFI_FIRMWARE_VOLUME_HEADER* vh = (EFI_FIRMWARE_VOLUME_HEADER*)vol.data();
    std::memset(vh, 0, sizeof(EFI_FIRMWARE_VOLUME_HEADER));
    std::memcpy(&vh->FileSystemGuid, fsGuid.constData(), sizeof(EFI_GUID));
    vh->FvLength = totalSize;
    vh->Signature = EFI_FV_SIGNATURE;
    vh->Attributes = EFI_FVB2_READ_ENABLED_CAP | EFI_FVB2_READ_STATUS | EFI_FVB2_ERASE_POLARITY | EFI_FVB2_ALIGNMENT_4K;
    vh->HeaderLength = (UINT16)headerLen;
    vh->Revision = 2;

    EFI_FV_BLOCK_MAP_ENTRY* bm = (EFI_FV_BLOCK_MAP_ENTRY*)(vol.data() + sizeof(EFI_FIRMWARE_VOLUME_HEADER));
    bm[0].NumBlocks = numBlocks;
    bm[0].Length = blockSize;
    bm[1].NumBlocks = 0;
    bm[1].Length = 0;

    vh->Checksum = 0;
    vh->Checksum = calculateChecksum16((const UINT16*)vh, vh->HeaderLength);

    if (!filesBlob.isEmpty() && headerLen + (UINT32)filesBlob.size() <= totalSize) {
        std::memcpy(vol.data() + headerLen, filesBlob.constData(), (size_t)filesBlob.size());
    }
    return vol;
}

static UByteArray appendAligned8(const UByteArray& a, const UByteArray& b)
{
    UByteArray out = a;
    UINT32 rem = (UINT32)out.size() % 8;
    if (rem)
        out += UByteArray(8 - rem, '\xFF');
    out += b;
    return out;
}

static UModelIndex findFirstByTypeAndGuid(const TreeModel* model, const UModelIndex& idx, UINT8 type, const EFI_GUID& guid)
{
    if (!idx.isValid())
        return UModelIndex();
    if (model->type(idx) == type && model->headerSize(idx) >= sizeof(EFI_GUID)) {
        if (std::memcmp(model->header(idx).constData(), &guid, sizeof(EFI_GUID)) == 0)
            return idx;
    }
    for (int i = 0; i < model->rowCount(idx); i++) {
        UModelIndex found = findFirstByTypeAndGuid(model, idx.model()->index(i, 0, idx), type, guid);
        if (found.isValid())
            return found;
    }
    return UModelIndex();
}

static UModelIndex findFirstSectionInFile(const TreeModel* model, const UModelIndex& fileIdx, UINT8 subtype)
{
    for (int i = 0; i < model->rowCount(fileIdx); i++) {
        UModelIndex c = fileIdx.model()->index(i, 0, fileIdx);
        if (model->type(c) == Types::Section && model->subtype(c) == subtype)
            return c;
        UModelIndex nested = findFirstSectionInFile(model, c, subtype);
        if (nested.isValid())
            return nested;
    }
    return UModelIndex();
}

static UByteArray makeMinimalPe32(UINT32 imageBase, UINT32 entryRva, UINT32 relocTargetVal)
{
    // Minimal PE32 image with 1 HIGHLOW relocation at offset 0x100
    UByteArray pe(0x200, '\x00');
    EFI_IMAGE_DOS_HEADER* dos = (EFI_IMAGE_DOS_HEADER*)pe.data();
    dos->e_magic = EFI_IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x40;

    EFI_IMAGE_PE_HEADER* peh = (EFI_IMAGE_PE_HEADER*)(pe.data() + 0x40);
    peh->Signature = EFI_IMAGE_PE_SIGNATURE;

    EFI_IMAGE_FILE_HEADER* fh = (EFI_IMAGE_FILE_HEADER*)(pe.data() + 0x44);
    fh->Machine = EFI_IMAGE_FILE_MACHINE_I386;
    fh->NumberOfSections = 0;
    fh->SizeOfOptionalHeader = sizeof(EFI_IMAGE_OPTIONAL_HEADER32);

    EFI_IMAGE_OPTIONAL_HEADER32* opt = (EFI_IMAGE_OPTIONAL_HEADER32*)(pe.data() + 0x44 + sizeof(EFI_IMAGE_FILE_HEADER));
    opt->Magic = EFI_IMAGE_PE_OPTIONAL_HDR32_MAGIC;
    opt->AddressOfEntryPoint = entryRva;
    opt->ImageBase = imageBase;
    opt->DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress = 0x180;
    opt->DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC].Size = sizeof(EFI_IMAGE_BASE_RELOCATION) + 2 * sizeof(UINT16);

    // Relocation target value at 0x100
    std::memcpy(pe.data() + 0x100, &relocTargetVal, sizeof(relocTargetVal));

    // Relocation block at 0x180
    EFI_IMAGE_BASE_RELOCATION* br = (EFI_IMAGE_BASE_RELOCATION*)(pe.data() + 0x180);
    br->VirtualAddress = 0x100;
    br->SizeOfBlock = sizeof(EFI_IMAGE_BASE_RELOCATION) + 2 * sizeof(UINT16);
    UINT16 entry0 = (UINT16)((EFI_IMAGE_REL_BASED_HIGHLOW << 12) | 0x000);
    UINT16 entry1 = 0x0000;
    std::memcpy(pe.data() + 0x180 + sizeof(EFI_IMAGE_BASE_RELOCATION), &entry0, sizeof(entry0));
    std::memcpy(pe.data() + 0x180 + sizeof(EFI_IMAGE_BASE_RELOCATION) + 2, &entry1, sizeof(entry1));

    return pe;
}

static void testRoundTripAndEditOps()
{
    EFI_GUID g1 = {0x11111111, 0x2222, 0x3333, {0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB}};
    EFI_GUID g2 = {0xAAAAAAAA, 0xBBBB, 0xCCCC, {0xDD, 0xEE, 0xFF, 0x01, 0x02, 0x03, 0x04, 0x05}};
    EFI_GUID g3 = {0x12345678, 0x9ABC, 0xDEF0, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88}};

    UByteArray sec1 = makeSection(EFI_SECTION_RAW, UByteArray("HELLO_UEFI_WORLD", 16));
    UByteArray sec2 = makeSection(EFI_SECTION_RAW, UByteArray("SECOND_FILE_DATA", 16));
    UByteArray f1 = makeFfsFile(g1, EFI_FV_FILETYPE_FREEFORM, FFS_ATTRIB_CHECKSUM, sec1);
    UByteArray f2 = makeFfsFile(g2, EFI_FV_FILETYPE_FREEFORM, FFS_ATTRIB_CHECKSUM, sec2);
    UByteArray vol = makeVolume(EFI_FIRMWARE_FILE_SYSTEM2_GUID, 0x1000, 4, appendAligned8(f1, f2));

    // 1. NoAction byte-identical round-trip
    {
        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(vol) == U_SUCCESS, "parse synthetic FFSv2 volume");
        FfsBuilder builder(&model);
        UByteArray out;
        expect(builder.build(model.index(0, 0), out) == U_SUCCESS, "NoAction build succeeds");
        expect(out == vol, "NoAction build is byte-for-byte identical");
    }

    // 2. Replace body with size growth, insert file after, remove original second file, patch via wildcard
    {
        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(vol) == U_SUCCESS, "parse for edit operations");
        FfsOperations ops(&model);

        UModelIndex f1Idx = findFirstByTypeAndGuid(&model, model.index(0, 0), Types::File, g1);
        UModelIndex f2Idx = findFirstByTypeAndGuid(&model, model.index(0, 0), Types::File, g2);
        expect(f1Idx.isValid() && f2Idx.isValid(), "located f1 and f2");

        UModelIndex s1Idx = findFirstSectionInFile(&model, f1Idx, EFI_SECTION_RAW);
        expect(s1Idx.isValid(), "located raw section in f1");

        // Replace body with larger payload
        UByteArray newBody("UPDATED_LONGER_PAYLOAD_FOR_NE_BUILDER_TEST_1234567890", 53);
        expect(ops.replace(s1Idx, newBody, REPLACE_MODE_BODY) == U_SUCCESS, "replace section body (larger)");

        // Insert a third file after f1
        UByteArray f3 = makeFfsFile(g3, EFI_FV_FILETYPE_FREEFORM, FFS_ATTRIB_CHECKSUM,
                                    makeSection(EFI_SECTION_RAW, UByteArray("INSERTED_FILE_THREE", 19)));
        expect(ops.insert(f1Idx, f3, CREATE_MODE_AFTER) == U_SUCCESS, "insert f3 after f1");

        // Remove f2
        expect(ops.remove(f2Idx) == U_SUCCESS, "remove f2");

        FfsBuilder builder(&model);
        UByteArray rebuilt;
        expect(builder.build(model.index(0, 0), rebuilt) == U_SUCCESS, "rebuild after replace+insert+remove");
        expect(rebuilt.size() == vol.size(), "rebuilt volume keeps exact 16 KiB size");

        // Re-parse rebuilt volume and verify zero errors & expected tree
        TreeModel checkModel;
        FfsParser checkParser(&checkModel);
        expect(checkParser.parse(rebuilt) == U_SUCCESS, "re-parse rebuilt volume");
        if (hasUnexpectedMessages(checkParser.getMessages())) dumpMessages("rebuilt", checkParser.getMessages());
        expect(!hasUnexpectedMessages(checkParser.getMessages()), "re-parsed rebuilt volume has zero unexpected parser diagnostics");

        UModelIndex cf1 = findFirstByTypeAndGuid(&checkModel, checkModel.index(0, 0), Types::File, g1);
        UModelIndex cf2 = findFirstByTypeAndGuid(&checkModel, checkModel.index(0, 0), Types::File, g2);
        UModelIndex cf3 = findFirstByTypeAndGuid(&checkModel, checkModel.index(0, 0), Types::File, g3);
        expect(cf1.isValid() && !cf2.isValid() && cf3.isValid(), "f1 present, f2 removed, f3 inserted");
        UModelIndex cs1 = findFirstSectionInFile(&checkModel, cf1, EFI_SECTION_RAW);
        expect(cs1.isValid() && checkModel.body(cs1) == newBody, "replaced section body matches exactly");

        // Now test FfsOperations::patch (both offset and wildcard pattern) on cf3
        UModelIndex cs3 = findFirstSectionInFile(&checkModel, cf3, EFI_SECTION_RAW);
        expect(cs3.isValid(), "located section in inserted f3");
        FfsOperations patchOps(&checkModel);
        std::vector<PatchData> patches;
        PatchData p1;
        p1.type = PATCH_TYPE_PATTERN;
        p1.offset = 0xFFFFFFFF;
        // "INSERTED" = 49 4E 53 45 52 54 45 44; wildcard '4.52' matches '45 52' ("ER") -> replace with '41 58' ("AX")
        p1.hexFindPattern = UByteArray("494E534.5254", 12);
        p1.hexReplacePattern = UByteArray("......4158..", 12);
        patches.push_back(p1);
        PatchData p2;
        p2.type = PATCH_TYPE_OFFSET;
        p2.offset = 0;
        p2.hexReplacePattern = UByteArray("5A", 2); // 'I' -> 'Z'
        patches.push_back(p2);

        expect(patchOps.patch(cs3, patches) == U_SUCCESS, "patch pattern + offset succeeds");
        FfsBuilder patchBuilder(&checkModel);
        UByteArray patchedVol;
        expect(patchBuilder.build(checkModel.index(0, 0), patchedVol) == U_SUCCESS, "rebuild after patch succeeds");

        TreeModel verifyModel;
        FfsParser verifyParser(&verifyModel);
        expect(verifyParser.parse(patchedVol) == U_SUCCESS, "re-parse patched volume");
        if (hasUnexpectedMessages(verifyParser.getMessages())) dumpMessages("patched", verifyParser.getMessages());
        expect(!hasUnexpectedMessages(verifyParser.getMessages()), "patched volume parses with zero unexpected errors");
        UModelIndex vf3 = findFirstByTypeAndGuid(&verifyModel, verifyModel.index(0, 0), Types::File, g3);
        UModelIndex vs3 = findFirstSectionInFile(&verifyModel, vf3, EFI_SECTION_RAW);
        expect(vs3.isValid() && verifyModel.body(vs3) == UByteArray("ZNSAXTED_FILE_THREE", 19), "patched bytes match expected");
    }
}

static void testCompressionRoundTrips()
{
    EFI_GUID gComp = {0x22222222, 0x3333, 0x4444, {0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC}};
    UByteArray innerPayload("RECOMPRESS_ME_INNER_SECTION_PAYLOAD_ALPHA_BETA_GAMMA_0123456789", 63);
    UByteArray updatedPayload("MODIFIED_RECOMPRESSED_PAYLOAD_SUCCESS_WITH_EXTRA_DATA_9876543210", 64);
    UByteArray innerSec = makeSection(EFI_SECTION_RAW, innerPayload);

    // Build sections for Tiano, EFI11, LZMA, LZMAF86, GZip, AMD Zlib, Brotli, CRC32
    struct Case {
        const char* name;
        UByteArray encapSec;
    };
    std::vector<Case> cases;

    cases.push_back({"Tiano", makeCompressedSection(EFI_STANDARD_COMPRESSION, COMPRESSION_ALGORITHM_TIANO, innerSec)});
    cases.push_back({"EFI11", makeCompressedSection(EFI_STANDARD_COMPRESSION, COMPRESSION_ALGORITHM_EFI11, innerSec)});

    {
        UByteArray comp;
        expect(compress(innerSec, COMPRESSION_ALGORITHM_LZMA, 0x10000, comp) == U_SUCCESS, "prep LZMA");
        cases.push_back({"Guided-LZMA", makeGuidedSection(EFI_GUIDED_SECTION_LZMA, EFI_GUIDED_SECTION_PROCESSING_REQUIRED, UByteArray(), comp)});
    }
    {
        UByteArray comp;
        expect(compress(innerSec, COMPRESSION_ALGORITHM_LZMAF86, 0x10000, comp) == U_SUCCESS, "prep LZMAF86");
        cases.push_back({"Guided-LZMAF86", makeGuidedSection(EFI_GUIDED_SECTION_LZMAF86, EFI_GUIDED_SECTION_PROCESSING_REQUIRED, UByteArray(), comp)});
    }
    {
        UByteArray comp;
        expect(compress(innerSec, COMPRESSION_ALGORITHM_GZIP, 0, comp) == U_SUCCESS, "prep GZip");
        cases.push_back({"Guided-GZip", makeGuidedSection(EFI_GUIDED_SECTION_GZIP, EFI_GUIDED_SECTION_PROCESSING_REQUIRED, UByteArray(), comp)});
    }
    {
        UByteArray comp;
        expect(compress(innerSec, COMPRESSION_ALGORITHM_ZLIB, 0, comp) == U_SUCCESS, "prep AMD-Zlib");
        UByteArray extra(sizeof(EFI_AMD_ZLIB_SECTION_HEADER), '\x00');
        ((EFI_AMD_ZLIB_SECTION_HEADER*)extra.data())->CompressedSize = (UINT32)comp.size();
        cases.push_back({"Guided-AMD-Zlib", makeGuidedSection(EFI_GUIDED_SECTION_ZLIB_AMD, EFI_GUIDED_SECTION_PROCESSING_REQUIRED, extra, comp, false)});
    }
    {
        UByteArray comp;
        expect(compress(innerSec, COMPRESSION_ALGORITHM_BROTLI, 0, comp) == U_SUCCESS, "prep Brotli");
        UByteArray extra(sizeof(EFI_BROTLI_SECTION_HEADER), '\x00');
        ((EFI_BROTLI_SECTION_HEADER*)extra.data())->DecompressedSize = (UINT64)innerSec.size();
        cases.push_back({"Guided-Brotli", makeGuidedSection(EFI_GUIDED_SECTION_BROTLI, EFI_GUIDED_SECTION_PROCESSING_REQUIRED, extra, comp, false)});
    }
    {
        UINT32 crc = (UINT32)crc32(0, (const UINT8*)innerSec.constData(), (uInt)innerSec.size());
        UByteArray extra((const char*)&crc, sizeof(crc));
        cases.push_back({"Guided-CRC32", makeGuidedSection(EFI_GUIDED_SECTION_CRC32, EFI_GUIDED_SECTION_AUTH_STATUS_VALID, extra, innerSec)});
    }

    for (size_t i = 0; i < cases.size(); i++) {
        UByteArray f = makeFfsFile(gComp, EFI_FV_FILETYPE_FREEFORM, FFS_ATTRIB_CHECKSUM, cases[i].encapSec);
        UByteArray vol = makeVolume(EFI_FIRMWARE_FILE_SYSTEM3_GUID, 0x1000, 8, f);

        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(vol) == U_SUCCESS, cases[i].name);

        UModelIndex fIdx = findFirstByTypeAndGuid(&model, model.index(0, 0), Types::File, gComp);
        UModelIndex rawIdx = findFirstSectionInFile(&model, fIdx, EFI_SECTION_RAW);
        expect(rawIdx.isValid(), cases[i].name);

        FfsOperations ops(&model);
        expect(ops.replace(rawIdx, updatedPayload, REPLACE_MODE_BODY) == U_SUCCESS, cases[i].name);

        FfsBuilder builder(&model);
        UByteArray out;
        expect(builder.build(model.index(0, 0), out) == U_SUCCESS, cases[i].name);
        expect(out.size() == vol.size(), cases[i].name);

        TreeModel verifyModel;
        FfsParser verifyParser(&verifyModel);
        expect(verifyParser.parse(out) == U_SUCCESS, cases[i].name);
        if (hasUnexpectedMessages(verifyParser.getMessages())) dumpMessages(cases[i].name, verifyParser.getMessages());
        expect(!hasUnexpectedMessages(verifyParser.getMessages()), cases[i].name);
        UModelIndex vf = findFirstByTypeAndGuid(&verifyModel, verifyModel.index(0, 0), Types::File, gComp);
        UModelIndex vraw = findFirstSectionInFile(&verifyModel, vf, EFI_SECTION_RAW);
        expect(vraw.isValid() && verifyModel.body(vraw) == updatedPayload, cases[i].name);
    }
}

static void testFixedFileAndNestedVolumeGrowthAndOverflow()
{
    EFI_GUID gMov = {0x33333333, 0x1111, 0x2222, {0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00}};
    EFI_GUID gFix = {0x44444444, 0x1111, 0x2222, {0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00}};
    EFI_GUID gBig = {0x55555555, 0x1111, 0x2222, {0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00}};

    // Volume with movable file + pad + fixed file at exact offset
    UByteArray fMov = makeFfsFile(gMov, EFI_FV_FILETYPE_FREEFORM, FFS_ATTRIB_CHECKSUM, makeSection(EFI_SECTION_RAW, UByteArray(64, 'A')));
    UByteArray padHdr(sizeof(EFI_FFS_FILE_HEADER), '\xFF');
    // Insert 0x100 pad so fFix sits at known offset
    UByteArray files = fMov;
    while (files.size() % 8 != 0) files += '\xFF';
    // Build a valid pad file of 0x100 bytes
    UByteArray padBody(0x100 - sizeof(EFI_FFS_FILE_HEADER), '\xFF');
    EFI_GUID padGuid = *(const EFI_GUID*)EFI_FFS_PAD_FILE_GUID.constData();
    UByteArray padFile = makeFfsFile(padGuid, EFI_FV_FILETYPE_PAD, 0, padBody);
    files = appendAligned8(files, padFile);
    const UINT32 expectedFixedRelOff = 0x48 + (UINT32)files.size();
    UByteArray fFix = makeFfsFile(gFix, EFI_FV_FILETYPE_FREEFORM, FFS_ATTRIB_CHECKSUM | FFS_ATTRIB_FIXED, makeSection(EFI_SECTION_RAW, UByteArray("FIXED_CONTENT", 13)));
    files = appendAligned8(files, fFix);
    UByteArray vol = makeVolume(EFI_FIRMWARE_FILE_SYSTEM3_GUID, 0x1000, 2, files);

    // Shrink fMov -> fFix MUST remain at exact expectedFixedRelOff!
    {
        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(vol) == U_SUCCESS, "parse fixed-file volume");
        UModelIndex movIdx = findFirstByTypeAndGuid(&model, model.index(0, 0), Types::File, gMov);
        UModelIndex movSec = findFirstSectionInFile(&model, movIdx, EFI_SECTION_RAW);
        FfsOperations ops(&model);
        expect(ops.replace(movSec, UByteArray("SHORT", 5), REPLACE_MODE_BODY) == U_SUCCESS, "shrink movable file before fixed file");

        FfsBuilder builder(&model);
        UByteArray out;
        expect(builder.build(model.index(0, 0), out) == U_SUCCESS, "rebuild preserves fixed file offset");

        TreeModel vModel;
        FfsParser vParser(&vModel);
        expect(vParser.parse(out) == U_SUCCESS, "re-parse fixed-file volume");
        UModelIndex vFix = findFirstByTypeAndGuid(&vModel, vModel.index(0, 0), Types::File, gFix);
        expect(vFix.isValid() && vModel.offset(vFix) == expectedFixedRelOff, "fixed file stayed at exact original offset");
    }

    // Overflow root volume -> MUST fail closed with U_INVALID_VOLUME
    {
        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(vol) == U_SUCCESS, "parse for overflow test");
        UModelIndex volIdx = model.index(0, 0).model()->index(0, 0, model.index(0, 0));
        FfsOperations ops(&model);
        UByteArray hugeFile = makeFfsFile(gBig, EFI_FV_FILETYPE_FREEFORM, FFS_ATTRIB_CHECKSUM,
                                          makeSection(EFI_SECTION_RAW, UByteArray(0x3000, 'Z')));
        expect(ops.insert(volIdx, hugeFile, CREATE_MODE_PREPEND) == U_SUCCESS, "insert huge file into root volume");
        FfsBuilder builder(&model);
        UByteArray out;
        expect(builder.build(model.index(0, 0), out) == U_INVALID_VOLUME, "root volume overflow fails closed");
    }

    // Nested volume growth inside LZMA GUIDed section
    {
        EFI_GUID gOuter = {0x66666666, 0x1111, 0x2222, {0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00}};
        UByteArray innerVol = makeVolume(EFI_FIRMWARE_FILE_SYSTEM3_GUID, 0x1000, 1, fMov); // 4 KiB inner FV
        UByteArray fvSec = makeSection(EFI_SECTION_FIRMWARE_VOLUME_IMAGE, innerVol);
        UByteArray comp;
        expect(compress(fvSec, COMPRESSION_ALGORITHM_LZMA, 0x10000, comp) == U_SUCCESS, "compress nested FV");
        UByteArray guided = makeGuidedSection(EFI_GUIDED_SECTION_LZMA, EFI_GUIDED_SECTION_PROCESSING_REQUIRED, UByteArray(), comp);
        UByteArray outerFile = makeFfsFile(gOuter, EFI_FV_FILETYPE_FIRMWARE_VOLUME_IMAGE, FFS_ATTRIB_CHECKSUM, guided);
        UByteArray outerVol = makeVolume(EFI_FIRMWARE_FILE_SYSTEM3_GUID, 0x1000, 8, outerFile);

        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(outerVol) == U_SUCCESS, "parse outer volume with nested FV");

        UModelIndex innerMov = findFirstByTypeAndGuid(&model, model.index(0, 0), Types::File, gMov);
        expect(innerMov.isValid(), "located file inside nested compressed FV");

        // Insert a 6 KiB compressible file into the 4 KiB nested FV -> forces growVolume!
        UByteArray extraFile = makeFfsFile(gBig, EFI_FV_FILETYPE_FREEFORM, FFS_ATTRIB_CHECKSUM,
                                           makeSection(EFI_SECTION_RAW, UByteArray(0x1800, 'Q')));
        FfsOperations ops(&model);
        expect(ops.insert(innerMov, extraFile, CREATE_MODE_AFTER) == U_SUCCESS, "insert 6 KiB file into 4 KiB nested FV");

        FfsBuilder builder(&model);
        UByteArray out;
        expect(builder.build(model.index(0, 0), out) == U_SUCCESS, "nested FV grows and outer LZMA rebuilds cleanly");
        expect(out.size() == outerVol.size(), "outer root volume keeps exact size");

        TreeModel vModel;
        FfsParser vParser(&vModel);
        expect(vParser.parse(out) == U_SUCCESS, "re-parse grown nested FV");
        if (hasUnexpectedMessages(vParser.getMessages())) dumpMessages("grownNestedFv", vParser.getMessages());
        expect(!hasUnexpectedMessages(vParser.getMessages()), "grown nested FV parses cleanly");
        UModelIndex vBig = findFirstByTypeAndGuid(&vModel, vModel.index(0, 0), Types::File, gBig);
        expect(vBig.isValid(), "newly inserted file exists inside grown nested FV");
    }
}

static void testPeiRebaseAndVtfPatch()
{
    EFI_GUID gPeiCore = {0x77777777, 0x1111, 0x2222, {0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00}};
    EFI_GUID gExtra   = {0x88888888, 0x1111, 0x2222, {0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00}};
    EFI_GUID gVtf     = *(const EFI_GUID*)EFI_FFS_VOLUME_TOP_FILE_GUID.constData();

    const UINT32 volSize = 0x2000;
    const UINT32 volBase = (UINT32)(0x100000000ULL - volSize); // 0xFFFFE000
    const UINT32 headerLen = 0x48;
    const UINT32 peiFileOffset = headerLen; // 0x48
    const UINT32 peiSecBodyBase = volBase + peiFileOffset + sizeof(EFI_FFS_FILE_HEADER) + sizeof(EFI_COMMON_SECTION_HEADER);
    const UINT32 entryRva = 0x120;
    const UINT32 oldEntryPoint = peiSecBodyBase + entryRva;
    const UINT32 origRelocVal = peiSecBodyBase + 0x50;

    UByteArray pe = makeMinimalPe32(peiSecBodyBase, entryRva, origRelocVal);
    UByteArray peiFile = makeFfsFile(gPeiCore, EFI_FV_FILETYPE_PEI_CORE, FFS_ATTRIB_CHECKSUM, makeSection(EFI_SECTION_PE32, pe));

    // VTF at end of volume containing oldEntryPoint
    UByteArray vtfBody(0x20, '\x00');
    std::memcpy(vtfBody.data() + 0x10, &oldEntryPoint, sizeof(oldEntryPoint));
    UByteArray vtfFile = makeFfsFile(gVtf, EFI_FV_FILETYPE_RAW, 0, vtfBody);

    // Pad between peiFile and vtfFile
    UINT32 peiAligned = ALIGN8((UINT32)peiFile.size());
    UINT32 vtfOff = (volSize - headerLen) - (UINT32)vtfFile.size();
    UINT32 padSize = vtfOff - peiAligned;
    EFI_GUID padGuid = *(const EFI_GUID*)EFI_FFS_PAD_FILE_GUID.constData();
    UByteArray padFile = makeFfsFile(padGuid, EFI_FV_FILETYPE_PAD, 0, UByteArray(padSize - sizeof(EFI_FFS_FILE_HEADER), '\xFF'));

    UByteArray files = appendAligned8(appendAligned8(peiFile, padFile), vtfFile);
    UByteArray vol = makeVolume(EFI_FIRMWARE_FILE_SYSTEM2_GUID, 0x1000, 2, files);

    TreeModel model;
    FfsParser parser(&model);
    expect(parser.parse(vol) == U_SUCCESS, "parse VTF+PEI_CORE volume");

    UModelIndex peiIdx = findFirstByTypeAndGuid(&model, model.index(0, 0), Types::File, gPeiCore);
    expect(peiIdx.isValid(), "located PEI_CORE");

    // Insert a file BEFORE PEI_CORE -> forces PEI_CORE to move + rebase + patch VTF!
    UByteArray extra = makeFfsFile(gExtra, EFI_FV_FILETYPE_FREEFORM, FFS_ATTRIB_CHECKSUM,
                                   makeSection(EFI_SECTION_RAW, UByteArray(0x40, 'X')));
    FfsOperations ops(&model);
    expect(ops.insert(peiIdx, extra, CREATE_MODE_BEFORE) == U_SUCCESS, "insert file before PEI_CORE");

    FfsBuilder builder(&model);
    UByteArray out;
    expect(builder.build(model.index(0, 0), out) == U_SUCCESS, "rebuild VTF+PEI_CORE volume");

    TreeModel vModel;
    FfsParser vParser(&vModel);
    expect(vParser.parse(out) == U_SUCCESS, "re-parse rebased VTF+PEI_CORE volume");

    UModelIndex vPei = findFirstByTypeAndGuid(&vModel, vModel.index(0, 0), Types::File, gPeiCore);
    UModelIndex vVtf = findFirstByTypeAndGuid(&vModel, vModel.index(0, 0), Types::File, gVtf);
    expect(vPei.isValid() && vVtf.isValid(), "PEI_CORE and VTF present after rebase");

    UINT32 newPeiSecBase = volBase + vModel.offset(vPei) + sizeof(EFI_FFS_FILE_HEADER) + sizeof(EFI_COMMON_SECTION_HEADER);
    UINT32 delta = newPeiSecBase - peiSecBodyBase;
    expect(delta > 0, "PEI_CORE actually moved forward");

    UModelIndex vPeSec = findFirstSectionInFile(&vModel, vPei, EFI_SECTION_PE32);
    expect(vPeSec.isValid(), "PE32 section present");
    UByteArray vPeBody = vModel.body(vPeSec);
    const EFI_IMAGE_OPTIONAL_HEADER32* opt = (const EFI_IMAGE_OPTIONAL_HEADER32*)(vPeBody.constData() + 0x44 + sizeof(EFI_IMAGE_FILE_HEADER));
    expect(opt->ImageBase == newPeiSecBase, "PE32 ImageBase updated to new address");
    UINT32 patchedRelocVal = readUnaligned((const UINT32*)(vPeBody.constData() + 0x100));
    expect(patchedRelocVal == origRelocVal + delta, "PE32 HIGHLOW relocation updated by exact delta");

    UINT32 expectedNewEp = newPeiSecBase + entryRva;
    UINT32 vtfEp = readUnaligned((const UINT32*)(vModel.body(vVtf).constData() + 0x10));
    expect(vtfEp == expectedNewEp, "VTF PEI Core entry point patched to new address");
}

int main()
{
    testRoundTripAndEditOps();
    testCompressionRoundTrips();
    testFixedFileAndNestedVolumeGrowthAndOverflow();
    testPeiRebaseAndVtfPatch();

    if (!failures)
        std::cout << "Builder regression tests passed\n";
    return failures ? 1 : 0;
}
