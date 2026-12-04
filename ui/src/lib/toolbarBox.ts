// Shared base classes for every gray-background "box" living directly in the
// header (App.tsx's Toolbar): TransportControls, TempoField,
// SnapToGridButton (TransportBar.tsx) and BeatIndicator. Previously each one
// hand-rolled its own border/bg/padding and drifted — some padded the outer
// box (px-2 py-1), others padded an inner button instead and left the outer
// box at p-1, so the boxes rendered at visibly different heights next to
// each other. A fixed height (rather than matching padding numbers) is what
// actually guarantees equal height regardless of a box's own content (a
// button, a text field, a row of beat dots) — items-center then vertically
// centers whatever that content is within it.
// Styled by .toolbar-box in ui/src/styles/primitives.css.
export const TOOLBAR_BOX_CLASS = "toolbar-box";
