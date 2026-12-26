#include "assets/avlz.hpp"
#include "assets/gma_model.hpp"
#include "assets/gx_texture.hpp"
#include "assets/u8_arc.hpp"
#include "audio/adx_decoder.hpp"
#include "audio/audio_engine.hpp"
#include "boot/boot.h"
#include "core/config.hpp"
#include "core/paths.hpp"
#include "core/perf_logger.hpp"
#include "core/shader_presets.hpp"
#include "disc/asset_extractor.hpp"
#include "disc/disc_image.hpp"
#include "disc/rvz_backend.hpp"
#include "disc/sha1.hpp"
#include "fzgx_port/mwcc_shim.h"
#include "fzgx_port/platform_api.h"
#include "game/dol_rel_loader.hpp"
#include "input/input_manager.hpp"
#include "input/rumble_limiter.hpp"
#include "platform/platform_services.hpp"
#include "save/gci_card.hpp"
#include "video/gx_state.hpp"

#include <zstd.h>
#include <cassert>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

extern "C" void fzgx_test_native_sdk(void); // tests/test_sdk.c
extern "C" void fzgx_test_sdk_card(void);   // tests/test_sdk_card.c
extern "C" void fzgx_test_boot_entry(void); // tests/test_sdk.c
extern "C" void fzgx_test_decomp_layer(void);
extern "C" void fzgx_test_gx_host(void);
extern "C" void fzgx_test_converters(void);
extern "C" void fzgx_test_gx_end_to_end_setup(void); // tests/test_decomp_layer.c

namespace {

void write_be16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[1] = static_cast<uint8_t>(v & 0xFFU);
}

void write_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[3] = static_cast<uint8_t>(v & 0xFFU);
}

void write_be24(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[2] = static_cast<uint8_t>(v & 0xFFU);
}

void test_sha1() {
    const std::string empty = fzgx::Sha1::hash_bytes_hex(nullptr, 0);
    assert(empty == "da39a3ee5e6b4b0d3255bfef95601890afd80709");

    const char* msg = "abc";
    const std::string abc = fzgx::Sha1::hash_bytes_hex(reinterpret_cast<const uint8_t*>(msg), 3);
    assert(abc == "a9993e364706816aba3e25717850c26c9cd0d89d");
}

// Synthetic GFZE01 ISO (FST: root, data/, data/track.dat "MUTE_CITY_1", readme.txt "GFZE0") plus
// a mod override directory `<tmp>/mods` replacing data/track.dat with "BIG_BLUE_MOD".
std::filesystem::path write_synthetic_iso(const std::filesystem::path& tmp) {
    // Build minimal synthetic GameCube ISO:
    // 0x0000: header (GFZE01, magic 0xC2339F3D, title, FST at 0x500)
    // 0x0500: FST with root + dir "sys" + file "sys/boot.txt" + file "hello.bin"
    // 0x0700+: file payloads
    std::vector<uint8_t> iso(0x1000, 0);
    std::memcpy(iso.data() + 0x00, "GFZE01", 6);
    write_be32(iso.data() + 0x1C, fzgx::kGameCubeMagic);
    std::memcpy(iso.data() + 0x20, "F-ZERO GX TEST", 14);
    write_be32(iso.data() + 0x420, 0x0000); // DOL unused here
    write_be32(iso.data() + 0x424, 0x0500); // FST offset

    // FST: 4 entries (root, dir "data", file "data/track.dat", file "readme.txt")
    const uint32_t entry_count = 4;
    const uint32_t fst_off = 0x500;
    const std::string strs = std::string("data\0track.dat\0readme.txt\0", 26);
    const uint32_t fst_size = entry_count * 12 + static_cast<uint32_t>(strs.size());
    write_be32(iso.data() + 0x428, fst_size);

    // Entry 0: root dir (next_idx = 4)
    iso[fst_off + 0] = 1;
    write_be32(iso.data() + fst_off + 8, entry_count);
    // Entry 1: dir "data" (name_off = 0, parent = 0, next_idx = 3)
    iso[fst_off + 12 + 0] = 1;
    write_be24(iso.data() + fst_off + 12 + 1, 0);
    write_be32(iso.data() + fst_off + 12 + 4, 0);
    write_be32(iso.data() + fst_off + 12 + 8, 3);
    // Entry 2: file "track.dat" (name_off = 5, off = 0x800, size = 11)
    iso[fst_off + 24 + 0] = 0;
    write_be24(iso.data() + fst_off + 24 + 1, 5);
    write_be32(iso.data() + fst_off + 24 + 4, 0x800);
    write_be32(iso.data() + fst_off + 24 + 8, 11);
    // Entry 3: file "readme.txt" (name_off = 15, off = 0x900, size = 5)
    iso[fst_off + 36 + 0] = 0;
    write_be24(iso.data() + fst_off + 36 + 1, 15);
    write_be32(iso.data() + fst_off + 36 + 4, 0x900);
    write_be32(iso.data() + fst_off + 36 + 8, 5);

    std::memcpy(iso.data() + fst_off + entry_count * 12, strs.data(), strs.size());
    std::memcpy(iso.data() + 0x800, "MUTE_CITY_1", 11);
    std::memcpy(iso.data() + 0x900, "GFZE0", 5);

    const auto iso_path = tmp / "test_gfze01.iso";
    {
        std::ofstream out(iso_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(iso.data()), static_cast<std::streamsize>(iso.size()));
    }

    const auto mod_dir = tmp / "mods";
    std::filesystem::create_directories(mod_dir / "data");
    {
        std::ofstream mod_out(mod_dir / "data" / "track.dat", std::ios::binary);
        mod_out << "BIG_BLUE_MOD";
    }
    return iso_path;
}

void test_synthetic_iso_fst_and_mod_override(const std::filesystem::path& tmp) {
    const auto iso_path = write_synthetic_iso(tmp);
    fzgx::DiscImage disc;
    std::string err;
    assert(disc.mount(iso_path, tmp / "mods", &err));
    assert(disc.header().is_fzero_gx_usa);
    assert(disc.header().game_id == "GFZE01");
    assert(disc.file_count() == 3);

    std::vector<uint8_t> buf;
    bool from_mod = false;
    assert(disc.read_file("readme.txt", buf, &from_mod));
    assert(!from_mod);
    assert(std::string(buf.begin(), buf.end()) == "GFZE0");

    assert(disc.read_file("data/track.dat", buf, &from_mod));
    assert(from_mod);
    assert(std::string(buf.begin(), buf.end()) == "BIG_BLUE_MOD");

    // Logical reads: a range inside an overridden file comes from the override.
    char raw[12]{};
    assert(disc.read_logical(0x900, raw, 5) && std::memcmp(raw, "GFZE0", 5) == 0);
    assert(disc.read_logical(0x802, raw, 10) && std::memcmp(raw, "G_BLUE_MOD", 10) == 0);
    assert(disc.entry_number("/data/TRACK.dat") == 2);
    assert(disc.effective_size(*disc.entry_at(2)) == 12);
}

// Native Dolphin SDK + natively compiled main.dol TUs (tests/test_sdk.c) over the synthetic ISO.
void test_native_sdk(const std::filesystem::path& tmp) {
    const auto iso_path = write_synthetic_iso(tmp);
    fzgx::DiscImage disc;
    assert(disc.mount(iso_path, tmp / "mods"));
    fzgx::bind_platform_services(&disc, nullptr, nullptr, nullptr);
    fzgx_test_native_sdk();
    fzgx::bind_platform_services(nullptr, nullptr, nullptr, nullptr);
}

// Native boot path: SDK init order, game entry driving host frames through the retrace hook,
// and re-boot from a dirty SDK state.
void test_native_boot(const std::filesystem::path& tmp) {
    int host_frames = 0;
    fzgx::set_vi_retrace_hook([&host_frames] { ++host_frames; });

    assert(fzgx_boot_main(fzgx_test_boot_entry) == FZGX_BOOT_NO_DISC);
    assert(host_frames == 0);

    const auto iso_path = write_synthetic_iso(tmp);
    fzgx::DiscImage disc;
    assert(disc.mount(iso_path, tmp / "mods"));
    fzgx::bind_platform_services(&disc, nullptr, nullptr, nullptr);

    assert(fzgx_boot_main(nullptr) == FZGX_BOOT_NO_ENTRY);
    assert(fzgx_boot_main(fzgx_test_boot_entry) == FZGX_BOOT_ENTRY_RETURNED);
    assert(host_frames == 3);
    // The entry left the arena shrunk, interrupts off and a read pending; a re-boot is clean.
    assert(fzgx_boot_main(fzgx_test_boot_entry) == FZGX_BOOT_ENTRY_RETURNED);
    assert(host_frames == 6);
    assert(fzgx_boot_main(nullptr) == FZGX_BOOT_NO_ENTRY); // leave the SDK clean for later tests

    fzgx::set_vi_retrace_hook({});
    fzgx::bind_platform_services(nullptr, nullptr, nullptr, nullptr);
}

// Native CARD library (tests/test_sdk_card.c) over a GCI folder, then checks the .gci it left.
void test_native_sdk_card(const std::filesystem::path& tmp) {
    constexpr size_t kBlock = fzgx::GciCardManager::kBlockSize;
    const auto iso_path = write_synthetic_iso(tmp);
    fzgx::DiscImage disc;
    assert(disc.mount(iso_path, tmp / "mods"));
    const auto slot_dir = tmp / "sdk_card" / "slot_a";
    fzgx::GciCardManager card;
    assert(card.mount_slot(0, slot_dir));
    assert(card.write_gci_file(0, "GXXE", "ZZ", "other.dat", std::vector<uint8_t>(2 * kBlock, 0x5A)));
    fzgx::bind_platform_services(&disc, nullptr, &card, nullptr);
    fzgx_test_sdk_card();
    fzgx::bind_platform_services(nullptr, nullptr, nullptr, nullptr);

    fzgx::GciCardManager reread;
    assert(reread.mount_slot(0, slot_dir));
    assert(reread.files(0).size() == 2);
    const fzgx::GciFileMeta* saved = nullptr;
    for (const auto& f : reread.files(0)) {
        if (f.file_name == "fzgx_renamed.dat") {
            saved = &f;
        }
    }
    assert(saved);
    assert(saved->host_path.filename() == "01-GFZE-fzgx_renamed.dat.gci");
    assert(saved->game_code == "GFZE" && saved->company == "01" && saved->block_count == 2);
    const uint8_t* h = saved->header.data();
    const auto be16 = [](const uint8_t* p) { return static_cast<uint32_t>((p[0] << 8) | p[1]); };
    const auto be32 = [&be16](const uint8_t* p) { return (be16(p) << 16) | be16(p + 2); };
    assert(h[0x06] == 0xFF && h[0x07] == 1);                                    // padding, C8 banner
    assert(be32(h + 0x2C) == 0 && be16(h + 0x30) == 1 && be16(h + 0x32) == 3); // icon addr/format/speed
    assert(h[0x34] == 0x04 && be32(h + 0x3C) == 5120);                         // public, comment addr
    assert(std::filesystem::file_size(saved->host_path) == fzgx::GciCardManager::kGciHeaderSize + 2 * kBlock);
    std::vector<uint8_t> payload;
    assert(reread.read_gci_payload(0, "fzgx_renamed.dat", payload));
    assert(payload.size() == 2 * kBlock);
    for (size_t i = 0; i < kBlock; ++i) {
        assert(payload[i] == static_cast<uint8_t>(i * 7 + 3));
        assert(payload[kBlock + i] == static_cast<uint8_t>(i * 7 + 11));
    }
}

