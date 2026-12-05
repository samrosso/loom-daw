import { StrictMode } from "react";
import { createRoot } from "react-dom/client";
import App from "@/App";
import "@fontsource/dm-sans/latin-400.css";
import "@fontsource/dm-sans/latin-500.css";
import "@fontsource/dm-sans/latin-600.css";
import "@fontsource/dm-sans/latin-ext-400.css";
import "@fontsource/dm-sans/latin-ext-500.css";
import "@fontsource/dm-sans/latin-ext-600.css";
import "@fontsource/jetbrains-mono/latin-400.css";
import "@fontsource/jetbrains-mono/latin-500.css";
import "@fontsource/jetbrains-mono/latin-600.css";
import "@fontsource/jetbrains-mono/latin-ext-400.css";
import "@fontsource/jetbrains-mono/latin-ext-500.css";
import "@fontsource/jetbrains-mono/latin-ext-600.css";
import "./index.css";
import { applyCachedAccentHue } from "@/lib/theme";

applyCachedAccentHue();

const container = document.getElementById("root");

if (container === null) {
  throw new Error('index.html is missing its <div id="root"> mount point');
}

// Unhandled OS file drops would navigate the WebView away.
// React handlers run first and set defaultPrevented.
window.addEventListener("dragover", (e) => {
  if (e.defaultPrevented || !e.dataTransfer?.types.includes("Files")) return;
  e.preventDefault();
  e.dataTransfer.dropEffect = "none";
});
window.addEventListener("drop", (e) => {
  if (e.dataTransfer?.types.includes("Files")) e.preventDefault();
});

createRoot(container).render(
  <StrictMode>
    <App />
  </StrictMode>
);
