#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "olearia_sdk.h"
#include "olearia_applet.hpp"
#include "olearia_patch_compat.hpp"
#include "host/Crc32.hpp"
#include "host/HostSidecars.hpp"
#include "host/LivingTape.hpp"
#include "host/QspiSettings.hpp"
#include "host/SceneDeck.hpp"
#include "host/SdramArena.hpp"
#include "host/UsbProtocol.hpp"
#include "host/UsbService.hpp"

namespace
{

int g_failed = 0;
int g_passed = 0;

void Check(bool cond, const char* expr, int line)
{
    if(cond)
    {
        g_passed++;
    }
    else
    {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        g_failed++;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

bool Near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

void TestCrc32()
{
    const uint8_t data[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(olearia::ComputeCrc32(data, sizeof(data)) == 0xCBF43926u);
}

void TestSdramArena()
{
    std::vector<uint8_t> backing(4096, 0xAA);
    olearia::SdramArena  arena(backing.data(), backing.size());

    CHECK(arena.Alloc(0, 32) == nullptr);
    void* p1 = arena.Alloc(13, 4); // must enforce >= 32B alignment
    CHECK(p1 != nullptr);
    CHECK((reinterpret_cast<uintptr_t>(p1) & 31u) == 0u);
    CHECK(*static_cast<uint8_t*>(p1) == 0); // zeroed

    const size_t mark = arena.Mark();
    void*        p2   = arena.Alloc(100, 64);
    CHECK(p2 != nullptr);
    CHECK((reinterpret_cast<uintptr_t>(p2) & 63u) == 0u);

    arena.Rollback(mark);
    CHECK(arena.UsedBytes() == mark);

    CHECK(arena.Alloc(backing.size() + 1, 32) == nullptr); // OOM safe
    arena.Reset();
    CHECK(arena.UsedBytes() == 0u);
}

void TestLivingTape()
{
    // Allocate Storage on heap so we don't blow stack (24 MB)
    std::vector<uint8_t> raw(sizeof(olearia::LivingTape::Storage), 0);
    auto*                storage = reinterpret_cast<olearia::LivingTape::Storage*>(raw.data());

    olearia::LivingTape tape;
    tape.Init(storage, OLEARIA_TAPE_MODE_DRY_WET);

    float in_buf[4][4]  = {{0.1f, 0.2f, 0.3f, 0.4f}, {0.5f, 0.6f, 0.7f, 0.8f}, {0}, {0}};
    float out_buf[4][4] = {{-0.1f, -0.2f, -0.3f, -0.4f}, {-0.5f, -0.6f, -0.7f, -0.8f}, {0}, {0}};
    const float* in_p[4]  = {in_buf[0], in_buf[1], in_buf[2], in_buf[3]};
    const float* out_p[4] = {out_buf[0], out_buf[1], out_buf[2], out_buf[3]};

    tape.RecordBlockIsr(in_p, out_p, 4);

    OleariaLivingTapeInfo info{};
    CHECK(tape.GetInfo(&info));
    CHECK(info.valid_frames == 4u);
    CHECK(info.write_head == 4u);
    CHECK(Near(olearia_sdk::ReadTapeInterpolated(info, 0, 1.0f), 0.4f));
    CHECK(Near(olearia_sdk::ReadTapeInterpolated(info, 0, 2.0f), 0.3f));
    CHECK(Near(olearia_sdk::ReadTapeInterpolated(info, 0, 1.5f), 0.35f));
    CHECK(Near(olearia_sdk::ReadTapeInterpolated(info, 2, 1.0f), -0.4f));

    // Menu auto-hold must preserve prior frozen state
    tape.SetFrozen(false);
    tape.EnterMenuAutoHold();
    CHECK(tape.IsFrozen());
    tape.RecordBlockIsr(in_p, out_p, 4);
    CHECK(tape.GetInfo(&info) && info.valid_frames == 4u); // paused
    tape.ExitMenuAutoHold();
    CHECK(!tape.IsFrozen());

    tape.SetFrozen(true);
    tape.EnterMenuAutoHold();
    CHECK(tape.IsFrozen());
    tape.ExitMenuAutoHold();
    CHECK(tape.IsFrozen());
}

struct FakeState
{
    uint32_t value = 0;
};
FakeState g_fake_state;

size_t FakeSave(void* dst, size_t max_bytes)
{
    if(max_bytes < sizeof(uint32_t))
        return 0;
    std::memcpy(dst, &g_fake_state.value, sizeof(uint32_t));
    return sizeof(uint32_t);
}

bool FakeLoad(const void* src, size_t bytes)
{
    if(bytes < sizeof(uint32_t))
        return false;
    std::memcpy(&g_fake_state.value, src, sizeof(uint32_t));
    return true;
}

void TestSceneDeck()
{
    OleariaAppletHeader hdr{};
    hdr.save_state = &FakeSave;
    hdr.load_state = &FakeLoad;

    olearia::SceneDeck deck;
    const float c0[4] = {0.1f, 0.2f, 0.3f, 0.4f};
    const float c2[4] = {0.9f, 0.8f, 0.7f, 0.6f};

    g_fake_state.value = 0x12345678u;
    CHECK(deck.Capture(0, c0, &hdr));
    g_fake_state.value = 0xDEADBEEFu;
    CHECK(deck.Capture(2, c2, &hdr));

    CHECK(deck.IsSlotValid(0));
    CHECK(!deck.IsSlotValid(1));
    CHECK(deck.IsSlotValid(2));

    float recalled[4] = {0};
    g_fake_state.value = 0;
    CHECK(deck.Recall(0, recalled, &hdr));
    CHECK(Near(recalled[0], 0.1f) && Near(recalled[3], 0.4f));
    CHECK(g_fake_state.value == 0x12345678u);
    CHECK(deck.NextValidScene() == 2u);

    deck.SetGateAdvanceEnabled(true);
    CHECK(deck.IsGateAdvanceEnabled());
}

void TestHostSidecars()
{
    olearia::HostSidecars sc;
    sc.Init(48000.0f);
    sc.SetBpm(120.0f); // 2 beats/sec -> 1500 blocks/beat @ 16 samples

    int quarters = 0;
    int sixteenths = 0;
    for(int b = 0; b < 3000; b++) // 1.0 s = 2 beats
    {
        const OleariaClock clk = sc.TickBlock(16);
        if(clk.tick_quarter)
            quarters++;
        if(clk.tick_16th)
            sixteenths++;
    }
    CHECK(quarters == 2);
    CHECK(sixteenths >= 7 && sixteenths <= 8);

    sc.TriggerReset();
    const OleariaClock r = sc.TickBlock(16);
    CHECK(r.reset_trig == 1u && r.tick_quarter == 1u && r.tick_16th == 1u);

    sc.SetCtrlModDepth(0, 1.0f);
    const float m = sc.ApplyCtrlMod(0, 0.5f);
    CHECK(m >= 0.0f && m <= 1.0f);
    CHECK(sc.GetSampleAndHold01() >= 0.0f && sc.GetSampleAndHold01() <= 1.0f);
}

void TestParamMapping()
{
    constexpr OleariaAppletMeta meta
        = olearia_sdk::MetaBuilder("Test", "Olearia")
              .Param(0, "Lin", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.5f)
              .Param(1, "Exp", OLEARIA_CURVE_EXP, OLEARIA_UNIT_HZ, 100.0f, 10000.0f, 0.5f)
              .Param(2, "Step", OLEARIA_CURVE_STEPPED, OLEARIA_UNIT_STEP, 0.0f, 3.0f, 0.0f, OLEARIA_CTRL_SMOOTH, 4)
              .Build();

    CHECK(Near(olearia_sdk::MapParamValue(meta.params[0], 0.25f), 25.0f));
    CHECK(Near(olearia_sdk::MapParamValue(meta.params[1], 0.5f), 1000.0f, 1.0f));
    CHECK(Near(olearia_sdk::MapParamValue(meta.params[2], 0.0f), 0.0f));
    CHECK(Near(olearia_sdk::MapParamValue(meta.params[2], 0.99f), 3.0f));
}

void TestPatchCompat()
{
    OleariaHostApi api{};
    api.sample_rate = 48000.0f;

    olearia_sdk::PatchCompat p;
    p.Init(&api);
    CHECK(Near(p.AudioSampleRate(), 48000.0f));

    OleariaAudioFrame frame{};
    frame.ctrl[0]      = 0.25f;
    frame.ctrl[3]      = 0.75f;
    frame.gate_in[0]   = 1u;
    frame.gate_trig[1] = 1u;

    p.BeginBlock(&frame);
    p.ProcessAllControls();
    CHECK(Near(p.GetKnobValue(olearia_sdk::PatchCompat::CTRL_1), 0.25f));
    CHECK(Near(p.controls[3].GetRawFloat(), 0.75f));
    CHECK(p.gate_input[olearia_sdk::PatchCompat::GATE_IN_1].State());
    CHECK(!p.gate_input[olearia_sdk::PatchCompat::GATE_IN_1].Trig());
    CHECK(p.gate_input[olearia_sdk::PatchCompat::GATE_IN_2].Trig());

    p.seed.dac.WriteValue(olearia_sdk::PatchCompat::DacProxy::Channel::ONE, 2048u);
    p.seed.dac.WriteValue(olearia_sdk::PatchCompat::DacProxy::Channel::TWO, 4095u);
    CHECK(Near(frame.cv_out[0], 2048.0f / 4095.0f));
    CHECK(Near(frame.cv_out[1], 1.0f));

    p.gate_output.Write(true);
    CHECK(frame.gate_out == 1u);

    p.OnEncoder(3, true);
    CHECK(p.encoder.Increment() == 3);
    CHECK(p.encoder.Increment() == 0);
    CHECK(p.encoder.RisingEdge());
    CHECK(!p.encoder.RisingEdge());
}

void TestQspiSettingsStore()
{
    daisy::QSPIHandle qspi;
    qspi.Clear();

    olearia::QspiSettingsStore store(qspi);
    CHECK(!store.Init()); // blank flash -> defaults
    CHECK(store.Data().screensaver_timeout_ms == 30000u);
    CHECK(store.Data().guardrails_enabled == 1u);

    // First write -> sector A (seq=1)
    std::strncpy(store.Data().default_applet, "chaos.olr", sizeof(store.Data().default_applet) - 1);
    store.Data().screensaver_timeout_ms = 60000u;
    CHECK(store.Save());

    // Second write -> sector B (seq=2)
    std::strncpy(store.Data().default_applet, "tape_grain.olr", sizeof(store.Data().default_applet) - 1);
    store.Data().guardrails_enabled = 0u;
    CHECK(store.Save());

    // Reload -> must pick newest valid (sector B)
    olearia::QspiSettingsStore reload1(qspi);
    CHECK(reload1.Init());
    CHECK(std::strcmp(reload1.Data().default_applet, "tape_grain.olr") == 0);
    CHECK(reload1.Data().guardrails_enabled == 0u);

    // Corrupt sector B -> must fail over cleanly to sector A
    qspi.mem[olearia::QspiSettingsStore::kSectorB + 20u] ^= 0xFFu;
    olearia::QspiSettingsStore reload2(qspi);
    CHECK(reload2.Init());
    CHECK(std::strcmp(reload2.Data().default_applet, "chaos.olr") == 0);
    CHECK(reload2.Data().screensaver_timeout_ms == 60000u);

    // Corrupt sector A too -> must fall back to defaults
    qspi.mem[olearia::QspiSettingsStore::kSectorA + 20u] ^= 0xFFu;
    olearia::QspiSettingsStore reload3(qspi);
    CHECK(!reload3.Init());
    CHECK(reload3.Data().screensaver_timeout_ms == 30000u);
    CHECK(reload3.Data().guardrails_enabled == 1u);
}

void TestUsbProtocol()
{
    uint8_t wire[olearia::UsbProto::kMaxFrame];
    uint8_t payload[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

    // Encode/decode round-trip with leading garbage bytes
    const size_t n = olearia::UsbProto::EncodeFrame(
        olearia::UsbProto::CMD_PING, 7u, payload, sizeof(payload), wire, sizeof(wire));
    CHECK(n == 10u + sizeof(payload));

    olearia::UsbProto::FrameDecoder dec;
    olearia::UsbProto::Frame        out{};
    CHECK(!dec.FeedByte(0x00u, out));
    CHECK(!dec.FeedByte(0xFFu, out));
    bool got = false;
    for(size_t i = 0; i < n; i++)
        got = dec.FeedByte(wire[i], out) || got;
    CHECK(got);
    CHECK(out.cmd == olearia::UsbProto::CMD_PING && out.seq == 7u && out.len == sizeof(payload));
    CHECK(std::memcmp(out.payload, payload, sizeof(payload)) == 0);

    // Bad CRC must be rejected
    wire[n - 1u] ^= 0xFFu;
    got = false;
    for(size_t i = 0; i < n; i++)
        got = dec.FeedByte(wire[i], out) || got;
    CHECK(!got);
    CHECK(dec.GetBadCrcCount() == 1u);

    // Chunked .olr upload receiver
    std::vector<uint8_t> src(1000u);
    for(size_t i = 0; i < src.size(); i++)
        src[i] = static_cast<uint8_t>((i * 37u) & 0xFFu);
    const uint32_t src_crc = olearia::ComputeCrc32(src.data(), src.size());

    std::vector<uint8_t>               dst(2048u, 0);
    olearia::UsbProto::HotUploadReceiver rx(dst.data(), dst.size());

    olearia::UsbProto::Frame f{};
    f.cmd = olearia::UsbProto::CMD_UPLOAD_BEGIN;
    f.len = 8u;
    const uint32_t sz = static_cast<uint32_t>(src.size());
    std::memcpy(f.payload, &sz, 4u);
    std::memcpy(f.payload + 4u, &src_crc, 4u);
    CHECK(rx.HandleCommand(f) == 0u);

    for(size_t off = 0; off < src.size(); off += 300u)
    {
        const size_t chunk = (src.size() - off < 300u) ? (src.size() - off) : 300u;
        const uint32_t o   = static_cast<uint32_t>(off);
        f.cmd              = olearia::UsbProto::CMD_UPLOAD_CHUNK;
        f.len              = static_cast<uint16_t>(4u + chunk);
        std::memcpy(f.payload, &o, 4u);
        std::memcpy(f.payload + 4u, src.data() + off, chunk);
        CHECK(rx.HandleCommand(f) == 0u);
    }

    f.cmd = olearia::UsbProto::CMD_UPLOAD_END;
    f.len = 0u;
    CHECK(rx.HandleCommand(f) == 0u);
    CHECK(rx.IsComplete());
    CHECK(std::memcmp(dst.data(), src.data(), src.size()) == 0);
}

void FakeUsbTx(const uint8_t* data, size_t len, void* user)
{
    auto* tx = static_cast<std::vector<uint8_t>*>(user);
    tx->insert(tx->end(), data, data + len);
}

bool DecodeFirstResponse(const std::vector<uint8_t>& tx, olearia::UsbProto::Frame& out)
{
    olearia::UsbProto::FrameDecoder dec;
    for(uint8_t b : tx)
    {
        if(dec.FeedByte(b, out))
            return true;
    }
    return false;
}

void TestUsbService()
{
    std::vector<uint8_t> upload_buf(1024u, 0);
    std::vector<uint8_t> tx;
    olearia::UsbService  svc(upload_buf.data(), upload_buf.size(), &FakeUsbTx, &tx);

    olearia::UsbService::StatusSnapshot st{23u, 2u, 0x05u, 0u};
    svc.SetStatus(st);

    olearia::UsbService::CrashSnapshot cr{};
    cr.cfsr        = 0x82u;
    cr.pc          = 0x24040668u;
    cr.crash_count = 1u;
    std::strncpy(cr.applet_name, "chaos.olr", sizeof(cr.applet_name) - 1);
    svc.SetCrash(cr);

    uint8_t                  wire[olearia::UsbProto::kMaxFrame];
    olearia::UsbProto::Frame resp{};

    // PING
    size_t n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_PING, 1u, nullptr, 0u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK && resp.seq == 1u);
    CHECK(resp.len == 1u && resp.payload[0] == olearia::UsbProto::kVersion);

    // STATUS
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_STATUS, 2u, nullptr, 0u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK && resp.len == 4u);
    CHECK(resp.payload[0] == 23u && resp.payload[1] == 2u && resp.payload[2] == 0x05u);

    // GET_CRASH
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_GET_CRASH, 3u, nullptr, 0u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK && resp.len == 60u);
    CHECK(std::strcmp(reinterpret_cast<const char*>(resp.payload + 28u), "chaos.olr") == 0);

    // RUN_HOT before upload must return ERR_BAD_STATE
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_RUN_HOT, 4u, nullptr, 0u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_ERR
          && resp.payload[0] == olearia::UsbProto::ERR_BAD_STATE);

    // Complete upload + RUN_HOT
    const uint8_t  blob[8] = {0x4F, 0x4C, 0x52, 0x41, 1, 2, 3, 4};
    const uint32_t sz      = sizeof(blob);
    const uint32_t crc     = olearia::ComputeCrc32(blob, sizeof(blob));
    uint8_t        begin[8];
    std::memcpy(begin, &sz, 4u);
    std::memcpy(begin + 4u, &crc, 4u);
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_UPLOAD_BEGIN, 5u, begin, 8u, wire, sizeof(wire));
    svc.FeedBytes(wire, n);

    uint8_t chunk[12] = {0, 0, 0, 0};
    std::memcpy(chunk + 4u, blob, sizeof(blob));
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_UPLOAD_CHUNK, 6u, chunk, sizeof(chunk), wire, sizeof(wire));
    svc.FeedBytes(wire, n);

    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_UPLOAD_END, 7u, nullptr, 0u, wire, sizeof(wire));
    svc.FeedBytes(wire, n);

    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_RUN_HOT, 8u, nullptr, 0u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK);

    size_t uploaded = 0u;
    CHECK(svc.TakeRunHotRequest(&uploaded) && uploaded == sizeof(blob));
    CHECK(!svc.TakeRunHotRequest());
}

} // namespace

int main()
{
    TestCrc32();
    TestSdramArena();
    TestLivingTape();
    TestSceneDeck();
    TestHostSidecars();
    TestParamMapping();
    TestPatchCompat();
    TestQspiSettingsStore();
    TestUsbProtocol();
    TestUsbService();

    std::printf("[HOST TESTS] passed=%d failed=%d\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
