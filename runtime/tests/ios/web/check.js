(async () => {
  const result = document.querySelector("#result");
  try {
    const bytes = await fetch("asset.txt").then((response) => response.text());
    if (bytes.trim() !== "tureen-asset") throw new Error("wrong asset");
    try {
      await window.__tureen.invoke("window.focus", {});
      throw new Error("unexpected desktop window support");
    } catch (error) {
      if (error.code !== "E_UNSUPPORTED") throw error;
    }
    result.textContent = "PASS: asset and native reply at " + location.href;
  } catch (error) {
    result.textContent = "FAIL: " + error.message;
  }
  const probe = new URL(location.href).searchParams.get("probe");
  if (location.hostname === "localhost" && /^[0-9a-f]{32}$/.test(probe)) {
    const outcome = result.textContent.startsWith("PASS:") ? "pass" : "fail";
    await fetch("/result/" + probe + "/" + outcome, { method: "POST" });
  }
})();
