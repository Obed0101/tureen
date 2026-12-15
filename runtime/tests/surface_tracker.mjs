// measureSurfaceRect() and trackSurfaceElement() geometry and listener rules.
import { test } from "node:test";
import assert from "node:assert/strict";

import { intersectSurfaceRects, measureSurfaceRect, trackSurfaceElement } from "../../sdk/api/src/core.ts";

const g = globalThis;

function box(x, y, width, height) {
  return { left: x, top: y, width, height, right: x + width, bottom: y + height };
}

function node(b, parent = null, opts = {}) {
  return {
    getBoundingClientRect: () => box(b.left, b.top, b.width, b.height),
    parentElement: parent,
    clientLeft: opts.clientLeft ?? 0,
    clientTop: opts.clientTop ?? 0,
    clientWidth: opts.clientWidth ?? b.width,
    clientHeight: opts.clientHeight ?? b.height,
    style: { overflowX: opts.overflowX ?? "visible", overflowY: opts.overflowY ?? "visible" },
  };
}

function setViewport(width, height) {
  g.window = { innerWidth: width, innerHeight: height, addEventListener() {}, removeEventListener() {} };
}

function reset() {
  delete g.window;
  delete g.document;
  delete g.getComputedStyle;
  delete g.ResizeObserver;
  delete g.__tureen;
}

test("intersection rejects empty and edge-touching rectangles", () => {
  assert.deepEqual(intersectSurfaceRects({ x: 0, y: 0, width: 10, height: 10 }, { x: 5, y: 5, width: 10, height: 10 }), {
    x: 5,
    y: 5,
    width: 5,
    height: 5,
  });
  assert.equal(intersectSurfaceRects({ x: 0, y: 0, width: 10, height: 10 }, { x: 10, y: 0, width: 5, height: 10 }), null);
  assert.equal(intersectSurfaceRects({ x: 0, y: 0, width: 10, height: 10 }, { x: 20, y: 20, width: 5, height: 5 }), null);
});

test("element box is clipped by the viewport", () => {
  reset();
  setViewport(200, 120);
  g.getComputedStyle = () => ({ overflowX: "visible", overflowY: "visible" });
  const el = node(box(-20, 100, 100, 80));
  assert.deepEqual(measureSurfaceRect(el), { x: 0, y: 100, width: 80, height: 20 });
});

test("axis-aligned clipping ancestors clip both axes", () => {
  reset();
  setViewport(500, 500);
  g.getComputedStyle = (n) => n.style;
  const ancestor = node(box(50, 60, 120, 80), null, { overflowX: "hidden", overflowY: "hidden" });
  const el = node(box(20, 30, 200, 200), ancestor);
  assert.deepEqual(measureSurfaceRect(el), { x: 50, y: 60, width: 120, height: 80 });
});

test("overflow-x hidden clips only horizontally", () => {
  reset();
  setViewport(500, 500);
  g.getComputedStyle = (n) => n.style;
  const ancestor = node(box(50, 60, 100, 50), null, { overflowX: "hidden", overflowY: "visible" });
  const el = node(box(40, 100, 200, 100), ancestor);
  assert.deepEqual(measureSurfaceRect(el), { x: 50, y: 100, width: 100, height: 100 });
});

test("fully clipped placeholder returns null", () => {
  reset();
  setViewport(200, 200);
  g.getComputedStyle = (n) => n.style;
  const ancestor = node(box(300, 300, 100, 100), null, { overflowX: "hidden", overflowY: "hidden" });
  const el = node(box(10, 10, 50, 50), ancestor);
  assert.equal(measureSurfaceRect(el), null);
});

test("trackSurfaceElement sends rect, hides when clipped and disposes", async () => {
  reset();
  const calls = [];
  g.__tureen = {
    invoke: (op, args) => {
      calls.push({ op, args });
      return Promise.resolve(null);
    },
  };
  const listeners = new Map();
  g.window = {
    innerWidth: 400,
    innerHeight: 300,
    addEventListener(type, fn) {
      listeners.set(type, fn);
    },
    removeEventListener(type) {
      listeners.delete(type);
    },
  };
  g.document = {
    addEventListener(type, fn) {
      listeners.set(`doc:${type}`, fn);
    },
    removeEventListener(type) {
      listeners.delete(`doc:${type}`);
    },
  };
  g.getComputedStyle = (n) => n.style;
  const child = node(box(10, 20, 100, 80));
  const ancestor = node(box(0, 0, 60, 300), null, { overflowX: "hidden", overflowY: "hidden" });
  child.parentElement = ancestor;
  const dispose = trackSurfaceElement("preview", child, { cornerRadius: 6 });
  await Promise.resolve();
  assert.equal(calls.length, 1);
  assert.equal(calls[0].op, "surface.setRect");
  assert.deepEqual(calls[0].args, {
    id: "preview",
    rect: { x: 10, y: 20, width: 50, height: 80 },
    cornerRadius: 6,
  });
  ancestor.clientWidth = 0;
  listeners.get("doc:scroll")();
  await Promise.resolve();
  assert.equal(calls[1].op, "surface.setVisible");
  assert.deepEqual(calls[1].args, { id: "preview", visible: false });
  dispose();
  assert.equal(listeners.size, 0);
  reset();
});
