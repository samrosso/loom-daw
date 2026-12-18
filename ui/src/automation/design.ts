// Live design edits from the Control API: CSS, tokens, proposals.
// Nothing here persists. A reload drops it all.

import { create } from "zustand";
import * as bridge from "@/bridge";

export interface ProposalVariant {
  id: string;
  label: string;
  css?: string;
  tokens?: Record<string, string>;
}

export interface Proposal {
  name: string;
  description?: string;
  variants: ProposalVariant[];
}

interface ProposalState {
  proposal: Proposal | null;
  // null shows the current design.
  active: string | null;
  // Set once the user accepts. "current" keeps the design as is.
  accepted: string | null;
}

export const useProposalStore = create<ProposalState>(() => ({ proposal: null, active: null, accepted: null }));

const STYLE_PREFIX = "loom-automation-css-";
const PROPOSAL_STYLE_ID = "loom-automation-proposal";

function styleTag(id: string): HTMLStyleElement {
  let tag = document.getElementById(id) as HTMLStyleElement | null;
  if (!tag) {
    tag = document.createElement("style");
    tag.id = id;
    document.head.appendChild(tag);
  }
  return tag;
}

export function injectCss(id: string, css: string | null | undefined): string[] {
  if (id) {
    const tagId = STYLE_PREFIX + id;
    if (css) styleTag(tagId).textContent = css;
    else document.getElementById(tagId)?.remove();
  }
  return Array.from(document.querySelectorAll(`style[id^="${STYLE_PREFIX}"]`)).map((s) => s.id.slice(STYLE_PREFIX.length));
}

const tokenName = (name: string) => (name.startsWith("--") ? name : `--${name}`);

export function setToken(name: string, value: string | null | undefined): string {
  const prop = tokenName(name);
  if (value === null || value === undefined || value === "") document.documentElement.style.removeProperty(prop);
  else document.documentElement.style.setProperty(prop, value);
  return getComputedStyle(document.documentElement).getPropertyValue(prop).trim();
}

// Every custom property declared on :root, with its live value.
export function listTokens(filter?: string): Record<string, string> {
  const names = new Set<string>();
  for (const sheet of Array.from(document.styleSheets)) {
    let rules: CSSRuleList;
    try {
      rules = sheet.cssRules;
    } catch {
      continue;
    }
    for (const rule of Array.from(rules)) {
      if (!(rule instanceof CSSStyleRule) || !rule.selectorText.split(",").some((s) => s.trim() === ":root")) continue;
      for (const prop of Array.from(rule.style)) if (prop.startsWith("--")) names.add(prop);
    }
  }
  for (const prop of Array.from(document.documentElement.style)) if (prop.startsWith("--")) names.add(prop);

  const computed = getComputedStyle(document.documentElement);
  const out: Record<string, string> = {};
  for (const name of Array.from(names).sort()) {
    if (filter && !name.includes(filter)) continue;
    out[name] = computed.getPropertyValue(name).trim();
  }
  return out;
}

let appliedTokens: string[] = [];

function applyVariant(variant: ProposalVariant | undefined) {
  for (const name of appliedTokens) document.documentElement.style.removeProperty(name);
  appliedTokens = [];
  if (!variant) {
    document.getElementById(PROPOSAL_STYLE_ID)?.remove();
    return;
  }
  styleTag(PROPOSAL_STYLE_ID).textContent = variant.css ?? "";
  for (const [name, value] of Object.entries(variant.tokens ?? {})) {
    const prop = tokenName(name);
    document.documentElement.style.setProperty(prop, value);
    appliedTokens.push(prop);
  }
}

export function showVariant(id: string | null) {
  const { proposal } = useProposalStore.getState();
  applyVariant(proposal?.variants.find((v) => v.id === id));
  useProposalStore.setState({ active: proposal?.variants.some((v) => v.id === id) ? id : null });
}

export function setProposal(proposal: Proposal) {
  if (!proposal?.name || !Array.isArray(proposal.variants) || proposal.variants.length === 0)
    throw new Error("A proposal needs a name and at least one variant");
  const ids = new Set<string>();
  for (const v of proposal.variants) {
    if (!v.id || !v.label) throw new Error("Each variant needs an id and a label");
    if (ids.has(v.id) || v.id === "current") throw new Error(`Duplicate or reserved variant id "${v.id}"`);
    ids.add(v.id);
  }
  useProposalStore.setState({ proposal, accepted: null });
  showVariant(proposal.variants[0].id);
}

export function clearProposal() {
  applyVariant(undefined);
  useProposalStore.setState({ proposal: null, active: null, accepted: null });
}

export function acceptProposal() {
  const { proposal, active } = useProposalStore.getState();
  if (!proposal) return;
  const accepted = active ?? "current";
  useProposalStore.setState({ accepted });
  void bridge.automationEvent("ui-proposal", { name: proposal.name, accepted, dismissed: false });
}

export function dismissProposal() {
  const name = useProposalStore.getState().proposal?.name;
  clearProposal();
  if (name) void bridge.automationEvent("ui-proposal", { name, accepted: null, dismissed: true });
}

export function proposalState() {
  const { proposal, active, accepted } = useProposalStore.getState();
  return { proposal, active, accepted };
}
