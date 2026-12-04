#include "PushEventBatch.h"

#include <cmath>

namespace loom
{

namespace
{
    // Structural equality for a payload built from the shapes the push
    // builders use: objects, arrays and scalars. Not juce::var::operator==,
    // which compares an object by pointer and so would call every freshly
    // built payload "changed". Object property order is ignored. A NaN equals
    // a NaN, matching what the JSON text comparison this replaced did (both
    // serialise to null).
    bool payloadsEqual (const juce::var& a, const juce::var& b)
    {
        if (const auto* arrayA = a.getArray())
        {
            const auto* arrayB = b.getArray();
            if (arrayB == nullptr || arrayA->size() != arrayB->size())
                return false;

            for (int i = 0; i < arrayA->size(); ++i)
                if (! payloadsEqual (arrayA->getReference (i), arrayB->getReference (i)))
                    return false;

            return true;
        }

        if (auto* objectA = a.getDynamicObject())
        {
            auto* objectB = b.getDynamicObject();
            if (objectB == nullptr)
                return false;

            const auto& propsA = objectA->getProperties();
            const auto& propsB = objectB->getProperties();
            if (propsA.size() != propsB.size())
                return false;

            for (int i = 0; i < propsA.size(); ++i)
            {
                const auto* other = propsB.getVarPointer (propsA.getName (i));
                if (other == nullptr || ! payloadsEqual (propsA.getValueAt (i), *other))
                    return false;
            }

            return true;
        }

        if (a.isDouble() && b.isDouble())
        {
            const auto x = static_cast<double> (a);
            const auto y = static_cast<double> (b);
            return x == y || (std::isnan (x) && std::isnan (y));
        }

        return a.equalsWithSameType (b);
    }
}

bool PushEventBatch::add (const juce::String& eventId, const juce::var& payload)
{
    // Compared structurally against the last payload queued under this id,
    // not by serialising both to JSON text. The bridge serialises every
    // payload that does get queued anyway (see the class comment), and
    // formatting ~2000 doubles a tick twice over was a large share of the
    // message thread's time. The comparison is a plain walk with no
    // formatting at all.
    const auto existing = lastPayload.find (eventId);
    if (existing != lastPayload.end())
    {
        if (payloadsEqual (existing->second, payload))
            return false;

        existing->second = payload;
    }
    else
    {
        lastPayload.emplace (eventId, payload);
    }

    auto* entry = new juce::DynamicObject();
    entry->setProperty ("e", eventId);
    entry->setProperty ("p", payload);
    queued.add (juce::var (entry));
    return true;
}

juce::var PushEventBatch::take()
{
    juce::var result (queued);
    queued.clearQuick();
    return result;
}

void PushEventBatch::reset()
{
    lastPayload.clear();
    queued.clearQuick();
}

} // namespace loom
