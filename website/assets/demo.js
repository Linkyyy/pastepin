const demo = document.querySelector(".demo");
const modeLabel = document.querySelector("#demo-mode");
const controls = demo.querySelectorAll("[data-preview]");
const labels = {
  region: "截图编辑",
  color: "屏幕取色",
  scroll: "滚动长截图",
  record: "视频录制"
};

for (const control of controls) {
  control.addEventListener("click", () => {
    const mode = control.dataset.preview;
    demo.dataset.mode = mode;
    modeLabel.textContent = labels[mode];

    for (const button of controls) {
      button.setAttribute("aria-pressed", String(button === control));
    }
  });
}
