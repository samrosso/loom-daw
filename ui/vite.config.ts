import { defineConfig } from "vite";
import react from "@vitejs/plugin-react";
import path from "path";

// Assets come from a real origin via WebAssetProvider.
// So default ES modules work without file:// workarounds.
// See docs/juce-webview-bridge.md if loading fails.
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
