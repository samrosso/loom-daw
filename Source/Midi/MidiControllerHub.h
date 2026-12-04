#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace loom
{

/**
    M-MIDI.1: opens/enumerates real juce::MidiInput hardware and relays every
    incoming message from JUCE's own MIDI callback thread to the message
    thread, RT-safely; see MidiBridge::tick for the
    drain side. Which device is open is a persisted, user-driven choice as
    of M-MIDI.2 (MidiBridge::initialiseMidiDeviceFromSettings/
    applyMidiInputDevice, AppSettings::getMidiInputDeviceIdentifier); this
    class itself still has no opinion on which device that is. MIDI Learn
    capture (M-MIDI.3, MidiMappingManager, a separate class fed drained
    messages from the same MainComponent drain) and param routing (M-MIDI.4
    onward) both live elsewhere; see docs/agents/history.md
    for the full plan. Deliberately owns nothing about mappings/routing
    itself.

    Threading, per the spec this milestone was scoped from: MIDI input
    arrives on JUCE's own dedicated MIDI thread, never the audio thread and
    never the message thread; handleIncomingMidiMessage() below must not
    allocate, lock, block, or touch anything the message thread also touches
    without synchronization.

    DESIGN NOTE - why this is juce::AbstractFifo, not a copy of
    ModulationRouter's triple buffer, despite that being this milestone's
    original spec ("reuse ModulationRouter's lock-free triple-buffer
    pattern... don't invent a second concurrency primitive"): traced
    through, that scheme provably strands/splits messages under this
    class's actual traffic shape. ModulationRouter's writer (publish())
    hands off one full, self-contained snapshot per call, and it's fine if
    the reader skips one - only the newest LFO reading ever matters, so an
    unread intermediate publish is disposable state, not data loss. A MIDI
    message is a discrete event, not disposable: nothing may silently
    vanish just because the message thread hasn't drained since the last
    one arrived. Applying the exact same per-call exchange to a *sequence*
    of events breaks down concretely - trace 5 messages arriving back to
    back (one 33ms tick's worth) with no drain in between: each exchange
    call only ever publishes whatever the writer's *currently owned*
    buffer holds at that instant and takes back the buffer it's replacing
    for future writes, so successive messages land in only two buffers
    that keep swapping places. However the writer resolves "should I keep
    the swapped-back buffer's old contents or reset it," the result is the
    same failure shape: messages split unevenly across the writer's
    private buffer and the one visible in the shared slot, so a single
    drain after that burst recovers an arbitrary subset (e.g. messages
    1/3/5, or just message 1) rather than all 5. That's not a rare race,
    it's deterministic for any burst >=2 before a drain - the exchange
    primitive is simply the wrong shape for "queue of events," as opposed
    to "latest of a supersedable state," which is what it was built for
    and is the exact split ModulationRouter's own class comment describes.

    juce::AbstractFifo (juce_core - already a direct dependency here, nothing
    new added to the module list) is the standard tool for exactly this
    "single producer, single consumer, discrete items, none may be lost"
    shape: an atomic write-index/read-index pair over a fixed-capacity ring
    buffer, lock-free, no allocation on either side, order-preserving, and
    every write becomes visible to the reader as soon as that one write
    call returns - no dependency on a *later* call to surface it, which is
    exactly the property the exchange scheme above lacks. Still a single
    reused primitive, not a second bespoke one: this class hand-rolls no
    synchronization logic of its own, same as ModulationRouter hand-rolls
    none beyond std::atomic - both defer entirely to a well-understood
    primitive for the actual cross-thread handoff.
*/
class MidiControllerHub final : private juce::MidiInputCallback
{
public:
    MidiControllerHub() = default;
    ~MidiControllerHub() override;

    // Message-thread only, matches juce::MidiInput's own static catalogue.
    // No caching here; callers (Settings/the MIDI panel, from M-MIDI.2) can
    // re-enumerate on demand, or watch startWatchingForHotPlug's push below
    // instead of polling.
    [[nodiscard]] static juce::Array<juce::MidiDeviceInfo> getAvailableDevices();

    // Opens `identifier` (one of getAvailableDevices()'s
    // MidiDeviceInfo::identifier values), closing whatever was open first.
    // Returns false (and logs) if the device can't be opened, e.g. a
    // since-unplugged identifier from a stale persisted setting.
    // Message-thread only. M-MIDI.11: remembers `identifier` as desired (see
    // getDesiredDeviceIdentifier below) EVEN on failure, so a stale/not-yet-
    // plugged-in identifier becomes reachable the moment it appears, via the
    // same hot-plug watcher that reopens a mid-session disconnect.
    bool openDevice (const juce::String& identifier);

    // Explicit "close, no replacement": the user's deliberate choice
    // (Settings' "None" option), unlike a hot-unplug-driven close (see
    // handleDeviceListChanged), so this ALSO forgets the desired identifier.
    // No auto-reopen should follow a deliberate close, same
    // "no fallback device, the owner decides" precedent as M-MIDI.2's
    // applyMidiInputDevice for an empty identifier.
    void closeDevice();

    [[nodiscard]] bool isDeviceOpen() const noexcept { return midiInput != nullptr; }
    [[nodiscard]] juce::String getOpenDeviceIdentifier() const { return openDeviceIdentifier; }

    // M-MIDI.11: the identifier a caller most recently asked to have open,
    // surviving a hot-unplug (unlike getOpenDeviceIdentifier above, which
    // clears the instant the hardware disappears; and unlike a failed
    // openDevice(), which still records `identifier` here). Lets the UI keep
    // showing which device is "selected" even while it's temporarily
    // missing, and is what the hot-plug watcher below matches the live
    // device list against. Empty only when nothing has ever been requested,
    // or after an explicit closeDevice().
    [[nodiscard]] juce::String getDesiredDeviceIdentifier() const { return desiredDeviceIdentifier; }

    // M-MIDI.11: begins watching for MIDI hardware being plugged/unplugged,
    // via juce::MidiDeviceListConnection (JUCE's own device-list-change
    // notification, dispatched on the message thread, see juce_MidiDevices.h).
    // Deliberately NOT started automatically by the constructor: doing so
    // would pull a real OS-level subscription into EVERY MidiControllerHub
    // instance, including the many plain ones MidiControllerHubTests.cpp
    // constructs with no window/message loop running. Only MidiBridge's
    // one real instance calls this, once. Safe to call more than once
    // (replaces the previous subscription).
    void startWatchingForHotPlug();

    // M-MIDI.11: fires once per genuine OS-reported device-list change,
    // AFTER this class has reacted to it (closed a vanished device, or
    // auto-reopened a returned one), regardless of whether the change
    // affected the currently open device, so a caller (MainComponent, wiring
    // this to a push event) can keep a live device-list UI in sync even for
    // an unrelated second controller being plugged in. Unset by default,
    // same no-op-if-unset contract as every other callback here. Only ever
    // fires if startWatchingForHotPlug was called.
    using DeviceStateChangedCallback = std::function<void()>;
    void setDeviceStateChangedCallback (DeviceStateChangedCallback callback) { deviceStateChanged = std::move (callback); }

    // M-MIDI.11: what handleDeviceListChanged below should do, given whether
    // a device is currently open, which identifier is desired, and the live
    // device list. A pure function of its three arguments, no side effects,
    // deliberately exposed (public, static) so a test can exercise every
    // branch deterministically without any real hardware or OS subscription,
    // the same "public purely for testability" precedent
    // handleIncomingMidiMessage establishes below.
    enum class HotPlugAction
    {
        none,               // nothing to do; already in the right state
        closeMissingDevice, // was open; its hardware is no longer listed
        reopenDesiredDevice // wasn't open; the desired identifier just appeared
    };
    [[nodiscard]] static HotPlugAction decideHotPlugAction (bool isOpen, const juce::String& desiredIdentifier,
                                                             const juce::Array<juce::MidiDeviceInfo>& available);

    // Message-thread only: claims whatever's been published since the last
    // call, in arrival order, and returns it. Safe to call even when
    // nothing new has arrived (returns an empty vector); MidiBridge's
    // 30Hz tick calls this unconditionally every tick, same "poll, no
    // diffing needed" shape as its other push-event polls.
    [[nodiscard]] std::vector<juce::MidiMessage> drainPendingMessages();

    // juce::MidiInputCallback override, public (rather than this class's
    // usual private-inheritance default) so a test can drive it directly
    // without a real juce::MidiInput device. Real hardware calls this via
    // the MidiInputCallback* passed to juce::MidiInput::openDevice() in
    // openDevice() below; a test calls it straight from a background thread
    // to simulate that callback. RT-safe: writes a juce::MidiMessage into a
    // fixed-capacity ring slot (no allocation for any message <=8 bytes,
    // covers every type this app cares about, CC/note/pitch-bend, all <=3
    // bytes, since that fits inline in MidiMessage's packedData union rather
    // than triggering its heap-allocated path, see juce_MidiMessage.h's
    // isHeapAllocated()) then advances one atomic index: no lock, no
    // syscall, no throw. SysEx, the one type that can need the heap, is
    // dropped on arrival, as are MIDI clock and active sensing, which no
    // consumer of the drain reads; a full ring only bumps a counter.
    void handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& message) override;

private:
    // Total ring capacity; AbstractFifo's contract reserves one slot as a
    // full/empty sentinel, so usable capacity is one less than this.
    // Generous relative to any realistic single-controller burst between two
    // message-thread drains (the 30Hz timer drains roughly every 33ms), same
    // "bounded so nothing here ever allocates" precedent as
    // ModulationSnapshot::maxRoutes/PianoRollProcessor::maxNotes. A write
    // past capacity is dropped (logged, not silent) rather than blocking or
    // allocating.
    static constexpr int fifoCapacity = 512;

    juce::AbstractFifo fifo { fifoCapacity };
    std::array<juce::MidiMessage, fifoCapacity> ringBuffer;

    // Writes the full ring refused since the last drain. Counted on the MIDI
    // thread, logged once per drain on the message thread: logging there
    // would lock and allocate, once per message, during a flood.
    std::atomic<int> droppedMessages { 0 };

    std::unique_ptr<juce::MidiInput> midiInput;
    juce::String openDeviceIdentifier;

    // M-MIDI.11: stops/drops the current juce::MidiInput WITHOUT forgetting
    // desiredDeviceIdentifier, the shared teardown step openDevice (about to
    // open a different identifier) and a hot-unplug close (which should
    // still try to reopen the same identifier later) both need. closeDevice
    // above is the only caller that also clears desiredDeviceIdentifier,
    // since that path means "stop wanting a device at all."
    void stopCurrentInput();

    // M-MIDI.11: the real juce::MidiDeviceListConnection callback target.
    // Re-evaluates open/closed state via decideHotPlugAction against a fresh
    // getAvailableDevices() call, acts on it, then unconditionally notifies
    // deviceStateChanged. Message-thread only (guaranteed by
    // juce::MidiDeviceListConnection itself, see juce_MidiDevices.h).
    void handleDeviceListChanged();

    juce::String desiredDeviceIdentifier;
    juce::MidiDeviceListConnection deviceListConnection;
    DeviceStateChangedCallback deviceStateChanged;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiControllerHub)
};

} // namespace loom
