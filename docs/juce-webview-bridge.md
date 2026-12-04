# The JUCE ↔ JavaScript bridge, as it actually works

Verified against the vendored JUCE 9.0.0 (`ThirdParty/JUCE`) on
Windows 11 with WebView2.

**Read this before touching `MainComponent.cpp`, `Source/App/Bridge/` or
`ui/src/bridge.ts`.** The obvious API guess does not exist.

---

## 1. `withNativeFunction` does not put anything on `window.__JUCE__.backend`

The tempting form is:

```ts
// WRONG: this API does not exist.
const delta = await window.__JUCE__.backend.addNode("Gain", 120, 80, 0);
```

There is no such property. `withNativeFunction` registers the function in an
internal map. The frontend reaches it through JUCE's helper module:

```ts
import { getNativeFunction } from "juce-framework-frontend";

const addNode = getNativeFunction("addNode");
const delta = await addNode("Gain", 120, 80, 0); // kind, x, y, parentGroupId
```

Arguments are positional and reach C++ as an array. App code does not call
`getNativeFunction` itself: add a typed `native<Args, Result>("name")`
export to `ui/src/bridge.ts`.

This is documented on `withNativeFunction` itself, in
`juce_WebBrowserComponent.h`.

Under the hood (`native/javascript/index.js`), `getNativeFunction`:

1. checks the name against `window.__JUCE__.initialisationData.__juce__functions`,
   a list the backend injects, and warns if it is unknown;
2. emits an invoke event carrying a promise id;
3. resolves the returned promise when the backend emits `__juce__complete`
   with that id.

**So the promise plumbing already exists.** Do not add a second request-id
counter or pending-callback map on top of it.

## 2. Load from `getResourceProviderRoot()`, never `file://`

```cpp
webBrowser->goToURL (juce::WebBrowserComponent::getResourceProviderRoot());
```

On Windows this resolves to `https://juce.backend/`. Requests are intercepted
by `AddWebResourceRequestedFilter (L"*", ...)` in
`juce_WebBrowserComponent_windows.cpp` and handed to whatever was passed to
`withResourceProvider`: see `Source/App/WebAssetProvider.cpp`.

Loading the page over `file://` instead costs you a real origin, and the JUCE
native-integration script that `getNativeFunction` depends on comes with it.
The symptom is that native calls appear broken, which invites exactly the wrong
conclusion.

`goToURL` must be called at least once before any C++-side
`emitEventIfBrowserIsVisible`: on some platforms the JUCE JavaScript framework
is not injected until the first document load.

## 3. Two WebView2 flags, and they do different jobs

| Where | Setting | Effect |
|---|---|---|
| `juce_add_gui_app` | `NEEDS_WEBVIEW2 TRUE` | Runs `find_package(WebView2)` and links `WebView2LoaderStatic.lib` |
| `target_compile_definitions` | `JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1` | Compiles the WebView2 code path into `juce_gui_extra` |

You need both. The first without the second links a library nothing calls. The
second without the first fails to link.

`JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING` auto-defines
`JUCE_USE_WIN_WEBVIEW2`, which in turn gates
`JUCE_WEB_BROWSER_RESOURCE_PROVIDER_AVAILABLE`. If that macro is 0,
`withResourceProvider` does not exist as a member and you get a baffling
compile error. `MainComponent.cpp` carries a `static_assert` that fails with a
useful message instead.

**Do not hand-roll the WebView2 discovery.** JUCE's `FindWebView2.cmake` globs
`*Microsoft.Web.WebView2*` under
`%USERPROFILE%\AppData\Local\PackageManagement\NuGet\Packages`, with a
`JUCE_WEBVIEW2_PACKAGE_LOCATION` override. It works with Visual Studio Build
Tools alone. Hardcoding a package version, or linking `WebView2Loader.dll.lib`
and copying the DLL after the build, adds fragility and buys nothing. Static
linking means the artefact is a single `Loom.exe` with no loader DLL beside it.

## 4. Pin the frontend helper to the submodule

`ThirdParty/JUCE` ships the helper at
`modules/juce_gui_extra/native/javascript`. `ui/package.json` depends on it by
path:

```json
"juce-framework-frontend": "file:../ThirdParty/JUCE/modules/juce_gui_extra/native/javascript"
```

npm links this as a junction, so it tracks the submodule and cannot drift out
of step with the C++ side. Do not use the published
`juce-framework-frontend-mirror` package: it versions independently of your
JUCE checkout.

The module has no type declarations. Ours are in
`ui/src/types/juce-framework-frontend.d.ts`.

## 5. No `file://` workarounds are needed in the Vite config

Assets are served from a real origin with correct MIME types, so the default
ES-module build output works. `format: "iife"`, `inlineDynamicImports` and
stripping `crossorigin` from the HTML are all `file://` accommodations and are
deliberately absent from `ui/vite.config.ts`.

**Fallback ladder** if the round trip breaks after a JUCE or Vite upgrade, in
order:

1. Check `loom.log`. `WebAssetProvider: 404 <path>` means an asset did not
   resolve. A missing `MainComponent: navigating to https://juce.backend/` line
   means the window never navigated.
2. Open DevTools and check
   `window.__JUCE__.initialisationData.__juce__functions`. If your function
   name is not listed, the C++ registration did not happen. `F12` works in
   Debug builds only: JUCE disables DevTools otherwise.
3. Try `build.rollupOptions.output.format: "iife"` with
   `inlineDynamicImports: true`.
4. Only then consider a raw event bridge over
   `window.__JUCE__.backend.emitEvent` / `addEventListener`. It works, but it
   is strictly worse than `getNativeFunction`: you own the promise
   correlation, the timeouts and the error paths.

---

## Verifying the bridge end to end

```powershell
.\scripts\selftest.ps1
```

It launches Loom with `?selftest=1`, which mounts
`ui/src/SelfTestPanel.tsx`. The panel drives real bridge calls through to
`ProjectController`, and the script reports `SELFTEST PASS` or `FAIL` from
`loom.log`. It does not cover mouse drags or keyboard deletes.
