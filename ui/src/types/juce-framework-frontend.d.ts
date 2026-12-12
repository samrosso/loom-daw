/**
 * Types for JUCE's frontend module, which ships none.
 * Linked by `file:` to ThirdParty/JUCE.
 */
declare module "juce-framework-frontend" {
  /**
   * Binds a function registered with `withNativeFunction`.
   * The only way to invoke native code.
   * See docs/juce-webview-bridge.md.
   */
  export function getNativeFunction(
    name: string
  ): (...args: unknown[]) => Promise<unknown>;
}

interface JuceBackend {
  addEventListener(eventId: string, fn: (payload: unknown) => void): number;
  removeEventListener(token: number): void;
}

interface Window {
  __JUCE__?: {
    backend: JuceBackend;
  };
}
