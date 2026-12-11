// @module @tauri-apps/api/dpi
// @map LogicalSize mapped - Same class.
// @map PhysicalSize mapped - Same class.
// @map LogicalPosition mapped - Same class.
// @map PhysicalPosition mapped - Same class.
// @map Size mapped - Same class.
// @map Position mapped - Same class.

export class LogicalSize {
  readonly type = "Logical";
  constructor(public width: number, public height: number) {}
  toLogical(): LogicalSize {
    return this;
  }
  toPhysical(scaleFactor: number): PhysicalSize {
    return new PhysicalSize(this.width * scaleFactor, this.height * scaleFactor);
  }
  toJSON() {
    return { width: this.width, height: this.height };
  }
}

export class PhysicalSize {
  readonly type = "Physical";
  constructor(public width: number, public height: number) {}
  toLogical(scaleFactor: number): LogicalSize {
    return new LogicalSize(this.width / scaleFactor, this.height / scaleFactor);
  }
  toPhysical(): PhysicalSize {
    return this;
  }
  toJSON() {
    return { width: this.width, height: this.height };
  }
}

export class Size {
  constructor(public size: LogicalSize | PhysicalSize) {}
  toLogical(scaleFactor: number): LogicalSize {
    return this.size instanceof LogicalSize ? this.size : this.size.toLogical(scaleFactor);
  }
  toPhysical(scaleFactor: number): PhysicalSize {
    return this.size instanceof PhysicalSize ? this.size : this.size.toPhysical(scaleFactor);
  }
  toJSON() {
    return { [this.size.type]: this.size.toJSON() };
  }
}

export class LogicalPosition {
  readonly type = "Logical";
  constructor(public x: number, public y: number) {}
  toLogical(): LogicalPosition {
    return this;
  }
  toPhysical(scaleFactor: number): PhysicalPosition {
    return new PhysicalPosition(this.x * scaleFactor, this.y * scaleFactor);
  }
  toJSON() {
    return { x: this.x, y: this.y };
  }
}

export class PhysicalPosition {
  readonly type = "Physical";
  constructor(public x: number, public y: number) {}
  toLogical(scaleFactor: number): LogicalPosition {
    return new LogicalPosition(this.x / scaleFactor, this.y / scaleFactor);
  }
  toPhysical(): PhysicalPosition {
    return this;
  }
  toJSON() {
    return { x: this.x, y: this.y };
  }
}

export class Position {
  constructor(public position: LogicalPosition | PhysicalPosition) {}
  toLogical(scaleFactor: number): LogicalPosition {
    return this.position instanceof LogicalPosition ? this.position : this.position.toLogical(scaleFactor);
  }
  toPhysical(scaleFactor: number): PhysicalPosition {
    return this.position instanceof PhysicalPosition ? this.position : this.position.toPhysical(scaleFactor);
  }
  toJSON() {
    return { [this.position.type]: this.position.toJSON() };
  }
}

/** Logical size of a Tauri size argument at the current device pixel ratio. */
export function logical(size: LogicalSize | PhysicalSize | Size): LogicalSize {
  const ratio = typeof devicePixelRatio === "number" ? devicePixelRatio : 1;
  return size instanceof Size ? size.toLogical(ratio) : size instanceof PhysicalSize ? size.toLogical(ratio) : size;
}
