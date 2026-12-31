#include "driver.h"

#include <algorithm>
#include <avrt.h>
#include <cfgmgr32.h>
#include <cstring>
#include <iterator>
#include <mutex>

#include "samples.h"

namespace dad {

static std::atomic<double> g_deviceArrival{0};
static std::atomic<int> g_panelsOpen{0};

// A device that opens but never delivers audio would make the DAW reload us for
// ever. After two stalls in a row it is treated as absent until it is plugged in
// again or the settings change. Static, because each reload is a new instance.
struct StallRecord {
    CLSID clsid{};
    int count = 0;
    double when = 0;
};
static std::mutex g_stallMutex;
static StallRecord g_stalls[kDevices];

static void recordStall(const CLSID& clsid) {
    std::lock_guard lock(g_stallMutex);
    StallRecord* r = nullptr;
    for (auto& known : g_stalls)
        if (IsEqualCLSID(known.clsid, clsid)) r = &known;
    if (!r) {
        r = std::min_element(std::begin(g_stalls), std::end(g_stalls), [](const auto& x, const auto& y) { return x.when < y.when; });
        *r = {clsid, 0, 0};
    }
    const double now = nowSeconds();
    r->count = now - r->when < 30 ? r->count + 1 : 1;
    r->when = now;
}

static bool isQuarantined(const CLSID& clsid) {
    std::lock_guard lock(g_stallMutex);
    for (const auto& r : g_stalls)
        if (r.count >= 2 && IsEqualCLSID(r.clsid, clsid) && g_deviceArrival < r.when) return true;
    return false;
}

static void clearStalls() {
    std::lock_guard lock(g_stallMutex);
    for (auto& r : g_stalls) r = {};
}

static DWORD CALLBACK onDeviceArrival(HCMNOTIFICATION, void*, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA, DWORD) {
    if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL) g_deviceArrival = nowSeconds();
    return ERROR_SUCCESS;
}

DualDriver::DualDriver() { nowSeconds(); }

DualDriver::~DualDriver() {
    tray_.hide();
    stop();
    disposeBuffers();
}

