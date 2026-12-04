/**
 * OverviewPane — the dock tab (dock/BottomDock.tsx) hosting the Overview's
 * own React Flow canvas (OverviewCanvas.tsx): references to the nodes the
 * user opted in with the main canvas's right-click "Add to Overview".
 *
 * Its own ReactFlowProvider keeps the Overview's viewport and selection
 * independent of the main canvas. The dock's fullscreen is for performance
 * use: it hides the palette and main canvas, never the toolbar, since
 * transport control is never optional mid-set.
 */
import { ReactFlowProvider } from "@xyflow/react";
import { useNodesIgnoringPosition } from "@/store";
import { OverviewCanvas } from "@/OverviewCanvas";
import { DockHeader } from "@/dock/dockSlots";

export function OverviewPane() {
  const nodes = useNodesIgnoringPosition();
  const count = nodes.reduce((n, node) => n + (node.data.inOverview ? 1 : 0), 0);

  return (
    <div className="overview-panel">
      <DockHeader meta={<span>{count} {count === 1 ? "node" : "nodes"}</span>} />
      {count === 0 ? (
        <div className="dock-empty">
          <span className="dock-empty__title">No nodes in the Overview</span>
          <span className="dock-empty__text">
            Right-click a node on the canvas and pick Add to Overview to control it from here, whatever group it sits in.
          </span>
        </div>
      ) : (
        <ReactFlowProvider>
          <OverviewCanvas />
        </ReactFlowProvider>
      )}
    </div>
  );
}
