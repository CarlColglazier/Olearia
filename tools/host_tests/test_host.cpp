#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "olearia_sdk.h"
#include "olearia_applet.hpp"
#include "host/CascadeSense.hpp"
#include "host/Crc32.hpp"
#include "host/HostSidecars.hpp"
#include "host/LivingTape.hpp"
#include "host/QspiSettings.hpp"
#include "host/SceneDeck.hpp"
#include "host/SdramArena.hpp"
#include "host/UsbProtocol.hpp"
#include "host/UsbService.hpp"
#include "host/WavBounce.hpp"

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

void TestQspiSettingsStore()
{
    daisy::QSPIHandle qspi;
    qspi.Clear();

    olearia::QspiSettingsStore store(qspi);
    CHECK(!store.Init()); // blank flash -> defaults
    CHECK(store.Data().screensaver_timeout_ms == 30000u);
    CHECK(store.Data().guardrails_enabled == 1u);
    CHECK(Near(store.Data().ctrl_min[0], 0.0f));
    CHECK(Near(store.Data().ctrl_max[0], 1.0f));

    // First write -> sector A (seq=1)
    std::strncpy(store.Data().default_applet, "chaos.olr", sizeof(store.Data().default_applet) - 1);
    store.Data().screensaver_timeout_ms = 60000u;
    CHECK(store.Save());

    // Second write -> sector B (seq=2)
    std::strncpy(store.Data().default_applet, "tape_grain.olr", sizeof(store.Data().default_applet) - 1);
    store.Data().guardrails_enabled = 0u;
    store.Data().ctrl_min[2]        = 0.015f;
    store.Data().ctrl_max[2]        = 0.985f;
    CHECK(store.Save());

    // Reload -> must pick newest valid (sector B)
    olearia::QspiSettingsStore reload1(qspi);
    CHECK(reload1.Init());
    CHECK(std::strcmp(reload1.Data().default_applet, "tape_grain.olr") == 0);
    CHECK(reload1.Data().guardrails_enabled == 0u);
    CHECK(Near(reload1.Data().ctrl_min[2], 0.015f));
    CHECK(Near(reload1.Data().ctrl_max[2], 0.985f));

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

    // OLED capture (two 512B halves) + synthetic MIDI injection
    uint8_t fake_oled[1024];
    for(size_t i = 0; i < sizeof(fake_oled); i++)
        fake_oled[i] = static_cast<uint8_t>((i * 7u + 3u) & 0xFFu);
    svc.SetOledFramebuffer(fake_oled);

    const uint8_t half0 = 0u;
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_GET_OLED, 9u, &half0, 1u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK && resp.len == 512u
          && std::memcmp(resp.payload, fake_oled, 512u) == 0);

    const uint8_t half1 = 1u;
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_GET_OLED, 10u, &half1, 1u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK && resp.len == 512u
          && std::memcmp(resp.payload, fake_oled + 512u, 512u) == 0);

    struct MidiCapture
    {
        uint8_t bytes[6];
        size_t  count = 0u;
    } mcap;
    svc.SetMidiHandler(
        [](uint8_t st_b, uint8_t d1, uint8_t d2, void* u) {
            auto* c = static_cast<MidiCapture*>(u);
            if(c->count + 3u <= sizeof(c->bytes))
            {
                c->bytes[c->count++] = st_b;
                c->bytes[c->count++] = d1;
                c->bytes[c->count++] = d2;
            }
        },
        &mcap);

    const uint8_t midi_pay[6] = {0x90u, 60u, 100u, 0xF8u, 0u, 0u};
    n = olearia::UsbProto::EncodeFrame(
        olearia::UsbProto::CMD_INJECT_MIDI, 11u, midi_pay, sizeof(midi_pay), wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK && resp.len == 1u
          && resp.payload[0] == 2u);
    CHECK(mcap.count == 6u && std::memcmp(mcap.bytes, midi_pay, 6u) == 0);

    // Virtual UI input (CMD_UI_INPUT)
    struct UiCap
    {
        int16_t turns = 0;
        uint8_t btn   = 0u;
    } ucap;
    svc.SetUiInputHandler(
        [](int16_t turns, uint8_t btn, void* u) {
            auto* c  = static_cast<UiCap*>(u);
            c->turns = turns;
            c->btn   = btn;
        },
        &ucap);
    const uint8_t ui_pay[3] = {0xFEu, 0xFFu, olearia::UsbProto::BTN_CLICK}; // -2 turns + click
    n = olearia::UsbProto::EncodeFrame(
        olearia::UsbProto::CMD_UI_INPUT, 12u, ui_pay, sizeof(ui_pay), wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK);
    CHECK(ucap.turns == -2 && ucap.btn == olearia::UsbProto::BTN_CLICK);

    // Virtual CTRL/Gate override (CMD_SET_IO)
    struct IoCap
    {
        uint8_t  set_m = 0u;
        uint16_t c0    = 0u;
        uint8_t  gcmd  = 0u;
    } icap;
    svc.SetIoHandler(
        [](uint8_t sm, uint8_t, const uint16_t cu[4], uint8_t gc, void* u) {
            auto* c  = static_cast<IoCap*>(u);
            c->set_m = sm;
            c->c0    = cu[0];
            c->gcmd  = gc;
        },
        &icap);
    const uint8_t io_pay[11] = {0x01u, 0x00u, 0x00u, 0x80u, 0, 0, 0, 0, 0, 0, 0x10u};
    n = olearia::UsbProto::EncodeFrame(
        olearia::UsbProto::CMD_SET_IO, 13u, io_pay, sizeof(io_pay), wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK);
    CHECK(icap.set_m == 0x01u && icap.c0 == 0x8000u && icap.gcmd == 0x10u);

    // Applet list + Host action + Telemetry + Stimulus + VoctCal + SD save/delete
    svc.SetListAppletsHandler(
        [](uint8_t idx, uint8_t& total, uint8_t& flags, char out_name[22], char out_file[24], void*) -> bool {
            total = 2u;
            if(idx >= 2u)
                return false;
            flags = (idx == 0u) ? 0x05u : 0x00u;
            std::strcpy(out_name, (idx == 0u) ? "Reverb" : "TapeDelay");
            std::strcpy(out_file, (idx == 0u) ? "builtin" : "tape_delay.olr");
            return true;
        });
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_LIST_APPLETS, 14u, nullptr, 0u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK
          && resp.len == (2u + 2u * olearia::UsbService::kAppletEntrySize)
          && resp.payload[0] == 2u && resp.payload[1] == 2u);

    olearia::UsbService::TelemetrySnapshot tel{};
    tel.cpu_permille     = 145u;
    tel.cpu_max_permille = 210u;
    tel.active_index     = 1u;
    tel.applet_count     = 7u;
    tel.bpm              = 128.0f;
    std::strcpy(tel.applet_name, "TapeDelay");
    svc.SetTelemetry(tel);
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_TELEMETRY, 15u, nullptr, 0u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK
          && resp.len == olearia::UsbService::kTelemetryBytes
          && resp.payload[4] == 1u && resp.payload[5] == 7u);

    struct StimCap
    {
        uint8_t mode = 0u;
        float   freq = 0.0f;
    } scap;
    svc.SetStimulusHandler(
        [](uint8_t mode, uint8_t, float freq, float, void* u) {
            auto* c = static_cast<StimCap*>(u);
            c->mode = mode;
            c->freq = freq;
        },
        &scap);
    uint8_t stim_pay[10] = {olearia::UsbProto::STIM_SINE, 0x21u};
    const float f440     = 440.0f;
    const float a05      = 0.5f;
    std::memcpy(stim_pay + 2u, &f440, 4u);
    std::memcpy(stim_pay + 6u, &a05, 4u);
    n = olearia::UsbProto::EncodeFrame(
        olearia::UsbProto::CMD_SET_STIMULUS, 16u, stim_pay, sizeof(stim_pay), wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK
          && scap.mode == olearia::UsbProto::STIM_SINE && fabsf(scap.freq - 440.0f) < 1e-4f);

    struct SdCap
    {
        char   saved[32]   = {0};
        char   deleted[32] = {0};
        size_t sz          = 0u;
    } sdcap;
    svc.SetSdHandlers(
        [](const char* fn, const uint8_t*, size_t s, void* u) -> bool {
            auto* c = static_cast<SdCap*>(u);
            std::strncpy(c->saved, fn, sizeof(c->saved) - 1u);
            c->sz = s;
            return true;
        },
        [](const char* fn, void* u) -> bool {
            auto* c = static_cast<SdCap*>(u);
            std::strncpy(c->deleted, fn, sizeof(c->deleted) - 1u);
            return true;
        },
        &sdcap);

    uint8_t begin_named[40] = {0};
    std::memcpy(begin_named, &sz, 4u);
    std::memcpy(begin_named + 4u, &crc, 4u);
    std::strcpy(reinterpret_cast<char*>(begin_named + 8u), "tape_delay.olr");
    n = olearia::UsbProto::EncodeFrame(
        olearia::UsbProto::CMD_UPLOAD_BEGIN, 17u, begin_named, sizeof(begin_named), wire, sizeof(wire));
    svc.FeedBytes(wire, n);
    n = olearia::UsbProto::EncodeFrame(
        olearia::UsbProto::CMD_UPLOAD_CHUNK, 18u, chunk, sizeof(chunk), wire, sizeof(wire));
    svc.FeedBytes(wire, n);
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_UPLOAD_END, 19u, nullptr, 0u, wire, sizeof(wire));
    svc.FeedBytes(wire, n);
    n = olearia::UsbProto::EncodeFrame(olearia::UsbProto::CMD_SAVE_SD, 20u, nullptr, 0u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK
          && std::strcmp(sdcap.saved, "tape_delay.olr") == 0 && sdcap.sz == sizeof(blob));

    const char* del_name = "compat_trem.olr";
    n = olearia::UsbProto::EncodeFrame(
        olearia::UsbProto::CMD_DELETE_SD, 21u, reinterpret_cast<const uint8_t*>(del_name), 15u, wire, sizeof(wire));
    tx.clear();
    svc.FeedBytes(wire, n);
    CHECK(DecodeFirstResponse(tx, resp) && resp.cmd == olearia::UsbProto::RESP_OK
          && std::strcmp(sdcap.deleted, "compat_trem.olr") == 0);
}

