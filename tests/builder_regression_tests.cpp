#include "../common/basetypes.h"
#include "../common/descriptor.h"
#include "../common/ffs.h"
#include "../common/ffsbuilder.h"
#include "../common/ffscompress.h"
#include "../common/ffsops.h"
#include "../common/ffsparser.h"
#include "../common/fiteditor.h"
#include "../common/intel_fit.h"
#include "../common/intel_microcode.h"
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

static UByteArray makeSyntheticIntelMicrocode(UINT32 cpuSig, UINT32 updateRev, UINT32 totalSize = 0x800)
{
    UByteArray ucode(totalSize, '\x00');
    INTEL_MICROCODE_HEADER* h = (INTEL_MICROCODE_HEADER*)ucode.data();
    h->HeaderType = 1;
    h->UpdateRevision = updateRev;
    h->DateYear = 0x2026;
    h->DateDay = 0x28;
    h->DateMonth = 0x11;
    h->ProcessorSignature = cpuSig;
    h->Checksum = 0;
    h->LoaderRevision = 1;
    h->PlatformIds = 0x01;
    h->DataSize = totalSize - sizeof(INTEL_MICROCODE_HEADER);
    h->TotalSize = totalSize;
    h->Checksum = calculateChecksum32((const UINT32*)ucode.constData(), totalSize);
    return ucode;
}

