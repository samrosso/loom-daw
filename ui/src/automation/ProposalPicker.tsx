import { acceptProposal, dismissProposal, showVariant, useProposalStore } from "./design";

// Floating picker for a Control API design proposal.
// Ignored by the control scan, so agents never click it.
export function ProposalPicker() {
  const proposal = useProposalStore((s) => s.proposal);
  const active = useProposalStore((s) => s.active);
  const accepted = useProposalStore((s) => s.accepted);
  if (!proposal) return null;

  const acceptedLabel =
    accepted === "current" ? "Current" : proposal.variants.find((v) => v.id === accepted)?.label ?? null;

  return (
    <div className="proposal-picker popup-surface" data-loom-automation-ignore role="region" aria-label="Design proposal">
      <div className="proposal-picker__header">
        <span className="proposal-picker__title truncate-fill">{proposal.name}</span>
        <button type="button" className="ghost-button" onClick={dismissProposal} title="Drop this proposal">
          Dismiss
        </button>
      </div>
      {proposal.description && <p className="proposal-picker__description">{proposal.description}</p>}
      <div className="proposal-picker__variants">
        <button
          type="button"
          className={`chip-button ${active === null ? "chip-button--selected" : "chip-button--neutral"}`}
          onClick={() => showVariant(null)}
        >
          Current
        </button>
        {proposal.variants.map((v) => (
          <button
            key={v.id}
            type="button"
            className={`chip-button ${active === v.id ? "chip-button--selected" : "chip-button--neutral"}`}
            onClick={() => showVariant(v.id)}
          >
            {v.label}
          </button>
        ))}
      </div>
      {acceptedLabel ? (
        <p className="proposal-picker__status">Accepted {acceptedLabel}. The agent applies it to the code.</p>
      ) : (
        <button type="button" className="panel-button panel-button--primary" onClick={acceptProposal}>
          Accept {active === null ? "Current" : proposal.variants.find((v) => v.id === active)?.label}
        </button>
      )}
    </div>
  );
}
