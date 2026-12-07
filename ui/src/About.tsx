/**
 * Help > About Loom, with the AGPL source and licence links.
 * Notices hide if the file is absent, e.g. dev builds.
 */
import { PanelDialog, PanelDialogClose } from "@/lib/PanelDialog";
import { useEffect, useState } from "react";
import { getAppInfo, openAppLink } from "@/bridge";
import type { AppInfo, AppLinkTarget } from "@/types";
import logoUrl from "@/assets/logo.svg";

export function AboutDialog({ open, onOpenChange }: { open: boolean; onOpenChange: (open: boolean) => void }) {
  const [info, setInfo] = useState<AppInfo | null>(null);

  useEffect(() => {
    if (!open || info) return;
    getAppInfo().then(setInfo, () => setInfo(null));
  }, [open, info]);

  const link = (target: AppLinkTarget) => void openAppLink(target);
  const hasSource = !!info?.sourceUrl;

  return (
    <PanelDialog
      open={open}
      onOpenChange={onOpenChange}
      title="Loom"
      description={info ? `Version ${info.version}` : "A node-based DAW"}
      icon={<img className="about-dialog__logo" src={logoUrl} alt="" />}
      className="about-dialog__content"
      footerClassName="about-dialog__footer"
      footer={
        <>
          <div className="about-dialog__links">
            {hasSource && (
              <button type="button" className="panel-button" onClick={() => link("source")}>
                Source Code
              </button>
            )}
            <button type="button" className="panel-button" onClick={() => link("license")}>
              Licence
            </button>
            {info?.hasNotices && (
              <button type="button" className="panel-button" onClick={() => link("notices")}>
                Third-Party Notices
              </button>
            )}
          </div>
          <PanelDialogClose />
        </>
      }
    >
          <div className="about-dialog__body">
            {info?.copyright && <p className="about-dialog__text">{info.copyright}</p>}
            <p className="about-dialog__text">
              Loom is free software under the GNU Affero General Public License, version 3 or later. You may
              redistribute and modify it under those terms.
            </p>
            <p className="about-dialog__text">
              It comes with absolutely no warranty, to the extent permitted by law. See the licence for details.
            </p>
            {hasSource && <p className="about-dialog__text about-dialog__text--muted">{info.sourceUrl}</p>}
          </div>
    </PanelDialog>
  );
}
