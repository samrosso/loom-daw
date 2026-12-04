#include "MidiMappingManager.h"

#include <juce_core/juce_core.h>

namespace loom
{

/**
    M-MIDI.3: exercises MidiMappingManager's capture-only contract directly
    - beginLearn/handleMessage/cancelLearn/checkLearnTimeout are all
    message-thread-only ordinary calls (see this class's own header
    comment on why, unlike MidiControllerHub, nothing here needs a
    background thread or a lock-free primitive to test).
*/
class MidiMappingManagerTests final : public juce::UnitTest
{
public:
    MidiMappingManagerTests() : juce::UnitTest ("MidiMappingManager", "Loom") {}

    void runTest() override
    {
        beginTest ("a CC message during learn completes the mapping with the right fields");
        runLearnControllerChangeTest();

        beginTest ("a note-on message during learn completes the mapping as noteOn");
        runLearnNoteOnTest();

        beginTest ("checkLearnTimeout cancels learn after the deadline with no message, but not before it");
        runLearnTimeoutTest();

        beginTest ("M-MIDI.4: a matching CC message routes with a 0-127-normalized fraction");
        runRoutesControllerChangeTest();

        beginTest ("M-MIDI.4: a matching note-on/note-off message routes with a velocity-normalized fraction");
        runRoutesNoteVelocityTest();

        beginTest ("M-MIDI.4: a message that doesn't match any mapping's device/channel/type/number does not route");
        runDoesNotRouteNonMatchingMessageTest();

        beginTest ("M-MIDI.4: the message that completes a learn does not also route the mapping it just created");
        runNewMappingDoesNotRouteOnItsOwnCaptureMessageTest();

        beginTest ("M-MIDI.5: setMappingAmount clamps to [-1, 1] and fires mappingsChanged");
        runSetMappingAmountTest();

        beginTest ("M-MIDI.5: capturing a new mapping fires mappingsChanged; cancelLearn/checkLearnTimeout do not");
        runMappingsChangedFiresOnCaptureOnlyTest();

        beginTest ("M-MIDI.6: previewMappingAmount updates the value and clamps to [-1, 1], but never fires mappingsChanged");
        runPreviewMappingAmountTest();

        beginTest ("M-MIDI.6: restoreMappings replaces the list wholesale and does not fire mappingsChanged");
        runRestoreMappingsReplacesListTest();

        beginTest ("M-MIDI.6: restoreMappings resets nextMappingId past every restored id, so a fresh capture never collides");
        runRestoreMappingsResetsNextIdTest();

        beginTest ("M-MIDI.7: removeMapping erases the mapping and fires mappingsChanged");
        runRemoveMappingTest();

        beginTest ("M-MIDI.7: beginRelearn keeps id/target/amount/unipolar but overwrites device/channel/type/number on completion");
        runBeginRelearnOverwritesSourceTest();

        beginTest ("M-MIDI.9: setMappingRelative sets the flag, resets relativeAccumulated, and fires mappingsChanged");
        runSetMappingRelativeTest();

        beginTest ("M-MIDI.9: a relative CC mapping decodes two's-complement deltas and accumulates, clamped to [0, 1]");
        runRelativeCcAccumulatesDeltaTest();

        beginTest ("M-MIDI.10: a momentary mapping routes its own note-on AND its paired note-off, forced to exactly 1.0/0.0");
        runMomentaryRoutesPairedComplementTest();

        beginTest ("M-MIDI.11: a fresh capture colliding with an existing mapping's exact source is blocked, not appended");
        runCaptureBlockedOnExactCollisionTest();

        beginTest ("M-MIDI.11: a capture colliding with an existing MOMENTARY mapping's complementary note type is blocked");
        runCaptureBlockedOnMomentaryComplementTest();

        beginTest ("M-MIDI.11: a re-learn colliding with a DIFFERENT existing mapping's source is blocked, leaving the mapping's old source untouched");
        runRelearnBlockedOnCollisionWithOtherMappingTest();

        beginTest ("M-MIDI.11: a re-learn back onto its OWN current source is never blocked");
        runRelearnNotBlockedOnOwnSourceTest();

        beginTest ("Button Macro: beginLearnForButtonMacro captures with targetKind buttonMacro and is "
                   "automatically forced momentary, with no explicit setMappingMomentary call needed");
        runBeginLearnForButtonMacroTest();
    }

private:
    void runLearnControllerChangeTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (42, 3);
        expect (manager.isLearning(), "beginLearn should enter learn mode");
        expectEquals ((int) manager.getLearnTargetNodeId(), 42, "learn target node id should be recorded");
        expectEquals ((int) manager.getLearnTargetParamId(), 3, "learn target param id should be recorded");

