/**
 * Dock tab hosting the Overview canvas.
 * Own ReactFlowProvider keeps viewport and selection separate.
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
