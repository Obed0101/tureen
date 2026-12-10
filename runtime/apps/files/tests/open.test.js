import { test, expect } from "@tureen/test";

test("browse a selected folder", async ({ app }) => {
  app.mock("dialog.open", ["fixture"]);
  app.mock("fs.readDir", [{name:"sample.txt", type:"file", size:8}]);
  app.mock("fs.watch", 1);
  const win = await app.window("main");
  await win.getByRole("button", {name:"Open folder…"}).click();
  await expect(win.getByRole("status")).toHaveText("1 entries");
  await expect(win.getByText("sample.txt")).toHaveText("sample.txt");
  await expect(app.ipc).toHaveCalled("fs.readDir");
  await expect(app.permissions).toHaveNoDenials();
});
