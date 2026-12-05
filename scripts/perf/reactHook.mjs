// Fake React DevTools hook counting component renders.
// Install via Page.addScriptToEvaluateOnNewDocument, reload, read window.__reactStats.
// PerformedWork flags rendered fibers. subtreeFlags prunes the walk.
// Build with `npx vite build --minify false` for readable names.
export const REACT_HOOK = `
(() => {
  const stats = { injected: 0, commits: 0, fibers: 0, byName: Object.create(null) };
  window.__reactStats = stats;
  const nameOf = (f) => {
    const t = f.type;
    if (!t) return "(unknown)";
    if (typeof t === "function") return t.displayName || t.name || "(anon)";
    if (t.displayName) return t.displayName;
    const inner = t.render ?? t.type;
    return (inner && (inner.displayName || inner.name)) || "(anon)";
  };
  const walk = (f) => {
    while (f) {
      const tag = f.tag;
      if ((f.flags & 1) && (tag === 0 || tag === 1 || tag === 11 || tag === 15)) {
        stats.fibers++;
        const n = nameOf(f);
        stats.byName[n] = (stats.byName[n] ?? 0) + 1;
      }
      if (f.child && ((f.subtreeFlags & 1) !== 0)) walk(f.child);
      f = f.sibling;
    }
  };
  window.__REACT_DEVTOOLS_GLOBAL_HOOK__ = {
    supportsFiber: true,
    renderers: new Map(),
    inject(r) { stats.injected++; return stats.injected; },
    checkDCE() {},
    onCommitFiberRoot(id, root) { stats.commits++; walk(root.current.child); },
    onPostCommitFiberRoot() {},
    onCommitFiberUnmount() {},
    onScheduleFiberRoot() {},
    setStrictMode() {},
  };
})();`;
export const reactSnapshotExpr = `JSON.parse(JSON.stringify({c: window.__reactStats.commits, f: window.__reactStats.fibers, n: window.__reactStats.byName}))`;