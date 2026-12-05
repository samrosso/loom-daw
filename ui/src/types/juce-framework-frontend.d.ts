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

  /** Absolute URL of a C++ ResourceProvider resource. */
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
