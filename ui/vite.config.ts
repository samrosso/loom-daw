import { defineConfig } from "vite";
import react from "@vitejs/plugin-react";
import path from "path";

// Assets are served by the C++ WebAssetProvider from getResourceProviderRoot(),
// a real origin with correct MIME types. That means the default ES-module output
// works as-is — no iife bundling, no inlining, no crossorigin stripping. Those
// are all workarounds for `file://` loading, which this project does not use.
// See docs/juce-webview-bridge.md if the round trip ever fails.
export default defineConfig({
  plugins: [react()],
  base: "./",
  resolve: {
    alias: {
      "@": path.resolve(__dirname, "./src"),
    },
  },
  build: {
    outDir: "dist",
    assetsDir: "assets",
    target: "chrome110",
    sourcemap: true,
  },
  server: {
    port: 5173,
    strictPort: true,
  },
});
