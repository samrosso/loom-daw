#include "PushEventBatch.h"

#include <limits>

namespace loom
{

namespace
{
    juce::var payloadWith (int value)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("v", value);
        return juce::var (obj);
    }

    juce::var emptyValuesPayload()
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("values", juce::var (juce::Array<juce::var>{}));
        return juce::var (obj);
    }
}

/**
    Unit coverage for the 30Hz tick coalescer. Lives apart from MainComponent
    for the same reason GraphStateSerialization does: MainComponent hosts a
    WebView2 and can't be constructed headlessly, but this logic is pure.
*/
class PushEventBatchTests final : public juce::UnitTest
{
public:
    PushEventBatchTests() : juce::UnitTest ("PushEventBatch", "Loom") {}

    void runTest() override
    {
        beginTest ("an identical payload on the next tick is dropped");
        {
            PushEventBatch batch;
            batch.add ("lfo-phase-update", emptyValuesPayload());
            batch.take();

            expect (! batch.add ("lfo-phase-update", emptyValuesPayload()),
                    "an unchanged payload must not be queued again");
            expect (batch.isEmpty(), "nothing queued means nothing to emit");
        }

        beginTest ("take yields e/p entries in add order and empties the queue");
        {
            PushEventBatch batch;
            batch.add ("first", payloadWith (10));
            batch.add ("second", payloadWith (20));

            const auto taken = batch.take();
            auto* entries = taken.getArray();
            expect (entries != nullptr, "take returns an array");
            expectEquals (entries->size(), 2);

            expectEquals ((*entries)[0]["e"].toString(), juce::String ("first"));
            expectEquals (static_cast<int> ((*entries)[0]["p"]["v"]), 10);
            expectEquals ((*entries)[1]["e"].toString(), juce::String ("second"));
            expectEquals (static_cast<int> ((*entries)[1]["p"]["v"]), 20);

            expect (batch.isEmpty(), "take empties the queue");
        }

        beginTest ("comparison is structural and sees a change deep in a nested array");
        {
            const auto nested = [] (double last, double nan)
            {
                juce::Array<juce::var> bands { 0.25, 0.5, last, nan };
                auto* obj = new juce::DynamicObject();
                obj->setProperty ("nodeId", 3);
                obj->setProperty ("bands", juce::var (bands));
                return juce::var (obj);
            };

            const auto notANumber = std::numeric_limits<double>::quiet_NaN();
            PushEventBatch batch;
            expect (batch.add ("filter-spectrum-update", nested (0.75, notANumber)));
            batch.take();

            expect (! batch.add ("filter-spectrum-update", nested (0.75, notANumber)),
                    "an equal payload built from scratch, NaN included, is unchanged");
            expect (batch.add ("filter-spectrum-update", nested (0.751, notANumber)),
                    "one element differing must queue the whole payload");
        }
    }
};

static PushEventBatchTests pushEventBatchTests;

} // namespace loom
