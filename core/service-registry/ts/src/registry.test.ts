import { describe, expect, it } from "vitest";

import { findModule, loadServiceRegistry, servicesForModule } from "./load-registry.js";

describe("loadServiceRegistry", () => {
  it("loads bundled registry with the audio module", () => {
    const registry = loadServiceRegistry();

    expect(registry.version).toBe(1);
    expect(registry.modules).toHaveLength(1);
    expect(findModule(registry, "audio")?.icon).toBe("/audio-controller.png");
  });

  it("lists audio internal services", () => {
    const registry = loadServiceRegistry();
    const audioServices = servicesForModule(registry, "audio");

    expect(audioServices.some((entry) => entry.name === "homepi-pcm-router")).toBe(true);
  });
});