void TestCascadeSense()
{
    olearia::CascadeSense cs;
    float                 ch[4][16];
    const float*          ptrs[4] = {ch[0], ch[1], ch[2], ch[3]};

    // 1. Silence -> mask 0x00
    std::memset(ch, 0, sizeof(ch));
    for(int b = 0; b < 10; b++)
        cs.ProcessBlock(ptrs, 16);
    CHECK(cs.GetMask() == 0x00u);

    // 2. Normalled cascade IN1 -> IN2 -> IN3 -> IN4 (with 3% resistor tolerance delta)
    for(int b = 0; b < 20; b++)
    {
        for(int i = 0; i < 16; i++)
        {
            const float s = 0.4f * sinf(0.25f * static_cast<float>(b * 16 + i));
            ch[0][i]      = s;
            ch[1][i]      = s * 0.98f;
            ch[2][i]      = s * 1.01f;
            ch[3][i]      = s * 0.99f;
        }
        cs.ProcessBlock(ptrs, 16);
    }
    CHECK(cs.GetMask() == 0x01u); // IN1 active, IN2..4 normalled

    // 3. Patch external 35-sample-delayed signal (codec insert loop!) into IN3 while IN4 stays normalled to IN3
    for(int b = 0; b < 20; b++)
    {
        for(int i = 0; i < 16; i++)
        {
            const int   t   = b * 16 + i;
            // 440 Hz @ 48 kHz (0.0576 rad/sample) with 35-sample codec round-trip delay
            const float s1  = 0.4f * sinf(0.0576f * static_cast<float>(t));
            const float sfb = 0.35f * sinf(0.0576f * static_cast<float>(t - 35));
            ch[0][i]        = s1;
            ch[1][i]        = s1;
            ch[2][i]        = sfb;
            ch[3][i]        = sfb; // IN4 unpatched -> normalled to IN3!
        }
        cs.ProcessBlock(ptrs, 16);
    }
    CHECK(cs.GetMask() == 0x05u); // IN1 active + IN3 patched; IN2 & IN4 normalled!

    // 4. Pause between notes (silence) -> holds IN3 patched state without chatter
    std::memset(ch, 0, sizeof(ch));
    for(int b = 0; b < 10; b++)
        cs.ProcessBlock(ptrs, 16);
    CHECK((cs.GetMask() & 0x04u) != 0u);
}

