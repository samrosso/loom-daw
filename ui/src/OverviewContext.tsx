/**
 * True only for node renderers inside the Overview panel.
 * Renderers use it to drop topology-changing controls.
 * Dropped, not CSS hidden, so keyboard can't reach them.
 */
import { createContext, useContext } from "react";

export const OverviewContext = createContext(false);

export const useIsOverview = () => useContext(OverviewContext);
