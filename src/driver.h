// The ASIO driver seen by the DAW: up to three real devices presented as one.
//
// The "master" device's callback drives the DAW and its audio is passed
// through untouched. Every other device ("slave") runs on its own clock and is
// joined to the master through its own pair of Bridge objects.
#pragma once
#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "bridge.h"
#include "config.h"
#include "guid.h"
#include "tray.h"

namespace dad {

struct DriverStatus {
    bool active = false, running = false;
    bool silent = false;  // no device is connected: the DAW runs on silence
    bool present[kDevices] = {};
    int master = -1;
    double rate[kDevices] = {};
    int buffer[kDevices] = {};
    double inputMs = 0, outputMs = 0;
    bool hasBridge = false, locked = false;
    double driftPpm[kDevices] = {};  // against the master
    int glitches = 0;                // all devices together
    int deviceGlitches[kDevices] = {};
};

class DualDriver final : public IASIO, private DeviceListener {
public:
    DualDriver();
    ~DualDriver();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    ASIOBool init(void* sysHandle) override;
    void getDriverName(char* name) override;
    ASIOInt32 getDriverVersion() override { return 1; }
    void getErrorMessage(char* text) override;
    ASIOError start() override;
    ASIOError stop() override;
    ASIOError getChannels(ASIOInt32* in, ASIOInt32* out) override;
    ASIOError getLatencies(ASIOInt32* in, ASIOInt32* out) override;
    ASIOError getBufferSize(ASIOInt32* lo, ASIOInt32* hi, ASIOInt32* preferred, ASIOInt32* step) override;
    ASIOError canSampleRate(ASIOSampleRate rate) override;
    ASIOError getSampleRate(ASIOSampleRate* rate) override;
    ASIOError setSampleRate(ASIOSampleRate rate) override;
    ASIOError getClockSources(ASIOClockSource* clocks, ASIOInt32* count) override;
    ASIOError setClockSource(ASIOInt32 reference) override;
    ASIOError getSamplePosition(ASIOSamples* pos, ASIOTimeStamp* stamp) override;
    ASIOError getChannelInfo(ASIOChannelInfo* info) override;
    ASIOError createBuffers(ASIOBufferInfo* infos, ASIOInt32 count, ASIOInt32 frames, ASIOCallbacks* callbacks) override;
    ASIOError disposeBuffers() override;
    ASIOError controlPanel() override;
    ASIOError future(ASIOInt32 selector, void* opt) override;
    ASIOError outputReady() override;

    DriverStatus status() const;
    // Opens a device's own settings window through the already loaded driver.
    bool openDevicePanel(const CLSID& clsid);
    void devicePanel(int device);
    // While held, the DAW is not asked to reload the driver: a window of ours is open.
    static void holdReloads(bool hold);
    const Config& config() const { return config_; }
    // Longest wait between callbacks and longest callback since the last call, seconds.
    void takeWorst(int device, double& gap, double& work) { gap = worstGap_[device].exchange(0); work = worstWork_[device].exchange(0); }
    void requestReset() { resetWanted_ = true; }

private:
    struct HostChannel {
        int device, channel;
        std::string name;
    };
    struct ActiveChannel {
        bool input;
        int hostIndex, device, channel;
        ASIOSampleType type;
        void* host[2];              // what the DAW reads or writes
        void* hardware[2];          // device buffers, master channels only
        std::vector<uint8_t> own;   // storage when `host` is not a device buffer
        std::vector<uint8_t> delay; // alignment delay line, bytes
        size_t delayPos = 0;
        int lane = -1;              // index inside the bridge, slave channels only
    };
    // Everything that belongs to one device that does not drive the DAW.
    struct Slave {
        bool open = false;          // the device answers and can be joined
        double rate = 48000;
        int frames = 0;             // block size; 0 = the DAW uses none of its channels
        bool outputReady = false;
        std::vector<ActiveChannel*> in, out;
        std::vector<void*> inHw[2], outHw[2];
        Bridge inBridge, outBridge;
        DeviceClock clock;
        Jitter jitter;
        // Scratch space: one set per audio thread.
        std::vector<std::vector<float>> masterScratch[2], scratch[2];
        std::vector<float*> masterScratchPtr[2], scratchPtr[2];
    };
    struct Use {
        bool in[kDevices] = {}, out[kDevices] = {};
        int frames[kDevices] = {};
    };
    struct Timing {
        BridgeConfig in[kDevices], out[kDevices];
        int masterInDelay = 0, masterOutDelay = 0;  // frames
        double inputSeconds = 0, outputSeconds = 0;
    };

    void onBufferSwitch(int device, int index, ASIOTime* time, ASIOBool direct) override;
    void onSampleRateChanged(int device, double rate) override;
    ASIOInt32 onMessage(int device, ASIOInt32 selector, ASIOInt32 value, void* message, double* opt) override;

    bool openDevices();
    int openSilence();
    void createDefaultConfig();
    Timing computeTiming(int frames, const Use& use) const;
    void applyTiming();
    int slaveBlockFor(int device, int frames) const;
    void learnJitter();
    void masterSwitch(int index, ASIOTime* time, ASIOBool direct);
    void slaveSwitch(int device, int index);
    void closeSlave(int device);
    void raisePriority(int device);
    void pushOutputs(int index);
    static void delayCopy(ActiveChannel& c, const void* src, void* dst, size_t bytes);
    void watchdog();
    void startWatchdog();
    void stopWatchdog();
    ASIOInt32 askHost(ASIOInt32 selector, ASIOInt32 value) const;
    bool ready() const { return master_ >= 0; }
    SubDevice& masterDev() { return devices_[master_]; }
    const SubDevice& masterDev() const { return devices_[master_]; }

    std::atomic<ULONG> refs_{1};
    HWND window_ = nullptr;
    std::string error_;
    Config config_;
    SubDevice devices_[kDevices];
    int master_ = -1;
    Slave slaves_[kDevices];  // by device number; the master's entry stays closed
    std::vector<HostChannel> hostIn_, hostOut_;
    ASIOSampleType bridgeType_ = ASIOSTInt32LSB;
    double rate_ = 48000;

    ASIOCallbacks* callbacks_ = nullptr;
    bool hostTimeInfo_ = false;
    int frames_ = 0;
    std::vector<std::unique_ptr<ActiveChannel>> active_;
    std::vector<ActiveChannel*> masterIn_, masterOut_;
    Timing timing_;
    DeviceClock masterClock_;
    Jitter masterJitter_;
    double hostLoad_ = 0;           // part of a block the DAW needs, learned
    Histogram loadHistogram_{0.02};
    std::atomic<double> blockStart_{0};

    enum PushState { Pushed, Pending, Pushing };
    std::atomic<int> push_{Pushed};
    std::atomic<int> currentIndex_{0};
    std::atomic<bool> hostSignals_{false};

    std::atomic<bool> running_{false}, resetWanted_{false};
    std::atomic<double> lastSwitch_[kDevices] = {};
    std::atomic<double> worstGap_[kDevices] = {}, worstWork_[kDevices] = {};
    std::atomic<int> threadPriority_[kDevices] = {}, threadRaised_[kDevices] = {};
    std::atomic<KAFFINITY> threadAffinity_[kDevices] = {};
    std::thread watchdog_;
    HANDLE stopEvent_ = nullptr;
    TrayIcon tray_;
};

// Implemented in panel.cpp. Returns true when the settings were changed.
bool showPanel(HWND owner, DualDriver* driver);

}  // namespace dad