static void testFitEditAndRegeneration()
{
    EFI_GUID gFitFile   = {0xB52282EE, 0x9B66, 0x44B9, {0xB1, 0xCF, 0x7E, 0x50, 0x40, 0xF7, 0x87, 0xC1}};
    EFI_GUID gUcodeFile = {0x17088572, 0x377F, 0x44EF, {0x8F, 0x4E, 0xB0, 0x9F, 0xFF, 0x46, 0xA0, 0x70}};
    EFI_GUID gVtf       = *(const EFI_GUID*)EFI_FFS_VOLUME_TOP_FILE_GUID.constData();

    const UINT32 volSize = 0x10000; // 64 KiB volume -> 0xFFFF0000..0xFFFFFFFF
    const UINT32 volBase = (UINT32)(0x100000000ULL - volSize);
    const UINT32 headerLen = 0x48;

    // Place FIT file at offset 0x48 -> body starts at 0x60 (16-byte aligned!)
    const UINT32 fitBodyOffset = headerLen + sizeof(EFI_FFS_FILE_HEADER); // 0x60
    const UINT32 fitPhysAddr = volBase + fitBodyOffset;
    const UINT32 fitBodySize = 0x100; // 16 slots capacity

    // Microcode file starts right after FIT file (0x48 + 0x18 + 0x100 = 0x160; body at 0x178 -> pad 8 bytes inside or align to 0x180)
    // Add 0x20 pad file so ucode file starts at 0x168 -> body at 0x180 (16-byte aligned!)
    EFI_GUID padGuid = *(const EFI_GUID*)EFI_FFS_PAD_FILE_GUID.constData();
    UByteArray alignPad = makeFfsFile(padGuid, EFI_FV_FILETYPE_PAD, 0, UByteArray(0x28 - sizeof(EFI_FFS_FILE_HEADER), '\xFF'));
    // Wait: FIT file size = 0x118 (aligned 8 -> 0x118). 0x48 + 0x118 = 0x160.
    // Pad file of 0x28 -> ends at 0x188. Ucode file header = 0x18 -> body at 0x1A0 (16-byte aligned!).
    const UINT32 ucodeBodyOffset = headerLen + (sizeof(EFI_FFS_FILE_HEADER) + fitBodySize) + 0x28 + sizeof(EFI_FFS_FILE_HEADER); // 0x1A0
    const UINT32 ucode1Phys = volBase + ucodeBodyOffset;
    const UINT32 ucode2Phys = ucode1Phys + 0x800;

    // Build initial FIT table (ChecksumValid = 1, 2 microcodes + 1 TXT policy = 4 entries)
    std::vector<INTEL_FIT_ENTRY> initFit;
    {
        INTEL_FIT_ENTRY hdr = {};
        hdr.Address = INTEL_FIT_SIGNATURE;
        hdr.Size = 4;
        hdr.Version = 0x0100;
        hdr.Type = INTEL_FIT_TYPE_HEADER;
        hdr.ChecksumValid = 1;
        initFit.push_back(hdr);

        INTEL_FIT_ENTRY mc1 = {};
        mc1.Address = ucode1Phys;
        mc1.Version = 0x0100;
        mc1.Type = INTEL_FIT_TYPE_MICROCODE;
        initFit.push_back(mc1);

        INTEL_FIT_ENTRY mc2 = {};
        mc2.Address = ucode2Phys;
        mc2.Version = 0x0100;
        mc2.Type = INTEL_FIT_TYPE_MICROCODE;
        initFit.push_back(mc2);

        INTEL_FIT_ENTRY txt = {};
        txt.Address = 0x007D040100710070ULL;
        txt.Version = 0x0000;
        txt.Type = INTEL_FIT_TYPE_TXT_POLICY;
        initFit.push_back(txt);
    }
    UByteArray serializedFit;
    UString errMsg;
    expect(FitEditor::serializeFitTable(initFit, serializedFit, errMsg) == U_SUCCESS, "serialize initial FIT table");
    UByteArray fitBody(fitBodySize, '\xFF');
    std::memcpy(fitBody.data(), serializedFit.constData(), (size_t)serializedFit.size());
    UByteArray fitFile = makeFfsFile(gFitFile, EFI_FV_FILETYPE_RAW, FFS_ATTRIB_CHECKSUM | FFS_ATTRIB_FIXED, fitBody);

    UByteArray uc1 = makeSyntheticIntelMicrocode(0x000B0671, 0x0000012B, 0x800);
    UByteArray uc2 = makeSyntheticIntelMicrocode(0x00090672, 0x00000037, 0x800);
    UByteArray uc3 = makeSyntheticIntelMicrocode(0x000B0670, 0x0000000E, 0x800);
    UByteArray ucodeFile = makeFfsFile(gUcodeFile, EFI_FV_FILETYPE_RAW, FFS_ATTRIB_CHECKSUM, uc1 + uc2);

    // Build VTF at end of volume with FIT pointer at EOF - 0x40
    UByteArray vtfBody(0x60, '\x00');
    std::memcpy(vtfBody.data() + vtfBody.size() - INTEL_FIT_POINTER_OFFSET, &fitPhysAddr, sizeof(fitPhysAddr));
    UByteArray vtfFile = makeFfsFile(gVtf, EFI_FV_FILETYPE_RAW, 0, vtfBody);

    UByteArray files = appendAligned8(appendAligned8(fitFile, alignPad), ucodeFile);
    UINT32 filesAligned = ALIGN8((UINT32)files.size());
    UINT32 vtfOff = (volSize - headerLen) - (UINT32)vtfFile.size();
    UINT32 tailPadSize = vtfOff - filesAligned;
    UByteArray tailPad = makeFfsFile(padGuid, EFI_FV_FILETYPE_PAD, 0, UByteArray(tailPadSize - sizeof(EFI_FFS_FILE_HEADER), '\xFF'));
    files = appendAligned8(appendAligned8(files, tailPad), vtfFile);
    UByteArray img = makeVolume(EFI_FIRMWARE_FILE_SYSTEM2_GUID, 0x1000, 16, files);

    // 1. Parse initial FIT image and verify 4 FIT entries
    {
        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(img) == U_SUCCESS, "parse synthetic FIT+microcode image");
        expect(parser.getFitIndex().isValid(), "FIT index discovered");
        expect(parser.getFitEntries().size() == 4, "initial FIT has 4 entries");
    }

    // 2. Insert 3rd microcode after microcode #2 -> FfsBuilder auto-regenerates FIT (5 entries + valid checksum!)
    UByteArray imgWith3Uc;
    {
        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(img) == U_SUCCESS, "parse for microcode insert");
        UModelIndex ucFileIdx = findFirstByTypeAndGuid(&model, model.index(0, 0), Types::File, gUcodeFile);
        expect(ucFileIdx.isValid() && model.rowCount(ucFileIdx) == 2, "found 2 initial IntelMicrocode children");
        UModelIndex uc2Idx = ucFileIdx.model()->index(1, 0, ucFileIdx);

        FfsOperations ops(&model);
        expect(ops.insert(uc2Idx, uc3, CREATE_MODE_AFTER) == U_SUCCESS, "insert 3rd Intel microcode after 2nd");

        FfsBuilder builder(&model);
        expect(builder.build(model.index(0, 0), imgWith3Uc) == U_SUCCESS, "build with auto FIT regeneration (3 microcodes)");
        expect(imgWith3Uc.size() == img.size(), "FIT-regenerated image keeps exact size");

        TreeModel vModel;
        FfsParser vParser(&vModel);
        expect(vParser.parse(imgWith3Uc) == U_SUCCESS, "re-parse image with 3 microcodes");
        auto vEntries = vParser.getFitEntries();
        expect(vEntries.size() == 5, "FIT auto-regenerated to 5 entries (Header + 3 microcodes + TXT)");
        expect(vEntries[0].ChecksumValid == 1, "FIT header preserved ChecksumValid=1");
        expect(vEntries[1].Type == INTEL_FIT_TYPE_MICROCODE && vEntries[1].Address == ucode1Phys, "FIT mc #1 address exact");
        expect(vEntries[2].Type == INTEL_FIT_TYPE_MICROCODE && vEntries[2].Address == ucode2Phys, "FIT mc #2 address exact");
        expect(vEntries[3].Type == INTEL_FIT_TYPE_MICROCODE && vEntries[3].Address == ucode2Phys + 0x800, "FIT mc #3 address exact");
        expect(vEntries[4].Type == INTEL_FIT_TYPE_TXT_POLICY, "FIT preserved TXT policy entry after microcodes");
        // Verify ZERO invalid FIT checksum or invalid FFS checksum warnings
        bool hasBadChecksum = false;
        for (const auto& m : vParser.getMessages()) {
            UString s = m.first;
            if (s.contains("invalid FIT") || s.contains("invalid header checksum") || s.contains("invalid data checksum"))
                hasBadChecksum = true;
        }
        expect(!hasBadChecksum, "FIT table and containing FFS checksums valid after auto-regeneration");
    }

    // 3. Remove microcode #1 from 3-microcode image -> FIT auto-shrinks to 4 entries & updates shifted addresses
    {
        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(imgWith3Uc) == U_SUCCESS, "parse 3-microcode image for remove test");
        UModelIndex ucFileIdx = findFirstByTypeAndGuid(&model, model.index(0, 0), Types::File, gUcodeFile);
        expect(ucFileIdx.isValid() && model.rowCount(ucFileIdx) == 3, "found 3 IntelMicrocode children");
        UModelIndex uc1Idx = ucFileIdx.model()->index(0, 0, ucFileIdx);

        FfsOperations ops(&model);
        expect(ops.remove(uc1Idx) == U_SUCCESS, "remove 1st Intel microcode");

        FfsBuilder builder(&model);
        UByteArray imgWith2Uc;
        expect(builder.build(model.index(0, 0), imgWith2Uc) == U_SUCCESS, "build after microcode remove");

        TreeModel vModel;
        FfsParser vParser(&vModel);
        expect(vParser.parse(imgWith2Uc) == U_SUCCESS, "re-parse image after microcode remove");
        auto vEntries = vParser.getFitEntries();
        expect(vEntries.size() == 4, "FIT auto-shrunk to 4 entries (Header + 2 microcodes + TXT)");
        expect(vEntries[1].Address == ucode1Phys && vEntries[2].Address == ucode2Phys, "remaining 2 microcodes shifted and FIT addresses updated");
    }

    // 4. Explicit FIT edit: add Type 0x09 (BIOS Policy) -> auto-sorts before TXT (0x0A), fail-closed on overflow & misalignment
    {
        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(img) == U_SUCCESS, "parse for explicit FIT edit");
        auto entries = parser.getFitEntries();

        // Unaligned microcode address MUST fail closed
        {
            auto bad = entries;
            INTEL_FIT_ENTRY unaligned = {};
            unaligned.Address = ucode1Phys + 4;
            unaligned.Version = 0x0100;
            unaligned.Type = INTEL_FIT_TYPE_MICROCODE;
            bad.push_back(unaligned);
            UByteArray tmp;
            UString err;
            expect(FitEditor::serializeFitTable(bad, tmp, err) == U_INVALID_FIT, "unaligned FIT microcode fails closed");
        }

        // Capacity overflow (> 16 slots) MUST fail closed
        {
            auto tooMany = entries;
            for (int i = 0; i < 16; i++) {
                INTEL_FIT_ENTRY e = {};
                e.Address = ucode1Phys;
                e.Version = 0x0100;
                e.Type = INTEL_FIT_TYPE_MICROCODE;
                tooMany.push_back(e);
            }
            FfsOperations ops(&model);
            UModelIndex outIdx;
            std::vector<std::pair<UString, UModelIndex> > msgs;
            expect(FitEditor::applyEntriesToModel(&model, &ops, parser.getFitIndex(), parser.getFitOffset(),
                                                  (UINT32)entries.size(), tooMany, outIdx, msgs) == U_INVALID_FIT,
                   "FIT capacity overflow fails closed");
        }

        // Valid explicit add of Type 0x09 (BIOS Policy)
        INTEL_FIT_ENTRY bp = {};
        bp.Address = 0x00000000FFFF8000ULL;
        bp.Size = 0x10;
        bp.Version = 0x0100;
        bp.Type = INTEL_FIT_TYPE_BIOS_POLICY;
        entries.push_back(bp);

        FfsOperations ops(&model);
        UModelIndex outIdx;
        std::vector<std::pair<UString, UModelIndex> > msgs;
        expect(FitEditor::applyEntriesToModel(&model, &ops, parser.getFitIndex(), parser.getFitOffset(),
                                              (UINT32)parser.getFitEntries().size(), entries, outIdx, msgs) == U_SUCCESS,
               "explicit FIT entry add succeeds");

        FfsBuilder builder(&model);
        builder.setAutoSyncFitMicrocodes(false);
        UByteArray outImg;
        expect(builder.build(model.index(0, 0), outImg) == U_SUCCESS, "build after explicit FIT edit");

        TreeModel vModel;
        FfsParser vParser(&vModel);
        expect(vParser.parse(outImg) == U_SUCCESS, "re-parse after explicit FIT edit");
        auto vEntries = vParser.getFitEntries();
        expect(vEntries.size() == 5, "explicit FIT edit persisted 5 entries");
        expect(vEntries[3].Type == INTEL_FIT_TYPE_BIOS_POLICY && vEntries[3].Address == 0xFFFF8000ULL,
               "Type 0x09 sorted cleanly before Type 0x0A");
        expect(vEntries[4].Type == INTEL_FIT_TYPE_TXT_POLICY, "TXT policy remains last");
    }
}

