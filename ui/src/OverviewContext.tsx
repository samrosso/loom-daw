/**
 * OverviewContext — the Overview panel's suppression signal.
 *
 * True only for a node renderer mounted inside OverviewCanvas.tsx (see that
 * file's own overviewNodeTypes, which wraps every entry of Canvas.tsx's
 * exported nodeTypes in a Provider set to true). Every node renderer reads
 * this via useIsOverview() to hide any control that would change graph
 * topology — see the removed spec 2026-08-28-overview-panel-design (git history)'s
 * "What the context suppresses" table.
 *
 * Suppression is deliberately behavioural (a hidden control simply never
 * renders), not CSS-based (display:none would still leave it in the DOM and
 * reachable by keyboard) — the whole promise of the Overview panel is that
 * it cannot alter the graph, so "hidden but technically still there" isn't
 * good enough.
 *
 * The default value (false) is what every node renderer sees on the MAIN
 * canvas, which never wraps itself in this Provider.
 */
import { createContext, useContext } from "react";

export const OverviewContext = createContext(false);

export const useIsOverview = () => useContext(OverviewContext);