HRESULT DualDriver::QueryInterface(REFIID iid, void** object) {
    if (!object) return E_POINTER;
    if (iid == IID_IUnknown || iid == CLSID_Trialito) {
        *object = static_cast<IASIO*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}
ULONG DualDriver::AddRef() { return ++refs_; }
ULONG DualDriver::Release() {
    const ULONG n = --refs_;
    if (n == 0) delete this;
    return n;
}

// ---------------------------------------------------------------- opening

void DualDriver::createDefaultConfig() {
    config_ = Config{};
    int found = 0;
    for (const auto& d : listInstalledDrivers()) {
        SubDevice probe;
        std::string error;
        if (!probe.open(d.clsid, window_, error)) continue;
        config_.device[found].name = d.name;
        config_.device[found].clsid = d.clsid;
        if (++found == 2) break;
    }
    config_.device[0].useInputs = found > 0;
    config_.device[0].useOutputs = found == 1;
    config_.device[1].useOutputs = found == 2;
    if (found > 0) saveConfig(config_);
}

// With every device off, failing would make some DAWs mark the driver as broken and ask
// about it at the next start. Known devices are replaced by silence until one returns.
int DualDriver::openSilence() {
    Layout known[kDevices];
    bool usable[kDevices] = {};
    for (int i = 0; i < kDevices; ++i) {
        const DeviceConfig& c = config_.device[i];
        if (!c.isSet() || (!c.useInputs && !c.useOutputs)) continue;
        known[i] = loadLayout(c.clsid);
        usable[i] = known[i].inputs.size() + known[i].outputs.size() > 0;
    }
    const int device = chooseMaster(config_, usable);
    if (device < 0) return -1;
    devices_[device].openSilent(known[device].inputs, known[device].outputs, rate_);
    logLine("no device connected: running on silence until one returns");
    return device;
}

bool DualDriver::openDevices() {
    for (auto& d : devices_) d.close();
    for (auto& other : slaves_) other.open = false;
    master_ = -1;
    hostIn_.clear();
    hostOut_.clear();
    if (!loadConfig(config_)) createDefaultConfig();
    loadLanguage();

    bool available[kDevices] = {};
    std::string problems;
    for (int i = 0; i < kDevices; ++i) {
        const DeviceConfig& c = config_.device[i];
        if (!c.isSet() || (!c.useInputs && !c.useOutputs)) continue;
        std::string error;
        if (isQuarantined(c.clsid)) error = tr("the device opens but does not deliver audio", "el equipo abre pero no entrega audio");
        else available[i] = devices_[i].open(c.clsid, window_, error);
        if (available[i])
            saveLayout(c.clsid, {devices_[i].inputs, devices_[i].outputs});
        else
            problems += (problems.empty() ? "" : " / ") + error;
        logLine("open %ls: %s", c.name.c_str(), available[i] ? "ok" : error.c_str());
    }
    master_ = chooseMaster(config_, available);
    if (master_ < 0) master_ = openSilence();
    if (master_ < 0) {
        error_ = problems.empty() ? tr("No device selected", "No hay ningun equipo elegido") : problems;
        return false;
    }
    for (int d = 0; d < kDevices; ++d) {
        if (d == master_ || !available[d]) continue;
        slaves_[d].open = true;
        for (const auto* list : {&devices_[d].inputs, &devices_[d].outputs})
            for (const auto& c : *list)
                if (!isSupportedType(c.type)) slaves_[d].open = false;
        if (!slaves_[d].open) {
            logLine("device %d uses an unsupported sample format", d + 1);
            closeSlave(d);
        }
    }

    rate_ = masterDev().sampleRate();
    if (rate_ <= 0) rate_ = masterDev().selectRate(48000, false);
    if (rate_ <= 0) {
        error_ = tr("The clock device has no valid sample rate", "El reloj principal no tiene una frecuencia de muestreo valida");
        for (int d = 0; d < kDevices; ++d) closeSlave(d);
        master_ = -1;
        return false;
    }
    for (int d = 0; d < kDevices; ++d) {
        if (!slaves_[d].open) continue;
        slaves_[d].rate = devices_[d].selectRate(rate_, false);
        if (slaves_[d].rate <= 0) closeSlave(d);
    }

    int recording = 0, playing = 0;
    for (const auto& c : config_.device) {
        recording += c.isSet() && c.useInputs;
        playing += c.isSet() && c.useOutputs;
    }
    const bool mixedIn = recording > 1, mixedOut = playing > 1;
    for (int i = 0; i < kDevices; ++i) {
        const DeviceConfig& c = config_.device[i];
        if (!c.isSet()) continue;
        const Layout layout = devices_[i].isOpen() ? Layout{devices_[i].inputs, devices_[i].outputs} : loadLayout(c.clsid);
        const std::string prefix = std::to_string(i + 1) + ": ";
        for (size_t k = 0; c.useInputs && k < layout.inputs.size(); ++k)
            hostIn_.push_back({i, static_cast<int>(k), (mixedIn ? prefix : "") + layout.inputs[k].name});
        for (size_t k = 0; c.useOutputs && k < layout.outputs.size(); ++k)
            hostOut_.push_back({i, static_cast<int>(k), (mixedOut ? prefix : "") + layout.outputs[k].name});
    }
    // Use one sample format for every channel: some hosts expect that.
    const auto& channels = masterDev().outputs.empty() ? masterDev().inputs : masterDev().outputs;
    bridgeType_ = isSupportedType(channels[0].type) ? channels[0].type : ASIOSTInt32LSB;
    return true;
}

void DualDriver::closeSlave(int device) {
    if (device == master_) return;
    slaves_[device].open = false;
    devices_[device].close();
}

ASIOBool DualDriver::init(void* sysHandle) {
    window_ = static_cast<HWND>(sysHandle);
    stop();
    disposeBuffers();
    if (!openDevices()) {
        tray_.hide();
        return ASIOFalse;
    }
    tray_.show(this);
    return ASIOTrue;
}

void DualDriver::getDriverName(char* name) { strcpy_s(name, kASIODriverNameLength, "Trialito - 3 Audio Devices"); }
void DualDriver::getErrorMessage(char* text) { strncpy_s(text, kASIOErrorMessageLength, error_.c_str(), _TRUNCATE); }

// ---------------------------------------------------------------- format queries

ASIOError DualDriver::getChannels(ASIOInt32* in, ASIOInt32* out) {
    if (!in || !out) return ASE_InvalidParameter;
    *in = static_cast<ASIOInt32>(hostIn_.size());
    *out = static_cast<ASIOInt32>(hostOut_.size());
    return ready() && *in + *out > 0 ? ASE_OK : ASE_NotPresent;
}

ASIOError DualDriver::getBufferSize(ASIOInt32* lo, ASIOInt32* hi, ASIOInt32* preferred, ASIOInt32* step) {
    if (!ready()) return ASE_NotPresent;
    return masterDev().asio()->getBufferSize(lo, hi, preferred, step);
}

ASIOError DualDriver::canSampleRate(ASIOSampleRate rate) {
    // The other devices do not need to support it: the bridges convert.
    return ready() ? masterDev().asio()->canSampleRate(rate) : ASE_NotPresent;
}

ASIOError DualDriver::getSampleRate(ASIOSampleRate* rate) {
    if (!rate) return ASE_InvalidParameter;
    if (!ready()) return ASE_NotPresent;
    *rate = rate_;
    return ASE_OK;
}

ASIOError DualDriver::setSampleRate(ASIOSampleRate rate) {
    if (!ready()) return ASE_NotPresent;
    if (rate == 0) return ASE_NoClock;  // external sync is configured on the device itself
    // Ask the hardware: its own panel may have changed the rate behind our back.
    if (std::fabs(rate - rate_) < 0.5 && std::fabs(rate - masterDev().sampleRate()) < 0.5) return ASE_OK;
    if (masterDev().selectRate(rate, true) <= 0) return ASE_NoClock;
    rate_ = rate;
    for (int d = 0; d < kDevices; ++d) {
        if (!slaves_[d].open) continue;
        const double other = devices_[d].selectRate(rate, false);
        if (other > 0) slaves_[d].rate = other;
    }
    if (running_) requestReset();
    else if (!active_.empty()) applyTiming();
    return ASE_OK;
}

ASIOError DualDriver::getClockSources(ASIOClockSource* clocks, ASIOInt32* count) {
    if (!clocks || !count || *count < 1) return ASE_InvalidParameter;
    if (!ready()) return ASE_NotPresent;
    clocks[0] = {};
    clocks[0].associatedChannel = -1;
    clocks[0].associatedGroup = -1;
    clocks[0].isCurrentSource = ASIOTrue;
    strncpy_s(clocks[0].name, masterDev().name.c_str(), _TRUNCATE);
    *count = 1;
    return ASE_OK;
}
ASIOError DualDriver::setClockSource(ASIOInt32 reference) { return reference == 0 ? ASE_OK : ASE_InvalidParameter; }

ASIOError DualDriver::getSamplePosition(ASIOSamples* pos, ASIOTimeStamp* stamp) {
    return ready() ? masterDev().asio()->getSamplePosition(pos, stamp) : ASE_NotPresent;
}

ASIOError DualDriver::getChannelInfo(ASIOChannelInfo* info) {
    if (!info) return ASE_InvalidParameter;
    const auto& list = info->isInput ? hostIn_ : hostOut_;
    if (!ready() || info->channel < 0 || info->channel >= static_cast<int>(list.size())) return ASE_InvalidParameter;
    const HostChannel& h = list[info->channel];
    info->channelGroup = h.device;
    info->type = h.device == master_ ? (info->isInput ? masterDev().inputs : masterDev().outputs)[h.channel].type : bridgeType_;
    info->isActive = ASIOFalse;
    for (const auto& a : active_)
        if (a->input == (info->isInput != ASIOFalse) && a->hostIndex == info->channel) info->isActive = ASIOTrue;
    strncpy_s(info->name, h.name.c_str(), _TRUNCATE);
    return ASE_OK;
}

// ---------------------------------------------------------------- timing

DualDriver::Timing DualDriver::computeTiming(int frames, const Use& use) const {
    Timing t;
    ASIOInt32 mi = 0, mo = 0;
    masterDev().asio()->getLatencies(&mi, &mo);
    const double masterInLat = mi / rate_, masterOutLat = mo / rate_;
    double slaveInLat[kDevices] = {}, slaveOutLat[kDevices] = {};
    double latestIn = 0, latestOut = 0;  // among the slaves
    int inputs = use.in[master_], outputs = use.out[master_];
    int inputDevice = master_, outputDevice = master_;
    for (int d = 0; d < kDevices; ++d) {
        if (!slaves_[d].open) continue;
        const Slave& s = slaves_[d];
        ASIOInt32 si = 0, so = 0;
        devices_[d].asio()->getLatencies(&si, &so);
        static constexpr double kExtra[] = {0.0001, 0.0005, 0.0015};
        static constexpr double kLoad[] = {0.25, 0.5, 1.0};
        const int m = static_cast<int>(config_.margin);
        const double load = std::max(kLoad[m], hostLoad_);
        BridgeConfig &in = t.in[d], &out = t.out[d];
        in.producerRate = out.consumerRate = s.rate;
        in.consumerRate = out.producerRate = rate_;
        in.producerBlock = out.consumerBlock = use.frames[d];
        in.consumerBlock = out.producerBlock = frames;
        // Worst case: the sender's block comes late just when the receiver runs early.
        in.marginSeconds = kExtra[m] + s.jitter.late + masterJitter_.early;
        // Playback leaves the DAW only after it finished computing the block.
        out.marginSeconds = kExtra[m] + masterJitter_.late + s.jitter.early + load * frames / rate_;

        const auto delayOf = [](const BridgeConfig& c) {
            Bridge b;
            b.configure(c);
            return b.addedSeconds();
        };
        if (use.in[d]) {
            slaveInLat[d] = si / s.rate + delayOf(in);
            latestIn = std::max(latestIn, slaveInLat[d]);
            ++inputs;
            inputDevice = d;
        }
        if (use.out[d]) {
            slaveOutLat[d] = so / s.rate + delayOf(out);
            latestOut = std::max(latestOut, slaveOutLat[d]);
            ++outputs;
            outputDevice = d;
        }
    }
    // Alignment: everything waits for the device that takes longest.
    const bool masterIn = use.in[master_], masterOut = use.out[master_];
    if (config_.align) {
        const double in = masterIn ? std::max(masterInLat, latestIn) : latestIn;
        const double out = masterOut ? std::max(masterOutLat, latestOut) : latestOut;
        if (masterIn) t.masterInDelay = static_cast<int>(std::lround((in - masterInLat) * rate_));
        if (masterOut) t.masterOutDelay = static_cast<int>(std::lround((out - masterOutLat) * rate_));
        for (int d = 0; d < kDevices; ++d) {
            if (!slaves_[d].open) continue;
            if (use.in[d]) t.in[d].alignSeconds = in - slaveInLat[d];
            if (use.out[d]) t.out[d].alignSeconds = out - slaveOutLat[d];
        }
    }
    // Without alignment only one value fits the DAW: the untouched device's.
    const auto told = [this](bool master, double own, double latest) {
        if (!master && latest > 0) return latest;
        return config_.align ? std::max(own, latest) : own;
    };
    double inLat = told(masterIn, masterInLat, latestIn), outLat = told(masterOut, masterOutLat, latestOut);
    // Recordings are placed by the sum of both figures, so one of them can carry it all.
    // Only a pair can be measured with a cable: one device that records and another that plays.
    if (inputs == 1 && outputs == 1 && inputDevice != outputDevice)
        inLat += loadHiddenLatency(config_.device[inputDevice].clsid, config_.device[outputDevice].clsid, rate_, frames);
    t.inputSeconds = inLat;
    t.outputSeconds = outLat;
    return t;
}

ASIOError DualDriver::getLatencies(ASIOInt32* in, ASIOInt32* out) {
    if (!in || !out) return ASE_InvalidParameter;
    if (!ready()) return ASE_NotPresent;
    Timing t = timing_;
    if (active_.empty()) {
        ASIOInt32 lo, hi, preferred = 512, step;
        masterDev().asio()->getBufferSize(&lo, &hi, &preferred, &step);
        Use use;
        for (int d = 0; d < kDevices; ++d) {
            if (d != master_ && !slaves_[d].open) continue;
            use.in[d] = config_.device[d].useInputs;
            use.out[d] = config_.device[d].useOutputs;
            if (d != master_) use.frames[d] = slaveBlockFor(d, preferred);
        }
        t = computeTiming(preferred, use);
    }
    *in = static_cast<ASIOInt32>(std::lround(t.inputSeconds * rate_));
    *out = static_cast<ASIOInt32>(std::lround(t.outputSeconds * rate_));
    return ASE_OK;
}

// ---------------------------------------------------------------- buffers

// The other devices only copy and resample, so they can use smaller blocks than
// the DAW and save latency.
int DualDriver::slaveBlockFor(int device, int frames) const {
    if (!slaves_[device].open) return 0;
    const double inSlaveTime = frames * slaves_[device].rate / rate_;
    int divisor = config_.margin == Margin::Low ? 4 : config_.margin == Margin::Balanced ? 2 : 1;
    if (loadUneven(config_.device[device].clsid) || !isMeasured(config_.device[device].clsid)) divisor = 1;  // small blocks arrive in bursts there
    const int floor = config_.margin == Margin::Low ? 32 : 64;
    return devices_[device].fitBufferSize(std::max(static_cast<int>(inSlaveTime / divisor), std::min(floor, static_cast<int>(inSlaveTime))));
}

ASIOError DualDriver::createBuffers(ASIOBufferInfo* infos, ASIOInt32 count, ASIOInt32 frames, ASIOCallbacks* callbacks) {
    if (!ready()) return ASE_NotPresent;
    if (!infos || !callbacks || count <= 0 || frames <= 0) return ASE_InvalidParameter;
    stop();
    disposeBuffers();

    std::vector<int> use[kDevices][2];  // [device][input]
    for (int i = 0; i < count; ++i) {
        const bool input = infos[i].isInput != ASIOFalse;
        const auto& list = input ? hostIn_ : hostOut_;
        if (infos[i].channelNum < 0 || infos[i].channelNum >= static_cast<int>(list.size())) return ASE_InvalidParameter;
        use[list[infos[i].channelNum].device][input].push_back(list[infos[i].channelNum].channel);
    }
    resetWanted_ = false;
    if (const double r = masterDev().sampleRate(); r > 0) rate_ = r;
    for (int d = 0; d < kDevices; ++d)
        if (slaves_[d].open)
            if (const double r = devices_[d].sampleRate(); r > 0) slaves_[d].rate = r;
    // Asked now because the clock device queries it while creating its buffers.
    hostTimeInfo_ = callbacks->bufferSwitchTimeInfo && callbacks->asioMessage && callbacks->asioMessage(kAsioSupportsTimeInfo, 0, nullptr, nullptr) == 1;
    // The clock device must run even if the DAW uses none of its channels.
    std::vector<int> masterIns = use[master_][1], masterOuts = use[master_][0];
    if (masterIns.empty() && masterOuts.empty()) (masterDev().inputs.empty() ? masterOuts : masterIns).push_back(0);
    if (!masterDev().createBuffers(this, master_, frames, masterIns, masterOuts)) {
        logLine("createBuffers failed on the clock device (%d frames)", frames);
        return ASE_InvalidMode;
    }
    frames_ = frames;
    for (int d = 0; d < kDevices; ++d) {
        slaves_[d].frames = 0;
        if (!slaves_[d].open || use[d][0].size() + use[d][1].size() == 0) continue;
        ASIOInt32 lo = 0, hi = 0, preferred = 0, step = 0;
        devices_[d].asio()->getBufferSize(&lo, &hi, &preferred, &step);
        for (const int size : {slaveBlockFor(d, frames), static_cast<int>(preferred)})
            if (slaves_[d].frames == 0 && size > 0 && devices_[d].createBuffers(this, d, size, use[d][1], use[d][0])) slaves_[d].frames = size;
        if (slaves_[d].frames == 0) {
            error_ = devices_[d].name + tr(" is busy or rejected the buffer size", " esta ocupado o no acepta el bloque elegido");
            logLine("createBuffers failed: %s", error_.c_str());
            for (auto& device : devices_) device.disposeBuffers();
            for (auto& s : slaves_) s.frames = 0;
            frames_ = 0;
            return ASE_HWMalfunction;
        }
    }
    hostLoad_ = loadHostLoad(frames_);
    masterJitter_ = loadJitter(config_.device[master_].clsid, frames_);
    for (int d = 0; d < kDevices; ++d)
        slaves_[d].jitter = slaves_[d].frames > 0 ? loadJitter(config_.device[d].clsid, slaves_[d].frames) : Jitter{};

    for (int i = 0; i < count; ++i) {
        auto c = std::make_unique<ActiveChannel>();
        c->input = infos[i].isInput != ASIOFalse;
        const HostChannel& h = (c->input ? hostIn_ : hostOut_)[infos[i].channelNum];
        c->hostIndex = infos[i].channelNum;
        c->device = h.device;
        c->channel = h.channel;
        const bool onMaster = h.device == master_;
        c->type = onMaster ? (c->input ? masterDev().inputs : masterDev().outputs)[h.channel].type : bridgeType_;
        for (int half = 0; half < 2; ++half)
            c->hardware[half] = !onMaster ? nullptr : c->input ? masterDev().inputBuffer(h.channel, half) : masterDev().outputBuffer(h.channel, half);
        if (onMaster) (c->input ? masterIn_ : masterOut_).push_back(c.get());
        else if (Slave& s = slaves_[h.device]; s.frames > 0) {
            auto& lanes = c->input ? s.in : s.out;
            c->lane = static_cast<int>(lanes.size());
            lanes.push_back(c.get());
            for (int half = 0; half < 2; ++half)
                (c->input ? s.inHw : s.outHw)[half].push_back(c->input ? devices_[h.device].inputBuffer(h.channel, half) : devices_[h.device].outputBuffer(h.channel, half));
        }
        active_.push_back(std::move(c));
    }
    applyTiming();
    for (int i = 0; i < count; ++i)
        for (int half = 0; half < 2; ++half) infos[i].buffers[half] = active_[i]->host[half];

    callbacks_ = callbacks;
    hostSignals_ = false;
    for (int d = 0; d < kDevices; ++d) slaves_[d].outputReady = slaves_[d].frames > 0 && devices_[d].asio()->outputReady() == ASE_OK;
    startWatchdog();
    logLine("buffers: master %s %d@%.0f, latency in %.2f ms out %.2f ms", masterDev().name.c_str(), frames_, rate_, timing_.inputSeconds * 1000, timing_.outputSeconds * 1000);
    for (int d = 0; d < kDevices; ++d)
        if (slaves_[d].frames > 0) logLine("buffers: joined %s %d@%.0f", devices_[d].name.c_str(), slaves_[d].frames, slaves_[d].rate);
    return ASE_OK;
}

// Sizes every buffer that depends on rates or latencies. Audio must be stopped.
void DualDriver::applyTiming() {
    Use use;
    use.in[master_] = !masterIn_.empty();
    use.out[master_] = !masterOut_.empty();
    for (int d = 0; d < kDevices; ++d) {
        if (d == master_) continue;
        use.in[d] = !slaves_[d].in.empty();
        use.out[d] = !slaves_[d].out.empty();
        use.frames[d] = slaves_[d].frames;
    }
    timing_ = computeTiming(frames_, use);
    for (int d = 0; d < kDevices; ++d) {
        Slave& s = slaves_[d];
        timing_.in[d].channels = static_cast<int>(s.in.size());
        timing_.out[d].channels = static_cast<int>(s.out.size());
        if (s.frames == 0) continue;
        s.inBridge.configure(timing_.in[d]);
        s.outBridge.configure(timing_.out[d]);
    }
    for (auto& c : active_) {
        const size_t bytes = static_cast<size_t>(frames_) * bytesPerSample(c->type);
        const int delay = c->device != master_ ? 0 : c->input ? timing_.masterInDelay : timing_.masterOutDelay;
        c->delay.assign(static_cast<size_t>(delay) * bytesPerSample(c->type), 0);
        c->delayPos = 0;
        // Keep addresses stable once the DAW has them.
        if (c->own.empty()) c->own.assign(bytes * 2, 0);
        const bool direct = c->device == master_ && delay == 0;
        if (!callbacks_)
            for (int half = 0; half < 2; ++half) c->host[half] = direct ? c->hardware[half] : c->own.data() + half * bytes;
    }
    const auto scratch = [](std::vector<std::vector<float>>& data, std::vector<float*>& ptr, size_t lanes, int frames) {
        data.assign(lanes, std::vector<float>(frames));
        ptr.clear();
        for (auto& d : data) ptr.push_back(d.data());
    };
    for (auto& s : slaves_) {
        scratch(s.masterScratch[0], s.masterScratchPtr[0], s.in.size(), frames_);
        scratch(s.masterScratch[1], s.masterScratchPtr[1], s.out.size(), frames_);
        scratch(s.scratch[0], s.scratchPtr[0], s.in.size(), s.frames);
        scratch(s.scratch[1], s.scratchPtr[1], s.out.size(), s.frames);
    }
}

ASIOError DualDriver::disposeBuffers() {
    if (active_.empty()) return ASE_InvalidMode;
    stop();
    stopWatchdog();
    for (auto& d : devices_) d.disposeBuffers();
    callbacks_ = nullptr;
    active_.clear();
    masterIn_.clear();
    masterOut_.clear();
    for (auto& s : slaves_) {
        s.in.clear();
        s.out.clear();
        for (int half = 0; half < 2; ++half) {
            s.inHw[half].clear();
            s.outHw[half].clear();
        }
        s.frames = 0;
    }
    frames_ = 0;
    return ASE_OK;
}

ASIOError DualDriver::start() {
    if (active_.empty()) return ASE_InvalidMode;
    if (running_) return ASE_OK;
    masterClock_.reset(rate_);
    for (int d = 0; d < kDevices; ++d) {
        Slave& s = slaves_[d];
        if (s.frames == 0) continue;
        s.inBridge.configure(timing_.in[d]);
        s.outBridge.configure(timing_.out[d]);
        s.clock.reset(s.rate);
    }
    for (auto& c : active_) std::fill(c->delay.begin(), c->delay.end(), uint8_t{0});
    loadHistogram_.reset();
    push_ = Pushed;
    for (auto& last : lastSwitch_) last = nowSeconds();
    running_ = true;
    for (int d = 0; d < kDevices; ++d)
        if (slaves_[d].frames > 0 && devices_[d].asio()->start() != ASE_OK) logLine("device %d did not start", d + 1);
    const ASIOError result = masterDev().asio()->start();
    if (result != ASE_OK) {
        logLine("the clock device did not start: %d", result);
        running_ = false;
        for (int d = 0; d < kDevices; ++d)
            if (slaves_[d].frames > 0) devices_[d].asio()->stop();
    }
    return result;
}

ASIOError DualDriver::stop() {
    if (!running_) return ASE_OK;
    masterDev().asio()->stop();
    for (int d = 0; d < kDevices; ++d)
        if (slaves_[d].frames > 0) devices_[d].asio()->stop();
    running_ = false;
    learnJitter();
    const DriverStatus s = status();
    logLine("stop: glitches %d, host signals outputReady %d", s.glitches, hostSignals_.load() ? 1 : 0);
    for (int d = 0; d < kDevices; ++d)
        if (slaves_[d].frames > 0) logLine("stop: %s drift %.2f ppm, glitches %d", devices_[d].name.c_str(), s.driftPpm[d], s.deviceGlitches[d]);
    for (int d = 0; d < kDevices; ++d)
        if (slaves_[d].frames > 0) logLine("stop: device %d thread priority was %d, affinity %llx, raised %d", d + 1, threadPriority_[d].load(), static_cast<unsigned long long>(threadAffinity_[d].load()), threadRaised_[d].load());
    return ASE_OK;
}

// Remembers how regular each device really is, so the next start uses just the margin it needs.
void DualDriver::learnJitter() {
    if (std::none_of(std::begin(slaves_), std::end(slaves_), [](const Slave& s) { return s.frames > 0; })) return;
    const auto learn = [this](const DeviceClock& clock, int device, int frames, const Jitter& known) {
        Jitter j;
        if (!clock.jitter(j.early, j.late)) return;
        logLine("device %d timing at %d frames: %.2f ms early, %.2f ms late", device + 1, frames, j.early * 1000, j.late * 1000);
        // Grow at once, shrink slowly.
        j.early = std::max(j.early, known.early * 0.9);
        j.late = std::max(j.late, known.late * 0.9);
        saveJitter(config_.device[device].clsid, frames, j);
        // Well off its time: this driver copes better with larger blocks.
        const double block = frames / (device == master_ ? rate_ : slaves_[device].rate);
        if (device != master_ && std::max(j.early, j.late) > 0.7 * block) saveUneven(config_.device[device].clsid);
    };
    learn(masterClock_, master_, frames_, masterJitter_);
    for (int d = 0; d < kDevices; ++d)
        if (slaves_[d].frames > 0) learn(slaves_[d].clock, d, slaves_[d].frames, slaves_[d].jitter);
    double load = 0;
    if (!loadHistogram_.limit(static_cast<long long>(10 * rate_ / frames_), load)) return;
    logLine("the DAW needs up to %.0f%% of each block", load * 100);
    saveHostLoad(frames_, std::max(load, hostLoad_ * 0.9));
}

// ---------------------------------------------------------------- audio threads

// Some drivers (Line 6 Helix) call back on a thread that Windows lets wait while the DAW computes a
// block, and then deliver audio late. Done once per thread, by the thread itself.
void DualDriver::raisePriority(int device) {
    static thread_local bool done = false;
    if (done) return;
    done = true;
    const HANDLE self = GetCurrentThread();
    threadPriority_[device] = GetThreadPriority(self);
    GROUP_AFFINITY own{};
    GetThreadGroupAffinity(self, &own);
    threadAffinity_[device] = own.Mask;
    DWORD_PTR process = 0, system = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &process, &system) && process && (own.Mask & process) != process) SetThreadAffinityMask(self, process);
    DWORD task = 0;
    const HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    if (mm) AvSetMmThreadPriority(mm, AVRT_PRIORITY_CRITICAL);
    else SetThreadPriority(self, THREAD_PRIORITY_TIME_CRITICAL);
    threadRaised_[device] = mm ? 1 : 2;
}