        manager.handleMessage (juce::MidiMessage::controllerEvent (5, 74, (juce::uint8) 100), "device-a");

        expect (! manager.isLearning(), "a matching message should end learn mode");
        expectEquals ((int) manager.getMappings().size(), 1, "exactly one mapping should be captured");
        const auto& m = manager.getMappings()[0];
        expect (m.messageType == MidiMappingMessageType::controllerChange, "message type should be controllerChange");
        expectEquals (m.channel, 5, "channel should be captured from the message");
        expectEquals (m.number, 74, "controller number should be captured from the message");
        expectEquals ((int) m.targetNodeId, 42, "captured mapping should target the node beginLearn named");
        expectEquals ((int) m.targetParamId, 3, "captured mapping should target the param beginLearn named");
        expectEquals (m.deviceIdentifier, juce::String ("device-a"), "device identifier should be captured");
    }

    void runLearnNoteOnTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::noteOn (2, 60, (juce::uint8) 100), "device-a");

        expectEquals ((int) manager.getMappings().size(), 1, "one mapping should be captured");
        const auto& m = manager.getMappings()[0];
        expect (m.messageType == MidiMappingMessageType::noteOn, "message type should be noteOn");
        expectEquals (m.number, 60, "note number should be captured");
    }

    void runLearnTimeoutTest()
    {
        // A short injected timeout (see MidiMappingManager's constructor
        // comment) instead of the real 8s production default - keeps this
        // test fast without testing anything different, since
        // checkLearnTimeout's logic doesn't care what the duration is.
        constexpr uint32_t shortTimeoutMs = 50;
        MidiMappingManager manager (shortTimeoutMs);
        manager.beginLearn (1, 1);

        manager.checkLearnTimeout();
        expect (manager.isLearning(), "checkLearnTimeout should not cancel a learn that hasn't reached its deadline");

        // Poll past the short injected deadline rather than sleeping a fixed
        // guess - same wall-clock-bounded-wait shape this codebase's other
        // background-completion tests already use (e.g. MidiRecorderProcessor's
        // writer-finalize wait).
        const auto deadline = juce::Time::getMillisecondCounter() + 5000;
        while (manager.isLearning() && juce::Time::getMillisecondCounter() < deadline)
        {
            juce::Thread::sleep (10);
            manager.checkLearnTimeout();
        }

        expect (! manager.isLearning(), "learn should have timed out with no matching message arriving");
        expect (manager.getMappings().empty(), "a timed-out learn should leave no mapping behind");
    }

    void runRoutesControllerChangeTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (42, 3);
        manager.handleMessage (juce::MidiMessage::controllerEvent (5, 74, (juce::uint8) 0), "device-a");

        int callCount = 0;
        MidiMappingId lastMappingId = invalidMidiMappingId;
        NodeId lastNode = invalidNodeId;
        uint32_t lastParam = 0;
        float lastValue = -1.0f;
        manager.setMappingTriggeredCallback ([&] (MidiMappingId id, NodeId n, uint32_t p, float v)
        {
            ++callCount;
            lastMappingId = id;
            lastNode = n;
            lastParam = p;
            lastValue = v;
        });

        manager.handleMessage (juce::MidiMessage::controllerEvent (5, 74, (juce::uint8) 127), "device-a");

        expectEquals (callCount, 1, "a matching CC message should route exactly once");
        expectEquals (lastMappingId, manager.getMappings()[0].id, "routing should carry the mapping's own stable id");
        expectEquals ((int) lastNode, 42, "routing should target the mapping's captured node");
        expectEquals ((int) lastParam, 3, "routing should target the mapping's captured param");
        expectWithinAbsoluteError (lastValue, 1.0f, 1.0e-6f, "CC value 127 should normalize to 1.0");

        manager.handleMessage (juce::MidiMessage::controllerEvent (5, 74, (juce::uint8) 0), "device-a");
        expectWithinAbsoluteError (lastValue, 0.0f, 1.0e-6f, "CC value 0 should normalize to 0.0");
        expectEquals (callCount, 2, "a second matching message should route again");
    }

    void runRoutesNoteVelocityTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::noteOn (2, 60, (juce::uint8) 1), "device-a");

        float lastValue = -1.0f;
        manager.setMappingTriggeredCallback ([&] (MidiMappingId, NodeId, uint32_t, float v) { lastValue = v; });

        manager.handleMessage (juce::MidiMessage::noteOn (2, 60, (juce::uint8) 127), "device-a");
        expectWithinAbsoluteError (lastValue, 1.0f, 1.0e-6f, "full-velocity note-on should normalize to 1.0");

        manager.handleMessage (juce::MidiMessage::noteOff (2, 60, (juce::uint8) 0), "device-a");
        // Different messageType (noteOff vs. the captured noteOn) - must NOT
        // match this mapping, so lastValue should be unchanged from the
        // note-on case above.
        expectWithinAbsoluteError (lastValue, 1.0f, 1.0e-6f,
                                   "a note-off should not route a mapping captured from a note-on");
    }

    void runDoesNotRouteNonMatchingMessageTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (5, 74, (juce::uint8) 64), "device-a");

        int callCount = 0;
        manager.setMappingTriggeredCallback ([&] (MidiMappingId, NodeId, uint32_t, float) { ++callCount; });

        manager.handleMessage (juce::MidiMessage::controllerEvent (5, 75, (juce::uint8) 64), "device-a");   // wrong number
        manager.handleMessage (juce::MidiMessage::controllerEvent (6, 74, (juce::uint8) 64), "device-a");   // wrong channel
        manager.handleMessage (juce::MidiMessage::controllerEvent (5, 74, (juce::uint8) 64), "device-b");   // wrong device

        expectEquals (callCount, 0, "a message differing in number, channel, or device should not route");
    }

    void runNewMappingDoesNotRouteOnItsOwnCaptureMessageTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);

        int callCount = 0;
        manager.setMappingTriggeredCallback ([&] (MidiMappingId, NodeId, uint32_t, float) { ++callCount; });

        manager.handleMessage (juce::MidiMessage::controllerEvent (5, 74, (juce::uint8) 64), "device-a");

        expectEquals ((int) manager.getMappings().size(), 1, "the message should capture a new mapping");
        expectEquals (callCount, 0, "the capturing message itself should not also route the mapping it just created");
    }

    void runSetMappingAmountTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 64), "device-a");
        const auto id = manager.getMappings()[0].id;

        int changedCount = 0;
        manager.setMappingsChangedCallback ([&] { ++changedCount; });

        manager.setMappingAmount (id, 0.5f);
        expectWithinAbsoluteError (manager.getMappings()[0].amount, 0.5f, 1.0e-6f, "amount should be set exactly");
        expectEquals (changedCount, 1, "setMappingAmount should fire mappingsChanged");

        manager.setMappingAmount (id, 5.0f);   // out of [-1, 1]
        expectWithinAbsoluteError (manager.getMappings()[0].amount, 1.0f, 1.0e-6f, "amount should clamp to the max");

        manager.setMappingAmount (id, -5.0f);   // out of [-1, 1]
        expectWithinAbsoluteError (manager.getMappings()[0].amount, -1.0f, 1.0e-6f, "amount should clamp to the min");
    }

    void runMappingsChangedFiresOnCaptureOnlyTest()
    {
        constexpr uint32_t shortTimeoutMs = 50;
        MidiMappingManager manager (shortTimeoutMs);

        int changedCount = 0;
        manager.setMappingsChangedCallback ([&] { ++changedCount; });

        manager.beginLearn (1, 1);
        manager.cancelLearn();
        expectEquals (changedCount, 0, "beginLearn/cancelLearn should not touch the mapping list, so no callback fires");

        manager.beginLearn (1, 1);
        const auto deadline = juce::Time::getMillisecondCounter() + 5000;
        while (manager.isLearning() && juce::Time::getMillisecondCounter() < deadline)
        {
            juce::Thread::sleep (10);
            manager.checkLearnTimeout();
        }
        expectEquals (changedCount, 0, "a timed-out learn should not touch the mapping list, so no callback fires");

        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 64), "device-a");
        expectEquals (changedCount, 1, "capturing a mapping should fire mappingsChanged exactly once");
    }
    void runPreviewMappingAmountTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 64), "device-a");
        const auto id = manager.getMappings()[0].id;

        int changedCount = 0;
        manager.setMappingsChangedCallback ([&] { ++changedCount; });

        manager.previewMappingAmount (id, 0.5f);
        expectWithinAbsoluteError (manager.getMappings()[0].amount, 0.5f, 1.0e-6f, "amount should be updated exactly");
        expectEquals (changedCount, 0, "a live-preview tick must never fire mappingsChanged");

        manager.previewMappingAmount (id, 5.0f);
        expectWithinAbsoluteError (manager.getMappings()[0].amount, 1.0f, 1.0e-6f, "amount should clamp to the max");

        manager.previewMappingAmount (id, -5.0f);
        expectWithinAbsoluteError (manager.getMappings()[0].amount, -1.0f, 1.0e-6f, "amount should clamp to the min");
        expectEquals (changedCount, 0, "still no mappingsChanged after several preview ticks");
    }

    void runRestoreMappingsReplacesListTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 64), "device-a");
        expectEquals ((int) manager.getMappings().size(), 1, "one mapping should be captured before restore");

        int changedCount = 0;
        manager.setMappingsChangedCallback ([&] { ++changedCount; });

        MidiMapping restored;
        restored.id = 7;
        restored.deviceIdentifier = "device-b";
        restored.channel = 3;
        restored.messageType = MidiMappingMessageType::noteOn;
        restored.number = 61;
        restored.targetNodeId = 9;
        restored.targetParamId = 2;
        restored.amount = 0.75f;
        restored.unipolar = true;

        manager.restoreMappings ({ restored });

        expectEquals ((int) manager.getMappings().size(), 1, "restoreMappings should replace the list wholesale");
        const auto& m = manager.getMappings()[0];
        expectEquals ((int) m.id, 7, "restored mapping's id should be preserved exactly");
        expectEquals (m.deviceIdentifier, juce::String ("device-b"), "restored mapping's fields should be preserved exactly");
        expect (m.messageType == MidiMappingMessageType::noteOn, "restored mapping's messageType should be preserved");
        expectWithinAbsoluteError (m.amount, 0.75f, 1.0e-6f, "restored mapping's amount should be preserved");
        expect (m.unipolar, "restored mapping's unipolar should be preserved");
        expectEquals (changedCount, 0, "restoreMappings should not fire mappingsChanged - the caller resyncs explicitly");
    }

    void runRestoreMappingsResetsNextIdTest()
    {
        MidiMappingManager manager;

        MidiMapping restored;
        restored.id = 100;
        manager.restoreMappings ({ restored });

        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 64), "device-a");

        expectEquals ((int) manager.getMappings().size(), 2, "the freshly captured mapping should join the restored one");
        const auto newId = manager.getMappings()[1].id;
        expect (newId > 100, "a fresh capture after restoreMappings must not collide with a restored id");
    }

    void runRemoveMappingTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 64), "device-a");
        const auto id = manager.getMappings()[0].id;

        int changedCount = 0;
        manager.setMappingsChangedCallback ([&] { ++changedCount; });

        manager.removeMapping (id);

        expect (manager.getMappings().empty(), "removeMapping should erase the mapping");
        expectEquals (changedCount, 1, "removeMapping should fire mappingsChanged exactly once");
    }

    void runBeginRelearnOverwritesSourceTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (5, 7);
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 64), "device-a");
        const auto id = manager.getMappings()[0].id;

        manager.setMappingAmount (id, 0.75f);
        manager.setMappingUnipolar (id, true);

        manager.beginRelearn (id);
        manager.handleMessage (juce::MidiMessage::noteOn (2, 61, (juce::uint8) 100), "device-b");

        expectEquals ((int) manager.getMappings().size(), 1, "re-learn must not create a second mapping");
        const auto& m = manager.getMappings()[0];
        expectEquals ((int) m.id, (int) id, "re-learn must keep the mapping's own stable id");
        expectEquals ((int) m.targetNodeId, 5, "re-learn must not change the mapping's target node");
        expectEquals ((int) m.targetParamId, 7, "re-learn must not change the mapping's target param");
        expectWithinAbsoluteError (m.amount, 0.75f, 1.0e-6f, "re-learn must not change the mapping's depth");
        expect (m.unipolar, "re-learn must not change the mapping's unipolar flag");
        expectEquals (m.deviceIdentifier, juce::String ("device-b"), "re-learn should overwrite the device identifier");
        expectEquals (m.channel, 2, "re-learn should overwrite the channel");
        expect (m.messageType == MidiMappingMessageType::noteOn, "re-learn should overwrite the message type");
        expectEquals (m.number, 61, "re-learn should overwrite the number");
    }

    void runSetMappingRelativeTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 64), "device-a");
        const auto id = manager.getMappings()[0].id;

        int changedCount = 0;
        manager.setMappingsChangedCallback ([&] { ++changedCount; });

        manager.setMappingRelative (id, true);
        expect (manager.getMappings()[0].relative, "relative should be set to true");
        expectEquals (changedCount, 1, "setMappingRelative should fire mappingsChanged");

        // Nudge relativeAccumulated away from center, then toggle relative
        // again - either direction should re-center it, so a stale
        // accumulated position never applies once the flag flips.
        manager.setMappingTriggeredCallback ([] (MidiMappingId, NodeId, uint32_t, float) {});
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 10), "device-a");
        expect (manager.getMappings()[0].relativeAccumulated > 0.5f, "a positive relative delta should move it above center");

        manager.setMappingRelative (id, false);
        expectWithinAbsoluteError (manager.getMappings()[0].relativeAccumulated, 0.5f, 1.0e-6f,
                                   "toggling relative off should re-center relativeAccumulated");
        expectEquals (changedCount, 2, "the second toggle should fire mappingsChanged again");
    }

    void runRelativeCcAccumulatesDeltaTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 64), "device-a");
        const auto id = manager.getMappings()[0].id;
        manager.setMappingRelative (id, true);

        float lastValue = -1.0f;
        manager.setMappingTriggeredCallback ([&] (MidiMappingId, NodeId, uint32_t, float v) { lastValue = v; });

        // Two's-complement: raw 1 decodes to delta +1 -> +1/127 nudge.
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 1), "device-a");
        expectWithinAbsoluteError (lastValue, 0.5f + 1.0f / 127.0f, 1.0e-6f,
                                   "raw CC 1 (delta +1) should nudge relativeAccumulated up by 1/127 from center");

        // Raw 127 decodes to delta -1 (127 - 128) -> -1/127 nudge from there.
        manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 127), "device-a");
        expectWithinAbsoluteError (lastValue, 0.5f, 1.0e-6f,
                                   "raw CC 127 (delta -1) should undo the previous +1 nudge, back to center");

        // Drive it far enough negative to hit the floor and confirm it clamps at 0, not below.
        for (int i = 0; i < 100; ++i)
            manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 65), "device-a");   // delta -63 each
        expectWithinAbsoluteError (lastValue, 0.0f, 1.0e-6f, "relativeAccumulated should clamp at 0.0, never go negative");

        // And the ceiling at 1, driving it positive from the floor.
        for (int i = 0; i < 100; ++i)
            manager.handleMessage (juce::MidiMessage::controllerEvent (1, 10, (juce::uint8) 63), "device-a");   // delta +63 each
        expectWithinAbsoluteError (lastValue, 1.0f, 1.0e-6f, "relativeAccumulated should clamp at 1.0, never exceed it");
    }

    void runMomentaryRoutesPairedComplementTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::noteOn (2, 60, (juce::uint8) 40), "device-a");
        const auto id = manager.getMappings()[0].id;
        manager.setMappingMomentary (id, true);

        int callCount = 0;
        float lastValue = -1.0f;
        manager.setMappingTriggeredCallback (
            [&] (MidiMappingId, NodeId, uint32_t, float v) { ++callCount; lastValue = v; });

        // A soft-velocity press should still force exactly 1.0, not the
        // message's own velocity-derived fraction.
        manager.handleMessage (juce::MidiMessage::noteOn (2, 60, (juce::uint8) 5), "device-a");
        expectEquals (callCount, 1, "a momentary mapping's own note-on should route");
        expectWithinAbsoluteError (lastValue, 1.0f, 1.0e-6f,
                                   "a momentary press should force exactly 1.0 regardless of velocity");

        // The PAIRED note-off (same device/channel/number) should also
        // route, even though messageType is still noteOn - forced to
        // exactly 0.0.
        manager.handleMessage (juce::MidiMessage::noteOff (2, 60, (juce::uint8) 0), "device-a");
        expectEquals (callCount, 2, "a momentary mapping should also route on its paired note-off");
        expectWithinAbsoluteError (lastValue, 0.0f, 1.0e-6f, "a momentary release should force exactly 0.0");

        // A note-off for a DIFFERENT note number should not route.
        manager.handleMessage (juce::MidiMessage::noteOff (2, 61, (juce::uint8) 0), "device-a");
        expectEquals (callCount, 2, "a note-off for an unrelated note number should not route a momentary mapping");
    }

    void runCaptureBlockedOnExactCollisionTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (3, 20, (juce::uint8) 64), "device-a");
        const auto firstId = manager.getMappings()[0].id;

        manager.beginLearn (2, 2);
        manager.handleMessage (juce::MidiMessage::controllerEvent (3, 20, (juce::uint8) 100), "device-a");

        expect (! manager.isLearning(), "a blocked capture should still end the learn session");
        expectEquals ((int) manager.getMappings().size(), 1, "no second mapping should be appended when blocked");
        expectEquals ((int) manager.getLastCaptureConflictMappingId(), (int) firstId,
                      "the block should report the id of the colliding existing mapping");
    }

    void runCaptureBlockedOnMomentaryComplementTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::noteOn (2, 60, (juce::uint8) 100), "device-a");
        const auto momentaryId = manager.getMappings()[0].id;
        manager.setMappingMomentary (momentaryId, true);

        // A fresh capture from the PAIRED note-off - not the exact
        // messageType the existing mapping was captured from (noteOn), but
        // already claimed by it because it's momentary.
        manager.beginLearn (2, 2);
        manager.handleMessage (juce::MidiMessage::noteOff (2, 60, (juce::uint8) 0), "device-a");

        expectEquals ((int) manager.getMappings().size(), 1, "the complementary-type capture should be blocked");
        expectEquals ((int) manager.getLastCaptureConflictMappingId(), (int) momentaryId,
                      "the block should be attributed to the momentary mapping that already claims both halves");
    }

    void runRelearnBlockedOnCollisionWithOtherMappingTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (3, 20, (juce::uint8) 64), "device-a");
        const auto mappingAId = manager.getMappings()[0].id;

        manager.beginLearn (2, 2);
        manager.handleMessage (juce::MidiMessage::controllerEvent (5, 30, (juce::uint8) 64), "device-b");
        const auto mappingBId = manager.getMappings()[1].id;

        // Re-learn B onto A's exact source - should be blocked, leaving B's
        // own source completely untouched.
        manager.beginRelearn (mappingBId);
        manager.handleMessage (juce::MidiMessage::controllerEvent (3, 20, (juce::uint8) 100), "device-a");

        expect (! manager.isLearning(), "the blocked re-learn should still end the learn session");
        expectEquals ((int) manager.getLastCaptureConflictMappingId(), (int) mappingAId,
                      "the block should report mapping A as the collision");

        const auto& mappingB = manager.getMappings()[1];
        expectEquals (mappingB.deviceIdentifier, juce::String ("device-b"), "B's device should be untouched by the blocked re-learn");
        expectEquals (mappingB.channel, 5, "B's channel should be untouched by the blocked re-learn");
        expectEquals (mappingB.number, 30, "B's number should be untouched by the blocked re-learn");
    }

    void runRelearnNotBlockedOnOwnSourceTest()
    {
        MidiMappingManager manager;
        manager.beginLearn (1, 1);
        manager.handleMessage (juce::MidiMessage::controllerEvent (3, 20, (juce::uint8) 64), "device-a");
        const auto id = manager.getMappings()[0].id;

        // Re-learn the mapping back onto the IDENTICAL source it already
        // has - must not self-block (findConflict excludes the mapping
        // being relearned from the collision check).
        manager.beginRelearn (id);
        manager.handleMessage (juce::MidiMessage::controllerEvent (3, 20, (juce::uint8) 100), "device-a");

        expectEquals ((int) manager.getMappings().size(), 1, "the mapping should still exist, unblocked");
        expectEquals ((int) manager.getLastCaptureConflictMappingId(), (int) invalidMidiMappingId,
                      "relearning onto one's own current source should not be reported as a conflict");
    }

    // Button Macro addition: beginLearnForButtonMacro's exact analogue of
    // beginLearnForSwitchInput - binds to (targetNodeId, targetPortId), and
    // (unlike switchInput) forces the resulting mapping's own momentary
    // flag true automatically, since a button press has a genuine down/up
    // shape a single-fire click doesn't - see MidiMappingTargetKind's own
    // comment. Mirrors runMomentaryRoutesPairedComplementTest's own
    // press/release routing proof, minus the manual setMappingMomentary
    // call that test needs and this one doesn't.
    void runBeginLearnForButtonMacroTest()
    {
        MidiMappingManager manager;
        manager.beginLearnForButtonMacro (7, 3);   // node 7, the button's own Control Out port id 3

        expect (manager.isLearning(), "beginLearnForButtonMacro should start a learn session");
        expect (manager.getLearnTargetKind() == MidiMappingTargetKind::buttonMacro,
               "the in-progress session should report targetKind buttonMacro");
        expectEquals ((int) manager.getLearnTargetNodeId(), 7, "the in-progress session's target node should be set");
        expectEquals ((int) manager.getLearnTargetPortId(), 3, "the in-progress session's target port should be set");

        manager.handleMessage (juce::MidiMessage::noteOn (2, 60, (juce::uint8) 100), "device-a");

        expectEquals ((int) manager.getMappings().size(), 1, "a matching note-on should complete the capture");
        const auto& mapping = manager.getMappings()[0];
        expect (mapping.targetKind == MidiMappingTargetKind::buttonMacro, "the captured mapping should carry targetKind buttonMacro");
        expectEquals ((int) mapping.targetNodeId, 7, "the captured mapping's target node should match");
        expectEquals ((int) mapping.targetPortId, 3, "the captured mapping's target port should match");
        expect (mapping.momentary,
               "a buttonMacro-target mapping must be forced momentary automatically - no explicit "
               "setMappingMomentary call, unlike an ordinary noteOn/noteOff mapping");
        expect (! manager.isLearning(), "learn mode should end once the capture completes");

        // Momentary being forced (not just left at its post-capture value)
        // is what makes BOTH halves of the press/release pair route -
        // proven the same way runMomentaryRoutesPairedComplementTest proves
        // it for a manually-flagged mapping.
        int callCount = 0;
        float lastValue = -1.0f;
        manager.setMappingTriggeredCallback (
            [&] (MidiMappingId, NodeId, uint32_t, float v) { ++callCount; lastValue = v; });

        manager.handleMessage (juce::MidiMessage::noteOn (2, 60, (juce::uint8) 5), "device-a");
        expectEquals (callCount, 1, "the button's own note-on should route");
        expectWithinAbsoluteError (lastValue, 1.0f, 1.0e-6f, "a press should force exactly 1.0 regardless of velocity");

        manager.handleMessage (juce::MidiMessage::noteOff (2, 60, (juce::uint8) 0), "device-a");
        expectEquals (callCount, 2, "the PAIRED note-off should also route, even though messageType is still noteOn");
        expectWithinAbsoluteError (lastValue, 0.0f, 1.0e-6f, "a release should force exactly 0.0");
    }
};

static MidiMappingManagerTests midiMappingManagerTests;

} // namespace loom
