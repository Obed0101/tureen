import { test, expect } from "@tureen/test";

test("add a task", async ({ app }) => {
  const win = await app.window("main");
  await expect(win.getByRole("status")).toHaveText("0 left");
  await win.getByLabel("New item").fill("Check the report");
  await win.getByRole("button", {name: "Add"}).click();
  await expect(win.getByRole("status")).toHaveText("1 left");
  await expect(app.ipc).toHaveCalled("store.set");
  await expect(app.permissions).toHaveNoDenials();
});