void DualDriver::onBufferSwitch(int device, int index, ASIOTime* time, ASIOBool direct) {
    if (!running_.load(std::memory_order_acquire)) return;
    if (device != master_) raisePriority(device);
    const double begin = nowSeconds();
    const double gap = begin - lastSwitch_[device].load(std::memory_order_relaxed);
    if (gap > worstGap_[device].load(std::memory_order_relaxed)) worstGap_[device].store(gap, std::memory_order_relaxed);
    if (device == master_) masterSwitch(index, time, direct);
    else slaveSwitch(device, index);
    const double work = nowSeconds() - begin;
    if (work > worstWork_[device].load(std::memory_order_relaxed)) worstWork_[device].store(work, std::memory_order_relaxed);
}

void DualDriver::delayCopy(ActiveChannel& c, const void* src, void* dst, size_t bytes) {
    auto* in = static_cast<const uint8_t*>(src);
    auto* out = static_cast<uint8_t*>(dst);
    if (c.delay.empty()) {
        if (in != out) memcpy(out, in, bytes);
        return;
    }
    while (bytes > 0) {
        const size_t n = std::min(bytes, c.delay.size() - c.delayPos);
        if (in == out) {
            std::swap_ranges(out, out + n, c.delay.data() + c.delayPos);
        } else {
            memcpy(out, c.delay.data() + c.delayPos, n);
            memcpy(c.delay.data() + c.delayPos, in, n);
        }
        c.delayPos = (c.delayPos + n) % c.delay.size();
        in += n;
        out += n;
        bytes -= n;
    }
}

