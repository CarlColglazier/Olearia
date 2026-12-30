#include "host/AppletLoader.hpp"

#include <cstring>
#include "daisy_seed.h"
#include "per/sdmmc.h"
#include "sys/fatfs.h"
#include "stm32h7xx.h"

#include "host/BuiltinReverb.hpp"
#include "host/CrashGuard.hpp"
#include "host/Crc32.hpp"
#include "host/MpuGuard.hpp"
#include "host/WavBounce.hpp"

#define OLEARIA_AXI_SRAM_BSS __attribute__((section(".axisram_bss")))

namespace olearia
{

namespace
{

// SDMMC1 IDMA can ONLY access AXI SRAM (not DTCMRAM under BOOT_SRAM!).
OLEARIA_AXI_SRAM_BSS daisy::FatFSInterface g_fsi;
OLEARIA_AXI_SRAM_BSS FIL                   g_file;
OLEARIA_AXI_SRAM_BSS DIR                   g_dir;
OLEARIA_AXI_SRAM_BSS FILINFO               g_fno;
OLEARIA_AXI_SRAM_BSS alignas(32) uint8_t
    g_hdr_buf[(sizeof(OleariaAppletHeader) + 31u) & ~static_cast<size_t>(31u)];
OLEARIA_AXI_SRAM_BSS alignas(32) uint8_t   g_io_chunk[4096];

daisy::SdmmcHandler g_sdmmc;

void CopyStr(char* dst, size_t dst_len, const char* src)
{
    if(!dst || dst_len == 0)
        return;
    if(!src)
    {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    while(i + 1 < dst_len && src[i] != '\0')
    {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

void SetErr(char* buf, size_t len, const char* msg)
{
    CopyStr(buf, len, msg);
}

void MakeAppletPath(char* out, size_t out_len, const char* filename)
{
    const char* prefix = "0:/applets/";
    size_t      plen   = std::strlen(prefix);
    if(plen >= out_len)
        plen = out_len - 1;
    std::memcpy(out, prefix, plen);

    size_t flen = std::strlen(filename);
    if(plen + flen >= out_len)
        flen = out_len - plen - 1;
    std::memcpy(out + plen, filename, flen);
    out[plen + flen] = '\0';
}

bool NormalizeSdPath(const char* raw_path, char* out, size_t out_len)
{
    if(!raw_path || raw_path[0] == '\0' || out_len < 6)
        return false;

    // Reject path traversal segments ("..")
    const char* p = raw_path;
    while(*p != '\0')
    {
        if(p[0] == '.' && p[1] == '.')
            return false;
        p++;
    }

    // Strip optional leading "0:/" or "/"
    const char* rel = raw_path;
    if(rel[0] == '0' && rel[1] == ':' && rel[2] == '/')
        rel += 3;
    while(*rel == '/')
        rel++;

    if(*rel == '\0')
        return false;

    const char* prefix = "0:/";
    size_t      plen   = 3;
    size_t      rlen   = std::strlen(rel);
    if(plen + rlen >= out_len)
        return false;

    std::memcpy(out, prefix, plen);
    std::memcpy(out + plen, rel, rlen);
    out[plen + rlen] = '\0';
    return true;
}

char ToLowerAscii(char c)
{
    if(c >= 'A' && c <= 'Z')
        return static_cast<char>(c - 'A' + 'a');
    return c;
}

} // namespace

AppletLoader::AppletLoader()
: sd_initialized_(false),
  sd_mounted_(false),
  count_(0),
  hot_bank_base_(nullptr),
  hot_bank_cap_(0),
  hot_bank_used_(0)
{
    ResetCatalogWithBuiltin();
}

void AppletLoader::SetHotBank(uint8_t* base, size_t capacity)
{
    hot_bank_base_ = base;
    hot_bank_cap_  = capacity;
    hot_bank_used_ = 0;
}

uint8_t* AppletLoader::CacheAlloc(size_t bytes)
{
    if(!hot_bank_base_ || bytes == 0)
        return nullptr;
    const size_t aligned = (hot_bank_used_ + 31u) & ~static_cast<size_t>(31u);
    if(aligned > hot_bank_cap_ || bytes > (hot_bank_cap_ - aligned))
        return nullptr;
    uint8_t* ptr   = hot_bank_base_ + aligned;
    hot_bank_used_ = aligned + bytes;
    return ptr;
}

void AppletLoader::ResetCatalogWithBuiltin()
{
    hot_bank_used_          = 0;
    count_                  = 1;
    entries_[0].is_builtin  = true;
    entries_[0].cached_bin  = nullptr;
    entries_[0].cached_size = 0;
    CopyStr(entries_[0].display_name,
            sizeof(entries_[0].display_name),
            BuiltinReverb::GetHeader()->meta.name);
    CopyStr(entries_[0].filename, sizeof(entries_[0].filename), "builtin");
}

bool AppletLoader::HasOlrExtension(const char* name) const
{
    const size_t len = std::strlen(name);
    if(len < 5)
        return false;
    return name[len - 4] == '.' && ToLowerAscii(name[len - 3]) == 'o'
           && ToLowerAscii(name[len - 2]) == 'l'
           && ToLowerAscii(name[len - 1]) == 'r';
}

void AppletLoader::InitAndScan()
{
    if(!sd_initialized_)
    {
        daisy::SdmmcHandler::Config sd_cfg;
        sd_cfg.Defaults();
        sd_cfg.speed = daisy::SdmmcHandler::Speed::STANDARD;
        sd_cfg.width = daisy::SdmmcHandler::BusWidth::BITS_1;
        if(g_sdmmc.Init(sd_cfg) == daisy::SdmmcHandler::Result::OK)
        {
            // Lower SDMMC1 IRQ priority below Audio SAI DMA (1,0) & UART MIDI (3,0)
            // so SD transfers can never preempt the 0.33 ms audio ISR.
            HAL_NVIC_SetPriority(SDMMC1_IRQn, 5, 0);

            if(g_fsi.Init(daisy::FatFSInterface::Config::MEDIA_SD)
               == daisy::FatFSInterface::OK)
            {
                sd_initialized_ = true;
            }
        }
    }
    Rescan();
}

void AppletLoader::Rescan()
{
    ResetCatalogWithBuiltin();
    sd_mounted_ = false;

    if(!sd_initialized_)
        return;

    FATFS& fs = g_fsi.GetSDFileSystem();
    if(f_mount(&fs, g_fsi.GetSDPath(), 1) != FR_OK)
        return;

    sd_mounted_ = true;

    if(f_opendir(&g_dir, "0:/applets") != FR_OK)
        return;

    while(count_ < kMaxEntries)
    {
        if(f_readdir(&g_dir, &g_fno) != FR_OK || g_fno.fname[0] == '\0')
            break;

        if(g_fno.fattrib & AM_DIR)
            continue;
        if(g_fno.fname[0] == '.')
            continue;
        if(!HasOlrExtension(g_fno.fname))
            continue;

        char full_path[96];
        MakeAppletPath(full_path, sizeof(full_path), g_fno.fname);

        OleariaAppletHeader hdr;
        if(!ReadHeaderFromSd(full_path, hdr))
            continue;

        AppletCatalogEntry& entry = entries_[count_++];
        entry.is_builtin          = false;
        entry.cached_bin          = nullptr;
        entry.cached_size         = 0;
        CopyStr(entry.filename, sizeof(entry.filename), g_fno.fname);
        CopyStr(entry.display_name,
                sizeof(entry.display_name),
                hdr.meta.name[0] != '\0' ? hdr.meta.name : g_fno.fname);
    }

    f_closedir(&g_dir);
}

bool AppletLoader::ReadHeaderFromSd(const char* full_path, OleariaAppletHeader& out_hdr)
{
    if(f_open(&g_file, full_path, FA_READ) != FR_OK)
        return false;

    UINT          bytes_read = 0;
    const FRESULT res        = f_read(&g_file, g_hdr_buf, sizeof(OleariaAppletHeader), &bytes_read);
    f_close(&g_file);

    if(res != FR_OK || bytes_read != sizeof(OleariaAppletHeader))
        return false;

    std::memcpy(&out_hdr, g_hdr_buf, sizeof(OleariaAppletHeader));
    if(out_hdr.prefix.magic != OLEARIA_MAGIC || out_hdr.prefix.abi_version != OLEARIA_ABI_VERSION)
        return false;
    if(out_hdr.prefix.header_size != sizeof(OleariaAppletHeader))
        return false;
    return true;
}

int AppletLoader::FindByFilename(const char* filename) const
{
    if(!filename || filename[0] == '\0')
        return -1;
    for(size_t i = 0; i < count_; i++)
    {
        if(std::strcmp(entries_[i].filename, filename) == 0)
            return static_cast<int>(i);
    }
    return -1;
}

bool AppletLoader::ValidatePayload(const uint8_t* buf,
                                   size_t         file_size,
                                   char*          out_error,
                                   size_t         out_error_len) const
{
    if(file_size < sizeof(OleariaAppletHeader) || file_size > OLEARIA_APPLET_CODE_MAX)
    {
        SetErr(out_error, out_error_len, "Bad file size");
        return false;
    }

    const auto* hdr = reinterpret_cast<const OleariaAppletHeader*>(buf);
    const auto& pfx = hdr->prefix;

    if(pfx.magic != OLEARIA_MAGIC)
    {
        SetErr(out_error, out_error_len, "Bad magic");
        return false;
    }
    if(pfx.abi_version != OLEARIA_ABI_VERSION
       || pfx.header_size != sizeof(OleariaAppletHeader))
    {
        SetErr(out_error, out_error_len, "ABI mismatch");
        return false;
    }
    if(pfx.payload_size != static_cast<uint32_t>(file_size))
    {
        SetErr(out_error, out_error_len, "Size mismatch");
        return false;
    }

    // Verify IEEE CRC-32 (offset 20 onward)
    const uint32_t crc = ComputeCrc32(buf + 20, file_size - 20);
    if(crc != pfx.crc32)
    {
        SetErr(out_error, out_error_len, "CRC mismatch");
        return false;
    }

    if(pfx.code_base != OLEARIA_APPLET_CODE_BASE
       || pfx.code_size < sizeof(OleariaAppletHeader)
       || pfx.code_size > OLEARIA_APPLET_CODE_MAX)
    {
        SetErr(out_error, out_error_len, "Code bounds");
        return false;
    }
    if(pfx.data_start != OLEARIA_APPLET_DATA_BASE
       || pfx.data_end < pfx.data_start
       || pfx.bss_start < pfx.data_end
       || pfx.bss_end < pfx.bss_start
       || (pfx.bss_end - OLEARIA_APPLET_DATA_BASE) > OLEARIA_APPLET_DATA_MAX)
    {
        SetErr(out_error, out_error_len, "Data bounds");
        return false;
    }

    const uint32_t data_size = pfx.data_end - pfx.data_start;
    if(pfx.data_load_offset + data_size > pfx.payload_size)
    {
        SetErr(out_error, out_error_len, "Data truncated");
        return false;
    }

    auto valid_code_ptr = [&](uintptr_t ptr, bool allow_null) -> bool {
        if(ptr == 0)
            return allow_null;
        if((ptr & 1u) == 0u) // ARM Cortex-M Thumb bit must be set
            return false;
        return ptr >= OLEARIA_APPLET_CODE_BASE
               && ptr < (OLEARIA_APPLET_CODE_BASE + pfx.code_size);
    };

    if(!valid_code_ptr(reinterpret_cast<uintptr_t>(hdr->init), false)
       || !valid_code_ptr(reinterpret_cast<uintptr_t>(hdr->process), false)
       || !valid_code_ptr(reinterpret_cast<uintptr_t>(hdr->draw), true)
       || !valid_code_ptr(reinterpret_cast<uintptr_t>(hdr->on_encoder), true)
       || !valid_code_ptr(reinterpret_cast<uintptr_t>(hdr->deinit), true)
       || !valid_code_ptr(reinterpret_cast<uintptr_t>(hdr->save_state), true)
       || !valid_code_ptr(reinterpret_cast<uintptr_t>(hdr->load_state), true))
    {
        SetErr(out_error, out_error_len, "Bad entry ptr");
        return false;
    }

    if(pfx.init_array_end < pfx.init_array_start
       || (pfx.init_array_end != pfx.init_array_start
           && (pfx.init_array_start < OLEARIA_APPLET_CODE_BASE
               || pfx.init_array_end > (OLEARIA_APPLET_CODE_BASE + pfx.code_size)
               || ((pfx.init_array_start | pfx.init_array_end) & 3u) != 0u)))
    {
        SetErr(out_error, out_error_len, "Bad init_array");
        return false;
    }

    return true;
}

const OleariaAppletHeader* AppletLoader::Load(size_t                index,
                                              SdramArena&           arena,
                                              const OleariaHostApi* host_api,
                                              char*                 out_error,
                                              size_t                out_error_len)
{
    if(index >= count_)
    {
        SetErr(out_error, out_error_len, "Invalid index");
        return nullptr;
    }

    AppletCatalogEntry& entry = entries_[index];

    if(entry.is_builtin)
    {
        arena.Reset();
        const OleariaAppletHeader* hdr = BuiltinReverb::GetHeader();
        CrashGuard::BeginLoad(hdr->meta.name);
        bool init_ok = false;
        {
            CrashGuard::AppletCallScope scope;
            init_ok = hdr->init(host_api);
        }
        if(!init_ok)
        {
            CrashGuard::Clear();
            SetErr(out_error, out_error_len, "Init failed");
            return nullptr;
        }
        CrashGuard::MarkRunning();
        return hdr;
    }

    auto* const    code_dst  = reinterpret_cast<uint8_t*>(OLEARIA_APPLET_CODE_BASE);
    size_t         file_size = 0;
    const uint8_t* src_buf   = nullptr;

    // Fast path: load already-validated binary from 8 MiB SDRAM Hot Bank (~100 us!)
    if(entry.cached_bin && entry.cached_size >= sizeof(OleariaAppletHeader))
    {
        src_buf   = entry.cached_bin;
        file_size = entry.cached_size;
    }
    else
    {
        if(!sd_mounted_)
        {
            SetErr(out_error, out_error_len, "No SD card");
            return nullptr;
        }

        char full_path[96];
        MakeAppletPath(full_path, sizeof(full_path), entry.filename);

        if(f_open(&g_file, full_path, FA_READ) != FR_OK)
        {
            SetErr(out_error, out_error_len, "Open failed");
            return nullptr;
        }

        const FSIZE_t sz = f_size(&g_file);
        if(sz < sizeof(OleariaAppletHeader) || sz > OLEARIA_APPLET_CODE_MAX)
        {
            f_close(&g_file);
            SetErr(out_error, out_error_len, "Bad file size");
            return nullptr;
        }
        file_size = static_cast<size_t>(sz);

        // Read into SDRAM Hot Bank via AXI SRAM chunk buffer (SDMMC1 IDMA safe!)
        uint8_t* cache_slot = CacheAlloc(file_size);
        if(cache_slot)
        {
            size_t  total = 0;
            FRESULT rd    = FR_OK;
            while(total < file_size)
            {
                const size_t rem   = file_size - total;
                const UINT   chunk = static_cast<UINT>(rem > sizeof(g_io_chunk) ? sizeof(g_io_chunk) : rem);
                UINT         got   = 0;
                rd                 = f_read(&g_file, g_io_chunk, chunk, &got);
                if(rd != FR_OK || got == 0)
                    break;
                std::memcpy(cache_slot + total, g_io_chunk, got);
                total += got;
            }
            f_close(&g_file);

            if(rd != FR_OK || total != file_size)
            {
                SetErr(out_error, out_error_len, "Read failed");
                return nullptr;
            }

            if(!ValidatePayload(cache_slot, file_size, out_error, out_error_len))
            {
                return nullptr;
            }
            entry.cached_bin  = cache_slot;
            entry.cached_size = static_cast<uint32_t>(file_size);
            src_buf           = cache_slot;
        }
        else
        {
            // Fallback if Hot Bank is full: unlock code region and read directly into AXI SRAM
            MpuGuard::SetAppletCodeWritable(true);
            UINT          got = 0;
            const FRESULT rd  = f_read(&g_file, code_dst, static_cast<UINT>(file_size), &got);
            f_close(&g_file);
            if(rd != FR_OK || got != static_cast<UINT>(file_size))
            {
                MpuGuard::SetAppletCodeWritable(false);
                SetErr(out_error, out_error_len, "Read failed");
                return nullptr;
            }
            if(!ValidatePayload(code_dst, file_size, out_error, out_error_len))
            {
                MpuGuard::SetAppletCodeWritable(false);
                return nullptr;
            }
            src_buf = code_dst;
        }
    }

    return LoadValidatedImage(src_buf, file_size, arena, host_api, out_error, out_error_len);
}

const OleariaAppletHeader* AppletLoader::LoadFromBuffer(const uint8_t*        buf,
                                                        size_t                file_size,
                                                        SdramArena&           arena,
                                                        const OleariaHostApi* host_api,
                                                        char*                 out_error,
                                                        size_t                out_error_len)
{
    if(!buf || !ValidatePayload(buf, file_size, out_error, out_error_len))
        return nullptr;
    return LoadValidatedImage(buf, file_size, arena, host_api, out_error, out_error_len);
}

const OleariaAppletHeader* AppletLoader::LoadValidatedImage(const uint8_t*        src_buf,
                                                            size_t                file_size,
                                                            SdramArena&           arena,
                                                            const OleariaHostApi* host_api,
                                                            char*                 out_error,
                                                            size_t                out_error_len)
{
    auto* const code_dst = reinterpret_cast<uint8_t*>(OLEARIA_APPLET_CODE_BASE);

    // Copy validated code image into 0x24040000 while MPU temporarily permits writes
    MpuGuard::SetAppletCodeWritable(true);
    if(src_buf != code_dst)
    {
        std::memcpy(code_dst, src_buf, file_size);
    }

    const auto*    hdr       = reinterpret_cast<const OleariaAppletHeader*>(code_dst);
    const auto&    pfx       = hdr->prefix;
    const uint32_t data_size = pfx.data_end - pfx.data_start;
    const uint32_t bss_size  = pfx.bss_end - pfx.bss_start;

    // Copy .data to RAM_D2 High and zero .bss
    auto* const data_dst = reinterpret_cast<uint8_t*>(pfx.data_start);
    if(data_size > 0)
    {
        std::memcpy(data_dst, code_dst + pfx.data_load_offset, data_size);
    }
    if(bss_size > 0)
    {
        std::memset(reinterpret_cast<uint8_t*>(pfx.bss_start), 0, bss_size);
    }

    // Cortex-M7 L1 cache coherency before jumping into newly loaded code!
    const uint32_t code_clean_len = (pfx.code_size + 31u) & ~31u;
    const uint32_t data_clean_len = ((pfx.bss_end - OLEARIA_APPLET_DATA_BASE) + 31u) & ~31u;
    SCB_CleanDCache_by_Addr(reinterpret_cast<uint32_t*>(OLEARIA_APPLET_CODE_BASE),
                            static_cast<int32_t>(code_clean_len));
    if(data_clean_len > 0)
    {
        SCB_CleanDCache_by_Addr(reinterpret_cast<uint32_t*>(OLEARIA_APPLET_DATA_BASE),
                                static_cast<int32_t>(data_clean_len));
    }
    SCB_InvalidateICache();
    __DSB();
    __ISB();

    // Lock Applet Code Read-Only + Executable via Cortex-M7 MPU
    MpuGuard::SetAppletCodeWritable(false);

    // Reset 32 MiB Scratch Arena & execute static C++ constructors (.init_array)
    arena.Reset();
    CrashGuard::BeginLoad(hdr->meta.name);

    using InitFn = void (*)(void);
    if(pfx.init_array_start >= OLEARIA_APPLET_CODE_BASE
       && pfx.init_array_end <= OLEARIA_APPLET_CODE_BASE + pfx.code_size
       && pfx.init_array_end >= pfx.init_array_start)
    {
        const auto* fn_begin = reinterpret_cast<const InitFn*>(pfx.init_array_start);
        const auto* fn_end   = reinterpret_cast<const InitFn*>(pfx.init_array_end);
        CrashGuard::AppletCallScope scope;
        for(const InitFn* fn = fn_begin; fn < fn_end; ++fn)
        {
            if(*fn)
                (*fn)();
        }
    }

    // Call applet init() inside CrashGuard attribution scope
    bool init_ok = false;
    {
        CrashGuard::AppletCallScope scope;
        init_ok = hdr->init(host_api);
    }
    if(!init_ok)
    {
        CrashGuard::Clear();
        SetErr(out_error, out_error_len, "Applet init fail");
        return nullptr;
    }

    CrashGuard::MarkRunning();
    return hdr;
}

size_t AppletLoader::LoadFileMainLoop(const char* path, void* dst, size_t max_bytes)
{
    // Strictly forbidden in interrupt/audio ISR context
    if(__get_IPSR() != 0u)
        return 0;
    if(!sd_mounted_ || !dst || max_bytes == 0)
        return 0;

    char norm_path[128];
    if(!NormalizeSdPath(path, norm_path, sizeof(norm_path)))
        return 0;

    if(f_open(&g_file, norm_path, FA_READ) != FR_OK)
        return 0;

    auto*  out_bytes = static_cast<uint8_t*>(dst);
    size_t total     = 0;
    while(total < max_bytes)
    {
        const size_t rem   = max_bytes - total;
        const UINT   chunk = static_cast<UINT>(rem > sizeof(g_io_chunk) ? sizeof(g_io_chunk) : rem);
        UINT         got   = 0;
        const FRESULT res  = f_read(&g_file, g_io_chunk, chunk, &got);
        if(res != FR_OK || got == 0)
            break;
        std::memcpy(out_bytes + total, g_io_chunk, got);
        total += got;
    }

    f_close(&g_file);
    return total;
}

bool AppletLoader::BounceLivingTapeToSd(const OleariaLivingTapeInfo& tape,
                                        uint32_t                     sample_rate_hz,
                                        char*                        out_filename,
                                        size_t                       out_filename_len,
                                        void (*pet_watchdog)())
{
    if(__get_IPSR() != 0u)
        return false;
    if(!sd_mounted_ || !tape.channels || tape.capacity_frames == 0u || tape.valid_frames == 0u)
        return false;

    const FRESULT mk_res = f_mkdir("0:/captures");
    if(mk_res != FR_OK && mk_res != FR_EXIST)
        return false;

    char full_path[40] = "0:/captures/take_001.wav";
    char short_name[16] = "take_001.wav";
    for(int n = 1; n <= 999; n++)
    {
        const char d2 = static_cast<char>('0' + ((n / 100) % 10));
        const char d1 = static_cast<char>('0' + ((n / 10) % 10));
        const char d0 = static_cast<char>('0' + (n % 10));
        full_path[17]  = d2;
        full_path[18]  = d1;
        full_path[19]  = d0;
        short_name[5]  = d2;
        short_name[6]  = d1;
        short_name[7]  = d0;
        if(f_stat(full_path, &g_fno) != FR_OK)
            break;
    }

    if(f_open(&g_file, full_path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
        return false;

    const uint32_t valid = tape.valid_frames <= tape.capacity_frames ? tape.valid_frames
                                                                     : tape.capacity_frames;

    // 1. Write 44-byte RIFF/WAVE header via 32B-aligned AXI SRAM chunk buffer
    std::memset(g_io_chunk, 0, 64u);
    const size_t hdr_bytes = WavBounce::EncodeHeader(g_io_chunk, valid, sample_rate_hz);
    SCB_CleanDCache_by_Addr(reinterpret_cast<uint32_t*>(g_io_chunk), 64);
    UINT    written = 0u;
    FRESULT res     = f_write(&g_file, g_io_chunk, static_cast<UINT>(hdr_bytes), &written);
    if(res != FR_OK || written != hdr_bytes)
    {
        f_close(&g_file);
        return false;
    }

    // 2. Stream chronological 4-ch PCM16 frames in 4096 B (512-frame) chunks
    constexpr uint32_t kFramesPerChunk = sizeof(g_io_chunk) / WavBounce::kBlockAlign;
    uint32_t           done            = 0u;
    while(done < valid)
    {
        if(pet_watchdog)
            pet_watchdog();

        const uint32_t rem   = valid - done;
        const uint32_t nfrm  = rem > kFramesPerChunk ? kFramesPerChunk : rem;
        const size_t   bytes = WavBounce::EncodeTapeChunkPcm16(tape, done, nfrm, g_io_chunk);
        if(bytes == 0u)
            break;

        const uint32_t clean_len = static_cast<uint32_t>((bytes + 31u) & ~static_cast<size_t>(31u));
        SCB_CleanDCache_by_Addr(reinterpret_cast<uint32_t*>(g_io_chunk),
                                static_cast<int32_t>(clean_len));
        written = 0u;
        res     = f_write(&g_file, g_io_chunk, static_cast<UINT>(bytes), &written);
        if(res != FR_OK || written != bytes)
        {
            f_close(&g_file);
            return false;
        }
        done += nfrm;
    }

    f_sync(&g_file);
    f_close(&g_file);
    if(pet_watchdog)
        pet_watchdog();

    CopyStr(out_filename, out_filename_len, short_name);
    return true;
}

bool AppletLoader::SaveAppletToSd(const char*    filename,
                                  const uint8_t* buf,
                                  size_t         file_size,
                                  void (*pet_watchdog)())
{
    if(__get_IPSR() != 0u)
        return false;
    if(!sd_mounted_ || !filename || !buf || !HasOlrExtension(filename))
        return false;

    for(const char* p = filename; *p != '\0'; ++p)
    {
        if(*p == '/' || *p == '\\' || *p == ':' || (p[0] == '.' && p[1] == '.'))
            return false;
    }

    if(!ValidatePayload(buf, file_size, nullptr, 0))
        return false;

    const FRESULT mk_res = f_mkdir("0:/applets");
    if(mk_res != FR_OK && mk_res != FR_EXIST)
        return false;

    char full_path[96];
    MakeAppletPath(full_path, sizeof(full_path), filename);

    if(f_open(&g_file, full_path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
        return false;

    size_t done = 0u;
    while(done < file_size)
    {
        if(pet_watchdog)
            pet_watchdog();

        const size_t rem   = file_size - done;
        const size_t chunk = rem > sizeof(g_io_chunk) ? sizeof(g_io_chunk) : rem;
        std::memcpy(g_io_chunk, buf + done, chunk);
        const uint32_t clean_len = static_cast<uint32_t>((chunk + 31u) & ~static_cast<size_t>(31u));
        SCB_CleanDCache_by_Addr(reinterpret_cast<uint32_t*>(g_io_chunk),
                                static_cast<int32_t>(clean_len));

        UINT          written = 0u;
        const FRESULT res = f_write(&g_file, g_io_chunk, static_cast<UINT>(chunk), &written);
        if(res != FR_OK || written != chunk)
        {
            f_close(&g_file);
            return false;
        }
        done += chunk;
    }

    f_sync(&g_file);
    f_close(&g_file);
    if(pet_watchdog)
        pet_watchdog();
    return true;
}

bool AppletLoader::DeleteAppletFromSd(const char* filename)
{
    if(__get_IPSR() != 0u)
        return false;
    if(!sd_mounted_ || !filename || !HasOlrExtension(filename))
        return false;

    for(const char* p = filename; *p != '\0'; ++p)
    {
        if(*p == '/' || *p == '\\' || *p == ':' || (p[0] == '.' && p[1] == '.'))
            return false;
    }

    char full_path[96];
    MakeAppletPath(full_path, sizeof(full_path), filename);
    return f_unlink(full_path) == FR_OK;
}

} // namespace olearia
