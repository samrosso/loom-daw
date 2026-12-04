# The JUCE ↔ JavaScript bridge, as it actually works

Everything here was verified against the vendored JUCE 9.0.0
(`ThirdParty/JUCE`, tag `9.0.0`, commit `f8f8864`) and confirmed running on
Windows 11 / WebView2 151.0.4129.59.

**Read this before touching `MainComponent.cpp`, `Source/App/Bridge/` or `ui/src/bridge.ts`.** The
build guide's §6.1 describes an API that does not exist, and a previous attempt
at this project lost real time to it and shipped a workaround for the wrong
problem.

---

## 1. `withNativeFunction` does not put anything on `window.__JUCE__.backend`

The build guide (`docs/loom-build-guide.md` §6.1) shows:

```ts
// WRONG — this API has never existed.
const nodeId = await window.__JUCE__.backend.addNode({ ... });
```

There is no such property. `withNativeFunction` registers the function in an
internal map; the frontend reaches it through JUCE's helper module:

```ts
import { getNativeFunction } from "juce-framework-frontend";

const addNode = getNativeFunction("addNode");
const nodeId  = await addNode({ kind: "Gain", position: [120, 80] });
```

This is documented on `withNativeFunction` itself
(`modules/juce_gui_extra/misc/juce_WebBrowserComponent.h:355-377`).

Under the hood (`native/javascript/index.js:37-90`) `getNativeFunction`:

1. checks the name against `window.__JUCE__.initialisationData.__juce__functions`,
   a list the backend injects, and warns if it's unknown;
2. emits an invoke event carrying a promise id;
3. resolves the returned promise when the backend emits `__juce__complete`
   with that id.

**So the promise plumbing already exists.** Do not add a request-id counter, a
pending-callback map, or a call timeout on top of it — that is duplicated
machinery, and worse than the original because it silently drops the warning
about unknown function names.

## 2. Load from `getResourceProviderRoot()`, never `file://`

```cpp
webBrowser->goToURL (juce::WebBrowserComponent::getResourceProviderRoot());
```

On Windows this resolves to `https://juce.backend/`. Requests are intercepted
by `AddWebResourceRequestedFilter (L"*", ...)`
(`native/juce_WebBrowserComponent_windows.cpp:841`) and handed to whatever was
passed to `withResourceProvider` — see `Source/App/WebAssetProvider.cpp`.

Loading the page over `file://` instead costs you a real origin, and the JUCE
native-integration script that `getNativeFunction` depends on comes with it.
The symptom is that native calls appear broken, which invites exactly the wrong
conclusion.

`goToURL` must be called at least once before any C++-side
`emitEventIfBrowserIsVisible`: on some platforms the JUCE JavaScript framework
isn't injected until the first document load
(`juce_WebBrowserComponent.h:640-643`).

## 3. Two WebView2 flags, and they do different jobs

| Where | Flag | Effect |
|---|---|---|
| `juce_add_gui_app(... NEEDS_WEBVIEW2 TRUE)` | — | Runs `find_package(WebView2)` and links `WebView2LoaderStatic.lib` |
| `target_compile_definitions` | `JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1` | Compiles the WebView2 code path into `juce_gui_extra` |

You need both. The first without the second links a library nothing calls; the
second without the first fails to link.

`JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING` auto-defines `JUCE_USE_WIN_WEBVIEW2`
(`juce_gui_extra.h:94-98`), which in turn is what gates
`JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE`
(`juce_WebBrowserComponent.h:40-44`). If that macro is 0, `withResourceProvider`
does not exist as a member and you get a baffling compile error —
`MainComponent.cpp` carries a `static_assert` that fails with a useful message
instead.

**Do not hand-roll the WebView2 discovery.** `FindWebView2.cmake:41` is a plain
`file(GLOB "*Microsoft.Web.WebView2*")` over
`%USERPROFILE%\AppData\Local\PackageManagement\NuGet\Packages`, with a
`JUCE_WEBVIEW2_PACKAGE_LOCATION` override. It has no dependency on a full Visual
Studio install — it works fine with Build Tools alone. Hardcoding a package
version, or linking `WebView2Loader.dll.lib` and copying the DLL post-build, adds
fragility and buys nothing. Static linking means the artefact is a single
`Loom.exe` with no loader DLL beside it.

## 4. Pin the frontend helper to the submodule

`ThirdParty/JUCE` ships the helper at
`modules/juce_gui_extra/native/javascript`, currently version **7.0.7**.
`ui/package.json` depends on it by path:

```json
"juce-framework-frontend": "file:../ThirdParty/JUCE/modules/juce_gui_extra/native/javascript"
```

npm links this as a junction, so it tracks the submodule automatically and can
never drift out of version lockstep with the C++ side. The published
`juce-framework-frontend-mirror` package is the alternative §2.4 mentions, but
it versions independently of your JUCE checkout — the previous attempt pinned
`^8.0.0` against a JUCE shipping 7.0.7.

The module has no type declarations; ours are in
`ui/src/types/juce-framework-frontend.d.ts`.

## 5. No `file://` workarounds are needed in the Vite config

Because assets are served from a real origin with correct MIME types, the
default ES-module build output works. `format: "iife"`,
`inlineDynamicImports`, and stripping `crossorigin` from the HTML are all
`file://` accommodations and are deliberately absent from `ui/vite.config.ts`.

**Fallback ladder** if the round trip ever breaks after a JUCE or Vite upgrade,
in order:

1. Check `loom.log` — `WebAssetProvider: 404 <path>` means an asset didn't
   resolve; a missing `MainComponent: navigating to https://juce.backend/` line
   means the provider never came up.
2. Open DevTools in the WebView (`F12`) and check
   `window.__JUCE__.initialisationData.__juce__functions` — if your function
   name isn't listed, the C++ registration didn't happen.
3. Try `build.rollupOptions.output.format: "iife"` with
   `inlineDynamicImports: true`.
4. Only then consider a raw event bridge over
   `window.__JUCE__.backend.emitEvent` / `addEventListener`. It works, but it
   is strictly worse than `getNativeFunction` — you own the promise
   correlation, the timeouts, and the error paths.

---

## Verifying the bridge end to end

`ui/src/App.tsx` calls `ping("Loom M0")` on mount; the handler in
`Source/App/MainComponent.cpp` returns `"pong:" + payload.toUpperCase()`. The
page renders **Bridge round trip: verified** only when the exact expected string
comes back, so it cannot pass without C++ having actually run. Launch the app
and look at the window — that is the M0 gate.