void DualDriver::masterSwitch(int index, ASIOTime* time, ASIOBool direct) {
    // A host that finishes blocks on another thread may be late: close the last one first.
    if (push_.load(std::memory_order_acquire) == Pending) pushOutputs(currentIndex_);
    while (push_.load(std::memory_order_acquire) == Pushing) YieldProcessor();

    const double raw = nowSeconds();
    const double now = masterClock_.tick(raw, frames_);
    lastSwitch_[master_].store(raw, std::memory_order_relaxed);

    for (ActiveChannel* c : masterIn_)
        delayCopy(*c, c->hardware[index], c->host[index], static_cast<size_t>(frames_) * bytesPerSample(c->type));
    for (Slave& s : slaves_) {
        if (s.in.empty()) continue;
        s.inBridge.read(s.masterScratchPtr[0].data(), frames_, s.clock.read(), now, raw);
        for (ActiveChannel* c : s.in) fromFloat(s.masterScratchPtr[0][c->lane], c->host[index], c->type, frames_);
    }

    blockStart_.store(raw, std::memory_order_relaxed);
    currentIndex_ = index;
    push_.store(Pending, std::memory_order_release);
    if (hostTimeInfo_ && time) callbacks_->bufferSwitchTimeInfo(time, index, direct);
    else callbacks_->bufferSwitch(index, direct);
    if (!hostSignals_.load(std::memory_order_relaxed)) pushOutputs(index);
}

