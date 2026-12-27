#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

#include "olearia_sdk.h"
#include "host/Crc32.hpp"

// Wire-format header matching 32-bit ARM layout (all pointers are uint32_t on Cortex-M7)
struct WireOleariaAppletHeader
{
    OleariaBinaryPrefix prefix;
    OleariaAppletMeta   meta;
    uint32_t            fn_ptrs[OLEARIA_NUM_CALLBACKS];
};
static_assert(sizeof(WireOleariaAppletHeader) == 388u, "Wire header size mismatch");

static bool IsValidThumbPtr(uint32_t ptr, uint32_t code_size)
{
    return (ptr & 1u) != 0u && ptr >= OLEARIA_APPLET_CODE_BASE
           && ptr < (OLEARIA_APPLET_CODE_BASE + code_size);
}

int main(int argc, char** argv)
{
    if(argc < 2)
    {
        std::fprintf(stderr, "Usage: %s <file.olr> [...]\n", argv[0]);
        return 1;
    }

    for(int i = 1; i < argc; i++)
    {
        std::ifstream f(argv[i], std::ios::binary | std::ios::ate);
        if(!f)
        {
            std::fprintf(stderr, "FAIL: cannot open %s\n", argv[i]);
            return 1;
        }
        const std::streamsize sz = f.tellg();
        f.seekg(0, std::ios::beg);
        std::vector<uint8_t> buf(static_cast<size_t>(sz));
        if(!f.read(reinterpret_cast<char*>(buf.data()), sz))
        {
            std::fprintf(stderr, "FAIL: read error %s\n", argv[i]);
            return 1;
        }

        if(buf.size() < sizeof(WireOleariaAppletHeader))
        {
            std::fprintf(stderr, "FAIL: %s too small\n", argv[i]);
            return 1;
        }

        WireOleariaAppletHeader hdr;
        std::memcpy(&hdr, buf.data(), sizeof(hdr));

        if(hdr.prefix.magic != OLEARIA_MAGIC || hdr.prefix.abi_version != OLEARIA_ABI_VERSION
           || hdr.prefix.header_size != sizeof(WireOleariaAppletHeader))
        {
            std::fprintf(stderr, "FAIL: %s bad header magic/abi/size\n", argv[i]);
            return 1;
        }

        if(hdr.prefix.payload_size != buf.size()
           || hdr.prefix.payload_size > OLEARIA_APPLET_CODE_MAX)
        {
            std::fprintf(stderr,
                         "FAIL: %s payload_size mismatch/limit (%u vs %zu)\n",
                         argv[i],
                         hdr.prefix.payload_size,
                         buf.size());
            return 1;
        }

        const uint32_t crc = olearia::ComputeCrc32(buf.data() + 20, buf.size() - 20);
        if(crc != hdr.prefix.crc32)
        {
            std::fprintf(stderr,
                         "FAIL: %s CRC mismatch (calc=0x%08X hdr=0x%08X)\n",
                         argv[i],
                         crc,
                         hdr.prefix.crc32);
            return 1;
        }

        if(hdr.prefix.code_base != OLEARIA_APPLET_CODE_BASE
           || hdr.prefix.code_size < hdr.prefix.header_size
           || hdr.prefix.code_size > OLEARIA_APPLET_CODE_MAX
           || hdr.prefix.data_start != OLEARIA_APPLET_DATA_BASE
           || hdr.prefix.data_end < hdr.prefix.data_start
           || hdr.prefix.bss_start < hdr.prefix.data_end
           || hdr.prefix.bss_end < hdr.prefix.bss_start
           || (hdr.prefix.bss_end - OLEARIA_APPLET_DATA_BASE) > OLEARIA_APPLET_DATA_MAX
           || (hdr.prefix.data_load_offset + (hdr.prefix.data_end - hdr.prefix.data_start))
                  > hdr.prefix.payload_size)
        {
            std::fprintf(stderr, "FAIL: %s memory bounds check failed\n", argv[i]);
            return 1;
        }

        if(hdr.prefix.init_array_end < hdr.prefix.init_array_start
           || (hdr.prefix.init_array_start & 3u) != 0u
           || (hdr.prefix.init_array_end & 3u) != 0u
           || (hdr.prefix.init_array_end != hdr.prefix.init_array_start
               && (hdr.prefix.init_array_start < OLEARIA_APPLET_CODE_BASE
                   || hdr.prefix.init_array_end
                          > (OLEARIA_APPLET_CODE_BASE + hdr.prefix.code_size))))
        {
            std::fprintf(stderr, "FAIL: %s .init_array bounds/alignment check failed\n", argv[i]);
            return 1;
        }

        for(size_t cb = 0; cb < OLEARIA_NUM_CALLBACKS; cb++)
        {
            const uint32_t ptr = hdr.fn_ptrs[cb];
            if(cb < 2u)
            {
                if(ptr == 0u || !IsValidThumbPtr(ptr, hdr.prefix.code_size))
                {
                    std::fprintf(stderr,
                                 "FAIL: %s required callback[%zu] out of code range (0x%08X)\n",
                                 argv[i],
                                 cb,
                                 ptr);
                    return 1;
                }
            }
            else if(ptr != 0u && !IsValidThumbPtr(ptr, hdr.prefix.code_size))
            {
                std::fprintf(stderr,
                             "FAIL: %s optional callback[%zu] out of code range (0x%08X)\n",
                             argv[i],
                             cb,
                             ptr);
                return 1;
            }
        }

        std::printf(
            "[OLR OK] %-28s | '%.24s' | code=%u B | data+bss=%u B | jacks=0x%05X | init=0x%08X | proc=0x%08X | crc=0x%08X\n",
            argv[i],
            hdr.meta.name,
            hdr.prefix.code_size,
            hdr.prefix.bss_end - hdr.prefix.data_start,
            hdr.meta.jack_mask,
            hdr.fn_ptrs[0],
            hdr.fn_ptrs[1],
            crc);
    }

    return 0;
}
