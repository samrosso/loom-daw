/**
 * Math node param/port ids and Op labels. Ids match Source/Nodes/
 * MathProcessor.h; OP_LABELS follows its Op enum order exactly, the same
 * contract DeviceNode.tsx's STEPPED_OPTION_LABELS keeps for other stepped
 * params. Input N is param id N and Control In port id N.
 */
export const MIN_INPUTS = 2;
export const MAX_INPUTS = 8;
export const OUT_PORT_ID = 100;
export const OP_PARAM_ID = 20;
export const SCALE_PARAM_ID = 21;
export const OFFSET_PARAM_ID = 22;
export const STEPS_PARAM_ID = 23;
// Source/Graph/GraphTypes.h kControlSourceQualityParamId.
export const QUALITY_PARAM_ID = 500;

export const isInputParamId = (id: number) => id >= 1 && id <= MAX_INPUTS;

export const OP_LABELS = [
  "Add",
  "Subtract",
  "Multiply",
  "Min",
  "Max",
  "Average",
  "Difference",
  "Abs",
  "Invert",
  "Quantize",
  "Sample & Hold",
  "Compare",
] as const;

export const QUANTIZE_OP = 9;
export const SAMPLE_AND_HOLD_OP = 10;

// One line under the Op select saying what the node computes.
export const OP_HINTS: readonly string[] = [
  "Sum of all inputs",
  "In 1 minus every other input",
  "Product of all inputs",
  "Lowest input",
  "Highest input",
  "Mean of all inputs",
  "Highest input minus lowest",
  "Absolute value of the sum",
  "Sum, sign flipped",
  "Sum snapped to Steps levels",
  "Holds In 1 each time In 2 rises above 0",
  "1 while In 1 is above every other input, else 0",
];