void DualDriver::pushOutputs(int index) {
    int expected = Pending;
    if (!push_.compare_exchange_strong(expected, Pushing, std::memory_order_acq_rel)) return;
    loadHistogram_.add((nowSeconds() - blockStart_.load(std::memory_order_relaxed)) * rate_ / frames_);
    for (ActiveChannel* c : masterOut_)
        delayCopy(*c, c->host[index], c->hardware[index], static_cast<size_t>(frames_) * bytesPerSample(c->type));
    for (Slave& s : slaves_) {
        if (s.out.empty()) continue;
        for (ActiveChannel* c : s.out) toFloat(c->host[index], c->type, s.masterScratchPtr[1][c->lane], frames_);
        s.outBridge.write(s.masterScratchPtr[1].data(), frames_);
    }
    masterClock_.advance(frames_);
    push_.store(Pushed, std::memory_order_release);
}

ASIOError DualDriver::outputReady() {
    if (!ready()) return ASE_NotPresent;
    if (running_) {
        // From now on blocks are taken when the host says so, not when its callback returns.
        hostSignals_.store(true, std::memory_order_relaxed);
        pushOutputs(currentIndex_);
        masterDev().asio()->outputReady();
    }
    return ASE_OK;
}

void DualDriver::slaveSwitch(int device, int index) {
    const SubDevice& dev = devices_[device];
    Slave& s = slaves_[device];
    const double raw = nowSeconds();
    const double now = s.clock.tick(raw, s.frames);
    lastSwitch_[device].store(raw, std::memory_order_relaxed);

    for (size_t i = 0; i < s.in.size(); ++i)
        toFloat(s.inHw[index][i], dev.inputs[s.in[i]->channel].type, s.scratchPtr[0][i], s.frames);
    if (!s.in.empty()) s.inBridge.write(s.scratchPtr[0].data(), s.frames);
    s.clock.advance(s.frames);

    if (s.out.empty()) return;
    s.outBridge.read(s.scratchPtr[1].data(), s.frames, masterClock_.read(), now, raw);
    for (size_t i = 0; i < s.out.size(); ++i)
        fromFloat(s.scratchPtr[1][i], s.outHw[index][i], dev.outputs[s.out[i]->channel].type, s.frames);
    if (s.outputReady) dev.asio()->outputReady();
}

