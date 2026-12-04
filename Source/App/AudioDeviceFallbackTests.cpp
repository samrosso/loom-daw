#include "AudioDeviceFallback.h"

#include <juce_core/juce_core.h>

namespace loom
{

namespace
{
    // A driver type with no hardware behind it. Every listed device opens
    // except the ones in `broken`, which fail like an unplugged Bluetooth
    // headset that is still listed.
    struct FakeDeviceList
    {
        juce::StringArray outputs;
        juce::StringArray broken;
        int defaultIndex = 0;
    };

    class FakeDevice final : public juce::AudioIODevice
    {
    public:
        FakeDevice (const juce::String& name, const juce::String& typeName, bool brokenDevice)
            : juce::AudioIODevice (name, typeName), broken (brokenDevice) {}

        juce::StringArray getOutputChannelNames() override { return { "L", "R" }; }
        juce::StringArray getInputChannelNames() override { return {}; }
        juce::Array<double> getAvailableSampleRates() override { return { 44100.0, 48000.0 }; }
        juce::Array<int> getAvailableBufferSizes() override { return { 256, 512 }; }
        int getDefaultBufferSize() override { return 512; }

        juce::String open (const juce::BigInteger&, const juce::BigInteger& outputs, double rate, int size) override
        {
            if (broken)
                return lastError = "device unavailable";
            activeOutputs = outputs;
            sampleRate = rate;
            bufferSize = size;
            opened = true;
            return {};
        }

        void close() override { opened = false; }
        bool isOpen() override { return opened; }

        void start (juce::AudioIODeviceCallback* cb) override
        {
            callback = cb;
            if (callback != nullptr)
                callback->audioDeviceAboutToStart (this);
        }

        void stop() override
        {
            if (auto* cb = std::exchange (callback, nullptr))
                cb->audioDeviceStopped();
        }

        bool isPlaying() override { return callback != nullptr; }
        juce::String getLastError() override { return lastError; }
        int getCurrentBufferSizeSamples() override { return bufferSize; }
        double getCurrentSampleRate() override { return sampleRate; }
        int getCurrentBitDepth() override { return 32; }
        juce::BigInteger getActiveOutputChannels() const override { return activeOutputs; }
        juce::BigInteger getActiveInputChannels() const override { return {}; }
        int getOutputLatencyInSamples() override { return 0; }
        int getInputLatencyInSamples() override { return 0; }

    private:
        const bool broken;
        bool opened = false;
        juce::String lastError;
        juce::BigInteger activeOutputs;
        double sampleRate = 48000.0;
        int bufferSize = 512;
        juce::AudioIODeviceCallback* callback = nullptr;
    };

    class FakeDeviceType final : public juce::AudioIODeviceType
    {
    public:
        FakeDeviceType (const juce::String& name, FakeDeviceList& list)
            : juce::AudioIODeviceType (name), devices (list) {}

        void scanForDevices() override {}
        juce::StringArray getDeviceNames (bool wantInputNames) const override
        {
            return wantInputNames ? juce::StringArray() : devices.outputs;
        }
        int getDefaultDeviceIndex (bool forInput) const override { return forInput ? -1 : devices.defaultIndex; }
        int getIndexOfDevice (juce::AudioIODevice* device, bool asInput) const override
        {
            return device == nullptr || asInput ? -1 : devices.outputs.indexOf (device->getName());
        }
        bool hasSeparateInputsAndOutputs() const override { return true; }

        juce::AudioIODevice* createDevice (const juce::String& outputName, const juce::String&) override
        {
            if (! devices.outputs.contains (outputName))
                return nullptr;
            return new FakeDevice (outputName, getTypeName(), devices.broken.contains (outputName));
        }

    private:
        FakeDeviceList& devices;
    };

    juce::String openName (juce::AudioDeviceManager& dm)
    {
        return dm.getCurrentAudioDevice() != nullptr ? dm.getAudioDeviceSetup().outputDeviceName : juce::String();
    }

    juce::String applyOutput (juce::AudioDeviceManager& dm, const juce::String& name)
    {
        auto setup = dm.getAudioDeviceSetup();
        setup.outputDeviceName = name;
        return dm.setAudioDeviceSetup (setup, true);
    }
}

class AudioDeviceFallbackTests final : public juce::UnitTest
{
public:
    AudioDeviceFallbackTests() : juce::UnitTest ("AudioDeviceFallback", "Loom") {}

    void runTest() override
    {
        beginTest ("a failed switch reopens the device that was open before");
        {
            FakeDeviceList list { { "Speakers", "Headset" }, { "Headset" } };
            juce::AudioDeviceManager dm;
            dm.addAudioDeviceType (std::make_unique<FakeDeviceType> ("Fake", list));
            dm.setCurrentAudioDeviceType ("Fake", true);
            expectEquals (openName (dm), juce::String ("Speakers"));

            const auto before = audiodevice::capture (dm);
            expect (before.wasOpen);

            expect (applyOutput (dm, "Headset").isNotEmpty(), "the broken device must fail to open");
            expect (dm.getCurrentAudioDevice() == nullptr, "and leave nothing open, which is the bug");

            expectEquals (audiodevice::reopenAfterFailure (dm, before), juce::String ("Speakers"));
            expectEquals (openName (dm), juce::String ("Speakers"));
        }

        beginTest ("when the previous device is gone too, the default output opens");
        {
            FakeDeviceList list { { "Speakers", "Dock" }, {}, 1 };
            juce::AudioDeviceManager dm;
            dm.addAudioDeviceType (std::make_unique<FakeDeviceType> ("Fake", list));
            dm.setCurrentAudioDeviceType ("Fake", true);
            expect (applyOutput (dm, "Speakers").isEmpty());
            const auto before = audiodevice::capture (dm);

            list.broken.add ("Speakers");   // unplugged since
            expect (applyOutput (dm, "Gone").isNotEmpty());
            expectEquals (audiodevice::reopenAfterFailure (dm, before), juce::String ("Dock"));
        }

        beginTest ("with nothing open before, the next driver type's default opens");
        {
            FakeDeviceList dead { { "Headset" }, { "Headset" } };
            FakeDeviceList alive { { "Speakers" }, {} };
            juce::AudioDeviceManager dm;
            dm.addAudioDeviceType (std::make_unique<FakeDeviceType> ("Dead", dead));
            dm.addAudioDeviceType (std::make_unique<FakeDeviceType> ("Alive", alive));
            dm.setCurrentAudioDeviceType ("Dead", true);
            expect (dm.getCurrentAudioDevice() == nullptr);

            const auto before = audiodevice::capture (dm);
            expect (! before.wasOpen);
            expectEquals (audiodevice::reopenAfterFailure (dm, before), juce::String ("Speakers"));
            expectEquals (dm.getCurrentAudioDeviceType(), juce::String ("Alive"));
        }
    }
};

static AudioDeviceFallbackTests audioDeviceFallbackTests;

} // namespace loom