void write_be64(uint8_t* p, uint64_t v) {
    write_be32(p, static_cast<uint32_t>(v >> 32));
    write_be32(p + 4, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

void write_le32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void write_f32_be(uint8_t* p, float v) {
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    write_be32(p, bits);
}

std::vector<uint8_t> zstd_compress_vec(const std::vector<uint8_t>& src) {
    const size_t bound = ZSTD_compressBound(src.size());
    std::vector<uint8_t> out(bound);
    const size_t n = ZSTD_compress(out.data(), out.size(), src.data(), src.size(), 3);
    assert(!ZSTD_isError(n));
    out.resize(n);
    return out;
}

void test_rvz_zstd_and_prng_packing(const std::filesystem::path& tmp) {
    // Construct a 96 KiB (3 x 32 KiB chunks) logical GameCube ISO:
    // Chunk 0 (0x00000..0x08000): Boot header + FST + readme.txt + cross-chunk boundary start
    // Chunk 1 (0x08000..0x10000): RVZ-packed PRNG junk data (Lagged Fibonacci) + raw tail
    // Chunk 2 (0x10000..0x18000): Raw data ("RVZ_ZSTD_OK" at 0x10000)
    constexpr uint32_t kChunkSize = 0x8000;
    constexpr uint64_t kIsoSize = 0x18000;
    std::vector<uint8_t> iso(kIsoSize, 0);

    std::memcpy(iso.data() + 0x00, "GFZE01", 6);
    write_be32(iso.data() + 0x1C, fzgx::kGameCubeMagic);
    std::memcpy(iso.data() + 0x20, "F-ZERO GX RVZ TEST", 18);
    write_be32(iso.data() + 0x420, 0x0600); // DOL offset
    write_be32(iso.data() + 0x424, 0x0500); // FST offset

    // FST: 2 entries (root + file "bgm/mute.adx" at 0x10000 len 11)
    const uint32_t fst_off = 0x500;
    const std::string strs = std::string("bgm\0mute.adx\0", 13);
    const uint32_t entry_count = 3;
    const uint32_t fst_size = entry_count * 12 + static_cast<uint32_t>(strs.size());
    write_be32(iso.data() + 0x428, fst_size);

    iso[fst_off + 0] = 1;
    write_be32(iso.data() + fst_off + 8, entry_count);
    iso[fst_off + 12 + 0] = 1;
    write_be24(iso.data() + fst_off + 12 + 1, 0);
    write_be32(iso.data() + fst_off + 12 + 8, 3);
    iso[fst_off + 24 + 0] = 0;
    write_be24(iso.data() + fst_off + 24 + 1, 4);
    write_be32(iso.data() + fst_off + 24 + 4, 0x10000);
    write_be32(iso.data() + fst_off + 24 + 8, 11);
    std::memcpy(iso.data() + fst_off + entry_count * 12, strs.data(), strs.size());

    // Minimal DOL at 0x600
    write_be32(iso.data() + 0x600 + 0x00, 0x100);
    write_be32(iso.data() + 0x600 + 0x48, 0x80003100u);
    write_be32(iso.data() + 0x600 + 0x90, 0x20);
    write_be32(iso.data() + 0x600 + 0xE0, 0x80003100u);

    // Build Chunk 1 PRNG seed (68 bytes) and populate iso[0x8000..0x10000)
    uint8_t prng_seed[68]{};
    for (size_t i = 0; i < 68; ++i) {
        prng_seed[i] = static_cast<uint8_t>(0xA5u ^ (i * 13u));
    }
    {
        fzgx::RvzPrng prng;
        prng.seed(prng_seed);
        prng.generate_bytes(iso.data() + 0x8000, kChunkSize);
    }

    // Chunk 2 payload
    std::memcpy(iso.data() + 0x10000, "RVZ_ZSTD_OK", 11);

    const std::string expected_iso_sha1 = fzgx::Sha1::hash_bytes_hex(iso.data(), iso.size());

    // Pack Chunk 0 raw (zstd)
    std::vector<uint8_t> c0(iso.begin(), iso.begin() + kChunkSize);
    std::vector<uint8_t> c0_z = zstd_compress_vec(c0);

    // Pack Chunk 1 with RVZ packing (MSB set + kChunkSize + 68-byte seed), then Zstd
    std::vector<uint8_t> c1_packed(4 + 68, 0);
    write_be32(c1_packed.data(), 0x80000000u | kChunkSize);
    std::memcpy(c1_packed.data() + 4, prng_seed, 68);
    std::vector<uint8_t> c1_z = zstd_compress_vec(c1_packed);

    // Pack Chunk 2 raw (zstd)
    std::vector<uint8_t> c2(iso.begin() + 0x10000, iso.begin() + 0x18000);
    std::vector<uint8_t> c2_z = zstd_compress_vec(c2);

    // wia_raw_data_t: 1 entry starting at 0x80, size (kIsoSize - 0x80) to test 0x8000 alignment rule!
    std::vector<uint8_t> raw_tbl(24, 0);
    write_be64(raw_tbl.data() + 0x00, 0x80);
    write_be64(raw_tbl.data() + 0x08, kIsoSize - 0x80);
    write_be32(raw_tbl.data() + 0x10, 0);
    write_be32(raw_tbl.data() + 0x14, 3);
    std::vector<uint8_t> raw_tbl_z = zstd_compress_vec(raw_tbl);

    // Assemble RVZ file layout with 4-byte aligned group data offsets
    constexpr uint32_t kHeadSize = 0x48;
    constexpr uint32_t kDiscSize = 0xDC;
    std::vector<uint8_t> rvz(kHeadSize + kDiscSize, 0);

    auto append_aligned4 = [&](const std::vector<uint8_t>& blob) -> uint32_t {
        while ((rvz.size() % 4) != 0) rvz.push_back(0);
        const uint32_t off = static_cast<uint32_t>(rvz.size());
        rvz.insert(rvz.end(), blob.begin(), blob.end());
        return off;
    };

    const uint32_t c0_off = append_aligned4(c0_z);
    const uint32_t c1_off = append_aligned4(c1_z);
    const uint32_t c2_off = append_aligned4(c2_z);

    // rvz_group_t table (3 x 12 bytes)
    std::vector<uint8_t> grp_tbl(36, 0);
    write_be32(grp_tbl.data() + 0, c0_off / 4);
    write_be32(grp_tbl.data() + 4, 0x80000000u | static_cast<uint32_t>(c0_z.size()));
    write_be32(grp_tbl.data() + 8, 0);

    write_be32(grp_tbl.data() + 12, c1_off / 4);
    write_be32(grp_tbl.data() + 16, 0x80000000u | static_cast<uint32_t>(c1_z.size()));
    write_be32(grp_tbl.data() + 20, static_cast<uint32_t>(c1_packed.size()));

    write_be32(grp_tbl.data() + 24, c2_off / 4);
    write_be32(grp_tbl.data() + 28, 0x80000000u | static_cast<uint32_t>(c2_z.size()));
    write_be32(grp_tbl.data() + 32, 0);

    std::vector<uint8_t> grp_tbl_z = zstd_compress_vec(grp_tbl);
    const uint32_t raw_tbl_off = append_aligned4(raw_tbl_z);
    const uint32_t grp_tbl_off = append_aligned4(grp_tbl_z);

    // Fill wia_file_head_t
    std::memcpy(rvz.data() + 0x00, "RVZ\x01", 4);
    write_be32(rvz.data() + 0x04, 0x01000000u);
    write_be32(rvz.data() + 0x08, 0x00090000u);
    write_be32(rvz.data() + 0x0C, kDiscSize);
    write_be64(rvz.data() + 0x24, kIsoSize);
    write_be64(rvz.data() + 0x2C, rvz.size());

    // Fill wia_disc_t at 0x48
    uint8_t* wd = rvz.data() + kHeadSize;
    write_be32(wd + 0x00, 1); // GameCube
    write_be32(wd + 0x04, 5); // Zstandard
    write_be32(wd + 0x08, 3);
    write_be32(wd + 0x0C, kChunkSize);
    std::memcpy(wd + 0x10, iso.data(), 0x80); // dhead
    write_be32(wd + 0x90, 0);                 // n_part
    write_be32(wd + 0xB4, 1);                 // n_raw_data
    write_be64(wd + 0xB8, raw_tbl_off);
    write_be32(wd + 0xC0, static_cast<uint32_t>(raw_tbl_z.size()));
    write_be32(wd + 0xC4, 3); // n_groups
    write_be64(wd + 0xC8, grp_tbl_off);
    write_be32(wd + 0xD0, static_cast<uint32_t>(grp_tbl_z.size()));

    const auto rvz_path = tmp / "test_gfze01.rvz";
    {
        std::ofstream out(rvz_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(rvz.data()), static_cast<std::streamsize>(rvz.size()));
    }

    fzgx::DiscImage disc;
    std::string err;
    assert(disc.mount(rvz_path, {}, &err));
    assert(disc.header().container_format == "RVZ");
    assert(disc.header().compression_name == "Zstandard");
    assert(disc.header().is_fzero_gx_usa);
    assert(disc.header().is_supported_for_mount);
    assert(disc.header().logical_iso_size == kIsoSize);

    std::vector<uint8_t> fdata;
    assert(disc.read_file("bgm/mute.adx", fdata));
    assert(std::string(fdata.begin(), fdata.end()) == "RVZ_ZSTD_OK");

    std::vector<uint8_t> dol;
    assert(disc.read_dol(dol));
    fzgx::DolInfo dol_info{};
    assert(fzgx::parse_dol_header(dol, dol_info));
    assert(dol_info.entry_point == 0x80003100u);
    assert(dol_info.total_code_bytes == 0x20);

    std::string logical_sha1;
    assert(disc.compute_logical_sha1(logical_sha1));
    assert(logical_sha1 == expected_iso_sha1);
}

void test_adx_decoder() {
    // Build a valid CRI ADX v3 stereo 44100 Hz file with 2 blocks (64 samples) + loop
    constexpr uint16_t kHeaderBytes = 0x34; // 52 bytes -> data_offset = 52
    constexpr uint32_t kTotalSamples = 64;
    std::vector<uint8_t> adx(kHeaderBytes + 2 * 2 * 18, 0);

    write_be16(adx.data() + 0x00, 0x8000u);
    write_be16(adx.data() + 0x02, kHeaderBytes - 4);
    adx[0x04] = 3; // ADX
    adx[0x05] = 18;
    adx[0x06] = 4;
    adx[0x07] = 2; // Stereo
    write_be32(adx.data() + 0x08, 44100);
    write_be32(adx.data() + 0x0C, kTotalSamples);
    write_be16(adx.data() + 0x10, 500);
    adx[0x12] = 3; // Version 3
    write_be32(adx.data() + 0x18, 1);  // Loop enabled
    write_be32(adx.data() + 0x1C, 0);  // Loop start
    write_be32(adx.data() + 0x24, 48); // Loop end
    std::memcpy(adx.data() + kHeaderBytes - 6, "(c)CRI", 6);

    // Populate non-zero scale and nibbles in block 0 & 1
    for (size_t blk = 0; blk < 4; ++blk) {
        uint8_t* p = adx.data() + kHeaderBytes + blk * 18;
        write_be16(p, 0x0100);
        for (size_t i = 2; i < 18; ++i) {
            p[i] = 0x35;
        }
    }

    fzgx::AdxDecoder dec;
    std::string err;
    assert(dec.open(adx, &err));
    assert(dec.info().sample_rate == 44100);
    assert(dec.info().channels == 2);
    assert(dec.info().has_loop);

    // Decode 256 stereo frames at 48 kHz (forces loop wraparound multiple times)
    std::vector<float> pcm(256 * 2, 0.0f);
    const size_t got = dec.read_frames_stereo_f32(pcm.data(), 256, 48000, true);
    assert(got == 256);
    bool has_nonzero = false;
    for (float s : pcm) {
        assert(std::isfinite(s));
        assert(s >= -1.0f && s <= 1.0f);
        if (std::fabs(s) > 1e-5f) has_nonzero = true;
    }
    assert(has_nonzero);
}

void test_dol_and_rel_parsers() {
    std::vector<uint8_t> rel(0x80, 0);
    write_be32(rel.data() + 0x00, 7);    // Module ID
    write_be32(rel.data() + 0x0C, 3);    // 3 sections
    write_be32(rel.data() + 0x10, 0x40); // section_info_offset
    write_be32(rel.data() + 0x1C, 3);    // version
    write_be32(rel.data() + 0x20, 0x1200);
    rel[0x30] = 1;
    write_be32(rel.data() + 0x34, 0x20);
    // Section 1: exec at 0x60 size 0x20
    write_be32(rel.data() + 0x40 + 8, 0x60u | 1u);
    write_be32(rel.data() + 0x40 + 12, 0x20u);

    fzgx::RelInfo rel_info{};
    assert(fzgx::parse_rel_header(rel, rel_info));
    assert(rel_info.id == 7);
    assert(rel_info.num_sections == 3);
    assert(rel_info.bss_size == 0x1200);
    assert(rel_info.sections[1].is_exec);
    assert(rel_info.sections[1].offset == 0x60);
    assert(rel_info.sha1_hex.size() == 40);
}

void test_gci_memory_card(const std::filesystem::path& tmp) {
    const auto slot_a = tmp / "slot_a";
    fzgx::GciCardManager card;
    assert(card.mount_slot(0, slot_a));

    const std::vector<uint8_t> save_payload = {0x46, 0x5A, 0x47, 0x58, 0x01, 0x02, 0x03};
    assert(card.write_gci_file(0, "GFZE", "8P", "fzerogx.dat", save_payload));
    assert(card.files(0).size() == 1);
    assert(card.files(0)[0].game_code == "GFZE");
    assert(card.files(0)[0].company == "8P");
    assert(card.files(0)[0].file_name == "fzerogx.dat");
    assert(card.files(0)[0].block_count == 1);

    std::vector<uint8_t> read_back;
    assert(card.read_gci_payload(0, "fzerogx.dat", read_back));
    assert(read_back.size() == fzgx::GciCardManager::kBlockSize);
    assert(std::memcmp(read_back.data(), save_payload.data(), save_payload.size()) == 0);

    assert(card.delete_gci_file(0, "fzerogx.dat"));
    assert(card.files(0).empty());
}

void test_config_roundtrip(const std::filesystem::path& tmp) {
    const auto cfg_path = tmp / "config.json";
    auto cfg = fzgx::make_default_config();
    cfg.rom_path = "/tmp/gfze01.iso";
    cfg.internal_resolution_scale = 4;
    cfg.aspect_ratio = fzgx::AspectRatioMode::Ratio21_9;
    cfg.hud_mode = fzgx::HudLayoutMode::EdgeAnchored;
    cfg.target_fps = 120;
    cfg.vsync = fzgx::VsyncMode::Mailbox;
    cfg.shader_backend = fzgx::ShaderBackendMode::Librashader;
    cfg.librashader_params["CRT_GAMMA"] = 2.4f;
    cfg.builtin_crt = fzgx::make_edtv_bvm_crt_settings();
    cfg.builtin_crt.halation = 0.35f;
    cfg.builtin_crt.convergence = 0.40f;
    cfg.builtin_crt.scanline_lines = 480;
    cfg.fsr_enabled = true;
    cfg.fsr_sharpness = 0.88f;
    cfg.controllers[0].trigger_digital_threshold = 0.78f;
    cfg.controllers[0].stick_sensitivity = 0.75f;
    cfg.controllers[0].stick_response_curve = 1.60f;
    cfg.controllers[0].cstick_sensitivity = 1.25f;
    cfg.controllers[0].button_map[3] = static_cast<int>(SDL_GAMEPAD_BUTTON_EAST);
    cfg.controllers[0].button_map[6] = fzgx::kButtonMapUnbound;

    assert(fzgx::save_config(cfg_path, cfg));

    fzgx::AppConfig loaded;
    assert(fzgx::load_config(cfg_path, loaded));
    assert(loaded.rom_path == cfg.rom_path);
    assert(loaded.internal_resolution_scale == 4);
    assert(loaded.aspect_ratio == fzgx::AspectRatioMode::Ratio21_9);
    assert(loaded.hud_mode == fzgx::HudLayoutMode::EdgeAnchored);
    assert(loaded.target_fps == 120);
    assert(loaded.vsync == fzgx::VsyncMode::Mailbox);
    assert(loaded.shader_backend == fzgx::ShaderBackendMode::Librashader);
    assert(std::fabs(loaded.librashader_params.at("CRT_GAMMA") - 2.4f) < 1e-4f);
    assert(loaded.builtin_crt.mode == fzgx::BuiltinCrtMode::EdtvBvm480p);
    assert(std::fabs(loaded.builtin_crt.halation - 0.35f) < 1e-4f);
    assert(std::fabs(loaded.builtin_crt.convergence - 0.40f) < 1e-4f);
    assert(loaded.builtin_crt.scanline_lines == 480);

    const auto vga = fzgx::make_vga_crt_settings();
    const auto bvm = fzgx::make_edtv_bvm_crt_settings();
    assert(vga.mode == fzgx::BuiltinCrtMode::VgaHighRes && vga.scanline_lines == 0);
    assert(bvm.mode == fzgx::BuiltinCrtMode::EdtvBvm480p && bvm.scanline_lines == 480);
    assert(bvm.scanline_strength > vga.scanline_strength);
    assert(loaded.fsr_enabled == true);
    assert(std::fabs(loaded.fsr_sharpness - 0.88f) < 1e-4f);
    assert(std::fabs(loaded.controllers[0].trigger_digital_threshold - 0.78f) < 1e-4f);
    assert(std::fabs(loaded.controllers[0].stick_sensitivity - 0.75f) < 1e-4f);
    assert(std::fabs(loaded.controllers[0].stick_response_curve - 1.60f) < 1e-4f);
    assert(std::fabs(loaded.controllers[0].cstick_sensitivity - 1.25f) < 1e-4f);
    assert(loaded.controllers[0].button_map[3] == static_cast<int>(SDL_GAMEPAD_BUTTON_EAST));
    assert(loaded.controllers[0].button_map[6] == fzgx::kButtonMapUnbound);
}

void test_input_calibration_math() {
    float nx = 0.0f, ny = 0.0f;
    int8_t gx = 0, gy = 0;

    // Inside deadzone -> zero
    fzgx::shape_stick(0.05f, -0.05f, 0.15f, 0.95f, nx, ny, gx, gy);
    assert(nx == 0.0f && ny == 0.0f && gx == 0 && gy == 0);

    // At outer gate -> full 127
    fzgx::shape_stick(0.95f, 0.0f, 0.15f, 0.95f, nx, ny, gx, gy);
    assert(gx == 127 && gy == 0);

    // Dual-stage trigger: light press gives analog without digital click
    float nt = 0.0f;
    uint8_t ga = 0;
    bool click = false;
    fzgx::shape_trigger(0.50f, 0.05f, 0.85f, nt, ga, click);
    assert(ga > 100 && !click);

    // Full pull triggers digital click
    fzgx::shape_trigger(0.90f, 0.05f, 0.85f, nt, ga, click);
    assert(ga > 220 && click);

    // Sensitivity < 1.0 reduces deflection; sensitivity > 1.0 saturates earlier
    fzgx::shape_stick(0.95f, 0.0f, 0.15f, 0.95f, nx, ny, gx, gy, 0.50f, 1.0f);
    assert(std::fabs(nx - 0.50f) < 1e-3f && gx == 64);
    fzgx::shape_stick(0.55f, 0.0f, 0.15f, 0.95f, nx, ny, gx, gy, 2.0f, 1.0f);
    assert(std::fabs(nx - 1.0f) < 1e-3f && gx == 127);

    // Response curve > 1.0 softens mid-stick while preserving full deflection at outer gate
    float nx_lin = 0.0f, ny_lin = 0.0f;
    int8_t gx_lin = 0, gy_lin = 0;
    fzgx::shape_stick(0.55f, 0.0f, 0.15f, 0.95f, nx_lin, ny_lin, gx_lin, gy_lin, 1.0f, 1.0f);
    fzgx::shape_stick(0.55f, 0.0f, 0.15f, 0.95f, nx, ny, gx, gy, 1.0f, 2.0f);
    assert(nx < nx_lin && std::fabs(nx - 0.25f) < 1e-3f);
    fzgx::shape_stick(0.95f, 0.0f, 0.15f, 0.95f, nx, ny, gx, gy, 1.0f, 2.0f);
    assert(gx == 127);

    // Button remapping resolution: default, custom remap, explicit unbind, out-of-range
    fzgx::ControllerPortConfig pc{};
    pc.button_map.assign(fzgx::kNumGcButtons, fzgx::kButtonMapDefault);
    assert(fzgx::resolve_mapped_sdl_button(pc, 3) == SDL_GAMEPAD_BUTTON_NORTH); // GC Y default
    pc.button_map[3] = static_cast<int>(SDL_GAMEPAD_BUTTON_EAST);
    assert(fzgx::resolve_mapped_sdl_button(pc, 3) == SDL_GAMEPAD_BUTTON_EAST);  // Boost remapped to Xbox B
    pc.button_map[6] = fzgx::kButtonMapUnbound;
    assert(fzgx::resolve_mapped_sdl_button(pc, 6) == SDL_GAMEPAD_BUTTON_INVALID); // Explicitly unbound
    assert(fzgx::resolve_mapped_sdl_button(pc, 99) == SDL_GAMEPAD_BUTTON_INVALID);
}

void test_rumble_limiter() {
    using fzgx::RumbleLimiter;

    // Quantization boundaries
    assert(RumbleLimiter::quantize(0.0f) == 0);
    assert(RumbleLimiter::quantize(-1.0f) == 0);
    assert(RumbleLimiter::quantize(1.0f) == 0xFFFFu);
    assert(RumbleLimiter::quantize(2.0f) == 0xFFFFu);

    RumbleLimiter lim;

    // Repeated stops while already stopped must emit 0 driver calls.
    for (uint64_t t = 0; t < 1000; t += 16) {
        auto d = lim.decide(0.0f, 0.0f, 0, t);
        assert(!d.should_send);
    }

    // First ON passes immediately; steady 60 Hz ON repeats are deduplicated.
    auto d = lim.decide(1.0f, 1.0f, 0xFFFFu, 1000);
    assert(d.should_send && d.low_freq == 0xFFFFu && d.high_freq == 0xFFFFu);
    for (uint64_t t = 1016; t < 1000 + 60000; t += 16) {
        assert(!lim.decide(1.0f, 1.0f, 0xFFFFu, t).should_send);
    }
    // Near expiry of the 65.5s SDL hold, refresh once so sustained rumble does not drop.
    assert(lim.decide(1.0f, 1.0f, 0xFFFFu, 1000 + 61000).should_send);

    // Stop must never be delayed, even 1 ms after an ON command.
    d = lim.decide(0.0f, 0.0f, 0, 1000 + 61001);
    assert(d.should_send && d.low_freq == 0 && d.high_freq == 0 && d.duration_ms == 0);
    // Duplicate stop right after is suppressed.
    assert(!lim.decide(0.0f, 0.0f, 0, 1000 + 61002).should_send);

    // Restart immediately after a stop waits for kMinChangeIntervalMs.
    assert(!lim.decide(1.0f, 1.0f, 0xFFFFu, 1000 + 61001 + RumbleLimiter::kMinChangeIntervalMs - 1).should_send);
    assert(lim.decide(1.0f, 1.0f, 0xFFFFu, 1000 + 61001 + RumbleLimiter::kMinChangeIntervalMs).should_send);

    // Finite duration (e.g. Test Rumble 250ms) expires cleanly so re-triggering works.
    lim.reset();
    assert(lim.decide(0.5f, 0.75f, 250, 2000).should_send);
    assert(!lim.decide(0.5f, 0.75f, 250, 2100).should_send);
    assert(lim.decide(0.5f, 0.75f, 250, 2300).should_send);

    // Replay F-Zero GX RUMBLE_HALF (60 Hz alternating ON/OFF every frame) for 10 seconds.
    lim.reset();
    uint32_t driver_calls = 0;
    uint32_t on_frames = 0;
    for (uint64_t frame = 0; frame < 600; ++frame) {
        const uint64_t t_ms = (frame * 1000) / 60;
        const bool on = (frame & 1) == 0;
        auto step = lim.decide(on ? 1.0f : 0.0f, on ? 1.0f : 0.0f, on ? 0xFFFFu : 0u, t_ms);
        if (step.should_send) {
            ++driver_calls;
        }
        if (lim.is_active()) {
            ++on_frames;
        }
    }
    const uint32_t calls_per_sec = driver_calls / 10;
    assert(calls_per_sec <= 40);
    assert(on_frames > 0);
}

void test_mwcc_shims() {
    static_assert(sizeof(u8) == 1 && sizeof(u16) == 2 && sizeof(u32) == 4 && sizeof(u64) == 8);
    static_assert(sizeof(s32) == 4 && sizeof(f32) == 4 && sizeof(f64) == 8);

    const uint8_t be_bytes[4] = {0x12, 0x34, 0x56, 0x78};
    assert(fzgx_be32(be_bytes) == 0x12345678u);
    assert(fzgx_bswap16(0xABCDu) == 0xCDABu);
}

void test_avlz_decompress() {
    // Encode "ABCDABCDAAAA" using AV-LZSS:
    // Ring starts at 0xFEE (zeroed).
    // 1. 4 literals: 'A','B','C','D' -> written at 0xFEE..0xFF1 (flag bits 0..3 = 1)
    // 2. Back-ref to 0xFEE len 4 (n-3=1): b0=0xEE, b1=0xF1 (bit 4 = 0) -> outputs "ABCD" at 0xFF2..0xFF5
    // 3. Literal 'A' at 0xFF6 (bit 5 = 1)
    // 4. Overlapping RLE-style back-ref to 0xFF6 len 3 (n-3=0): b0=0xF6, b1=0xF0 (bit 6 = 0) -> outputs "AAA"
    // Flags byte = 0b00101111 = 0x2F
    std::vector<uint8_t> lz = {
        0, 0, 0, 0, // comp_size filled below
        12, 0, 0, 0, // uncomp_size = 12
        0x2F,
        'A', 'B', 'C', 'D',
        0xEE, 0xF1,
        'A',
        0xF6, 0xF0,
    };
    write_le32(lz.data(), static_cast<uint32_t>(lz.size() - 8));

    std::vector<uint8_t> out;
    std::string err;
    assert(fzgx::is_avlz_buffer(lz));
    assert(fzgx::decompress_avlz(lz, out, &err));
    assert(std::string(out.begin(), out.end()) == "ABCDABCDAAAA");

    // Truncated & size mismatch error handling
    std::vector<uint8_t> bad_trunc = lz;
    bad_trunc.pop_back();
    assert(!fzgx::decompress_avlz(bad_trunc, out, &err));

    std::vector<uint8_t> bad_sz = lz;
    write_le32(bad_sz.data() + 4, 99);
    assert(!fzgx::decompress_avlz(bad_sz, out, &err));
}

void test_u8_arc_parser() {
    // U8 archive with root(0), dir "models"(1), file "models/car.gma"(2), file "readme.txt"(3)
    const std::string strs = std::string("\0models\0car.gma\0readme.txt\0", 27);
    constexpr uint32_t kFstOff = 0x20;
    constexpr uint32_t kEntries = 4;
    const uint32_t fst_sz = kEntries * 12 + static_cast<uint32_t>(strs.size());
    const uint32_t data_off = (kFstOff + fst_sz + 31u) & ~31u;

    std::vector<uint8_t> arc(data_off + 64, 0);
    write_be32(arc.data() + 0x00, fzgx::U8Archive::kMagic);
    write_be32(arc.data() + 0x04, kFstOff);
    write_be32(arc.data() + 0x08, fst_sz);
    write_be32(arc.data() + 0x0C, data_off);

    // Entry 0: root
    write_be32(arc.data() + kFstOff + 0x00, 0x01000000u);
    write_be32(arc.data() + kFstOff + 0x08, kEntries);
    // Entry 1: dir "models" (name_off=1, end=3)
    write_be32(arc.data() + kFstOff + 12 + 0x00, 0x01000001u);
    write_be32(arc.data() + kFstOff + 12 + 0x08, 3);
    // Entry 2: file "car.gma" (name_off=8, off=data_off, size=8)
    write_be32(arc.data() + kFstOff + 24 + 0x00, 8);
    write_be32(arc.data() + kFstOff + 24 + 0x04, data_off);
    write_be32(arc.data() + kFstOff + 24 + 0x08, 8);
    // Entry 3: file "readme.txt" (name_off=16, off=data_off+16, size=5)
    write_be32(arc.data() + kFstOff + 36 + 0x00, 16);
    write_be32(arc.data() + kFstOff + 36 + 0x04, data_off + 16);
    write_be32(arc.data() + kFstOff + 36 + 0x08, 5);

    std::memcpy(arc.data() + kFstOff + kEntries * 12, strs.data(), strs.size());
    std::memcpy(arc.data() + data_off, "GCMF_CAR", 8);
    std::memcpy(arc.data() + data_off + 16, "HELLO", 5);

    fzgx::U8Archive u8;
    std::string err;
    assert(u8.load(arc, false, &err));
    assert(u8.file_count() == 2);

    std::vector<uint8_t> fdata;
    assert(u8.read_file("models/car.gma", fdata));
    assert(std::string(fdata.begin(), fdata.end()) == "GCMF_CAR");
    assert(u8.read_file("readme.txt", fdata));
    assert(std::string(fdata.begin(), fdata.end()) == "HELLO");

    // Invalid magic rejected
    arc[0] = 0;
    assert(!u8.load(arc, false, &err));
}

void test_gx_texture_decoders() {
    std::vector<uint8_t> out;

    // 1. I4 (8x8 tile = 32 bytes): GameCube GX expands I -> (I, I, I, I)
    std::vector<uint8_t> i4(32, 0xF0);
    assert(fzgx::decode_gx_texture(i4, 4, 4, fzgx::GxTexFmt::I4, out));
    assert(out[0] == 255 && out[3] == 255);
    assert(out[4] == 0 && out[7] == 0);

    // 2. I8 (8x4 tile = 32 bytes): GameCube GX expands I -> (I, I, I, I)
    std::vector<uint8_t> i8(32, 0x7A);
    assert(fzgx::decode_gx_texture(i8, 4, 4, fzgx::GxTexFmt::I8, out));
    assert(out[0] == 0x7A && out[1] == 0x7A && out[3] == 0x7A);

    // 3. IA4 (8x4 tile = 32 bytes): high nibble A=0xA->0xAA, low nibble I=0x3->0x33
    std::vector<uint8_t> ia4(32, 0xA3);
    assert(fzgx::decode_gx_texture(ia4, 4, 4, fzgx::GxTexFmt::IA4, out));
    assert(out[0] == 0x33 && out[3] == 0xAA);

    // 4. IA8 (4x4 tile = 32 bytes): A=0x80, I=0x40
    std::vector<uint8_t> ia8(32, 0);
    ia8[0] = 0x80; ia8[1] = 0x40;
    assert(fzgx::decode_gx_texture(ia8, 4, 4, fzgx::GxTexFmt::IA8, out));
    assert(out[0] == 0x40 && out[3] == 0x80);

    // 5. RGB565 (4x4 tile = 32 bytes): pure red 0xF800
    std::vector<uint8_t> rgb565(32, 0);
    write_be16(rgb565.data(), 0xF800u);
    assert(fzgx::decode_gx_texture(rgb565, 4, 4, fzgx::GxTexFmt::RGB565, out));
    assert(out[0] == 255 && out[1] == 0 && out[2] == 0 && out[3] == 255);

    // 6. RGB5A3 (4x4 tile = 32 bytes): pixel 0 opaque green (0x83E0), pixel 1 alpha blue (0x400F)
    std::vector<uint8_t> rgb5a3(32, 0);
    write_be16(rgb5a3.data() + 0, 0x83E0u);
    write_be16(rgb5a3.data() + 2, 0x400Fu);
    assert(fzgx::decode_gx_texture(rgb5a3, 4, 4, fzgx::GxTexFmt::RGB5A3, out));
    assert(out[0] == 0 && out[1] == 255 && out[2] == 0 && out[3] == 255);
    assert(out[4] == 0 && out[5] == 0 && out[6] == 255 && out[7] < 255);

    // 7. RGBA8 (4x4 tile = 64 bytes: 32B AR, 32B GB)
    std::vector<uint8_t> rgba8(64, 0);
    rgba8[0] = 0xCC; rgba8[1] = 0x11; // A=0xCC, R=0x11
    rgba8[32] = 0x22; rgba8[33] = 0x33; // G=0x22, B=0x33
    assert(fzgx::decode_gx_texture(rgba8, 4, 4, fzgx::GxTexFmt::RGBA8, out));
    assert(out[0] == 0x11 && out[1] == 0x22 && out[2] == 0x33 && out[3] == 0xCC);

    // 8. CMPR (8x8 tile = 32 bytes): sub-block 0 with c0=0xF800 (red) > c1=0x001F (blue), MSB-first row 0 = 0b00_01_10_11 (0x1B)
    std::vector<uint8_t> cmpr(32, 0);
    write_be16(cmpr.data() + 0, 0xF800u);
    write_be16(cmpr.data() + 2, 0x001Fu);
    cmpr[4] = 0x1Bu; // px0=0 (red), px1=1 (blue), px2=2 (2/3 red + 1/3 blue), px3=3
    assert(fzgx::decode_gx_texture(cmpr, 4, 4, fzgx::GxTexFmt::CMPR, out));
    assert(out[0] == 255 && out[2] == 0 && out[3] == 255);
    assert(out[4] == 0 && out[6] == 255 && out[7] == 255);
    assert(out[8] > 150 && out[10] > 70 && out[11] == 255);

    // CMPR transparent mode (c0 <= c1): index 3 must be (0,0,0,0)
    write_be16(cmpr.data() + 0, 0x001Fu);
    write_be16(cmpr.data() + 2, 0xF800u);
    cmpr[4] = 0xFFu; // all index 3
    assert(fzgx::decode_gx_texture(cmpr, 4, 4, fzgx::GxTexFmt::CMPR, out));
    assert(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0);

    // 9. Amusement Vision .tpl (2 entries: slot 0 empty 0x100, slot 1 4x4 RGBA8)
    std::vector<uint8_t> av_tpl(4 + 32 + 64, 0);
    write_be32(av_tpl.data() + 0, 2);
    write_be32(av_tpl.data() + 4, 0x100u); // slot 0 empty
    write_be32(av_tpl.data() + 20, 0x06u); // slot 1 RGBA8
    write_be32(av_tpl.data() + 24, 36u);
    write_be16(av_tpl.data() + 28, 4);
    write_be16(av_tpl.data() + 30, 4);
    av_tpl[36] = 0xFF; av_tpl[37] = 0xAA;
    fzgx::TplArchive tpl;
    assert(tpl.load(av_tpl, false));
    assert(tpl.textures().size() == 2);
    assert(!tpl.textures()[0].valid);
    assert(tpl.textures()[1].valid);
    assert(tpl.textures()[1].rgba8[0] == 0xAA && tpl.textures()[1].rgba8[3] == 0xFF);

    // 10. Nintendo 0x0020AF30 .tpl
    std::vector<uint8_t> nin_tpl(12 + 8 + 36 + 32, 0);
    write_be32(nin_tpl.data() + 0, fzgx::TplArchive::kNintendoTplMagic);
    write_be32(nin_tpl.data() + 4, 1);
    write_be32(nin_tpl.data() + 8, 12);
    write_be32(nin_tpl.data() + 12, 20); // img_hdr_off
    write_be16(nin_tpl.data() + 20, 4);  // height
    write_be16(nin_tpl.data() + 22, 4);  // width
    write_be32(nin_tpl.data() + 24, 4);  // RGB565
    write_be32(nin_tpl.data() + 28, 56); // data_off
    write_be16(nin_tpl.data() + 56, 0x07E0u); // pure green
    assert(tpl.load(nin_tpl, false));
    assert(tpl.is_nintendo_tpl());
    assert(tpl.valid_texture_count() == 1);
    assert(tpl.textures()[0].rgba8[1] == 255);
}

void test_gma_and_gx_display_list() {
    // Build a GMA archive with 2 slots:
    // Slot 0 = 0xFFFFFFFF (empty)
    // Slot 1 = valid GCMF with 1 layer (tpl=2), 1 opaque mesh (VTXFMT0 TRIANGLES+QUADS),
    //          1 transparent mesh (VTXFMT1 TRIANGLESTRIP)
    std::vector<uint8_t> dl0;
    auto push_u8 = [&](std::vector<uint8_t>& b, uint8_t v) { b.push_back(v); };
    auto push_be16 = [&](std::vector<uint8_t>& b, uint16_t v) {
        b.push_back(static_cast<uint8_t>(v >> 8));
        b.push_back(static_cast<uint8_t>(v & 0xFFu));
    };
    auto push_f32 = [&](std::vector<uint8_t>& b, float v) {
        uint8_t tmp[4];
        write_f32_be(tmp, v);
        b.insert(b.end(), tmp, tmp + 4);
    };

    // Opaque DL (VTXFMT0): GX_TRIANGLES (0x90), 3 verts with POS(9)+NRM(10)+TEX0(13)
    push_u8(dl0, 0x90u);
    push_be16(dl0, 3);
    for (int i = 0; i < 3; ++i) {
        push_f32(dl0, static_cast<float>(i)); push_f32(dl0, 0.0f); push_f32(dl0, 0.0f); // pos
        push_f32(dl0, 0.0f); push_f32(dl0, 1.0f); push_f32(dl0, 0.0f); // nrm
        push_f32(dl0, 0.5f); push_f32(dl0, 0.25f); // uv0
    }
    // Also a QUAD (0x80), 4 verts -> 2 triangles (total 3 tris)
    push_u8(dl0, 0x80u);
    push_be16(dl0, 4);
    for (int i = 0; i < 4; ++i) {
        push_f32(dl0, 1.0f); push_f32(dl0, static_cast<float>(i)); push_f32(dl0, 0.0f);
        push_f32(dl0, 0.0f); push_f32(dl0, 0.0f); push_f32(dl0, 1.0f);
        push_f32(dl0, 0.0f); push_f32(dl0, 1.0f);
    }

    // Transparent DL (VTXFMT1): GX_TRIANGLESTRIP (0x99), 4 verts -> 2 triangles
    std::vector<uint8_t> dl1;
    push_u8(dl1, 0x99u);
    push_be16(dl1, 4);
    for (int i = 0; i < 4; ++i) {
        push_be16(dl1, static_cast<uint16_t>(8192)); // x = 1.0
        push_be16(dl1, static_cast<uint16_t>(i * 4096)); // y
        push_be16(dl1, 0); // z
        push_be16(dl1, 0); push_be16(dl1, 16384); push_be16(dl1, 0); // nrm (0,1,0)
        push_be16(dl1, 4096); push_be16(dl1, 4096); // uv (0.5, 0.5)
    }

    // Build GCMF blob
    const uint32_t layer_off = 0x40;
    const uint32_t mesh_off = layer_off + 0x20;
    const uint32_t m0_hdr = mesh_off;
    const uint32_t m0_dl = m0_hdr + 0x60;
    const uint32_t m1_hdr = m0_dl + static_cast<uint32_t>(dl0.size());
    const uint32_t m1_dl = m1_hdr + 0x60;
    const uint32_t gcmf_sz = m1_dl + static_cast<uint32_t>(dl1.size());

    std::vector<uint8_t> gcmf(gcmf_sz, 0);
    write_be32(gcmf.data() + 0x00, fzgx::GmaArchive::kGcmfMagic);
    write_be32(gcmf.data() + 0x04, 0); // standard display-list model
    write_f32_be(gcmf.data() + 0x14, 5.0f);
    write_be16(gcmf.data() + 0x18, 1); // 1 layer
    write_be16(gcmf.data() + 0x1A, 1); // 1 opaque
    write_be16(gcmf.data() + 0x1C, 1); // 1 transparent
    write_be32(gcmf.data() + 0x20, mesh_off);

    // Layer 0: repeat S/T, tpl_index = 2
    write_be32(gcmf.data() + layer_off + 0x00, (1u << 2) | (1u << 4));
    write_be16(gcmf.data() + layer_off + 0x04, 2);

    const uint32_t vtx_mask = (1u << 9) | (1u << 10) | (1u << 13);
    // Mesh 0 (opaque)
    write_be32(gcmf.data() + m0_hdr + 0x00, 0x02u); // double sided
    gcmf[m0_hdr + 0x11] = 255;
    gcmf[m0_hdr + 0x12] = 1; // 1 layer
    gcmf[m0_hdr + 0x13] = 1; // dl0 present
    write_be16(gcmf.data() + m0_hdr + 0x16, 0);
    write_be32(gcmf.data() + m0_hdr + 0x1C, vtx_mask);
    write_be32(gcmf.data() + m0_hdr + 0x28, static_cast<uint32_t>(dl0.size()));
    std::memcpy(gcmf.data() + m0_dl, dl0.data(), dl0.size());

    // Mesh 1 (transparent)
    write_be32(gcmf.data() + m1_hdr + 0x00, 0x80u); // mat rgb
    gcmf[m1_hdr + 0x04] = 255; gcmf[m1_hdr + 0x05] = 128; gcmf[m1_hdr + 0x06] = 0;
    gcmf[m1_hdr + 0x11] = 128;
    gcmf[m1_hdr + 0x12] = 0;
    gcmf[m1_hdr + 0x13] = 1;
    write_be32(gcmf.data() + m1_hdr + 0x1C, vtx_mask);
    write_be32(gcmf.data() + m1_hdr + 0x28, static_cast<uint32_t>(dl1.size()));
    std::memcpy(gcmf.data() + m1_dl, dl1.data(), dl1.size());

    // Wrap into GMA container: 2 entries (slot 0 empty, slot 1 = "BlueFalcon")
    const std::string names = std::string("BlueFalcon\0", 11);
    const uint32_t data_base = 8u + 16u + static_cast<uint32_t>(names.size());
    std::vector<uint8_t> gma_file(data_base + gcmf.size(), 0);
    write_be32(gma_file.data() + 0x00, 2);
    write_be32(gma_file.data() + 0x04, data_base);
    write_be32(gma_file.data() + 0x08, 0xFFFFFFFFu);
    write_be32(gma_file.data() + 0x0C, 0);
    write_be32(gma_file.data() + 0x10, 0);
    write_be32(gma_file.data() + 0x14, 0);
    std::memcpy(gma_file.data() + 24, names.data(), names.size());
    std::memcpy(gma_file.data() + data_base, gcmf.data(), gcmf.size());

    fzgx::GmaArchive gma;
    std::string err;
    assert(gma.load(gma_file, false, &err));
    assert(gma.models().size() == 2);
    assert(!gma.models()[0].valid);
    assert(gma.models()[1].valid);
    assert(gma.models()[1].name == "BlueFalcon");
    assert(gma.models()[1].submeshes.size() == 2);

    const auto& sm0 = gma.models()[1].submeshes[0];
    assert(!sm0.is_transparent);
    assert(sm0.double_sided);
    assert(sm0.primary_tpl_index == 2);
    assert(sm0.wrap_s == fzgx::GxWrapMode::Repeat);
    assert(sm0.indices.size() == 9); // 1 tri + 1 quad (2 tris) = 3 tris = 9 indices
    assert(std::fabs(sm0.vertices[1].pos[0] - 1.0f) < 1e-4f);

    const auto& sm1 = gma.models()[1].submeshes[1];
    assert(sm1.is_transparent);
    assert(sm1.blend_mode == fzgx::GxBlendMode::AlphaBlend);
    assert(sm1.indices.size() == 6); // 4-vert strip = 2 tris = 6 indices
    assert(std::fabs(sm1.vertices[0].pos[0] - 1.0f) < 1e-3f);
    assert(std::fabs(sm1.vertices[0].normal[1] - 1.0f) < 1e-3f);
    assert(std::fabs(sm1.vertices[0].uv0[0] - 0.5f) < 1e-3f);
}

void test_gx_hor_plus_projection() {
    const auto p43 = fzgx::gx_make_perspective_mtx(60.0f, 4.0f / 3.0f, 1.0f, 100.0f);
    const auto vk169 = fzgx::gx_build_vulkan_projection(p43.data(), false, 16.0f / 9.0f, true, 4.0f / 3.0f);

    // Column-major: [0] is X scale (widened by (4/3)/(16/9) = 0.75), [5] is negated Y scale
    assert(std::fabs(vk169[0] - p43[0] * 0.75f) < 1e-5f);
    assert(std::fabs(vk169[5] + p43[5]) < 1e-5f);

    // Verify Vulkan depth [0, 1] at z_eye = -near (-1.0) and z_eye = -far (-100.0)
    auto proj_z = [&](const std::array<float, 16>& m, float z_eye) {
        const float z_clip = m[10] * z_eye + m[14];
        const float w_clip = m[11] * z_eye + m[15];
        return z_clip / w_clip;
    };
    assert(std::fabs(proj_z(vk169, -1.0f) - 0.0f) < 1e-5f);
    assert(std::fabs(proj_z(vk169, -100.0f) - 1.0f) < 1e-5f);

    // Ortho projection must NOT be horizontally stretched
    const auto ortho = fzgx::gx_make_ortho_mtx(240.0f, -240.0f, -320.0f, 320.0f, 0.0f, 100.0f);
    const auto vk_ortho = fzgx::gx_build_vulkan_projection(ortho.data(), true, 21.0f / 9.0f, true, 4.0f / 3.0f);
    assert(std::fabs(vk_ortho[0] - ortho[0]) < 1e-6f);
    assert(std::fabs(proj_z(vk_ortho, 0.0f) - 0.0f) < 1e-5f);
    assert(std::fabs(proj_z(vk_ortho, -100.0f) - 1.0f) < 1e-5f);
}

void test_gx_tev_evaluator_and_fifo() {
    fzgx::GxTevConfig cfg = fzgx::make_default_tev_config(true, true);
    cfg.num_stages = 2;
    cfg.konst_regs[0] = {0.2f, 0.1f, 0.0f, 1.0f};
    cfg.swap_table[1] = {2, 1, 0, 3}; // swap R <-> B
    cfg.stages[0].tex_swap = 1;
    cfg.stages[1].kcolor_sel = 12; // K0
    cfg.stages[1].color_in = {
        static_cast<uint8_t>(fzgx::GxTevColorArg::CPrev),
        static_cast<uint8_t>(fzgx::GxTevColorArg::Zero),
        static_cast<uint8_t>(fzgx::GxTevColorArg::Zero),
        static_cast<uint8_t>(fzgx::GxTevColorArg::Konst),
    };
    cfg.stages[1].alpha_in = {
        static_cast<uint8_t>(fzgx::GxTevAlphaArg::Zero),
        static_cast<uint8_t>(fzgx::GxTevAlphaArg::Zero),
        static_cast<uint8_t>(fzgx::GxTevAlphaArg::Zero),
        static_cast<uint8_t>(fzgx::GxTevAlphaArg::APrev),
    };
    cfg.alpha_comp0 = fzgx::GxCompare::GEqual;
    cfg.alpha_ref0 = 0.5f;

    std::array<std::array<float, 4>, 4> tex{};
    tex[0] = {0.0f, 0.5f, 1.0f, 0.8f}; // swapped -> R=1.0, G=0.5, B=0.0, A=0.8
    std::array<float, 4> out{};
    const bool pass = fzgx::evaluate_tev_cpu(cfg, {0.5f, 1.0f, 1.0f, 1.0f}, tex, out);
    assert(pass);
    assert(std::fabs(out[0] - 0.7f) < 1e-4f); // 0.5*1.0 + 0.2
    assert(std::fabs(out[1] - 0.6f) < 1e-4f); // 1.0*0.5 + 0.1
    assert(std::fabs(out[2] - 0.0f) < 1e-4f);
    assert(std::fabs(out[3] - 0.8f) < 1e-4f);

    // Alpha compare rejects below ref0
    tex[0][3] = 0.25f;
    assert(!fzgx::evaluate_tev_cpu(cfg, {1.0f, 1.0f, 1.0f, 1.0f}, tex, out));

    // Test live GX state processor: FIFO draw + EFB copy + primitive draw
    fzgx::GxStateProcessor gx;
    gx.begin_frame(1280, 720, 16.0f / 9.0f, true);
    gx.set_vtx_desc((1u << 9), false); // POS only (F32)

    std::vector<uint8_t> fifo;
    auto push_be32 = [&](uint32_t v) {
        fifo.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        fifo.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        fifo.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        fifo.push_back(static_cast<uint8_t>(v & 0xFFu));
    };
    auto push_f32 = [&](float f) {
        uint32_t b = 0;
        std::memcpy(&b, &f, sizeof(b));
        push_be32(b);
    };
    // BP Fog Color = (16, 32, 48)
    fifo.push_back(0x61u);
    push_be32(0xF2102030u);
    // GX_TRIANGLES (0x90) x 3 verts
    fifo.push_back(0x90u);
    fifo.push_back(0x00u);
    fifo.push_back(0x03u);
    for (int i = 0; i < 3; ++i) {
        push_f32(static_cast<float>(i));
        push_f32(0.0f);
        push_f32(-5.0f);
    }
    assert(gx.submit_fifo_bytes(fifo));

    fzgx::GxEfbCopyCommand efb{};
    efb.target_efb_id = fzgx::GxStateProcessor::kEfbTexIdBase;
    efb.dst_w = 320;
    efb.dst_h = 180;
    gx.request_efb_copy(efb);

    gx.begin_primitive(0x80u, true, false); // QUAD
    gx.push_vertex({{-1, -1, -2}, {}, {1, 1, 1, 1}, {0, 0}, {}});
    gx.push_vertex({{ 1, -1, -2}, {}, {1, 1, 1, 1}, {1, 0}, {}});
    gx.push_vertex({{ 1,  1, -2}, {}, {1, 1, 1, 1}, {1, 1}, {}});
    gx.push_vertex({{-1,  1, -2}, {}, {1, 1, 1, 1}, {0, 1}, {}});
    gx.end_primitive();
    gx.end_frame();

    const auto& frame = gx.completed_frame();
    assert(frame.efb_copy_count == 1);
    assert(frame.items.size() == 3);
    assert(frame.items[0].type == fzgx::GxCommandItem::Type::Draw);
    assert(frame.items[1].type == fzgx::GxCommandItem::Type::EfbCopy);
    assert(frame.items[2].type == fzgx::GxCommandItem::Type::Draw);
    assert(frame.items[0].draw.index_count == 3);
    assert(frame.items[2].draw.index_count == 6);
    assert(std::fabs(frame.items[0].draw.tev.fog_color[0] - (16.0f / 255.0f)) < 1e-4f);
}

void test_gx_host_and_state_decoding() {
    // 1. Run C-side gx_host.c unit tests (init, FIFO, overscan, 64-bit TexObj, DL capture, sync/peek, copy)
    fzgx_test_gx_host();
    {
        // Verify GXInitTexObj round-tripping (void*)(uintptr_t)GXGetTexObjData(&tex) registered the
        // resolved host pointer (s_tex_ptrs[handle_id]), not the synthetic (handle_id << 5) integer.
        fzgx::GxStateProcessor::LiveTextureDesc d{};
        assert(fzgx::global_gx_state().lookup_texture(1, d));
        assert(d.data != nullptr);
        assert(reinterpret_cast<uintptr_t>(d.data) > 0x10000u);
        assert(d.gx_fmt == static_cast<uint32_t>(fzgx::GxTexFmt::RGBA8));

        // Verify GXGetTexObjAll + 0x80000000 / 0xC0000000 round-trip registered the real host pointer.
        fzgx::GxStateProcessor::LiveTextureDesc d2{};
        assert(fzgx::global_gx_state().lookup_texture(2, d2));
        assert(d2.data != nullptr);
        assert(reinterpret_cast<uintptr_t>(d2.data) != 0x80000040u);
        assert(reinterpret_cast<uintptr_t>(d2.data) != 0xC0000040u);
        assert(d2.width == 128 && d2.height == 128);
        assert(d2.gx_fmt == static_cast<uint32_t>(fzgx::GxTexFmt::CMPR));

        // Verify DCStoreRange on a registered texture pointer bumps its generation for GPU re-upload.
        const uint64_t gen_before = d2.generation;
        fzgx_gx_invalidate_texture(2);
        fzgx::GxStateProcessor::LiveTextureDesc d2_after{};
        assert(fzgx::global_gx_state().lookup_texture(2, d2_after));
        assert(d2_after.generation > gen_before);
    }
    {
        const auto& frame = fzgx::global_gx_state().completed_frame();
        assert(frame.efb_copy_count == 1);
        assert(frame.items.size() == 1);
        assert(frame.items[0].type == fzgx::GxCommandItem::Type::EfbCopy);
        assert(frame.items[0].efb_copy.src_x == 16 && frame.items[0].efb_copy.src_y == 24);
        assert(frame.items[0].efb_copy.src_w == 320 && frame.items[0].efb_copy.src_h == 240);
        assert(frame.items[0].efb_copy.dst_w == 160 && frame.items[0].efb_copy.dst_h == 120);
        assert(frame.items[0].efb_copy.copy_fmt == 6u); // GX_TF_RGBA8
        assert(frame.items[0].efb_copy.src_in_efb_coords);
        assert(frame.items[0].efb_copy.clear_efb);
        assert(frame.efb_width == 640u && frame.efb_height == 480u);
        const auto st = fzgx::global_gx_state().decoded_state();
        assert(st.bound_tex[1] >= static_cast<int32_t>(fzgx::GxStateProcessor::kEfbTexIdBase));
    }

    // 2. End-to-end: call real compiled src/dol/gx/*.c APIs and verify GxStateProcessor decoded all BP/CP/XF regs
    fzgx_test_gx_end_to_end_setup();
    {
        const auto st = fzgx::global_gx_state().decoded_state();
        assert(!st.is_ortho);
        assert(std::fabs(st.proj_mtx[0] - 1.5f) < 1e-5f);
        assert(std::fabs(st.proj_mtx[5] - 2.0f) < 1e-5f);
        assert(std::fabs(st.proj_mtx[10] - (-0.01f)) < 1e-5f);
        assert(std::fabs(st.proj_mtx[11] - (-0.5f)) < 1e-5f);
        assert(st.current_mtx == 3u); // GX_PNMTX3 = 9 -> slot 3
        assert(std::fabs(st.current_pos_mtx[3] - 10.0f) < 1e-5f);
        assert(std::fabs(st.current_pos_mtx[7] - 20.0f) < 1e-5f);
        assert(std::fabs(st.current_pos_mtx[11] - (-30.0f)) < 1e-5f);

        assert(std::fabs(st.viewport[0] - 10.0f) < 1e-3f);
        assert(std::fabs(st.viewport[1] - 20.0f) < 1e-3f);
        assert(std::fabs(st.viewport[2] - 600.0f) < 1e-3f);
        assert(std::fabs(st.viewport[3] - 440.0f) < 1e-3f);
        assert(st.scissor[0] == 12u && st.scissor[1] == 24u &&
               st.scissor[2] == 580u && st.scissor[3] == 420u);

        assert(st.vtx_desc_mask == ((1u << 9) | (1u << 11) | (1u << 13)));
        assert(st.cull == fzgx::GxCullMode::Front);
        assert(st.depth_test && !st.depth_write && st.depth_func == fzgx::GxCompare::Greater);
        assert(st.blend == fzgx::GxBlendMode::Additive);

        assert(st.tev.num_stages == 2u);
        assert(st.tev.stages[0].tex_map == 0u && st.tev.stages[0].tex_coord == 0u);
        assert(st.tev.stages[1].tex_map == 0xFFu);
        assert(st.tev.stages[0].tex_swap == 1u);
        assert(st.tev.swap_table[0] == (std::array<uint8_t, 4>{0, 1, 2, 3}));
        assert(st.tev.swap_table[1] == (std::array<uint8_t, 4>{2, 1, 0, 3}));
        assert(st.tev.stages[1].kcolor_sel == 12u);
        assert(std::fabs(st.tev.tev_regs[2][0] - (0x40 / 255.0f)) < 1e-3f);
        assert(std::fabs(st.tev.tev_regs[2][1] - (0x80 / 255.0f)) < 1e-3f);
        assert(std::fabs(st.tev.tev_regs[2][2] - (0xC0 / 255.0f)) < 1e-3f);
        assert(std::fabs(st.tev.konst_regs[0][0] - (0x20 / 255.0f)) < 1e-3f);
        assert(std::fabs(st.tev.konst_regs[0][1] - (0x40 / 255.0f)) < 1e-3f);
        assert(std::fabs(st.tev.konst_regs[0][2] - (0x60 / 255.0f)) < 1e-3f);
        assert(std::fabs(st.tev.konst_regs[0][3] - (0x80 / 255.0f)) < 1e-3f);
        assert(st.tev.alpha_comp0 == fzgx::GxCompare::GEqual);
        assert(std::fabs(st.tev.alpha_ref0 - (128.0f / 255.0f)) < 1e-3f);
        assert(st.tev.enable_fog && st.tev.fog_type == fzgx::GxFogType::PerspLin);
        assert(std::fabs(st.tev.fog_color[0] - (0x11 / 255.0f)) < 1e-3f);
        assert(st.copy_clear_z == 0x00123456u);
        assert(std::fabs(st.copy_clear_rgba[0] - (0x05 / 255.0f)) < 1e-3f);

        // Verify real compiled GXLight.c -> GXWGFifo -> GxStateProcessor decoding
        assert(st.use_xf_lighting);
        assert(st.num_chans == 2u);
        assert(std::fabs(st.ambient_color[0] - (0x30 / 255.0f)) < 1e-3f);
        assert(std::fabs(st.mat_color[3] - (0x80 / 255.0f)) < 1e-3f);
        assert(std::fabs(st.lights[2].pos[1] - 250.0f) < 1e-3f);
        assert(std::fabs(st.lights[2].dir[1] - 1.0f) < 1e-3f); // GXInitLightDir negates (0,-1,0) -> (0,+1,0)
        assert(std::fabs(st.lights[2].color[0] - 1.0f) < 1e-3f);
        assert(std::fabs(st.lights[2].color[1] - (0xAA / 255.0f)) < 1e-3f);
        assert(std::fabs(st.lights[2].dist_att[1] - 0.001f) < 1e-5f);
        assert(((st.chan_ctrl[0] >> 1) & 1u) == 1u); // COLOR0 lit
        assert(((st.chan_ctrl[0] >> 2) & 0xFu) == 0x4u); // GX_LIGHT2
        assert((st.chan_ctrl[2] & 3u) == 0u); // ALPHA0 mat_src=REG, unlit
    }

    // 2b. Shadowmap-style EFB clear (alpha=0), I4 copy_fmt, per-draw viewport/scissor,
    //     GX_BL_INVDSTALPHA/GX_BL_DSTALPHA blend factors, BP 0x42 DstAlpha, and XF COLOR0CNTRL GX_SRC_REG
    {
        fzgx::GxStateProcessor gx;
        gx.set_efb_size(640, 448);
        gx.begin_frame(853, 480, 16.0f / 9.0f, true);
        std::vector<uint8_t> fifo;
        auto push_bp = [&](uint32_t val) {
            fifo.push_back(0x61u);
            fifo.push_back(static_cast<uint8_t>((val >> 24) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>((val >> 16) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>((val >> 8) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>(val & 0xFFu));
        };
        auto push_xf1 = [&](uint16_t addr, uint32_t val) {
            fifo.push_back(0x10u);
            fifo.push_back(0x00u);
            fifo.push_back(0x00u);
            fifo.push_back(static_cast<uint8_t>((addr >> 8) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>(addr & 0xFFu));
            fifo.push_back(static_cast<uint8_t>((val >> 24) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>((val >> 16) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>((val >> 8) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>(val & 0xFFu));
        };
        // CopyClear = {0, 0, 0, 0}
        push_bp(0x4F000000u);
        push_bp(0x50000000u);
        // Scissor (0, 0, 128, 128) -> TL=(342,342), BR=(342+127,342+127)
        push_bp(0x20000000u | (342u << 12) | 342u);
        push_bp(0x21000000u | (469u << 12) | 469u);
        // BlendMode: blend_en=1, color_update=1, alpha_update=1, dst=GX_BL_DSTALPHA(6), src=GX_BL_INVDSTALPHA(7)
        push_bp(0x41000000u | 1u | (1u << 3) | (1u << 4) | (6u << 5) | (7u << 8));
        // DstAlpha: enable=1, alpha=128
        push_bp(0x42000000u | (1u << 8) | 128u);
        // COLOR0CNTRL: mat_src=GX_SRC_REG (0), light_enable=0
        push_xf1(0x100Eu, 0u);
        assert(gx.submit_fifo_bytes(fifo));

        fzgx::GxEfbCopyCommand efb{};
        efb.target_efb_id = fzgx::GxStateProcessor::kEfbTexIdBase + 7u;
        efb.src_x = 0; efb.src_y = 0; efb.src_w = 128; efb.src_h = 128;
        efb.dst_w = 64; efb.dst_h = 64;
        efb.copy_fmt = 0u; // GX_TF_I4
        efb.clear_efb = true;
        efb.src_in_efb_coords = true;
        efb.use_gx_clear_color = true;
        gx.request_efb_copy(efb);

        gx.begin_primitive(0x90u, true, false);
        gx.push_vertex({{0, 0, -2}, {}, {1, 1, 1, 1}, {0, 0}, {}});
        gx.push_vertex({{1, 0, -2}, {}, {1, 1, 1, 1}, {1, 0}, {}});
        gx.push_vertex({{0, 1, -2}, {}, {1, 1, 1, 1}, {0, 1}, {}});
        gx.end_primitive();
        gx.end_frame();

        const auto& fr = gx.completed_frame();
        assert(fr.efb_width == 640u && fr.efb_height == 448u);
        assert(fr.items.size() == 2u);
        assert(fr.items[0].type == fzgx::GxCommandItem::Type::EfbCopy);
        assert(fr.items[0].efb_copy.copy_fmt == 0u);
        assert(fr.items[0].efb_copy.clear_rgba[3] == 0.0f);
        assert(fr.items[1].type == fzgx::GxCommandItem::Type::Draw);
        const auto& d = fr.items[1].draw;
        assert(d.has_scissor && d.scissor[2] == 128u && d.scissor[3] == 128u);
        assert(d.blend_state.blend_enable && !d.blend_state.subtract);
        assert(d.blend_state.src_factor == 7u && d.blend_state.dst_factor == 6u);
        assert(d.blend_state.color_update && d.blend_state.alpha_update);
        assert(d.blend_state.dst_alpha_enable && d.blend_state.dst_alpha == 128u);
        assert(!d.has_vertex_color); // GX_SRC_REG overrides vertex color
    }

    // 3. CP VCD + VAT 2D S16 quad decoding, BP 0x94 display-list texture bind, and FIFO error counter
    {
        fzgx::GxStateProcessor gx;
        gx.begin_frame(640, 480, 4.0f / 3.0f, false);
        std::vector<uint8_t> fifo;
        auto push_cp = [&](uint8_t reg, uint32_t val) {
            fifo.push_back(0x08u);
            fifo.push_back(reg);
            fifo.push_back(static_cast<uint8_t>((val >> 24) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>((val >> 16) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>((val >> 8) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>(val & 0xFFu));
        };
        auto push_bp = [&](uint32_t val) {
            fifo.push_back(0x61u);
            fifo.push_back(static_cast<uint8_t>((val >> 24) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>((val >> 16) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>((val >> 8) & 0xFFu));
            fifo.push_back(static_cast<uint8_t>(val & 0xFFu));
        };
        // VCD: POS=DIRECT (bit 9), TEX0=DIRECT (vcd_hi bit 0)
        push_cp(0x50u, (1u << 9));
        push_cp(0x60u, 1u);
        // VAT0: POS = XY (0), S16 (3), frac=1; TEX0 = ST (1), U16 (2), frac=8
        const uint32_t vat_a0 = (0u << 0) | (3u << 1) | (1u << 4) | (1u << 21) | (2u << 22) | (8u << 25);
        push_cp(0x70u, vat_a0);
        // BP SETIMAGE3_0 (0x94) -> handle 42
        push_bp((0x94u << 24) | 42u);
        // GX_QUADS (0x80) | VTXFMT0 (0), 4 vertices: each 2*int16 pos + 2*uint16 uv
        fifo.push_back(0x80u);
        fifo.push_back(0x00u);
        fifo.push_back(0x04u);
        const int16_t pts[4][2] = {{20, 40}, {220, 40}, {220, 140}, {20, 140}};
        const uint16_t uvs[4][2] = {{0, 0}, {256, 0}, {256, 256}, {0, 256}};
        for (int i = 0; i < 4; ++i) {
            fifo.push_back(static_cast<uint8_t>((pts[i][0] >> 8) & 0xFF));
            fifo.push_back(static_cast<uint8_t>(pts[i][0] & 0xFF));
            fifo.push_back(static_cast<uint8_t>((pts[i][1] >> 8) & 0xFF));
            fifo.push_back(static_cast<uint8_t>(pts[i][1] & 0xFF));
            fifo.push_back(static_cast<uint8_t>((uvs[i][0] >> 8) & 0xFF));
            fifo.push_back(static_cast<uint8_t>(uvs[i][0] & 0xFF));
            fifo.push_back(static_cast<uint8_t>((uvs[i][1] >> 8) & 0xFF));
            fifo.push_back(static_cast<uint8_t>(uvs[i][1] & 0xFF));
        }
        std::string err;
        assert(gx.submit_fifo_bytes(fifo, &err));
        gx.end_frame();
        assert(gx.fifo_error_count() == 0u);
        const auto& fr = gx.completed_frame();
        assert(fr.items.size() == 1u);
        assert(fr.items[0].draw.tex_ids[0] == 42);
        assert(fr.vertices.size() == 4u);
        // frac=1 halves 20 -> 10.0, 40 -> 20.0; uv frac=8 divides 256 -> 1.0
        assert(std::fabs(fr.vertices[0].pos[0] - 10.0f) < 1e-4f);
        assert(std::fabs(fr.vertices[0].pos[1] - 20.0f) < 1e-4f);
        assert(std::fabs(fr.vertices[0].pos[2] - 0.0f) < 1e-4f);
        assert(std::fabs(fr.vertices[2].uv0[0] - 1.0f) < 1e-4f);
        assert(std::fabs(fr.vertices[2].uv0[1] - 1.0f) < 1e-4f);

        // Writing BP 0xC3 (TEV stage 1 alpha/swap) must not inflate num_stages past GENMODE (0x00)
        std::vector<uint8_t> bp_stage_test;
        auto push_bp_raw = [&](uint32_t val) {
            bp_stage_test.push_back(0x61u);
            bp_stage_test.push_back(static_cast<uint8_t>((val >> 24) & 0xFFu));
            bp_stage_test.push_back(static_cast<uint8_t>((val >> 16) & 0xFFu));
            bp_stage_test.push_back(static_cast<uint8_t>((val >> 8) & 0xFFu));
            bp_stage_test.push_back(static_cast<uint8_t>(val & 0xFFu));
        };
        push_bp_raw(0x00000000u); // GENMODE: num_tev = 0 -> 1 stage
        push_bp_raw(0xC3000000u); // TEV stage 1 alpha/swap reset
        assert(gx.submit_fifo_bytes(bp_stage_test, &err));
        assert(gx.decoded_state().tev.num_stages == 1u);

        // Malformed opcode increments fifo_error_count()
        const uint8_t bad_fifo[] = {0x40u};
        assert(!gx.submit_fifo_bytes(bad_fifo, &err));
        assert(gx.fifo_error_count() == 1u);
        assert(!gx.last_fifo_error().empty());
    }
}

void test_gma_multilayer_tev_generation() {
    fzgx::GmaMaterialLayer l0{};
    l0.tpl_index = 0;
    fzgx::GmaMaterialLayer l1{};
    l1.tpl_index = 1;
    l1.is_env_map = true;
    fzgx::GmaSubMesh sm{};
    sm.primary_tpl_index = 0;
    sm.secondary_tpl_index = 1;
    sm.blend_mode = fzgx::GxBlendMode::Cutout;

    const auto tev = fzgx::build_gma_submesh_tev(sm, {l0, l1});
    assert(tev.num_stages == 2);
    assert(tev.alpha_comp0 == fzgx::GxCompare::GEqual);
    assert(tev.stages[1].tex_map == 1);
    assert(tev.stages[1].tex_coord == 1);
}

extern "C" {
void fzgx_ax_mix_frame(int16_t* out_stereo_160);
void __AXAuxInit(void);
void __AXProcessAux(void);
void AXRegisterAuxACallback(void (*callback)(void* data, void* context), void* context);
void fzgx_movie_module_install_sofdec_bridge(void);
float get_aspect_ratio(void);
int8_t screen_is_wide(void);
}

void test_phase6_audio_fmv_horplus_interpolation() {
    // 1. AudioEngine 32 kHz -> 48 kHz AI DMA resampler
    fzgx::AudioEngine audio;
    fzgx::bind_platform_services(nullptr, nullptr, nullptr, &audio);
    std::array<int16_t, 160 * 2> pcm32{};
    for (size_t i = 0; i < 160; ++i) {
        pcm32[i * 2 + 0] = static_cast<int16_t>(16384);
        pcm32[i * 2 + 1] = static_cast<int16_t>(-16384);
    }
    fzgx_audio_clear_ai_dma();
    fzgx_audio_push_ai_dma(pcm32.data(), 160u, 32000u, false);
    {
        const auto st = audio.status();
        // 160 frames at 32 kHz -> 240 frames at 48 kHz
        assert(st.game_pcm_buffered_frames == 240u);
        assert(st.game_pcm_total_frames == 160u);
        assert(st.game_pcm_nonzero_frames == 160u);
        assert(std::fabs(st.game_pcm_peak - 0.5f) < 1e-3f);
    }
    // Pushing >160 ms of 32 kHz PCM triggers the latency cap instead of growing unbounded.
    for (int chunk = 0; chunk < 40; ++chunk) {
        fzgx_audio_push_ai_dma(pcm32.data(), 160u, 32000u, false);
    }
    assert(audio.status().game_pcm_buffered_frames <= (fzgx::AudioEngine::kOutputSampleRate * 160u / 1000u));
    assert(audio.status().game_pcm_overruns >= 1u);
    fzgx_audio_clear_ai_dma();
    assert(audio.status().game_pcm_buffered_frames == 0u);

    // 1b. Regression: after a single loading hitch causes an underrun, steady 59.94 Hz
    //     pushes drained by 1024-frame (21.3 ms) or 2048-frame (42.7 ms) SDL3 callbacks must
    //     re-prime cleanly with zero subsequent underruns (guards against kReprimeFrames < callback chunk).
    for (const size_t cb_frames : {size_t{1024}, size_t{2048}}) {
        std::vector<float> mix_out(cb_frames * 2, 0.0f);
        // Prime with 5 video frames (~83 ms), then drain to force 1 loading-hitch underrun.
        for (int f = 0; f < 5; ++f) {
            for (int c = 0; c < 3; ++c) {
                audio.push_game_pcm(pcm32.data(), 160u, 32000u, false);
            }
        }
        for (int cb = 0; cb < 5; ++cb) {
            audio.mix_frames(mix_out.data(), cb_frames);
        }
        const uint64_t hitch_underruns = audio.status().game_pcm_underruns;
        assert(hitch_underruns == 1u);

        // Now simulate 120 steady 59.94 Hz video frames (~2 seconds) interleaved with
        // cb_frames audio callbacks at 48 kHz wall-clock rate.
        double audio_cb_accum = 0.0;
        uint32_t ai_frac = 0;
        uint32_t ai_accum = 0;
        for (int f = 0; f < 120; ++f) {
            ai_frac += 5339u;
            ai_accum += ai_frac / 10u;
            ai_frac %= 10u;
            while (ai_accum >= 160u) {
                ai_accum -= 160u;
                audio.push_game_pcm(pcm32.data(), 160u, 32000u, false);
            }
            audio_cb_accum += 48000.0 / 59.94006;
            while (audio_cb_accum >= static_cast<double>(cb_frames)) {
                audio_cb_accum -= static_cast<double>(cb_frames);
                audio.mix_frames(mix_out.data(), cb_frames);
            }
        }
        const auto st = audio.status();
        assert(st.game_pcm_underruns == hitch_underruns);
        assert(st.game_pcm_overruns == 0u);
        audio.clear_game_pcm();
    }

    // 2. Software AX DSP mixer produces silent output when no voices are active,
    //    and routes AuxA wet returns into the main stereo mix when an AuxA callback is registered.
    std::array<int16_t, 160 * 2> ax_out{};
    ax_out.fill(1234);
    fzgx_ax_mix_frame(ax_out.data());
    for (int16_t s : ax_out) {
        assert(s == 0);
    }
    {
        struct TestAuxData { int32_t* l; int32_t* r; int32_t* s; };
        auto aux_cb = [](void* data, void*) {
            auto* d = static_cast<TestAuxData*>(data);
            for (int i = 0; i < 160; ++i) {
                d->l[i] = 1000;
                d->r[i] = -2000;
            }
        };
        __AXAuxInit();
        AXRegisterAuxACallback(aux_cb, nullptr);
        // Step through the 3-slot AXAux ring (CPU write -> DSP read).
        for (int step = 0; step < 3; ++step) {
            __AXProcessAux();
            fzgx_ax_mix_frame(ax_out.data());
        }
        assert(ax_out[0] == 1000 && ax_out[1] == -2000);
        AXRegisterAuxACallback(nullptr, nullptr);
    }

    // 3. Sofdec FMV bridge hooks round-trip
    bool opened = false;
    bool paused = false;
    std::string opened_path;
    fzgx::bind_sofdec_hooks(fzgx::SofdecBridgeHooks{
        .open = [&](const char* path) {
            opened = true;
            opened_path = path ? path : "";
            return true;
        },
        .close = [&]() { opened = false; },
        .pause = [&](bool p) { paused = p; },
        .is_playing = [&]() { return opened; },
        .is_paused = [&]() { return paused; },
        .get_info = [&](uint32_t* w, uint32_t* h, int32_t* cur, int32_t* total) {
            if (w) *w = 640u;
            if (h) *h = 448u;
            if (cur) *cur = 42;
            if (total) *total = 600;
            return opened;
        },
    });
    fzgx_movie_module_install_sofdec_bridge();
    assert(fzgx_av_sofdec_open("/movie/opening.sfd"));
    assert(opened && opened_path == "/movie/opening.sfd");
    assert(fzgx_av_sofdec_is_playing());
    fzgx_av_sofdec_pause(true);
    assert(fzgx_av_sofdec_is_paused());
    uint32_t mw = 0, mh = 0;
    int32_t mcur = 0, mtotal = 0;
    assert(fzgx_av_sofdec_get_info(&mw, &mh, &mcur, &mtotal));
    assert(mw == 640u && mh == 448u && mcur == 42 && mtotal == 600);
    fzgx_av_sofdec_close();
    assert(!fzgx_av_sofdec_is_playing());
    fzgx::bind_sofdec_hooks({});

    // 4. Hor+ widescreen aspect ratio propagation into main_rel's get_aspect_ratio() & screen_is_wide()
    fzgx::set_video_display_params(21.0f / 9.0f, true, 2560u, 1080u);
    assert(std::fabs(fzgx_video_get_aspect_ratio() - (21.0f / 9.0f)) < 1e-4f);
    assert(fzgx_video_hor_plus_enabled());
    assert(fzgx_video_get_internal_width() == 2560u && fzgx_video_get_internal_height() == 1080u);
    assert(std::fabs(::get_aspect_ratio() - (21.0f / 9.0f)) < 1e-4f);
    assert(::screen_is_wide() == 1);
    fzgx::set_video_display_params(4.0f / 3.0f, false, 640u, 480u);
    assert(std::fabs(::get_aspect_ratio() - (4.0f / 3.0f)) < 1e-4f);
    assert(::screen_is_wide() == 0);

    // 5. >60 FPS render-frame interpolation (3D interpolated, 2D ortho preserved)
    fzgx::GxStateProcessor gx;
    const auto p = fzgx::gx_make_perspective_mtx(55.0f, 16.0f / 9.0f, 0.1f, 1000.0f);
    const auto o = fzgx::gx_make_ortho_mtx(0.0f, 480.0f, 0.0f, 640.0f, 0.0f, 1.0f);

    auto submit_test_frame = [&](float x_3d, float x_2d) {
        gx.begin_frame(1280, 720, 16.0f / 9.0f, false);
        // 3D draw (item 0)
        gx.set_projection(p.data(), false);
        float mv3d[12] = {1, 0, 0, x_3d, 0, 1, 0, 0, 0, 0, 1, -10.0f};
        gx.load_pos_mtx(0, mv3d);
        gx.set_current_mtx(0);
        gx.begin_primitive(0x90u, true, false);
        gx.push_vertex({{0, 0, 0}, {}, {1, 1, 1, 1}, {}, {}});
        gx.push_vertex({{1, 0, 0}, {}, {1, 1, 1, 1}, {}, {}});
        gx.push_vertex({{0, 1, 0}, {}, {1, 1, 1, 1}, {}, {}});
        gx.end_primitive();
        // 2D ortho draw (item 1)
        gx.set_projection(o.data(), true);
        float mv2d[12] = {1, 0, 0, x_2d, 0, 1, 0, 0, 0, 0, 1, 0};
        gx.load_pos_mtx(0, mv2d);
        gx.begin_primitive(0x90u, true, false);
        gx.push_vertex({{0, 0, 0}, {}, {1, 1, 1, 1}, {}, {}});
        gx.push_vertex({{10, 0, 0}, {}, {1, 1, 1, 1}, {}, {}});
        gx.push_vertex({{0, 10, 0}, {}, {1, 1, 1, 1}, {}, {}});
        gx.end_primitive();
        gx.end_frame();
    };

    submit_test_frame(10.0f, 100.0f);
    submit_test_frame(20.0f, 200.0f);
    const auto mid = gx.build_interpolated_frame(0.5f);
    assert(mid.items.size() == 2);
    // 3D modelview translation X should be halfway between 10 and 20 -> 15
    assert(std::fabs(mid.items[0].draw.modelview[12] - 15.0f) < 1e-4f);
    // 2D ortho modelview translation X should stay at current frame (200), not smeared
    assert(std::fabs(mid.items[1].draw.modelview[12] - 200.0f) < 1e-4f);

    fzgx::bind_platform_services(nullptr, nullptr, nullptr, nullptr);
}

void test_asset_extraction_and_extracted_mount(const std::filesystem::path& tmp) {
    auto build_iso = [&](const std::filesystem::path& out_path,
                         const char* game_id,
                         const char* title,
                         const std::string& tpl_payload,
                         const std::string& track_payload) {
        std::vector<uint8_t> iso(0x2000, 0);
        std::memcpy(iso.data() + 0x00, game_id, 6);
        write_be32(iso.data() + 0x1C, fzgx::kGameCubeMagic);
        std::memcpy(iso.data() + 0x20, title, std::strlen(title));
        write_be32(iso.data() + 0x424, 0x0500);

        // FST: 5 entries:
        // 0: root
        // 1: dir "stage" (next=3)
        // 2: file "st01.tpl.lz"
        // 3: dir "data" (next=5)
        // 4: file "track.dat"
        const uint32_t entry_count = 5;
        const uint32_t fst_off = 0x500;
        const std::string strs = std::string("stage\0st01.tpl.lz\0data\0track.dat\0", 33);
        const uint32_t fst_size = entry_count * 12 + static_cast<uint32_t>(strs.size());
        write_be32(iso.data() + 0x428, fst_size);

        iso[fst_off + 0] = 1;
        write_be32(iso.data() + fst_off + 8, entry_count);

        iso[fst_off + 12 + 0] = 1;
        write_be24(iso.data() + fst_off + 12 + 1, 0); // "stage"
        write_be32(iso.data() + fst_off + 12 + 4, 0);
        write_be32(iso.data() + fst_off + 12 + 8, 3);

        iso[fst_off + 24 + 0] = 0;
        write_be24(iso.data() + fst_off + 24 + 1, 6); // "st01.tpl.lz"
        write_be32(iso.data() + fst_off + 24 + 4, 0x0800);
        write_be32(iso.data() + fst_off + 24 + 8, static_cast<uint32_t>(tpl_payload.size()));

        iso[fst_off + 36 + 0] = 1;
        write_be24(iso.data() + fst_off + 36 + 1, 18); // "data"
        write_be32(iso.data() + fst_off + 36 + 4, 0);
        write_be32(iso.data() + fst_off + 36 + 8, 5);

        iso[fst_off + 48 + 0] = 0;
        write_be24(iso.data() + fst_off + 48 + 1, 23); // "track.dat"
        write_be32(iso.data() + fst_off + 48 + 4, 0x0A00);
        write_be32(iso.data() + fst_off + 48 + 8, static_cast<uint32_t>(track_payload.size()));

        std::memcpy(iso.data() + fst_off + entry_count * 12, strs.data(), strs.size());
        std::memcpy(iso.data() + 0x0800, tpl_payload.data(), tpl_payload.size());
        std::memcpy(iso.data() + 0x0A00, track_payload.data(), track_payload.size());

        std::ofstream out(out_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(iso.data()), static_cast<std::streamsize>(iso.size()));
    };

    const auto root = tmp / "extract_test";
    std::filesystem::create_directories(root);
    const auto gx_iso = root / "gx.iso";
    const auto ax_iso = root / "ax.iso";
    build_iso(gx_iso, "GFZE01", "F-ZERO GX", "GX_TEX_LOW", "MUTE_CITY_1");
    build_iso(ax_iso, "GFZJ8P", "F-ZERO AX", "AX_TEX_HIGHRES_2X", "AX_NON_TEX");

    fzgx::AppPaths paths{};
    paths.assets_dir = root / "assets";
    paths.assets_base_dir = paths.assets_dir / "base";
    paths.assets_arcade_hd_dir = paths.assets_dir / "arcade_hd";
    paths.assets_manifest_file = paths.assets_dir / "manifest.json";

    assert(!fzgx::has_valid_base_assets(paths));
    assert(!fzgx::has_valid_arcade_hd_assets(paths));

    std::string err;
    uint64_t progress_calls = 0;
    assert(fzgx::extract_base_game_assets(
        gx_iso, paths,
        [&](const fzgx::AssetExtractionProgress&) {
            ++progress_calls;
            return true;
        },
        &err));
    assert(progress_calls >= 2);

    fzgx::AssetManifest manifest{};
    assert(fzgx::has_valid_base_assets(paths, &manifest));
    assert(manifest.base_game_id == "GFZE01");
    assert(manifest.base_file_count == 2);

    assert(fzgx::extract_arcade_hd_assets(ax_iso, paths, {}, &err));
    assert(fzgx::has_valid_arcade_hd_assets(paths, &manifest));
    assert(manifest.arcade_game_id == "GFZJ8P");
    assert(manifest.arcade_file_count == 1); // Only .tpl.lz extracted, not track.dat

    // Mount extracted base + arcade HD overlay
    fzgx::DiscImage disc;
    assert(disc.mount_extracted(paths.assets_base_dir, paths.assets_arcade_hd_dir, {}, &err,
                                manifest.base_game_id, manifest.base_internal_title));
    assert(disc.is_extracted_mount());

    std::vector<uint8_t> bytes;
    bool from_overlay = false;
    assert(disc.read_file("stage/st01.tpl.lz", bytes, &from_overlay));
    assert(from_overlay);
    assert(std::string(bytes.begin(), bytes.end()) == "AX_TEX_HIGHRES_2X");

    assert(disc.read_file("data/track.dat", bytes, &from_overlay));
    assert(!from_overlay);
    assert(std::string(bytes.begin(), bytes.end()) == "MUTE_CITY_1");

    // Verify logical read + effective_size over synthetic FST offsets (DVD SDK path)
    const int32_t tpl_en = disc.entry_number("/stage/ST01.tpl.lz");
    assert(tpl_en > 0);
    const fzgx::FstEntry* tpl_entry = disc.entry_at(tpl_en);
    assert(tpl_entry != nullptr);
    assert(disc.effective_size(*tpl_entry) == 17);
    char logical_buf[17]{};
    assert(disc.read_logical(tpl_entry->offset, logical_buf, sizeof(logical_buf)));
    assert(std::memcmp(logical_buf, "AX_TEX_HIGHRES_2X", 17) == 0);

    // Mod override takes precedence over Arcade HD
    const auto mod_dir = root / "mods";
    std::filesystem::create_directories(mod_dir / "stage");
    {
        std::ofstream m(mod_dir / "stage" / "st01.tpl.lz", std::ios::binary);
        m << "CUSTOM_MOD_TEX";
    }
    assert(disc.mount_extracted(paths.assets_base_dir, paths.assets_arcade_hd_dir, mod_dir, &err));
    assert(disc.read_file("stage/st01.tpl.lz", bytes, &from_overlay));
    assert(from_overlay);
    assert(std::string(bytes.begin(), bytes.end()) == "CUSTOM_MOD_TEX");

    // Toggling Arcade HD off reverts to base GameCube texture
    assert(disc.mount_extracted(paths.assets_base_dir, {}, {}, &err));
    assert(disc.read_file("stage/st01.tpl.lz", bytes, &from_overlay));
    assert(!from_overlay);
    assert(std::string(bytes.begin(), bytes.end()) == "GX_TEX_LOW");
}

void test_gx_live_texture_rebind_invalidation() {
    fzgx::GxStateProcessor gx;
    std::vector<uint8_t> buf(64 * 64 * 2, 0x80u);

    // Register initial texture (e.g. opaque boot logo) at handle 7
    gx.register_texture(7, buf.data(), 32, 16, static_cast<uint32_t>(fzgx::GxTexFmt::RGB5A3), true);
    fzgx::GxStateProcessor::LiveTextureDesc d0{};
    assert(gx.lookup_texture(7, d0));
    assert(d0.width == 32 && d0.height == 16 && d0.generation > 0);

    // Fast path (GXLoadTexObjPreLoaded) with unchanged metadata does not bump generation
    gx.register_texture(7, buf.data(), 32, 16, static_cast<uint32_t>(fzgx::GxTexFmt::RGB5A3), false);
    fzgx::GxStateProcessor::LiveTextureDesc d1{};
    assert(gx.lookup_texture(7, d1));
    assert(d1.generation == d0.generation);

    // Reusing the same heap buffer/handle for a different-sized texture bumps generation
    gx.register_texture(7, buf.data(), 16, 8, static_cast<uint32_t>(fzgx::GxTexFmt::RGB5A3), true);
    fzgx::GxStateProcessor::LiveTextureDesc d2{};
    assert(gx.lookup_texture(7, d2));
    assert(d2.width == 16 && d2.height == 8);
    assert(d2.generation > d1.generation);

    // Explicit re-init (GXInitTexObj) on the same handle/dims bumps generation without dereferencing pixels
    uint8_t tiny_buf[1] = {0};
    gx.register_texture(8, tiny_buf, 128, 128, static_cast<uint32_t>(fzgx::GxTexFmt::RGBA8), true);
    gx.register_texture(7, buf.data(), 16, 8, static_cast<uint32_t>(fzgx::GxTexFmt::RGB5A3), true);
    fzgx::GxStateProcessor::LiveTextureDesc d3{};
    assert(gx.lookup_texture(7, d3));
    assert(d3.generation > d2.generation);

    // Subsequent fast-path bind (GXLoadTexObjPreLoaded) keeps generation stable
    gx.register_texture(7, buf.data(), 16, 8, static_cast<uint32_t>(fzgx::GxTexFmt::RGB5A3), false);
    fzgx::GxStateProcessor::LiveTextureDesc d4{};
    assert(gx.lookup_texture(7, d4));
    assert(d4.generation == d3.generation);

    // TLUT loads with identical palette bytes keep tlut_generation stable; modified bytes bump it
    std::vector<uint8_t> tlut_bytes(32, 0xABu);
    gx.register_tlut_data(3, tlut_bytes.data(), 16);
    auto load_tlut_bp = [&](uint16_t tmem_off) {
        std::vector<uint8_t> bp;
        auto push_bp = [&](uint8_t reg, uint32_t val) {
            bp.push_back(0x61u);
            bp.push_back(reg);
            bp.push_back(static_cast<uint8_t>((val >> 16) & 0xFFu));
            bp.push_back(static_cast<uint8_t>((val >> 8) & 0xFFu));
            bp.push_back(static_cast<uint8_t>(val & 0xFFu));
        };
        push_bp(0x64u, 3u);
        push_bp(0x65u, static_cast<uint32_t>(tmem_off & 0x3FFu) | (1u << 10));
        gx.submit_fifo_bytes(bp, nullptr);
    };
    load_tlut_bp(0x10u);
    fzgx::GxStateProcessor::LiveTlutDesc t0{}, t1{}, t2{};
    assert(gx.lookup_tlut(0x10u, t0) && t0.generation > 0);
    load_tlut_bp(0x10u);
    assert(gx.lookup_tlut(0x10u, t1) && t1.generation == t0.generation);
    tlut_bytes[0] ^= 0xFFu;
    load_tlut_bp(0x10u);
    assert(gx.lookup_tlut(0x10u, t2) && t2.generation > t1.generation);
}

void test_gx_initial_clear_and_pnmtxidx() {
    fzgx::GxStateProcessor gx;

    // Default initial clear alpha is 0.0 (matching GameCube GXSetCopyClear({0,0,0,0}))
    gx.begin_frame(640, 480, 4.0f / 3.0f, false);
    gx.end_frame();
    const auto f0 = gx.completed_frame();
    assert(f0.initial_clear_rgba[3] == 0.0f);

    // Load two distinct bone position matrices into slots 0 (+10, 0, 0) and 1 (0, +20, 0)
    const float m0[12] = {1, 0, 0, 10, 0, 1, 0, 0, 0, 0, 1, 0};
    const float m1[12] = {1, 0, 0, 0, 0, 1, 0, 20, 0, 0, 1, 0};
    gx.load_pos_mtx(0, m0);
    gx.load_pos_mtx(1, m1);

    gx.begin_frame(640, 480, 4.0f / 3.0f, false);
    std::vector<uint8_t> fifo;
    auto push_be16 = [&](uint16_t v) {
        fifo.push_back(static_cast<uint8_t>(v >> 8));
        fifo.push_back(static_cast<uint8_t>(v & 0xFF));
    };
    auto push_be32 = [&](uint32_t v) {
        fifo.push_back(static_cast<uint8_t>(v >> 24));
        fifo.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        fifo.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        fifo.push_back(static_cast<uint8_t>(v & 0xFF));
    };
    auto push_f32 = [&](float f) {
        uint32_t u = 0;
        std::memcpy(&u, &f, 4);
        push_be32(u);
    };
    // CP VCD_LO (0x50): PNMTXIDX enabled (bit 0) + POS direct (bits 9..10 = 1)
    fifo.push_back(0x08); fifo.push_back(0x50); push_be32(1u | (1u << 9));
    // CP VAT_A[0] (0x70): POS_CNT=3 (bit 0), POS_TYPE=F32 (4 << 1)
    fifo.push_back(0x08); fifo.push_back(0x70); push_be32(1u | (4u << 1));
    // GX_TRIANGLES (0x90), 3 vertices: v0 uses slot 0 (idx 0), v1 uses slot 1 (idx 3), v2 uses slot 1 (idx 3)
    fifo.push_back(0x90); push_be16(3);
    fifo.push_back(0); push_f32(1.0f); push_f32(2.0f); push_f32(3.0f);
    fifo.push_back(3); push_f32(1.0f); push_f32(2.0f); push_f32(3.0f);
    fifo.push_back(3); push_f32(4.0f); push_f32(5.0f); push_f32(6.0f);

    std::string err;
    assert(gx.submit_fifo_bytes(fifo, &err));
    gx.end_frame();
    const auto f1 = gx.completed_frame();
    assert(f1.vertices.size() == 3);
    assert(std::fabs(f1.vertices[0].pos[0] - 11.0f) < 1e-4f && std::fabs(f1.vertices[0].pos[1] - 2.0f) < 1e-4f);
    assert(std::fabs(f1.vertices[1].pos[0] - 1.0f) < 1e-4f && std::fabs(f1.vertices[1].pos[1] - 22.0f) < 1e-4f);
    assert(std::fabs(f1.vertices[2].pos[0] - 4.0f) < 1e-4f && std::fabs(f1.vertices[2].pos[1] - 25.0f) < 1e-4f);
}

void test_gx_texmtx_texgen_and_draw_coalescing() {
    fzgx::GxStateProcessor gx;
    gx.begin_frame(640, 480, 4.0f / 3.0f, false);

    std::vector<uint8_t> fifo;
    auto push_be16 = [&](uint16_t v) {
        fifo.push_back(static_cast<uint8_t>(v >> 8));
        fifo.push_back(static_cast<uint8_t>(v & 0xFF));
    };
    auto push_be32 = [&](uint32_t v) {
        fifo.push_back(static_cast<uint8_t>(v >> 24));
        fifo.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        fifo.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        fifo.push_back(static_cast<uint8_t>(v & 0xFF));
    };
    auto push_f32 = [&](float f) {
        uint32_t u = 0;
        std::memcpy(&u, &f, 4);
        push_be32(u);
    };
    auto push_xf = [&](uint16_t addr, const std::vector<uint32_t>& vals) {
        fifo.push_back(0x10);
        push_be16(static_cast<uint16_t>(vals.size() - 1));
        push_be16(addr);
        for (uint32_t v : vals) push_be32(v);
    };
    auto f32_bits = [](float f) -> uint32_t {
        uint32_t u = 0;
        std::memcpy(&u, &f, 4);
        return u;
    };

    // Load GX_TEXMTX0 (id=30, XF addr=120): horizontal mirror u' = 1 - u, v' = v (bg_common starter countdown)
    push_xf(120, {
        f32_bits(-1.0f), f32_bits(0.0f), f32_bits(0.0f), f32_bits(1.0f),
        f32_bits(0.0f),  f32_bits(1.0f), f32_bits(0.0f), f32_bits(0.0f),
        f32_bits(0.0f),  f32_bits(0.0f), f32_bits(1.0f), f32_bits(0.0f),
    });
    // Load GX_TEXMTX1 (id=33, XF addr=132): 2x4 mask transform u1 = 0.5*u0 + 0.25, v1 = 0.5*v0 + 0.1 (sprite_load_mask_stage)
    push_xf(132, {
        f32_bits(0.5f), f32_bits(0.0f), f32_bits(0.0f), f32_bits(0.25f),
        f32_bits(0.0f), f32_bits(0.5f), f32_bits(0.0f), f32_bits(0.10f),
    });
    // NUMTEX = 2
    push_xf(0x103F, {2u});
    // TEX0 (0x1040): MTX2x4 (proj=0), AB11 (form=0), regular (type=0), sourcerow=5 (GX_TG_TEX0)
    push_xf(0x1040, {5u << 7});
    // TEX1 (0x1041): MTX2x4 (proj=0), AB11 (form=0), regular (type=0), sourcerow=5 (GX_TG_TEX0)
    push_xf(0x1041, {5u << 7});
    // MATIDX_A (0x1018): PNMTX0=0, TEX0=30 (GX_TEXMTX0), TEX1=33 (GX_TEXMTX1)
    push_xf(0x1018, {(30u << 6) | (33u << 12)});

    // CP VCD_LO: POS direct (1 << 9); VCD_HI: TEX0 direct (1 << 0)
    fifo.push_back(0x08); fifo.push_back(0x50); push_be32(1u << 9);
    fifo.push_back(0x08); fifo.push_back(0x60); push_be32(1u);
    // CP VAT_A[0]: POS_CNT=3 (1), POS_TYPE=F32 (4<<1), TEX0_CNT=2 (1<<21), TEX0_TYPE=F32 (4<<22)
    fifo.push_back(0x08); fifo.push_back(0x70); push_be32(1u | (4u << 1) | (1u << 21) | (4u << 22));

    // Emit two consecutive GX_TRIANGLES with identical state -> should coalesce into 1 draw with 6 indices.
    for (int tri = 0; tri < 2; ++tri) {
        fifo.push_back(0x90); push_be16(3);
        push_f32(0.0f); push_f32(0.0f); push_f32(0.0f); push_f32(0.2f); push_f32(0.4f);
        push_f32(1.0f); push_f32(0.0f); push_f32(0.0f); push_f32(0.8f); push_f32(0.4f);
        push_f32(0.0f); push_f32(1.0f); push_f32(0.0f); push_f32(0.2f); push_f32(0.9f);
    }

    std::string err;
    assert(gx.submit_fifo_bytes(fifo, &err));
    gx.end_frame();
    const auto f = gx.completed_frame();
    // Coalesced into 1 draw call of 6 indices
    assert(f.items.size() == 1);
    assert(f.items[0].draw.index_count == 6);
    assert(f.vertices.size() == 6);
    // uv0 mirrored: (0.2, 0.4) -> (0.8, 0.4)
    assert(std::fabs(f.vertices[0].uv0[0] - 0.8f) < 1e-4f);
    assert(std::fabs(f.vertices[0].uv0[1] - 0.4f) < 1e-4f);
    // uv1 generated from TEX0 via TEXMTX1: (0.2, 0.4) -> (0.35, 0.30)
    assert(std::fabs(f.vertices[0].uv1[0] - 0.35f) < 1e-4f);
    assert(std::fabs(f.vertices[0].uv1[1] - 0.30f) < 1e-4f);
}

void test_preinstalled_shader_presets(const std::filesystem::path& tmp) {
    const auto presets = fzgx::preinstalled_shader_presets();
    assert(presets.size() == 4);

    const auto bundled_dir = fzgx::resolve_bundled_shaders_dir();
    assert(!bundled_dir.empty());

    // Every pre-installed preset and all shader passes / textures it references must exist on disk.
    for (const auto& p : presets) {
        const auto preset_path = fzgx::resolve_preinstalled_preset_path(p.id);
        assert(!preset_path.empty());
        assert(std::filesystem::exists(preset_path));

        std::ifstream in(preset_path);
        assert(in.good());
        std::string line;
        int shader_refs = 0;
        while (std::getline(in, line)) {
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = line.substr(0, eq);
            std::string val = line.substr(eq + 1);
            auto trim = [](std::string& s) {
                while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '"')) s.erase(s.begin());
                while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '"')) s.pop_back();
            };
            trim(key);
            trim(val);
            if (key.starts_with("shader") && key != "shaders") {
                const auto ref_path = preset_path.parent_path() / val;
                assert(std::filesystem::exists(ref_path));
                ++shader_refs;
            } else if (val.ends_with(".png")) {
                const auto ref_path = preset_path.parent_path() / val;
                assert(std::filesystem::exists(ref_path));
            }
        }
        assert(shader_refs >= 2);
    }

    // Default config starts new players on NewPixie-CRT via librashader.
    fzgx::AppConfig cfg = fzgx::make_default_config();
    assert(cfg.shader_backend == fzgx::ShaderBackendMode::Librashader);
    assert(cfg.librashader_preset_id == "newpixie-crt-highres");

    // High-res preset auto-configures minimum 2x supersampled internal res and disables FSR.
    cfg.internal_resolution_scale = 1;
    cfg.fsr_enabled = true;
    assert(fzgx::select_preinstalled_librashader_preset(cfg, "crt-hyllian-highres"));
    {
        const auto pipe = fzgx::resolve_effective_shader_pipeline(cfg);
        assert(!pipe.force_480p_input);
        assert(pipe.effective_internal_scale == 2);
        assert(pipe.internal_scale_managed);
        assert(!pipe.effective_fsr_enabled);
        assert(pipe.fsr_managed);
        assert(!pipe.summary.empty());
    }

    // High-res preset preserves higher user internal resolution (e.g. 4x).
    cfg.internal_resolution_scale = 4;
    {
        const auto pipe = fzgx::resolve_effective_shader_pipeline(cfg);
        assert(!pipe.force_480p_input);
        assert(pipe.effective_internal_scale == 4);
        assert(!pipe.internal_scale_managed);
        assert(!pipe.effective_fsr_enabled);
    }

    // Composite preset forces 480p regardless of user's 4x setting.
    assert(fzgx::select_preinstalled_librashader_preset(cfg, "crtsim-composite"));
    {
        const auto pipe = fzgx::resolve_effective_shader_pipeline(cfg);
        assert(pipe.force_480p_input);
        assert(pipe.effective_internal_scale == 1);
        assert(pipe.internal_scale_managed);
        assert(!pipe.effective_fsr_enabled);
    }

    // Config JSON round-trip preserves librashader_preset_id.
    const auto cfg_path = tmp / "shader_preset_cfg.json";
    assert(fzgx::save_config(cfg_path, cfg));
    fzgx::AppConfig loaded;
    assert(fzgx::load_config(cfg_path, loaded));
    assert(loaded.librashader_preset_id == "crtsim-composite");
    assert(loaded.shader_backend == fzgx::ShaderBackendMode::Librashader);
}

void test_gx_xf_lighting() {
    fzgx::GxStateProcessor gx;
    gx.begin_frame(640, 480, 4.0f / 3.0f, false);

    std::vector<uint8_t> fifo;
    auto push_u32 = [&](uint32_t v) {
        fifo.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        fifo.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        fifo.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        fifo.push_back(static_cast<uint8_t>(v & 0xFFu));
    };
    auto push_f32 = [&](float f) {
        uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        push_u32(bits);
    };
    auto push_xf1 = [&](uint16_t addr, uint32_t val) {
        fifo.push_back(0x10u);
        push_u32(static_cast<uint32_t>(addr));
        push_u32(val);
    };
    auto push_xf_light = [&](uint32_t idx, uint32_t rgba,
                             std::array<float, 3> cos_att, std::array<float, 3> dist_att,
                             std::array<float, 3> pos, std::array<float, 3> dir) {
        fifo.push_back(0x10u);
        const uint32_t addr = 0x0600u + (idx & 7u) * 16u;
        push_u32(addr | (15u << 16)); // 16 words (count - 1 = 15)
        push_u32(0u);
        push_u32(0u);
        push_u32(0u);
        push_u32(rgba);
        for (float v : cos_att) push_f32(v);
        for (float v : dist_att) push_f32(v);
        for (float v : pos) push_f32(v);
        for (float v : dir) push_f32(v);
    };

    // NUMCOLORS = 2
    push_xf1(0x1009u, 2u);
    // AMBIENT0 = (0.2, 0.2, 0.2, 1.0) = (51, 51, 51, 255)
    push_xf1(0x100Au, 0x333333FFu);
    // AMBIENT1 = (0, 0, 0, 1)
    push_xf1(0x100Bu, 0x000000FFu);
    // MATERIAL0 = (1.0, 0.5, 0.5, 0.5) = (255, 128, 128, 128)
    push_xf1(0x100Cu, 0xFF808080u);
    // MATERIAL1 = (1.0, 1.0, 1.0, 1.0)
    push_xf1(0x100Du, 0xFFFFFFFFu);

    // Light 0 (diffuse point/spot with Casino Palace-style gentle distance attenuation: k0=1, k1=0.001, k2=0)
    push_xf_light(0u, 0xFF8000FFu, {1.0f, 0.0f, 0.0f}, {1.0f, 0.001f, 0.0f},
                  {0.0f, 1000.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    // Light 5 (high-bit mask light in bits 11..14, no attenuation, blue)
    push_xf_light(5u, 0x0000FFFFu, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f},
                  {0.0f, 10.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    // Light 7 (specular light for COLOR1: dir=(0,1,0), half-angle=(0,1,0), cos_att=(0,0,1), dist_att=(1,0,0))
    push_xf_light(7u, 0xFFFFFFFFu, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f},
                  {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f});

    // COLOR0CNTRL: mat_src=VTX(1), enable=1, mask=bit0|bit5, amb_src=REG(0), diff=CLAMP(2), attn=SPOT(attn_en=1, attn_sel=1)
    const uint32_t c0_ctrl = 1u | (1u << 1) | (1u << 2) | (2u << 7) | (1u << 9) | (1u << 10) | ((1u << 1) << 11);
    // ALPHA0CNTRL: mat_src=REG(0), enable=0 (independent alpha register sourcing, as in av_material_set_lit_channels)
    const uint32_t a0_ctrl = 0u;
    // COLOR1CNTRL: mat_src=REG(0), enable=1, mask=bit7, amb_src=REG(0), diff=NONE(0), attn=SPEC(attn_en=1, attn_sel=0)
    const uint32_t c1_ctrl = (1u << 1) | (1u << 9) | ((1u << 3) << 11);
    const uint32_t a1_ctrl = 0u;
    push_xf1(0x100Eu, c0_ctrl);
    push_xf1(0x100Fu, c1_ctrl);
    push_xf1(0x1010u, a0_ctrl);
    push_xf1(0x1011u, a1_ctrl);

    assert(gx.submit_fifo_bytes(fifo));
    const auto st = gx.decoded_state();
    assert(st.use_xf_lighting);
    assert(st.num_chans == 2u);
    assert(st.chan_ctrl[0] == c0_ctrl);
    assert(st.chan_ctrl[1] == c1_ctrl);
    assert(st.chan_ctrl[2] == a0_ctrl);
    assert(st.chan_ctrl[3] == a1_ctrl);
    assert(std::abs(st.lights[0].pos[1] - 1000.0f) < 1e-4f);
    assert(std::abs(st.lights[0].dist_att[1] - 0.001f) < 1e-6f);
    assert(std::abs(st.lights[5].color[2] - 1.0f) < 1e-4f);

    // Emit draw 1
    gx.begin_primitive(0x90u, true, false);
    gx.push_vertex({{0, 0, 0}, {0, 1, 0}, {1, 1, 1, 1}, {0, 0}, {}});
    gx.push_vertex({{1, 0, 0}, {0, 1, 0}, {1, 1, 1, 1}, {1, 0}, {}});
    gx.push_vertex({{0, 0, -1}, {0, 1, 0}, {1, 1, 1, 1}, {0, 1}, {}});
    gx.end_primitive();

    // Update Light 0 color -> must break draw coalescing via lights_gen
    fifo.clear();
    push_xf_light(0u, 0x00FF00FFu, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f},
                  {0.0f, 10.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    assert(gx.submit_fifo_bytes(fifo));
    gx.begin_primitive(0x90u, true, false);
    gx.push_vertex({{0, 0, 0}, {0, 1, 0}, {1, 1, 1, 1}, {0, 0}, {}});
    gx.push_vertex({{1, 0, 0}, {0, 1, 0}, {1, 1, 1, 1}, {1, 0}, {}});
    gx.push_vertex({{0, 0, -1}, {0, 1, 0}, {1, 1, 1, 1}, {0, 1}, {}});
    gx.end_primitive();
    gx.end_frame();

    const auto& fr = gx.completed_frame();
    assert(fr.items.size() == 2u);
    const auto& d0 = fr.items[0].draw;
    const auto& d1 = fr.items[1].draw;
    assert(d0.lights_gen != d1.lights_gen);

    // Verify CPU lighting evaluation on d0 at origin with upward normal (0, 1, 0):
    // - Light 0 at y=1000 with k1=0.001 => d_att = 1 + 0.001*1000 = 2.0 => att = 0.5, diff = 1.0 => (0.5, 0.251, 0)
    // - Light 5 at y=10 with no dist att => att = 1.0, diff = 1.0 => (0, 0, 1.0)
    // - Ambient0 = (0.2, 0.2, 0.2) => lacc = (0.7, 0.451, 1.0 [clamped])
    // - COLOR0 mat_src = VTX (1, 1, 1); ALPHA0 mat_src = REG (128/255 ~= 0.502), unlit
    // - COLOR1 specular with Light 7: dot(N, dir)=1 >= 0, dot(N, H)=1 => c_att=1 => ras1.rgb=(1,1,1)
    std::array<float, 4> ras0{}, ras1{};
    fzgx::evaluate_gx_lighting_cpu(d0, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, ras0, ras1);
    assert(std::abs(ras0[0] - 0.7f) < 0.01f);
    assert(std::abs(ras0[1] - 0.451f) < 0.01f);
    assert(std::abs(ras0[2] - 1.0f) < 0.01f);
    assert(std::abs(ras0[3] - (128.0f / 255.0f)) < 0.01f);
    assert(std::abs(ras1[0] - 1.0f) < 0.01f);
    assert(std::abs(ras1[1] - 1.0f) < 0.01f);
    assert(std::abs(ras1[2] - 1.0f) < 0.01f);

    // Back-facing normal (0, -1, 0): CLAMP diffuse => 0 light contribution (ambient only), specular => 0
    fzgx::evaluate_gx_lighting_cpu(d0, {0.0f, 0.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, ras0, ras1);
    assert(std::abs(ras0[0] - 0.2f) < 0.01f);
    assert(std::abs(ras0[1] - 0.2f) < 0.01f);
    assert(std::abs(ras0[2] - 0.2f) < 0.01f);
    assert(std::abs(ras1[0] - 0.0f) < 0.01f);
}

void test_perf_logger(const std::filesystem::path& tmp) {
    using namespace fzgx;

    // 1. Stats math: 98 steady 16.0 ms frames + 2 spikes (30.0 ms, 40.0 ms)
    std::vector<PerfFrameSample> samples;
    samples.reserve(100);
    for (int i = 0; i < 100; ++i) {
        PerfFrameSample s{};
        s.frame_index = static_cast<uint64_t>(i + 1);
        s.elapsed_seconds = static_cast<double>(i) * 0.016;
        s.game_frame = static_cast<uint32_t>(i + 1);
        s.mode = 5;
        s.submode = 2;
        s.frame_ms = (i == 50) ? 30.0f : (i == 99 ? 40.0f : 16.0f);
        s.sim_ms = 4.0f;
        s.input_poll_ms = 0.2f;
        s.render_wait_ms = 8.0f;
        s.render_record_ms = 2.0f;
        s.present_ms = 1.0f;
        s.input_to_present_ms = (i == 99) ? 20.0f : 10.0f;
        s.event_to_present_ms = (i % 10 == 0) ? 14.0f : -1.0f;
        s.gx_draws = 120;
        s.gx_verts = 6400;
        s.gx_efb_copies = 1;
        samples.push_back(s);
    }

    const PerfStats st = compute_perf_stats(samples, 25.0f);
    assert(st.sample_count == 100u);
    assert(st.spike_count == 2u);
    assert(std::abs(st.p50_frame_ms - 16.0f) < 0.01f);
    assert(std::abs(st.p99_frame_ms - 30.0f) < 0.01f);
    assert(std::abs(st.max_frame_ms - 40.0f) < 0.01f);
    assert(std::abs(st.one_percent_low_fps - (1000.0f / 30.0f)) < 0.1f);
    assert(std::abs(st.point_one_percent_low_fps - (1000.0f / 40.0f)) < 0.1f);
    assert(std::abs(st.avg_sim_ms - 4.0f) < 0.01f);
    assert(std::abs(st.avg_render_wait_ms - 8.0f) < 0.01f);
    assert(std::abs(st.avg_input_to_present_ms - 10.1f) < 0.01f);
    assert(std::abs(st.max_input_to_present_ms - 20.0f) < 0.01f);
    assert(st.event_sample_count == 10u);
    assert(std::abs(st.avg_event_to_present_ms - 14.0f) < 0.01f);
    assert(std::abs(st.max_event_to_present_ms - 14.0f) < 0.01f);

    // 2. PerfLogger CSV write, rolling window cap, threshold update, and summary footer
    PerfLogger logger;
    logger.set_spike_threshold_ms(25.0f);
    const auto csv_path = tmp / "perf_logs" / "test_session.csv";
    PerfSessionMetadata meta{};
    meta.build_sha = "testsha";
    meta.gpu_name = "TestGPU";
    meta.present_mode = "FIFO";
    meta.shader_mode = "BuiltinCrt";
    meta.internal_width = 1280;
    meta.internal_height = 960;
    meta.swapchain_width = 1920;
    meta.swapchain_height = 1080;
    meta.target_fps = 60;
    std::string err;
    assert(logger.start_logging(csv_path, meta, &err));
    assert(logger.is_logging());

    for (const auto& s : samples) {
        logger.record_frame(s);
    }
    assert(logger.session_frame_count() == 100u);
    assert(logger.session_spike_count() == 2u);
    assert(logger.rolling_spike_count() == 2u);

    logger.set_spike_threshold_ms(35.0f);
    assert(logger.rolling_spike_count() == 1u);
    assert(logger.session_spike_count() == 1u);

    const PerfStats final_st = logger.stop_logging();
    assert(!logger.is_logging());
    assert(final_st.sample_count == 100u);
    assert(final_st.spike_count == 1u); // threshold updated to 35 ms -> only 40 ms is a spike

    std::ifstream in(csv_path);
    assert(in.is_open());
    std::string line;
    size_t line_count = 0;
    bool saw_header = false;
    bool saw_summary = false;
    while (std::getline(in, line)) {
        ++line_count;
        if (line.rfind("frame_idx,elapsed_s,", 0) == 0) saw_header = true;
        if (line.rfind("# SUMMARY ", 0) == 0) saw_summary = true;
    }
    assert(saw_header);
    assert(saw_summary);
    // 1 meta line + 1 header line + 100 data rows + 1 summary line
    assert(line_count == 103u);

    // 3. Config persistence for performance settings
    AppConfig cfg = make_default_config();
    cfg.show_detailed_perf_hud = true;
    cfg.perf_logging_enabled = true;
    cfg.perf_spike_threshold_ms = 18.5f;
    const auto cfg_path = tmp / "perf_cfg.json";
    assert(save_config(cfg_path, cfg, &err));
    AppConfig loaded{};
    assert(load_config(cfg_path, loaded, &err));
    assert(loaded.show_detailed_perf_hud == true);
    assert(loaded.perf_logging_enabled == true);
    assert(std::abs(loaded.perf_spike_threshold_ms - 18.5f) < 0.001f);
}

void test_gx_tex_samplers_and_8_texmaps() {
    auto& gx = fzgx::global_gx_state();
    gx.reset_state();
    gx.begin_frame(640, 480, 4.0f / 3.0f, false);

    auto push_bp = [&](uint32_t reg) {
        gx.write_fifo_u8(0x61u);
        gx.write_fifo_be32(reg);
    };
    auto push_cp = [&](uint8_t reg, uint32_t val) {
        gx.write_fifo_u8(0x08u);
        gx.write_fifo_u8(reg);
        gx.write_fifo_be32(val);
    };
    auto push_xf = [&](uint16_t addr, uint32_t val) {
        gx.write_fifo_u8(0x10u);
        gx.write_fifo_be16(0u);
        gx.write_fifo_be16(addr);
        gx.write_fifo_be32(val);
    };

    // 1. Decode SETMODE0 / SETMODE1 / SETIMAGE3 on texmaps 0..7 (both 0x80..0x97 and 0xA0..0xB7).
    // Map 0: Clamp S, Mirror T, mag=NEAR (0), min=LIN_MIP_LIN (6), lod_bias=-1.5 (-48), max_aniso=2 (4x)
    const uint32_t mode0_m0 = (0x80u << 24) | 0u | (2u << 2) | (0u << 4) | (6u << 5) |
                              ((static_cast<uint32_t>(static_cast<uint8_t>(static_cast<int8_t>(-48)))) << 9) |
                              (2u << 19);
    const uint32_t mode1_m0 = (0x84u << 24) | 16u | (64u << 8); // min_lod=1.0, max_lod=4.0
    const uint32_t img3_m0  = (0x94u << 24) | 42u;
    push_bp(mode0_m0);
    push_bp(mode1_m0);
    push_bp(img3_m0);

    // Map 5 (0xA1 / 0xA5 / 0xB5): Repeat S, Clamp T, mag=LINEAR (1), min=NEAR_MIP_NEAR (1), lod_bias=+0.5 (+16)
    const uint32_t mode0_m5 = (0xA1u << 24) | 1u | (0u << 2) | (1u << 4) | (1u << 5) | (16u << 9);
    const uint32_t mode1_m5 = (0xA5u << 24) | 8u | (32u << 8); // min_lod=0.5, max_lod=2.0
    const uint32_t img3_m5  = (0xB5u << 24) | 77u;
    push_bp(mode0_m5);
    push_bp(mode1_m5);
    push_bp(img3_m5);

    // Map 7 (0xA3 / 0xB7): Mirror S, Repeat T, mag=NEAR (0), min=NEAR (0)
    const uint32_t mode0_m7 = (0xA3u << 24) | 2u | (1u << 2) | (0u << 4) | (0u << 5);
    const uint32_t img3_m7  = (0xB7u << 24) | 99u;
    push_bp(mode0_m7);
    push_bp(img3_m7);

    gx.flush_fifo_commands();
    const auto st = gx.decoded_state();
    assert(st.bound_tex[0] == 42);
    assert(st.bound_tex[5] == 77);
    assert(st.bound_tex[7] == 99);

    assert(st.tex_samplers[0].has_mode0);
    assert(st.tex_samplers[0].wrap_s == fzgx::GxWrapMode::Clamp);
    assert(st.tex_samplers[0].wrap_t == fzgx::GxWrapMode::Mirror);
    assert(st.tex_samplers[0].mag_nearest == true);
    assert(st.tex_samplers[0].min_nearest == false);
    assert(st.tex_samplers[0].mip_mode == 2u);
    assert(st.tex_samplers[0].max_aniso == 2u);
    assert(std::fabs(st.tex_samplers[0].lod_bias - (-1.5f)) < 1e-4f);
    assert(std::fabs(st.tex_samplers[0].min_lod - 1.0f) < 1e-4f);
    assert(std::fabs(st.tex_samplers[0].max_lod - 4.0f) < 1e-4f);

    assert(st.tex_samplers[5].has_mode0);
    assert(st.tex_samplers[5].wrap_s == fzgx::GxWrapMode::Repeat);
    assert(st.tex_samplers[5].wrap_t == fzgx::GxWrapMode::Clamp);
    assert(st.tex_samplers[5].mag_nearest == false);
    assert(st.tex_samplers[5].min_nearest == true);
    assert(st.tex_samplers[5].mip_mode == 1u);
    assert(std::fabs(st.tex_samplers[5].lod_bias - 0.5f) < 1e-4f);
    assert(std::fabs(st.tex_samplers[5].min_lod - 0.5f) < 1e-4f);
    assert(std::fabs(st.tex_samplers[5].max_lod - 2.0f) < 1e-4f);

    assert(st.tex_samplers[7].wrap_s == fzgx::GxWrapMode::Mirror);
    assert(st.tex_samplers[7].wrap_t == fzgx::GxWrapMode::Repeat);
    assert(st.tex_samplers[7].mag_nearest == true);
    assert(st.tex_samplers[7].min_nearest == true);

    // 2. Submit a triangle with all 8 direct float texture coordinates (TEX0..TEX7)
    // and verify uv0..uv7 are populated, plus verify draw coalescing splits when sampler changes.
    push_cp(0x50u, 1u << 9); // VCD_LO: POS direct
    // VCD_HI: TEX0..TEX7 direct (2 bits each = 0b01 repeated 8 times = 0x5555)
    push_cp(0x60u, 0x5555u);
    // VAT0: POS F32 XYZ (cnt=1, type=4), TEX0..7 F32 ST (cnt=1, type=4)
    push_cp(0x70u, 1u | (4u << 1) | (1u << 21) | (4u << 22)); // POS + TEX0
    push_cp(0x80u, (1u << 0) | (4u << 1) | (1u << 9) | (4u << 10) |
                   (1u << 18) | (4u << 19) | (1u << 27) | (4u << 28)); // TEX1..TEX4
    push_cp(0x90u, (1u << 5) | (4u << 6) | (1u << 14) | (4u << 15) |
                   (1u << 23) | (4u << 24)); // TEX5..TEX7
    push_xf(0x103Fu, 8u); // NUMTEXGENS = 8
    for (uint32_t t = 0; t < 8u; ++t) {
        // TEXGEN t: regular mtx, sourcerow = GX_TG_TEX0 + t (5 + t), identity mtx 60
        push_xf(static_cast<uint16_t>(0x1040u + t), (5u + t) << 7);
    }

    auto emit_tri = [&](float base_u) {
        gx.write_fifo_u8(0x90u); // GX_TRIANGLES, vtxfmt 0
        gx.write_fifo_be16(3u);
        for (int v = 0; v < 3; ++v) {
            gx.write_fifo_f32(static_cast<float>(v));
            gx.write_fifo_f32(0.0f);
            gx.write_fifo_f32(-1.0f);
            for (int t = 0; t < 8; ++t) {
                gx.write_fifo_f32(base_u + static_cast<float>(t) * 0.1f);
                gx.write_fifo_f32(static_cast<float>(t) * 0.2f);
            }
        }
    };

    emit_tri(0.05f);
    // Change map 0 wrap_s from Clamp to Repeat -> must split draw (no coalescing across sampler change)
    push_bp((0x80u << 24) | 1u | (2u << 2) | (0u << 4) | (6u << 5));
    emit_tri(0.05f);
    gx.end_frame();

    const auto& fr = gx.completed_frame();
    assert(fr.items.size() == 2u);
    assert(fr.items[0].draw.tex_samplers[0].wrap_s == fzgx::GxWrapMode::Clamp);
    assert(fr.items[1].draw.tex_samplers[0].wrap_s == fzgx::GxWrapMode::Repeat);
    assert(fr.vertices.size() == 6u);
    assert(std::fabs(fr.vertices[0].uv0[0] - 0.05f) < 1e-4f);
    assert(std::fabs(fr.vertices[0].uv2[0] - 0.25f) < 1e-4f);
    assert(std::fabs(fr.vertices[0].uv2[1] - 0.40f) < 1e-4f);
    assert(std::fabs(fr.vertices[0].uv5[0] - 0.55f) < 1e-4f);
    assert(std::fabs(fr.vertices[0].uv7[0] - 0.75f) < 1e-4f);
    assert(std::fabs(fr.vertices[0].uv7[1] - 1.40f) < 1e-4f);

    // 3. CPU TEV evaluator sampling texmap 5 and texmap 7
    fzgx::GxTevConfig tev = fzgx::make_default_tev_config(true, false);
    tev.num_stages = 2;
    tev.stages[0].tex_map = 5;
    tev.stages[0].color_in = {
        static_cast<uint8_t>(fzgx::GxTevColorArg::Zero),
        static_cast<uint8_t>(fzgx::GxTevColorArg::Zero),
        static_cast<uint8_t>(fzgx::GxTevColorArg::Zero),
        static_cast<uint8_t>(fzgx::GxTevColorArg::TexC),
    };
    tev.stages[1].tex_map = 7;
    tev.stages[1].color_in = {
        static_cast<uint8_t>(fzgx::GxTevColorArg::Zero),
        static_cast<uint8_t>(fzgx::GxTevColorArg::CPrev),
        static_cast<uint8_t>(fzgx::GxTevColorArg::TexC),
        static_cast<uint8_t>(fzgx::GxTevColorArg::Zero),
    };
    std::array<std::array<float, 4>, 8> tex8{};
    tex8.fill({1.0f, 1.0f, 1.0f, 1.0f});
    tex8[5] = {0.8f, 0.4f, 0.2f, 1.0f};
    tex8[7] = {0.5f, 0.5f, 1.0f, 1.0f};
    std::array<float, 4> out{};
    assert(fzgx::evaluate_tev_cpu_8(tev, {1.0f, 1.0f, 1.0f, 1.0f}, tex8, out));
    assert(std::fabs(out[0] - 0.4f) < 1e-4f);
    assert(std::fabs(out[1] - 0.2f) < 1e-4f);
    assert(std::fabs(out[2] - 0.2f) < 1e-4f);

    gx.reset_state();
}

void test_gx_indirect_nrm_mtx_and_logic_op() {
    auto& gx = fzgx::global_gx_state();
    gx.reset_state();
    gx.begin_frame(640, 480, 4.0f / 3.0f, false);

    auto push_bp = [&](uint32_t reg) {
        gx.write_fifo_u8(0x61u);
        gx.write_fifo_be32(reg);
    };
    auto push_xf_f32 = [&](uint16_t addr, float v) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        gx.write_fifo_u8(0x10u);
        gx.write_fifo_be16(0u);
        gx.write_fifo_be16(addr);
        gx.write_fifo_be32(bits);
    };

    // 1. Separate inverse-transpose normal matrix (XF 0x0400..0x0408 for slot 0)
    const float nrm0[9] = {
        0.5f, 0.0f, 0.0f,
        0.0f, 2.0f, 0.0f,
        0.0f, 0.0f, 1.0f,
    };
    for (uint32_t i = 0; i < 9u; ++i) {
        push_xf_f32(static_cast<uint16_t>(0x0400u + i), nrm0[i]);
    }

    // 2. Indirect texturing BP registers (matching avmaterial.c refraction setup)
    // GENMODE: 2 TEV stages (1 << 10), 1 indirect stage (1 << 16)
    push_bp((0x00u << 24) | (1u << 10) | (1u << 16));
    // IND_MTX0: offset[0][2] = -0.25 (-256), offset[1][1] = +0.25 (+256), scale_exp = 1 (raw = 18 = 0b010010)
    const uint32_t raw_exp = 18u;
    const uint32_t m0a = (0x06u << 24) | ((raw_exp & 3u) << 22);
    const uint32_t m0b = (0x07u << 24) | ((256u & 0x7FFu) << 11) | (((raw_exp >> 2) & 3u) << 22);
    const uint32_t m0c = (0x08u << 24) | (static_cast<uint32_t>(-256) & 0x7FFu) | (((raw_exp >> 4) & 3u) << 22);
    push_bp(m0a);
    push_bp(m0b);
    push_bp(m0c);
    // RAS1_SS0: ind stage 0 scale_s=2 (1/4), scale_t=1 (1/2)
    push_bp((0x25u << 24) | 2u | (1u << 4));
    // RAS1_IREF: ind stage 0 -> map=2, coord=3
    push_bp((0x27u << 24) | 2u | (3u << 3));
    // IND_CMD1 (TEV stage 1): ind_stage=0, fmt=GX_ITF_8(0), bias=GX_ITB_STU(7), mtx=GX_ITM_0(1)
    const uint32_t ind_cmd1 = (0x11u << 24) | 0u | (0u << 2) | (7u << 4) | (1u << 9);
    push_bp(ind_cmd1);

    // 3. GX_BM_LOGIC with GX_LO_INV (10), GXSetZCompLoc(FALSE), GXSetLineWidth/PointSize
    push_bp((0x41u << 24) | (1u << 1) | (1u << 3) | (1u << 4) | (10u << 12));
    push_bp((0x43u << 24) | 0u); // z_comp_loc = false
    push_bp((0x22u << 24) | 12u | (18u << 8)); // line_width=12 (2px), point_size=18 (3px)

    gx.flush_fifo_commands();
    const auto st = gx.decoded_state();
    assert(st.has_current_nrm_mtx);
    assert(std::fabs(st.current_nrm_mtx[0] - 0.5f) < 1e-5f);
    assert(std::fabs(st.current_nrm_mtx[4] - 2.0f) < 1e-5f);
    assert(st.tev.num_ind_stages == 1u);
    assert(std::fabs(st.tev.ind_mtx[0][2] - (-0.25f)) < 1e-4f);
    assert(std::fabs(st.tev.ind_mtx[0][4] - 0.25f) < 1e-4f);
    assert(st.tev.ind_scale_exp[0] == 1);
    assert(st.tev.ind_ss0 == (2u | (1u << 4)));
    assert(st.tev.ind_iref == (2u | (3u << 3)));
    assert(st.tev.stages[1].ind_cmd == (ind_cmd1 & 0x1FFFFFu));
    assert(st.blend_state.logic_enable == true);
    assert(st.blend_state.blend_enable == false);
    assert(st.blend_state.logic_op == 10u);
    assert(st.z_comp_loc == false);
    assert(st.line_width == 12u);
    assert(st.point_size == 18u);

    // Emit a draw and verify normal_mat uses the separate normal matrix (column-major)
    gx.begin_primitive(0x90u, true, false);
    gx.push_vertex({{0, 0, -1}, {0, 1, 0}, {1, 1, 1, 1}, {0, 0}, {}, {}, {}, {}, {}, {}, {}});
    gx.push_vertex({{1, 0, -1}, {0, 1, 0}, {1, 1, 1, 1}, {1, 0}, {}, {}, {}, {}, {}, {}, {}});
    gx.push_vertex({{0, 1, -1}, {0, 1, 0}, {1, 1, 1, 1}, {0, 1}, {}, {}, {}, {}, {}, {}, {}});
    gx.end_primitive();
    gx.end_frame();

    const auto& fr = gx.completed_frame();
    assert(fr.items.size() == 1u);
    assert(std::fabs(fr.items[0].draw.normal_mat[0] - 0.5f) < 1e-5f);
    assert(std::fabs(fr.items[0].draw.normal_mat[5] - 2.0f) < 1e-5f);
    assert(fr.items[0].draw.blend_state.logic_enable == true);
    assert(fr.items[0].draw.blend_state.logic_op == 10u);

    gx.reset_state();
}

void test_gx_paletted_textures_and_tlut() {
    using namespace fzgx;
    // 1. C4 (8x8 tile, 4bpp) with IA8 TLUT (big-endian: high byte = A, low byte = I)
    {
        std::vector<uint8_t> tlut = {
            0xFF, 0x10, // idx 0: A=255, I=16
            0x80, 0xF0, // idx 1: A=128, I=240
        };
        std::vector<uint8_t> src(32, 0x01u); // pixel (0,0) = idx 0, pixel (1,0) = idx 1
        std::vector<uint8_t> rgba;
        std::string err;
        assert(decode_gx_texture_paletted(src, 8, 8, GxTexFmt::C4, tlut, GxTlutFmt::IA8, rgba, &err));
        assert(rgba.size() == 8u * 8u * 4u);
        assert(rgba[0] == 0x10u && rgba[1] == 0x10u && rgba[2] == 0x10u && rgba[3] == 0xFFu);
        assert(rgba[4] == 0xF0u && rgba[5] == 0xF0u && rgba[6] == 0xF0u && rgba[7] == 0x80u);
    }

    // 2. C8 (8x4 tile, 8bpp) with RGB565 TLUT
    {
        std::vector<uint8_t> tlut = {
            0xF8, 0x00, // idx 0: pure red (R=31, G=0, B=0)
            0x07, 0xE0, // idx 1: pure green (R=0, G=63, B=0)
            0x00, 0x1F, // idx 2: pure blue (R=0, G=0, B=31)
        };
        std::vector<uint8_t> src(32, 0u);
        src[0] = 0u;
        src[1] = 1u;
        src[2] = 2u;
        std::vector<uint8_t> rgba;
        assert(decode_gx_texture_paletted(src, 8, 4, GxTexFmt::C8, tlut, GxTlutFmt::RGB565, rgba));
        assert(rgba[0] == 255u && rgba[1] == 0u && rgba[2] == 0u && rgba[3] == 255u);
        assert(rgba[4] == 0u && rgba[5] == 255u && rgba[6] == 0u && rgba[7] == 255u);
        assert(rgba[8] == 0u && rgba[9] == 0u && rgba[10] == 255u && rgba[11] == 255u);
    }

    // 3. C14X2 (4x4 tile, 14-bit big-endian index) with RGB5A3 TLUT
    {
        std::vector<uint8_t> tlut(302u * 2u, 0u);
        tlut[300u * 2u + 0u] = 0xFFu;
        tlut[300u * 2u + 1u] = 0xFFu;
        tlut[301u * 2u + 0u] = 0x40u;
        tlut[301u * 2u + 1u] = 0x0Fu;
        std::vector<uint8_t> src(32, 0u);
        src[0] = static_cast<uint8_t>((300u >> 8) | 0xC0u); // top 2 bits masked off by 0x3FFF
        src[1] = static_cast<uint8_t>(300u & 0xFFu);
        src[2] = static_cast<uint8_t>(301u >> 8);
        src[3] = static_cast<uint8_t>(301u & 0xFFu);
        std::vector<uint8_t> rgba;
        assert(decode_gx_texture_paletted(src, 4, 4, GxTexFmt::C14X2, tlut, GxTlutFmt::RGB5A3, rgba));
        assert(rgba[0] == 255u && rgba[1] == 255u && rgba[2] == 255u && rgba[3] == 255u);
        assert(rgba[4] == 0u && rgba[5] == 0u && rgba[6] == 255u && rgba[7] > 120u && rgba[7] < 160u);
    }

    // 4. BP 0x64 (TMEMTLUTSRC), 0x65 (TMEMTLUTDST), and 0x98/0xBB (SETTLUT_TEX0/7) in GxStateProcessor
    {
        GxStateProcessor gx;
        gx.begin_frame(640, 480, 4.0f / 3.0f, false);
        std::array<uint8_t, 32> raw_lut{};
        raw_lut[0] = 0xF8u;
        raw_lut[1] = 0x00u;
        gx.register_tlut_data(42, raw_lut.data(), 16);

        auto push_bp = [&](uint32_t word) {
            gx.write_fifo_u8(0x61u);
            gx.write_fifo_be32(word);
        };
        push_bp((0x64u << 24) | 42u);
        push_bp((0x65u << 24) | 0x200u | (1u << 10));
        push_bp((0x98u << 24) | 0x200u | (1u << 10));
        push_bp((0xBBu << 24) | 0x200u | (2u << 10));
        gx.flush_fifo_commands();

        GxStateProcessor::LiveTlutDesc tlut_desc{};
        assert(gx.lookup_tlut(0x200u, tlut_desc));
        assert(tlut_desc.num_entries == 16u);
        assert(tlut_desc.bytes.size() == 32u);
        assert(tlut_desc.bytes[0] == 0xF8u && tlut_desc.bytes[1] == 0x00u);

        const auto st = gx.decoded_state();
        assert(st.tex_tluts[0].valid && st.tex_tluts[0].tmem_offset == 0x200u && st.tex_tluts[0].format == 1u);
        assert(st.tex_tluts[7].valid && st.tex_tluts[7].tmem_offset == 0x200u && st.tex_tluts[7].format == 2u);
        gx.end_frame();
    }
}

void test_gx_mipmap_chain_decoding() {
    using namespace fzgx;
    // 1. Verify total byte calculation for 16x16 I8 across 3 mip levels (16x16=256, 8x8=64, 4x4=32)
    const size_t mip0_sz = gx_texture_mip0_bytes(16, 16, GxTexFmt::I8);
    const size_t mip1_sz = gx_texture_mip0_bytes(8, 8, GxTexFmt::I8);
    const size_t mip2_sz = gx_texture_mip0_bytes(4, 4, GxTexFmt::I8);
    assert(mip0_sz == 256u && mip1_sz == 64u && mip2_sz == 32u);
    assert(gx_texture_total_bytes(16, 16, GxTexFmt::I8, 3) == mip0_sz + mip1_sz + mip2_sz);

    std::vector<uint8_t> buf(mip0_sz + mip1_sz + mip2_sz, 0u);
    std::fill(buf.begin(), buf.begin() + static_cast<ptrdiff_t>(mip0_sz), 0xFFu);
    std::fill(buf.begin() + static_cast<ptrdiff_t>(mip0_sz),
              buf.begin() + static_cast<ptrdiff_t>(mip0_sz + mip1_sz), 0x80u);
    std::fill(buf.begin() + static_cast<ptrdiff_t>(mip0_sz + mip1_sz), buf.end(), 0x20u);

    std::vector<GxDecodedMip> mips;
    assert(decode_gx_texture_mips(buf, 16, 16, GxTexFmt::I8, 3, mips));
    assert(mips.size() == 3u);
    assert(mips[0].width == 16u && mips[0].height == 16u && mips[0].rgba8[0] == 0xFFu);
    assert(mips[1].width == 8u && mips[1].height == 8u && mips[1].rgba8[0] == 0x80u);
    assert(mips[2].width == 4u && mips[2].height == 4u && mips[2].rgba8[0] == 0x20u);

    // 2. Paletted C8 mipmap chain (8x4 -> 4x2) with RGB565 TLUT
    std::vector<uint8_t> tlut = {
        0xF8, 0x00, // idx 0: red
        0x00, 0x1F, // idx 1: blue
    };
    const size_t c8_m0 = gx_texture_mip0_bytes(8, 4, GxTexFmt::C8);
    const size_t c8_m1 = gx_texture_mip0_bytes(4, 2, GxTexFmt::C8);
    std::vector<uint8_t> c8_buf(c8_m0 + c8_m1, 0u);
    std::fill(c8_buf.begin() + static_cast<ptrdiff_t>(c8_m0), c8_buf.end(), 1u);
    std::vector<GxDecodedMip> c8_mips;
    assert(decode_gx_texture_mips(c8_buf, 8, 4, GxTexFmt::C8, 2, c8_mips, tlut, GxTlutFmt::RGB565));
    assert(c8_mips.size() == 2u);
    assert(c8_mips[0].rgba8[0] == 255u && c8_mips[0].rgba8[2] == 0u); // mip 0 red
    assert(c8_mips[1].rgba8[0] == 0u && c8_mips[1].rgba8[2] == 255u); // mip 1 blue

    // 3. GxStateProcessor texture registration bumps generation when mip_levels changes
    GxStateProcessor gx;
    gx.register_texture(7, buf.data(), 16, 16, static_cast<uint32_t>(GxTexFmt::I8), false, 1);
    GxStateProcessor::LiveTextureDesc d1{};
    assert(gx.lookup_texture(7, d1) && d1.mip_levels == 1u);
    gx.register_texture(7, buf.data(), 16, 16, static_cast<uint32_t>(GxTexFmt::I8), false, 3);
    GxStateProcessor::LiveTextureDesc d2{};
    assert(gx.lookup_texture(7, d2) && d2.mip_levels == 3u && d2.generation > d1.generation);
}

void test_gx_fog_range_adj_and_bp_fog() {
    using namespace fzgx;
    GxStateProcessor gx;
    gx.begin_frame(640, 480, 4.0f / 3.0f, false);

    auto push_bp = [&](uint32_t word) {
        gx.write_fifo_u8(0x61u);
        gx.write_fifo_be32(word);
    };

    // 1. Encode GXSetFogRangeAdj(TRUE, center=320, table) via BP 0xE8..0xED
    const std::array<uint16_t, 10> tbl = {260, 268, 280, 296, 312, 328, 344, 360, 372, 384};
    for (uint32_t i = 0; i < 10; i += 2) {
        const uint32_t reg_id = 0xE9u + (i >> 1);
        push_bp((reg_id << 24) | (static_cast<uint32_t>(tbl[i]) & 0xFFFu) |
                ((static_cast<uint32_t>(tbl[i + 1]) & 0xFFFu) << 12));
    }
    push_bp((0xE8u << 24) | ((320u + 342u) & 0x3FFu) | (1u << 10));

    // 2. Encode GXSetFog(GX_FOG_PERSP_LIN, start=10, end=110, near=1, far=1000) via BP 0xEE..0xF2
    const float startz = 10.0f, endz = 110.0f, nearz = 1.0f, farz = 1000.0f;
    const float A = (farz * nearz) / ((farz - nearz) * (endz - startz));
    const float B = farz / (farz - nearz);
    const float C = startz / (endz - startz);
    float B_mant = B;
    int B_expn = 0;
    while (B_mant > 1.0f) { B_mant /= 2.0f; ++B_expn; }
    while (B_mant > 0.0f && B_mant < 0.5f) { B_mant *= 2.0f; --B_expn; }
    const float a = A / static_cast<float>(1 << (B_expn + 1));
    const uint32_t b_m = static_cast<uint32_t>(8.388638e6f * B_mant);
    const uint32_t b_s = static_cast<uint32_t>(B_expn + 1);
    uint32_t a_hex = 0, c_hex = 0;
    std::memcpy(&a_hex, &a, sizeof(a_hex));
    std::memcpy(&c_hex, &C, sizeof(c_hex));

    push_bp((0xEEu << 24) | ((a_hex >> 12) & 0xFFFFFu));
    push_bp((0xEFu << 24) | (b_m & 0xFFFFFFu));
    push_bp((0xF0u << 24) | (b_s & 0x1Fu));
    push_bp((0xF1u << 24) | ((c_hex >> 12) & 0xFFFFFu) | (0u << 20) | (2u << 21)); // PerspLin
    push_bp((0xF2u << 24) | (0x40u << 16) | (0x80u << 8) | 0xC0u);
    gx.flush_fifo_commands();

    const auto st = gx.decoded_state();
    assert(st.tev.enable_fog);
    assert(st.tev.fog_params_from_bp);
    assert(st.tev.fog_range_enable);
    assert(std::fabs(st.tev.fog_range_center - 320.0f) < 1e-4f);
    assert(st.tev.fog_range_table == tbl);

    // Evaluate perspective fog at view_z = 60.0 (midpoint of [10, 110] => expected fog_f = 0.5 at center)
    const float view_z = 60.0f;
    const float z_efb = (farz * (view_z - nearz)) / ((farz - nearz) * view_z);
    const float f_center = evaluate_gx_fog_cpu(st.tev, view_z, z_efb, 320.0f);
    assert(std::fabs(f_center - 0.5f) < 0.01f);

    // At screen edge (x = 0 or x = 640 => x_diff = 320 => adj = 384/256 = 1.5), ze = 0.6 => 0.6*1.5 - 0.1 = 0.8
    const float f_left = evaluate_gx_fog_cpu(st.tev, view_z, z_efb, 0.0f);
    const float f_right = evaluate_gx_fog_cpu(st.tev, view_z, z_efb, 640.0f);
    assert(std::fabs(f_left - 0.8f) < 0.015f);
    assert(std::fabs(f_left - f_right) < 1e-5f);
    assert(f_left > f_center);

    gx.end_frame();
}

struct TestGxColor {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};
extern "C" void GXSetCopyClear(TestGxColor clear_clr, uint32_t clear_z);
extern "C" void GXPokeAlphaRead(int mode);
extern "C" void GXPeekARGB(uint16_t x, uint16_t y, uint32_t* color);
extern "C" void GXPeekZ(uint16_t x, uint16_t y, uint32_t* z);

void test_gx_efb_cpu_readback() {
    fzgx::GxStateProcessor gx;
    gx.reset_state();

    // 1. Before any GPU readback snapshot is published, peek returns false and arms demand.
    assert(!gx.consume_efb_readback_demand());
    uint32_t argb = 0;
    uint32_t z24 = 0;
    assert(!gx.peek_efb_argb(10, 20, 2 /* GX_READ_NONE */, argb));
    assert(!gx.peek_efb_z(10, 20, z24));
    assert(gx.consume_efb_readback_demand());

    // Drain keepalive window and verify readback goes dormant when unused.
    for (int i = 0; i < 64; ++i) {
        (void)gx.consume_efb_readback_demand();
    }
    assert(!gx.consume_efb_readback_demand());

    // 2. Publish a 4x2 D32_SFLOAT + RGBA8 snapshot representing a 4x2 EFB.
    const std::array<uint8_t, 4 * 2 * 4> rgba = {
        // Row 0: (0,0) (1,0) (2,0) (3,0)
        0x11, 0x22, 0x33, 0x44,
        0xAA, 0xBB, 0xCC, 0xDD,
        0xFF, 0x00, 0x80, 0x00,
        0x10, 0x20, 0x30, 0xFF,
        // Row 1: (0,1) (1,1) (2,1) (3,1)
        0x01, 0x02, 0x03, 0x04,
        0x55, 0x66, 0x77, 0x88,
        0x99, 0xAA, 0xBB, 0xCC,
        0xDE, 0xAD, 0xBE, 0xEF,
    };
    const std::array<float, 4 * 2> depth_f32 = {
        0.0f, 0.5f, 1.0f, 0.25f,
        -0.5f, 1.5f, std::numeric_limits<float>::quiet_NaN(), 0.75f,
    };
    gx.publish_efb_readback_rgba_d32f(4, 2, 4, 2, rgba.data(), depth_f32.data());

    // Alpha read modes: GX_READ_00 (0), GX_READ_FF (1), GX_READ_NONE (2)
    assert(gx.peek_efb_argb(0, 0, 2, argb) && argb == 0x44112233u);
    assert(gx.peek_efb_argb(0, 0, 0, argb) && argb == 0x00112233u);
    assert(gx.peek_efb_argb(0, 0, 1, argb) && argb == 0xFF112233u);
    assert(gx.peek_efb_argb(1, 0, 2, argb) && argb == 0xDDAABBCCu);
    // Out-of-bounds coordinates clamp cleanly to the bottom-right pixel (3, 1).
    assert(gx.peek_efb_argb(999, 999, 2, argb) && argb == 0xEFDEADBEu);

    // Depth24 conversion & clamping
    assert(gx.peek_efb_z(0, 0, z24) && z24 == 0x000000u);
    assert(gx.peek_efb_z(1, 0, z24) && std::abs(static_cast<int32_t>(z24) - 0x800000) <= 1);
    assert(gx.peek_efb_z(2, 0, z24) && z24 == 0xFFFFFFu);
    assert(gx.peek_efb_z(0, 1, z24) && z24 == 0x000000u); // negative clamped to 0
    assert(gx.peek_efb_z(1, 1, z24) && z24 == 0xFFFFFFu); // >1 clamped to max z24
    assert(gx.peek_efb_z(2, 1, z24) && z24 == 0xFFFFFFu); // NaN falls back to far (1.0)

    // 3. Publish D24_UNORM_S8_UINT with 2x internal resolution scaling (8x4 buffer for 4x2 EFB).
    std::vector<uint8_t> rgba_2x(8 * 4 * 4, 0);
    std::vector<uint32_t> depth_d24(8 * 4, 0);
    // Write a distinct pixel at hi-res (5, 3) which corresponds to EFB (2, 1) -> ((2.5)*2=5, (1.5)*2=3).
    const size_t hi_idx = 3u * 8u + 5u;
    rgba_2x[hi_idx * 4 + 0] = 0x12;
    rgba_2x[hi_idx * 4 + 1] = 0x34;
    rgba_2x[hi_idx * 4 + 2] = 0x56;
    rgba_2x[hi_idx * 4 + 3] = 0x78;
    depth_d24[hi_idx] = 0xAB123456u; // upper 8 stencil bits must be masked off
    gx.publish_efb_readback_rgba_d24(8, 4, 4, 2, rgba_2x.data(), depth_d24.data());
    assert(gx.peek_efb_argb(2, 1, 2, argb) && argb == 0x78123456u);
    assert(gx.peek_efb_z(2, 1, z24) && z24 == 0x123456u);

    // 3b. Switch back from D24 to D32F (lazy conversion must drop stale D24 buffer cleanly).
    gx.publish_efb_readback_rgba_d32f(4, 2, 4, 2, rgba.data(), depth_f32.data());
    assert(gx.peek_efb_z(1, 0, z24) && std::abs(static_cast<int32_t>(z24) - 0x800000) <= 1);
    gx.clear_efb_readback();
    assert(!gx.peek_efb_z(0, 0, z24));
    assert(!gx.peek_efb_argb(0, 0, 2, argb));

    // 4. End-to-end GXPeekZ / GXPeekARGB SDK host calls through global_gx_state().
    auto& g = fzgx::global_gx_state();
    g.reset_state();
    GXSetCopyClear(TestGxColor{0x20, 0x40, 0x60, 0x80}, 0x00ABCDEFu);
    GXPokeAlphaRead(2 /* GX_READ_NONE */);
    uint32_t sdk_c = 0;
    uint32_t sdk_z = 0;
    // Fallback when no readback snapshot exists yet
    GXPeekARGB(0, 0, &sdk_c);
    GXPeekZ(0, 0, &sdk_z);
    assert(sdk_c == 0x80204060u);
    assert(sdk_z == 0x00ABCDEFu);

    // Live readback once published
    g.publish_efb_readback_rgba_d32f(4, 2, 4, 2, rgba.data(), depth_f32.data());
    GXPeekARGB(1, 0, &sdk_c);
    GXPeekZ(3, 0, &sdk_z);
    assert(sdk_c == 0xDDAABBCCu);
    assert(std::abs(static_cast<int32_t>(sdk_z) - 0x400000) <= 1);
    GXPokeAlphaRead(1 /* GX_READ_FF */);
    GXPeekARGB(2, 0, &sdk_c);
    assert(sdk_c == 0xFFFF0080u);
    g.clear_efb_readback();
}

void test_gx_live_tex_cache_key_variants() {
    // Same texture ID sampled with different mip counts must map to distinct cache keys
    // so concurrent draws never evict/retire each other's in-flight VkImageView.
    const uint64_t k_mip1 = fzgx::gx_live_tex_cache_key(42, 1, false, 0, 0);
    const uint64_t k_mip4 = fzgx::gx_live_tex_cache_key(42, 4, false, 0, 0);
    assert(k_mip1 != k_mip4);

    // Same texture ID with paletted TLUT variants must also stay distinct.
    const uint64_t k_pal_a = fzgx::gx_live_tex_cache_key(42, 1, true, 0x100, 1);
    const uint64_t k_pal_b = fzgx::gx_live_tex_cache_key(42, 1, true, 0x200, 1);
    const uint64_t k_pal_fmt = fzgx::gx_live_tex_cache_key(42, 1, true, 0x100, 2);
    const uint64_t k_pal_mip = fzgx::gx_live_tex_cache_key(42, 3, true, 0x100, 1);
    assert(k_pal_a != k_mip1);
    assert(k_pal_a != k_pal_b);
    assert(k_pal_a != k_pal_fmt);
    assert(k_pal_a != k_pal_mip);

    // Non-paletted keys ignore TLUT fields so identical non-paletted textures share one entry.
    const uint64_t k_nonpal_ign = fzgx::gx_live_tex_cache_key(42, 1, false, 0x123, 2);
    assert(k_nonpal_ign == k_mip1);
}

} // namespace

int main() {
    const auto tmp = std::filesystem::temp_directory_path() / "fzgx_pc_unit_tests";
    std::filesystem::remove_all(tmp);
    std::filesystem::create_directories(tmp);

    test_sha1();
    test_synthetic_iso_fst_and_mod_override(tmp);
    test_asset_extraction_and_extracted_mount(tmp);
    test_rvz_zstd_and_prng_packing(tmp);
    test_adx_decoder();
    test_dol_and_rel_parsers();
    test_gci_memory_card(tmp);
    test_config_roundtrip(tmp);
    test_preinstalled_shader_presets(tmp);
    test_input_calibration_math();
    test_rumble_limiter();
    test_mwcc_shims();
    fzgx_test_decomp_layer();
    fzgx_test_converters();
    test_avlz_decompress();
    test_u8_arc_parser();
    test_gx_texture_decoders();
    test_gma_and_gx_display_list();
    test_gx_hor_plus_projection();
    test_gx_tev_evaluator_and_fifo();
    test_gx_host_and_state_decoding();
    test_gx_live_texture_rebind_invalidation();
    test_gx_initial_clear_and_pnmtxidx();
    test_gx_texmtx_texgen_and_draw_coalescing();
    test_gx_xf_lighting();
    test_gx_tex_samplers_and_8_texmaps();
    test_gx_indirect_nrm_mtx_and_logic_op();
    test_gx_paletted_textures_and_tlut();
    test_gx_mipmap_chain_decoding();
    test_gx_fog_range_adj_and_bp_fog();
    test_gx_efb_cpu_readback();
    test_gx_live_tex_cache_key_variants();
    test_perf_logger(tmp);
    test_gma_multilayer_tev_generation();
    test_phase6_audio_fmv_horplus_interpolation();
    test_native_sdk(tmp);
    test_native_sdk_card(tmp);
    test_native_boot(tmp);

    std::filesystem::remove_all(tmp);
    std::cout << "All fzgx_tests passed.\n";
    return 0;
}