// ---------------------------------------------------------------- messages and recovery

ASIOInt32 DualDriver::askHost(ASIOInt32 selector, ASIOInt32 value) const {
    return callbacks_ && callbacks_->asioMessage ? callbacks_->asioMessage(selector, value, nullptr, nullptr) : 0;
}

void DualDriver::onSampleRateChanged(int device, double rate) {
    if (std::fabs(rate - (device == master_ ? rate_ : slaves_[device].rate)) < 0.5) return;
    logLine("device %d changed its sample rate to %.0f", device + 1, rate);
    if (device == master_ && callbacks_ && callbacks_->sampleRateDidChange) callbacks_->sampleRateDidChange(rate);
    requestReset();
}

ASIOInt32 DualDriver::onMessage(int device, ASIOInt32 selector, ASIOInt32 value, void*, double*) {
    switch (selector) {
        case kAsioSelectorSupported:
            return value == kAsioEngineVersion || value == kAsioResetRequest || value == kAsioResyncRequest ||
                   value == kAsioLatenciesChanged || value == kAsioSupportsTimeInfo;
        case kAsioEngineVersion: return 2;
        case kAsioSupportsTimeInfo: return device == master_ && hostTimeInfo_;
        case kAsioResetRequest:
        case kAsioLatenciesChanged:
            logLine("device %d asked for a reset (%d)", device + 1, selector);
            requestReset();
            return 1;
        case kAsioResyncRequest: return device == master_ ? askHost(selector, value) : 1;
        default: return 0;
    }
}

