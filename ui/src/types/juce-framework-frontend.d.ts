/**
 * Type surface for JUCE's frontend helper module.
 *
 * The module ships from the JUCE checkout as plain JavaScript with a two-field
 * package.json and no declarations, so we describe the parts Loom uses.
 * Resolved via the `file:` dependency in package.json, which keeps it locked to
 * ThirdParty/JUCE — currently juce-framework-frontend@7.0.7.
 */
declare module "juce-framework-frontend" {
  /**
   * Returns a callable bound to a C++ function registered with
   * `WebBrowserComponent::Options::withNativeFunction(name, ...)`.
   *
   * The returned function forwards its arguments to the backend and resolves
   * with whatever the C++ side passes to its completion callback.
   *
   * Note this is the *only* way to invoke a native function.
   * `window.__JUCE__.backend[name]` does not exist — see
   * docs/juce-webview-bridge.md.
   */
  export function getNativeFunction(
    name: string
  ): (...args: unknown[]) => Promise<unknown>;

  /** Returns the absolute URL for a resource served by the C++ ResourceProvider. */
  export function getBackendResourceAddress(path: string): string;

  export function getSliderState(name: string): unknown;
  export function getToggleState(name: string): unknown;
  export function getComboBoxState(name: string): unknown;

  export class ControlParameterIndexUpdater {
    constructor(controlParameterIndexAnnotation: string);
    handleMouseMove(event: MouseEvent): void;
  }
}

interface JuceBackend {
  emitEvent(eventId: string, object: unknown): void;
  addEventListener(eventId: string, fn: (payload: unknown) => void): number;
  removeEventListener(token: number): void;
}

interface Window {
  __JUCE__?: {
    backend: JuceBackend;
    initialisationData: Record<string, unknown> & {
      __juce__functions?: string[];
    };
  };
}