void TestWavBounce()
{
    uint8_t hdr[44];
    CHECK(olearia::WavBounce::EncodeHeader(hdr, 100u, 48000u) == 44u);
    CHECK(std::memcmp(hdr, "RIFF", 4u) == 0);
    CHECK(std::memcmp(hdr + 8u, "WAVEfmt ", 8u) == 0);
    CHECK(std::memcmp(hdr + 36u, "data", 4u) == 0);

    // Ring buffer of capacity 4, write_head wrapped to 1, valid_frames = 4 -> chronological order: 1, 2, 3, 0
    const float c0[4] = {0.4f, 0.1f, 0.2f, 0.3f};
    const float c1[4] = {-0.4f, -0.1f, -0.2f, -0.3f};
    const float c2[4] = {2.5f, 0.0f, 0.5f, -2.5f}; // tests +/-1.0 clamping
    const float c3[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const float* ptrs[4] = {c0, c1, c2, c3};

    OleariaLivingTapeInfo info{};
    info.channels        = ptrs;
    info.capacity_frames = 4u;
    info.valid_frames    = 4u;
    info.write_head      = 1u;

    uint8_t pcm[32];
    CHECK(olearia::WavBounce::EncodeTapeChunkPcm16(info, 0u, 4u, pcm) == 32u);

    auto read_i16 = [&](size_t frame, size_t ch_idx) -> int16_t {
        const size_t off = frame * 8u + ch_idx * 2u;
        const uint16_t u = static_cast<uint16_t>(pcm[off])
                           | static_cast<uint16_t>(static_cast<uint16_t>(pcm[off + 1u]) << 8u);
        return static_cast<int16_t>(u);
    };

    // Frame 0 in WAV must come from ring index 1 (0.1f), Frame 3 from ring index 0 (0.4f, clamped +1.0 on ch2)
    CHECK(std::abs(static_cast<int>(read_i16(0, 0)) - 3277) <= 1);
    CHECK(std::abs(static_cast<int>(read_i16(1, 0)) - 6553) <= 1);
    CHECK(std::abs(static_cast<int>(read_i16(2, 0)) - 9830) <= 1);
    CHECK(std::abs(static_cast<int>(read_i16(3, 0)) - 13107) <= 1);
    CHECK(read_i16(3, 2) == 32767);  // +2.5f clamped to +32767
    CHECK(read_i16(2, 2) == -32767); // -2.5f clamped to -32767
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
    TestQspiSettingsStore();
    TestUsbProtocol();
    TestUsbService();
    TestCascadeSense();
    TestWavBounce();

    std::printf("[HOST TESTS] passed=%d failed=%d\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