void DualDriver::startWatchdog() {
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    watchdog_ = std::thread([this] { watchdog(); });
}

void DualDriver::stopWatchdog() {
    if (!watchdog_.joinable()) return;
    SetEvent(stopEvent_);
    watchdog_.join();
    CloseHandle(stopEvent_);
    stopEvent_ = nullptr;
}

void DualDriver::watchdog() {
    static constexpr double kStallSeconds = 1.5, kSettleSeconds = 2.5, kRepeatSeconds = 5;
    const HANDLE stopEvent = stopEvent_;
    const double started = nowSeconds();
    CM_NOTIFY_FILTER filter{};
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
    filter.u.DeviceInterface.ClassGuid = {0x6994AD04, 0x93EF, 0x11D0, {0xA3, 0xCC, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96}};  // KSCATEGORY_AUDIO
    HCMNOTIFICATION notification = nullptr;
    CM_Register_Notification(&filter, nullptr, onDeviceArrival, &notification);

    bool stalled[kDevices] = {};
    double lastAsked = -kRepeatSeconds;
    double handledArrival = started;
    while (WaitForSingleObject(stopEvent, 250) == WAIT_TIMEOUT) {
        const double now = nowSeconds();
        for (int i = 0; i < kDevices && running_; ++i) {
            const bool used = i == master_ || slaves_[i].frames > 0;
            if (!used || stalled[i] || now - lastSwitch_[i] <= kStallSeconds) continue;
            logLine("device %d stopped delivering audio", i + 1);
            recordStall(config_.device[i].clsid);
            stalled[i] = true;
            resetWanted_ = true;
        }
        bool missing = false;
        for (int i = 0; i < kDevices; ++i)
            missing |= config_.device[i].isSet() && (config_.device[i].useInputs || config_.device[i].useOutputs) && !devices_[i].isConnected();
        const double arrival = g_deviceArrival;
        if (missing && arrival > handledArrival && now - arrival > kSettleSeconds) {
            handledArrival = arrival;
            resetWanted_ = true;
        }
        if (g_panelsOpen > 0 || now - lastAsked < kRepeatSeconds || !resetWanted_.exchange(false)) continue;
        lastAsked = now;
        logLine("asking the DAW to reload the driver");
        // On its own thread: the DAW may answer by disposing us, which waits for this one.
        if (callbacks_ && callbacks_->asioMessage)
            std::thread([message = callbacks_->asioMessage] { message(kAsioResetRequest, 0, nullptr, nullptr); }).detach();
    }
    if (notification) CM_Unregister_Notification(notification);
}

