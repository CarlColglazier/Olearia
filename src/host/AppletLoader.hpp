#pragma once

#include <cstddef>
#include <cstdint>
#include "olearia_sdk.h"
#include "host/SdramArena.hpp"

namespace olearia
{

struct AppletCatalogEntry
{
    bool     is_builtin;
    char     display_name[24];
    char     filename[64]; // Relative to /applets/
    uint8_t* cached_bin;   // Pointer into 8 MiB SDRAM Hot Bank (nullptr if not cached)
    uint32_t cached_size;  // Size of validated cached .olr payload
};

/**
 * @brief Scans /applets/ for .olr binaries on the Daisy Patch MicroSD card, caches
 *        validated binaries in the 8 MiB SDRAM Hot Bank for instant (<1 ms) switching,
 *        and loads them into MPU-protected AXI SRAM High + RAM_D2 High.
 */
class AppletLoader
{
  public:
    static constexpr size_t kMaxEntries = 32;

    AppletLoader();

    /** Configure the 8 MiB SDRAM Hot Bank region used for .olr binary caching. */
    void SetHotBank(uint8_t* base, size_t capacity);

    /** Initialize SDMMC + FatFs (with lowered SDMMC1 IRQ priority) and scan /applets/. */
    void InitAndScan();

    /** Re-mount (if needed), invalidate SDRAM cache, and rescan /applets/. */
    void Rescan();

    bool                      IsSdMounted() const { return sd_mounted_; }
    size_t                    GetCount() const { return count_; }
    const AppletCatalogEntry& GetEntry(size_t idx) const { return entries_[idx]; }

    /** Find entry index by filename (or "builtin"), returns -1 if not found. */
    int FindByFilename(const char* filename) const;

    /**
     * @brief Load and initialize an applet entry (built-in or SD .olr).
     *        Must be called from main() while audio is faded/paused.
     *
     * @return Valid OleariaAppletHeader* on success, nullptr on error (with out_error filled).
     */
    const OleariaAppletHeader* Load(size_t                index,
                                    SdramArena&           arena,
                                    const OleariaHostApi* host_api,
                                    char*                 out_error,
                                    size_t                out_error_len);

    /**
     * @brief Validate and load an .olr image already staged in memory (e.g. USB-CDC Hot Bank).
     *        Must be called from main() while audio is faded/paused.
     */
    const OleariaAppletHeader* LoadFromBuffer(const uint8_t*        buf,
                                              size_t                file_size,
                                              SdramArena&           arena,
                                              const OleariaHostApi* host_api,
                                              char*                 out_error,
                                              size_t                out_error_len);

    /**
     * @brief Main-loop-only read-only file loader for OleariaHostApi::load_file().
     *        Rejects ISR calls, normalizes paths to 0:/..., and rejects ".." traversal.
     */
    size_t LoadFileMainLoop(const char* path, void* dst, size_t max_bytes);

    /**
     * @brief Export frozen Living Tape chronologically to 0:/captures/take_NNN.wav
     *        using IDMA-safe AXI SRAM 4 KB chunks (main loop only).
     */
    bool BounceLivingTapeToSd(const OleariaLivingTapeInfo& tape,
                              uint32_t                     sample_rate_hz,
                              char*                        out_filename,
                              size_t                       out_filename_len,
                              void (*pet_watchdog)() = nullptr);

    /**
     * @brief Validate and write an .olr binary to 0:/applets/<filename> using
     *        IDMA-safe AXI SRAM 4 KB chunks (main loop only).
     */
    bool SaveAppletToSd(const char*    filename,
                        const uint8_t* buf,
                        size_t         file_size,
                        void (*pet_watchdog)() = nullptr);

    /**
     * @brief Delete 0:/applets/<filename> from MicroSD (main loop only).
     */
    bool DeleteAppletFromSd(const char* filename);

  private:
    const OleariaAppletHeader* LoadValidatedImage(const uint8_t*        src_buf,
                                                  size_t                file_size,
                                                  SdramArena&           arena,
                                                  const OleariaHostApi* host_api,
                                                  char*                 out_error,
                                                  size_t                out_error_len);
    void ResetCatalogWithBuiltin();
    bool HasOlrExtension(const char* name) const;
    bool ReadHeaderFromSd(const char* full_path, OleariaAppletHeader& out_hdr);
    bool ValidatePayload(const uint8_t* buf,
                         size_t         file_size,
                         char*          out_error,
                         size_t         out_error_len) const;
    uint8_t* CacheAlloc(size_t bytes);

    bool               sd_initialized_;
    bool               sd_mounted_;
    size_t             count_;
    AppletCatalogEntry entries_[kMaxEntries];

    uint8_t* hot_bank_base_;
    size_t   hot_bank_cap_;
    size_t   hot_bank_used_;
};

} // namespace olearia
