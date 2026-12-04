#include "PushEventBatch.h"

#include <cmath>

namespace loom
{

namespace
{
    // Structural equality, not var::operator==, which
    // compares object pointers. NaN equals NaN.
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
    // Structural compare avoids formatting JSON twice.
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
