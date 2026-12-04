#include "PowerScheme.h"

#ifndef WIN32_LEAN_AND_MEAN
 #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
 #define NOMINMAX
#endif
#include <windows.h>
#include <guiddef.h>
#include <rpc.h>

namespace loom
{

namespace
{
    using PowerGetActiveSchemeFn = DWORD (WINAPI*) (HKEY, GUID**);
    using PowerSetActiveSchemeFn = DWORD (WINAPI*) (HKEY, const GUID*);

    // Not in the public SDK headers; bound at runtime, absent export => empty/false.
    using PowerGetActualOverlaySchemeFn = DWORD (WINAPI*) (GUID*);
    using PowerSetActiveOverlaySchemeFn = DWORD (WINAPI*) (const GUID*);

    HMODULE loadPowrprof()
    {
        return LoadLibraryW (L"powrprof.dll");
    }

    juce::String guidToString (const GUID& g)
    {
        return juce::String::formatted ("%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                                        (unsigned) g.Data1, (unsigned) g.Data2, (unsigned) g.Data3,
                                        (unsigned) g.Data4[0], (unsigned) g.Data4[1], (unsigned) g.Data4[2],
                                        (unsigned) g.Data4[3], (unsigned) g.Data4[4], (unsigned) g.Data4[5],
                                        (unsigned) g.Data4[6], (unsigned) g.Data4[7]);
    }

    bool stringToGuid (const juce::String& text, GUID& out)
    {
        unsigned d1 = 0, d2 = 0, d3 = 0, b[8] = {};
        const auto s = text.trim().removeCharacters ("{}").toStdString();
        if (sscanf_s (s.c_str(), "%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x",
                      &d1, &d2, &d3, &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &b[6], &b[7]) != 11)
            return false;

        out.Data1 = d1;
        out.Data2 = (unsigned short) d2;
        out.Data3 = (unsigned short) d3;
        for (int i = 0; i < 8; ++i)
            out.Data4[i] = (unsigned char) b[i];
        return true;
    }
}

juce::String getActivePowerSchemeGuid()
{
    auto* lib = loadPowrprof();
    if (lib == nullptr)
        return {};

    auto fn = reinterpret_cast<PowerGetActiveSchemeFn> ((void*) GetProcAddress (lib, "PowerGetActiveScheme"));
    if (fn == nullptr)
        return {};

    GUID* active = nullptr;
    if (fn (nullptr, &active) != ERROR_SUCCESS || active == nullptr)
        return {};

    auto result = guidToString (*active).toLowerCase();
    LocalFree (active);
    return result;
}

bool setActivePowerSchemeGuid (const juce::String& guid)
{
    GUID parsed {};
    if (! stringToGuid (guid, parsed))
        return false;

    auto* lib = loadPowrprof();
    if (lib == nullptr)
        return false;

    auto fn = reinterpret_cast<PowerSetActiveSchemeFn> ((void*) GetProcAddress (lib, "PowerSetActiveScheme"));
    if (fn == nullptr)
        return false;

    return fn (nullptr, &parsed) == ERROR_SUCCESS;
}

juce::String getActivePowerOverlayGuid()
{
    auto* lib = loadPowrprof();
    if (lib == nullptr)
        return {};

    auto fn = reinterpret_cast<PowerGetActualOverlaySchemeFn> ((void*) GetProcAddress (lib, "PowerGetActualOverlayScheme"));
    if (fn == nullptr)
        return {};

    GUID active {};
    if (fn (&active) != ERROR_SUCCESS)
        return {};

    return guidToString (active).toLowerCase();
}

bool setActivePowerOverlayGuid (const juce::String& guid)
{
    GUID parsed {};
    if (! stringToGuid (guid, parsed))
        return false;

    auto* lib = loadPowrprof();
    if (lib == nullptr)
        return false;

    auto fn = reinterpret_cast<PowerSetActiveOverlaySchemeFn> ((void*) GetProcAddress (lib, "PowerSetActiveOverlayScheme"));
    if (fn == nullptr)
        return false;

    return fn (&parsed) == ERROR_SUCCESS;
}

} // namespace loom
