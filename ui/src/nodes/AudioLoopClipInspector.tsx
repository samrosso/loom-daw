/**
 * The Audio Loop clip inspector: gain, pitch, fades and their curves, stretch,
 * reverse and mute for the selected clips. One component for both places
 * that select Audio Loop clips: the docked editor's selection row and the
 * Arrangement panel's header, so the two can never offer different
 * options. A mixed selection shows "Mixed" and an edit sets every clip.
 *
 * Edits go out through `onEdit` as a clipEdits function: the host applies
 * it to its own selection and commits once. A knob drag sends its edit to
 * `onPreview` on every move and commits on release, so the drag is one
 * undo step and the clips still redraw live.
 */
import { useEffect, useState } from "react";
import { Knob, KnobValueText, useNumericValueEdit } from "@/lib/knob/Knob";
import { LengthField } from "@/lib/length/LengthField";
import { DragNumberInput } from "@/lib/drag/DragNumberInput";
import { useGraphStore } from "@/store";
import { AUDIO_LOOP_STRETCH_MODES, type AudioLoopClipDescriptor } from "@/types";
import {
  clipEdits,
  commonValue,
  MAX_FADE_CURVE,
  MAX_GAIN_DB,
  MAX_PITCH_SEMITONES,
  MAX_STRETCH_BPM,
  MIN_FADE_CURVE,
  MIN_GAIN_DB,
  MIN_PITCH_SEMITONES,
  MIN_STRETCH_BPM,
  type ClipEdit,
} from "@/nodes/audioLoopClipEdits";
import { Select } from "@/lib/Select";

export interface AudioLoopClipInspectorProps {
  clips: AudioLoopClipDescriptor[];
  onEdit: (edit: ClipEdit) => void;
  // A ClipEdit is a function: a host storing it with a useState setter
  // must wrap it, setX(() => edit), or React runs it as an updater.
  onPreview: (edit: ClipEdit | null) => void;
  // "row": the docked editor's selection strip. "header": the Arrangement
  // header, tighter and without the empty-selection hint.
  variant: "row" | "header";
}

// A knob that previews while dragged and commits once on release.
function useDragValue(base: number, make: (v: number) => ClipEdit, onEdit: (e: ClipEdit) => void, onPreview: (e: ClipEdit | null) => void) {
  const [local, setLocal] = useState(base);
  const [dragging, setDragging] = useState(false);
  useEffect(() => {
    if (!dragging) setLocal(base);
  }, [base, dragging]);
  return {
    value: local,
    dragging,
    change(v: number) {
      setDragging(true);
      setLocal(v);
      onPreview(make(v));
    },
    commit(v: number) {
      setLocal(v);
      onEdit(make(v));
      onPreview(null);
      setDragging(false);
    },
  };
}

function formatPitch(v: number): string {
  if (Math.abs(v) < 0.005) return "0 st";
  return `${v > 0 ? "+" : ""}${v.toFixed(2)} st`;
}

function formatCurve(v: number): string {
  if (Math.abs(v) < 0.005) return "Linear";
  return `${v > 0 ? "+" : ""}${Math.round(v * 100)}`;
}