static UByteArray makeMinimalTe(UINT32 flashBase, UINT32 entryRva, UINT32 relocTargetVal, UINT16 strippedSize = 0x100)
{
    const UINT32 teFixup = strippedSize - (UINT32)sizeof(EFI_IMAGE_TE_HEADER);
    UByteArray te(0x140, '\x00');
    EFI_IMAGE_TE_HEADER* h = (EFI_IMAGE_TE_HEADER*)te.data();
    h->Signature = EFI_IMAGE_TE_SIGNATURE;
    h->Machine = EFI_IMAGE_FILE_MACHINE_I386;
    h->NumberOfSections = 0;
    h->Subsystem = EFI_IMAGE_SUBSYSTEM_EFI_BOOT_SERVICE_DRIVER;
    h->StrippedSize = strippedSize;
    h->AddressOfEntryPoint = entryRva; // RVA in unstripped image; physical EP = ImageBase + entryRva
    h->BaseOfCode = strippedSize;
    // Standard EDK2 adjusted TE convention: ImageBase == flashBase - teFixup
    h->ImageBase = (UINT64)(flashBase - teFixup);
    h->DataDirectory[EFI_IMAGE_TE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress = teFixup + 0x100;
    h->DataDirectory[EFI_IMAGE_TE_DIRECTORY_ENTRY_BASERELOC].Size = sizeof(EFI_IMAGE_BASE_RELOCATION) + 2 * sizeof(UINT16);

    // Target DWORD at file offset 0x80 (RVA = teFixup + 0x80)
    std::memcpy(te.data() + 0x80, &relocTargetVal, sizeof(relocTargetVal));

    EFI_IMAGE_BASE_RELOCATION* br = (EFI_IMAGE_BASE_RELOCATION*)(te.data() + 0x100);
    br->VirtualAddress = teFixup + 0x80;
    br->SizeOfBlock = sizeof(EFI_IMAGE_BASE_RELOCATION) + 2 * sizeof(UINT16);
    UINT16 entry0 = (UINT16)((EFI_IMAGE_REL_BASED_HIGHLOW << 12) | 0x000);
    UINT16 entry1 = 0x0000;
    std::memcpy(te.data() + 0x100 + sizeof(EFI_IMAGE_BASE_RELOCATION), &entry0, sizeof(entry0));
    std::memcpy(te.data() + 0x100 + sizeof(EFI_IMAGE_BASE_RELOCATION) + 2, &entry1, sizeof(entry1));
    return te;
}

static void testTeRebaseAndVtfChecksumAndPadFit()
{
    EFI_GUID gPeiCore = {0x77777778, 0x1111, 0x2222, {0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00}};
    EFI_GUID gExtra   = {0x88888889, 0x1111, 0x2222, {0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00}};
    EFI_GUID gVtf     = *(const EFI_GUID*)EFI_FFS_VOLUME_TOP_FILE_GUID.constData();
    EFI_GUID padGuid  = *(const EFI_GUID*)EFI_FFS_PAD_FILE_GUID.constData();

    // 1. Standard EDK2 adjusted TE PEI_CORE rebasing + VTF with FFS_ATTRIB_CHECKSUM
    {
        const UINT32 volSize = 0x2000;
        const UINT32 volBase = (UINT32)(0x100000000ULL - volSize);
        const UINT32 headerLen = 0x48;
        const UINT32 teSecBodyBase = volBase + headerLen + sizeof(EFI_FFS_FILE_HEADER) + sizeof(EFI_COMMON_SECTION_HEADER);
        const UINT16 strippedSize = 0x100;
        const UINT32 teFixup = strippedSize - (UINT32)sizeof(EFI_IMAGE_TE_HEADER);
        const UINT32 entryRva = teFixup + 0x60;
        const UINT32 oldEntryPoint = (teSecBodyBase - teFixup) + entryRva; // == teSecBodyBase + 0x60
        const UINT32 origRelocVal = teSecBodyBase + 0x50;

        UByteArray te = makeMinimalTe(teSecBodyBase, entryRva, origRelocVal, strippedSize);
        UByteArray peiFile = makeFfsFile(gPeiCore, EFI_FV_FILETYPE_PEI_CORE, FFS_ATTRIB_CHECKSUM, makeSection(EFI_SECTION_TE, te));

        UByteArray vtfBody(0x20, '\x00');
        std::memcpy(vtfBody.data() + 0x10, &oldEntryPoint, sizeof(oldEntryPoint));
        // Set FFS_ATTRIB_CHECKSUM on VTF to verify checksum recalculation after patching!
        UByteArray vtfFile = makeFfsFile(gVtf, EFI_FV_FILETYPE_RAW, FFS_ATTRIB_CHECKSUM, vtfBody);

        UINT32 peiAligned = ALIGN8((UINT32)peiFile.size());
        UINT32 vtfOff = (volSize - headerLen) - (UINT32)vtfFile.size();
        UINT32 padSize = vtfOff - peiAligned;
        UByteArray padFile = makeFfsFile(padGuid, EFI_FV_FILETYPE_PAD, 0, UByteArray(padSize - sizeof(EFI_FFS_FILE_HEADER), '\xFF'));

        UByteArray files = appendAligned8(appendAligned8(peiFile, padFile), vtfFile);
        UByteArray vol = makeVolume(EFI_FIRMWARE_FILE_SYSTEM2_GUID, 0x1000, 2, files);

        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(vol) == U_SUCCESS, "parse TE PEI_CORE + checksummed VTF volume");

        UModelIndex peiIdx = findFirstByTypeAndGuid(&model, model.index(0, 0), Types::File, gPeiCore);
        expect(peiIdx.isValid(), "located TE PEI_CORE");
        UByteArray extra = makeFfsFile(gExtra, EFI_FV_FILETYPE_FREEFORM, FFS_ATTRIB_CHECKSUM,
                                       makeSection(EFI_SECTION_RAW, UByteArray(0x40, 'T')));
        FfsOperations ops(&model);
        expect(ops.insert(peiIdx, extra, CREATE_MODE_BEFORE) == U_SUCCESS, "insert file before TE PEI_CORE");

        FfsBuilder builder(&model);
        UByteArray out;
        expect(builder.build(model.index(0, 0), out) == U_SUCCESS, "rebuild TE PEI_CORE + checksummed VTF");

        TreeModel vModel;
        FfsParser vParser(&vModel);
        expect(vParser.parse(out) == U_SUCCESS, "re-parse rebased TE volume");
        bool hasBadChecksum = false;
        for (const auto& m : vParser.getMessages()) {
            UString s = m.first;
            if (s.contains("invalid data checksum") || s.contains("invalid header checksum"))
                hasBadChecksum = true;
        }
        expect(!hasBadChecksum, "checksummed VTF data checksum recalculated after entry-point patch");

        UModelIndex vPei = findFirstByTypeAndGuid(&vModel, vModel.index(0, 0), Types::File, gPeiCore);
        UModelIndex vVtf = findFirstByTypeAndGuid(&vModel, vModel.index(0, 0), Types::File, gVtf);
        expect(vPei.isValid() && vVtf.isValid(), "TE PEI_CORE and VTF present");
        UINT32 newTeBase = volBase + vModel.offset(vPei) + sizeof(EFI_FFS_FILE_HEADER) + sizeof(EFI_COMMON_SECTION_HEADER);
        UINT32 delta = newTeBase - teSecBodyBase;
        expect(delta > 0, "TE PEI_CORE moved forward");

        UModelIndex vTeSec = findFirstSectionInFile(&vModel, vPei, EFI_SECTION_TE);
        expect(vTeSec.isValid(), "TE section present");
        UByteArray vTeBody = vModel.body(vTeSec);
        const EFI_IMAGE_TE_HEADER* vTeHdr = (const EFI_IMAGE_TE_HEADER*)vTeBody.constData();
        expect(vTeHdr->ImageBase == (UINT64)(newTeBase - teFixup), "TE adjusted ImageBase updated to newBase - teFixup");
        UINT32 patchedRelocVal = readUnaligned((const UINT32*)(vTeBody.constData() + 0x80));
        expect(patchedRelocVal == origRelocVal + delta, "TE HIGHLOW relocation updated by exact delta");
        UINT32 vtfEp = readUnaligned((const UINT32*)(vModel.body(vVtf).constData() + 0x10));
        expect(vtfEp == (newTeBase - teFixup) + entryRva, "VTF entry point patched for adjusted TE PEI_CORE");
    }

    // 2. FIT slot sentinel check: non-empty data with byte[14] == 0xFF (like 0xFFFFFFC0 FIT pointer) must NOT count as free FIT slot!
    {
        const UINT32 volSize = 0x4000;
        const UINT32 volBase = (UINT32)(0x100000000ULL - volSize);
        const UINT32 headerLen = 0x48;
        const UINT32 fitPhys = volBase + headerLen + sizeof(EFI_FFS_FILE_HEADER); // 0xFFFFC060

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
        UByteArray fitSer;
        UString err;
        expect(FitEditor::serializeFitTable(initFit, fitSer, err) == U_SUCCESS, "serialize 2-entry FIT for sentinel test");

        // Place FIT inside a non-empty PAD file with 1 true empty slot (0xFF*16) followed by a non-empty pointer sentinel whose byte[14] == 0xFF!
        UByteArray padBody(0x40, '\xFF');
        std::memcpy(padBody.data(), fitSer.constData(), (size_t)fitSer.size());
        // Slot 2 (offset 0x20): all 0xFF (1 real free slot)
        // Slot 3 (offset 0x30): non-empty 4-byte address + 12 bytes of 0xFF (byte[14] == 0xFF, NOT a free slot!)
        UINT32 sentinelPtr = 0x12345678U;
        std::memcpy(padBody.data() + 0x30, &sentinelPtr, sizeof(sentinelPtr));
        UByteArray nonEmptyPad = makeFfsFile(padGuid, EFI_FV_FILETYPE_PAD, 0, padBody);

        UByteArray vtfBody(0x60, '\x00');
        std::memcpy(vtfBody.data() + vtfBody.size() - INTEL_FIT_POINTER_OFFSET, &fitPhys, sizeof(fitPhys));
        UByteArray vtfFile = makeFfsFile(gVtf, EFI_FV_FILETYPE_RAW, 0, vtfBody);

        UINT32 gapSize = (volSize - headerLen - (UINT32)vtfFile.size()) - ALIGN8((UINT32)nonEmptyPad.size());
        UByteArray gapPad = makeFfsFile(padGuid, EFI_FV_FILETYPE_PAD, 0, UByteArray(gapSize - sizeof(EFI_FFS_FILE_HEADER), '\xFF'));
        UByteArray files = appendAligned8(appendAligned8(nonEmptyPad, gapPad), vtfFile);
        UByteArray vol = makeVolume(EFI_FIRMWARE_FILE_SYSTEM2_GUID, 0x1000, 4, files);

        TreeModel model;
        FfsParser parser(&model);
        expect(parser.parse(vol) == U_SUCCESS, "parse non-empty PAD FIT volume");
        expect(parser.getFitIndex().isValid(), "FIT located inside non-empty PAD file");

        UINT32 maxEntries = 0;
        UINT8 emptyByte = 0xFF;
        expect(FitEditor::computeMaxEntries(&model, parser.getFitIndex(), parser.getFitOffset(), 2, maxEntries, emptyByte) == U_SUCCESS,
               "computeMaxEntries on non-empty PAD FIT");
        expect(maxEntries == 3, "non-empty sentinel with byte[14]==0xFF NOT counted as free FIT slot (maxEntries == 3)");

        // Adding 1 entry (total 3) inside the non-empty PAD file MUST persist through FfsBuilder::build()!
        auto entries = parser.getFitEntries();
        INTEL_FIT_ENTRY bp = {};
        bp.Address = 0x00000000FFFFE000ULL;
        bp.Version = 0x0100;
        bp.Type = INTEL_FIT_TYPE_BIOS_POLICY;
        entries.push_back(bp);

        FfsOperations ops(&model);
        UModelIndex outIdx;
        std::vector<std::pair<UString, UModelIndex> > msgs;
        expect(FitEditor::applyEntriesToModel(&model, &ops, parser.getFitIndex(), parser.getFitOffset(), 2, entries, outIdx, msgs) == U_SUCCESS,
               "apply 3-entry FIT edit inside non-empty PAD file");

        FfsBuilder builder(&model);
        builder.setAutoSyncFitMicrocodes(false);
        UByteArray outVol;
        expect(builder.build(model.index(0, 0), outVol) == U_SUCCESS, "rebuild non-empty PAD FIT volume");

        TreeModel vModel;
        FfsParser vParser(&vModel);
        expect(vParser.parse(outVol) == U_SUCCESS, "re-parse non-empty PAD FIT volume");
        expect(vParser.getFitEntries().size() == 3, "FIT edit inside non-empty PAD file persisted (not silently discarded)");
    }
}

int main()
{
    testRoundTripAndEditOps();
    testCompressionRoundTrips();
    testFixedFileAndNestedVolumeGrowthAndOverflow();
    testPeiRebaseAndVtfPatch();
    testFitEditAndRegeneration();
    testTeRebaseAndVtfChecksumAndPadFit();

    if (!failures)
        std::cout << "Builder regression tests passed\n";
    return failures ? 1 : 0;
}
