import { test, expect } from "@tureen/test";

test("desktop starts outside self-test mode", async ({ app }) => {
  const win = await app.window("main");
  await expect(win.getByRole("heading")).toHaveText("Tureen desktop");
  await expect(win.getByRole("status")).toHaveText("Run with TUREEN_SELFTEST=1 under runtime/ci/gui_session.py.");
  const tmp = await app.call("path.tempDir");
  const dir = tmp + "/tureen-desktop";
  await app.call("fs.mkdir", {path:dir, recursive:true});
  await app.call("fs.writeTextFile", {path:dir + "/report.txt", contents:"ready"});
  await expect(app.file("tureen-desktop/report.txt", "temp")).toHaveContents("ready");
  await expect(app.permissions).toHaveNoDenials();
});