export function AudioLoopClipInspector({ clips, onEdit, onPreview, variant }: AudioLoopClipInspectorProps) {
  const gainCommon = commonValue(clips, (c) => c.gainDb);
  const pitchCommon = commonValue(clips, (c) => c.pitchSemitones);
  const fadeInCommon = commonValue(clips, (c) => c.fadeInBeats);
  const fadeOutCommon = commonValue(clips, (c) => c.fadeOutBeats);
  const fadeInCurveCommon = commonValue(clips, (c) => c.fadeInCurve);
  const fadeOutCurveCommon = commonValue(clips, (c) => c.fadeOutCurve);
  const stretchMode = commonValue(clips, (c) => c.stretchMode);
  const stretchBpm = commonValue(clips, (c) => c.stretchBpm);
  const reversed = commonValue(clips, (c) => c.reversed);
  const muted = commonValue(clips, (c) => c.muted);
  const longest = clips.reduce((m, c) => Math.max(m, c.lengthBeats), 0);

  const gain = useDragValue(gainCommon ?? clips[0]?.gainDb ?? 0, clipEdits.gain, onEdit, onPreview);
  const gainEdit = useNumericValueEdit(MIN_GAIN_DB, MAX_GAIN_DB, gain.change, gain.commit);
  const pitch = useDragValue(pitchCommon ?? clips[0]?.pitchSemitones ?? 0, clipEdits.pitch, onEdit, onPreview);
  const pitchEdit = useNumericValueEdit(MIN_PITCH_SEMITONES, MAX_PITCH_SEMITONES, pitch.change, pitch.commit);
  const inCurve = useDragValue(fadeInCurveCommon ?? clips[0]?.fadeInCurve ?? 0, clipEdits.fadeInCurve, onEdit, onPreview);
  const outCurve = useDragValue(fadeOutCurveCommon ?? clips[0]?.fadeOutCurve ?? 0, clipEdits.fadeOutCurve, onEdit, onPreview);
  const inCurveEdit = useNumericValueEdit(MIN_FADE_CURVE, MAX_FADE_CURVE, inCurve.change, inCurve.commit);
  const outCurveEdit = useNumericValueEdit(MIN_FADE_CURVE, MAX_FADE_CURVE, outCurve.change, outCurve.commit);

  // The BPM field commits once, on drag release or a typed Enter/blur:
  // committing "1" on the way to "140" would rescale the clip to 20 BPM
  // first. Empty commits 0: no stretch.
  const projectTempo = useGraphStore((st) => st.tempo);

  const rootClass = `audio-loop-inspector audio-loop-inspector--${variant}`;
  if (clips.length === 0) {
    return variant === "row" ? (
      <div className={rootClass}>
        <span className="audio-loop-inspector__empty">No selection</span>
      </div>
    ) : null;
  }

  return (
    <div className={rootClass} onKeyDown={(e) => e.stopPropagation()}>
      <span className="audio-loop-inspector__count">
        {clips.length} clip{clips.length > 1 ? "s" : ""}
      </span>

      <div className="audio-loop-inspector__field" title="Clip gain. Double-click the value to type it.">
        <span className="audio-loop-inspector__label">Gain</span>
        <Knob
          value={gain.value}
          min={MIN_GAIN_DB}
          max={MAX_GAIN_DB}
          size={20}
          defaultValue={0}
          onChange={gain.change}
          onCommit={gain.commit}
          onRequestEdit={() => gainEdit.startEdit(gain.value)}
        />
        <KnobValueText edit={gainEdit} className="audio-loop-inspector__value">
          {gainCommon === null && !gain.dragging ? "Mixed" : `${gain.value.toFixed(1)} dB`}
        </KnobValueText>
      </div>

      <div className="audio-loop-inspector__field" title="Clip pitch in semitones. Timing is kept. Double-click the value to type it.">
        <span className="audio-loop-inspector__label">Pitch</span>
        <Knob
          value={pitch.value}
          min={MIN_PITCH_SEMITONES}
          max={MAX_PITCH_SEMITONES}
          size={20}
          defaultValue={0}
          onChange={pitch.change}
          onCommit={pitch.commit}
          onRequestEdit={() => pitchEdit.startEdit(pitch.value)}
        />
        <KnobValueText edit={pitchEdit} className="audio-loop-inspector__value audio-loop-inspector__value--pitch">
          {pitchCommon === null && !pitch.dragging ? "Mixed" : formatPitch(pitch.value)}
        </KnobValueText>
      </div>

      <div className="audio-loop-inspector__group" title="Fade in: length, then curve">
        <span className="audio-loop-inspector__label">In</span>
        <LengthField
          beats={fadeInCommon ?? clips[0].fadeInBeats}
          onChange={(b) => onEdit(clipEdits.fadeIn(b))}
          min={0}
          max={longest}
        />
        <Knob
          value={inCurve.value}
          min={MIN_FADE_CURVE}
          max={MAX_FADE_CURVE}
          size={16}
          defaultValue={0}
          onChange={inCurve.change}
          onCommit={inCurve.commit}
          onRequestEdit={() => inCurveEdit.startEdit(inCurve.value)}
        />
        <KnobValueText edit={inCurveEdit} className="audio-loop-inspector__value audio-loop-inspector__value--curve">
          {fadeInCurveCommon === null && !inCurve.dragging ? "Mixed" : formatCurve(inCurve.value)}
        </KnobValueText>
      </div>

      <div className="audio-loop-inspector__group" title="Fade out: length, then curve">
        <span className="audio-loop-inspector__label">Out</span>
        <LengthField
          beats={fadeOutCommon ?? clips[0].fadeOutBeats}
          onChange={(b) => onEdit(clipEdits.fadeOut(b))}
          min={0}
          max={longest}
        />
        <Knob
          value={outCurve.value}
          min={MIN_FADE_CURVE}
          max={MAX_FADE_CURVE}
          size={16}
          defaultValue={0}
          onChange={outCurve.change}
          onCommit={outCurve.commit}
          onRequestEdit={() => outCurveEdit.startEdit(outCurve.value)}
        />
        <KnobValueText edit={outCurveEdit} className="audio-loop-inspector__value audio-loop-inspector__value--curve">
          {fadeOutCurveCommon === null && !outCurve.dragging ? "Mixed" : formatCurve(outCurve.value)}
        </KnobValueText>
      </div>

      <div className="audio-loop-inspector__group">
        <span className="audio-loop-inspector__label">Stretch</span>
        <Select
          value={stretchMode ?? -1}
          placeholder="Mixed"
          options={AUDIO_LOOP_STRETCH_MODES}
          onChange={(v) => onEdit(clipEdits.stretchMode(v))}
          className="audio-loop-inspector__select"
          title="Time-stretch algorithm: the clip's audio fills its own length instead of playing at its native rate"
        />
        {stretchMode !== null && stretchMode !== 0 && (
          <DragNumberInput
            min={MIN_STRETCH_BPM}
            max={MAX_STRETCH_BPM}
            step={1}
            fineStep={0.1}
            decimals={2}
            allowEmpty
            dragFrom={projectTempo}
            placeholder={stretchBpm === null ? "Mixed" : "Auto"}
            value={stretchBpm !== null && stretchBpm > 0 ? stretchBpm : null}
            onCommit={(v) => onEdit(clipEdits.stretchBpm(v ?? 0))}
            className="audio-loop-inspector__bpm"
            title="The tempo the clip's audio was recorded at. The stretch follows it against the project tempo. Empty: no stretch."
          />
        )}
      </div>

      <button
        type="button"
        onClick={() => onEdit(clipEdits.reversed(reversed !== true))}
        className={`chip-button ${reversed === true ? "chip-button--selected" : "chip-button--neutral"} audio-loop-inspector__toggle`}
        title={reversed === null ? "Mixed directions: click to reverse all" : reversed ? "Playing in reverse: click for forward" : "Play in reverse"}
      >
        {reversed === null ? "Rev*" : "Rev"}
      </button>
      <button
        type="button"
        onClick={() => onEdit(clipEdits.muted(muted !== true))}
        className={`chip-button ${muted === true ? "chip-button--danger" : "chip-button--neutral"} audio-loop-inspector__toggle`}
        title={muted === null ? "Some muted: click to mute all" : muted ? "Muted: click to unmute" : "Mute"}
      >
        {muted === null ? "M*" : "M"}
      </button>
    </div>
  );
}
