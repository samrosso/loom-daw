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

// An OS file dropped anywhere no handler takes it (a panel, the menu bar)
// would make the WebView navigate to that file and lose the whole UI.
// React's own handlers run first (they listen on #root), so a drop zone
// that already accepted the drag has set defaultPrevented: leave it be.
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