ASIOError DualDriver::future(ASIOInt32 selector, void*) { return selector == kAsioCanTimeInfo ? ASE_SUCCESS : ASE_InvalidParameter; }

void DualDriver::holdReloads(bool hold) { g_panelsOpen += hold ? 1 : -1; }

ASIOError DualDriver::controlPanel() {
    AddRef();  // the DAW may drop us while the window is open
    holdReloads(true);  // a reload now would pull the device from under its own window
    const bool changed = showPanel(window_, this);
    holdReloads(false);
    if (changed) {
        clearStalls();
        requestReset();
    }
    Release();
    return ASE_OK;
}

void DualDriver::devicePanel(int device) {
    AddRef();
    holdReloads(true);
    openDevicePanel(config_.device[device].clsid);
    holdReloads(false);
    Release();
}

bool DualDriver::openDevicePanel(const CLSID& clsid) {
    for (int i = 0; i < kDevices; ++i)
        if (devices_[i].isConnected() && IsEqualCLSID(config_.device[i].clsid, clsid)) {
            devices_[i].asio()->controlPanel();
            return true;
        }
    return false;
}

DriverStatus DualDriver::status() const {
    DriverStatus s;
    s.active = ready();
    s.running = running_;
    s.master = master_;
    for (int i = 0; i < kDevices; ++i) s.present[i] = devices_[i].isConnected();
    s.silent = ready() && masterDev().isSilent();
    if (!ready() || active_.empty()) return s;
    s.rate[master_] = rate_;
    s.buffer[master_] = frames_;
    s.inputMs = timing_.inputSeconds * 1000;
    s.outputMs = timing_.outputSeconds * 1000;
    for (int d = 0; d < kDevices; ++d) {
        const Slave& slave = slaves_[d];
        if (slave.frames == 0) continue;
        s.rate[d] = slave.rate;
        s.buffer[d] = slave.frames;
        s.locked = s.hasBridge ? s.locked : true;
        s.hasBridge = true;
        if (!slave.in.empty()) {
            const BridgeStats b = slave.inBridge.stats();
            s.locked &= b.locked;
            s.driftPpm[d] = b.driftPpm;
            s.glitches += b.glitches;
            s.deviceGlitches[d] += b.glitches;
        }
        if (!slave.out.empty()) {
            const BridgeStats b = slave.outBridge.stats();
            s.locked &= b.locked;
            if (slave.in.empty()) s.driftPpm[d] = -b.driftPpm;
            s.glitches += b.glitches;
            s.deviceGlitches[d] += b.glitches;
        }
    }
    return s;
}

}  // namespace dad
