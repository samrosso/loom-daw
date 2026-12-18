import type { PortDescriptor } from "@/types";

export function portsByDirection(ports: PortDescriptor[], direction: "in" | "out"): PortDescriptor[] {
  return ports.filter((p) => p.direction === direction);
}
