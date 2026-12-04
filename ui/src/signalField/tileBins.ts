/**
 * CPU tile binning for the Signal Field shader.
 * Each segment is listed in every tile it reaches.
 * `header`: one uint32 per tile, offset << 8 | count.
 * `list` holds segment indices, FIELD_LIST_WIDTH per row.
 * Indices stay ascending, keeping one edge's chords contiguous.
 * A frame allocates nothing. Tile rows run bottom-up.
 */
import {
  FIELD_LIST_WIDTH,
  FIELD_MAX_LIST_ENTRIES,
  FIELD_TILE_CAP,
  FIELD_TILE_SIZE,
  MAX_SEGMENTS,
} from "@/signalField/constants";

export interface TileBinStats {
  // Segment entries across all tiles after the per-tile cap.
  entries: number;
  nonEmptyTiles: number;
  // Most segments any one tile lists.
  maxPerTile: number;
  // Placements dropped by tile cap or list capacity.
  overflow: number;
}

export class TileBinner {
  tilesX = 0;
  tilesY = 0;
  // offset << 8 | count per tile, bottom-left first.
  header = new Uint32Array(0);
  // Flat segment indices, `listRows` rows of FIELD_LIST_WIDTH used this frame.
  readonly list = new Uint16Array(FIELD_MAX_LIST_ENTRIES);
  listRows = 0;
  readonly stats: TileBinStats = { entries: 0, nonEmptyTiles: 0, maxPerTile: 0, overflow: 0 };

  // Per-tile scratch: FIELD_TILE_CAP slots each, plus the live count.
  private scratch = new Uint16Array(0);
  private counts = new Uint8Array(0);
  private readonly emissions = new Float32Array(MAX_SEGMENTS);

  resize(bufferWidth: number, bufferHeight: number): void {
    const tilesX = Math.max(1, Math.ceil(bufferWidth / FIELD_TILE_SIZE));
    const tilesY = Math.max(1, Math.ceil(bufferHeight / FIELD_TILE_SIZE));
    if (tilesX === this.tilesX && tilesY === this.tilesY) return;
    this.tilesX = tilesX;
    this.tilesY = tilesY;
    this.header = new Uint32Array(tilesX * tilesY);
    this.counts = new Uint8Array(tilesX * tilesY);
    this.scratch = new Uint16Array(tilesX * tilesY * FIELD_TILE_CAP);
  }

  begin(): void {
    this.counts.fill(0);
    this.stats.overflow = 0;
  }

  // `reach` and coordinates are buffer pixels, y up.
  // Indices must be added in ascending order.
  add(index: number, x0: number, y0: number, x1: number, y1: number, reach: number, emission: number): void {
    const tx0 = Math.max(0, Math.floor((Math.min(x0, x1) - reach) / FIELD_TILE_SIZE));
    const tx1 = Math.min(this.tilesX - 1, Math.floor((Math.max(x0, x1) + reach) / FIELD_TILE_SIZE));
    const ty0 = Math.max(0, Math.floor((Math.min(y0, y1) - reach) / FIELD_TILE_SIZE));
    const ty1 = Math.min(this.tilesY - 1, Math.floor((Math.max(y0, y1) + reach) / FIELD_TILE_SIZE));
    if (tx0 > tx1 || ty0 > ty1) return;

    this.emissions[index] = emission;
    const { counts, scratch, tilesX } = this;
    for (let ty = ty0; ty <= ty1; ty++) {
      for (let tx = tx0; tx <= tx1; tx++) {
        const tile = ty * tilesX + tx;
        const base = tile * FIELD_TILE_CAP;
        const count = counts[tile];
        if (count < FIELD_TILE_CAP) {
          scratch[base + count] = index;
          counts[tile] = count + 1;
          continue;
        }
        // Full: drop the weakest. Order stays ascending.
        // Ties keep the earlier segment.
        this.stats.overflow++;
        let weakest = 0;
        let weakestEmission = this.emissions[scratch[base]];
        for (let k = 1; k < FIELD_TILE_CAP; k++) {
          const e = this.emissions[scratch[base + k]];
          if (e < weakestEmission) {
            weakestEmission = e;
            weakest = k;
          }
        }
        if (emission > weakestEmission) {
          scratch.copyWithin(base + weakest, base + weakest + 1, base + FIELD_TILE_CAP);
          scratch[base + FIELD_TILE_CAP - 1] = index;
        }
      }
    }
  }

  // Packs the scratch lists into `header` and `list`.
  finish(): void {
    const { counts, scratch, header, list, stats } = this;
    let total = 0;
    let nonEmpty = 0;
    let maxPerTile = 0;
    for (let tile = 0; tile < counts.length; tile++) {
      let count = counts[tile];
      if (count > 0 && total + count > FIELD_MAX_LIST_ENTRIES) {
        stats.overflow += count;
        count = 0;
      }
      if (count === 0) {
        header[tile] = 0;
        continue;
      }
      const base = tile * FIELD_TILE_CAP;
      for (let k = 0; k < count; k++) list[total + k] = scratch[base + k];
      header[tile] = ((total << 8) | count) >>> 0;
      total += count;
      nonEmpty++;
      if (count > maxPerTile) maxPerTile = count;
    }
    stats.entries = total;
    stats.nonEmptyTiles = nonEmpty;
    stats.maxPerTile = maxPerTile;
    this.listRows = Math.ceil(total / FIELD_LIST_WIDTH);
  }
}
